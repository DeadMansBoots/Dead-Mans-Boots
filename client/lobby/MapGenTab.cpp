/*
 * MapGenTab.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "MapGenTab.h"

#include "CLobbyScreen.h"
#include "RandomMapTab.h"
#include "SelectionTab.h"

#include "../CServerHandler.h"
#include "MapGenPreview.h"
#include "../../lib/StartInfo.h"
#include "../GameEngine.h"
#include "../GameInstance.h"
#include "../gui/Shortcut.h"
#include "../gui/WindowHandler.h"
#include "render/Canvas.h"
#include "../render/Colors.h"
#include "../render/IFont.h"
#include "../render/IRenderHandler.h"
#include "../windows/CMessage.h"
#include "../widgets/Buttons.h"
#include "../widgets/CTextInput.h"
#include "../widgets/GraphicalPrimitiveCanvas.h"
#include "../widgets/HoverTip.h"
#include "../widgets/Images.h"
#include "../widgets/MiscWidgets.h"
#include "../widgets/ObjectLists.h"
#include "../widgets/Slider.h"
#include "../widgets/TextControls.h"
#include "../windows/GUIClasses.h"
#include "../windows/InfoWindows.h"

#include "../../lib/CConfigHandler.h"
#include "../../lib/GameLibrary.h"
#include "../../lib/VCMIDirs.h"
#include "../../lib/filesystem/Filesystem.h"
#include "../../lib/modding/AddonCode.h"
#include "../../lib/modding/CModHandler.h"
#include "../../lib/modding/ModDescription.h"
#include "../../lib/rmg/CMapGenOptions.h"
#include "../../lib/rmg/CRmgTemplate.h"
#include "../../lib/rmg/CRmgTemplateStorage.h"
#include "../../lib/texts/CGeneralTextHandler.h"
#include "../../lib/texts/MetaString.h"
#include "../gui/MenuColour.h"

#include <cctype>
#include <chrono>
#include <fstream>
#include <future>
#include <random>
#include <thread>

#include <boost/algorithm/string.hpp>

namespace
{
/// DMB (S1008, "TAKES A LONGGG TIME TO CHANGE TABS/PAGES ON OMNIMAPGEN"): a generator module's own JSON file, read and parsed once, and again only
/// when the file on disk has changed. OmniMapGen's template-info.json is over 400 KB, and the tab asked for it several times for every slider a page
/// built. The tab's thread only; an empty node when the file is not there
const JsonNode & moduleJson(const boost::filesystem::path & file)
{
	struct Kept
	{
		std::time_t written = 0;
		std::uintmax_t size = 0;
		JsonNode parsed;
		std::chrono::steady_clock::time_point looked{};
	};
	static std::map<boost::filesystem::path, Kept> kept;
	static const JsonNode none;
	// one page asks some hundred times, and looking at the file is a third of a millisecond each: once a second is soon enough for a changed file
	const auto now = std::chrono::steady_clock::now();
	Kept & entry = kept[file];
	if(entry.written != 0 && now - entry.looked < std::chrono::seconds(1))
		return entry.parsed;
	boost::system::error_code ec;
	const auto written = boost::filesystem::last_write_time(file, ec);
	if(ec)
		return none;
	const auto size = boost::filesystem::file_size(file, ec);
	if(ec)
		return none;
	entry.looked = now;
	if(entry.written != written || entry.size != size)
	{
		std::ifstream in(file.c_str(), std::ios::binary);
		if(!in)
			return none;
		const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		entry.parsed = JsonNode(text.data(), text.size(), file.filename().string());
		entry.written = written;
		entry.size = size;
	}
	return entry.parsed;
}
}

namespace
{
/// asks for the name to save the tab's settings under, as VCMI's custom size window asks for a size
class PresetNameWindow : public CWindowObject
{
	std::shared_ptr<FilledTexturePlayerColored> background;
	std::shared_ptr<CLabel> title;
	std::shared_ptr<TransparentFilledRectangle> field;
	std::shared_ptr<CTextInput> name;
	std::shared_ptr<CButton> buttonOk;
	std::shared_ptr<CButton> buttonCancel;

public:
	PresetNameWindow(const std::string & heading, std::function<void(const std::string &)> onOk)
		: CWindowObject(BORDERED)
	{
		OBJECT_CONSTRUCTION;
		pos.w = 300;
		pos.h = 130;
		updateShadow();
		center();

		background = std::make_shared<FilledTexturePlayerColored>(Rect(0, 0, pos.w, pos.h));
		background->setPlayerColor(menuColour());
		title = std::make_shared<CLabel>(150, 20, FONT_BIG, ETextAlignment::CENTER, Colors::YELLOW, heading);
		field = std::make_shared<TransparentFilledRectangle>(Rect(20, 45, 260, 22), ColorRGBA(0, 0, 0, 128), ColorRGBA(64, 64, 64, 64), 1);
		name = std::make_shared<CTextInput>(Rect(24, 47, 252, 18), FONT_SMALL, ETextAlignment::CENTERLEFT, true);
		buttonOk = std::make_shared<CButton>(Point(70, 85), AnimationPath::builtin("MuBchck"), CButton::tooltip(), [this, onOk]()
		{
			const std::string typed = name->getText();
			close();
			onOk(typed);
		}, EShortcut::GLOBAL_ACCEPT);
		buttonCancel = std::make_shared<CButton>(Point(160, 85), AnimationPath::builtin("MuBcanc"), CButton::tooltip(), [this]() { close(); }, EShortcut::GLOBAL_CANCEL);
	}
};
}

/// the template a generator picks for itself from those that fit (OmniMapGen reads "random" so)
static const std::string RANDOM_TEMPLATE = "random";

/// OmniMapGen's Water page, as its own files number it (params/waterContent's stops, params/waterShape's stops).
/// October 1st: None, Normal and Islands each set both the Water layout dropdown and the Amount slider to what the
/// original game's generator makes for that choice, measured by MapGen Dev's engine water sweep (93 templates at four
/// sizes, 4 seeds each; DMB\docs\water-buttons.md has the table and where it comes from). This is THE one table of these
/// numbers: change them here and in that file together.
const int WATER_NONE = 0;
const int WATER_NORMAL = 1;
const int WATER_ISLANDS = 2;
const int WATER_TEMPLATE = 3; // S387: the template's own water, and on Classic the map's draw; the state it rests in
const int NOT_STORED = -99;
const int WATER_SHAPE_LAKES = 0;
const int WATER_SHAPE_ISLANDS = 5;
const int WATER_SHAPE_RANDOM = 7; // the module's "Random" stop: one of the five land layouts from the seed (S279)
const int WATER_SHAPE_TEMPLATE = 8; // the module's "Template" stop: the template's own water (S246)
struct WaterChoice
{
	int content;
	double amount; // the Amount slider steps by 0.05, so the engine's measured share is given to the nearest step
	int shape;
};
const WaterChoice WATER_CHOICES[] = {
	{WATER_NONE, 0.00, WATER_SHAPE_LAKES},     // engine: no water
	{WATER_NORMAL, 0.20, WATER_SHAPE_LAKES},   // engine: 0.20 of the surface (0.10 to 0.33) as about ten small lakes; Lakes is the nearest layout
	{WATER_ISLANDS, 0.45, WATER_SHAPE_ISLANDS} // engine: 0.47 (0.35 to 0.66) as about eight land masses
};

/// One of the texts the tab itself shows: the mod's own wording ("vcmi.mapGen.<name>", from its
/// translation) when it brings one, else DMB's generic text ("vcmi.dmb.mapGenerator.<name>"). The
/// two never share a key, so the mod's wording wins whatever the mods' load order.
static std::string tabText(const std::string & name)
{
	const std::string modKey = "vcmi.mapGen." + name;
	if(LIBRARY->generaltexth->identifierExists(modKey))
		return LIBRARY->generaltexth->translate(modKey);
	return LIBRARY->generaltexth->translate("vcmi.dmb.mapGenerator." + name);
}

MapGenPage::MapGenPage(const JsonNode & layout, const std::function<void(MapGenPage &)> & setup,
	const std::function<void(MapGenPage &)> & after)
	: InterfaceObjectConfigurable()
{
	OBJECT_CONSTRUCTION;
	// A page has no background of its own: when a value label changes, the tab, which has one,
	// repaints under it. Otherwise the old text stays under the new ("KL" for L, then XL).
	setRedrawParent(true);
	// a page of many sliders: the arrow keys would move them all at once, as VCMI gives each the keyboard
	slidersTakeKeys = false;
	if(setup)
		setup(*this);
	build(layout);
	// a setting's help area covered only its label, 138 pixels of a 312 pixel row: hover or right-click on the slider,
	// its arrows or its value found nothing (October 1st: "the mapgen tooltips"). The whole row is the area now, up to the next help
	// area on the same row (two settings share a row on the Map page: October 4th: "mod content tooltip ... shows the team setup
	// tooltip instead"); the controls drawn over it keep their own help
	std::vector<std::shared_ptr<LRClickableAreaWText>> helpAreas;
	const auto widgets = namedWidgets();
	for(const auto & [name, object] : widgets)
		if(const auto area = std::dynamic_pointer_cast<LRClickableAreaWText>(object); area && boost::algorithm::starts_with(name, "help_"))
			helpAreas.push_back(area);
	for(const auto & [name, object] : widgets)
	{
		const auto area = std::dynamic_pointer_cast<LRClickableAreaWText>(object);
		if(!area || area->pos.w >= 312 || !boost::algorithm::starts_with(name, "help_"))
			continue;
		const int originalWidth = area->pos.w;
		int right = area->pos.x + 312;
		for(const auto & other : helpAreas)
			if(other != area && other->pos.x > area->pos.x && other->pos.y < area->pos.y + area->pos.h && other->pos.y + other->pos.h > area->pos.y)
				right = std::min(right, other->pos.x);
		area->clickWidth = originalWidth; // a left click is still only the label's: the controls over the row keep theirs
		area->pos.w = std::max(originalWidth, right - area->pos.x);
		// a setting that is a check box below its heading ("help_x" over "check_x"): its text beside the box is part of the same help
		for(const auto & [otherName, other] : widgets)
			if(otherName == "check_" + name.substr(5) && other->pos.y > area->pos.y)
				area->pos.h = std::max(area->pos.h, other->pos.y + other->pos.h - area->pos.y);
	}
	if(after)
		after(*this);
}

static bool chooseWaterLayout(const std::string & modID, const std::string & setting, const std::vector<std::string> & names, const std::vector<JsonNode> & values, size_t current,
	const std::string & title, const std::string & help, const std::function<void(int)> & apply);

void MapGenPage::setCallback(const std::string & name, std::function<void(int)> callback)
{
	addCallback(name, std::move(callback));
}

void MapGenPage::setOnSettingChanged(std::function<void(const std::string &)> callback)
{
	onSettingChanged = std::move(callback);
}

std::shared_ptr<CLabel> MapGenPage::label(const std::string & name) const
{
	return widget<CLabel>(name);
}

std::shared_ptr<CToggleGroup> MapGenPage::toggleGroup(const std::string & name) const
{
	return widget<CToggleGroup>(name);
}

std::shared_ptr<CTextInput> MapGenPage::textInput(const std::string & name) const
{
	return widget<CTextInput>(name);
}

std::shared_ptr<CSlider> MapGenPage::slider(const std::string & name) const
{
	return widget<CSlider>(name);
}

/// S278: the bar and its value label of one page, greyed with the range when Water content is on the dice
static void greyWaterAmountOn(const std::shared_ptr<CSlider> & bar, const std::shared_ptr<CLabel> & value)
{
	const JsonNode & params = persistentStorage["mapGen"]["params"];
	if(!params["waterContent"].isNumber() || static_cast<int>(params["waterContent"].Float()) >= 0) // -1: Random
		return;
	if(bar)
		bar->block(true);
	if(value)
	{
		value->setColor(ColorRGBA(120, 120, 120));
		value->setText(tabText("water.randomRange"));
	}
}

void MapGenTab::greyWaterAmount()
{
	// S278 (November 16th: "would like for "Random" water content to also mean that the "amount of water" is effectively randomized between
	// 20% and 60% and for the text to the right of the bar to say the range (when "Random" is selected for water content"): the generator draws
	// the amount from the map's seed (MapGen Dev's half), so the bar is greyed and its text gives the range; any other content shows the bar as set
	// (a page built again under any other content shows the bar and its own value)
	if(layoutPages)
	{
		if(auto page = layoutPages->shownPage())
			greyWaterAmountOn(page->find<CSlider>("slider_waterCoverage"), page->find<CLabel>("value_waterCoverage"));
	}
	else if(pages)
	{
		if(auto page = std::dynamic_pointer_cast<MapGenPage>(pages->getItem()))
			greyWaterAmountOn(page->slider("slider_waterCoverage"), page->label("value_waterCoverage"));
	}
}

/// S354 (November 19th, S341: "a map generation tick option somewhere to set the subterranean layer to mimic the overworld"; the lead's order:
/// greyed on one level and on a fixed-map template, "Narrow tunnels" and "Open cave floor" greyed while it is on). Works on either kind of page
/// (LayoutPage and MapGenPage both have find<T>); a page is built again after each of these settings changes, so greying is all it does
template<class Page>
static void greyMirrorLevelsOn(const Page & page, bool usable)
{
	const ColorRGBA grey(120, 120, 120);
	const JsonNode & stored = persistentStorage["mapGen"]["params"]["mirrorLevels"];
	const bool on = stored.isNumber() && stored.Float() >= 1;
	if(!usable)
	{
		if(auto tick = page.template find<CToggleButton>("check_mirrorLevels"))
		{
			// the lead, November 19th: a greyed tick on a map it cannot apply to shows unchecked; only the picture changes, the stored
			// setting stays for the next two-level map
			tick->setSelectedSilent(false);
			tick->block(true);
		}
		if(auto label = page.template find<CLabel>("label_mirrorLevels"))
			label->setColor(grey);
	}
	if(on && usable)
		for(const char * lever : {"subterraneanNarrow", "subterraneanOpen"})
		{
			if(auto bar = page.template find<CSlider>(std::string("slider_") + lever))
				bar->block(true);
			if(auto label = page.template find<CLabel>(std::string("label_") + lever))
				label->setColor(grey);
			if(auto value = page.template find<CLabel>(std::string("value_") + lever))
				value->setColor(grey);
		}
}

/// S414 (November 21st: "instead of having sliders that don't do anything, we should grey out the ones that don't do anything yet"): a lever the
/// generator does not act on for the chosen template is blocked, its label and value grey, and its right-click text says it is not available
/// there yet. Which controls, and where, is the module's own data (mapGenTab.json "inert", MapGen Dev's list); the lobby keeps no list
template<class Page>
static void greyInertLever(const Page & page, const std::string & lever, const std::string & reasonId)
{
	const ColorRGBA grey(120, 120, 120);
	if(auto bar = page.template find<CSlider>("slider_" + lever))
		bar->block(true);
	if(auto choose = page.template find<CButton>("choose_" + lever))
		choose->block(true);
	if(auto tick = page.template find<CToggleButton>("check_" + lever))
	{
		tick->setSelectedSilent(false);
		tick->block(true);
	}
	std::string title;
	if(auto label = page.template find<CLabel>("label_" + lever))
	{
		title = label->getText();
		label->setColor(grey);
	}
	if(auto value = page.template find<CLabel>("value_" + lever))
		value->setColor(grey);
	if(auto help = page.template find<LRClickableAreaWText>("help_" + lever))
		help->text = (title.empty() ? std::string() : "{" + title + "}\n\n")
			+ LIBRARY->generaltexth->translate(reasonId.empty() ? std::string("vcmi.dmb.mapGenerator.notOnNamedTemplate") : reasonId);
}

std::vector<std::string> MapGenTab::inertKeys() const
{
	const std::string chosen = templateName();
	const JsonNode entry = chosenTemplateInfo();
	// the open layout (Classic) and Random are marked in template-info (openLayout, randomEntry); any other choice is a named template
	if(chosen == RANDOM_TEMPLATE || (entry["randomEntry"].isBool() && entry["randomEntry"].Bool()))
		return {"*random"};
	if(chosen.empty() || (entry["openLayout"].isBool() && entry["openLayout"].Bool()))
		return {chosen, "*classic"};
	return {chosen, "*named"};
}

/// S414: every control the module's "inert" block names for the chosen template (its own name first, then its kind), greyed
template<class Page>
static void greyInertOn(const Page & page, const JsonNode & inert, const std::vector<std::string> & keys)
{
	if(!inert.isStruct())
		return;
	for(const auto & [lever, where] : inert.Struct())
		for(const auto & key : keys)
			if(!key.empty() && where[key].isString())
			{
				greyInertLever(page, lever, where[key].String());
				break;
			}
}

bool MapGenTab::leverShown(const std::string & lever) const
{
	const JsonNode & where = std::as_const(shownFor)[lever];
	if(!where.isVector())
		return true;
	const auto keys = inertKeys();
	for(const auto & entry : where.Vector())
		if(vstd::contains(keys, entry.String()))
			return true;
	return false;
}

/// S926: a lever the module lists under "shownFor" leaves the page for every other template (its label, its control, its value and its help)
template<class Page>
static void hideLever(const Page & page, const std::string & lever)
{
	for(const char * prefix : {"label_", "choose_", "value_", "help_", "slider_", "check_"})
		if(auto part = page.template find<CIntObject>(prefix + lever))
			part->disable();
}

std::map<std::string, JsonNode> MapGenTab::activeLocks() const
{
	std::map<std::string, JsonNode> active;
	if(!locks.isStruct())
		return active;
	for(const auto & [lever, byValue] : locks.Struct())
	{
		const JsonNode & stored = persistentStorage["mapGen"]["params"][lever];
		if(!stored.isNumber() || !leverShown(lever))
			continue;
		const JsonNode & held = byValue[std::to_string(stored.Integer())];
		if(held.isStruct())
			for(const auto & [key, lock] : held.Struct())
				active[key] = lock;
	}
	// a locked size is the whole size: a custom one of the player's waits, so the boxes read the locked size and typing in them writes nothing
	if(const auto size = active.find("map/size"); size != active.end())
		for(const char * box : {"map/width", "map/height"})
		{
			JsonNode lock;
			lock["value"].Integer() = 0;
			lock["text"] = size->second["text"];
			active.emplace(box, lock);
		}
	return active;
}

void MapGenTab::showLocks() const
{
	std::map<std::string, JsonNode> values;
	for(const auto & [key, lock] : activeLocks())
		values["persistent:mapGen/" + key] = lock["value"];
	showInstead(values);
}

template<class Page>
void MapGenTab::lockLeversOn(const Page & page) const
{
	if(shownFor.isStruct())
		for(const auto & [lever, where] : shownFor.Struct())
			if(!leverShown(lever))
				hideLever(page, lever);

	const ColorRGBA grey(120, 120, 120);
	for(const auto & [key, lock] : activeLocks())
	{
		const std::string name = key.substr(key.find('/') + 1);
		const std::string sentence = LIBRARY->generaltexth->translate("vcmi.dmb.mapGenerator.setByTemplate") + "\n\n"
			+ LIBRARY->generaltexth->translate(lock["text"].String());
		// a layout names its widgets by the key alone, or with "map." before a map setting's
		for(const std::string & lever : {name, "map." + name})
		{
			if(auto bar = page.template find<CSlider>("slider_" + lever))
				bar->block(true);
			if(auto choose = page.template find<CButton>("choose_" + lever))
				choose->block(true);
			if(auto tick = page.template find<CToggleButton>("check_" + lever))
				tick->block(true);
			// the row's other choices are blocked and the locked one stays lit: a blocked button loses its light, and the value could not be seen
			if(auto row = page.template find<CToggleGroup>("group_" + lever))
				for(const auto & [index, button] : row->buttons)
					if(const auto toggle = std::dynamic_pointer_cast<CToggleButton>(button); toggle && !toggle->isSelected()) // the row opened on the lock (showLocks)
						toggle->block(true);
			std::string title;
			if(auto label = page.template find<CLabel>("label_" + lever))
			{
				title = label->getText();
				label->setColor(grey);
			}
			if(auto value = page.template find<CLabel>("value_" + lever))
				value->setColor(grey);
			if(auto help = page.template find<LRClickableAreaWText>("help_" + lever))
				help->text = (title.empty() ? std::string() : "{" + title + "}\n\n") + sentence;
		}
	}
}

JsonNode MapGenTab::lockedSettings() const
{
	JsonNode settings = persistentStorage["mapGen"];
	for(const auto & [key, lock] : activeLocks())
	{
		const size_t cut = key.find('/');
		settings[key.substr(0, cut)][key.substr(cut + 1)] = lock["value"];
	}
	return settings;
}

void MapGenTab::greyMirrorLevels()
{
	if(layoutPages)
	{
		if(auto page = layoutPages->shownPage())
			greyMirrorLevelsOn(*page, mirrorLevelsUsable());
	}
	else if(pages)
	{
		if(auto page = std::dynamic_pointer_cast<MapGenPage>(pages->getItem()))
			greyMirrorLevelsOn(*page, mirrorLevelsUsable());
	}
}

/// the custom size boxes and the size row of one page, by the size stored: greyed on Random; with a standard size picked the boxes read that size (BUG1225S: they
/// lifted the stored 0 to their least number, so M read 36 x 36); with a custom one the row shows none picked. The page is named and not looked up: while it is
/// built it is not the tab's current one yet. A box typed in right now is left alone
template<class Page>
static void showCustomSizeOn(const Page & page, int size, bool custom)
{
	const bool random = size < 0;
	for(const char * name : {"input_map.width", "input_map.height"})
	{
		const auto box = page.template find<CTextInput>(name);
		if(!box)
			continue;
		if(!custom && !random && size > 0 && !box->hasFocus())
			box->setText(std::to_string(size));
		box->setColor(random ? ColorRGBA(120, 120, 120) : Colors::WHITE);
		// a box typed in a moment ago keeps its typing caret otherwise, in a box that now reads as off
		if(random && box->hasFocus())
			box->removeFocus();
	}
	if(custom)
		if(const auto row = page.template find<CToggleGroup>("group_map.size"))
			row->clearSelection();
}

void MapGenTab::greyCustomSize()
{
	const bool custom = mapSetting("width") > 0 && mapSetting("height") > 0;
	if(layoutPages)
	{
		if(auto page = layoutPages->shownPage())
			showCustomSizeOn(*page, mapSetting("size"), custom);
	}
	else if(pages)
	{
		if(auto page = std::dynamic_pointer_cast<MapGenPage>(pages->getItem()))
			showCustomSizeOn(*page, mapSetting("size"), custom);
	}
}

std::shared_ptr<CTextInput> MapGenTab::sizeBox(const std::string & name) const
{
	if(layoutPages)
	{
		const auto page = layoutPages->shownPage();
		return page ? page->find<CTextInput>(name) : nullptr;
	}
	const auto page = pages ? std::dynamic_pointer_cast<MapGenPage>(pages->getItem()) : nullptr;
	return page ? page->textInput(name) : nullptr;
}

void MapGenTab::askRunAnyway(const MapGeneratorInfo & generator, const std::string & problem, std::function<void()> onRun, std::function<void()> onCancel)
{
	askRunAnywayFor("vcmi.dmb.mapGenerator.notice", generator.name, generator.modID, generator.codeFolder, problem, onRun, onCancel);
}

void MapGenTab::askRunAnywayFor(const std::string & textID, const std::string & name, const std::string & modID, const boost::filesystem::path & codeFolder,
	const std::string & problem, std::function<void()> onRun, std::function<void()> onCancel)
{
	MetaString text;
	text.appendRawString(LIBRARY->generaltexth->translate(textID));
	text.replaceRawString(name);
	text.replaceRawString(problem);
	auto answered = std::make_shared<bool>(false);
	// the answer is remembered the moment it is given (the Generate button's worker stops waiting after ten minutes; a later check mark still counts).
	// It holds for the rest of the run in any case; when the file could not keep it, the player is told so before the code runs
	CInfoWindow::showYesNoDialog(text.toString(&GAME->translator()), {},
		[answered, onRun, onCancel, name, modID, codeFolder]()
		{
			if(*answered)
				return;
			*answered = true;
			const std::string notSaved = AddonCode::rememberRunAnyway(modID, codeFolder);
			if(notSaved.empty())
			{
				onRun();
				return;
			}
			if(notSaved == AddonCode::unreadableCodeReason())
			{
				// the code became unreadable after the notice came up (a file locked by a scan, a permission): nothing was held for this run and running it would be refused,
				// so the player is told that, not that the answer "holds until you quit", and the run is cancelled (it can be tried again)
				MetaString refusedLine;
				refusedLine.appendTextID("vcmi.dmb.mapGenerator.generate.refused");
				refusedLine.replaceRawString(name);
				refusedLine.replaceRawString(notSaved);
				auto refusedWindow = CInfoWindow::create(refusedLine.toString(&GAME->translator()));
				refusedWindow->buttons[0]->addCallback(onCancel);
				ENGINE->windows().pushWindow(refusedWindow);
				return;
			}
			MetaString line;
			line.appendTextID("vcmi.dmb.runAnyway.notSaved");
			line.replaceRawString(notSaved);
			auto window = CInfoWindow::create(line.toString(&GAME->translator()));
			window->buttons[0]->addCallback(onRun);
			ENGINE->windows().pushWindow(window);
		},
		[answered, onCancel]() { if(!*answered) { *answered = true; onCancel(); } });
}

MapGenTab::MapGenTab(const MapGeneratorInfo & info)
	: InterfaceObjectConfigurable()
	, generator(info)
{
	OBJECT_CONSTRUCTION;
	recActions = 0; // hidden until its lobby button opens it, like the other tabs
	restoreOwnStateAfterCrash(); // before anything reads the settings
	dropUnapprovedTemplate();

	// the mod's own filesystem, so a file of the same name in another mod never stands in
	const JsonNode config(JsonPath::builtin(generator.tab), *CResourceHandler::get(generator.modID));
	for(const auto & page : config["pages"].Vector())
		pageFiles.push_back(page.String());
	defaults = config["defaults"];
	forgetOldDefaults(); // before anything shows the settings
	// October 4th: "reset should default all settings to the open template, with the most widest and varying settings we offer":
	// the module's "reset" block, beside its "defaults"; a module without one resets to its defaults
	resetValues = config["reset"].isStruct() ? config["reset"] : config["defaults"];
	// S414: the controls the generator does not act on, per template or kind of layout (greyInertOn)
	inertLevers = config["inert"];
	shownFor = config["shownFor"];
	locks = config["locks"];

	addCallback("activateMapGenPage", [this](int index) { openPage(index); });
	addCallback("resetMapGenDefaults", [this](int) { resetToDefaults(); });
	addCallback("generateMapGenMap", [this](int)
	{
		if(!generator.atBegin)
			generate();
		else // the map is made when the game starts; a layout's leftover Generate button only says so
			ENGINE->statusbar()->write(tabText("generate.atBegin"));
	});
	addCallback("chooseMapGenTemplate", [this](int) { chooseTemplate(); });
	addCallback("chooseMapGenTeams", [this](int) { chooseTeams(); });
	addCallback("chooseMapGenCustomSize", [this](int) { chooseCustomSize(); });
	addCallback("saveMapGenPreset", [this](int) { savePreset(); });
	addCallback("loadMapGenPreset", [this](int) { loadPreset(); });
	// every setting the generator gets goes to the server with the lobby's random map, so a change puts
	// that together again (at Begin it would be too late: a new map resets the towns picked)
	onSettingChanged = [this](const std::string & setting)
	{
		if(setting == "persistent:mapGen/map/size")
		{
			clearCustomSize(); // a standard size picked after a custom one replaces it
			for(const char * name : {"input_map.width", "input_map.height"})
				if(const auto box = sizeBox(name); box && box->hasFocus())
					box->removeFocus(); // and ends the typing there
		}
		if(setting == "persistent:mapGen/map/width" || setting == "persistent:mapGen/map/height")
		{
			// a custom size typed (an inline "textInput" bound to these, the player's "just a type entry box")
			// replaces any standard size picked, the same as the popup this replaces used to
			// BUG1225S: with a standard size picked the other number is only shown, not stored; it is kept as it stands there (a width of 100 typed at M is 100 x 72)
			const std::string other = setting == "persistent:mapGen/map/width" ? "height" : "width";
			// from Random it is 108, the size the lobby shows for Random (lobbyOptions)
			if(const int standard = mapSetting("size") < 0 ? 108 : mapSetting("size"); standard > 0 && mapSetting(other) <= 0)
			{
				Settings kept = persistentStorage.write["mapGen"]["map"][other];
				kept->Integer() = standard;
				if(const auto box = sizeBox("input_map." + other))
					box->setText(std::to_string(standard));
			}
			Settings size = persistentStorage.write["mapGen"]["map"]["size"];
			size->Integer() = 0;
			// and the size row shows no size picked (Random included), so a click on the one that was picked counts again
			std::shared_ptr<CToggleGroup> sizeRow;
			if(layoutPages)
			{
				if(auto page = layoutPages->shownPage())
					sizeRow = page->find<CToggleGroup>("group_map.size");
			}
			else if(pages)
			{
				if(auto page = std::dynamic_pointer_cast<MapGenPage>(pages->getItem()))
					sizeRow = page->toggleGroup("group_map.size");
			}
			if(sizeRow)
				sizeRow->clearSelection();
		}
		if(setting == "persistent:mapGen/params/waterContent" && !followingWater)
		{
			// September 28th, and again on the 29th after two fixes that did not move it: "the old 'none'
			// 'Normal' 'Islands' should automatically move the slider to where the correlatory original game
			// water content level was". Each choice sets the Water layout and the Amount to what the original
			// generator makes for it (WATER_CHOICES, from the engine's water sweep of October 1st, the player's order).
			// Every time it is picked, whatever the slider was:
			// a saved preset comes back with its own amount, so a rule that waited for 0% never fired for the player, and
			// None did nothing at all. Random leaves both as they are.
			const JsonNode & params = persistentStorage["mapGen"]["params"];
			const int content = static_cast<int>(params["waterContent"].Integer());
			// S387: a value never stored is no 0 and no Lakes: None on a fresh profile left the layout reading "Template", and "Lakes" on every other
			const double coverage = params["waterCoverage"].isNumber() ? params["waterCoverage"].Float() : NOT_STORED;
			const int shape = params["waterShape"].isNumber() ? static_cast<int>(params["waterShape"].Float()) : NOT_STORED;
			double wantedCoverage = coverage;
			int wantedShape = shape;
			for(const auto & choice : WATER_CHOICES)
			{
				if(choice.content == content)
				{
					wantedCoverage = choice.amount;
					wantedShape = choice.shape;
				}
			}
			if(content == WATER_TEMPLATE)
			{
				// S387: Template is the template's whole water: the amount and the layout go to the value Reset gives them
				const JsonNode & rest = resetValues;
				wantedCoverage = rest["params"]["waterCoverage"].isNumber() ? rest["params"]["waterCoverage"].Float() : 0;
				wantedShape = WATER_SHAPE_TEMPLATE;
			}
			if(wantedCoverage != coverage || wantedShape != shape)
			{
				Settings coverageSetting = persistentStorage.write["mapGen"]["params"]["waterCoverage"];
				coverageSetting->Float() = wantedCoverage;
				Settings shapeSetting = persistentStorage.write["mapGen"]["params"]["waterShape"];
				shapeSetting->Integer() = wantedShape;
				// Writing the settings is not enough: buildSlider (InterfaceObjectConfigurable.cpp) reads its
				// bound setting once, at construction, into its own fixed "start" position, and nothing makes
				// a CSlider notice a later write to the same JSON path (September 28th: "literally did
				// nothing"). The page is built again to show them. Not from inside this call: the toggle that
				// made it is on the page being rebuilt, and this closure is a copy held by that page, so
				// rebuilding here frees them while they still run. That crashed the game at 150% scale (an
				// access violation reading 0xFFFFFFFFFFFFFFFF right after the rebuild); at 100% the freed memory
				// happened to hold. The map info goes out below, as for every setting.
				refreshPagesAfterClick();
			}
			else
				refreshPagesAfterClick(); // S278: the Amount of water bar greyed with the range under Random, or back to its own value (greyWaterAmount)
		}
		if(setting == "persistent:mapGen/params/waterShape")
		{
			// October 5th: "setting the water content to islands and then setting the water layout to anything but islands should take
			// water content back to normal" (the generator holds Islands content and Islands layout as one state). Any layout but Islands
			// (Mediterranean, Random, Template, the rest) while the content is Islands puts the content back to Normal; the amount stays as
			// the player set it. The page is shown again so the content buttons follow at once, after this call (see above).
			const JsonNode & params = persistentStorage["mapGen"]["params"];
			const int content = params["waterContent"].isNumber() ? static_cast<int>(params["waterContent"].Float()) : -2;
			const int shape = params["waterShape"].isNumber() ? static_cast<int>(params["waterShape"].Float()) : 0;
			if(content == WATER_ISLANDS && shape != WATER_SHAPE_ISLANDS)
			{
				Settings contentSetting = persistentStorage.write["mapGen"]["params"]["waterContent"];
				contentSetting->Integer() = WATER_NORMAL;
				refreshPagesAfterClick();
			}
			// S387: a layout picked is the player's own water, no longer the template's
			if(waterRestsOnTemplate() && content == WATER_TEMPLATE && shape != WATER_SHAPE_TEMPLATE)
			{
				Settings contentSetting = persistentStorage.write["mapGen"]["params"]["waterContent"];
				contentSetting->Integer() = WATER_NORMAL;
				// the Reviewer, December 24th: with no amount of the player's own the generator gives Normal's, so the bar shows that one and no 0%
				if(!params["waterCoverage"].isNumber() || params["waterCoverage"].Float() <= 0)
				{
					Settings coverageSetting = persistentStorage.write["mapGen"]["params"]["waterCoverage"];
					for(const auto & choice : WATER_CHOICES)
						if(choice.content == WATER_NORMAL)
							coverageSetting->Float() = choice.amount;
				}
				refreshPagesAfterClick();
			}
		}
		if(setting == "persistent:mapGen/params/waterCoverage" && waterRestsOnTemplate())
		{
			// S387: the same for an amount: water above 0 is Normal, 0 by hand is None. None follows too, or a bar dragged from Template over 0 to 20%
			// would end on None, a dry map beside "20%". Where the template itself has 0 the bar's lower half is closed and its first notches still read 0:
			// that is no order, it stays Template
			const JsonNode & params = persistentStorage["mapGen"]["params"];
			const int content = params["waterContent"].isNumber() ? static_cast<int>(params["waterContent"].Float()) : WATER_TEMPLATE;
			const double coverage = params["waterCoverage"].isNumber() ? params["waterCoverage"].Float() : -1;
			if(content == WATER_TEMPLATE || content == WATER_NONE)
			{
				if(coverage > 0)
					showWaterContent(WATER_NORMAL);
				else if(coverage == 0 && content == WATER_TEMPLATE && !(closedHalves.count("slider_waterCoverage") && closedHalves.at("slider_waterCoverage") < 0))
					showWaterContent(WATER_NONE);
			}
		}
		if(setting == "persistent:mapGen/map/size" || setting == "persistent:mapGen/map/width" || setting == "persistent:mapGen/map/height")
			greyCustomSize();
		// S354: the tick and the two cave levers follow the levels and the tick at once (a blocked bar is only freed by building the page again)
		if(setting == "persistent:mapGen/map/underground" || setting == "persistent:mapGen/params/mirrorLevels")
			refreshPagesAfterClick();
		if(setting == "persistent:mapGen/map/size" || setting == "persistent:mapGen/map/width" || setting == "persistent:mapGen/map/height"
			|| setting == "persistent:mapGen/map/underground" || setting == "persistent:mapGen/map/template")
			requestBands();
		if(boost::algorithm::starts_with(setting, "persistent:mapGen/"))
			updateMapInfoByHost();
		// S931: another pick locks other settings (or none): the pages are built again with them
		if(locks.isStruct() && locks.Struct().count(setting.substr(setting.find_last_of('/') + 1)))
			refreshPagesAfterClick();
	};
	// a "pages" widget's page layouts are the mod's files too, and a page that shows the chosen
	// template by the label's name (layouts before the settings-bound label) gets it filled in
	layoutScope = generator.modID;
	onPageBuilt = [this](LayoutPage & page)
	{
		if(auto name = page.find<CLabel>("labelTemplateName"))
			name->setText(templateLabel());
		showCustomSizeOn(page, mapSetting("size"), mapSetting("width") > 0 && mapSetting("height") > 0);
		greyWaterAmount();
		greyMirrorLevelsOn(page, mirrorLevelsUsable());
		greyInertOn(page, inertLevers, inertKeys());
		lockLeversOn(page);
	};
	showLocks();
	build(config);

	// what each control's name goes with, for the hover box: the tab's own layout and every page's
	collectHelp(config["items"], helpBodies);
	pageHelpBodies.resize(pageFiles.size());
	for(size_t i = 0; i < pageFiles.size(); ++i)
	{
		if(CResourceHandler::get(generator.modID)->existsResource(JsonPath::builtin(pageFiles[i])))
			collectHelp(JsonNode(JsonPath::builtin(pageFiles[i]), *CResourceHandler::get(generator.modID))["items"], pageHelpBodies[i]);
	}
	// the last thing the tab builds, so that it is drawn over everything: the older layouts' pages are built into a
	// tabbed object created below
	const auto makeHoverTip = [this]()
	{
		hoverTip = std::make_shared<HoverTip>(pos, [this](const std::string & hover)
		{
			const auto find = [&hover](const std::map<std::string, std::string> & from)
			{
				const auto found = from.find(hover);
				return found == from.end() ? std::string() : found->second;
			};
			// the page's own control first, unless the pointer is on the row of page buttons, whose names a control may share
			bool onPageButtons = false;
			const Point cursor = ENGINE->getCursorPosition();
			if(auto group = widget<CToggleGroup>("pageButtons"))
				for(const auto & entry : group->buttons)
					if(const auto * button = dynamic_cast<const CIntObject *>(entry.second.get()))
						onPageButtons = onPageButtons || button->pos.isInside(cursor);
			std::string body;
			if(!onPageButtons)
			{
				const size_t page = currentPage();
				if(page < pageHelpBodies.size())
					body = find(pageHelpBodies[page]);
			}
			if(body.empty())
				body = find(helpBodies);
			for(size_t i = 0; body.empty() && i < pageHelpBodies.size(); ++i)
				body = find(pageHelpBodies[i]);
			// the module's help text can name the chosen template's rule: read again at every hover, so it follows a change of template
			const std::string marker = "{templatePreference}";
			const auto at = body.find(marker);
			if(at != std::string::npos)
				body.replace(at, marker.size(), templatePreferenceSentence());
			return body;
		});
	};

	layoutPages = widget<LayoutPages>("pages");
	if(layoutPages)
		layoutPages->onShown = [this](size_t index) { if(onPageShown) onPageShown(index); };
	if(layoutPages || pageFiles.empty())
	{
		makeHoverTip();
		return;
	}

	int first = 0;
	if(persistentStorage["mapGen"]["lastPage"].isNumber())
		first = static_cast<int>(persistentStorage["mapGen"]["lastPage"].Integer());
	if(first < 0 || first >= static_cast<int>(pageFiles.size()))
		first = 0;

	pages = std::make_shared<CTabbedInt>(std::bind(&MapGenTab::createPage, this, _1), Point(0, 0), first);
	pages->setRedrawParent(true);

	if(auto group = widget<CToggleGroup>("pageButtons"))
		group->setSelected(first);
	makeHoverTip();
}

/// DMB (S939/S968, December 30th: "we should add a "..." button to the right margin of the template listing"): the module's Template row is VCMI
/// Extras' drop-down, whose strip runs out over the panel's frame. It becomes our own row, ended inside the frame, with a "..." button at its right
/// end (AssetGenerator::createMapGenTemplateRow), and the template's name is centred in what is left. A module with another row is left as it is.
static JsonNode withTemplateButton(JsonNode page)
{
	if(!page["items"].isVector())
		return page;
	bool replaced = false;
	for(JsonNode & item : page["items"].Vector())
	{
		if(item["name"].String() == "buttonChooseTemplate" && item["image"].String() == "DrDoCoBk")
		{
			item["image"].String() = "MapGenTemplateRow";
			item.Struct().erase("imageOrder");
			replaced = true;
		}
		else if(replaced && item["name"].String() == "labelTemplate")
			item["position"]["x"].Float() -= 41; // the middle of the 150 wide field, where it was the middle of the 232 wide strip
	}
	return page;
}

std::shared_ptr<CIntObject> MapGenTab::createPage(size_t index)
{
	if(index >= pageFiles.size() || !CResourceHandler::get(generator.modID)->existsResource(JsonPath::builtin(pageFiles[index])))
	{
		logGlobal->error("Map generator %s: page %d is missing from the mod %s", generator.name, static_cast<int>(index), generator.modID);
		return std::make_shared<CIntObject>();
	}
	return std::make_shared<MapGenPage>(withBandDefaults(withTemplateButton(JsonNode(JsonPath::builtin(pageFiles[index]), *CResourceHandler::get(generator.modID)))),
		[this](MapGenPage & page)
		{
			page.setCallback("chooseMapGenTemplate", [this](int) { chooseTemplate(); });
			page.setCallback("chooseMapGenTeams", [this](int) { chooseTeams(); });
			page.setCallback("chooseMapGenCustomSize", [this](int) { chooseCustomSize(); });
			page.setCallback("saveMapGenPreset", [this](int) { savePreset(); });
			page.setCallback("loadMapGenPreset", [this](int) { loadPreset(); });
			page.setOnSettingChanged(onSettingChanged);
			// DMB (November 3rd, item 18): the Water layout's list has the picture and description of each layout beside it, as the template list has
			page.setChooserOverride([this](const std::string & setting, const std::vector<std::string> & names, const std::vector<JsonNode> & values, size_t current, const std::string & title,
				const std::string & help, std::function<void(int)> apply)
			{
				// S967: the subtemplate is picked in the template window, where each one shows its picture and text
				if(setting == "persistent:mapGen/params/scenario")
				{
					chooseTemplate();
					return true;
				}
				return chooseWaterLayout(generator.modID, setting, names, values, current, title, help, apply);
			});
			page.setSliderMapper([this](const std::string & name, const JsonNode & config) { return middleMapping(name, config); });
		},
		[this](MapGenPage & page)
		{
			if(auto name = page.label("labelTemplateName"))
				name->setText(templateLabel());
			showCustomSizeOn(page, mapSetting("size"), mapSetting("width") > 0 && mapSetting("height") > 0);
			// S278: the same for the Amount of water bar (greyWaterAmount works on the tab's current page, which this one is not yet)
			greyWaterAmountOn(page.slider("slider_waterCoverage"), page.label("value_waterCoverage"));
			greyMirrorLevelsOn(page, mirrorLevelsUsable());
			greyInertOn(page, inertLevers, inertKeys());
			lockLeversOn(page);
			greyClosedHalves(page);
		});
}

namespace
{
/// S444: the template's value of `lever` from template-info.json neutral[side][players], between the measured sides and player counts by
/// a straight line (as the generator's src/biome/neutral.js: the side is the square root of the area, then the players); a side or player
/// count outside the measured ones takes the nearest
std::optional<double> neutralOf(const JsonNode & table, const std::string & lever, double side, int players)
{
	const auto bracket = [](const JsonNode & object, double x) -> std::optional<std::tuple<std::string, std::string, double>>
	{
		std::vector<std::pair<double, std::string>> keys;
		for(const auto & entry : object.Struct())
			try { keys.emplace_back(std::stod(entry.first), entry.first); } catch(const std::exception &) {}
		if(keys.empty())
			return std::nullopt;
		std::sort(keys.begin(), keys.end());
		x = std::clamp(x, keys.front().first, keys.back().first);
		for(size_t i = 0; i + 1 < keys.size(); ++i)
			if(x <= keys[i + 1].first)
				return std::make_tuple(keys[i].second, keys[i + 1].second, (x - keys[i].first) / (keys[i + 1].first - keys[i].first));
		return std::make_tuple(keys.back().second, keys.back().second, 0.0);
	};
	const auto atSide = [&](const JsonNode & bySide) -> std::optional<double>
	{
		const auto p = bracket(bySide, players);
		if(!p)
			return std::nullopt;
		const JsonNode & a = bySide[std::get<0>(*p)][lever];
		const JsonNode & b = bySide[std::get<1>(*p)][lever];
		if(!a.isNumber() || !b.isNumber())
			return std::nullopt;
		return a.Float() + (b.Float() - a.Float()) * std::get<2>(*p);
	};
	if(!table.isStruct())
		return std::nullopt;
	const auto s = bracket(table, side);
	if(!s)
		return std::nullopt;
	const auto a = atSide(table[std::get<0>(*s)]);
	const auto b = atSide(table[std::get<1>(*s)]);
	if(!a || !b)
		return std::nullopt;
	return *a + (*b - *a) * std::get<2>(*s);
}
}

std::optional<InterfaceObjectConfigurable::SliderMapping> MapGenTab::middleMapping(const std::string & name, const JsonNode & config) const
{
	// only a generator lever with the Template notch: its first named stop is the Template value, below the lever's minimum
	if(name.rfind("slider_", 0) != 0 || !config["valueNames"].isVector() || config["valueNames"].Vector().empty())
		return std::nullopt;
	const JsonNode & stop = config["valueNames"].Vector().front();
	if(!stop.isVector() || stop.Vector().size() < 2 || stop.Vector()[1].String().find("stopTemplate") == std::string::npos)
		return std::nullopt;
	const std::string lever = name.substr(7);
	const double templateValue = stop.Vector()[0].Float();
	const double step = config["valueStep"].isNull() ? 1.0 : config["valueStep"].Float();
	const int items = static_cast<int>(config["itemsTotal"].Integer());
	const double low = config["valueMin"].Float() + step; // the notch is one step under the lever's minimum
	double top = config["valueMin"].Float() + items * step;

	const JsonNode info = chosenTemplateInfo();
	const int size = mapSetting("size") < 0 ? 108 : std::clamp(mapSetting("size"), 36, 252);
	const int players = std::clamp(mapSetting("players"), 1, 8);
	const auto middleValue = neutralOf(info["neutral"], lever, size, players);
	// a named template's wider top for its own biome levers (MapGen Dev, 5bb5971)
	if(const auto wider = neutralOf(info["max"], lever, size, players))
		top = std::max(top, *wider);
	// the Random template has no neutral block: the middle of the bar, named Random (the lead, S444). A named template's lever with no value
	// (one that template does not act on, greyed by S414) keeps the stock Template notch
	const bool random = !info["neutral"].isStruct();
	// S444 ("every slider here needs to start in the middle"; OmniAI Dev's read): a named template's lever with no value of its own (one
	// that template does not act on, greyed by S414) also starts in the middle, labelled Template; a move still sets a value
	const bool inert = !middleValue && !random;
	const std::string inertText = inert ? LIBRARY->generaltexth->translate(stop.Vector()[1].String()) : std::string();
	const double middle = middleValue ? std::clamp(*middleValue, low, top) : (low + top) / 2;

	JsonNode plain = config;
	plain.Struct().erase("valueNames"); // the number shown is the plain value (S444: "no marker")
	const std::string randomText = LIBRARY->generaltexth->translate("vcmi.dmb.mapGenerator.random");
	constexpr int half = 50;
	const double eps = step / 2;
	closedHalves.erase(name);
	if(middle <= low + eps)
		closedHalves[name] = -1;
	else if(middle >= top - eps)
		closedHalves[name] = +1;
	const int closed = closedHalves.count(name) ? closedHalves.at(name) : 0;
	logGlobal->debug("S444: %s on %s, %d wide, %d players: bar %g to %g, middle %g%s%s", lever, templateName(), size, players, low, top, middle,
		random ? " (no template value: Random)" : "", closed < 0 ? ", left half closed" : (closed > 0 ? ", right half closed" : ""));

	SliderMapping rule;
	rule.total = 2 * half;
	rule.toValue = [=](int p) -> double
	{
		if(p == half)
			return templateValue;
		const double raw = p < half ? low + (middle - low) * p / half : middle + (top - middle) * (p - half) / half;
		const double stepped = low + std::round((raw - low) / step) * step;
		return std::round(std::clamp(stepped, low, top) * 1e6) / 1e6;
	};
	rule.toPosition = [=](double v) -> int
	{
		if(std::isnan(v) || v < low - eps)
			return half; // Template, or no stored value
		if(v <= middle)
			return middle - low > eps ? static_cast<int>(std::lround(half * (v - low) / (middle - low))) : half;
		return top - middle > eps ? half + static_cast<int>(std::lround(half * (v - middle) / (top - middle))) : half;
	};
	// S387: on the open layout the map draws its own water under Template (a third get a sea), so no number is true there
	const bool drawnWater = lever == "waterCoverage" && waterRestsOnTemplate() && info["openLayout"].Bool();
	const std::string drawnText = drawnWater ? LIBRARY->generaltexth->translate(stop.Vector()[1].String()) : std::string();
	rule.text = [this, plain, templateValue, middle, random, randomText, inert, inertText, drawnWater, drawnText, eps](double v) -> std::string
	{
		if(drawnWater && !(v > 0))
		{
			const JsonNode & content = persistentStorage["mapGen"]["params"]["waterContent"];
			if(!content.isNumber() || content.Integer() == WATER_TEMPLATE)
				return drawnText;
		}
		if(std::isnan(v) || v < templateValue + eps || v < plain["valueMin"].Float() + eps)
			return random ? randomText : (inert ? inertText : formatBoundValue(middle, plain));
		return formatBoundValue(v, plain);
	};
	if(closed != 0)
		rule.limit = [=](int p) { return (closed < 0 && p < half) || (closed > 0 && p > half) ? half : p; };
	return rule;
}

void MapGenTab::greyClosedHalves(MapGenPage & page) const
{
	for(const auto & [name, side] : closedHalves)
	{
		auto bar = page.slider(name);
		if(!bar)
			continue;
		OBJECT_CONSTRUCTION_TARGETED(&page);
		const Rect whole = bar->pos - page.pos.topLeft();
		const Rect closed(side < 0 ? whole.x : whole.x + whole.w / 2, whole.y, whole.w / 2, whole.h);
		page.closedShades.push_back(std::make_shared<TransparentFilledRectangle>(closed, ColorRGBA(40, 40, 40, 150), ColorRGBA(90, 90, 90, 200)));
	}
}

void MapGenTab::openPage(size_t index)
{
	if(layoutPages)
	{
		layoutPages->showPage(index);
		return;
	}
	if(!pages || index >= pageFiles.size())
		return;
	pages->setActive(index);
	CIntObject::redraw();

	pageToKeep = index;
	if(onPageShown)
		onPageShown(index);
}

void MapGenTab::keepPage()
{
	if(!pageToKeep)
		return;
	const JsonNode & stored = persistentStorage["mapGen"]["lastPage"];
	if(!stored.isNumber() || stored.Integer() != static_cast<si64>(*pageToKeep))
	{
		Settings lastPage = persistentStorage.write["mapGen"]["lastPage"];
		lastPage->Integer() = static_cast<int>(*pageToKeep);
	}
	pageToKeep.reset();
}

size_t MapGenTab::currentPage() const
{
	if(layoutPages)
		return layoutPages->current();
	return pages ? pages->getActive() : 0;
}

void MapGenTab::showPage(size_t index)
{
	openPage(index);
	// the row of page buttons shows the page too, as when a button is pressed (a guest's tab follows the host's)
	if(auto group = widget<CToggleGroup>("pageButtons"))
		group->setSelectedOnly(static_cast<int>(index));
}

std::string MapGenTab::stateText() const
{
	return persistentStorage["mapGen"].toCompactString();
}

void MapGenTab::applyHostState(const std::string & text)
{
	if(text.empty() || text == appliedHostState)
		return;
	const JsonNode host(reinterpret_cast<const std::byte *>(text.data()), text.size(), "<the host's generator settings>");
	if(!host.isStruct())
		return;
	if(!ownStateKept)
	{
		ownState = persistentStorage["mapGen"];
		ownStateKept = true;
		std::ofstream backup(ownStateFile().c_str(), std::ofstream::out | std::ofstream::trunc);
		backup << ownState.toString();
	}
	{
		Settings stored = persistentStorage.write["mapGen"];
		*stored.operator->() = host;
	}
	appliedHostState = text;
	refreshPages();
}

void MapGenTab::restoreOwnState()
{
	if(!ownStateKept)
		return;
	{
		Settings stored = persistentStorage.write["mapGen"];
		*stored.operator->() = ownState;
	}
	ownStateKept = false;
	pageToKeep.reset(); // the pages a guest was shown were the host's: the guest's own page stays as it was
	appliedHostState.clear();
	boost::system::error_code ignored;
	boost::filesystem::remove(ownStateFile(), ignored);
}

boost::filesystem::path MapGenTab::ownStateFile() const
{
	return VCMIDirs::get().userConfigPath() / ("mapGenOwn-" + generator.modID + ".json");
}

void MapGenTab::restoreOwnStateAfterCrash()
{
	// a file left from a lobby that ended without the tab being closed (a crash, the process ended): the settings it holds are the player's own
	const auto file = ownStateFile();
	if(!boost::filesystem::exists(file))
		return;
	std::ifstream in(file.c_str(), std::ifstream::in | std::ifstream::binary);
	const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	in.close();
	const JsonNode own(reinterpret_cast<const std::byte *>(text.data()), text.size(), file.string());
	if(own.isStruct())
	{
		Settings stored = persistentStorage.write["mapGen"];
		*stored.operator->() = own;
	}
	boost::system::error_code ignored;
	boost::filesystem::remove(file, ignored);
}

/// The old defaults of the generator's sliders: the module's own old-defaults.json, else DMB's copy for the modules published before they had one
static JsonNode oldDefaultsOf(const std::string & modID)
{
	if(const auto folder = AddonCode::modFolder(modID))
	{
		std::ifstream in((*folder / "old-defaults.json").c_str(), std::ios::binary);
		if(in)
		{
			const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			return JsonNode(text.data(), text.size(), "old-defaults.json");
		}
	}
	const JsonNode known(JsonPath::builtin("config/mapGenOldDefaults.json"));
	return known[modID];
}

bool MapGenTab::waterRestsOnTemplate() const
{
	const JsonNode & rest = defaults;
	return rest["params"]["waterContent"].isNumber() && rest["params"]["waterContent"].Integer() == WATER_TEMPLATE;
}

void MapGenTab::showWaterContent(int content)
{
	{
		Settings stored = persistentStorage.write["mapGen"]["params"]["waterContent"];
		stored->Integer() = content;
	}
	const std::string name = "group_waterContent";
	std::shared_ptr<CToggleGroup> group;
	if(layoutPages)
	{
		if(auto page = layoutPages->shownPage())
			group = page->find<CToggleGroup>(name);
	}
	else if(pages)
	{
		if(auto page = std::dynamic_pointer_cast<MapGenPage>(pages->getItem()))
			group = page->toggleGroup(name);
	}
	if(!group)
		return;
	// which button has this value is the page's own to say
	for(const auto & file : pageFiles)
	{
		if(!CResourceHandler::get(generator.modID)->existsResource(JsonPath::builtin(file)))
			continue;
		const JsonNode page(JsonPath::builtin(file), *CResourceHandler::get(generator.modID));
		for(const auto & item : page["items"].Vector())
		{
			if(item["name"].String() != name)
				continue;
			const auto & values = item["values"].Vector();
			for(size_t i = 0; i < values.size(); ++i)
			{
				if(values[i].isNumber() && values[i].Integer() == content)
				{
					followingWater = true;
					group->setSelected(static_cast<int>(i));
					followingWater = false;
					return;
				}
			}
		}
	}
}

void MapGenTab::forgetOldDefaults()
{
	JsonNode own = persistentStorage["mapGen"];
	{
		const JsonNode before = own;
		const bool changed = MapGenerators::settleWaterTemplate(own, defaults);
		if(own["waterTemplate"].isNumber() != before["waterTemplate"].isNumber())
		{
			logGlobal->info("Map generator %s: the water setting rests on Template now; stored before: %s, %s (S387)", generator.name,
				before["params"]["waterContent"].isNumber() ? std::to_string(before["params"]["waterContent"].Integer()) : std::string("nothing"),
				changed ? "taken as untouched" : "kept as the player's");
			Settings stored = persistentStorage.write["mapGen"];
			*stored.operator->() = own;
		}
	}
	const auto erased = MapGenerators::forgetOldDefaults(own, oldDefaultsOf(generator.modID));
	if(!erased)
		return;
	const JsonNode & kept = own;
	logGlobal->info("Map generator %s: settings of an older lobby: %d numbers that were only old defaults are Template again, %d kept (settings version %d, S385)",
		generator.name, *erased, static_cast<int>(kept["params"].Struct().size()), static_cast<int>(kept["settingsVersion"].Integer()));
	Settings stored = persistentStorage.write["mapGen"];
	*stored.operator->() = own;
}

JsonNode MapGenTab::withBandDefaults(JsonNode page) const
{
	if(bandValues.empty())
		return page;
	const JsonNode & stored = persistentStorage["mapGen"]["params"];
	std::function<void(JsonNode &)> visit = [&](JsonNode & node)
	{
		if(node.isStruct())
		{
			const std::string prefix = "persistent:mapGen/params/";
			if(node["setting"].isString() && boost::algorithm::starts_with(node["setting"].String(), prefix))
			{
				const std::string key = node["setting"].String().substr(prefix.size());
				const auto found = bandValues.find(key);
				if(found != bandValues.end() && !stored[key].isNumber())
					node["valueDefault"].Float() = found->second;
			}
			for(auto & child : node.Struct())
				visit(child.second);
		}
		else if(node.isVector())
			for(auto & child : node.Vector())
				visit(child);
	};
	visit(page);
	return page;
}

void MapGenTab::requestBands()
{
	// S320 (November 17th: Nostalgia and Mini Nostalgia "are all supposed to merge and combine in the classic template"; MapGen Dev's
	// 1575b1a: the open layout's untouched levers take the value of the map size's band): on Classic, the generator prints those values for a
	// size (--listbands), and the sliders the player has not moved show them
	if(GAME->server().isGuest() || !templateName().empty())
	{
		if(!bandValues.empty())
		{
			bandValues.clear();
			bandKey.clear();
			refreshPagesAfterClick();
		}
		return;
	}
	const auto options = lobbyOptions();
	const std::string key = std::to_string(options->getWidth()) + "x" + std::to_string(options->getHeight()) + "x" + std::to_string(options->getLevels());
	if(key == bandKey)
		return;
	bandKey = key;
	const std::vector<std::string> args = {"--listbands", "1", "--w", std::to_string(options->getWidth()), "--h", std::to_string(options->getHeight()),
		"--underground", options->getLevels() > 1 ? "1" : "0"};
	const MapGeneratorInfo gen = generator;
	const std::weak_ptr<bool> tabAlive = alive;
	std::thread([this, gen, args, key, tabAlive]()
	{
		std::map<std::string, double> values;
		try
		{
			if(AddonCode::trustProblem(gen.modID, gen.codeFolder).empty())
			{
				const auto logPath = VCMIDirs::get().userLogsPath() / "extmapgen_bands_log.txt";
				if(MapGenerators::run(gen, args, logPath, std::chrono::seconds(30), nullptr, false) == 0)
				{
					std::ifstream in(logPath.string(), std::ios::binary);
					const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
					const auto at = text.find("{\"levers\"");
					if(at != std::string::npos)
					{
						const std::string line = text.substr(at, text.find('\n', at) == std::string::npos ? std::string::npos : text.find('\n', at) - at);
						const JsonNode parsed(line.data(), line.size(), "listbands");
						for(const auto & [lever, value] : parsed["levers"].Struct())
							if(value.isNumber())
								values[lever] = value.Float();
					}
				}
			}
		}
		catch(const std::exception & e)
		{
			logGlobal->warn("Map generator: the size bands could not be read: %s", e.what());
		}
		logGlobal->info("Map generator: Classic's size band for %s, %d levers", key, static_cast<int>(values.size()));
		ENGINE->dispatchMainThread([this, values, key, tabAlive]()
		{
			if(tabAlive.expired() || key != bandKey)
				return;
			bandValues = values;
			refreshPages();
		});
	}).detach();
}

void MapGenTab::resetToDefaults()
{
	// every setting back to the generator's own default, from the mod's tab layout, then the
	// open page is rebuilt so it shows them. S320: on Classic, a lever the size band sets is cleared instead, so the generator takes the
	// band's value for the map's size (a stored number would hold it fixed at every size)
	// All of it in one write: each write saves the whole file, and about sixty of them kept the lobby standing still for 15 to 30 seconds on a busy PC
	const JsonNode & layoutDefaults = resetValues;
	JsonNode own = persistentStorage["mapGen"];
	for(const auto & entry : layoutDefaults["params"].Struct())
	{
		if(bandValues.count(entry.first))
			own["params"].Struct().erase(entry.first);
		else
			own["params"][entry.first] = entry.second;
	}
	for(const auto & entry : layoutDefaults["map"].Struct())
		own["map"][entry.first] = entry.second;
	// a reset to no template is the open layout, and stays so (an empty template is otherwise read as the one approved template)
	const bool noTemplate = layoutDefaults["map"]["template"].isString() && layoutDefaults["map"]["template"].String().empty();
	own["map"]["openLayout"].Integer() = noTemplate ? 1 : 0;
	const JsonNode & firstRun = defaults;
	own["preset"].String() = layoutDefaults["preset"].isString() ? layoutDefaults["preset"].String() : (firstRun["preset"].isString() ? firstRun["preset"].String() : std::string());
	// a custom size the reset names no number for goes too
	if(!layoutDefaults["map"]["width"].isNumber() || !layoutDefaults["map"]["height"].isNumber())
	{
		own["map"]["width"].Integer() = 0;
		own["map"]["height"].Integer() = 0;
	}
	{
		Settings stored = persistentStorage.write["mapGen"];
		*stored.operator->() = own;
	}
	refreshPages();
	updateMapInfoByHost();
}

void MapGenTab::collectHelp(const JsonNode & items, std::map<std::string, std::string> & into)
{
	for(const auto & item : items.Vector())
	{
		if(item["help"].isStruct() && !item["help"]["hover"].isNull())
		{
			const auto [hover, help] = readHintText(item["help"]);
			// the help is "{Name}" and a blank line before what it says; the box has the name already
			std::string body = help;
			if(!body.empty() && body[0] == '{')
			{
				const auto close = body.find('}');
				if(close != std::string::npos)
					body = boost::algorithm::trim_copy(body.substr(close + 1));
			}
			if(!hover.empty() && !body.empty() && !into.count(hover))
				into[hover] = body;
		}
		if(item["items"].isVector())
			collectHelp(item["items"], into);
	}
}

void MapGenTab::refreshPages()
{
	showLocks(); // S931: the widgets built below read what the picks lock now
	// BUG1225S: the generator's answer for a new size (requestBands) builds the page again while the player still types that size: the box keeps the typing, or
	// "100" ended after its first key and read 36
	std::string typedIn;
	std::string typed;
	for(const char * name : {"input_map.width", "input_map.height"})
		if(const auto box = sizeBox(name); box && box->hasFocus())
		{
			typedIn = name;
			typed = box->getText();
		}
	if(pages)
		pages->reset();
	if(layoutPages)
		layoutPages->refresh();
	if(!typedIn.empty())
		if(const auto box = sizeBox(typedIn))
		{
			box->setText(typed);
			box->giveFocus();
		}
	CIntObject::redraw();
}

void MapGenTab::refreshPagesAfterClick()
{
	// for a change a widget of the page itself made: the engine runs this once the click has finished
	// (an SDL user event queued behind it), when nothing of the page is still executing; the tab may be
	// gone by then (the lobby closed), which `alive` tells
	if(refreshQueued)
		return;
	refreshQueued = true;
	const std::weak_ptr<bool> tabAlive = alive;
	ENGINE->dispatchMainThread([this, tabAlive]()
	{
		if(tabAlive.expired())
			return;
		refreshQueued = false;
		refreshPages();
	});
}

const MapGeneratorInfo & MapGenTab::getGenerator() const
{
	return generator;
}

void MapGenTab::updateMapInfoByHost()
{
	if(!generator.atBegin || GAME->server().isGuest())
		return;
	// S320: Classic's band values for this size; asked here, where the tab knows it is the host's (at its construction the lobby has not said),
	// and a repeat for the same size is ignored
	requestBands();

	const auto options = lobbyOptions();
	MetaString name;
	name.appendRawString(generator.name);
	// S270 (November 16th: "Senario description should be the template's description"): the Scenario Description box shows the selected
	// template's own description from the module's template-info.json (the text the template window shows); the module's description only when
	// the module describes no such entry
	std::string templateText;
	if(const auto folder = AddonCode::modFolder(generator.modID))
	{
		const JsonNode & details = moduleJson(*folder / "template-info.json");
		// the template the card names above it (InfoCard: templateTitleFor of the settings sent with the map), so the title and the text always agree
		const JsonNode & sent = options->getExternalSettings()["map"]["template"];
		const std::string label = templateTitleFor(generator.modID, sent.isString() ? sent.String() : std::string());
		if(details["templates"].isStruct())
			for(const auto & [name, entry] : details["templates"].Struct())
				if(boost::iequals(name, label))
					templateText = entry["description"].isString() ? entry["description"].String() : (entry["brief"].isString() ? entry["brief"].String() : std::string());
	}
	// DMB (S917): 1.8.0 builds a random map's card on the server, from the options alone (CMapInfo::randomMapInit): the card's name and words go in them
	JsonNode settings = options->getExternalSettings();
	settings["dmbCard"]["name"].String() = generator.name;
	settings["dmbCard"]["description"].String() = templateText.empty() ? LIBRARY->modh->getModInfo(generator.modID).getLocalizedDescription().String() : templateText;
	options->setExternalGenerator(generator.modID, settings);
	GAME->server().selectScenario(ScenarioSelection{ScenarioSelection::EType::RANDOM_MAP, ""}, options);
	if(onSettingsChanged)
		onSettingsChanged(); // the guests are sent the settings too (October 10th)
}

std::shared_ptr<CMapGenOptions> MapGenTab::lobbyOptions() const
{
	dropUnapprovedTemplate(); // a preset loaded since, or a file changed since, never reaches the generator
	const JsonNode stored = lockedSettings(); // S931: what the picked subtemplate locks is sent with its value
	// read through a const reference, so a key the layout lacks is not added to it as null
	const JsonNode & layoutDefaults = defaults;
	const auto number = [&stored, &layoutDefaults](const std::string & section, const std::string & key, int fallback)
	{
		const JsonNode & value = stored[section][key].isNumber() ? stored[section][key] : layoutDefaults[section][key];
		return value.isNumber() ? static_cast<int>(value.Integer()) : fallback;
	};

	auto options = std::make_shared<CMapGenOptions>();
	// a size left on Random (-1) is rolled by the generator when the game begins (--w random); the lobby shows the middle of what it may roll
	const int rawSize = number("map", "size", 108);
	const int size = rawSize < 0 ? 108 : std::clamp(rawSize, 36, 252);
	const int width = number("map", "width", 0);
	const int height = number("map", "height", 0);
	const bool custom = width > 0 && height > 0;
	options->setWidth(custom ? width : size);
	options->setHeight(custom ? height : size);
	options->setLevels(number("map", "underground", 0) ? 2 : 1);
	// the lobby's slots: map/humans a human or the computer may take, at least one for everyone in the
	// lobby (friends who joined, or hotseat names), as the Generate button's maps have; params/compOnly
	// only the computer, or, in a layout without it, the rest of map/players
	int humans = number("map", "humans", 1);
	const int inLobby = std::clamp<int>(static_cast<int>(GAME->server().peopleWhoPlay()), 1, PlayerColor::PLAYER_LIMIT_I); // Q1225A: who watches needs no slot
	if(humans >= 0 && humans < inLobby)
		humans = inLobby;
	const bool hasCompOnly = stored["params"]["compOnly"].isNumber() || layoutDefaults["params"]["compOnly"].isNumber();
	const int compOnly = hasCompOnly ? number("params", "compOnly", 0) : std::max(0, number("map", "players", 0) - std::max(humans, 1));
	if(generator.arguments.count("humanColors"))
	{
		// A generator that takes the colours the seated humans chose rolls a count left on Random itself,
		// at Begin (MapGenerators::generateForGame), so the count stays a surprise until then, as VCMI's
		// own random map keeps it (September 27th), and the lobby offers every slot
		const int humanSlots = humans < 0 ? CMapGenOptions::RANDOM_SIZE : std::clamp<int>(humans, 1, PlayerColor::PLAYER_LIMIT_I);
		options->setHumanOrCpuPlayerCount(humanSlots);
		const int room = PlayerColor::PLAYER_LIMIT_I - std::max(humanSlots, 1);
		options->setCompOnlyPlayerCount(compOnly < 0 ? CMapGenOptions::RANDOM_SIZE : std::clamp(compOnly, 0, room));
	}
	else
	{
		// Any other generator is given the lobby's players on the first colours, where it places its
		// players (a player on a later colour would have no place on the map), so a count left on Random
		// is rolled now, and the lobby shows what was rolled
		std::mt19937 roll(std::random_device{}());
		const auto rolled = [&roll](int low, int high)
		{
			return high <= low ? low : std::uniform_int_distribution<int>(low, high)(roll);
		};
		const int humanSlots = humans < 0 ? rolled(inLobby, PlayerColor::PLAYER_LIMIT_I) : std::clamp<int>(humans, 1, PlayerColor::PLAYER_LIMIT_I);
		options->setHumanOrCpuPlayerCount(humanSlots);
		const int room = PlayerColor::PLAYER_LIMIT_I - humanSlots;
		options->setCompOnlyPlayerCount(compOnly < 0 ? rolled(humanSlots >= 2 ? 0 : 1, room) : std::clamp(compOnly, 0, room));
	}
	const JsonNode & teams = stored["map"]["teams"];
	if(teams.isVector())
	{
		const auto players = options->getPlayersSettings();
		for(const auto & player : players)
		{
			const size_t index = player.first.getNum();
			if(index < teams.Vector().size() && teams.Vector()[index].isNumber() && teams.Vector()[index].Integer() >= 0)
				options->setPlayerTeam(player.first, TeamID(static_cast<int>(teams.Vector()[index].Integer())));
		}
	}
	// the settings the generator gets, which go to the server with the options: the map's (stored over
	// the layout's defaults), the params only as stored (the generator keeps its own default for the
	// rest), and the preset
	JsonNode chosen;
	chosen["map"] = layoutDefaults["map"];
	for(const auto & entry : stored["map"].Struct())
		chosen["map"][entry.first] = entry.second;
	// S270 (the lead, November 17th: the dropdown, the card, the description and the generator follow one selection): the template is the one the
	// Map page shows (templateName), never the layout's "defaults" under an empty store. On a fresh profile that sent OmniMapGen's default
	// "Coldshadow's Fantasy" (approved "for the player's test, not yet signed off") while the page said Classic, the open layout that the module's own
	// "reset" block and its description ("the place to start if you are new") make the starting choice
	chosen["map"]["template"].String() = templateName();
	chosen["params"] = stored["params"];
	chosen["preset"].String() = preset();
	if(stored["settingsVersion"].isNumber())
		chosen["settingsVersion"] = stored["settingsVersion"]; // S385
	options->setExternalGenerator(generator.modID, chosen);
	return options;
}

void MapGenTab::chooseTeams()
{
	// VCMI's own team grid, whose layout base VCMI lacks: the VCMI Extras mod's extended lobby brings it
	if(!CResourceHandler::get()->existsResource(JsonPath::builtin("config/widgets/randomMapTeamsWidget.json")))
	{
		logGlobal->warn("Map generator %s: the team grid's layout (config/widgets/randomMapTeamsWidget.json) is missing", generator.name);
		ENGINE->statusbar()->write(tabText("teams.missing"));
		return;
	}
	// the grid is for the players of the lobby's random map while it is this generator's (the counts as
	// rolled), else of the tab's settings; the teams are stored a player each, in colour order
	auto options = GAME->server().si->mapGenOptions;
	if(!options || options->getExternalGenerator() != generator.modID)
		options = lobbyOptions();
	ENGINE->windows().createAndPushWindow<TeamAlignments>(*options, [this](const std::vector<TeamID> & teams)
	{
		{
			Settings stored = persistentStorage.write["mapGen"]["map"]["teams"];
			stored->Vector().clear();
			for(const auto & team : teams)
			{
				JsonNode number;
				number.Integer() = team.getNum();
				stored->Vector().push_back(number);
			}
		}
		refreshPages();
		updateMapInfoByHost();
	});
}

void MapGenTab::chooseCustomSize()
{
	// VCMI's own custom size window, with no template's limits: the generator fits any template to any size
	const int width = mapSetting("width");
	const int height = mapSetting("height");
	const int size = mapSetting("size") < 0 ? 108 : std::clamp(mapSetting("size"), 36, 252);
	const bool custom = width > 0 && height > 0;
	const int3 current(custom ? width : size, custom ? height : size, mapSetting("underground") ? 2 : 1);
	ENGINE->windows().createAndPushWindow<SetSizeWindow>(nullptr, current, nullptr, [this](int3 chosen)
	{
		{
			Settings width = persistentStorage.write["mapGen"]["map"]["width"];
			width->Integer() = chosen.x;
			Settings height = persistentStorage.write["mapGen"]["map"]["height"];
			height->Integer() = chosen.y;
			// a generator makes one or two levels
			Settings underground = persistentStorage.write["mapGen"]["map"]["underground"];
			underground->Integer() = chosen.z > 1 ? 1 : 0;
			// no standard size is picked now, so the size row shows none, and picking one there replaces this
			Settings size = persistentStorage.write["mapGen"]["map"]["size"];
			size->Integer() = 0;
		}
		refreshPages();
		updateMapInfoByHost();
	});
}

boost::filesystem::path MapGenTab::presetFolder() const
{
	return VCMIDirs::get().userDataPath() / "MapGenPresets" / generator.modID;
}

void MapGenTab::savePreset()
{
	ENGINE->windows().createAndPushWindow<PresetNameWindow>(tabText("presets.saveTitle"), [this](const std::string & typed)
	{
		// the file takes the name typed, with the characters Windows refuses in a file name as _
		std::string name = boost::algorithm::trim_copy(typed);
		for(auto & c : name)
			if(std::string("\\/:*?\"<>|").find(c) != std::string::npos || static_cast<unsigned char>(c) < 32)
				c = '_';
		if(name.empty())
			return;

		// everything the tab stores for the generator; the page shown is not a setting
		const JsonNode & stored = persistentStorage["mapGen"];
		JsonNode preset;
		preset["map"] = stored["map"];
		preset["params"] = stored["params"];
		preset["preset"] = stored["preset"];
		if(stored["settingsVersion"].isNumber())
			preset["settingsVersion"] = stored["settingsVersion"]; // S385: a file without it was saved by an older lobby
		if(stored["waterTemplate"].isNumber())
			preset["waterTemplate"] = stored["waterTemplate"]; // S387, likewise
		boost::system::error_code ec;
		boost::filesystem::create_directories(presetFolder(), ec);
		const auto path = presetFolder() / (name + ".json");
		std::ofstream out(path.c_str(), std::ios::binary | std::ios::trunc);
		out << preset.toString();
		out.close();

		MetaString text;
		text.appendRawString(tabText(out.fail() ? "presets.failed" : "presets.saved"));
		text.replaceRawString(name);
		ENGINE->statusbar()->write(text.toString(&GAME->translator()));
		logGlobal->info("Map generator %s: settings %s to %s", generator.name, out.fail() ? "not saved" : "saved", path.string());
	});
}

void MapGenTab::loadPreset()
{
	std::vector<std::string> names;
	boost::system::error_code ec;
	for(boost::filesystem::directory_iterator it(presetFolder(), ec), end; !ec && it != end; it.increment(ec))
		if(boost::algorithm::iequals(it->path().extension().string(), ".json"))
			names.push_back(it->path().stem().string());
	std::sort(names.begin(), names.end());
	if(names.empty())
	{
		ENGINE->statusbar()->write(tabText("presets.none"));
		return;
	}
	auto window = std::make_shared<CObjectListWindow>(names, nullptr, tabText("presets.loadTitle"), tabText("presets.loadHelp"),
		[this, names](int index)
		{
			if(index < 0 || index >= static_cast<int>(names.size()))
				return;
			const auto path = presetFolder() / (names[index] + ".json");
			std::ifstream in(path.c_str(), std::ios::binary);
			const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			JsonNode loadedPreset(reinterpret_cast<const std::byte *>(text.data()), text.size(), path.string());
			// S385: a file an older lobby saved has a number for every slider, touched or not, as its store had
			MapGenerators::settleWaterTemplate(loadedPreset, defaults); // S387, the same way
			if(const auto erased = MapGenerators::forgetOldDefaults(loadedPreset, oldDefaultsOf(generator.modID)))
				logGlobal->info("Map generator %s: %s was saved by an older lobby: %d numbers that were only old defaults are Template (S385)", generator.name, path.string(), *erased);
			const JsonNode & preset = loadedPreset;
			// the saved settings in place of the tab's, as they were saved
			{
				JsonNode own = persistentStorage["mapGen"];
				own["map"] = preset["map"].isStruct() ? preset["map"] : JsonNode();
				own["params"] = preset["params"].isStruct() ? preset["params"] : JsonNode();
				own["preset"].String() = preset["preset"].isString() ? preset["preset"].String() : std::string();
				Settings stored = persistentStorage.write["mapGen"]; // one write, one save
				*stored.operator->() = own;
			}
			refreshPages();
			updateMapInfoByHost();

			MetaString loaded;
			loaded.appendRawString(tabText("presets.loaded"));
			loaded.replaceRawString(names[index]);
			ENGINE->statusbar()->write(loaded.toString(&GAME->translator()));
			logGlobal->info("Map generator %s: settings loaded from %s", generator.name, path.string());
		}, 0, std::vector<std::shared_ptr<IImage>>(), true, false, true);
	// DMB: "Delete Profile" (September 28th), the "remove" button CObjectListWindow builds when
	// asked to; erases the saved file and reopens this same dialog so the list shows without it,
	// the simplest correct refresh (this window has no public way to drop one of its own rows)
	window->onDelete = [this, names](int index)
	{
		if(index < 0 || index >= static_cast<int>(names.size()))
			return;
		const auto path = presetFolder() / (names[index] + ".json");
		boost::system::error_code ec;
		boost::filesystem::remove(path, ec);

		MetaString deleted;
		deleted.appendRawString(tabText(ec ? "presets.deleteFailed" : "presets.deleted"));
		deleted.replaceRawString(names[index]);
		ENGINE->statusbar()->write(deleted.toString(&GAME->translator()));
		logGlobal->info("Map generator %s: settings %s from %s", generator.name, ec ? "not deleted" : "deleted", path.string());
		loadPreset();
	};
	ENGINE->windows().pushWindow(window);
}

void MapGenTab::clearCustomSize()
{
	Settings width = persistentStorage.write["mapGen"]["map"]["width"];
	width->Integer() = 0;
	Settings height = persistentStorage.write["mapGen"]["map"]["height"];
	height->Integer() = 0;
}

int MapGenTab::mapSetting(const std::string & key) const
{
	// S931: a locked setting reads as its lock everywhere (the boxes, the lobby's card, the Generate button), the player's own value kept in storage
	const auto locked = activeLocks();
	if(const auto found = locked.find("map/" + key); found != locked.end())
		return static_cast<int>(found->second["value"].Integer());
	const JsonNode & stored = persistentStorage["mapGen"]["map"][key];
	if(stored.isNumber())
		return static_cast<int>(stored.Integer());
	return static_cast<int>(defaults["map"][key].Integer());
}

std::vector<std::string> MapGenTab::approvedNames() const
{
	// October 3rd: "ONLY THOSE THAT HAVE BEEN APPROVED GO IN". The generator's module names them in
	// approved-templates.json beside its mod.json, {"approved": {"Template name": "date the player approved it"}}; names are
	// compared without regard to case (the install's own spelling is the one returned), and a module without the file
	// approves none.
	std::set<std::string> approved;
	const auto folder = AddonCode::modFolder(generator.modID);
	if(folder)
	{
		const JsonNode & file = moduleJson(*folder / "approved-templates.json");
		if(file["approved"].isStruct())
			for(const auto & entry : file["approved"].Struct())
				approved.insert(boost::to_lower_copy(entry.first));
	}
	std::vector<std::string> names;
	for(const auto * tpl : LIBRARY->tplh->getTemplates())
		if(tpl && approved.count(boost::to_lower_copy(tpl->getName())) != 0)
			names.push_back(tpl->getName());
	// S246 (the lead's ruling, November 16th): an approved template the module describes in template-info.json is offered even when the engine
	// has no template of that name (OmniMapGen's "Mini Nostalgia (approximate)" and "Nostalgia (approximate)" live inside the generator); Begin
	// passes its name to the generator as --template, as for every other
	if(folder)
	{
		const JsonNode & details = moduleJson(*folder / "template-info.json");
		// the module's own list rows (Random, Classic) are not template names: they stay as the list gives them
		const auto rows = listEntries();
		if(details["templates"].isStruct())
			for(const auto & entry : details["templates"].Struct())
				if(approved.count(boost::to_lower_copy(entry.first)) != 0
					&& std::none_of(names.begin(), names.end(), [&entry](const std::string & name) { return boost::iequals(name, entry.first); })
					&& std::none_of(rows.begin(), rows.end(), [&entry](const auto & row) { return boost::iequals(row.first, entry.first); }))
					names.push_back(entry.first);
		// DMB (S947/S972, the Reviewer, December 31st): a template that became a scenario of another ("movedInto") leaves the list. The module
		// keeps it approved for 19.16, which knows nothing of the move; here dropUnapprovedTemplate then takes a saved one to its new place
		if(details["movedInto"].isStruct())
			for(const auto & moved : details["movedInto"].Struct())
				if(moved.second["template"].isString() && approved.count(boost::to_lower_copy(moved.second["template"].String())) != 0)
					names.erase(std::remove_if(names.begin(), names.end(), [&moved](const std::string & name) { return boost::iequals(name, moved.first); }), names.end());
	}
	std::sort(names.begin(), names.end());
	names.erase(std::unique(names.begin(), names.end()), names.end());
	return names;
}

JsonNode MapGenTab::chosenTemplateInfo() const
{
	const auto folder = AddonCode::modFolder(generator.modID);
	if(!folder)
		return JsonNode();
	const JsonNode & info = moduleJson(*folder / "template-info.json");
	if(!info["templates"].isStruct())
		return JsonNode();
	// the value stored for the choice: empty is the open layout's entry, RANDOM_TEMPLATE the Random entry, else the template of that name
	const std::string chosen = templateName();
	std::string key = chosen;
	if(chosen.empty() || chosen == RANDOM_TEMPLATE)
	{
		key.clear();
		for(const auto & [name, isRandom] : listEntries())
			if(isRandom == (chosen == RANDOM_TEMPLATE))
			{
				key = name;
				break;
			}
	}
	for(const auto & item : info["templates"].Struct())
		if(boost::iequals(item.first, key))
			return item.second;
	return JsonNode();
}

std::string MapGenTab::templatePreferenceSentence() const
{
	const JsonNode entry = chosenTemplateInfo();
	if(entry["templatePreference"].isString() && !entry["templatePreference"].String().empty())
		return entry["templatePreference"].String();
	return "the chosen template's own rule";
}

bool MapGenTab::mirrorLevelsUsable() const
{
	if(!mapSetting("underground"))
		return false;
	const JsonNode entry = chosenTemplateInfo();
	for(const auto & lever : entry["originalPreferences"]["leversWithNoEffectOnTemplates"].Vector())
		if(lever.isString() && lever.String() == "mirrorLevels")
			return false;
	return true;
}

static std::vector<std::pair<std::string, bool>> listEntriesFor(const std::string & modID);
static bool chooseWaterLayout(const std::string & modID, const std::string & setting, const std::vector<std::string> & names, const std::vector<JsonNode> & values, size_t current,
	const std::string & title, const std::string & help, const std::function<void(int)> & apply);

std::vector<std::pair<std::string, bool>> MapGenTab::listEntries() const
{
	return listEntriesFor(generator.modID);
}

static std::vector<std::pair<std::string, bool>> listEntriesFor(const std::string & modID)
{
	// DMB (OmniMapGen 0.3.15, MapGen Dev's roster\OPEN-ENTRY-NAMES.md): Throwback (the open layout) and Random are entries of the module's template list, named in
	// template-info.json (openLayout / randomEntry) and approved in approved-templates.json; they are not template files, so the template handler does not know them
	std::vector<std::pair<std::string, bool>> entries;
	const auto folder = AddonCode::modFolder(modID);
	if(!folder)
		return entries;
	const JsonNode & approvedFile = moduleJson(*folder / "approved-templates.json");
	const JsonNode & infoFile = moduleJson(*folder / "template-info.json");
	if(!approvedFile["approved"].isStruct() || !infoFile["templates"].isStruct())
		return entries;
	// the open layout's row is the entry the module names in open-template-name.json (OmniMapGen 0.3.18: "Classic"), else the first entry marked
	// openLayout. OmniMapGen 0.3.16 marks its two interim Nostalgia entries openLayout too, and taking the last one marked labelled the open layout's
	// row "Nostalgia (approximate)" while the panel beside it, which took the first, described Classic (October 22nd 17:4x)
	const JsonNode & nameFile = moduleJson(*folder / "open-template-name.json");
	const std::string named = nameFile["name"].isString() ? nameFile["name"].String() : std::string();
	std::optional<std::string> random;
	std::optional<std::string> open;
	for(const auto & entry : infoFile["templates"].Struct())
	{
		const bool isApproved = std::any_of(approvedFile["approved"].Struct().begin(), approvedFile["approved"].Struct().end(),
			[&entry](const auto & item) { return boost::iequals(item.first, entry.first); });
		if(!isApproved)
			continue;
		if(entry.second["randomEntry"].isBool() && entry.second["randomEntry"].Bool())
		{
			if(!random)
				random = entry.first;
		}
		else if(entry.second["openLayout"].isBool() && entry.second["openLayout"].Bool())
		{
			if(!open || (!named.empty() && boost::iequals(entry.first, named)))
				open = entry.first;
		}
	}
	if(random)
		entries.emplace_back(*random, true);
	if(open)
		entries.emplace_back(*open, false);
	return entries;
}

void MapGenTab::dropUnapprovedTemplate() const
{
	// the template the tab stands on is written back where it differs from what is stored: an unapproved choice cleared, and,
	// with one template approved, that one for an empty store (the player's stored "" kept the free layout and four maps reached the
	// generator with no template option, October 3rd)
	const JsonNode & stored = persistentStorage["mapGen"]["map"]["template"];
	const std::string current = stored.isString() ? stored.String() : std::string();

	// DMB (S967, the module's template-info.json "movedInto", December 31st): a template that became a scenario of another
	// entry is not dropped. A player whose stored choice it was gets that entry with the same scenario picked, once.
	const auto folder = AddonCode::modFolder(generator.modID);
	if(folder && !current.empty() && current != RANDOM_TEMPLATE)
	{
		const auto approved = approvedNames();
		const auto isApproved = [&approved](const std::string & name)
		{
			return std::any_of(approved.begin(), approved.end(), [&name](const std::string & other) { return boost::iequals(other, name); });
		};
		if(!isApproved(current))
		{
			const JsonNode & info = moduleJson(*folder / "template-info.json");
			const JsonNode & moved = info["movedInto"][current];
			if(moved["template"].isString() && isApproved(moved["template"].String()))
			{
				const std::string target = moved["template"].String();
				logGlobal->info("Map generator: the stored template '%s' is now part of '%s'", current, target);
				if(moved["params"].isStruct())
				{
					for(const auto & param : moved["params"].Struct())
					{
						Settings value = persistentStorage.write["mapGen"]["params"][param.first];
						*value.operator->() = param.second;
					}
				}
				Settings open = persistentStorage.write["mapGen"]["map"]["openLayout"];
				open->Integer() = 0;
				Settings entry = persistentStorage.write["mapGen"]["map"]["template"];
				entry->String() = target;
				return;
			}
		}
	}

	const std::string wanted = templateName();
	if(current == wanted)
		return;
	logGlobal->info("Map generator: the stored template '%s' becomes '%s' (only approved templates are offered)", current, wanted);
	Settings entry = persistentStorage.write["mapGen"]["map"]["template"];
	entry->String() = wanted;
	// DMB (S952): no other map style without a word. A saved template this generator does not have is named to the player, with what stands in its place
	if(wanted.empty() && !current.empty() && current != RANDOM_TEMPLATE && !GAME->server().isGuest())
	{
		MetaString notice;
		notice.appendTextID("vcmi.dmb.mapGenerator.template.gone");
		notice.replaceRawString(current);
		notice.replaceRawString(templateLabel());
		ENGINE->dispatchMainThread([text = notice.toString(&GAME->translator())]() { CInfoWindow::showInfoDialog(text, {}); });
	}
}

std::string MapGenTab::templateName() const
{
	const JsonNode & stored = persistentStorage["mapGen"]["map"]["template"];
	std::string chosen = stored.isString() ? stored.String() : std::string();
	const auto approved = approvedNames();
	if(!chosen.empty() && chosen != RANDOM_TEMPLATE)
	{
		const auto found = std::find_if(approved.begin(), approved.end(), [&chosen](const std::string & name)
		{
			return boost::iequals(name, chosen);
		});
		chosen = found == approved.end() ? std::string() : *found;
	}
	// with one template approved there is nothing to choose between: an empty store, or Random, is that one
	if(approved.size() == 1 && listEntries().empty() && (chosen.empty() || chosen == RANDOM_TEMPLATE) && !(persistentStorage["mapGen"]["map"]["openLayout"].isNumber() && persistentStorage["mapGen"]["map"]["openLayout"].Integer() != 0))
		chosen = approved.front();
	return chosen;
}

std::string MapGenTab::templateLabel() const
{
	const std::string chosen = templateName();
	for(const auto & [name, isRandom] : listEntries())
		if((isRandom && chosen == RANDOM_TEMPLATE) || (!isRandom && chosen.empty()))
			return name;
	if(chosen.empty())
		return tabText("template.none");
	return chosen == RANDOM_TEMPLATE ? tabText("template.random") : chosen;
}

std::string MapGenTab::templateTitleFor(const std::string & modID, const std::string & stored)
{
	// DMB (November 2nd): the lobby's right panel names the template (its label reads "Template Type:") where it named the generator. A stored template is empty for the
	// open layout, "random" for the Random entry, else a template's own name; the module's entries give the first two their list names (Classic, Random)
	for(const auto & [name, isRandom] : listEntriesFor(modID))
		if((isRandom && stored == RANDOM_TEMPLATE) || (!isRandom && stored.empty()))
			return name;
	if(stored.empty())
		return tabText("template.none");
	return stored == RANDOM_TEMPLATE ? tabText("template.random") : stored;
}

std::string MapGenTab::preset() const
{
	const JsonNode & stored = persistentStorage["mapGen"]["preset"];
	if(stored.isString() && !stored.String().empty())
		return stored.String();
	return defaults["preset"].isString() ? defaults["preset"].String() : std::string();
}

namespace
{
/// October 5th: "we should expand the template selection window with a side window that gives some details on the template: original game
/// size, player counts, underground on/off, etc and also give a description of what makes it unique as a template". The panel stands to the right
/// of the template list and shows the entry that is selected; its facts and description are the module's own template-info.json
/// DMB (S025, November 5th, Question 7): one map level of a template's preview at full screen: "let the player click them to open full screen, put arrows to
/// the sides when it is fullscreen, as well as an "X" at the top right to leave the preview, and clicking the right and left arrows should go to the other
/// preview". Escape closes it too: rule 38 (never lock the player out), the lead's call of November 11th after the "X" did not close it in a
/// 3440x1440 test; the other keys of table addition 25.4a still wait for the player.
class TemplatePreviewViewer : public CWindowObject
{
public:
	struct Layer
	{
		std::string image; // a sprite of the module, no extension
		std::string label;
	};

private:
	std::vector<Layer> layers;
	size_t at;
	std::shared_ptr<TransparentFilledRectangle> shade;
	std::shared_ptr<CPicture> picture;
	std::shared_ptr<TransparentFilledRectangle> pictureFrame;
	std::shared_ptr<CLabel> label;
	std::shared_ptr<CButton> buttonLeft;
	std::shared_ptr<CButton> buttonRight;
	std::shared_ptr<CButton> buttonClose;

	void showLayer()
	{
		OBJECT_CONSTRUCTION;
		picture.reset();
		pictureFrame.reset();
		label->setText(layers[at].label);
		auto image = ENGINE->renderHandler().loadImage(ImagePath::builtin(layers[at].image), EImageBlitMode::OPAQUE);
		if(image && image->width() > 0 && image->height() > 0)
		{
			// the picture as large as the screen allows between the arrows and under the heading, in its own proportions
			const int boxWidth = pos.w - 2 * 70;
			const int boxHeight = pos.h - 60 - 20;
			const double scale = std::min(static_cast<double>(boxWidth) / image->width(), static_cast<double>(boxHeight) / image->height());
			const Point size(std::max(1, static_cast<int>(image->width() * scale + 0.5)), std::max(1, static_cast<int>(image->height() * scale + 0.5)));
			const Point at((pos.w - size.x) / 2, 60 + (boxHeight - size.y) / 2);
			picture = std::make_shared<CPicture>(image, at);
			picture->scaleTo(size);
			pictureFrame = std::make_shared<TransparentFilledRectangle>(Rect(at.x - 1, at.y - 1, size.x + 2, size.y + 2), ColorRGBA(0, 0, 0, 0), ColorRGBA(212, 175, 55, 255), 1);
		}
		const bool several = layers.size() > 1;
		buttonLeft->block(!several);
		buttonRight->block(!several);
		redraw();
	}

	void step(int distance)
	{
		at = (at + layers.size() + distance) % layers.size();
		showLayer();
	}

public:
	TemplatePreviewViewer(std::vector<Layer> layersToShow, size_t first)
		: CWindowObject(0), layers(std::move(layersToShow)), at(first)
	{
		OBJECT_CONSTRUCTION;
		if(at >= layers.size())
			at = 0;
		pos = Rect(Point(0, 0), ENGINE->screenDimensions());
		shade = std::make_shared<TransparentFilledRectangle>(Rect(0, 0, pos.w, pos.h), ColorRGBA(0, 0, 0, 255));
		label = std::make_shared<CLabel>(pos.w / 2, 30, FONT_BIG, ETextAlignment::CENTER, Colors::YELLOW, "");
		buttonLeft = std::make_shared<CButton>(Point(24, pos.h / 2 - 23), AnimationPath::builtin("HSBTNS3"), CButton::tooltip(), [this](){ step(-1); }); // 22x46
		buttonRight = std::make_shared<CButton>(Point(pos.w - 24 - 22, pos.h / 2 - 23), AnimationPath::builtin("HSBTNS5"), CButton::tooltip(), [this](){ step(1); });
		buttonClose = std::make_shared<CButton>(Point(pos.w - 32 - 12, 12), AnimationPath::builtin("settingsWindow/button32"), CButton::tooltip(), [this](){ close(); }, EShortcut::GLOBAL_CANCEL); // Escape: the rule 38 way out
		buttonClose->setTextOverlay("X", FONT_MEDIUM, Colors::YELLOW);
		addUsedEvents(LCLICK);
		showLayer();
	}

	/// every click the viewer gets, beside where its "X" is (the "X" did not close it in a 3440x1440 test: this line says whether the click arrives and where)
	void clickPressed(const Point & cursorPosition) override
	{
		logGlobal->info("Template preview viewer: click at %d,%d; the X button at %d,%d size %dx%d; the window %dx%d", cursorPosition.x, cursorPosition.y,
			buttonClose->pos.x, buttonClose->pos.y, buttonClose->pos.w, buttonClose->pos.h, pos.w, pos.h);
	}
};

class TemplateInfoPanel : public CIntObject
{
	static constexpr int SLIDER_WIDTH = 16;
	static constexpr int STEP = 16; ///< pixels of the text one click on the slider's arrow moves

	std::shared_ptr<FilledTexturePlayerColored> background;
	std::shared_ptr<CSlider> slider;
	Rect area;
	JsonNode info;
	std::vector<std::string> values;
	std::vector<std::string> names;
	std::optional<boost::filesystem::path> module; // the generator module's folder: its Content/config/mapgen/preview holds the pictures' captions and the open layout's frames

	/// DMB (S025, November 5th, Question 7): "allow the player to scroll down to see the full description, but the title should be first, then the previews,
	/// the brief description or most important parts, and then the full/rest of the description". Everything the panel shows is one column, in that order,
	/// scrolled as a whole. The column is made of ordinary widgets that are never part of the window (so none of them takes a click or a key) and drawn
	/// into `rendered`; the panel shows the part of it `scroll` pixels down, under its own frame and beside its own scrollbar.
	struct GalleryFrame
	{
		std::vector<TemplatePreviewViewer::Layer> layers; // one picture per level, stacked top to bottom; or the one composite picture
		std::string legend; // a sprite, or empty
		std::string caption;
		uint32_t milliseconds = 2500;
	};
	struct Sheet
	{
		std::string title;
		std::string specs; // the box of the original game's facts; none when empty
		std::string heading; // the yellow line above the pictures (the open layout's "example maps"); none when empty
		std::vector<GalleryFrame> gallery; // shown one after the other on a timer when there are several
		std::string brief; // the important parts, after the pictures
		std::string body; // the rest
	};
	Sheet sheet;
	size_t galleryAt = 0;
	uint32_t galleryElapsed = 0;

	std::shared_ptr<CIntObject> column;
	std::vector<std::shared_ptr<CIntObject>> columnParts; // the column's widgets (children only point at them); destroyed before the column
	std::unique_ptr<Canvas> rendered;
	int columnHeight = 0;
	int scroll = 0;
	struct PreviewPlace
	{
		Rect place; // in the column
		size_t layer;
	};
	std::vector<PreviewPlace> previewPlaces;
	std::vector<Point> rows; ///< top and bottom of each line of text in the column
	/// S246 (November 15th: the template pictures "should look how the template maps look, but be focused on various templates with whatever the currently
	/// selected water layout is"): the generator's layout of the shown template with the lobby's current settings (water included), drawn over each level's
	/// picture once it lands (MapGenPreview); the module's picture shows until then, and stays when the run fails. Empty: none asked for
	std::string liveKey;
	bool liveShown = false; // the sheet's pictures are the live layout's own (showLive)
	int waterStop = -1; // S279: the water layout the shown row is (showWater); -1 in the template window
	std::vector<std::shared_ptr<MapGenPreviewBox>> liveBoxes;

	static std::string whole(const JsonNode & node)
	{
		return node.isNumber() ? std::to_string(static_cast<int>(node.Float())) : std::string();
	}

	/// the Zones line: the count and the count of each kind; an entry with no fixed zones (the open layout and Random, "zones": 0) has no Zones line,
	/// where it read "Zones 0 ()" (the player's picture, October 22nd 17:4x)
	static std::string zoneCount(const JsonNode & block)
	{
		if(!block["zones"].isNumber() || block["zones"].Float() <= 0)
			return std::string();
		std::string zones = whole(block["zones"]);
		std::string kinds;
		if(block["zonesByKind"].isStruct())
			for(const auto & kind : block["zonesByKind"].Struct())
				kinds += (kinds.empty() ? "" : ", ") + whole(kind.second) + " " + kind.first;
		if(!kinds.empty())
			zones += " (" + kinds + ")";
		return zones;
	}

	int columnWidth() const
	{
		return area.w - SLIDER_WIDTH - 2;
	}

	/// S967: the legend under a picture, in the game's own lettering (the module's sprite has another). The live picture is colored by terrain, so it keeps
	/// only the player's start: the zone colors are the module's example pictures'
	int legend(int y, int width)
	{
		std::vector<std::pair<ColorRGBA, std::string>> items = {{ColorRGBA(230, 20, 20, 255), tabText("template.legend.player")}};
		if(!liveShown)
		{
			items.push_back({ColorRGBA(150, 150, 150, 255), tabText("template.legend.neutral")});
			items.push_back({ColorRGBA(184, 134, 42, 255), tabText("template.legend.start")});
			items.push_back({ColorRGBA(74, 143, 90, 255), tabText("template.legend.treasure")});
		}
		for(size_t i = 0; i < items.size(); ++i)
		{
			const int x = 14 + static_cast<int>(i % 2) * (width / 2 - 8);
			const int top = y + static_cast<int>(i / 2) * 16;
			columnParts.push_back(std::make_shared<TransparentFilledRectangle>(Rect(x, top + 3, 10, 10), items[i].first, ColorRGBA(0, 0, 0, 255), 1));
			columnParts.push_back(std::make_shared<CLabel>(x + 15, top + 8, FONT_SMALL, ETextAlignment::CENTERLEFT, Colors::WHITE, items[i].second));
		}
		return y + static_cast<int>((items.size() + 1) / 2) * 16 + 4;
	}

public:
	/// S967: an entry whose live picture is not made by its own name (a template's subtemplate): the generator's arguments for it, none for no picture
	std::map<int, std::map<std::string, std::string>> liveArgs;

	/// the small picture a list row shows: the module's first picture of the template, empty when it has none
	std::string thumbnail(const std::string & name) const
	{
		const JsonNode & entry = info["templates"][name];
		auto frames = templatePictures(name, entry);
		if(frames.empty() && entry["openLayout"].isBool() && entry["openLayout"].Bool())
			frames = readFrames("frames.json");
		return frames.empty() || frames.front().layers.empty() ? std::string() : frames.front().layers.front().image;
	}

	TemplateInfoPanel(const Rect & area, const JsonNode & infoFile, std::vector<std::string> entryValues, std::vector<std::string> entryNames, std::optional<boost::filesystem::path> moduleFolder)
		: CIntObject(TIME | LCLICK, area.topLeft()), area(area), info(infoFile), values(std::move(entryValues)), names(std::move(entryNames)), module(std::move(moduleFolder))
	{
		OBJECT_CONSTRUCTION;
		pos.w = area.w;
		pos.h = area.h;
		background = std::make_shared<FilledTexturePlayerColored>(Rect(0, 0, area.w, area.h));
		background->setPlayerColor(menuColour());
		// the slider counts lines of STEP pixels: its arrows move by one of its units, which as pixels was 1 a click (December 31st)
		const int viewLines = (area.h - 4) / STEP;
		slider = std::make_shared<CSlider>(Point(area.w - SLIDER_WIDTH - 2, 2), area.h - 4, [this](int to){ scroll = std::min(to * STEP, std::max(0, columnHeight - this->area.h)); redraw(); }, viewLines, viewLines, 0, Orientation::VERTICAL, CSlider::BLUE);
		slider->setScrollStep(2);
		slider->setScrollBounds(pos - slider->pos.topLeft());
		// the scrollbar's track is the game's black, which beside the blue handle read as a black block over half the bar (October 6th); a dark blue of the panel's own
		slider->setTrackColor(ColorRGBA(0, 0, 0, 120)); // over the panel's own texture, so it takes the player's interface color with it
		build();
	}

	/// the module's name for a template's picture: lower case letters and digits, apostrophes dropped, anything else one underscore ("Coldshadow's Fantasy" is coldshadows_fantasy)
	static std::string pictureSlug(const std::string & name)
	{
		std::string slug;
		for(const unsigned char c : name)
		{
			if(std::isalnum(c))
				slug += static_cast<char>(std::tolower(c));
			else if(c != '\'' && !slug.empty() && slug.back() != '_')
				slug += '_';
		}
		while(!slug.empty() && slug.back() == '_')
			slug.pop_back();
		return slug;
	}

	JsonNode previewConfig(const std::string & file) const
	{
		if(!module)
			return JsonNode();
		return moduleJson(*module / "Content" / "config" / "mapgen" / "preview" / file);
	}

	static bool spriteExists(const std::string & imageName)
	{
		return !imageName.empty() && CResourceHandler::get()->existsResource(ImagePath::builtin("SPRITES/" + imageName)); // the loader adds the sprites folder itself, the lookup does not
	}

	/// the frames of a <name>.frames.json: each frame's levels as their own pictures when the module names them ("layers", S025 rows 25.2 and 25.3), else its one picture
	std::vector<GalleryFrame> readFrames(const std::string & framesFile) const
	{
		std::vector<GalleryFrame> result;
		const JsonNode frames = previewConfig(framesFile);
		if(!frames["frames"].isVector())
			return result;
		for(const auto & item : frames["frames"].Vector())
		{
			if(!item["path"].isString())
				continue;
			GalleryFrame entry;
			const std::string path = item["path"].String();
			const std::string folder = path.substr(0, path.find_last_of('/') + 1);
			const auto stem = [](const std::string & file) { return file.substr(0, file.find_last_of('.')); };
			if(item["layers"].isVector())
			{
				const char * const labels[] = {"template.preview.surface", "template.preview.underground"};
				size_t level = 0;
				for(const auto & layer : item["layers"].Vector())
				{
					if(layer["file"].isString() && spriteExists(folder + stem(layer["file"].String())))
						entry.layers.push_back({folder + stem(layer["file"].String()), layer["label"].isString() ? layer["label"].String() : tabText(labels[std::min<size_t>(level, 1)])});
					level++;
				}
			}
			if(entry.layers.empty() && spriteExists(path))
				entry.layers.push_back({path, std::string()});
			if(entry.layers.empty())
				continue;
			if(item["legendFile"].isString() && spriteExists(folder + stem(item["legendFile"].String())))
				entry.legend = folder + stem(item["legendFile"].String());
			entry.caption = item["caption"].isString() ? item["caption"].String() : std::string();
			const double seconds = item["seconds"].isNumber() ? item["seconds"].Float() : 2.5;
			entry.milliseconds = static_cast<uint32_t>(std::max(0.5, seconds) * 1000);
			result.push_back(entry);
		}
		return result;
	}

	/// a picture with no frames file: mapgen/preview/<slug> and the caption of <slug>.json
	std::vector<GalleryFrame> readPicture(const std::string & slug) const
	{
		const std::string image = "mapgen/preview/" + slug;
		if(!spriteExists(image))
			return {};
		GalleryFrame entry;
		entry.layers.push_back({image, std::string()});
		const JsonNode config = previewConfig(slug + ".json");
		entry.caption = config["caption"].isString() ? config["caption"].String() : std::string();
		return {entry};
	}

	/// a template's own pictures (the module's `preview` name in template-info.json when it gives one, else the slug of the template's name)
	std::vector<GalleryFrame> templatePictures(const std::string & name, const JsonNode & entry) const
	{
		const std::string slug = entry["preview"].isString() ? entry["preview"].String() : pictureSlug(name);
		if(slug.empty())
			return {};
		// DMB (November 2nd): a template with a <slug>.frames.json shows one picture per size it supports, one after the other, like the open layout's gallery
		auto frames = readFrames(slug + ".frames.json");
		return frames.empty() ? readPicture(slug) : frames;
	}

	/// makes the column for `sheet` and the gallery's current frame, and draws it; the scroll stays where it was unless `toTop`
	void build(bool toTop = true)
	{
		const int width = columnWidth();
		previewPlaces.clear();
		columnParts.clear();
		rows.clear();
		// where each line of text stands in the column, so that none is shown cut in half at the window's edge (the lead, December 31st)
		const int small = static_cast<int>(ENGINE->renderHandler().loadFont(FONT_SMALL)->getLineHeight());
		const auto keepRows = [this, small](int top, int textHeight)
		{
			for(int at = 0; at < textHeight; at += small)
				rows.emplace_back(top + at, top + std::min(at + small, textHeight));
		};
		column = std::make_shared<CIntObject>();
		if(column->parent)
			column->parent->removeChild(column.get()); // made while a window is being built: it must stay outside every window
		// S1003: an open window switches on what is made in it, and the detached column stayed on: each of its texts and pictures then drew itself at
		// the screen's upper left corner as well, a second panel beside the window on a wide screen
		if(column->isActive())
			column->deactivate();
		column->moveTo(Point(0, 0));
		{
			OBJECT_CONSTRUCTION_TARGETED(column.get());
			const auto keep = [this](auto widget) { columnParts.push_back(widget); return widget; };
			auto columnBackground = keep(std::make_shared<FilledTexturePlayerColored>(Rect(0, 0, width, 1)));
			columnBackground->setPlayerColor(menuColour());
			keep(std::make_shared<CLabel>(width / 2, 22, FONT_MEDIUM, ETextAlignment::CENTER, Colors::YELLOW, sheet.title));
			rows.emplace_back(12, 32);
			int y = 44;
			if(!sheet.gallery.empty())
			{
				const GalleryFrame & shown = sheet.gallery[galleryAt % sheet.gallery.size()];
				if(!sheet.heading.empty())
				{
					keep(std::make_shared<CLabel>(width / 2, y + 10, FONT_SMALL, ETextAlignment::CENTER, Colors::YELLOW, sheet.heading));
					keepRows(y + 10 - small / 2, small);
					y += 22;
				}
				// November 5th: "give the template previews the entire width of the description/preview sidebar" and "stack underground preview vertically";
				// each picture spans the column from the panel's frame to the scrollbar, in its own proportions
				const int pictureWidth = width - 2 * 2;
				const auto placeImage = [&](const std::string & imageName) -> Rect
				{
					// S246: a live level has no sprite: its square is kept free for the live picture
					if(imageName.empty())
						return Rect(Point(2, y), Point(pictureWidth, pictureWidth));
					auto image = ENGINE->renderHandler().loadImage(ImagePath::builtin(imageName), EImageBlitMode::OPAQUE);
					if(!image || image->width() <= 0 || image->height() <= 0)
						return Rect();
					const Point size(pictureWidth, std::max(1, static_cast<int>(static_cast<double>(image->height()) * pictureWidth / image->width() + 0.5)));
					auto picture = keep(std::make_shared<CPicture>(image, Point(2, y)));
					picture->scaleTo(size);
					return Rect(Point(2, y), size);
				};
				for(size_t layer = 0; layer < shown.layers.size(); layer++)
				{
					if(!shown.layers[layer].label.empty())
					{
						keep(std::make_shared<CLabel>(width / 2, y + 10, FONT_SMALL, ETextAlignment::CENTER, Colors::YELLOW, shown.layers[layer].label));
						keepRows(y + 10 - small / 2, small);
						y += 22;
					}
					const Rect placed = placeImage(shown.layers[layer].image);
					if(placed.w > 0)
					{
						previewPlaces.push_back({placed, layer});
						y += placed.h + 6;
					}
				}
				if(!shown.legend.empty())
				{
					const int legendTop = y;
					y = legend(y, width);
					for(int at = legendTop; at + 16 <= y; at += 16)
						rows.emplace_back(at, at + 16);
				}
				if(!shown.caption.empty())
				{
					auto caption = keep(std::make_shared<CMultiLineLabel>(Rect(14, y, width - 28, 200), FONT_SMALL, ETextAlignment::TOPCENTER, Colors::WHITE));
					caption->setText(shown.caption);
					caption->pos.h = caption->textSize.y;
					keepRows(y, caption->textSize.y);
					y += caption->textSize.y + 8;
				}
			}
			// November 5th: "the title should be first, then the previews, the brief description or most important parts, and then the full/rest of the
			// description": the original game's facts box is part of the rest, after the brief
			for(const std::string * text : {&sheet.brief, &sheet.specs, &sheet.body})
			{
				if(text->empty())
					continue;
				if(text == &sheet.specs)
				{
					auto specs = keep(std::make_shared<CMultiLineLabel>(Rect(24, y + 30, width - 48, 400), FONT_SMALL, ETextAlignment::TOPLEFT, Colors::WHITE));
					specs->setText(sheet.specs);
					const int boxHeight = 36 + specs->textSize.y + 10;
					specs->pos.h = specs->textSize.y;
					keep(std::make_shared<TransparentFilledRectangle>(Rect(12, y, width - 24, boxHeight), ColorRGBA(0, 0, 0, 0), ColorRGBA(212, 175, 55, 255), 1));
					keep(std::make_shared<CLabel>(width / 2, y + 16, FONT_SMALL, ETextAlignment::CENTER, Colors::YELLOW, tabText("template.details.specs")));
					keepRows(y + 16 - small / 2, small);
					keepRows(y + 30, specs->textSize.y);
					y += boxHeight + 10;
					continue;
				}
				auto label = keep(std::make_shared<CMultiLineLabel>(Rect(14, y, width - 28, 20000), FONT_SMALL, ETextAlignment::TOPLEFT, Colors::WHITE));
				label->setText(*text);
				label->pos.h = label->textSize.y;
				keepRows(y, label->textSize.y);
				y += label->textSize.y + 10;
			}
			columnHeight = std::max(y + 4, area.h);
			columnBackground->pos.h = columnHeight;
		}
		rendered = std::make_unique<Canvas>(Point(width, columnHeight), CanvasScalingPolicy::AUTO);
		column->showAll(*rendered);

		const int view = area.h - 4;
		slider->setAmount(view / STEP + (std::max(0, columnHeight - 4 - view) + STEP - 1) / STEP);
		slider->block(columnHeight - 4 <= view);
		if(toTop)
			slider->scrollTo(0, false);
		scroll = std::min(slider->getValue() * STEP, std::max(0, columnHeight - 4 - view));
	}

	void showAll(Canvas & to) override
	{
		background->showAll(to);
		if(rendered)
		{
			const int view = area.h - 4;
			// whole lines only: one that the top or the bottom edge would cut is left out
			int top = scroll + 2;
			int bottom = top + std::min(view, columnHeight - top);
			for(const auto & row : rows)
				if(row.x < top && row.y > top)
					top = row.y;
			for(const auto & row : rows)
				if(row.x < bottom && row.y > bottom)
					bottom = row.x;
			Canvas visible(*rendered, Rect(0, top, columnWidth(), std::max(0, bottom - top)));
			to.draw(visible, pos.topLeft() + Point(0, top - scroll));
			// S246: the live layout over each level's picture that is wholly in view
			if(!liveKey.empty())
			{
				if(liveBoxes.size() != previewPlaces.size())
				{
					liveBoxes.clear();
					for(const auto & place : previewPlaces)
						liveBoxes.push_back(std::make_shared<MapGenPreviewBox>(Rect(0, 0, place.place.w, place.place.h), liveKey, false, static_cast<int>(place.layer)));
				}
				for(size_t i = 0; i < previewPlaces.size(); ++i)
				{
					const Rect onScreen(pos.topLeft() + Point(previewPlaces[i].place.x, previewPlaces[i].place.y - scroll), Point(previewPlaces[i].place.w, previewPlaces[i].place.h));
					if(onScreen.y < pos.y + 2 || onScreen.y + onScreen.h > pos.y + 2 + view)
						continue;
					liveBoxes[i]->pos = onScreen;
					liveBoxes[i]->showAll(to);
				}
			}
		}
		to.drawBorder(Rect(pos.topLeft(), Point(area.w, area.h)), ColorRGBA(255, 255, 255, 70), 1); // the lobby boxes' light edge, on any interface color
		slider->showAll(to);
	}

	/// a click on a picture opens that level at full screen (S025 row 25.4)
	void clickPressed(const Point & cursorPosition) override
	{
		const Point inColumn = cursorPosition - pos.topLeft() + Point(0, scroll);
		if(cursorPosition.x >= slider->pos.x || sheet.gallery.empty())
			return;
		for(const auto & place : previewPlaces)
		{
			if(!place.place.isInside(inColumn))
				continue;
			const GalleryFrame & shown = sheet.gallery[galleryAt % sheet.gallery.size()];
			if(place.layer < shown.layers.size() && shown.layers[place.layer].image.empty())
				return; // S246: a live picture has no sprite for the full-screen viewer
			std::vector<TemplatePreviewViewer::Layer> layers = shown.layers;
			for(auto & layer : layers)
				if(layer.label.empty())
					layer.label = shown.caption;
			ENGINE->windows().createAndPushWindow<TemplatePreviewViewer>(layers, place.layer);
			return;
		}
	}

	void tick(uint32_t msPassed) override
	{
		if(!liveShown && !liveKey.empty())
		{
			if(const JsonNode * layout = MapGenPreview::landedLayout(liveKey))
			{
				liveShown = true;
				showLive(*layout);
				return;
			}
		}
		if(sheet.gallery.size() < 2)
			return;
		galleryElapsed += msPassed;
		if(galleryElapsed < sheet.gallery[galleryAt % sheet.gallery.size()].milliseconds)
			return;
		galleryElapsed = 0;
		galleryAt = (galleryAt + 1) % sheet.gallery.size();
		build(false);
		redraw();
	}

	int shown = -2;

	using CIntObject::show; // the id overload below must not hide the drawing one (clang's -Woverloaded-virtual, -Werror)

	void setSheet(Sheet next)
	{
		sheet = std::move(next);
		galleryAt = 0;
		galleryElapsed = 0;
		build(true);
	}

	/// the entry with this id (an index of the list the window was made from; -1 for none, when a search matches nothing); a repeat is ignored
	void show(int id)
	{
		if(id == shown)
			return;
		shown = id;
		liveKey.clear();
		liveShown = false;
		liveBoxes.clear();
		Sheet next;
		if(id < 0 || id >= static_cast<int>(values.size()))
		{
			setSheet(std::move(next));
			return;
		}
		std::string value = values[id];
		// the module's own entries for the open layout and Random (OmniMapGen 0.3.15) have their own text and facts in template-info.json: the row's own
		// name finds its entry, so the panel always describes the row the list shows; a row named by the tab's own text falls back to the first entry
		// marked
		if((value.empty() || value == RANDOM_TEMPLATE) && id < static_cast<int>(names.size()))
		{
			for(const auto & item : info["templates"].Struct())
			{
				if(boost::iequals(item.first, names[id]))
				{
					value = item.first;
					break;
				}
			}
		}
		if(value.empty() || value == RANDOM_TEMPLATE)
		{
			for(const auto & item : info["templates"].Struct())
			{
				const JsonNode & flag = item.second[value.empty() ? "openLayout" : "randomEntry"];
				if(flag.isBool() && flag.Bool())
				{
					value = item.first;
					break;
				}
			}
		}
		if(value.empty())
		{
			// the entry in the list is cut to the list's width: the whole line is the first line here
			next.title = tabText("template.details.noneTitle");
			next.heading = tabText("template.details.layoutOpen");
			next.gallery = readFrames("frames.json");
			next.brief = "{" + tabText("template.none") + "}";
			next.body = tabText("template.details.none");
			setSheet(std::move(next));
			return;
		}
		if(value == RANDOM_TEMPLATE)
		{
			next.title = tabText("template.random");
			next.body = tabText("template.details.random");
			setSheet(std::move(next));
			return;
		}
		next.title = value;
		const JsonNode & entry = info["templates"][value];
		if(!entry.isStruct())
		{
			next.body = tabText("template.details.missing");
			setSheet(std::move(next));
			return;
		}
		std::string lines;
		const auto line = [&lines](const std::string & label, const std::string & content)
		{
			if(!content.empty())
				lines += "{" + label + "} " + content + "\n";
		};
		const JsonNode & original = entry["original"];
		if(original.isStruct())
		{
			// the module's own block of the original template's facts (and nothing else), with what was checked
			const auto text = [&original](const char * key) { return original[key].isString() ? original[key].String() : std::string(); };
			std::string size = whole(original["sizeMin"]);
			if(!whole(original["sizeMax"]).empty() && whole(original["sizeMax"]) != size)
				size += (size.empty() ? "" : " ") + tabText("template.details.to") + " " + whole(original["sizeMax"]);
			if(!size.empty())
				size += " " + tabText("template.details.tiles");
			if(!text("sizeNames").empty() && !size.empty())
				size += " (" + text("sizeNames") + ")";
			line(tabText("template.details.size"), size);
			line(tabText("template.details.players"), text("players"));
			line(tabText("template.details.humans"), text("humans"));
			line(tabText("template.details.humanStarts"), whole(original["humanStartZones"]));
			line(tabText("template.details.computerStarts"), whole(original["computerStartZones"]));
			if(original["levels"].isNumber())
				line(tabText("template.details.levels"), tabText(original["levels"].Integer() >= 2 ? "template.details.levelsTwo" : "template.details.levelsOne"));
			line(tabText("template.details.zones"), zoneCount(original));
			line(tabText("template.details.checked"), text("checked"));
		}
		else
		{
			std::string size = whole(entry["originalSizeMin"]);
			if(!whole(entry["originalSizeMax"]).empty() && whole(entry["originalSizeMax"]) != size)
				size += (size.empty() ? "" : " ") + tabText("template.details.to") + " " + whole(entry["originalSizeMax"]);
			if(!size.empty())
				size += " " + tabText("template.details.tiles");
			if(entry["originalSizeNames"].isString() && !size.empty())
				size += " (" + entry["originalSizeNames"].String() + ")";
			line(tabText("template.details.size"), size);
			std::string players = whole(entry["playersMin"]);
			if(!whole(entry["playersMax"]).empty() && whole(entry["playersMax"]) != players)
				players += (players.empty() ? "" : " ") + tabText("template.details.to") + " " + whole(entry["playersMax"]);
			line(tabText("template.details.players"), players);
			line(tabText("template.details.humans"), whole(entry["humansMax"]));
			if(entry["originalLevels"].isNumber())
				line(tabText("template.details.levels"), tabText(entry["originalLevels"].Integer() >= 2 ? "template.details.levelsTwo" : "template.details.levelsOne"));
			line(tabText("template.details.zones"), zoneCount(entry));
		}
		if(!lines.empty() && lines.back() == '\n')
			lines.pop_back();
		next.specs = lines;

		// after the pictures: the module's brief text (S025 row 25.7, when it gives one), then what this suite does with the template (the module's
		// underground sentence names the original's levels first and then what the suite adds, after a semicolon; the part after it stands here) and the
		// full description
		if(entry["brief"].isString())
			next.brief = entry["brief"].String();
		std::string text;
		const std::string underground = entry["underground"].isString() ? entry["underground"].String() : std::string();
		const auto cut = underground.find("; ");
		if(cut != std::string::npos)
		{
			std::string ours = underground.substr(cut + 2);
			if(!ours.empty())
				ours[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(ours[0])));
			text += "{" + tabText("template.details.underground") + "} " + ours + "\n\n";
		}
		if(entry["description"].isString())
			text += entry["description"].String();
		next.body = text;
		next.gallery = templatePictures(value, entry);
		// the module's open layout is an entry of the list now (Classic), with no picture of its own: the gallery of generated examples stands there, as it did on "None"
		if(next.gallery.empty() && entry["openLayout"].isBool() && entry["openLayout"].Bool())
		{
			next.heading = tabText("template.details.layoutOpen");
			next.gallery = readFrames("frames.json");
		}
		setSheet(std::move(next));
		const auto * start = GAME->server().si.get();
		// Random gets none (its pick changes with the seed, so no one picture is true for it); the open layout (Classic, stored empty) is the generator
		// with no --template
		std::map<std::string, std::string> replaced = {{"--template", values[id]}};
		if(const auto found = liveArgs.find(id); found != liveArgs.end())
			replaced = found->second;
		if(!replaced.empty() && values[id] != RANDOM_TEMPLATE && start && start->mapGenOptions && MapGenPreview::applies(*start->mapGenOptions))
			liveKey = MapGenPreview::requestWith(*start->mapGenOptions, *start, replaced);
	}

	/// S279: the water layout window's row (WaterLayoutMenu): its name, the module's picture until the live one lands, its one line and its description.
	/// The live picture is the selected template made with this layout (S246), as a click on it would set the water; Random has none (its layout changes
	/// with the seed). A repeat of the shown row is ignored
	void showWater(int id, int stop, const std::string & title, const std::string & brief, const std::string & body, const std::string & picture)
	{
		if(id == shown)
			return;
		shown = id;
		waterStop = stop;
		liveKey.clear();
		liveShown = false;
		liveBoxes.clear();
		Sheet next;
		next.title = title;
		next.brief = brief;
		next.body = body;
		if(!picture.empty())
		{
			GalleryFrame frame;
			frame.layers.push_back({picture, std::string()});
			next.gallery.push_back(frame);
		}
		setSheet(std::move(next));
		const auto * start = GAME->server().si.get();
		if(stop < 0 || stop == WATER_SHAPE_RANDOM || !start || !start->mapGenOptions || !MapGenPreview::applies(*start->mapGenOptions))
			return;
		const JsonNode & params = persistentStorage["mapGen"]["params"];
		const int content = params["waterContent"].isNumber() ? static_cast<int>(params["waterContent"].Float()) : -2;
		std::map<std::string, std::string> replaced = {{"--bio.waterShape", std::to_string(stop)}};
		// as a click on this layout does: Islands content goes back to Normal with any layout but Islands, and Template with any but Template
		if((content == WATER_ISLANDS && stop != WATER_SHAPE_ISLANDS) || (content == WATER_TEMPLATE && stop != WATER_SHAPE_TEMPLATE))
			replaced["--bio.waterContent"] = std::to_string(WATER_NORMAL);
		liveKey = MapGenPreview::requestWith(*start->mapGenOptions, *start, replaced);
	}

	/// S246 (November 15th: "we should be sure to be careful that these are accurate"): once the shown template's live layout lands, the pictures are
	/// that layout's own levels (a level the lobby's settings do not make is not shown) and the caption says what made them; the module's legend stays
	void showLive(const JsonNode & layout)
	{
		GalleryFrame live;
		const size_t levels = layout["layout"].Vector().size();
		for(size_t level = 0; level < levels; ++level)
			live.layers.push_back({std::string(), levels > 1 ? tabText(level == 0 ? "template.preview.surface" : "template.preview.underground") : std::string()});
		for(const auto & frame : sheet.gallery)
			if(live.legend.empty() && !frame.legend.empty())
				live.legend = frame.legend;
		const JsonNode & params = persistentStorage["mapGen"]["params"];
		// a fresh profile stores no water content: the generator's default is None (knobs.js waterContent default 0); the caption read "water:" and nothing
		const int content = params["waterContent"].isNumber() ? static_cast<int>(params["waterContent"].Float()) : WATER_NONE;
		// the water layout window's row shows its own layout (S279), the template window the lobby's
		const int shape = waterStop >= 0 ? waterStop : (params["waterShape"].isNumber() ? static_cast<int>(params["waterShape"].Float()) : -1);
		// S935 (December 30th: "attention to detail on the template screen"): the line never ends in an empty "water:". Without a stored layout the
		// amount says which it is (WATER_CHOICES), and with neither a layout nor an amount it is the generator's draw
		int named = shape;
		for(const auto & choice : WATER_CHOICES)
			if(named < 0 && choice.content == content)
				named = choice.shape;
		if(named < 0 && content == WATER_TEMPLATE)
			named = WATER_SHAPE_TEMPLATE;
		std::string water;
		if(content == WATER_NONE)
			water = tabText("template.preview.noWater");
		else if(named == WATER_SHAPE_TEMPLATE) // the module's stop is called "Template", which says nothing in this line
			water = tabText("template.preview.templateWater");
		else if(named >= 0 && LIBRARY->generaltexth->identifierExists("vcmi.mapGen.waterShape.stop" + std::to_string(named)))
			water = LIBRARY->generaltexth->translate("vcmi.mapGen.waterShape.stop" + std::to_string(named));
		else
			water = tabText("random");
		std::string caption = tabText("template.preview.live");
		const auto put = [&caption](const std::string & name, const std::string & value) { boost::algorithm::replace_all(caption, "{" + name + "}", value); };
		put("width", std::to_string(layout["size"]["w"].Integer()));
		put("height", std::to_string(layout["size"]["h"].Integer()));
		put("players", std::to_string(layout["starts"].Vector().size()));
		put("levels", tabText(levels > 1 ? "template.preview.twoLevels" : "template.preview.oneLevel"));
		put("water", water);
		live.caption = caption;
		sheet.heading.clear(); // the open layout's "example maps" line: these are not the examples any more
		sheet.gallery = {live};
		galleryAt = 0;
		galleryElapsed = 0;
		liveBoxes.clear();
		build(false);
		redraw();
	}
};

/// DMB (S279, November 16th: "woah what the fuck. this menu for water templates was not intended....the old template list side-by-side with the previews
/// and descriptions is what was desired"; the player approved the mockup s279_water_list_mockup.png on November 17th, S289: "Yes, build it as mocked up"). The
/// layouts as the template window's list, the highlighted one's picture, caption, one line and description in the template window's panel beside it
/// (TemplateInfoPanel::showWater). The picture is S246's live one (the selected template made with that layout), the module's water_<id> picture until it
/// lands; Random has none (its layout changes with the seed). Random's and Template's texts are DMB's own, from the generator's rule
/// (stockChoices.js applyWaterContent), where the module's template-info.json describes only the seven layouts.
class WaterLayoutMenu : public CObjectListWindow
{
	std::shared_ptr<TemplateInfoPanel> panel;
	std::vector<int> stops;
	JsonNode info;
	std::optional<boost::filesystem::path> module;
	std::vector<std::string> names;

	static std::string pictureFor(const std::optional<boost::filesystem::path> & module, const std::string & slug)
	{
		const auto exists = [](const std::string & image) { return CResourceHandler::get()->existsResource(ImagePath::builtin("SPRITES/" + image)); };
		if(module)
		{
			std::ifstream in((*module / "Content" / "config" / "mapgen" / "preview" / (slug + ".frames.json")).c_str(), std::ios::binary);
			if(in)
			{
				const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
				const JsonNode frames(text.data(), text.size(), slug + ".frames.json");
				std::string first;
				for(const auto & frame : frames["frames"].Vector())
				{
					if(!frame["path"].isString() || !exists(frame["path"].String()))
						continue;
					if(frame["preferred"].isBool() && frame["preferred"].Bool())
						return frame["path"].String();
					if(first.empty())
						first = frame["path"].String();
				}
				if(!first.empty())
					return first;
			}
		}
		const std::string single = "mapgen/preview/" + slug;
		return exists(single) ? single : std::string();
	}

	/// the panel shows the row with this index of the list (-1, a search that matches nothing: an empty panel)
	void showRow(int index)
	{
		static const char * const IDS[] = {"lakes", "coastal", "continental", "mediterranean", "highland", "islands", "archipelago"};
		if(index < 0 || index >= static_cast<int>(names.size()))
		{
			panel->showWater(-1, -1, std::string(), std::string(), std::string(), std::string());
			return;
		}
		const int stop = index < static_cast<int>(stops.size()) ? stops[index] : -1;
		const bool known = stop >= 0 && stop < 7;
		static const JsonNode none;
		const JsonNode & entry = known ? info["waterLayouts"][IDS[stop]] : none;
		const std::string title = entry["label"].isString() ? entry["label"].String() : names[index];
		std::string brief = entry["oneLine"].isString() ? entry["oneLine"].String() : std::string();
		std::string body = entry["description"].isString() ? entry["description"].String() : std::string();
		if(stop == WATER_SHAPE_RANDOM || stop == WATER_SHAPE_TEMPLATE)
		{
			const std::string id = stop == WATER_SHAPE_RANDOM ? "random" : "template";
			brief = tabText("water.layout." + id + ".brief");
			body = tabText("water.layout." + id + ".body");
		}
		const std::string picture = known ? pictureFor(module, std::string("water_") + IDS[stop]) : std::string();
		panel->showWater(index, stop, title, brief, body, picture);
	}

public:
	WaterLayoutMenu(const std::vector<std::string> & rowNames, const std::vector<int> & rowStops, const JsonNode & infoFile, const std::optional<boost::filesystem::path> & moduleFolder,
		const std::string & title, std::function<void(int)> callback, size_t current)
		: CObjectListWindow(rowNames, nullptr, title, std::string(), callback, current, std::vector<std::shared_ptr<IImage>>(), true)
		, stops(rowStops), info(infoFile), module(moduleFolder), names(rowNames)
	{
		OBJECT_CONSTRUCTION;
		// the template window's panel, its size and place (TemplateListWindow)
		const int gap = 6, width = 310, height = 560;
		panel = std::make_shared<TemplateInfoPanel>(Rect(pos.w + gap, (pos.h - height) / 2, width, height), info, std::vector<std::string>(), names, module);
		showRow(static_cast<int>(current));
		// the panel follows the highlight however it moved (a click, the arrow keys, a search narrowing the list)
		onSelectionChanged = [this]() { showRow(idAt(selected)); panel->redraw(); };
		moveBy(Point(-(width + gap) / 2, 0)); // the list and the panel together stay centred
	}
};

/// the template list, with the panel beside it
/// S967, S936 (December 30th: "the template listing column [is] the smallest element/window on screen"; December 31st, on the picture of this window:
/// "the window is good, but the background texture is not....it should be the same blue as the rest of the stock ui, and change with it according to user
/// settings"): the list is the main part, every template with its picture and line, a template's subtemplates under it (S926), the picked one's picture
/// and text on the right. The background and frame are the lobby's own, in the player's interface color.
class TemplateWindow : public CWindowObject
{
	static constexpr int WIDTH = 772, HEIGHT = 570, TOP = 54, LIST_X = 12, LIST_W = 446, LIST_H = 462, ROW_H = 66, SUB_H = 42, GAP = 4;

	/// a row of the list: entry is the template's place in `names`, scenario the subtemplate's number under it (-1 for the template's own row)
	struct Row
	{
		int entry;
		int scenario;
	};

	class RowWidget : public CIntObject
	{
	public:
		std::vector<std::shared_ptr<CIntObject>> parts;
		std::function<void()> onClick;
		std::function<void()> onDouble;
		explicit RowWidget(const Rect & area) : CIntObject(LCLICK | DOUBLECLICK, area.topLeft())
		{
			pos.w = area.w;
			pos.h = area.h;
		}
		void clickPressed(const Point &) override { onClick(); }
		void clickDouble(const Point &) override { onDouble(); }
	};

	std::vector<std::string> names;
	std::vector<std::string> values;
	std::vector<std::string> scenarios; // "Random" first, as the module numbers them
	std::set<std::string> parents;      // the templates that have them
	std::vector<std::string> pictures;  // one per entry
	JsonNode info;
	std::function<void(int, int)> accept;

	std::shared_ptr<FilledTexturePlayerColored> background;
	std::shared_ptr<CLabel> title;
	std::shared_ptr<TransparentFilledRectangle> listFrame;
	std::shared_ptr<TransparentFilledRectangle> searchFrame;
	std::shared_ptr<CTextInput> searchBox;
	std::shared_ptr<CLabel> searchHint;
	std::shared_ptr<CSlider> slider;
	std::shared_ptr<TemplateInfoPanel> panel;
	std::shared_ptr<CButton> ok;
	std::shared_ptr<CButton> cancel;
	std::vector<std::shared_ptr<RowWidget>> widgets;

	std::vector<Row> rows;
	std::string search;
	int entry = 0;
	int scenario = 0;
	int first = 0;
	bool dirty = false; // the rows are built again at the next tick: a row is never destroyed inside its own click

	bool hasScenarios(int at) const
	{
		return at >= 0 && at < static_cast<int>(values.size()) && scenarios.size() > 1 && parents.count(values[at]);
	}

	static int heightOf(const Row & row)
	{
		return row.scenario < 0 ? ROW_H : SUB_H;
	}

	void listRows()
	{
		const std::string wanted = boost::to_lower_copy(search);
		const auto matches = [&wanted](const std::string & text) { return wanted.empty() || boost::to_lower_copy(text).find(wanted) != std::string::npos; };
		rows.clear();
		for(int i = 0; i < static_cast<int>(names.size()); ++i)
		{
			std::vector<Row> under;
			if(hasScenarios(i))
				for(int n = 0; n < static_cast<int>(scenarios.size()); ++n)
					if(matches(names[i]) || matches(scenarios[n]))
						under.push_back({i, n});
			if(!matches(names[i]) && under.empty())
				continue;
			rows.push_back({i, -1});
			rows.insert(rows.end(), under.begin(), under.end());
		}
	}

	/// the first row from which every later one fits: how far the list scrolls
	int lastFirst() const
	{
		int used = 0;
		for(int i = static_cast<int>(rows.size()) - 1; i >= 0; --i)
		{
			used += heightOf(rows[i]) + GAP;
			if(used > LIST_H)
				return i + 1;
		}
		return 0;
	}

	bool isPicked(const Row & row) const
	{
		return row.entry == entry && row.scenario == (hasScenarios(entry) ? scenario : -1);
	}

	std::string lineOf(const std::string & name) const
	{
		const JsonNode & line = info["templates"][name]["oneLine"];
		return line.isString() ? line.String() : std::string();
	}

	/// a row's line as it fits: one too wide ends on a whole word with "...", never in the middle of a letter (the lead, December 31st)
	static std::string fitted(std::string text, int width)
	{
		const auto & font = ENGINE->renderHandler().loadFont(FONT_SMALL);
		if(static_cast<int>(font->getStringWidth(text.c_str())) <= width)
			return text;
		for(size_t space = text.rfind(' '); space != std::string::npos; space = text.rfind(' '))
		{
			text.resize(space);
			if(static_cast<int>(font->getStringWidth((text + "...").c_str())) <= width)
				break;
		}
		return text + "...";
	}

	void build()
	{
		dirty = false;
		OBJECT_CONSTRUCTION;
		widgets.clear();
		first = std::clamp(first, 0, lastFirst());
		int y = TOP + 2;
		for(int i = first; i < static_cast<int>(rows.size()); ++i)
		{
			const Row row = rows[i];
			const int height = heightOf(row);
			if(y + height > TOP + LIST_H)
				break;
			const int indent = row.scenario < 0 ? 0 : 44;
			auto widget = std::make_shared<RowWidget>(Rect(LIST_X + 4 + indent, y, LIST_W - 8 - indent, height));
			widget->onClick = [this, row]()
			{
				const bool same = entry == row.entry;
				entry = row.entry;
				scenario = row.scenario >= 0 ? row.scenario : same ? scenario : 0;
				dirty = true;
			};
			widget->onDouble = [this]() { choose(); };
			{
				OBJECT_CONSTRUCTION_TARGETED(widget.get());
				auto & parts = widget->parts;
				const bool picked = isPicked(row);
				parts.push_back(std::make_shared<TransparentFilledRectangle>(Rect(0, 0, widget->pos.w, height), ColorRGBA(0, 0, 0, picked ? 120 : 60),
					picked ? ColorRGBA(255, 222, 0, 255) : ColorRGBA(255, 255, 255, 30), picked ? 2 : 1));
				if(row.scenario < 0)
				{
					const std::string & picture = pictures[row.entry];
					const Point size(ROW_H - 8, ROW_H - 8);
					if(!picture.empty())
					{
						auto image = std::make_shared<CPicture>(ImagePath::builtin(picture), Point(4, 4));
						image->scaleTo(size);
						parts.push_back(image);
					}
					else
					{
						parts.push_back(std::make_shared<TransparentFilledRectangle>(Rect(Point(4, 4), size), ColorRGBA(0, 0, 0, 120), ColorRGBA(255, 255, 255, 60), 1));
						parts.push_back(std::make_shared<CLabel>(4 + size.x / 2, 4 + size.y / 2, FONT_BIG, ETextAlignment::CENTER, Colors::YELLOW, "?"));
					}
					parts.push_back(std::make_shared<CLabel>(ROW_H + 6, 20, FONT_MEDIUM, ETextAlignment::CENTERLEFT, Colors::YELLOW, names[row.entry], widget->pos.w - ROW_H - 12));
					parts.push_back(std::make_shared<CLabel>(ROW_H + 6, 45, FONT_SMALL, ETextAlignment::CENTERLEFT, Colors::WHITE, fitted(lineOf(names[row.entry]), widget->pos.w - ROW_H - 12)));
				}
				else
				{
					parts.push_back(std::make_shared<CLabel>(10, 12, FONT_SMALL, ETextAlignment::CENTERLEFT, Colors::YELLOW, scenarios[row.scenario], widget->pos.w - 16));
					parts.push_back(std::make_shared<CLabel>(10, 30, FONT_SMALL, ETextAlignment::CENTERLEFT, Colors::WHITE,
						fitted(row.scenario == 0 ? tabText("template.scenarioRandom") : lineOf(scenarios[row.scenario]), widget->pos.w - 16)));
				}
			}
			widgets.push_back(widget);
			y += height + GAP;
		}
		slider->setAmount(lastFirst() + 1);
		slider->scrollTo(first, false);
		slider->block(lastFirst() == 0);
		// the panel's entries are the list's, then the subtemplates
		panel->show(hasScenarios(entry) ? static_cast<int>(names.size()) + scenario : entry);
		redraw();
	}

	/// the picked row brought into view (the arrow keys, the row the window opens on)
	void reveal()
	{
		for(int i = 0; i < static_cast<int>(rows.size()); ++i)
		{
			if(!isPicked(rows[i]))
				continue;
			first = std::min(first, i);
			const auto fits = [this](int from, int target)
			{
				int used = 0;
				for(int k = from; k <= target; ++k)
					used += heightOf(rows[k]) + GAP;
				return used <= LIST_H;
			};
			while(!fits(first, i))
				first++;
			return;
		}
	}

	void step(int by)
	{
		if(rows.empty())
			return;
		int at = -1;
		for(int i = 0; i < static_cast<int>(rows.size()) && at < 0; ++i)
			if(isPicked(rows[i]))
				at = i;
		int next = std::clamp(at + by, 0, static_cast<int>(rows.size()) - 1);
		// a template with subtemplates is picked through them: its own row is passed over
		if(rows[next].scenario < 0 && hasScenarios(rows[next].entry) && next + by >= 0 && next + by < static_cast<int>(rows.size()))
			next += by;
		entry = rows[next].entry;
		scenario = std::max(rows[next].scenario, 0);
		reveal();
		dirty = true;
	}

	void choose()
	{
		const int picked = entry;
		const int under = hasScenarios(entry) ? scenario : -1;
		const auto done = accept;
		close();
		done(picked, under);
	}

	void tick(uint32_t) override
	{
		if(dirty)
			build();
	}

	void keyPressed(EShortcut key) override
	{
		if(key == EShortcut::MOVE_UP)
			step(-1);
		if(key == EShortcut::MOVE_DOWN)
			step(1);
	}

	void showAll(Canvas & to) override
	{
		CWindowObject::showAll(to);
		CMessage::drawBorder(menuColour(), to, pos.w + 28, pos.h + 29, pos.x - 14, pos.y - 15); // the game's own dialog frame, in the interface's color
	}

public:
	TemplateWindow(std::vector<std::string> entryNames, std::vector<std::string> entryValues, std::vector<std::string> subtemplates, std::set<std::string> withSubtemplates,
		const JsonNode & infoFile, const std::optional<boost::filesystem::path> & moduleFolder, const std::string & heading, size_t current, int currentScenario,
		std::function<void(int, int)> onAccept)
		: CWindowObject(0), names(std::move(entryNames)), values(std::move(entryValues)), scenarios(std::move(subtemplates)), parents(std::move(withSubtemplates)),
		  info(infoFile), accept(std::move(onAccept)), entry(static_cast<int>(current))
	{
		OBJECT_CONSTRUCTION;
		pos = Rect(0, 0, WIDTH, HEIGHT);
		center();
		scenario = std::clamp(currentScenario, 0, std::max(static_cast<int>(scenarios.size()) - 1, 0));
		addUsedEvents(KEYBOARD | TIME);

		background = std::make_shared<FilledTexturePlayerColored>(Rect(0, 0, WIDTH, HEIGHT));
		background->setPlayerColor(menuColour());
		title = std::make_shared<CLabel>(20, 27, FONT_BIG, ETextAlignment::CENTERLEFT, Colors::YELLOW, heading);
		const Rect box(282, 17, 190, 20);
		searchFrame = std::make_shared<TransparentFilledRectangle>(Rect(box.x - 1, box.y - 1, box.w + 2, box.h + 2), ColorRGBA(0, 0, 0, 100), ColorRGBA(255, 255, 255, 70), 1);
		searchHint = std::make_shared<CLabel>(box.center().x, box.center().y, FONT_SMALL, ETextAlignment::CENTER, ColorRGBA(190, 190, 200, 255),
			LIBRARY->generaltexth->translate("vcmi.spellBook.search"));
		searchBox = std::make_shared<CTextInput>(box, FONT_SMALL, ETextAlignment::CENTER, true);
		searchBox->hideCursorWhenEmpty();
		searchBox->setCallback([this](const std::string & text)
		{
			search = text;
			searchHint->setEnabled(text.empty());
			first = 0;
			listRows();
			dirty = true;
		});
		listFrame = std::make_shared<TransparentFilledRectangle>(Rect(LIST_X, TOP - 2, LIST_W + 20, LIST_H + 8), ColorRGBA(0, 0, 0, 40), ColorRGBA(255, 255, 255, 70), 1);
		slider = std::make_shared<CSlider>(Point(LIST_X + LIST_W + 1, TOP + 2), LIST_H, [this](int to) { if(to != first) { first = to; dirty = true; } }, 1, 1, 0,
			Orientation::VERTICAL, CSlider::BLUE);
		slider->setTrackColor(ColorRGBA(0, 0, 0, 120));
		slider->setScrollBounds(Rect(pos.x + LIST_X, pos.y + TOP, LIST_W + 20, LIST_H) - slider->pos.topLeft());

		std::string parent;
		for(const auto & value : values)
			if(parent.empty() && parents.count(value))
				parent = value;
		std::vector<std::string> panelValues = values;
		std::vector<std::string> panelNames = names;
		for(size_t n = 0; n < scenarios.size(); ++n)
		{
			panelValues.push_back(n == 0 ? parent : scenarios[n]);
			panelNames.push_back(n == 0 ? parent : scenarios[n]);
		}
		panel = std::make_shared<TemplateInfoPanel>(Rect(LIST_X + LIST_W + 28, TOP - 2, WIDTH - LIST_X * 2 - LIST_W - 28, LIST_H + 8), info, panelValues, panelNames, moduleFolder);
		for(size_t n = 0; n < scenarios.size(); ++n)
		{
			std::map<std::string, std::string> arguments;
			if(n > 0 && !parent.empty())
				arguments = {{"--template", parent}, {"--bio.scenario", std::to_string(n)}};
			panel->liveArgs[static_cast<int>(values.size() + n)] = arguments;
		}
		for(const auto & name : names)
			pictures.push_back(panel->thumbnail(name));

		ok = std::make_shared<CButton>(Point(WIDTH / 2 - 130, HEIGHT - 44), AnimationPath::builtin("MuBchck"), CButton::tooltip(), [this]() { choose(); }, EShortcut::GLOBAL_ACCEPT);
		cancel = std::make_shared<CButton>(Point(WIDTH / 2 + 60, HEIGHT - 44), AnimationPath::builtin("MuBcanc"), CButton::tooltip(), [this]() { close(); }, EShortcut::GLOBAL_CANCEL);
		listRows();
		reveal();
		build();
	}
};
}

static bool chooseWaterLayout(const std::string & modID, const std::string & setting, const std::vector<std::string> & names, const std::vector<JsonNode> & values, size_t current,
	const std::string & title, const std::string & help, const std::function<void(int)> & apply)
{
	if(setting != "persistent:mapGen/params/waterShape")
		return false;
	JsonNode details;
	const auto moduleFolder = AddonCode::modFolder(modID);
	if(moduleFolder)
		details = moduleJson(*moduleFolder / "template-info.json");
	if(!details["waterLayouts"].isStruct())
		return false; // a module without the block keeps the plain list
	std::vector<int> stops;
	for(const auto & value : values)
		stops.push_back(value.isNumber() ? static_cast<int>(value.Float()) : -1);
	(void)help; // the menu's cards say what each layout is
	ENGINE->windows().createAndPushWindow<WaterLayoutMenu>(names, stops, details, moduleFolder, title, apply, current);
	return true;
}

void MapGenTab::chooseTemplate()
{
	// only the templates the player approved (approved-templates.json), whatever the install offers; the generator fits the template
	// to the map instead of refusing it (MapGen, September 27th, for the player's "never refuse"). With one approved there is nothing
	// to choose between: it is the only entry. With none or several: None (the generator's own layout), Random (which it
	// rolls from the templates that fit) and then each.
	const auto approved = approvedNames();
	std::vector<std::string> names;
	std::vector<std::string> values; // what each entry stores
	const auto entries = listEntries();
	if(!entries.empty())
	{
		// the module names its own first rows (Random, Throwback): their stored values stay the ones older saves hold (random, and empty for the open layout)
		for(const auto & [name, isRandom] : entries)
		{
			names.push_back(name);
			values.push_back(isRandom ? RANDOM_TEMPLATE : std::string());
		}
	}
	else if(approved.size() != 1)
	{
		names = { tabText("template.none"), tabText("template.random") };
		values = { "", RANDOM_TEMPLATE };
	}
	for(const auto & name : approved)
	{
		if(std::any_of(entries.begin(), entries.end(), [&name](const auto & entry) { return boost::iequals(entry.first, name); }))
			continue; // a list entry of the module, already the first rows
		names.push_back(name);
		values.push_back(name);
	}
	const std::string chosen = templateName();
	size_t current = 0;
	for(size_t i = 0; i < values.size(); ++i)
		if(values[i] == chosen)
			current = i;
	// the module's template-info.json beside its mod.json: what the panel beside the list shows
	JsonNode details;
	const auto moduleFolder = AddonCode::modFolder(generator.modID);
	if(const auto folder = moduleFolder)
		details = moduleJson(*folder / "template-info.json");
	// S926: the module numbers a template's subtemplates as its "scenario" stops and names the templates that have them ("shownFor")
	std::vector<std::string> scenarios;
	for(int n = 0; LIBRARY->generaltexth->identifierExists("vcmi.mapGen.scenario.stop" + std::to_string(n)); ++n)
		scenarios.push_back(LIBRARY->generaltexth->translate("vcmi.mapGen.scenario.stop" + std::to_string(n)));
	std::set<std::string> parents;
	for(const auto & parent : std::as_const(shownFor)["scenario"].Vector())
		parents.insert(parent.String());
	const JsonNode & stored = persistentStorage["mapGen"]["params"]["scenario"];
	ENGINE->windows().createAndPushWindow<TemplateWindow>(names, values, scenarios, parents, details, moduleFolder, tabText("template.hover"), current,
		stored.isNumber() ? static_cast<int>(stored.Float()) : 0,
		[this, values](int index, int under)
		{
			{
				Settings entry = persistentStorage.write["mapGen"]["map"]["template"];
				entry->String() = index >= 0 && index < static_cast<int>(values.size()) ? values[index] : std::string();
				Settings openLayout = persistentStorage.write["mapGen"]["map"]["openLayout"];
				openLayout->Integer() = 0;
				if(under >= 0)
				{
					Settings picked = persistentStorage.write["mapGen"]["params"]["scenario"];
					picked->Integer() = under;
				}
			}
			refreshPages();
			updateMapInfoByHost();
		});
}

void MapGenTab::generate()
{
	dropUnapprovedTemplate();
	if(generating && *generating)
	{
		// S699, S701, S702: the generator has no time limit now, so the player's way out is this button again: it ends the run
		// (the whole tree of programs), and the worker below clears the busy flag and the status line
		MapGenerators::cancel();
		ENGINE->statusbar()->write(tabText("generate.cancelling"));
		return;
	}

	std::mt19937 rng(std::random_device{}());
	const int seed = static_cast<int>(rng() & 0x7fffffff);
	// Random size (-1): the generator rolls the size from the seed
	const bool randomSize = mapSetting("size") < 0;
	const int size = randomSize ? 0 : std::clamp(mapSetting("size"), 36, 252);
	int players = std::clamp(mapSetting("players"), 1, 8);
	int humans = std::clamp(mapSetting("humans"), 1, players);
	// DMB: a map with fewer human slots than the players in the lobby cannot be played there, and a
	// multiplayer lobby does not even list it, so the host saw the map made and then never offered. It
	// gets a human slot for everyone in the lobby (friends who joined, or hotseat names), and more
	// players if that takes more.
	std::string humansNote;
	const int inLobby = std::clamp(static_cast<int>(GAME->server().peopleWhoPlay()), 1, 8); // Q1225A: who watches needs no slot
	if(humans < inLobby)
	{
		logGlobal->info("Map generator: %d players are in the lobby, so the map gets %d human slots instead of %d", inLobby, inLobby, humans);
		MetaString note;
		note.appendRawString(tabText("generate.humans"));
		note.replaceNumber(inLobby);
		humansNote = " " + note.toString(&GAME->translator());
		humans = inLobby;
		players = std::max(players, humans);
	}

	const boost::filesystem::path outDir = VCMIDirs::get().userDataPath() / "Maps" / "RandomMaps";
	const boost::filesystem::path outPath = outDir /
		("mapgen_" + (randomSize ? std::string("random") : std::to_string(size) + "x" + std::to_string(size))
			+ "_p" + std::to_string(players) + "_s" + std::to_string(seed) + ".vmap");

	std::vector<std::string> args {
		"--w", randomSize ? std::string("random") : std::to_string(size),
		"--h", randomSize ? std::string("random") : std::to_string(size),
		"--players", std::to_string(players),
		"--humans", std::to_string(humans),
		"--seed", std::to_string(seed),
		"--out", outPath.string(),
	};
	if(mapSetting("underground"))
	{
		args.push_back("--underground");
		args.push_back("1");
	}
	// always explicit, both ways, so a generator whose own default is "on" still hears "off"
	args.push_back("--declaremods");
	args.push_back(mapSetting("declareMods") ? "1" : "0");
	// Where this client lives, so the generator never has to guess: the folder VCMI itself loads
	// config and Mods from, and the user folder (config/dirs.json included). No trailing separator:
	// inside the quotes the .cmd branch below adds, a final backslash would escape the closing quote.
	const auto noTrailingSlash = [](std::string s)
	{
		while(s.size() > 3 && (s.back() == '\\' || s.back() == '/'))
			s.pop_back();
		return s;
	};
	const auto dataPaths = VCMIDirs::get().dataPaths();
	if(!dataPaths.empty())
	{
		args.push_back("--vcmiroot");
		args.push_back(noTrailingSlash(boost::filesystem::absolute(dataPaths.front()).lexically_normal().string()));
	}
	args.push_back("--vcmiuserdir");
	args.push_back(noTrailingSlash(VCMIDirs::get().userDataPath().lexically_normal().string()));
	if(!templateName().empty())
	{
		args.push_back("--template");
		args.push_back(templateName());
	}
	if(!preset().empty())
	{
		args.push_back("--preset");
		args.push_back(preset());
	}
	// every setting the tab has stored (persistentStorage mapGen.params.*) as --bio.<name> <value>;
	// one never touched is absent, and the generator uses its own default
	const JsonNode sent = lockedSettings(); // S931: as at Begin, what the picked subtemplate locks is sent with its value
	for(const auto & lever : sent["params"].Struct())
	{
		if(!lever.second.isNumber())
			continue;
		std::ostringstream value;
		value << lever.second.Float();
		// rivers is a generator flag of its own, not a --bio setting
		args.push_back(lever.first == "rivers" ? "--rivers" : "--bio." + lever.first);
		args.push_back(value.str());
	}
	if(generator.arguments.count("settingsVersion") && persistentStorage["mapGen"]["settingsVersion"].isNumber()) // S385
	{
		args.push_back("--settingsVersion");
		args.push_back(std::to_string(persistentStorage["mapGen"]["settingsVersion"].Integer()));
	}

	boost::system::error_code dirEc;
	boost::filesystem::create_directories(outDir, dirEc);
	const boost::filesystem::path logPath = VCMIDirs::get().userLogsPath() / "extmapgen_log.txt";

	const std::string runningText = tabText("generate.running") + humansNote;
	// the failure text is looked up here, on the main thread, so the worker's last resort below cannot throw again; and before the busy flag is
	// set, so a throw here cannot leave the tab busy with nothing running
	const std::string failedText = tabText("generate.failed");
	ENGINE->statusbar()->write(runningText);
	generating = std::make_shared<bool>(true);
	auto flag = generating;

	std::thread([flag, gen = generator, args, outPath, logPath, runningText, failedText]()
	{
		const auto failWith = [flag, runningText](const std::string & text)
		{
			ENGINE->dispatchMainThread([flag, runningText, text]()
			{
				*flag = false;
				ENGINE->statusbar()->clearIfMatching(runningText);
				ENGINE->windows().pushWindow(CInfoWindow::create(text, PlayerColor(0), {}));
			});
		};
		// the whole worker is under one try: an exception leaving a detached thread ends the game, and the catalog check, the file system and the
		// generator's log can all throw. Whatever throws ends as a generator that failed does
		try
		{
			const std::string title = "{" + tabText("generate.hover") + "}\n\n";

			// DMB's mod catalog is asked first (October 18th: never a refusal). The check hashes the whole
			// generator folder, so it runs here, off the game's main thread; a mismatch is a notice the player
			// answers on the main thread (check mark: run it anyway and remember this version; cross: cancel),
			// waited for here for ten minutes at most.
			bool answerable = false;
			const std::string refused = AddonCode::trustProblem(gen.modID, gen.codeFolder, &answerable);
			if(!refused.empty() && !answerable)
			{
				// its code cannot be read: a plain error, as running it anyway could not work
				logGlobal->error("Map generator %s (mod %s) cannot run: %s", gen.name, gen.modID, refused);
				MetaString text;
				text.appendTextID("vcmi.dmb.mapGenerator.generate.refused");
				text.replaceRawString(gen.name);
				text.replaceRawString(refused);
				failWith(text.toString(&GAME->translator()));
				return;
			}
			if(!refused.empty())
			{
				logGlobal->warn("Map generator %s (mod %s) is not one the catalog vouches for: %s; asking the player", gen.name, gen.modID, refused);
				auto answer = std::make_shared<std::promise<bool>>();
				auto reply = answer->get_future();
				ENGINE->dispatchMainThread([gen, refused, answer]()
				{
					MapGenTab::askRunAnyway(gen, refused, [answer]() { answer->set_value(true); }, [answer]() { answer->set_value(false); });
				});
				if(reply.wait_for(std::chrono::minutes(10)) != std::future_status::ready || !reply.get())
				{
					ENGINE->dispatchMainThread([flag, runningText]()
					{
						*flag = false;
						ENGINE->statusbar()->clearIfMatching(runningText);
					});
					return;
				}
			}

			logGlobal->info("Map generator %s (mod %s) running: %s -> %s", gen.name, gen.modID, gen.command.string(), outPath.string());
			int exitCode = -1;
			try
			{
				exitCode = MapGenerators::run(gen, args, logPath, std::nullopt); // S699: no time limit; the Generate button again cancels
			}
			catch(const MapGenerators::Cancelled &)
			{
				logGlobal->info("Map generator %s: cancelled by the player", gen.name);
				ENGINE->dispatchMainThread([flag, runningText]()
				{
					*flag = false;
					ENGINE->statusbar()->clearIfMatching(runningText);
					ENGINE->statusbar()->write(tabText("generate.cancelled"));
				});
				return;
			}
			catch(const std::exception & e)
			{
				logGlobal->error("Map generator %s: %s", gen.name, e.what());
				failWith(tabText("generate.failed"));
				return;
			}
			if(exitCode != 0 || !boost::filesystem::exists(outPath))
			{
				// A generator that refuses a combination says why on a line starting "Error: ", such as
				// water that does not fit the chosen template. That line beats the bare failure text.
				const std::string reason = MapGenerators::errorLine(logPath);
				failWith(reason.empty() ? tabText("generate.failed") : title + reason);
				return;
			}

			ENGINE->dispatchMainThread([flag, runningText]()
			{
				*flag = false;
				ENGINE->statusbar()->clearIfMatching(runningText);
				auto lobbies = ENGINE->windows().findWindows<CLobbyScreen>();
				if(lobbies.empty())
					return; // left the lobby mid-generation; the file is still on disk
				auto lobby = lobbies.back();
				lobby->toggleTab(lobby->tabSel);
				lobby->tabSel->showRandom = true;
				// the list was read when the lobby opened, so it is read again for the new map to be in it
				lobby->tabSel->toggleMode();
				lobby->tabSel->filter(0, true);
				lobby->tabSel->selectNewestFile();
			});
		}
		catch(const std::exception & e)
		{
			logGlobal->error("Map generator %s: %s", gen.name, e.what());
			failWith(failedText);
		}
		catch(...)
		{
			logGlobal->error("Map generator %s: an unknown error", gen.name);
			failWith(failedText);
		}
	}).detach();
}
