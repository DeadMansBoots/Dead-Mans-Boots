/*
 * MapGenPreview.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../gui/CIntObject.h"
#include "render/Canvas.h"
#include "../../lib/json/JsonNode.h"

class CMapGenOptions;
class IImage;
struct StartInfo;

/// DMB (November 4th, line S035: "it would also be nice to use this system to generate a preview of what the map the user's currently
/// selected settings will generate (approximately)"): the lobby's map card shows a picture of the map a generator mod would make from the
/// lobby's current settings, drawn in the look of the template previews (zones by kind, dark borders between them, the starts as castles
/// in the player's colour, no numbers).
///
/// The picture comes from the generator itself: a generator whose mod.json lists "layout" among its "arguments" takes --layout FILE and
/// writes the map's layout as JSON there in a few seconds, without making the map (OmniMapGen's format: size, starts, and per level the
/// zone of each tile and each zone's kind). It is run with the arguments Begin would give it (MapGenerators::gameArguments) and a fixed
/// seed, so the picture changes only when a setting does. Hidden, off the game's main thread, one second after the last change, at most
/// one run at a time and 60 seconds each; the lobby never waits for it, and Begin never waits for it. A generator DMB's mod catalog does
/// not vouch for is never run for a preview (its picture stays empty; Generate and Begin still ask the player as before).
namespace MapGenPreview
{
	/// true when these options are a generator mod's random map and that generator takes "layout"
	bool applies(const CMapGenOptions & options);
	/// asks for the picture of these settings for the lobby card; nothing when they are the ones asked for last
	void request(const CMapGenOptions & options, const StartInfo & start);
	/// DMB (S246, November 15th: the template and water layout menus' pictures "should look how the template maps look, but be focused on various
	/// templates with whatever the currently selected water layout is"): asks for the picture of these settings with some of the generator's arguments
	/// replaced ("--template" NAME, "--bio.waterShape" N, ...; added when absent). Every distinct set of arguments is run once, the newest asked first;
	/// the key names its layout for a MapGenPreviewBox. Empty when no picture applies.
	std::string requestWith(const CMapGenOptions & options, const StartInfo & start, const std::map<std::string, std::string> & replaced);
	/// S246: the layout of a key once its run has landed with a picture; nullptr while it waits, and when the run made none (main thread only)
	const JsonNode * landedLayout(const std::string & key);
	/// S379: a run is going or about to: the lobby card's map picture can still change
	bool waiting();
}

/// The picture of a layout (the lobby card's newest when its key is empty), one square per level side by side, drawn at the screen's own resolution
class MapGenPreviewBox : public CIntObject
{
	std::string key;
	bool drawEmpty;
	int onlyLevel;
	int drawnSerial = -1;
	int drawnScale = 0;
	Point drawnSize;
	std::vector<PlayerColor> drawnColors;
	std::vector<std::unique_ptr<Canvas>> panels;
	std::vector<Point> panelAt;
	int panelSide = 0; // each panel's side, in the box's own pixels
	std::vector<std::pair<std::shared_ptr<IImage>, Point>> standIn; // S1004: the template's stored pictures and their places, while there is no layout
	std::function<void(int)> onClick;

	void redrawPanels();
public:
	/// S272 (November 16th: "the player should be able to click the preview and see the fullscreen, as well as the underground (with a left or
	/// right arrow, like the fullscreen template preview)"): a click on the box calls this with the level clicked (0 the surface)
	void setOnClick(std::function<void(int)> callback);
	void clickPressed(const Point & cursorPosition) override;
	/// S272: the full-screen picture of the lobby card's layout, at this level; the arrows go through its levels, "X" or Escape closes it
	static void openFullScreen(int level);
	/// drawEmpty: an empty square while there is no layout (the card); without it nothing is drawn, so what lies under the box shows (the menus)
	/// onlyLevel: that level alone, centred in the box (the template menu's one picture per level); -1 every level side by side
	explicit MapGenPreviewBox(const Rect & position, std::string key = {}, bool drawEmpty = true, int onlyLevel = -1);
	void showAll(Canvas & to) override;
};
