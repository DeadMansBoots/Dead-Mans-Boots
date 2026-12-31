/*
 * ChatChip.cpp, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#include "StdInc.h"
#include "ChatChip.h"

#include "../CServerHandler.h"
#include "../GameChatHandler.h"
#include "../GameEngine.h"
#include "../GameInstance.h"
#include "../gui/WindowHandler.h"
#include "render/Canvas.h"
#include "../render/Colors.h"
#include "../widgets/GraphicalPrimitiveCanvas.h"
#include "../widgets/TextControls.h"
#include "../windows/ChatConsoleWindow.h"

#include "../../lib/GameLibrary.h"
#include "../../lib/texts/CGeneralTextHandler.h"

namespace
{
const int CHIP_W = 124;
const int CHIP_H = 22;
}

ChatChip::ChatChip(const Rect & area, bool onlyWhileOpen)
	: onlyWhileOpen(onlyWhileOpen)
{
	OBJECT_CONSTRUCTION;
	mapArea = area;
	// November 4th: the minimized box sits offset from the corner garnish (the gold frill and the red orb): right of them, above the frame's bottom line
	pos = Rect(area.x + 40, area.y + area.h - CHIP_H - 4, CHIP_W, CHIP_H);
	ChatConsoleWindow::chipArea = chipShown() ? pos : Rect();
	// the player's mockup (October 22nd): a framed box in the screen frame's red rail: a red band, a thin gold line, a plum fill. The band is drawn in show(), in the
	// colour of the player whose screen it is now: in a hot seat game one chip serves every player (S302)
	const ColorRGBA gold(232, 204, 120, 255);
	const ColorRGBA plum(44, 10, 48, 255);
	frame = std::make_shared<TransparentFilledRectangle>(Rect(1, 2, CHIP_W - 2, CHIP_H - 4), plum, gold, 1);
	label = std::make_shared<CLabel>(8, CHIP_H / 2, FONT_SMALL, ETextAlignment::CENTERLEFT, Colors::YELLOW, "");
	// the badge: a round disc, dark red inside a gold ring (the player's mockup), drawn as one-pixel rows: a gold disc of radius 8, a dark red one of radius 6 on it
	const int centreX = CHIP_W - 15;
	const int centreY = CHIP_H / 2;
	for(const auto & [radius, colour] : {std::pair<int, ColorRGBA>(8, gold), std::pair<int, ColorRGBA>(6, ColorRGBA(140, 20, 20, 255))})
		for(int dy = -radius; dy <= radius; ++dy)
		{
			// a filled box draws one pixel less than its rectangle in each direction: a one-pixel row is a rectangle of height 2
			const int half = static_cast<int>(std::sqrt(static_cast<double>(radius * radius - dy * dy) + 0.5));
			badgeParts.push_back(std::make_shared<TransparentFilledRectangle>(Rect(centreX - half, centreY + dy, 2 * half + 2, 2), colour));
		}
	badgeLabel = std::make_shared<CLabel>(CHIP_W - 15, CHIP_H / 2, FONT_SMALL, ETextAlignment::CENTER, Colors::WHITE, "");
	addUsedEvents(LCLICK | TIME);
	refreshLabel();
}

void ChatChip::refreshLabel()
{
	const int unread = GAME->server().getGameChat().getUnreadLines();
	const int channel = static_cast<int>(ChatConsoleWindow::currentChannel);
	if(unread == shownUnread && channel == shownChannel)
		return;
	shownUnread = unread;
	shownChannel = channel;
	// "Chat <channel>" and a red badge with the number of lines not yet read (the player's mockup)
	const char * key = ChatConsoleWindow::currentChannel == EChatChannel::TEAM ? "vcmi.chat.channel.team" : ChatConsoleWindow::currentChannel == EChatChannel::SPECTATORS ? "vcmi.chat.channel.spectators" : "vcmi.chat.channel.all";
	label->setText(LIBRARY->generaltexth->translate("vcmi.chat.window.title") + " " + LIBRARY->generaltexth->translate(key));
	for(auto & part : badgeParts)
		part->setEnabled(unread > 0);
	badgeLabel->setEnabled(unread > 0);
	badgeLabel->setText(std::to_string(std::min(unread, 99)));
}

void ChatChip::showAll(Canvas & to)
{
	show(to);
}

void ChatChip::show(Canvas & to)
{
	if(chipShown())
	{
		to.drawColorBlended(Rect(pos.x, pos.y, CHIP_W, CHIP_H), ChatConsoleWindow::bandColour());
		CIntObject::showAll(to);
	}
	else if(panel)
		panel->showAll(to); // the chip is not drawn while the console is open, the console (its child) is
}

bool ChatChip::receiveEvent(const Point & position, int eventType) const
{
	// a chip that is not drawn takes no click
	if(!chipShown() && eventType == LCLICK)
		return false;
	return CIntObject::receiveEvent(position, eventType);
}

ChatChip::~ChatChip()
{
	// the adventure map's chip and the battle window's chip take turns: only the one that set the area clears it
	if(ChatConsoleWindow::chipArea.x == pos.x && ChatConsoleWindow::chipArea.y == pos.y && ChatConsoleWindow::chipArea.w == pos.w && ChatConsoleWindow::chipArea.h == pos.h)
		ChatConsoleWindow::chipArea = Rect();
}

void ChatChip::deactivate()
{
	// a hidden panel must not keep the text input: letters would not reach the shortcuts of the window above
	if(panel)
		panel->releaseFocus();
	CIntObject::deactivate();
}

Rect ChatChip::repaintArea() const
{
	if(panel)
		return pos.include(panel->pos);
	return repaintFrames > 0 ? pos.include(closedPanelArea) : pos;
}

void ChatChip::openPanel()
{
	if(panel)
	{
		panel->focusInput();
		return;
	}
	panel = std::make_shared<ChatConsoleWindow>(mapArea, onlyWhileOpen);
	addChild(panel.get(), false);
	panel->focusInput();
}

void ChatChip::closePanel()
{
	if(!panel)
		return;
	closedPanelArea = panel->pos;
	repaintFrames = 6;
	panel->releaseFocus(); // DMB (S717): a panel destroyed with the text focus left the text input on, and E, K and every other letter key did nothing
	removeChild(panel.get(), false);
	panel.reset();
	ENGINE->windows().totalRedraw();
}

void ChatChip::tick(uint32_t)
{
	// this chip is the one that is active now (a battle window has its own): the map ignores clicks where it and its panel are
	ChatConsoleWindow::chipArea = chipShown() ? pos : Rect();
	ChatConsoleWindow::panelArea = panel ? panel->pos : Rect();
	if(repaintFrames > 0)
		--repaintFrames;
	if(ChatConsoleWindow::toggleAsked)
	{
		ChatConsoleWindow::toggleAsked = false;
		if(panel)
			closePanel();
		else
			openPanel();
	}
	if(ChatConsoleWindow::openAsked)
	{
		ChatConsoleWindow::openAsked = false;
		openPanel();
	}
	if(panel && panel->closeRequested())
		closePanel();
	refreshLabel();
}

void ChatChip::clickPressed(const Point &)
{
	ChatConsoleWindow::requestToggle();
}
