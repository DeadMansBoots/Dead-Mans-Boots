/*
 * ObserverBar.cpp, part of VCMI engine (DMB addition)
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "ObserverBar.h"

#include "../GameEngine.h"
#include "../GameInstance.h"
#include "../CPlayerInterface.h"
#include "../CServerHandler.h"
#include "../render/Colors.h"
#include "../render/Graphics.h"
#include "../render/IFont.h"
#include "../render/IRenderHandler.h"
#include "../widgets/GraphicalPrimitiveCanvas.h"
#include "../widgets/TextControls.h"

#include "../../lib/DmbObserverPause.h"
#include "../../lib/networkPacks/DmbRejoin.h"
#include "../../lib/CConfigHandler.h"
#include "../../lib/VCMIDirs.h"
#include "../../lib/callback/CCallback.h"
#include "../../lib/gameState/CGameState.h"

#include <boost/filesystem.hpp>
#include <fstream>

namespace
{
const int PAD = 8;
const int HEIGHT = 22;
const int GAP = 14;
// the stock enemy hero speeds (adventure options), slowest first; 0 is no animation
const std::array<int, 5> SPEEDS = {400, 200, 100, 50, 0};

std::string speedText(int ms)
{
	return ms <= 0 ? std::string("Speed max") : "Speed " + std::to_string(100 * 100 / ms) + "%";
}

/// K, November 5th: "battles aren't optional": the bar's switch for the battles that begin from now on (settings session.spectate-skip-battle, read when each begins)
std::string battlesText()
{
	return settings["session"]["spectate-skip-battle"].Bool() ? "Battles: Skip" : "Battles: Watch";
}
const char * const BATTLES_HELP = "Battles: watch or skip the battles that begin from now on";
/// shown over the grey buttons when DmbObserverPause leaves this observer out: all three while a person is playing, only the speed otherwise (S720)
const char * const HOST_ONLY_HELP = "Pause, Step and Speed: the host controls time while a person is playing";
const char * const HOST_ONLY_LINE = "The host controls time";
const char * const HOST_SPEED_HELP = "Speed: only the host can change it";
const char * const HOST_SPEED_LINE = "The host sets the speed";
const ColorRGBA GREY(120, 120, 120, 255);
}

boost::filesystem::path ObserverBar::flagFolder()
{
	return VCMIDirs::get().userDataPath() / "OmniAI";
}

void ObserverBar::clearFlags()
{
	boost::system::error_code ignored;
	boost::filesystem::remove(flagFolder() / "PAUSE", ignored);
	boost::filesystem::remove(flagFolder() / "STEP", ignored);
	DmbObserverPause::paused = false;
	DmbObserverPause::steps = 0;
	DmbObserverPause::stepsTotal = 0;
	DmbObserverPause::speedMs = -1;
	DmbObserverPause::seenPaused = false;
	DmbObserverPause::seenStepsTotal = 0;
	DmbObserverPause::seenSpeedMs = -1;
	DmbObserverPause::seenHumanSeated = false;
}

ObserverBar::ObserverBar(const Rect & area, bool ownsFlags)
	: ownsFlags(ownsFlags)
{
	OBJECT_CONSTRUCTION;
	if(ownsFlags)
		clearFlags();
	else
		paused = DmbObserverPause::seenPaused; // the bar on a battle window shows the state the game is in, it does not reset it
	isHost = GAME->server().isHost();
	canPause = DmbObserverPause::mayPause(isHost, DmbObserverPause::seenHumanSeated);
	canSetSpeed = DmbObserverPause::maySetSpeed(isHost);
	stepsWritten = DmbObserverPause::seenStepsTotal;

	const auto font = ENGINE->renderHandler().loadFont(FONT_SMALL);
	const int pauseWidth = static_cast<int>(std::max(font->getStringWidth("Pause"), font->getStringWidth("Resume")));
	const int stepWidth = static_cast<int>(font->getStringWidth("Step"));
	const int speedWidth = static_cast<int>(std::max(font->getStringWidth("Speed 200%"), font->getStringWidth("Speed max")));
	const int battlesWidth = static_cast<int>(std::max(font->getStringWidth("Battles: Watch"), font->getStringWidth("Battles: Skip")));
	const int dayWidth = static_cast<int>(font->getStringWidth("Day 999"));
	const int width = PAD + pauseWidth + GAP + stepWidth + GAP + speedWidth + GAP + battlesWidth + GAP + dayWidth + PAD;
	pos = Rect(area.x + (area.w - width) / 2, area.y + 4, width, HEIGHT);

	background = std::make_shared<TransparentFilledRectangle>(Rect(0, 0, width, HEIGHT), ColorRGBA(0, 0, 0, 170), ColorRGBA(212, 175, 55, 255), 1);
	pauseArea = Rect(PAD - 4, 0, pauseWidth + 8, HEIGHT);
	stepArea = Rect(PAD + pauseWidth + GAP - 4, 0, stepWidth + 8, HEIGHT);
	pauseLabel = std::make_shared<CLabel>(PAD + pauseWidth / 2, HEIGHT / 2, FONT_SMALL, ETextAlignment::CENTER, Colors::YELLOW, paused ? "Resume" : "Pause");
	stepLabel = std::make_shared<CLabel>(PAD + pauseWidth + GAP + stepWidth / 2, HEIGHT / 2, FONT_SMALL, ETextAlignment::CENTER, Colors::WHITE, "Step");
	const int speedX = PAD + pauseWidth + GAP + stepWidth + GAP;
	speedArea = Rect(speedX - 4, 0, speedWidth + 8, HEIGHT);
	speedLabel = std::make_shared<CLabel>(speedX + speedWidth / 2, HEIGHT / 2, FONT_SMALL, ETextAlignment::CENTER, Colors::YELLOW,
		speedText(static_cast<int>(enemyMoveTime())));
	shownSpeed = static_cast<int>(enemyMoveTime());
	hostSetting = static_cast<int>(settings["adventure"]["enemyMoveTime"].Float());
	const int battlesX = speedX + speedWidth + GAP;
	battlesArea = Rect(battlesX - 4, 0, battlesWidth + 8, HEIGHT);
	battlesLabel = std::make_shared<CLabel>(battlesX + battlesWidth / 2, HEIGHT / 2, FONT_SMALL, ETextAlignment::CENTER, Colors::YELLOW, battlesText());
	dayLabel = std::make_shared<CLabel>(battlesX + battlesWidth + GAP + dayWidth / 2, HEIGHT / 2, FONT_SMALL, ETextAlignment::CENTER, Colors::WHITE, "Day");
	// under grey buttons, why they are grey: seen without pointing at them
	const int lineWidth = static_cast<int>(std::max(font->getStringWidth(HOST_ONLY_LINE), font->getStringWidth(HOST_SPEED_LINE))) + 2 * PAD;
	hostLineBackground = std::make_shared<TransparentFilledRectangle>(Rect((width - lineWidth) / 2, HEIGHT, lineWidth, HEIGHT), ColorRGBA(0, 0, 0, 170), ColorRGBA(212, 175, 55, 255), 1);
	hostLine = std::make_shared<CLabel>(width / 2, HEIGHT + HEIGHT / 2, FONT_SMALL, ETextAlignment::CENTER, Colors::WHITE, HOST_ONLY_LINE);
	showWhoControls();

	addUsedEvents(LCLICK | TIME | MOVE | HOVER);
}

void ObserverBar::showWhoControls()
{
	pauseLabel->setColor(canPause ? Colors::YELLOW : GREY);
	stepLabel->setColor(canPause ? Colors::WHITE : GREY);
	speedLabel->setColor(canSetSpeed ? Colors::YELLOW : GREY);
	hostLine->setText(canPause ? HOST_SPEED_LINE : HOST_ONLY_LINE);
	hostLineBackground->setEnabled(!canPause || !canSetSpeed);
	hostLine->setEnabled(!canPause || !canSetSpeed);
}

double ObserverBar::enemyMoveTime()
{
	const int shared = DmbObserverPause::seenSpeedMs;
	return shared >= 0 ? shared : settings["adventure"]["enemyMoveTime"].Float();
}

int ObserverBar::lowerEdge() const
{
	return pos.y + (!canPause || !canSetSpeed ? 2 : 1) * HEIGHT;
}

ObserverBar::~ObserverBar()
{
	if(ownsFlags)
		clearFlags();
}

void ObserverBar::showAll(Canvas & to)
{
	show(to);
}

void ObserverBar::show(Canvas & to)
{
	// the children are static widgets that draw in showAll; CIntObject::showAll draws all of them
	CIntObject::showAll(to);
}

void ObserverBar::clickPressed(const Point & cursorPosition)
{
	const Point local = cursorPosition - pos.topLeft();
	if((!canSetSpeed && speedArea.isInside(local)) || (!canPause && (pauseArea.isInside(local) || stepArea.isInside(local))))
		return; // the buttons are grey and say why
	if(speedArea.isInside(local))
	{
		// the next stock speed, after the current one (a value between two goes to the faster)
		const int now = static_cast<int>(enemyMoveTime());
		int next = SPEEDS[0];
		for(size_t i = 0; i < SPEEDS.size(); ++i)
		{
			if(now > SPEEDS[i] || (now == SPEEDS[i] && i + 1 < SPEEDS.size()))
			{
				next = now == SPEEDS[i] ? SPEEDS[i + 1] : SPEEDS[i];
				break;
			}
		}
		// S704: asked of the server; every bar, this one included, takes the speed when the server's answer comes (tick)
		logGlobal->info("Observer: enemy hero speed %d ms a tile asked", next);
		ask(-1, 0, next);
		return;
	}
	if(battlesArea.isInside(local))
	{
		// what is watched is the viewer's own choice, the host's or a guest's
		Settings session = settings.write["session"];
		session["spectate-skip-battle"].Bool() = !settings["session"]["spectate-skip-battle"].Bool();
		battlesLabel->setText(battlesText());
		logGlobal->info("Observer: battles that begin from now on are %s", settings["session"]["spectate-skip-battle"].Bool() ? "skipped" : "watched");
		return;
	}
	logGlobal->debug("Observer bar clicked at %d,%d (bar at %d,%d)", cursorPosition.x, cursorPosition.y, pos.x, pos.y);
	if(pauseArea.isInside(local))
		ask(paused ? 0 : 1, 0, -1);
	else if(stepArea.isInside(local) && paused)
		ask(-1, 1, -1); // one action: the server lets one held request through; OmniAI makes one hero move (the host writes STEP, OmniAI deletes it after) and holds again
}

void ObserverBar::ask(int pause, int steps, int speed)
{
	ObserverControl control;
	control.pause = static_cast<int8_t>(pause);
	control.steps = steps;
	control.speed = speed;
	GAME->server().sendLobbyPack(control);
}

void ObserverBar::writeFlags(bool pausedNow, int stepsTotal)
{
	boost::system::error_code ignored;
	boost::filesystem::create_directories(flagFolder(), ignored);
	if(pausedNow)
		std::ofstream((flagFolder() / "PAUSE").string()).put('1');
	else
	{
		boost::filesystem::remove(flagFolder() / "PAUSE", ignored);
		boost::filesystem::remove(flagFolder() / "STEP", ignored);
	}
	if(pausedNow && stepsTotal > stepsWritten)
		std::ofstream((flagFolder() / "STEP").string()).put('1');
	stepsWritten = stepsTotal;
}

void ObserverBar::setPaused(bool on)
{
	paused = on;
	pauseLabel->setText(paused ? "Resume" : "Pause");
	logGlobal->info("Observer: the game is %s", paused ? "paused" : "running");
}

void ObserverBar::mouseMoved(const Point & cursorPosition, const Point & lastUpdateDistance)
{
	const Point local = cursorPosition - pos.topLeft();
	static const std::string battlesHelp = BATTLES_HELP;
	const auto status = ENGINE->statusbar(); // a battle window has its own console, and a window with none has no status bar to write to
	if(!status)
		return;
	static const std::string hostOnlyHelp = HOST_ONLY_HELP;
	static const std::string hostSpeedHelp = HOST_SPEED_HELP;
	if(!canPause && (pauseArea.isInside(local) || stepArea.isInside(local) || speedArea.isInside(local)))
		status->write(hostOnlyHelp);
	else
		status->clearIfMatching(hostOnlyHelp);
	if(canPause && !canSetSpeed && speedArea.isInside(local))
		status->write(hostSpeedHelp);
	else
		status->clearIfMatching(hostSpeedHelp);
	if(battlesArea.isInside(local))
		status->write(battlesHelp);
	else
		status->clearIfMatching(battlesHelp);
}

void ObserverBar::hover(bool on)
{
	if(!on && ENGINE->statusbar())
	{
		ENGINE->statusbar()->clearIfMatching(HOST_ONLY_HELP);
		ENGINE->statusbar()->clearIfMatching(HOST_SPEED_HELP);
		ENGINE->statusbar()->clearIfMatching(BATTLES_HELP);
	}
}

void ObserverBar::tick(uint32_t msPassed)
{
	// the watch console's p and Enter write and remove the same PAUSE file: the bar follows it twice a second, so either control pauses the whole game
	// S704: what the server last said about the pause, the steps and the speed (ObserverState): every observer's bar follows it, and the host's makes OmniAI's flag
	// files match
	// a new bar asks once for the pause and speed everyone shares, so an observer who joins a paused game shows it; the host's bar also gives the game its
	// speed, so that every observer starts at the same one. Not in the constructor: the bar is built while the game is still starting, and nothing is sent then
	if(ownsFlags && !askedForState && GAME->server().getState() == EClientState::GAMEPLAY)
	{
		askedForState = true;
		ask(-1, 0, isHost ? static_cast<int>(settings["adventure"]["enemyMoveTime"].Float()) : -1);
	}
	// a person took or left a seat: Pause and Step grey or come back
	const bool mayNow = DmbObserverPause::mayPause(isHost, DmbObserverPause::seenHumanSeated);
	if(mayNow != canPause)
	{
		canPause = mayNow;
		showWhoControls();
		redraw();
		logGlobal->info("Observer: Pause and Step are %s, the speed is %s", canPause ? "this watcher's" : "the host's", canSetSpeed ? "this watcher's" : "the host's");
	}
	const bool seenPaused = DmbObserverPause::seenPaused;
	const int seenSteps = DmbObserverPause::seenStepsTotal;
	const int seenSpeed = DmbObserverPause::seenSpeedMs;
	const bool changed = seenPaused != paused || seenSteps != stepsWritten;
	if(seenPaused != paused)
		setPaused(seenPaused);
	if(isHost && changed)
		writeFlags(seenPaused, seenSteps);
	else if(!isHost)
		stepsWritten = seenSteps;
	if(isHost)
	{
		// the host's own setting and the shared speed are one choice: changed in System Options, it is asked of the server as a click on the bar is
		const int own = static_cast<int>(settings["adventure"]["enemyMoveTime"].Float());
		if(own != hostSetting)
		{
			hostSetting = own;
			if(ownsFlags && own >= 0 && own != seenSpeed)
				ask(-1, 0, own);
		}
	}
	if(seenSpeed >= 0 && seenSpeed != shownSpeed)
	{
		shownSpeed = seenSpeed;
		if(isHost && ownsFlags)
		{
			Settings entry = settings.write["adventure"]["enemyMoveTime"];
			entry->Float() = seenSpeed;
			hostSetting = seenSpeed;
		}
		speedLabel->setText(speedText(seenSpeed));
		logGlobal->info("Observer: enemy hero speed %d ms a tile", seenSpeed);
	}
	sinceFlagCheck += msPassed;
	if(isHost && sinceFlagCheck >= 500)
	{
		// the watch console's p and Enter write and remove the same PAUSE file (above, "the bar follows it"): the host's bar asks the server for it, so either control pauses the game for every observer
		sinceFlagCheck = 0;
		boost::system::error_code ignored;
		const bool flag = boost::filesystem::exists(flagFolder() / "PAUSE", ignored);
		if(flag != paused)
			ask(flag ? 1 : 0, 0, -1);
	}
	const auto * callback = GAME->interface() ? GAME->interface()->cb.get() : nullptr;
	if(!callback)
		return;
	const int day = callback->getCalendar().getCurrentDay();
	if(day != shownDay)
	{
		shownDay = day;
		dayLabel->setText("Day " + std::to_string(day));
	}
}
