/*
 * HostControlsWindow.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "HostControlsWindow.h"

#include "GUIClasses.h"

#include "../CServerHandler.h"
#include "../Client.h"
#include "../GameEngine.h"
#include "../GameInstance.h"
#include "../gui/MenuColour.h"
#include "../gui/Shortcut.h"
#include "../gui/WindowHandler.h"
#include "../render/Colors.h"
#include "../render/Graphics.h"
#include "../render/IFont.h"
#include "../render/IRenderHandler.h"
#include "../widgets/Buttons.h"
#include "../widgets/GraphicalPrimitiveCanvas.h"
#include "../widgets/HoverTip.h"
#include "../widgets/Images.h"
#include "../widgets/MiscWidgets.h"
#include "../widgets/TextControls.h"

#include "../../lib/CConfigHandler.h"
#include "../../lib/CPlayerState.h"
#include "../../lib/DmbSeatColours.h"
#include "../../lib/GameLibrary.h"
#include "../../lib/gameState/CGameState.h"
#include "../../lib/networkPacks/DmbRejoin.h"
#include "../../lib/texts/CGeneralTextHandler.h"
#include "../../lib/texts/MetaString.h"
#include "../../lib/texts/TextOperations.h"

namespace
{
constexpr int WIDTH = 612; // S751: a row can have three buttons beside "lost the connection"
// S742 (K, December 24th: "OPEN SEAT BUTTON IS OUT OF LINE WITH SEAT UI BAR ELEMENT"): a seat's bar is as high as its buttons (32) with the same space above
// and below, and what stands in it keeps the same distance to both ends
constexpr int MARGIN = 20;
constexpr int BAR = 38;
constexpr int ROW = BAR + 4;
constexpr int INSET = 12;
constexpr int BUTTON_GAP = 6;
constexpr int NAME_LEFT = 130;
constexpr int HEADER_ABOVE = 28; // from the end of the part above to the middle of a heading
constexpr int HEADER_BELOW = 14; // from there to what it heads
constexpr int JOIN_TOP = 52;
constexpr int JOIN_HEIGHT = 24;
constexpr int SEATS_TOP = JOIN_TOP + JOIN_HEIGHT + HEADER_ABOVE + HEADER_BELOW;

/// S742, D4: a line with a name in it as wide as `room` allows: the name gives way, with three dots, and the words round it always stand whole
std::string fitted(const std::string & name, int room, const std::function<std::string(const std::string &)> & line)
{
	const auto & font = ENGINE->renderHandler().loadFont(FONT_SMALL);
	const auto fits = [&font, room](const std::string & shown) { return static_cast<int>(font->getStringWidth(shown)) <= room; };
	if(fits(line(name)))
		return line(name);
	std::string part = name;
	do
	{
		TextOperations::trimRightUnicode(part);
		boost::algorithm::trim_right(part);
	}
	while(!part.empty() && !fits(line(part + "...")));
	return line(part + "...");
}

std::string text(const std::string & key)
{
	return LIBRARY->generaltexth->translate("vcmi.dmb.hostControls." + key);
}
}

HostControlsWindow::HostControlsWindow()
	: CWindowObject(BORDERED)
{
	build();
	center();
}

std::vector<HostControlsWindow::Watcher> HostControlsWindow::watchers() const
{
	const auto & server = GAME->server();
	std::vector<Watcher> result;
	for(const auto & entry : server.playerNames)
	{
		if(entry.second.connection == server.hostClientId)
			continue;
		const bool seated = std::any_of(server.si->playerInfos.begin(), server.si->playerInfos.end(), [&entry](const auto & seat) { return seat.second.connectedPlayerIDs.count(entry.first) != 0; });
		if(!seated)
			result.push_back({static_cast<int32_t>(entry.second.connection), entry.second.name});
	}
	return result;
}

void HostControlsWindow::build()
{
	OBJECT_CONSTRUCTION;
	labels.clear();
	frames.clear();
	giveButtons.clear();
	wholeNames.clear();
	explained.clear();
	if(hoverTip)
		ENGINE->setStatusbar(nullptr); // built again while it is open: the engine lets go of the old box
	hoverTip.reset();

	const auto & server = GAME->server();
	const auto people = watchers();
	std::vector<PlayerColor> seats;
	for(const auto & seat : server.si->playerInfos)
	{
		const auto * state = server.client ? server.client->gameInfo().tryGetPlayerState(seat.first) : nullptr;
		if(state && state->status == EPlayerStatus::INGAME)
			seats.push_back(seat.first);
	}

	const int watchTop = SEATS_TOP + static_cast<int>(seats.size()) * ROW - (ROW - BAR) + HEADER_ABOVE;
	pos.w = WIDTH;
	pos.h = watchTop + 90;
	background = std::make_shared<FilledTexturePlayerColored>(Rect(0, 0, pos.w, pos.h));
	background->setPlayerColor(menuColour());

	labels.push_back(std::make_shared<CLabel>(pos.w / 2, 26, FONT_BIG, ETextAlignment::CENTER, Colors::YELLOW, text("title")));

	const auto joinHelp = CButton::tooltip(LIBRARY->generaltexth->translate("vcmi.otherOptions.allowJoin.hover"), LIBRARY->generaltexth->translate("vcmi.otherOptions.allowJoin.help"));
	mayJoin = std::make_shared<CToggleButton>(Point(MARGIN, JOIN_TOP), AnimationPath::builtin("sysopchk.def"), joinHelp, [](bool on)
	{
		Settings entry = settings.write["server"]["allowJoin"];
		entry->Bool() = on;
		JoinPolicy policy;
		policy.allowJoin = on;
		policy.allowRejoin = true;
		GAME->server().sendLobbyPack(policy);
	});
	mayJoin->setSelectedSilent(settings["server"]["allowJoin"].Bool());
	labels.push_back(std::make_shared<CLabel>(60, JOIN_TOP + JOIN_HEIGHT / 2, FONT_MEDIUM, ETextAlignment::CENTERLEFT, Colors::WHITE, LIBRARY->generaltexth->translate("vcmi.otherOptions.allowJoin.hover")));

	labels.push_back(std::make_shared<CLabel>(MARGIN, SEATS_TOP - HEADER_BELOW, FONT_MEDIUM, ETextAlignment::CENTERLEFT, Colors::YELLOW, text("seats")));
	int y = SEATS_TOP;
	const int barEnd = pos.w - MARGIN - INSET;
	// a button of a bar: in its middle, its right edge at `right`; the place left of it for the next one is returned
	const auto placeButton = [this](const std::shared_ptr<CButton> & button, int right, int barTop)
	{
		button->moveBy(Point(right - button->pos.w, barTop + (BAR - button->pos.h) / 2));
		giveButtons.push_back(button);
		return right - button->pos.w - BUTTON_GAP;
	};
	for(const PlayerColor & seat : seats)
	{
		const auto & info = server.si->playerInfos.at(seat);
		// this kind of box draws one pixel less than its size to the right and below
		frames.push_back(std::make_shared<TransparentFilledRectangle>(Rect(MARGIN, y, pos.w - 2 * MARGIN + 1, BAR + 1), ColorRGBA(0, 0, 0, 75), ColorRGBA(128, 100, 75)));
		labels.push_back(std::make_shared<CLabel>(MARGIN + INSET, y + BAR / 2, FONT_MEDIUM, ETextAlignment::CENTERLEFT, graphics->playerColors[seat.getNum()], DmbSeatColours::name(seat)));
		const auto waited = server.client->seatsWaiting.find(seat);
		const bool waits = waited != server.client->seatsWaiting.end();
		// the running game's own list has the names the turn bars show (S323: the computer's kind); the lobby's still says "Computer" until somebody comes or goes
		const auto & playing = server.client->gameState().getStartInfo()->playerInfos;
		const auto known = playing.find(seat);
		const bool inactive = known != playing.end() && known->second.inactive; // S751
		const std::string who = inactive ? text("nobodyPlays") : waits ? waited->second : (known != playing.end() ? known->second.name : info.name);
		const auto line = [waits](const std::string & name)
		{
			if(!waits)
				return name;
			MetaString dropped;
			dropped.appendRawString(text("waits"));
			dropped.replaceRawString(name);
			return dropped.toString(&GAME->translator());
		};
		const bool canGive = info.isControlledByAI() && !people.empty();
		int right = barEnd;
		if(canGive)
		{
			auto give = std::make_shared<CButton>(Point(0, 0), AnimationPath::builtin("settingsWindow/button80"), CButton::tooltip(text("give"), text("give.help")),
				[this, seat]() { giveSeat(seat); });
			give->setTextOverlay(text("give"), FONT_SMALL, Colors::YELLOW);
			right = placeButton(give, right, y);
		}
		if(waits || inactive)
		{
			auto computer = std::make_shared<CButton>(Point(0, 0), AnimationPath::builtin("settingsWindow/button80"), CButton::tooltip(text("computer"), text("computer.help")),
				[this, seat]() { letComputerPlay(seat); });
			computer->setTextOverlay(text("computer"), FONT_SMALL, Colors::YELLOW);
			right = placeButton(computer, right, y);
		}
		if(info.isControlledByAI() && !inactive)
		{
			// S751 (K, December 24th: "there should also be an option to let the seat go cold/inactive (no ai or player)")
			auto nobody = std::make_shared<CButton>(Point(0, 0), AnimationPath::builtin("settingsWindow/button80"), CButton::tooltip(text("inactive"), text("inactive.help")),
				[this, seat]() { leaveInactive(seat); });
			nobody->setTextOverlay(text("inactive"), FONT_SMALL, Colors::YELLOW);
			const bool somebodyGoesOn = std::any_of(seats.begin(), seats.end(), [&](const PlayerColor & other)
			{
				const auto theirs = playing.find(other);
				return other != seat && !server.client->seatsWaiting.count(other) && (theirs == playing.end() || !theirs->second.inactive);
			});
			nobody->block(!somebodyGoesOn);
			right = placeButton(nobody, right, y);
		}
		// the room beside this row's own buttons (or to the end of the bar); a name that had to give way is whole on hover and on a right click
		const int room = right - NAME_LEFT;
		const std::string shown = fitted(who, room, line);
		labels.push_back(std::make_shared<CLabel>(NAME_LEFT, y + BAR / 2, FONT_SMALL, ETextAlignment::CENTERLEFT, Colors::WHITE, shown));
		if(shown != line(who))
		{
			wholeNames.push_back(std::make_shared<LRClickableAreaWText>(Rect(NAME_LEFT, y + 2, room, BAR - 4), DmbSeatColours::name(seat), line(who)));
			explained[DmbSeatColours::name(seat)] = line(who);
		}
		y += ROW;
	}

	labels.push_back(std::make_shared<CLabel>(MARGIN, watchTop, FONT_MEDIUM, ETextAlignment::CENTERLEFT, Colors::YELLOW, text("watching")));
	std::string names;
	for(const auto & person : people)
		names += (names.empty() ? "" : ", ") + fitted(person.name, pos.w - 130, [](const std::string & name) { return name; });
	std::string wholeWatchers;
	for(const auto & person : people)
		wholeWatchers += (wholeWatchers.empty() ? "" : ", ") + person.name;
	if(wholeWatchers != names)
	{
		wholeNames.push_back(std::make_shared<LRClickableAreaWText>(Rect(MARGIN, watchTop + HEADER_BELOW - 2, pos.w - 130, 60), text("watching"), wholeWatchers));
		explained[text("watching")] = wholeWatchers;
	}
	watching = std::make_shared<CTextBox>(names.empty() ? text("nobody") : names, Rect(MARGIN, watchTop + HEADER_BELOW - 2, pos.w - 130, 60), 0, FONT_SMALL, ETextAlignment::TOPLEFT, Colors::WHITE);

	// its gold border is one pixel outside it: the border ends where the bars end
	closeButton = std::make_shared<CButton>(Point(pos.w - MARGIN - 65, pos.h - 50), AnimationPath::builtin("IOKAY.DEF"), CButton::tooltip(), [this]() { close(); }, EShortcut::GLOBAL_RETURN);
	closeButton->setBorderColor(Colors::METALLIC_GOLD);

	for(const std::string key : {"give", "computer", "inactive"})
	{
		const std::string help = text(key + ".help"); // "{Name}" and a blank line, then what it does: the box has the name already
		const auto close = help.find('}');
		explained[text(key)] = boost::algorithm::trim_copy(close == std::string::npos ? help : help.substr(close + 1));
	}
	// the last thing built, so that it is drawn over everything
	hoverTip = std::make_shared<HoverTip>(Rect(0, 0, pos.w, pos.h), [this](const std::string & hover)
	{
		const auto found = explained.find(hover);
		return found == explained.end() ? std::string() : found->second;
	}, this);
	if(isActive())
		ENGINE->setStatusbar(hoverTip);
}

bool HostControlsWindow::canOpen()
{
	const auto & server = GAME->server();
	return server.isHost() && server.client;
}

void HostControlsWindow::open()
{
	if(canOpen() && ENGINE->windows().findWindows<HostControlsWindow>().empty())
		ENGINE->windows().createAndPushWindow<HostControlsWindow>();
}

void HostControlsWindow::letComputerPlay(const PlayerColor & seat)
{
	SeatDroppedAnswer reply;
	reply.player = seat;
	reply.computerPlays = true;
	logNetwork->info("S611: the host chose Let The Computer Play for seat %s in Host Controls", seat.toString());
	GAME->server().sendLobbyPack(reply); // the page follows when the server says who plays the seat now
}

void HostControlsWindow::leaveInactive(const PlayerColor & seat)
{
	SeatDroppedAnswer reply;
	reply.player = seat;
	reply.inactive = true;
	logNetwork->info("S751: the host makes seat %s inactive in Host Controls", seat.toString());
	GAME->server().sendLobbyPack(reply); // the page follows when the server says so
}

void HostControlsWindow::giveSeat(const PlayerColor & seat)
{
	const auto people = watchers();
	const auto offer = [seat, people](int index)
	{
		if(index < 0 || index >= static_cast<int>(people.size()))
			return;
		AssignSeat assign;
		assign.spectator = people[index].connection;
		assign.seat = seat;
		GAME->server().sendLobbyPack(assign);
	};
	if(people.size() == 1)
	{
		offer(0);
		return;
	}
	std::vector<std::string> names;
	for(const auto & person : people)
		names.push_back(person.name);
	MetaString question;
	question.appendRawString(text("who"));
	question.replaceRawString(DmbSeatColours::name(seat));
	ENGINE->windows().createAndPushWindow<CObjectListWindow>(names, nullptr, text("title"), question.toString(&GAME->translator()), offer);
}

void HostControlsWindow::refresh()
{
	const Point middle(pos.x + pos.w / 2, pos.y + pos.h / 2);
	build();
	moveTo(Point(middle.x - pos.w / 2, middle.y - pos.h / 2));
	ENGINE->windows().totalRedraw();
}
