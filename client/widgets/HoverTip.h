/*
 * HoverTip.h, part of VCMI engine (Dead Man's Boots)
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../GameEngine.h"
#include "../gui/CIntObject.h"
#include "../render/Canvas.h"
#include "../render/Colors.h"
#include "../render/IFont.h"
#include "../render/IRenderHandler.h"
#include "../windows/CMessage.h"

#include <chrono>

/// DMB: the lobby has no status bar, so the hover text that every button and hover area writes to it showed
/// nowhere, and the tab's settings had only their right-click popups (K, October 1st: "the mapgen tooltips"). This is
/// the tab's own status bar: a box beside the pointer with the control's name and, where the tab knows one, what it
/// does. Like CGStatusBar it is the engine's status bar while it is active, which is while the tab is shown.
/// Also used by a window that lies over the adventure map's status bar (Host Controls).
class HoverTip : public CIntObject, public IStatusBar, public std::enable_shared_from_this<HoverTip>
{
	static constexpr int WRAP_WIDTH = 300;
	/// K, October 1st: "the tooltip should only show up after a second, if the mouse doesn't move after it stops on a
	/// button/text/bar". Any movement hides the box and starts the wait again, so it is never drawn while the pointer moves.
	static constexpr std::chrono::milliseconds STILL_FOR{1000};

	std::string title;
	std::string body;
	std::function<std::string(const std::string &)> bodyOf;
	const CIntObject * keepInside;
	Point lastCursor{-1, -1};
	std::chrono::steady_clock::time_point movedAt = std::chrono::steady_clock::now();
	bool shown = false;

	/// The box is wanted (a control is named and the pointer has rested a second) or not; leaving the wanted state clears
	/// the box's place on the screen once.
	void settle()
	{
		const Point cursor = ENGINE->getCursorPosition();
		const auto now = std::chrono::steady_clock::now();
		if(!(cursor == lastCursor))
		{
			lastCursor = cursor;
			movedAt = now;
			hideBox();
		}
		else if(!shown && !title.empty() && now - movedAt >= STILL_FOR)
		{
			shown = true;
		}
	}

	void hideBox()
	{
		if(!shown)
			return;
		shown = false;
		redraw();
	}

public:
	/// `keepInside`: the window the box stays in; a box that reached past a window's edge would leave its trace there, as only the window draws itself again.
	/// Without it the box stays in the window two levels up (the lobby round a tab)
	HoverTip(const Rect & area, std::function<std::string(const std::string &)> lookup, const CIntObject * keepInside = nullptr)
		: CIntObject(0, area.topLeft())
		, bodyOf(std::move(lookup))
		, keepInside(keepInside)
	{
		pos = area;
		setRedrawParent(true);
	}

	void write(const std::string & text) override
	{
		logGlobal->debug("Hover box: '%s'", text);
		if(text == title)
			return;
		title = text;
		body = title.empty() ? std::string() : bodyOf(title);
		// the wait is on the pointer being still, not on the text: a control that names itself again under a still
		// pointer is shown as soon as the second is up
		shown = false;
		redraw();
	}

	void clear() override
	{
		write({});
	}

	void clearIfMatching(const std::string & testedText) override
	{
		if(title == testedText)
			clear();
	}

	void setEnteringMode(bool on) override {}
	void setEnteredText(const std::string & text) override {}

	void activate() override
	{
		logGlobal->debug("Hover box: the tab's status bar");
		ENGINE->setStatusbar(shared_from_this());
		CIntObject::activate();
	}

	void deactivate() override
	{
		ENGINE->setStatusbar(nullptr);
		title.clear();
		body.clear();
		shown = false;
		CIntObject::deactivate();
	}

	/// every frame, after the labels: a CLabel redraws itself each frame, which would paint its text over a box drawn once
	void show(Canvas & to) override
	{
		settle();
		showAll(to);
	}

	void showAll(Canvas & to) override
	{
		if(title.empty() || !shown)
			return;
		const auto font = ENGINE->renderHandler().loadFont(FONT_SMALL);
		std::vector<std::string> lines;
		if(!body.empty())
			lines = CMessage::breakText(body, WRAP_WIDTH, FONT_SMALL);
		const int lineHeight = static_cast<int>(font->getLineHeight());
		int width = static_cast<int>(font->getStringWidth(title));
		for(const auto & line : lines)
			width = std::max(width, static_cast<int>(font->getStringWidth(line)));
		const int height = lineHeight * (1 + static_cast<int>(lines.size())) + (lines.empty() ? 0 : 4);
		const Point pad(7, 5);
		Rect box(0, 0, width + 2 * pad.x, height + 2 * pad.y);

		// beside the pointer, below it, and inside the lobby window (the tab's own rectangle is empty: its parts
		// are placed in the window's coordinates): above the pointer when there is no room below
		const Rect window = keepInside ? keepInside->pos : parent && parent->parent ? parent->parent->pos : Rect(Point(0, 0), ENGINE->screenDimensions());
		const Point cursor = ENGINE->getCursorPosition();
		box.x = std::clamp(cursor.x + 14, window.x, std::max(window.x, window.x + window.w - box.w));
		box.y = cursor.y + 22;
		if(box.y + box.h > window.y + window.h)
			box.y = std::max(window.y, cursor.y - box.h - 8);

		to.drawColor(box, ColorRGBA(8, 12, 40, 255));
		to.drawBorder(box, ColorRGBA(201, 165, 74));
		Point at(box.x + pad.x, box.y + pad.y);
		to.drawText(at, FONT_SMALL, Colors::YELLOW, ETextAlignment::TOPLEFT, title);
		at.y += lineHeight + 4;
		for(const auto & line : lines)
		{
			to.drawText(at, FONT_SMALL, Colors::WHITE, ETextAlignment::TOPLEFT, line);
			at.y += lineHeight;
		}
	}
};
