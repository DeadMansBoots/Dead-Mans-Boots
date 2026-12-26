/*
 * MenuPreviewMaker.h, part of VCMI engine (Dead Man's Boots)
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../lib/Color.h"

#include <deque>

VCMI_LIB_NAMESPACE_BEGIN
class CMapInfo;
VCMI_LIB_NAMESPACE_END

class CLobbyScreen;

/// DMB (S379, K, November 19th: "I want a menu that opens up a preview of each heroes menu screen affected ... dropdowns on the left side for colors should
/// dynamically manipulate the various elements in the pre-rendered screenshot set"): the screenshot set. The launcher starts the game with
/// --menuPreviews FOLDER: no window is shown, nothing of the player's settings is saved, and the game draws each screen the colours change with its own
/// code, once in every menu colour and once in every colour of the metal buttons DMB adds, so the preview shows what the game draws. The base (blue, gold) is a whole picture;
/// every other picture holds only the pixels that differ from it. index.json is written last: without it the set is not complete
class MenuPreviewMaker
{
	struct Step
	{
		std::function<void()> act;
		std::function<bool()> ready; // waited for before the picture (or the next step); empty: at once
		std::string picture; // the screen's id, empty: no picture
	};
	struct Screen
	{
		std::string id;
		std::string title;
		bool menu = false; // some pixel changes with the menu colour
		bool metal = false; // and with the metal colour
	};

	using Clock = std::chrono::steady_clock;

	boost::filesystem::path folder;
	std::deque<Step> steps;
	std::vector<Screen> screens;
	std::map<std::string, std::vector<ColorRGBA>> base;
	std::vector<ColorRGBA> lastFrame;
	std::shared_ptr<CMapInfo> scenario; // the map every round's first page shows
	std::string menu = "blue";
	std::string metal = "gold";
	bool running = false;
	Clock::time_point stepStart;
	Clock::time_point lastLook;
	Clock::time_point begun;
	size_t bytes = 0;
	int roundsBegun = 0; // progress.txt: rounds drawn, of how many (the launcher's bar)

	std::shared_ptr<CLobbyScreen> lobby() const;
	void planRound(const std::string & menuColour, const std::string & metalColour, bool first);
	void planPages();
	void setColours() const;
	/// the screen; round a menu's own window it is what the base has there
	std::vector<ColorRGBA> frame(const std::string & id) const;
	void save(const std::string & id, const std::vector<ColorRGBA> & now);
	void writeIndex();
	[[noreturn]] void finish(const std::string & problem);

public:
	explicit MenuPreviewMaker(const boost::filesystem::path & folder);
	void update();
};
