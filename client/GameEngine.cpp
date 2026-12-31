/*
 * GameEngine.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "GameEngine.h"
#include "GameLibrary.h"
#include "Discord.h"

#include "gui/CIntObject.h"
#include "gui/CursorHandler.h"
#include "gui/ShortcutHandler.h"
#include "gui/FramerateManager.h"
#include "gui/WindowHandler.h"
#include "gui/EventDispatcher.h"
#include "events/InputHandler.h"

#include "media/CMusicHandler.h"
#include "media/CSoundHandler.h"
#include "media/CVideoHandler.h"
#include "media/CEmptyVideoPlayer.h"

#include "adventureMap/AdventureMapInterface.h"
#include "render/Canvas.h"
#include "render/Colors.h"
#include "render/IFont.h"
#include "render/EFont.h"
#include "render/ScreenHandler.h"
#include "render/RenderHandler.h"
#include "GameEngineUser.h"
#include "battle/BattleInterface.h"

#include "../lib/AsyncRunner.h"
#include "../lib/CConfigHandler.h"
#include "../lib/DmbIssueReport.h"
#include "../lib/texts/TextOperations.h"
#include "../lib/texts/CGeneralTextHandler.h"

std::unique_ptr<GameEngine> ENGINE;

static thread_local bool inGuiThread = false;

ObjectConstruction::ObjectConstruction(CIntObject *obj)
{
	ENGINE->createdObj.push_front(obj);
	ENGINE->captureChildren = true;
}

ObjectConstruction::~ObjectConstruction()
{
	assert(!ENGINE->createdObj.empty());
	ENGINE->createdObj.pop_front();
	ENGINE->captureChildren = !ENGINE->createdObj.empty();
}

GameEngine::GameEngine()
	: captureChildren(false)
	, fakeStatusBar(std::make_shared<EmptyStatusBar>())
{
	inGuiThread = true;

	eventDispatcherInstance = std::make_unique<EventDispatcher>();
	windowHandlerInstance = std::make_unique<WindowHandler>();
	screenHandlerInstance = std::make_unique<ScreenHandler>();
	renderHandlerInstance = std::make_unique<RenderHandler>();
	shortcutsHandlerInstance = std::make_unique<ShortcutHandler>();
	inputHandlerInstance = std::make_unique<InputHandler>(); // Must be after windowHandlerInstance and shortcutsHandlerInstance
	framerateManagerInstance = std::make_unique<FramerateManager>(settings["video"]["targetfps"].Integer());

	discordInstance = std::make_unique<Discord>();

#ifndef ENABLE_VIDEO
	videoPlayerInstance = std::make_unique<CEmptyVideoPlayer>();
#else
	if (settings["session"]["disableVideo"].Bool())
		videoPlayerInstance = std::make_unique<CEmptyVideoPlayer>();
	else
		videoPlayerInstance = std::make_unique<CVideoPlayer>();
#endif

	cursorHandlerInstance = std::make_unique<CursorHandler>();

	asyncTasks = std::make_unique<AsyncRunner>();
}

void GameEngine::initAudio()
{
	soundPlayerInstance = std::make_unique<CSoundHandler>();
	musicPlayerInstance = std::make_unique<CMusicHandler>();
	sound().setVolume(settings["general"]["sound"].Integer());
	music().setVolume(settings["general"]["music"].Integer());
}

void GameEngine::handleEvents()
{
	events().dispatchTimer(framerate().consumeElapsedMilliseconds());

	//player interface may want special event handling
	if(engineUser->capturedAllEvents())
		return;

	input().processEvents();
}

void GameEngine::fakeMouseMove()
{
	dispatchMainThread([](){
		ENGINE->events().dispatchMouseMoved(Point(0, 0), ENGINE->getCursorPosition());
	});
}

[[noreturn]] void GameEngine::mainLoop()
{
	// DMB: a frame that kept the game busy for over 40 ms is written to the log with its parts (events, drawing, presenting), at most one line
	// a second, so that a report of choppy hero movement says where the time went (K, October 9th playtest)
	using Clock = std::chrono::steady_clock;
	const auto millis = [](Clock::time_point from, Clock::time_point to) { return std::chrono::duration<double, std::milli>(to - from).count(); };
	Clock::time_point lastSlowLine = Clock::now() - std::chrono::seconds(2);
	int slowSkipped = 0;
	// and every 10 seconds the busy time of the frames in them (the time to draw one, without the wait that holds the frame rate), when the slowest
	// twentieth of them took over 25 ms: a hero step takes the animation plus about one frame at each end, so slow drawing shows as slow steps
	std::vector<double> frameBusy;
	// what the issue report measures: the drawing and presenting of each frame only. The event pump is left out, since dragging or resizing the window (or a native dialog)
	// runs a modal loop inside it, and a long drag is not a game that drew slowly
	std::vector<double> drawBusy;
	int choppyWindows = 0;
	Clock::time_point lastStats = Clock::now();
	for (;;)
	{
		const auto start = Clock::now();
		input().fetchEvents();
		const auto fetched = Clock::now();

		// A frame with nothing new to show would still hold interfaceMutex, which is the lock the
		// network thread needs to produce the next one. The time bound is only a safety net.
		const auto now = std::chrono::steady_clock::now();

		if(!engineUser->wantsFrameRendered() && now - lastFrameRendered < maxFrameSkipDuration)
		{
			// Nothing to show yet - sleep 1ms, just enough to stop the SDL_PollEvent busy-spin.
			// Not framerateDelay(): it pads to a full frame every call, delaying the netpack
			// this skip exists to keep fast.
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
			// otherwise the whole wait is applied to the animation that starts next, making it jump
			framerate().skipFrame();
			continue;
		}

		lastFrameRendered = now;
		updateFrame();
		const auto drawn = Clock::now();
		screenHandlerInstance->presentScreenTexture();
		const auto presented = Clock::now();
		stallDiag.lastEvents = millis(start, fetched);
		stallDiag.lastDrawing = millis(fetched, drawn);
		stallDiag.lastPresenting = millis(drawn, presented);
		if(millis(start, presented) > 40.0)
		{
			if(presented - lastSlowLine >= std::chrono::seconds(1))
			{
				logGlobal->warn("Slow frame: %.0f ms (events %.0f, update and drawing %.0f, presenting %.0f)%s", millis(start, presented), millis(start, fetched),
					millis(fetched, drawn), millis(drawn, presented), slowSkipped > 0 ? ", " + std::to_string(slowSkipped) + " more since the last line" : "");
				lastSlowLine = presented;
				slowSkipped = 0;
			}
			else
				++slowSkipped;
		}
		frameBusy.push_back(millis(start, presented));
		drawBusy.push_back(millis(fetched, presented));
		if(presented - lastStats >= std::chrono::seconds(10))
		{
			std::sort(frameBusy.begin(), frameBusy.end());
			const double p95 = frameBusy[static_cast<size_t>(frameBusy.size() * 0.95)];
			if(p95 > 25.0)
			{
				double sum = 0;
				for(double ms : frameBusy)
					sum += ms;
				logGlobal->warn("Frames in the last 10 s: %d, drawing took %.1f ms on average, 95%% under %.0f ms, slowest %.0f ms (screen %dx%d)", frameBusy.size(), sum / frameBusy.size(), p95,
					frameBusy.back(), screenDimensions().x, screenDimensions().y);
			}
			// DMB: a stall or sustained choppiness is also sent to the developers (DmbIssueReport: consent keys, redaction and the rate limit are its own): one frame
			// whose drawing and presenting took over 3 seconds, or the 95th percentile of that over 50 ms in three 10-second windows in a row
			std::sort(drawBusy.begin(), drawBusy.end());
			const double drawP95 = drawBusy[static_cast<size_t>(drawBusy.size() * 0.95)];
			choppyWindows = drawP95 > 50.0 ? choppyWindows + 1 : 0;
			if(drawBusy.back() > 3000.0 || choppyWindows >= 3)
			{
				double drawSum = 0;
				for(double ms : drawBusy)
					drawSum += ms;
				DmbIssueReport::send("slow-frame", "Frames in the last 10 s: " + std::to_string(drawBusy.size()) + ", drawing and presenting took " + std::to_string(static_cast<int>(drawSum / drawBusy.size()))
					+ " ms on average, 95% under " + std::to_string(static_cast<int>(drawP95)) + " ms, slowest " + std::to_string(static_cast<int>(drawBusy.back())) + " ms (screen "
					+ std::to_string(screenDimensions().x) + "x" + std::to_string(screenDimensions().y) + "), windows in a row over 50 ms: " + std::to_string(choppyWindows));
				choppyWindows = 0;
			}
			frameBusy.clear();
			drawBusy.clear();
			lastStats = presented;
		}
		framerate().framerateDelay(); // holds a constant FPS
	}
}

void GameEngine::updateFrame()
{
	std::scoped_lock interfaceLock(ENGINE->interfaceMutex);

	// under the lock: netpacks load and re-cache the same assets from the network thread
	renderHandler().reclaimEvictedAssets();

	engineUser->onUpdate();

	handleEvents();

	// before the redraw, so that a window that was only covered can reclaim its layer
	screenHandlerInstance->clearReleasedLayers();

	windows().simpleRedraw();

	if (settings["video"]["performanceOverlay"]["show"].Bool())
		drawPerformanceOverlay();

	screenHandlerInstance->updateScreenTexture();

	windows().onFrameRendered();
	ENGINE->cursor().update();
}

GameEngine::~GameEngine()
{
	// enforce deletion order on shutdown
	// all UI elements including adventure map must be destroyed before Gui Handler
	// proper solution would be removal of adventureInt global
	adventureInt.reset();
}

ShortcutHandler & GameEngine::shortcuts()
{
	assert(shortcutsHandlerInstance);
	return *shortcutsHandlerInstance;
}

FramerateManager & GameEngine::framerate()
{
	assert(framerateManagerInstance);
	return *framerateManagerInstance;
}

bool GameEngine::isKeyboardCtrlDown() const
{
	return inputHandlerInstance->isKeyboardCtrlDown();
}

bool GameEngine::isKeyboardCmdDown() const
{
	return inputHandlerInstance->isKeyboardCmdDown();
}

bool GameEngine::isKeyboardAltDown() const
{
	return inputHandlerInstance->isKeyboardAltDown();
}

bool GameEngine::isKeyboardShiftDown() const
{
	return inputHandlerInstance->isKeyboardShiftDown();
}

const Point & GameEngine::getCursorPosition() const
{
	return inputHandlerInstance->getCursorPosition();
}

Point GameEngine::screenDimensions() const
{
	return screenHandlerInstance->getLogicalResolution();
}

bool GameEngine::isRoeData() const
{
	return LIBRARY->isRoeData();
}

bool GameEngine::isDemoData() const
{
	return LIBRARY->isDemoData();
}

void GameEngine::drawPerformanceOverlay()
{
	auto font = EFonts::FONT_SMALL;
	const auto & fontPtr = ENGINE->renderHandler().loadFont(font);

	Canvas target = screenHandler().getScreenCanvas();

	auto powerState = ENGINE->input().getPowerState();
	std::string powerSymbol = ""; // add symbol if emoji are supported (e.g. VCMI extras)
	if(powerState.powerState == PowerStateMode::ON_BATTERY)
		powerSymbol = fontPtr->canRepresentCharacter("🔋") ? "🔋 " : (LIBRARY->generaltexth->translate("vcmi.overlay.battery") + " ");
	else if(powerState.powerState == PowerStateMode::CHARGING)
		powerSymbol = fontPtr->canRepresentCharacter("🔌") ? "🔌 " : (LIBRARY->generaltexth->translate("vcmi.overlay.charging") + " ");

	std::string fps = std::to_string(framerate().getFramerate())+" FPS";
	std::string time = TextOperations::getFormattedTimeLocal(std::time(nullptr));
	std::string power = powerState.powerState == PowerStateMode::UNKNOWN ? "" : powerSymbol + std::to_string(powerState.percent) + "%";

	std::string textToDisplay = time + (power.empty() ? "" : " | " + power) + " | " + fps;

	maxPerformanceOverlayTextWidth = std::max(maxPerformanceOverlayTextWidth, static_cast<int>(fontPtr->getStringWidth(textToDisplay))); // do not get smaller (can cause graphical glitches)

	Rect targetArea;
	std::string edge = settings["video"]["performanceOverlay"]["edge"].String();
	int marginTopBottom = settings["video"]["performanceOverlay"]["marginTopBottom"].Integer();
	int marginLeftRight = settings["video"]["performanceOverlay"]["marginLeftRight"].Integer();

	Point boxSize(maxPerformanceOverlayTextWidth + 6, fontPtr->getLineHeight() + 2);

	if (edge == "topleft")
		targetArea = Rect(marginLeftRight, marginTopBottom, boxSize.x, boxSize.y);
	else if (edge == "topright")
		targetArea = Rect(screenDimensions().x - marginLeftRight - boxSize.x, marginTopBottom, boxSize.x, boxSize.y);
	else if (edge == "bottomleft")
		targetArea = Rect(marginLeftRight, screenDimensions().y - marginTopBottom - boxSize.y, boxSize.x, boxSize.y);
	else if (edge == "bottomright")
		targetArea = Rect(screenDimensions().x - marginLeftRight - boxSize.x, screenDimensions().y - marginTopBottom - boxSize.y, boxSize.x, boxSize.y);

	target.drawColor(targetArea.resize(1), Colors::BRIGHT_YELLOW);
	target.drawColor(targetArea, ColorRGBA(0, 0, 0));
	target.drawText(targetArea.center(), font, Colors::WHITE, ETextAlignment::CENTER, textToDisplay);
}

bool GameEngine::amIGuiThread()
{
	return inGuiThread;
}

void GameEngine::dispatchMainThread(const std::function<void()> & functor)
{
	inputHandlerInstance->dispatchMainThread(functor);
}

IScreenHandler & GameEngine::screenHandler()
{
	return *screenHandlerInstance;
}

IRenderHandler & GameEngine::renderHandler()
{
	return *renderHandlerInstance;
}

EventDispatcher & GameEngine::events()
{
	return *eventDispatcherInstance;
}

InputHandler & GameEngine::input()
{
	return *inputHandlerInstance;
}

WindowHandler & GameEngine::windows()
{
	assert(windowHandlerInstance);
	return *windowHandlerInstance;
}

std::shared_ptr<IStatusBar> GameEngine::statusbar()
{
	auto locked = currentStatusBar.lock();

	if (!locked)
		return fakeStatusBar;

	return locked;
}

void GameEngine::setStatusbar(const std::shared_ptr<IStatusBar> & newStatusBar)
{
	currentStatusBar = newStatusBar;
}

void GameEngine::onScreenResize(bool resolutionChanged, bool windowResized)
{
	if(resolutionChanged)
		if(!screenHandler().onScreenResize(windowResized))
			return;

	windows().onScreenResize();
	ENGINE->cursor().onScreenResize();
}

void GameEngine::setEngineUser(IGameEngineUser * user)
{
	engineUser = user;
}
