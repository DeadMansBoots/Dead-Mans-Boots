/*
 * MenuPreviewMaker.cpp, part of VCMI engine (Dead Man's Boots)
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "MenuPreviewMaker.h"

#include "CServerHandler.h"
#include "GameEngine.h"
#include "GameInstance.h"
#include "gui/CIntObject.h"
#include "gui/Shortcut.h"
#include "gui/WindowHandler.h"
#include "lobby/AISettingsWindow.h"
#include "lobby/CLobbyScreen.h"
#include "lobby/MapGenPreview.h"
#include "lobby/SelectionTab.h"
#include "mainmenu/CMainMenu.h"
#include "render/Canvas.h"
#include "render/CanvasImage.h"
#include "render/IRenderHandler.h"
#include "render/IScreenHandler.h"

#include "../lib/CConfigHandler.h"
#include "../lib/CRandomGenerator.h"
#include "../lib/campaign/CampaignState.h"
#include "../lib/DmbRelease.h"
#include "../lib/MetalTint.h"
#include "../lib/constants/StringConstants.h"
#include "../lib/json/JsonNode.h"
#include "../lib/mapping/CMapInfo.h"
#include "../lib/mapping/ScenarioList.h"
#include "../lib/rmg/CMapGenOptions.h"

void showSeatDroppedWindow(PlayerColor seat, const std::string & name, bool inBattle); // NetPacksClient.cpp: a window of a running game, with two of DMB's metal buttons

namespace
{
constexpr auto LONGEST_RUN = std::chrono::minutes(6); // the launcher waits a little longer than this
constexpr auto LONGEST_STEP = std::chrono::seconds(40);
constexpr auto LONGEST_SETTLING = std::chrono::seconds(8); // a screen that never stands still is taken as it is
constexpr auto BETWEEN_LOOKS = std::chrono::milliseconds(70);

/// the seat whose settings are shown: a computer's, which has every part of the window, and not a blue one, so that the seat's own colour is told from the menus' blue
PlayerColor previewSeat()
{
	PlayerColor shown(0);
	for(const auto & seat : GAME->server().si->playerInfos)
		if(seat.second.isControlledByAI() && (shown == PlayerColor(0) || shown == PlayerColor(1)))
			shown = seat.first;
	return shown;
}
}

MenuPreviewMaker::MenuPreviewMaker(const boost::filesystem::path & folder)
	: folder(folder)
	, begun(Clock::now())
{
	boost::filesystem::create_directories(folder);
	boost::filesystem::remove(folder / "index.json");
	// the lobby the server opens is only waited for: its background pictures were drawn by lot before the seed of a round. Every round makes its own
	steps.push_back({[]() { CMainMenu::openLobby(ESelectionScreen::newGame, true, {}, ELoadMode::NONE, false); }, [this]()
	{
		return lobby() && GAME->server().getState() == EClientState::LOBBY && GAME->server().mi && !GAME->server().mi->isRandomMap;
	}, ""});
	steps.push_back({[this]()
	{
		scenario = GAME->server().mi;
		ENGINE->windows().popWindows(1);
	}, {}, ""});
	planRound("blue", "gold", true);
	for(const auto & name : GameConstants::PLAYER_COLOR_NAMES)
		if(name != std::string("blue"))
			planRound(name, "gold", false);
	for(const auto & name : MetalTint::names())
		if(name != "gold")
			planRound("blue", name, false);
}

std::shared_ptr<CLobbyScreen> MenuPreviewMaker::lobby() const
{
	return ENGINE->windows().topWindow<CLobbyScreen>();
}

void MenuPreviewMaker::setColours() const
{
	// session settings: menuColour() and metalColour() (gui/MenuColour.h) read these before the player's own
	Settings session = settings.write["session"];
	session["menuColour"].String() = menu;
	session["metalColour"].String() = metal;
	ENGINE->renderHandler().remakeGeneratedAssets(); // the art the game makes from the menus' pictures, in the colour set now
}

void MenuPreviewMaker::planRound(const std::string & menuColour, const std::string & metalColour, bool first)
{
	steps.push_back({[this, menuColour, metalColour]()
	{
		menu = menuColour;
		metal = metalColour;
		setColours();
		std::ofstream((this->folder / "progress.txt").c_str(), std::ofstream::binary) << roundsBegun++ << "/" << PlayerColor::PLAYER_LIMIT_I + MetalTint::names().size() - 1;
		CRandomGenerator::getDefault().setSeed(379); // the same background pictures in every round
		ENGINE->windows().createAndPushWindow<CLobbyScreen>(ESelectionScreen::newGame);
		// what the server's lobby gets when the server says who the host is (visitLobbyUpdateState): the buttons' words and the list's rows
		lobby()->toggleMode(true);
		lobby()->updateAfterStateChange();
		GAME->server().selectScenario(ScenarioSelection{ScenarioSelection::EType::MAP, scenario->fileURI}); // the last round left the lobby on a random map
	}, [this]()
	{
		return lobby() && GAME->server().getState() == EClientState::LOBBY && GAME->server().mi && !GAME->server().mi->isRandomMap;
	}, "scenario"});
	if(first)
		screens.push_back({"scenario", "Select A Scenario"});
	steps.push_back({[this]() { planPages(); }, {}, ""}); // planned when the lobby is there: how many generators it has is known only then
}

void MenuPreviewMaker::planPages()
{
	const auto shown = lobby();
	const bool first = base.size() == 1;
	std::deque<Step> pages;
	// the lobby's map is this page's own: a generator's, or VCMI's (the page before may have left the other one on the card)
	const auto randomOf = [](bool generator)
	{
		return [generator]()
		{
			const auto & server = GAME->server();
			return server.mi && server.mi->isRandomMap && server.si->mapGenOptions && server.si->mapGenOptions->getExternalGenerator().empty() != generator;
		};
	};
	const auto add = [&](const std::string & id, const std::string & title, const std::function<void()> & act, const std::function<bool()> & ready)
	{
		pages.push_back({act, ready, id});
		if(first)
			screens.push_back({id, title});
	};
	const auto names = shown->generatorNames();
	for(size_t i = 0; i < names.size(); ++i)
		add("generator" + std::to_string(i + 1), names[i].first, [this, i]() { lobby()->showPreviewPage(CLobbyScreen::EPreviewPage::RANDOM_MAP, i + 1); }, names[i].second ? std::function<bool()>(randomOf(true)) : std::function<bool()>());
	add("random", "Random Map", [this]() { lobby()->showPreviewPage(CLobbyScreen::EPreviewPage::RANDOM_MAP, 0); }, randomOf(false));
	add("advanced", "Advanced Options", [this]() { lobby()->showPreviewPage(CLobbyScreen::EPreviewPage::ADVANCED_OPTIONS, 0); }, {});
	add("seat", "Seat Settings", []() { ENGINE->windows().createAndPushWindow<AISettingsWindow>(previewSeat()); }, {});
	add("turns", "Turn Options", [this]()
	{
		ENGINE->windows().popWindows(1);
		lobby()->showPreviewPage(CLobbyScreen::EPreviewPage::TURN_OPTIONS, 0);
	}, {});
	add("multiplayer", "Multiplayer", []()
	{
		ENGINE->windows().popWindows(1);
		ENGINE->windows().createAndPushWindow<CMultiMode>(ESelectionScreen::newGame);
	}, {});
	add("hotseat", "Hot Seat", []()
	{
		ENGINE->windows().popWindows(1);
		ENGINE->windows().createAndPushWindow<CMultiPlayers>(CMultiMode::getPlayersNames(), ESelectionScreen::newGame, true, ELoadMode::MULTI, EShortcut::MAIN_MENU_HOTSEAT);
	}, {});
	add("campaigns", "Campaign List", [this]()
	{
		ENGINE->windows().popWindows(1);
		ENGINE->windows().createAndPushWindow<CLobbyScreen>(ESelectionScreen::campaignList);
		lobby()->toggleMode(true); // reads the list; the chosen campaign goes to the server and comes back to the card
	}, [this]()
	{
		return lobby() && (lobby()->tabSel->getSelection().type == ScenarioSelection::EType::NONE || (GAME->server().mi && GAME->server().mi->campaign));
	});
	if(menu == "blue") // a game's own windows have the player's colour, not the menu colour: only the metal changes here
		add("in-game", "In A Game: A Player Drops", []()
		{
			ENGINE->windows().popWindows(1);
			showSeatDroppedWindow(PlayerColor(0), "", false);
		}, {});
	pages.push_back({[]() { ENGINE->windows().popWindows(1); }, {}, ""});
	// the next round's lobby cannot show a campaign: the scenario is the server's map again before it opens
	pages.push_back({[this]() { GAME->server().selectScenario(ScenarioSelection{ScenarioSelection::EType::MAP, scenario->fileURI}); }, [this]()
	{
		return GAME->server().mi && GAME->server().mi->mapHeader && GAME->server().mi->fileURI == scenario->fileURI;
	}, ""});
	steps.insert(steps.begin(), pages.begin(), pages.end());
}

std::vector<ColorRGBA> MenuPreviewMaker::frame(const std::string & id) const
{
	// the main menu behind the window can move or be another picture each time (Tides of War's is): only the window itself is the screen's own, and
	// what is round it stays as the first round had it. A window of a running game lies on the map, which does not change
	const auto before = base.find(id);
	const auto window = ENGINE->windows().topWindow<CIntObject>();
	const bool windowOnly = before != base.end() && window && id != "in-game";
	const auto lobbies = ENGINE->windows().findWindows<CLobbyScreen>();
	const Rect own = !lobbies.empty() ? lobbies.back()->pos : window ? window->pos : Rect(); // Seat Settings lies on the lobby, whose colour changes with it
	const Point size = ENGINE->screenDimensions();
	const Canvas screen = ENGINE->screenHandler().getScreenCanvas();
	std::vector<ColorRGBA> pixels;
	pixels.reserve(static_cast<size_t>(size.x) * size.y);
	for(int y = 0; y < size.y; ++y)
		for(int x = 0; x < size.x; ++x)
			pixels.push_back(windowOnly && !own.isInside(Point(x, y)) ? before->second[pixels.size()] : screen.getPixel(Point(x, y)));
	return pixels;
}

void MenuPreviewMaker::save(const std::string & id, const std::vector<ColorRGBA> & now)
{
	const Point size = ENGINE->screenDimensions();
	const bool isBase = menu == "blue" && metal == "gold";
	const auto file = folder / (id + (isBase ? "" : metal == "gold" ? "-menu-" + menu : "-metal-" + metal) + ".png");
	const auto & before = base[id];
	auto picture = ENGINE->renderHandler().createImage(size, CanvasScalingPolicy::IGNORE);
	size_t changed = 0;
	{
		Canvas canvas = picture->getCanvas();
		for(size_t i = 0; i < now.size(); ++i)
			if(isBase || !(now[i] == before[i]))
			{
				canvas.drawPoint(Point(static_cast<int>(i % size.x), static_cast<int>(i / size.x)), ColorRGBA(now[i].r, now[i].g, now[i].b, 255));
				++changed;
			}
	}
	boost::system::error_code ec;
	boost::filesystem::remove(file, ec);
	if(changed > 0)
	{
		picture->exportBitmap(file);
		bytes += boost::filesystem::file_size(file, ec);
	}
	if(isBase)
		base[id] = now;
	else if(changed > 0)
		for(auto & screen : screens)
			if(screen.id == id)
				(metal == "gold" ? screen.menu : screen.metal) = true;
	logGlobal->info("Menu preview: %s, menu %s, metal %s: %d of %d pixels", id, menu, metal, static_cast<int>(changed), static_cast<int>(now.size()));
}

void MenuPreviewMaker::writeIndex()
{
	JsonNode index;
	index["release"].String() = DMB_RELEASE_TEXT;
	index["width"].Integer() = ENGINE->screenDimensions().x;
	index["height"].Integer() = ENGINE->screenDimensions().y;
	index["seconds"].Integer() = std::chrono::duration_cast<std::chrono::seconds>(Clock::now() - begun).count();
	index["bytes"].Integer() = static_cast<si64>(bytes);
	for(const auto & screen : screens)
	{
		JsonNode entry;
		entry["id"].String() = screen.id;
		entry["title"].String() = screen.title;
		entry["menu"].Bool() = screen.menu;
		entry["metal"].Bool() = screen.metal;
		index["screens"].Vector().push_back(entry);
	}
	std::ofstream out((folder / "index.json").c_str(), std::ofstream::binary);
	out << index.toString();
}

void MenuPreviewMaker::finish(const std::string & problem)
{
	if(problem.empty())
	{
		writeIndex();
		logGlobal->info("Menu preview: done, %d bytes", static_cast<int>(bytes));
	}
	else
		logGlobal->error("Menu preview: %s; the set is not complete", problem);
	GAME->onShutdownRequested(false);
	throw GameShutdownException(); // never reached: the line above throws
}

void MenuPreviewMaker::update()
{
	const auto now = Clock::now();
	if(now - begun > LONGEST_RUN)
		finish("the run took too long");
	if(steps.empty())
		finish("");
	if(!running)
	{
		running = true;
		stepStart = lastLook = now;
		lastFrame.clear();
		const Step current = steps.front(); // a copy: the act may plan new steps
		steps.pop_front();
		current.act();
		steps.push_front({{}, current.ready, current.picture});
		if(!current.ready && current.picture.empty())
		{
			steps.pop_front();
			running = false;
		}
		return;
	}
	const Step & current = steps.front();
	if(current.ready && !current.ready())
	{
		if(now - stepStart > LONGEST_STEP)
			finish("the screen '" + current.picture + "' did not come");
		lastLook = now;
		return;
	}
	if(!current.picture.empty() && MapGenPreview::waiting() && now - stepStart < LONGEST_STEP)
	{
		lastFrame.clear(); // the generator's picture of the map is on its way
		return;
	}
	if(!current.picture.empty())
	{
		// taken when two looks a moment apart are the same: a page's preview or list can arrive a little later than the page
		if(now - lastLook < BETWEEN_LOOKS)
			return;
		lastLook = now;
		auto seen = frame(current.picture);
		if(seen != lastFrame && now - stepStart < LONGEST_SETTLING)
		{
			lastFrame = std::move(seen);
			return;
		}
		save(current.picture, seen);
	}
	steps.pop_front();
	running = false;
}
