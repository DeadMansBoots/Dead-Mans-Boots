/*
 * MapGenTab.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../gui/InterfaceObjectConfigurable.h"
#include "../../lib/modding/MapGenerators.h"

class CTabbedInt;
class CLabel;
class CSlider;

/// DMB: the tab of a map generator that a mod brings (lib/modding/MapGenerators.h), a third
/// map-selection tab beside Scenarios and Random Map, reached from its own lobby button. Everything
/// it shows comes from the mod. The mod's tab layout lists the pages and holds the defaults; each
/// page is a layout of settings-bound widgets; the texts are the mod's translations. Generate runs
/// the mod's command with those settings, once DMB's mod catalog has vouched for the mod's generator
/// folder (AddonCode::trustProblem), and selects the new map in the scenario list. The settings
/// live in persistentStorage.json (mapGen.map.*, mapGen.params.*, mapGen.preset), which no schema
/// can erase.
///
/// The command gets --w --h --players --humans --seed --out, --underground 1 on a two-level map,
/// --declaremods 1 or 0, --vcmiroot and --vcmiuserdir (the game's data and user folders),
/// --template when one is chosen, --preset, and each setting of mapGen.params as --bio.<name>
/// (rivers as --rivers). It writes a .vmap at --out. Its output goes to extmapgen_log.txt in the
/// logs folder, and a line there starting "Error: " is what the player is shown when it fails.
class MapGenPage : public InterfaceObjectConfigurable
{
public:
	/// `setup` runs before the layout is built (to add callbacks) and `after` once it is (to fill
	/// labels from settings)
	MapGenPage(const JsonNode & layout, const std::function<void(MapGenPage &)> & setup,
		const std::function<void(MapGenPage &)> & after);

	void setCallback(const std::string & name, std::function<void(int)> callback);
	/// told of each change to a setting its widgets are bound to, as the tab is
	void setOnSettingChanged(std::function<void(const std::string &)> callback);
	/// DMB (item 18): a chooser list of this page may be opened by the tab instead (the water layout list with its panel); see InterfaceObjectConfigurable::chooserOverride
	template <typename Function> void setChooserOverride(Function && function) { chooserOverride = std::forward<Function>(function); }
	/// S444: the generator's numeric bars get their middle-at-the-template rule from the tab (InterfaceObjectConfigurable::sliderMapper)
	template <typename Function> void setSliderMapper(Function && function) { sliderMapper = std::forward<Function>(function); }
	/// S444: the grey over a bar's closed half, owned by the page
	std::vector<std::shared_ptr<CIntObject>> closedShades;
	std::shared_ptr<CLabel> label(const std::string & name) const;
	std::shared_ptr<CToggleGroup> toggleGroup(const std::string & name) const;
	std::shared_ptr<CTextInput> textInput(const std::string & name) const;
	std::shared_ptr<CSlider> slider(const std::string & name) const;
	template<class T>
	std::shared_ptr<T> find(const std::string & name) const
	{
		return widget<T>(name);
	}
};

class MapGenTab : public InterfaceObjectConfigurable
{
	MapGeneratorInfo generator;
	/// the pages of a tab layout that holds a "pages" widget named "pages" (LayoutPages)
	std::shared_ptr<LayoutPages> layoutPages;
	/// the pages of an older tab layout: its root "pages" list, opened by activateMapGenPage buttons
	std::shared_ptr<CTabbedInt> pages;
	std::vector<std::string> pageFiles;
	JsonNode defaults;
	/// re-entry guard for the generator child, shared with its completion
	/// dispatch so it clears even if the tab is gone
	std::shared_ptr<bool> generating;
	/// lives as long as the tab does: a rebuild of the pages that waits for the click that asked for
	/// it to end (refreshPagesAfterClick) holds a weak reference to it, to know the tab is still there
	std::shared_ptr<bool> alive = std::make_shared<bool>(true);
	/// the hover box (widgets/HoverTip.h): the engine's status bar while the tab is shown
	std::shared_ptr<IStatusBar> hoverTip;
	/// a control's name, as it is written to the status bar, to what the control does: the tab's own layout (its page buttons),
	/// and each page's own, since a page's control can carry the name of its page button (October 4th: the Underground
	/// check showed the page button's help)
	std::map<std::string, std::string> helpBodies;
	std::vector<std::map<std::string, std::string>> pageHelpBodies;
	void collectHelp(const JsonNode & items, std::map<std::string, std::string> & into);
	/// the custom size boxes are drawn grey while the size is Random (they stay there: typing in one picks a custom size)
	void greyCustomSize();
	/// one of the two custom size boxes of the page shown now, or nothing
	std::shared_ptr<CTextInput> sizeBox(const std::string & name) const;
	/// S278: with the dice picked for Water content, the Amount of water bar is greyed and its text gives the range the generator draws from
	void greyWaterAmount();
	/// S354: the "Second Level Like the Overworld" tick greyed on one level or a fixed-map template; "Narrow tunnels" and "Open cave floor"
	/// greyed while it is on and can work
	void greyMirrorLevels();
	/// the module's "reset" block (or its defaults): what the Reset button puts every setting to
	JsonNode resetValues;
	/// S414: the module's "inert" block (mapGenTab.json): { "<lever>": { "<template name>" | "*named" | "*classic" | "*random": "<text id>" } },
	/// the controls the generator does not act on there, each greyed with that sentence as its right-click text
	JsonNode inertLevers;
	/// S414: the "inert" key the chosen template answers to first (its own name), then its kind ("*classic", "*random" or "*named")
	std::vector<std::string> inertKeys() const;
	/// DMB (S926, December 30th: "you are supposed to be able to pick from subtemplates in a secondary dropdown if you want to"): the module's
	/// "shownFor" block { "<lever>": ["*classic" | "*named" | "*random" | "<template name>"] }: the lever is shown for those templates only
	JsonNode shownFor;
	bool leverShown(const std::string & lever) const;
	/// DMB (S931, December 30th: "They would limit the player options if selected by a player (as to keep the spirit of the subtemplate's
	/// specifics)"): the module's "locks" block { "<lever>": { "<value>": { "params/<key>" | "map/<key>": { "value": v, "text": "<text id>" } } } }:
	/// while the lever has that value, those settings are the module's: shown grey as "Set by template", sent with its value
	JsonNode locks;
	/// what the picks on show lock now: "params/<key>" -> { "value", "text" }
	std::map<std::string, JsonNode> activeLocks() const;
	void showLocks() const;
	template<class Page> void lockLeversOn(const Page & page) const;
	/// the player's stored settings with the locked ones replaced
	JsonNode lockedSettings() const;
	bool refreshQueued = false;
	/// S320: Classic's lever values for the current map size, from the generator's --listbands (empty off Classic or before they land)
	std::map<std::string, double> bandValues;
	std::string bandKey; ///< the size and levels the values are for, or are being asked for
	/// S320: asks the generator for Classic's band values when the size, the levels or the template changed (a background run, low priority)
	void requestBands();
	/// S320: the page layout with each banded lever the player has not set showing the band's value
	JsonNode withBandDefaults(JsonNode page) const;

	std::shared_ptr<CIntObject> createPage(size_t index);
	void openPage(size_t index);
	void refreshPages();
	/// refreshPages() for a change made by a widget on the page itself, which it cannot free while
	/// that widget's own handlers run
	void refreshPagesAfterClick();
	void resetToDefaults();
	/// S385: once, the numbers an older lobby stored for sliders nobody touched go (MapGenerators::forgetOldDefaults)
	void forgetOldDefaults();
	/// S387: the module's water content rests on Template (its layout's defaults say so); without it nothing of this is done
	bool waterRestsOnTemplate() const;
	/// S387: the water content's button follows a change of the amount, without building the page again: the slider that made it is being dragged
	void showWaterContent(int content);
	bool followingWater = false; ///< showWaterContent is at work: its button is no player's press
	void chooseTemplate();
	/// the templates the generator's module lists as approved (its approved-templates.json), in lower case
	std::vector<std::string> approvedNames() const;
	/// the module's own list entries that are not template files (template-info.json: openLayout, randomEntry; approved in approved-templates.json), Random first:
	/// {name, true for Random}. The Template list shows them as its first rows; empty for a module that has none
	std::vector<std::pair<std::string, bool>> listEntries() const;
	/// a stored template choice that is no longer approved is cleared (a stale preset cannot make a hidden template)
	void dropUnapprovedTemplate() const;
	/// VCMI's team grid (callback chooseMapGenTeams), stored as map/teams
	void chooseTeams();
	/// VCMI's custom size window (callback chooseMapGenCustomSize), stored as map/width and map/height
	void chooseCustomSize();
	void clearCustomSize();
	/// the player's own saved settings (callbacks saveMapGenPreset and loadMapGenPreset), a JSON file
	/// each in the user folder's MapGenPresets/<mod id>, in place of the tab's
	void savePreset();
	void loadPreset();
	boost::filesystem::path presetFolder() const;
	void generate();

	int mapSetting(const std::string & key) const;
	std::string templateName() const;
	/// DMB (November 1st): the sentence the module's help text takes for {templatePreference}: the chosen template's own start rule (template-info.json)
	std::string templatePreferenceSentence() const;
	/// the chosen template's entry in the module's template-info.json (the open layout's or Random's entry for those choices); null when there is none
	JsonNode chosenTemplateInfo() const;
	/// S444 (11-21: "every slider here needs to start in the middle, with the template's natural value being that value"): the rule of a
	/// numeric lever's bar with the Template notch: the middle position stores Template and shows the template's value (template-info.json
	/// neutral, at this size and player count), the left half runs linearly from the lever's minimum to it, the right half from it to the top
	/// (the template's `max` where it has one); a half with no room is closed (closedHalves, greyed by the page)
	std::optional<SliderMapping> middleMapping(const std::string & name, const JsonNode & config) const;
	mutable std::map<std::string, int> closedHalves; // slider name -> -1 the left half is closed, +1 the right half
	void greyClosedHalves(MapGenPage & page) const;
	/// S354: whether the "Second Level Like the Overworld" tick can do anything: a map of two levels, on a template that does not list
	/// mirrorLevels among the levers it ignores (originalPreferences.leversWithNoEffectOnTemplates, a fixed map)
	bool mirrorLevelsUsable() const;
	/// the chosen template as a label shows it: its name, "(Random)" or the tab's "none" text
	std::string templateLabel() const;
	std::string preset() const;
	/// the lobby's random map as the tab's settings describe it, counts left on Random rolled
	std::shared_ptr<CMapGenOptions> lobbyOptions() const;

public:
	explicit MapGenTab(const MapGeneratorInfo & generator);
	~MapGenTab() override { showInstead({}); keepPage(); } // S931: a lock is this tab's

	/// DMB (November 2nd): the lobby's "Template Type:" line: the label for a stored template value (empty, "random" or a template's name) of generator module `modID`, as the Template list shows it
	static std::string templateTitleFor(const std::string & modID, const std::string & stored);

	/// DMB (October 18th: never lock the player out): the notice for a generator whose code DMB's mod catalog does not vouch for
	/// (AddonCode::trustProblem gave problem). The check mark runs it anyway (onRun), the cross or Escape cancels (onCancel); each
	/// of the two is called once. Main thread only.
	static void askRunAnyway(const MapGeneratorInfo & generator, const std::string & problem, std::function<void()> onRun, std::function<void()> onCancel);

	/// The same notice for any addon code (an AI plugin's "ai" folder): textID is the translation of the notice with the name and the reason in it,
	/// the answer is remembered for the exact code in codeFolder. Main thread only.
	static void askRunAnywayFor(const std::string & textID, const std::string & name, const std::string & modID, const boost::filesystem::path & codeFolder,
		const std::string & problem, std::function<void()> onRun, std::function<void()> onCancel);

	const MapGeneratorInfo & getGenerator() const;
	/// DMB (October 9th): the page of the tab shown now, and a way to show one (the guests' lobby follows the host's page); and who is told
	/// when a page is shown
	size_t currentPage() const;
	void showPage(size_t index);
	std::function<void(size_t)> onPageShown;
	/// the host's settings of this generator as JSON text, for the guests (October 10th); told to onSettingsChanged when the host changes them
	std::string stateText() const;
	std::function<void()> onSettingsChanged;
	/// a guest: shows the host's settings in place of its own (kept in memory, and put back by restoreOwnState when the lobby closes)
	void applyHostState(const std::string & text);
	void restoreOwnState();
	void restoreOwnStateAfterCrash();
	boost::filesystem::path ownStateFile() const;
	/// the guest's own settings while the host's are shown, and the host's text last shown
	JsonNode ownState;
	bool ownStateKept = false;
	std::string appliedHostState;
	/// DMB (S1008): the page opened last, saved when the tab goes. The settings file holds the player's high scores too (1.8 MB at the host's), so
	/// writing it at every page change took most of the change's time, and the number in the guest's copy of the settings had the page built twice
	std::optional<size_t> pageToKeep;
	void keepPage();

	/// For a generator that makes the game's map at Begin (MapGeneratorInfo::atBegin): puts the lobby's
	/// random-map entry together from the tab's settings, the slots everyone sees and the towns they
	/// pick included, marked for this generator, as the Random Map tab does for VCMI's own. The host's
	/// server then runs the generator when the host presses Begin (MapGenerators::generateForGame).
	/// Read: map/size (or map/width and map/height), map/underground, map/humans and params/compOnly
	/// (-1 for Random), map/teams (a team number per player, in colour order).
	void updateMapInfoByHost();
};
