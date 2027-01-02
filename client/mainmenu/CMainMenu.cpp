/*
 * CMainMenu.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "CMainMenu.h"

#include "../../lib/network/NetworkDiscovery.h"
#include "CCampaignScreen.h"
#include "CHighScoreScreen.h"
#include "CreditsScreen.h"

#include "../lobby/CBonusSelection.h"
#include "../lobby/CSelectionBase.h"
#include "../lobby/CLobbyScreen.h"
#include "media/IMusicPlayer.h"
#include "media/IVideoPlayer.h"
#include "../gui/CursorHandler.h"
#include "../windows/GUIClasses.h"
#include "../GameEngine.h"
#include "../GameInstance.h"
#include "events/InputHandler.h"
#include "../gui/ShortcutHandler.h"
#include "../gui/Shortcut.h"
#include "../gui/WindowHandler.h"
#include "render/Canvas.h"
#include "../render/DmbMenuArt.h"
#include "render/IImage.h"
#include "render/IRenderHandler.h"
#include "../globalLobby/GlobalLobbyLoginWindow.h"
#include "../globalLobby/GlobalLobbyClient.h"
#include "../globalLobby/GlobalLobbyWindow.h"
#include "../widgets/CComponent.h"
#include "../widgets/Buttons.h"
#include "../widgets/CTextInput.h"
#include "../widgets/MiscWidgets.h"
#include "../widgets/ObjectLists.h"
#include "../widgets/TextControls.h"
#include "../widgets/VideoWidget.h"
#include "../windows/InfoWindows.h"
#include "../windows/wiki/WikiWindow.h"
#include "../CServerHandler.h"

#include "../CPlayerInterface.h"
#include "../Client.h"
#include "../CMT.h"

#include "../../lib/texts/CGeneralTextHandler.h"
#include "../../lib/filesystem/Filesystem.h"
#include "../../lib/filesystem/CCompressedStream.h"
#include "../../lib/filesystem/MenuBackgrounds.h"
#include "../../lib/modding/ModScope.h"
#include "../../lib/modding/MapGenerators.h"
#include "../../lib/mapping/CMapInfo.h"
#include "../../lib/modding/CModHandler.h"
#include "../../lib/VCMIDirs.h"
#include "../../lib/CStopWatch.h"
#include "../../lib/CThreadHelper.h"
#include "../../lib/CConfigHandler.h"
#include "../../lib/GameConstants.h"
#include "../../lib/CRandomGenerator.h"
#include "../../lib/GameLibrary.h"
#include "../../lib/json/JsonUtils.h"

#include "../render/DmbSdl.h"

#include <boost/lexical_cast.hpp>

ISelectionScreenInfo * SEL = nullptr;

CMenuScreen::CMenuScreen(const JsonNode & configNode)
	: CWindowObject(BORDERED), config(configNode)
{
	addUsedEvents(KEYBOARD);

	for(const JsonNode & node : config["items"].Vector())
		menuNameToEntry.push_back(node["name"].String());

	//Hardcoded entry
	menuNameToEntry.push_back("credits");

	buildMenu();
}

void CMenuScreen::buildMenu()
{
	OBJECT_CONSTRUCTION;

	const auto& bgConfig = config["background"];
	if (bgConfig.isVector())
		background = std::make_shared<CPicture>(ImagePath::fromJson(*RandomGeneratorUtil::nextItem(bgConfig.Vector(), CRandomGenerator::getDefault())));

	if (bgConfig.isString())
		background = std::make_shared<CPicture>(ImagePath::fromJson(bgConfig));

	if(config["scalable"].Bool())
		background->scaleTo(ENGINE->screenDimensions());

	pos = background->center();

	for (const JsonNode& node : config["images"].Vector())
	{
		auto image = std::make_shared<CPicture>(ImagePath::fromJson(*RandomGeneratorUtil::nextItem(node["name"].Vector(), CRandomGenerator::getDefault())), adjustNegativeCoordinate(node["x"].Integer(), node["y"].Integer()));
		images.push_back(image);
	}

	if(!config["video"].isNull())
	{
		Point videoPosition = adjustNegativeCoordinate(config["video"]["x"].Integer(), config["video"]["y"].Integer());
		videoPlayer = std::make_shared<VideoWidget>(videoPosition, VideoPath::fromJson(config["video"]["name"]), false);
	}

	tabs = std::make_shared<CTabbedInt>(std::bind(&CMenuScreen::createTab, this, _1));
	if(config["video"].isNull())
		tabs->setRedrawParent(true);
}

void CMenuScreen::onScreenResize()
{
	// deactivate before rebuilding, otherwise activate() of new children bypasses virtual dispatch
	bool wasActive = isActive();
	if(wasActive)
		deactivate();

	size_t activeTab = tabs->getActive();

	tabs.reset();
	videoPlayer.reset();
	images.clear();
	background.reset();

	buildMenu();
	tabs->setActive(activeTab);

	if(wasActive)
		activate();
}

std::shared_ptr<CIntObject> CMenuScreen::createTab(size_t index)
{
	if(config["items"].Vector().size() == index)
		return std::make_shared<CreditsScreen>(this->pos);
	else
		return std::make_shared<CMenuEntry>(this, config["items"].Vector()[index]);
}

void CMenuScreen::show(Canvas & to)
{
	// TODO: avoid excessive redraws
	CIntObject::showAll(to);
}

void CMenuScreen::activate()
{
	CIntObject::activate();
}

void CMenuScreen::switchToTab(size_t index)
{
	tabs->setActive(index);
}

void CMenuScreen::switchToTab(std::string name)
{
	switchToTab(vstd::find_pos(menuNameToEntry, name));
}

size_t CMenuScreen::getActiveTab() const
{
	return tabs->getActive();
}
void CMenuScreen::keyPressed(EShortcut key)
{
	if(key == EShortcut::ADVENTURE_OPEN_WIKI)
		ENGINE->windows().createAndPushWindow<WikiWindow>(WikiWindow::Style::BLUE);
}
//function for std::string -> std::function conversion for main menu
static std::function<void()> genCommand(CMenuScreen * menu, std::vector<std::string> menuType, const std::string & string)
{
	static const std::vector<std::string> commandType = {"to", "campaigns", "start", "load", "exit", "highscores", "wiki"};

	static const std::vector<std::string> gameType = {"single", "multi", "campaign", "tutorial", "battle"};

	std::list<std::string> commands;
	boost::split(commands, string, boost::is_any_of("\t "));

	if(!commands.empty())
	{
		size_t index = std::find(commandType.begin(), commandType.end(), commands.front()) - commandType.begin();
		commands.pop_front();
		if(index > 3 || !commands.empty())
		{
			switch(index)
			{
			case 0: //to - switch to another tab, if such tab exists
			{
				size_t index2 = std::find(menuType.begin(), menuType.end(), commands.front()) - menuType.begin();
				if(index2 != menuType.size())
					return std::bind((void(CMenuScreen::*)(size_t))&CMenuScreen::switchToTab, menu, index2);
				break;
			}
			case 1: //open campaign selection window
			{
				return std::bind(&CMainMenu::openCampaignScreen, GAME->mainmenu(), commands.front());
				break;
			}
			case 2: //start
			{
				switch(std::find(gameType.begin(), gameType.end(), commands.front()) - gameType.begin())
				{
				case 0:
					return []() { CMainMenu::openLobby(ESelectionScreen::newGame, true, {}, ELoadMode::NONE, false); };
				case 1:
					return []() { ENGINE->windows().createAndPushWindow<CMultiMode>(ESelectionScreen::newGame); };
				case 2:
					return []() { CMainMenu::openLobby(ESelectionScreen::campaignList, true, {}, ELoadMode::NONE, false); };
				case 3:
					return []() { CMainMenu::startTutorial(); };
				case 4:
					return []() { CMainMenu::openLobby(ESelectionScreen::newGame, true, {}, ELoadMode::NONE, true); };
				}
				break;
			}
			case 3: //load
			{
				switch(std::find(gameType.begin(), gameType.end(), commands.front()) - gameType.begin())
				{
				case 0:
					return []() { CMainMenu::openLobby(ESelectionScreen::loadGame, true, {}, ELoadMode::SINGLE, false); };
				case 1:
					return []() { ENGINE->windows().createAndPushWindow<CMultiMode>(ESelectionScreen::loadGame); };
				case 2:
					return []() { CMainMenu::openLobby(ESelectionScreen::loadGame, true, {}, ELoadMode::CAMPAIGN, false); };
				case 3:
					return []() { CMainMenu::openLobby(ESelectionScreen::loadGame, true, {}, ELoadMode::TUTORIAL, false); };

				}
			}
			break;
			case 4: //exit
			{
				return []() { CInfoWindow::showYesNoDialog(LIBRARY->generaltexth->allTexts[69], std::vector<std::shared_ptr<CComponent>>(), [](){GAME->onShutdownRequested(false);}, 0, PlayerColor(1)); };
			}
			break;
			case 5: //highscores
			{
				return []() { CMainMenu::openHighScoreScreen(); };
			}
			case 6: //wiki
			{
				return []() { ENGINE->windows().createAndPushWindow<WikiWindow>(WikiWindow::Style::BLUE); };
			}
			}
		}
	}
	logGlobal->error("Failed to parse command: %s", string);
	return std::function<void()>();
}

std::shared_ptr<CButton> CMenuEntry::createButton(CMenuScreen * parent, const JsonNode & button)
{
	std::function<void()> command = genCommand(parent, parent->menuNameToEntry, button["command"].String());

	std::pair<std::string, std::string> help;
	if(!button["help"].isNull())
	{
		if(button["help"].isNumber() && button["help"].Float() > 0)
			help = LIBRARY->generaltexth->zelp[(size_t)button["help"].Float()];
		if(button["help"].isString() && !button["help"].String().empty())
			help = {"", LIBRARY->generaltexth->translate(button["help"].String())};
	}	

	Point point = adjustNegativeCoordinate(button["x"].Integer(), button["y"].Integer());
	EShortcut shortcut = ENGINE->shortcuts().findShortcut(button["shortcut"].String());

	if (shortcut == EShortcut::NONE && !button["shortcut"].String().empty())
		logGlobal->warn("Unknown shortcut '%s' found when loading main menu config!", button["shortcut"].String());

	auto result = std::make_shared<CButton>(point, AnimationPath::fromJson(button["name"]), help, command, shortcut);

	if (button["center"].Bool())
		result->moveBy(Point(-result->pos.w/2, -result->pos.h/2));

	return result;
}

CMenuEntry::CMenuEntry(CMenuScreen * parent, const JsonNode & config)
{
	OBJECT_CONSTRUCTION;
	setRedrawParent(true);
	pos = parent->pos;

	for(const JsonNode & node : config["images"].Vector())
		images.push_back(CMainMenu::createPicture(node));

	for (const JsonNode& node : config["buttons"].Vector())
	{
		auto tokens = node["command"].String().find(' ');
		std::pair<std::string, std::string> commandParts = {
			node["command"].String().substr(0, tokens),
			(tokens == std::string::npos) ? "" : node["command"].String().substr(tokens + 1)
		};

		if (commandParts.first == "campaigns")
		{
			const auto& campaign = CMainMenuConfig::get().getCampaigns()[commandParts.second];

			if (!campaign.isStruct())
			{
				logGlobal->warn("Campaign set %s not found", commandParts.second);
				continue;
			}

			bool fileExists = false;
			for (const auto& item : campaign["items"].Vector())
			{
				std::string filename = item["file"].String();

				if (CResourceHandler::get()->existsResource(ResourcePath(filename, EResType::CAMPAIGN)))
				{
					fileExists = true;
					break; 
				}
			}

			if (!fileExists)
			{
				logGlobal->warn("No valid files found for campaign set %s", commandParts.second);
				continue;
			}
		}

		buttons.push_back(createButton(parent, node));
		buttons.back()->setHoverable(true);
		buttons.back()->setRedrawParent(true);
	}
}

CMainMenuConfig::CMainMenuConfig()
	: campaignSets(JsonUtils::assembleFromFiles("config/campaignSets.json"))
	, config(JsonPath::builtin("config/mainmenu.json"))
{
	if (!config["scenario-selection"].isStruct())
		// Fallback for 1.6 mods
		if (config["game-select"].Vector().empty())
			handleFatalError("The main menu configuration file mainmenu.json is invalid or corrupted. Please check the file for errors, verify your mod setup, or reinstall VCMI to resolve the issue.", false);
}

const CMainMenuConfig & CMainMenuConfig::get()
{
	return GAME->mainMenuConfig();
}

const JsonNode & CMainMenuConfig::getConfig() const
{
	return config;
}

const JsonNode & CMainMenuConfig::getCampaigns() const
{
	return campaignSets;
}

/// DMB: the leather round the main menu window and the loading screen is the base game's own, "backgroundAround" of the game's own
/// mainmenu.json (the brown DiBoxBck), whichever picture or menu mod is on screen. The merged config handed it to the last mod that
/// sets one: the Horn of the Abyss main menu mod sets "around.png", a dark grey leather, so every picture of the pool (the releases'
/// own, the dropped-in files, the Tides of War menu) stood on grey leather while that mod was on (November 7th: "WHY IS THE LEATHER
/// IN THE MAIN MENU BACKGROUND AREA BLACK AND WHITE NOW?"; the same pictures with that mod off have the brown leather). November 10th: "hota doesn't
/// have a grey leather background that i am aware of....it should remain brown, and in version 20, the user will be able to specify their own colors".
/// Stock VCMI honours a mod's backgroundAround; DMB does not (roster\PARITY-DMB-1028.md, row S090). Version 20's own colour choice (S101) is set here.
ImagePath CMainMenuConfig::surroundPicture() const
{
	static const ImagePath picture = []()
	{
		const JsonNode stock(JsonPath::builtin("config/mainmenu.json"), *CResourceHandler::get(ModScope::scopeBuiltin()));
		return stock["backgroundAround"].isString() ? ImagePath::fromJson(stock["backgroundAround"]) : ImagePath::builtin("DIBOXBCK");
	}();
	return picture;
}

/// DMB: the main menu window, with the picture behind it chosen from a pool (September 26th and October 1st: the real
/// splash screens of the game's release eras, a mod's own menu art included, "cycling randomly on each startup by default
/// or set manually"). The pool is
///  - "default": the window as the active mods configure it (the base game's, or a mod's own main menu, buttons and all);
///  - one entry per release whose archive holds a menu picture (MenuBackgrounds: found in the player's files, never shipped),
///    drawn behind that release's own buttons;
///  - one entry per installed mod that adds a menu of its own ("mod:<id>": Horn of the Abyss menu, Tides of War menu), the
///    window as that mod lays it out, whether or not the mod is active;
///  - every entry a mod lists in its own config/mainMenuBackgrounds.json (all the active mods' files are merged), in the same way:
///    {"backgrounds" : [{"id" : "mymod.dusk", "title" : "Dusk", "image" : "MYMODDUSK"}]}, the image a name the mod provides.
/// settings general.mainMenuBackground is "random" (any of the pool, each start) or one entry's id; an id no longer in the
/// pool (a mod switched off, an archive gone) is "random" again.
/// An installed menu mod's window, as the mod lays it out. A menu mod that is not active (two of them conflict, so only one is) has its
/// files added to the game's data for the session first; the main menu is the first thing built, so nothing else has used its names.
using MenuFiles = std::vector<std::pair<std::string, std::unique_ptr<ISimpleResourceLoader>>>; // a mod's id and its files

static bool readInactiveMod(const std::string & id, MenuFiles & files)
{
	if(vstd::contains(LIBRARY->modh->getActiveMods(), id) || CResourceHandler::getCurrent().hasLoader(id))
		return true;
	if(std::any_of(files.begin(), files.end(), [&id](const auto & entry) { return entry.first == id; }))
		return true;
	files.emplace_back(id, nullptr); // named first, so that two mods that depend on each other end here
	const size_t place = files.size() - 1;
	// a mod this one depends on, and that is not active either, has its files added first (a themes pack keeps the buttons of all its
	// themes in a mod of its own)
	for(const auto & dependency : MenuBackgrounds::modDepends(MenuBackgrounds::modFolder(id)))
		readInactiveMod(dependency, files);
	// a menu inside another menu mod has that one's buttons (Horn of the Abyss's older picture, mainMenuLegacy)
	const std::string parent = id.substr(0, id.find_last_of('.'));
	const auto & menus = MenuBackgrounds::menuMods();
	if(parent != id && std::any_of(menus.begin(), menus.end(), [&parent](const MenuMod & menu) { return menu.id == parent; }))
		readInactiveMod(parent, files);
	static JsonNode filesystem;
	if(filesystem.isNull())
	{
		filesystem[""].Vector().resize(2);
		filesystem[""].Vector()[0]["type"].String() = "zip";
		filesystem[""].Vector()[0]["path"].String() = "/Content.zip";
		filesystem[""].Vector()[1]["type"].String() = "dir";
		filesystem[""].Vector()[1]["path"].String() = "/Content";
	}
	std::string directory = id;
	boost::to_upper(directory);
	boost::algorithm::replace_all(directory, ".", "/MODS/");
	try
	{
		files[place].second = CResourceHandler::createFileSystem("MODS/" + directory, filesystem);
	}
	catch(const std::exception & e)
	{
		logGlobal->warn("Main menu: the files of mod %s cannot be read: %s", id, e.what());
		return false;
	}
	return true;
}

/// S1001: the first picture or button of a menu that cannot be found, empty when the menu can be drawn whole. The menu was drawn without
/// asking, and one whose picture is missing is VCMI's crossed-out sign with the buttons strewn round it, Quit below the edge of the screen.
/// "files" are those of mods that are not added to the game's data yet. Of several background pictures the missing ones are taken out.
static std::string missingFromMenu(JsonNode & window, const MenuFiles & files)
{
	const auto find = [&files](const ResourcePath & path) -> const ISimpleResourceLoader *
	{
		for(const auto & entry : files)
			if(entry.second && entry.second->existsResource(path))
				return entry.second.get();
		return CResourceHandler::get()->existsResource(path) ? CResourceHandler::get() : nullptr;
	};
	const auto hasImage = [&find](const ImagePath & path)
	{
		if(path.empty())
			return false;
		if(find(path.addPrefix("SPRITES/")) || find(path.addPrefix("DATA/")) || find(path))
			return true;
		// a release's picture or a dropped-in file is made when it is asked for, one pixel large when it cannot be read
		return boost::istarts_with(path.getName(), "DMBMENU") && ENGINE->renderHandler().loadImage(path, EImageBlitMode::OPAQUE)->width() > 1;
	};
	const auto hasButton = [&find, &hasImage](const AnimationPath & path)
	{
		if(path.empty())
			return false;
		const AnimationPath sprite = path.addPrefix("SPRITES/");
		if(DmbMenuArt::isReleaseSprite(sprite))
			return true; // named so only after it was found in the release's archive, and reading it takes time
		if(find(sprite))
			return true;
		const auto layout = sprite.toType<EResType::JSON>();
		const auto * loader = find(layout);
		if(!loader)
			return false;
		const JsonNode config(layout, *loader);
		for(const auto & frame : config["images"].Vector())
			if(frame["file"].isString() && !hasImage(ImagePath::builtin(config["basepath"].String() + frame["file"].String())))
				return false;
		return true;
	};

	JsonNode & background = window["background"];
	if(background.isVector())
		vstd::erase_if(background.Vector(), [&hasImage](const JsonNode & entry) { return !hasImage(ImagePath::fromJson(entry)); });
	if(background.isVector() ? background.Vector().empty() : !background.isString() || !hasImage(ImagePath::fromJson(background)))
		return "its background picture";
	if(window["items"].Vector().empty())
		return "its buttons";
	for(const auto & item : window["items"].Vector())
		for(const auto & button : item["buttons"].Vector())
			if(!boost::starts_with(button["command"].String(), "campaigns") && !hasButton(AnimationPath::fromJson(button["name"]))) // a campaign set may be left out
				return "the button " + button["name"].String();
	return {};
}

static JsonNode menuModWindow(const MenuMod & mod)
{
	const bool previewed = !vstd::contains(LIBRARY->modh->getActiveMods(), mod.id);
	MenuFiles files;
	if(!readInactiveMod(mod.id, files))
		return {};
	const auto fresh = std::find_if(files.begin(), files.end(), [&mod](const auto & entry) { return entry.first == mod.id; });
	const ISimpleResourceLoader * loader = fresh == files.end() ? CResourceHandler::get(mod.id) : fresh->second.get();
	const auto path = JsonPath::builtin("config/mainmenu.json");
	if(!loader || !loader->existsResource(path))
	{
		logGlobal->warn("Main menu: the menu of mod %s is not used, its files cannot be found", mod.id);
		return {};
	}
	JsonNode own(path, *loader);
	if(!own["window"].isStruct())
		return JsonNode();
	JsonNode window = own["window"];
	const std::string missing = missingFromMenu(window, files);
	if(!missing.empty())
	{
		logGlobal->warn("Main menu: the menu of mod %s is not used, %s cannot be found", mod.id, missing);
		return {};
	}
	// the mods it depends on go in before it
	for(auto entry = files.rbegin(); entry != files.rend(); ++entry)
		if(entry->second)
			CResourceHandler::addFilesystem("data", entry->first, std::move(entry->second));
	// a menu mod that is only previewed, while another menu mod is active, has its floating video dropped: both name theirs "CREDITS", and
	// the one on screen was the active mod's (the Armageddon's Blade theme drew Horn of the Abyss's whole credits picture over itself)
	if(previewed && window["video"].isStruct())
		for(const auto & other : MenuBackgrounds::menuMods())
			if(other.id != mod.id && vstd::contains(LIBRARY->modh->getActiveMods(), other.id))
			{
				window.Struct().erase("video");
				break;
			}
	return window;
}

static JsonNode mainMenuWindow()
{
	JsonNode vanilla(JsonPath::builtin("config/mainmenu.json"), *CResourceHandler::get(ModScope::scopeBuiltin()));
	JsonNode configured = CMainMenuConfig::get().getConfig()["window"];
	const std::string missing = missingFromMenu(configured, {});
	if(!missing.empty() && vanilla["window"].isStruct())
	{
		logGlobal->warn("Main menu: the active mods' menu is not used, %s cannot be found; the game's own menu is shown", missing);
		configured = vanilla["window"];
	}

	// a release is in the pool only with buttons that go with its picture: the sprite archive of the same release (a release that
	// is a mod, Horn of the Abyss, is a menu mod entry below)
	std::vector<std::pair<std::string, std::string>> pictures; // id, the image's name
	for(const auto & era : MenuBackgrounds::eras())
		if(!era.sprites.empty())
			pictures.emplace_back(era.id, "DMBMenuEra-" + era.id);
	const JsonNode extra = JsonUtils::assembleFromFiles("config/mainMenuBackgrounds.json");
	for(const auto & entry : extra["backgrounds"].Vector())
		if(entry["id"].isString() && entry["image"].isString())
			pictures.emplace_back(entry["id"].String(), entry["image"].String());
	// every picture the player dropped into their MenuBackgrounds folder ("file:<name>")
	const auto & dropIns = MenuBackgrounds::dropIns();
	for(size_t n = 0; n < dropIns.size(); ++n)
		pictures.emplace_back(dropIns[n].id, "DMBMenuFile-" + dropIns[n].slug);

	// every installed mod that adds a menu of its own, active or not, is an entry ("mod:<id>")
	const auto & menuMods = MenuBackgrounds::menuMods();
	if(pictures.empty() && menuMods.empty())
		return configured;

	const std::string wanted = settings["general"]["mainMenuBackground"].String();
	std::vector<std::string> pool = {"default"};
	for(const auto & [id, image] : pictures)
		pool.push_back(id);
	for(const auto & mod : menuMods)
		pool.push_back("mod:" + mod.id);
	// "random" is drawn once per start of the game, so a menu mod's files are added once and the picture does not change under the player
	static std::string drawn;
	std::string chosen = wanted;
	if(!vstd::contains(pool, chosen))
	{
		if(drawn.empty() || !vstd::contains(pool, drawn))
			drawn = *RandomGeneratorUtil::nextItem(pool, CRandomGenerator::getDefault());
		chosen = drawn;
	}
	logGlobal->info("Main menu picture: %s (setting '%s', %d to choose from)", chosen, wanted, pool.size());
	if(chosen == "default")
		return configured;
	if(boost::starts_with(chosen, "mod:"))
	{
		for(const auto & mod : menuMods)
			if("mod:" + mod.id == chosen)
			{
				JsonNode window = menuModWindow(mod);
				if(window.isStruct())
					return window;
			}
		return configured;
	}

	if(!vanilla["window"].isStruct())
		return configured;
	JsonNode window = vanilla["window"];
	for(const auto & [id, image] : pictures)
	{
		if(id != chosen)
			continue;
		JsonNode picture;
		picture.String() = image;
		window["background"] = std::move(picture);
	}
	// the release's own buttons, from its own sprite archive, where it has them (the buttons of the one set the game resolves carry a
	// pink glow made for the Shadow of Death picture, which shows as a halo on any other picture: October 3rd)
	// (a dropped or mod-listed picture has no release of its own: it takes the first release's buttons)
	// every picture, a release's own main picture included, has the buttons with their glow, which was made to match one picture only,
	// turned into a soft shadow (and the sharpened, HotA-sized set the launcher makes where it has run): the release's own sprites were
	// drawn at the original size, so the two main pictures showed buttons a fifth larger than every other picture (lead, October 6th)
	std::string buttonsOf = chosen;
	const std::string buttonsPrefix = "DMBN-";
	if(!std::any_of(MenuBackgrounds::eras().begin(), MenuBackgrounds::eras().end(), [&chosen](const MenuEra & era) { return era.id == chosen && !era.sprites.empty(); }))
		for(const auto & era : MenuBackgrounds::eras())
			if(!era.sprites.empty())
			{
				buttonsOf = era.id;
				break;
			}
	for(const auto & era : MenuBackgrounds::eras())
	{
		if(era.id != buttonsOf || era.sprites.empty())
			continue;
		const auto own = [&era, &buttonsPrefix](JsonNode & node)
		{
			if(!node["name"].isString())
				return;
			const std::string name = node["name"].String();
			if(MenuBackgrounds::sprite(era, name).empty())
				return;
			// a release's own button is used on its own picture only where it is a cut-out: Armageddon's Blade's buttons (main and sub
			// menu) have a piece of its 800x600 picture drawn round them, which shows as a box on any other size or sharpening of that
			// picture (October 4th: "hella fucked up"). The Complete release's buttons, cut out and made neutral, are drawn instead;
			// that release's glow is dark on dark pictures and made neutral on every other
			std::string prefix = buttonsPrefix;
			std::string source = era.id;
			if(prefix == "DMBM-" && !MenuBackgrounds::isCutout(era, name))
				prefix = "DMBN-";
			if(prefix == "DMBN-")
			{
				const auto & eras = MenuBackgrounds::eras();
				const auto complete = std::find_if(eras.begin(), eras.end(), [&name](const MenuEra & other)
				{
					return other.id == "h3bitmap" && !other.sprites.empty() && MenuBackgrounds::isCutout(other, name);
				});
				if(complete != eras.end())
					source = complete->id;
				else if(!MenuBackgrounds::isCutout(era, name))
					for(const auto & other : eras)
						if(!other.sprites.empty() && MenuBackgrounds::isCutout(other, name))
						{
							source = other.id;
							break;
						}
			}
			node["name"].String() = prefix + source + "-" + name;
		};
		for(auto & item : window["items"].Vector())
		{
			for(auto & button : item["buttons"].Vector())
				own(button);
			for(auto & imageNode : item["images"].Vector())
				own(imageNode);
		}
	}
	const std::string lost = missingFromMenu(window, {});
	if(lost.empty())
		return window;
	logGlobal->warn("Main menu: the picture %s is not used, %s cannot be found", chosen, lost);
	return configured;
}

CMainMenu::CMainMenu()
{
	pos.w = ENGINE->screenDimensions().x;
	pos.h = ENGINE->screenDimensions().y;

	windowConfig = mainMenuWindow();
	menu = std::make_shared<CMenuScreen>(windowConfig);
	OBJECT_CONSTRUCTION;

	backgroundAroundMenu = std::make_shared<CFilledTexture>(CMainMenuConfig::get().surroundPicture(), pos);
}

CMainMenu::~CMainMenu() = default;

void CMainMenu::playIntroVideos()
{
	auto playVideo = [](std::string video, bool rim, float scaleFactor, std::function<void(bool)> cb){
		if(ENGINE->video().open(VideoPath::builtin(video), scaleFactor))
			ENGINE->windows().createAndPushWindow<VideoWindow>(VideoPath::builtin(video), rim ? ImagePath::builtin("INTRORIM") : ImagePath::builtin(""), true, scaleFactor, [cb](bool skipped){ cb(skipped); });
		else
			cb(true);
	};

	playVideo("3DOLOGO.SMK", false, 1.25, [playVideo, this](bool skipped){
		if(!skipped)
			playVideo("NWCLOGO.SMK", false, 2, [playVideo, this](bool skipped){
				if(!skipped)
					playVideo("H3INTRO.SMK", true, 1, [this](bool skipped){
						playMusic();
					});
				else
					playMusic();
			});
		else
			playMusic();
	});
}

void CMainMenu::playMusic()
{
	ENGINE->music().playMusic(AudioPath::builtin("Music/MainMenu"), true, true);
}

void CMainMenu::activate()
{
	// check if screen was resized while main menu was inactive - e.g. in gameplay mode
	if (pos.dimensions() != ENGINE->screenDimensions())
	{
		onScreenResize();
		menu->onScreenResize();
	}

	CIntObject::activate();
}

void CMainMenu::onScreenResize()
{
	pos.w = ENGINE->screenDimensions().x;
	pos.h = ENGINE->screenDimensions().y;

	backgroundAroundMenu->pos = pos;
}

void CMainMenu::makeActiveInterface()
{
	ENGINE->windows().pushWindow(GAME->mainmenu());
	ENGINE->windows().pushWindow(menu);
	menu->switchToTab(menu->getActiveTab());
}

void CMainMenu::openLobby(ESelectionScreen screenType, bool host, const std::vector<std::string> & names, ELoadMode loadMode, bool battleMode, bool hotseatMode, std::string server, ui16 port)
{
	GAME->server().resetStateForLobby(screenType == ESelectionScreen::newGame ? EStartMode::NEW_GAME : EStartMode::LOAD_GAME, screenType, EServerMode::LOCAL, names);
	GAME->server().loadMode = loadMode;
	GAME->server().hotseatMode = hotseatMode;
	GAME->server().battleMode = battleMode;

	ENGINE->windows().createAndPushWindow<CSimpleJoinScreen>(host, server, port);
}

void CMainMenu::openCampaignLobby(const std::string & campaignFileName, const std::string & campaignSet)
{
	GAME->server().resetStateForLobby(EStartMode::CAMPAIGN, ESelectionScreen::campaignList, EServerMode::LOCAL, {});
	GAME->server().campaignToStart = CServerHandler::CampaignToStart{campaignFileName, campaignSet};
	ENGINE->windows().createAndPushWindow<CSimpleJoinScreen>();
}

void CMainMenu::openCampaignScreen(std::string name)
{
	auto const & config = CMainMenuConfig::get().getCampaigns();

	if(!vstd::contains(config.Struct(), name))
	{
		logGlobal->error("Unknown campaign set: %s", name);
		return;
	}

	ENGINE->windows().createAndPushWindow<CCampaignScreen>(config, name);
}

void CMainMenu::startTutorial()
{
	ResourcePath tutorialMap("Maps/Tutorial.tut", EResType::MAP);
	if(!CResourceHandler::get()->existsResource(tutorialMap))
	{
		CInfoWindow::showInfoDialog(LIBRARY->generaltexth->translate("core.genrltxt.742"), std::vector<std::shared_ptr<CComponent>>(), PlayerColor(1));
		return;
	}
		
	ScenarioSelection selection;
	selection.type = ScenarioSelection::EType::MAP;
	selection.fileURI = tutorialMap.getName();
	CMainMenu::openLobby(ESelectionScreen::newGame, true, {}, ELoadMode::TUTORIAL, false);
	GAME->server().startScenarioAfterConnection(selection);
}

void CMainMenu::openHighScoreScreen()
{
	ENGINE->windows().createAndPushWindow<CHighScoreScreen>(CHighScoreScreen::HighScorePage::SCENARIO);
	return;
}

std::shared_ptr<CPicture> CMainMenu::createPicture(const JsonNode & config)
{
	return std::make_shared<CPicture>(ImagePath::fromJson(config["name"]), (int)config["x"].Float(), (int)config["y"].Float());
}

CMultiMode::CMultiMode(ESelectionScreen ScreenType)
	: screenType(ScreenType)
{
	OBJECT_CONSTRUCTION;

	background = std::make_shared<CPicture>(ImagePath::builtin("MuPopUpCustom"));
	pos = background->center(); //center, window has size of bg graphic

	const auto& multiplayerConfig = CMainMenuConfig::get().getConfig()["multiplayer"];
	if (multiplayerConfig.isVector() && !multiplayerConfig.Vector().empty())
		picture = std::make_shared<CPicture>(ImagePath::fromJson(*RandomGeneratorUtil::nextItem(multiplayerConfig.Vector(), CRandomGenerator::getDefault())), 16, 77);

	textTitle = std::make_shared<CTextBox>("", Rect(7, 18, 440, 50), 0, FONT_BIG, ETextAlignment::CENTER, Colors::WHITE);
	textTitle->setText(LIBRARY->generaltexth->zelp[263].second);

	auto addresses = ServerDiscovery::ipAddresses();
	textTitleIp = std::make_shared<CTextBox>("", Rect(7, 38, 440, 50), 0, FONT_TINY, ETextAlignment::CENTER, Colors::WHITE);
	textTitleIp->setText(LIBRARY->generaltexth->translate("vcmi.mainMenu.ipAddress") + ": " + (addresses.empty() ? LIBRARY->generaltexth->translate("vcmi.mainMenu.ipAddressUnknown") : (addresses.front() + ":" + std::to_string(GAME->server().getLocalPort()))));

	statusBar = CGStatusBar::create(std::make_shared<CPicture>(background->getSurface(), Rect(7, 423, 440, 18), 7, 423));

	buttonHotseat = std::make_shared<CButton>(Point(373, 78 + 57 * 0), AnimationPath::builtin("MUBHOT.DEF"), LIBRARY->generaltexth->zelp[266], std::bind(&CMultiMode::hostTCP, this, EShortcut::MAIN_MENU_HOTSEAT), EShortcut::MAIN_MENU_HOTSEAT);
	buttonLobby = std::make_shared<CButton>(Point(373, 78 + 57 * 1), AnimationPath::builtin("MUBONL.DEF"), LIBRARY->generaltexth->zelp[265], std::bind(&CMultiMode::openLobby, this), EShortcut::MAIN_MENU_LOBBY);

	buttonHost = std::make_shared<CButton>(Point(373, 78 + 57 * 2), AnimationPath::builtin("MUBHOST.DEF"), CButton::tooltip(LIBRARY->generaltexth->translate("vcmi.mainMenu.hostTCP"), ""), std::bind(&CMultiMode::hostTCP, this, EShortcut::MAIN_MENU_HOST_GAME), EShortcut::MAIN_MENU_HOST_GAME);
	buttonJoin = std::make_shared<CButton>(Point(373, 78 + 57 * 3), AnimationPath::builtin("MUBJOIN.DEF"), CButton::tooltip(LIBRARY->generaltexth->translate("vcmi.mainMenu.joinTCP"), ""), std::bind(&CMultiMode::joinTCP, this, EShortcut::MAIN_MENU_JOIN_GAME), EShortcut::MAIN_MENU_JOIN_GAME);

	buttonCancel = std::make_shared<CButton>(Point(373, 380), AnimationPath::builtin("MUBCANC.DEF"), LIBRARY->generaltexth->zelp[288], [this](){ close();}, EShortcut::GLOBAL_CANCEL);
}

void CMultiMode::openLobby()
{
	close();
	GAME->server().getGlobalLobby().activateInterface();
}

void CMultiMode::hostTCP(EShortcut shortcut)
{
	auto savedScreenType = screenType;
	close();
	ENGINE->windows().createAndPushWindow<CMultiPlayers>(getPlayersNames(), savedScreenType, true, ELoadMode::MULTI, shortcut);
}

void CMultiMode::joinTCP(EShortcut shortcut)
{
	auto savedScreenType = screenType;
	close();
	ENGINE->windows().createAndPushWindow<CMultiPlayers>(getPlayersNames(), savedScreenType, false, ELoadMode::MULTI, shortcut);
}

std::vector<std::string> CMultiMode::getPlayersNames()
{
	std::vector<std::string> playerNames;

	std::string playerNameStr = settings["general"]["playerName"].String();
	if (playerNameStr == "Player")
		playerNameStr = LIBRARY->generaltexth->translate("core.genrltxt.434");
	playerNames.push_back(playerNameStr);

	for (const auto & playerName : settings["general"]["multiPlayerNames"].Vector())
	{
		const std::string &nameStr = playerName.String();
		if (!nameStr.empty())
		{
			playerNames.push_back(nameStr);
		}
	}

	return playerNames;
}

void CMultiMode::onNameChange(std::string newText)
{
	Settings name = settings.write["general"]["playerName"];
	name->String() = newText;
}

JoinScreen::JoinScreen(ESelectionScreen ScreenType, const std::vector<std::string> & PlayerNames) :
	screenType(ScreenType), playerNames(PlayerNames)
{
	OBJECT_CONSTRUCTION;

	background = std::make_shared<CPicture>(ImagePath::builtin("MuPopUpCustom"));
	pos = background->center(); //center, window has size of bg graphic

	textTitle = std::make_shared<CTextBox>("", Rect(7, 18, 440, 50), 0, FONT_BIG, ETextAlignment::CENTER, Colors::WHITE);
	textTitle->setText(LIBRARY->generaltexth->translate("vcmi.mainMenu.chooseAvailableServers"));

	statusBar = CGStatusBar::create(std::make_shared<CPicture>(background->getSurface(), Rect(7, 423, 440, 18), 7, 423));

	buttonSearch = std::make_shared<CButton>(Point(373, 78 + 57 * 0), AnimationPath::builtin("MUBSRCH.DEF"), LIBRARY->generaltexth->zelp[273], [this](){
		auto savedScreenType = screenType;
		auto savedPlayerNames = playerNames;
		close();
		CMainMenu::openLobby(savedScreenType, false, savedPlayerNames, ELoadMode::MULTI, false);
	}, EShortcut::MAIN_MENU_JOIN_GAME);

	serverDiscovery = GAME->server().getNetworkHandler().createServerDiscovery(*this);
	serverDiscovery->start();

	buttonCancel = std::make_shared<CButton>(Point(373, 380), AnimationPath::builtin("MUBCANC.DEF"), LIBRARY->generaltexth->zelp[288], [this](){ close();}, EShortcut::GLOBAL_CANCEL);
}

JoinScreen::~JoinScreen()
{
	if(serverDiscovery)
		serverDiscovery->abort();
}

void JoinScreen::onServerDiscovered(const DiscoveredServer & server)
{
	ENGINE->dispatchMainThread([this, server]()
	{
		OBJECT_CONSTRUCTION;

		if(buttonsJoin.size() >= 12)
			return; //max 12 servers displayed

		auto button = std::make_shared<CButton>(Point(174, 114 + buttonsJoin.size() * 25), AnimationPath::builtin("GSPBUT2.DEF"), CButton::tooltip(), [this, server]{ 
			auto savedScreenType = screenType;
			auto savedPlayerNames = playerNames;
			close();
			CMainMenu::openLobby(savedScreenType, false, savedPlayerNames, ELoadMode::MULTI, false, false, server.address, server.port);
		});
		button->setTextOverlay(LIBRARY->generaltexth->translate("vcmi.mainMenu.join"), FONT_SMALL, Colors::WHITE);
		buttonsJoin.push_back(button);
		labelsJoin.push_back(std::make_shared<CLabel>(107, 124 + labelsJoin.size() * 25, FONT_SMALL, ETextAlignment::CENTER, Colors::WHITE, server.address + ":" + std::to_string(server.port)));
		redraw();
	});
}

CMultiPlayers::CMultiPlayers(const std::vector<std::string>& playerNames, ESelectionScreen ScreenType, bool Host, ELoadMode LoadMode, EShortcut shortcut)
	: host(Host), hotseat(shortcut == EShortcut::MAIN_MENU_HOTSEAT), loadMode(LoadMode), screenType(ScreenType)
{
	OBJECT_CONSTRUCTION;
	background = std::make_shared<CPicture>(ImagePath::builtin("MUHOTSEA.bmp"));
	pos = background->center(); //center, window has size of bg graphic

	std::string textTitleValue;
	std::string textSubtitleValue;
	std::string hotseatText = LIBRARY->generaltexth->allTexts[446];
	std::vector<std::string> hotseatLines;
	boost::split(hotseatLines, hotseatText, boost::is_any_of("\n"));
	if(hotseatLines.size() > 1)
	{
		textSubtitleValue = hotseatLines[1];
	}

	switch (shortcut)
	{
	case EShortcut::MAIN_MENU_HOTSEAT:
		textTitleValue = hotseatLines.empty() ? hotseatText : hotseatLines.front();
		break;
	case EShortcut::MAIN_MENU_HOST_GAME:
		textTitleValue = LIBRARY->generaltexth->translate("vcmi.mainMenu.hostTCP");
		break;
	case EShortcut::MAIN_MENU_JOIN_GAME:
		textTitleValue = LIBRARY->generaltexth->translate("vcmi.mainMenu.joinTCP");
		break;
	}

	textTitle = std::make_shared<CTextBox>(textTitleValue, Rect(25, 10, 315, 30), 0, FONT_BIG, ETextAlignment::CENTER, Colors::WHITE);
	textSubtitle = std::make_shared<CTextBox>(textSubtitleValue, Rect(25, 40, 315, 35), 0, FONT_BIG, ETextAlignment::CENTER, Colors::WHITE);

	for(int i = 0; i < inputNames.size(); i++)
	{
		inputNames[i] = std::make_shared<CTextInput>(Rect(60, 85 + i * 30, 280, 16), background->getSurface());
		inputNames[i]->setCallback(std::bind(&CMultiPlayers::onChange, this, _1));
	}

	buttonOk = std::make_shared<CButton>(Point(95, 338), AnimationPath::builtin("MUBCHCK.DEF"), LIBRARY->generaltexth->zelp[560], std::bind(&CMultiPlayers::enterSelectionScreen, this), EShortcut::GLOBAL_ACCEPT);
	buttonCancel = std::make_shared<CButton>(Point(205, 338), AnimationPath::builtin("MUBCANC.DEF"), LIBRARY->generaltexth->zelp[561], [this](){ close();}, EShortcut::GLOBAL_CANCEL);
	statusBar = CGStatusBar::create(std::make_shared<CPicture>(background->getSurface(), Rect(7, 381, 348, 18), 7, 381));

	for(int i = 0; i < playerNames.size(); i++)
	{
		inputNames[i]->setText(playerNames[i]);
	}

	buttonOk->block(hotseat && countEnteredNames() < 2);
#ifndef VCMI_MOBILE
	inputNames[0]->giveFocus();
#endif
}

size_t CMultiPlayers::countEnteredNames() const
{
	return std::count_if(inputNames.begin(), inputNames.end(), [](const auto & playerName)
	{
		return playerName->getText().length();
	});
}

void CMultiPlayers::onChange(std::string newText)
{
	buttonOk->block(hotseat && countEnteredNames() < 2);
}

void CMultiPlayers::enterSelectionScreen()
{
	std::vector<std::string> playerNames;
	for(auto playerName : inputNames)
	{
		if (playerName->getText().length())
			playerNames.push_back(playerName->getText());
	}

	Settings playerName = settings.write["general"]["playerName"];
	Settings multiPlayerNames = settings.write["general"]["multiPlayerNames"];
	multiPlayerNames->Vector().clear();
	if (!playerNames.empty())
	{
		playerName->String() = playerNames.front();
		for (auto playerNameIt = playerNames.begin()+1; playerNameIt != playerNames.end(); playerNameIt++)
		{
			multiPlayerNames->Vector().push_back(JsonNode(*playerNameIt));
		}
	}
	else
	{
		// Without the check the saving crashes directly.
		// When empty reset the player's name. This would translate to it being
		// the default for the next run. But enables deleting players, by just
		// deleting the names, otherwise some UI element should have been added.
		playerName->clear();
	}

	if(hotseat && playerNames.size() < 2)
		return;

	if(!host)
	{
		auto savedScreenType = screenType;
		auto savedPlayerNames = playerNames;
		close();
		ENGINE->windows().createAndPushWindow<JoinScreen>(savedScreenType, savedPlayerNames);
		return;
	}
	CMainMenu::openLobby(screenType, host, playerNames, loadMode, false, hotseat);
}

CSimpleJoinScreen::CSimpleJoinScreen(bool host, const std::string & server, ui16 port)
{
	OBJECT_CONSTRUCTION;
	// a server process may fail to start, then only the cancel button of the window ends the connection attempts
	const bool connectsToServerThread = host && !settings["session"]["donotstartserver"].Bool() && !settings["server"]["useProcess"].Bool();
	const bool invisible = ENGINE->isRoeData() || connectsToServerThread;
	if(!invisible)
	{
		background = std::make_shared<CPicture>(ImagePath::builtin("MUDIALOG.bmp")); // address background
		pos = background->center(); //center, window has size of bg graphic (x,y = 396,278 w=232 h=212)

		textTitle = std::make_shared<CTextBox>("", Rect(20, 10, 205, 50), 0, FONT_BIG, ETextAlignment::CENTER, Colors::WHITE);
		inputAddress = std::make_shared<CTextInput>(Rect(25, 68, 175, 16), background->getSurface());
		inputPort = std::make_shared<CTextInput>(Rect(25, 115, 175, 16), background->getSurface());
		buttonOk = std::make_shared<CButton>(Point(26, 142), AnimationPath::builtin("MUBCHCK.DEF"), LIBRARY->generaltexth->zelp[560], std::bind(&CSimpleJoinScreen::connectToServer, this), EShortcut::GLOBAL_ACCEPT);
	}
	if(host && !settings["session"]["donotstartserver"].Bool())
	{
		if(textTitle)
			textTitle->setText(LIBRARY->generaltexth->translate("vcmi.mainMenu.serverConnecting"));
		if(buttonOk)
			buttonOk->block(true);
		startConnection();
	}
	else
	{
		if(textTitle)
			textTitle->setText(LIBRARY->generaltexth->translate("vcmi.mainMenu.serverAddressEnter"));
		if(inputAddress)
			inputAddress->setCallback(std::bind(&CSimpleJoinScreen::onChange, this, _1));
		if(inputPort)
		{
			inputPort->setCallback(std::bind(&CSimpleJoinScreen::onChange, this, _1));
			inputPort->setFilterNumber(0, 65535);
		}
		if(inputAddress)
			inputAddress->giveFocus();
	}
	if(!invisible)
	{
		inputAddress->setText(host ? GAME->server().getLocalHostname() : GAME->server().getRemoteHostname());
		inputPort->setText(std::to_string(host ? GAME->server().getLocalPort() : GAME->server().getRemotePort()));
		buttonOk->block(inputAddress->getText().empty() || inputPort->getText().empty());

		buttonCancel = std::make_shared<CButton>(Point(142, 142), AnimationPath::builtin("MUBCANC.DEF"), LIBRARY->generaltexth->zelp[561], std::bind(&CSimpleJoinScreen::leaveScreen, this), EShortcut::GLOBAL_CANCEL);
		statusBar = CGStatusBar::create(std::make_shared<CPicture>(background->getSurface(), Rect(7, 186, 218, 18), 7, 186));
	}

	if(!server.empty())
	{
		inputAddress->setText(server);
		inputPort->setText(std::to_string(port));
		connectToServer();
	}
}

void CSimpleJoinScreen::connectToServer()
{
	if(textTitle)
		textTitle->setText(LIBRARY->generaltexth->translate("vcmi.mainMenu.serverConnecting"));
	if(buttonOk)
		buttonOk->block(true);
	ENGINE->input().stopTextInput();

	startConnection(inputAddress ? inputAddress->getText() : "", inputPort ? static_cast<ui16>(std::stoul(inputPort->getText())) : 0);
}

void CSimpleJoinScreen::leaveScreen()
{
	textTitle->setText(LIBRARY->generaltexth->translate("vcmi.mainMenu.serverClosing"));
	GAME->server().cancelConnection();
	close();
}

void CSimpleJoinScreen::onChange(const std::string & newText)
{
	if(buttonOk)
		buttonOk->block(inputAddress->getText().empty() || inputPort->getText().empty());
}

void CSimpleJoinScreen::startConnection(const std::string & addr, ui16 port)
{
	if(addr.empty())
	{
		GAME->server().startLocalServerAndConnect(false);
	}
	else
	{
		// DMB (S918): a player who comes back knows the game and goes straight to it; the preview is a connection of its own, and the way back was lost with it
		if(GAME->server().isComingBack())
		{
			GAME->server().connectToServer(addr, port);
			return;
		}
		// Show lobby preview before fully connecting as a player
		GAME->server().startLobbyPreview(addr, port, [addr, port]()
		{
			GAME->server().connectToServer(addr, port);
		});
	}
}

/// DMB: the generated picture the last default loading screen chose from the player's LoadingScreens folder; empty when it was the game's own
static std::string customLoadingPicture;

/// DMB: the loading pictures of the game's releases carry their own bar, a dark or gold frame painted into the picture, and the game's
/// progress blocks (config "loadbar", x 395 y 548 in the 800x600 layout) are meant to fill it: that is where it stands in Armageddon's Blade,
/// Shadow of Death, Heroes III Complete and Horn of the Abyss (the frame at x 392 y 546). The Restoration of Erathia picture has its frame
/// higher and further left (x 330 y 524), so the blocks and the stage text hung below it and the text stood on its edge (October 10th:
/// "this is still an issue"). By picture: how far the frame is from that usual place. Any other picture keeps the usual place.
/// DMB (a player's 2560x1440 picture, November 1st): the picture says where its bar is. The slot (a dark or teal bar about 365 pixels wide and 20 high in the 800x600
/// layout) is looked for in the picture's own file, whichever picture it is: two different images have carried the name of the Restoration of Erathia one, one
/// with its slot at x 330 y 524 and a remastered one with a gold frame at x 392 y 545, and a table by name was right for only one of them. Returns where the
/// progress blocks' first block goes (in 800x600 units), or nothing when no slot is found (the usual place then).
static std::optional<Point> findBarSlot(const boost::filesystem::path & file)
{
	const auto rgba = DmbSdl::loadPicture(file, SDL_PIXELFORMAT_RGBA32);
	if(!rgba)
		return std::nullopt;
	std::optional<Point> found;
	const double sx = rgba->w / 800.0;
	const double sy = rgba->h / 600.0;
	const auto dark = [&](int x, int y)
	{
		const uint8_t * p = static_cast<const uint8_t *>(rgba->pixels) + y * rgba->pitch + x * 4;
		return (p[0] * 30 + p[1] * 59 + p[2] * 11) / 100 < 100 && p[3] > 200;
	};
	int bandStart = -1, bandRun = 0, bandX = 0, bandRows = 0;
	const auto closeBand = [&]()
	{
		if(!found && bandStart >= 0 && bandRows >= static_cast<int>(12 * sy) && bandRows <= static_cast<int>(40 * sy))
			found = Point(static_cast<int>(bandX / sx), static_cast<int>(bandStart / sy));
		bandStart = -1;
		bandRows = 0;
	};
	for(int y = static_cast<int>(rgba->h * 0.8); y < rgba->h && !found; ++y)
	{
		// the longest dark run of this row that is about a slot wide
		int bestStart = -1, bestLen = 0, runStart = -1;
		for(int x = 0; x <= rgba->w; ++x)
		{
			if(x < rgba->w && dark(x, y))
			{
				if(runStart < 0)
					runStart = x;
				continue;
			}
			if(runStart >= 0 && x - runStart > bestLen)
			{
				bestLen = x - runStart;
				bestStart = runStart;
			}
			runStart = -1;
		}
		const bool slotWide = bestLen >= static_cast<int>(340 * sx) && bestLen <= static_cast<int>(400 * sx);
		if(slotWide && (bandStart < 0 || std::abs(bestStart - bandX) <= static_cast<int>(4 * sx)))
		{
			if(bandStart < 0)
			{
				bandStart = y;
				bandX = bestStart;
			}
			++bandRows;
			bandRun = bestLen;
		}
		else
			closeBand();
	}
	closeBand();
	(void)bandRun;
	return found;
}

/// the file of the custom loading picture chosen for this load (customLoadingPicture is "DMBLoad-" and its slug)
static boost::filesystem::path customLoadingPicturePath()
{
	for(const auto & picture : MenuBackgrounds::loadingScreens())
		if("DMBLoad-" + picture.slug == customLoadingPicture)
			return picture.path;
	return {};
}

static Point loadBarShift(const std::string & pictureName)
{
	static const std::vector<std::pair<std::string, Point>> shifts = {
		{"DMBLoad-restoration-of-erathia-loading-screen", Point(-62, -22)},
	};
	for(const auto & entry : shifts)
		if(entry.first == pictureName)
			return entry.second;
	return Point(0, 0);
}

/// DMB: a loading picture with a gold frame round its bar (the Horn of the Abyss one, and the pictures made like it) has an ornament standing above the
/// middle of the frame, and the stage text sat on it (October 6th, and again November 7th: "regression: text is back over the load bar for certain
/// mods": the Horn of the Abyss main menu mod's own loading picture, which the pool draws as the game's own loading screen). The first answer lifted the
/// text for the player's own pictures only. This looks for the frame in the picture as the game draws it (800x600 layout units), whichever picture it is
/// (a mod's, the game's, a dropped-in file): a thin line of gold (a yellow-gold hue, not the orange or brown of a picture's own colours) across the bar's width
/// just above its blocks, with the plain picture above it. A picture with that frame has the ornament, and its first row is where gold shows over the
/// bar's middle and not in the columns beside it (the frame's own height when it is not told apart). Returns that row, or nothing for a picture with no
/// such frame (the game's own loading picture, Tides of War's), which is left as it is.
static std::optional<int> findBarOrnamentTop(const ImagePath & picture, int barLeft, int barRight, int barY)
{
	try
	{
		const auto image = ENGINE->renderHandler().loadImage(picture, EImageBlitMode::OPAQUE);
		if(!image || image->dimensions() != Point(800, 600))
			return std::nullopt;
		Canvas canvas(Point(800, 600), CanvasScalingPolicy::IGNORE);
		canvas.draw(image, Point(0, 0));
		const auto gold = [&canvas](int x, int y)
		{
			if(x < 0 || y < 0 || x >= 800 || y >= 600)
				return false;
			const ColorRGBA c = canvas.getPixel(Point(x, y));
			// hue 36 to 58 degrees (red is the largest, green between), saturation at least 0.35, value at least 0.5
			const int r = c.r;
			const int g = c.g;
			const int b = c.b;
			return r >= 128 && g >= b && r > b && (r - b) * 100 >= 35 * r && (g - b) * 1000 >= 600 * (r - b) && (g - b) * 1000 <= 967 * (r - b);
		};
		// the share of the bar's width, from 15 pixels inside each end, that is gold in a row
		const auto goldShare = [&gold, barLeft, barRight](int y)
		{
			int total = 0;
			int found = 0;
			for(int x = barLeft + 15; x < barRight - 15; x += 2)
			{
				++total;
				found += gold(x, y) ? 1 : 0;
			}
			return total > 0 ? static_cast<double>(found) / total : 0.0;
		};
		int frameTop = -1;
		for(int y = barY - 7; y < barY; ++y)
			if(goldShare(y) >= 0.75)
			{
				frameTop = y;
				break;
			}
		if(frameTop < 0 || goldShare(frameTop - 9) >= 0.4)
			return std::nullopt;

		const int centerX = (barLeft + barRight) / 2;
		int crest = -1;
		int crestRows = 0;
		for(int y = frameTop - 14; y < frameTop; ++y)
		{
			int band = 0;
			int beside = 0;
			for(int dx = -22; dx <= 22; ++dx)
				band += gold(centerX + dx, y) ? 1 : 0;
			for(int dx = 60; dx <= 110; ++dx)
				beside += (gold(centerX - dx, y) ? 1 : 0) + (gold(centerX + dx, y) ? 1 : 0);
			// at least 4 of the band's 45 pixels, and the 102 beside it at most a third as dense
			if(band >= 4 && beside * 135 <= band * 102)
			{
				if(crest < 0)
					crest = y;
				++crestRows;
			}
		}
		return crestRows >= 4 ? crest : frameTop - 9;
	}
	catch(const std::exception & e)
	{
		logGlobal->warn("Loading screen: the bar's ornament could not be looked for: %s", e.what());
	}
	return std::nullopt;
}

CLoadingScreen::CLoadingScreen()
	: CLoadingScreen(getBackground())
{
}

CLoadingScreen::CLoadingScreen(ImagePath background)
	: CWindowObject(BORDERED, background)
{
	OBJECT_CONSTRUCTION;
	const bool customPicture = !customLoadingPicture.empty() && background == ImagePath::builtin(customLoadingPicture);

	addUsedEvents(TIME);

	ENGINE->music().stopMusic(5000);

	const auto& conf = CMainMenuConfig::get().getConfig()["loading"];

	const auto& backgroundConfig = conf["background"];
	// the picture on screen: the window's own, or the one the config draws over it
	ImagePath shownPicture = background;
	if (!backgroundConfig.Vector().empty() && !customPicture)
	{
		shownPicture = ImagePath::fromJson(*RandomGeneratorUtil::nextItem(backgroundConfig.Vector(), CRandomGenerator::getDefault()));
		backimg = std::make_shared<CPicture>(shownPicture);
	}

	for (const JsonNode& node : conf["images"].Vector())
	{
		auto image = std::make_shared<CPicture>(ImagePath::fromJson(*RandomGeneratorUtil::nextItem(node["name"].Vector(), CRandomGenerator::getDefault())), Point(node["x"].Integer(), node["y"].Integer()));
		images.push_back(image);
	}

	const auto& loadframeConfig = conf["loadframe"];
	if (loadframeConfig.isStruct())
	{
		loadFrame = std::make_shared<CPicture>(
			ImagePath::fromJson(*RandomGeneratorUtil::nextItem(loadframeConfig["name"].Vector(), CRandomGenerator::getDefault())),
			loadframeConfig["x"].Integer(),
			loadframeConfig["y"].Integer()
			);
	}

	// DMB: the bar's settings sit under "loadbar" in the game's mainmenu.json, and straight under "loading" in
	// the older form, with "name" one word. Tides of War's main menu mod has only that, and its file stands in
	// for the game's whole (the file system gives the last mod's copy, no merge): the bar drew no block and
	// the phase text sat at the window's centre (September 29th: "load screen text font is still not
	// centered, and there was no load bar action")
	const JsonNode & loadbarConfig = (!conf["loadbar"].isStruct() && conf["amount"].isNumber()) ? conf : conf["loadbar"];
	Point barShift = customPicture ? loadBarShift(customLoadingPicture) : Point(0, 0);
	// only the pictures the table names (the Restoration of Erathia one, whose frame has been in two places) are looked at; every other picture keeps the usual place, as it did
	if(customPicture && loadbarConfig.isStruct() && barShift != Point(0, 0))
	{
		// the picture's own slot, found in its file, wins over the table by name
		const auto path = customLoadingPicturePath();
		if(!path.empty())
			if(const auto slot = findBarSlot(path))
			{
				barShift = Point(slot->x + 3 - static_cast<int>(loadbarConfig["x"].Integer()), slot->y + 3 - static_cast<int>(loadbarConfig["y"].Integer()));
				logGlobal->info("Loading screen bar found at %d,%d in the picture", slot->x, slot->y);
			}
	}
	if (loadbarConfig.isStruct())
	{
		const JsonNode & loadbarNames = loadbarConfig["name"];
		AnimationPath loadbarPath = loadbarNames.isVector()
			? AnimationPath::fromJson(*RandomGeneratorUtil::nextItem(loadbarNames.Vector(), CRandomGenerator::getDefault()))
			: AnimationPath::fromJson(loadbarNames);
		const int posx = loadbarConfig["x"].Integer() + barShift.x;
		const int posy = loadbarConfig["y"].Integer() + barShift.y;
		const int blockSize = loadbarConfig["size"].Integer();
		const int blocksAmount = loadbarConfig["amount"].Integer();
		for (int i = 0; i < blocksAmount; ++i)
		{
			progressBlocks.push_back(std::make_shared<CAnimImage>(loadbarPath, i, 0, posx + i * blockSize, posy));
			progressBlocks.back()->deactivate();
			progressBlocks.back()->visible = false;
		}
	}

	// DMB: a map generator's current stage (setPhase), centred over the load bar, unless the config
	// places it: "loading" : { "phase" : { "x" : 575, "y" : 536 } }
	Point phasePos(400, 536);
	if(conf["phase"].isStruct())
		phasePos = Point(conf["phase"]["x"].Integer(), conf["phase"]["y"].Integer());
	else if(loadbarConfig.isStruct())
		phasePos = Point(loadbarConfig["x"].Integer() + loadbarConfig["size"].Integer() * loadbarConfig["amount"].Integer() / 2, loadbarConfig["y"].Integer() - 12) + barShift;
	// a picture with a gold frame round its bar has an ornament standing above its middle, and the stage text sat on that ornament (October
	// 6th: "our map generation/loading screen text overlaps with their cool bar"; November 7th: "regression: text is back over the load bar for
	// certain mods"): the text goes above the ornament wherever the picture is found, a mod's own, the game's or the player's
	if(loadbarConfig.isStruct() && !conf["phase"].isStruct())
		if(const auto ornament = findBarOrnamentTop(shownPicture, static_cast<int>(loadbarConfig["x"].Integer()) + barShift.x, static_cast<int>(loadbarConfig["x"].Integer() + loadbarConfig["size"].Integer() * loadbarConfig["amount"].Integer()) + barShift.x, static_cast<int>(loadbarConfig["y"].Integer()) + barShift.y))
			phasePos.y = std::min(phasePos.y, *ornament - 11);
	phaseLabel = std::make_shared<CLabel>(phasePos.x, phasePos.y, FONT_MEDIUM, ETextAlignment::CENTER, Colors::YELLOW, "");

	// S699, S701, S702 (the 10 minute limit on map generation is gone): a "Cancel" button at the lower left, level with the load bar, while a
	// generator is making the map in this game (MapGenerators::isRunning, so the host's screen only); it ends the generator and its whole tree,
	// the server tells every player the map was not made, and the lobby stays as it was. Shown by tick, hidden otherwise.
	cancelButton = std::make_shared<CButton>(Point(0, 0), AnimationPath::builtin("MapGenCancelButton"),
		CButton::tooltip(LIBRARY->generaltexth->translate("vcmi.dmb.mapGenerator.loading.cancel"), LIBRARY->generaltexth->translate("vcmi.dmb.mapGenerator.loading.cancelHelp")),
		[this]()
		{
			logGlobal->info("Load screen: the player cancelled the map generator");
			cancelPressed = true; // tick hides the button
			MapGenerators::cancel();
		});
	cancelButton->setTextOverlay(LIBRARY->generaltexth->translate("vcmi.dmb.mapGenerator.loading.cancel"), FONT_MEDIUM, Colors::YELLOW);
	{
		// DMB (S943/S969, on the picture of it, December 31st: "MUCH BETTER"): as far from the left edge as the bar's frame ends from the right
		// one, and as high as the bar. The frame is 5 pixels round the blocks and its end pieces stand 25 past the last one (the loading pictures'
		// common bar). A picture whose bar leaves no room there gets the button in the lower left corner.
		Point at(20, pos.h - cancelButton->pos.h - 20);
		if(loadbarConfig.isStruct() && !progressBlocks.empty())
		{
			const int barLeft = static_cast<int>(loadbarConfig["x"].Integer()) + barShift.x;
			const int barRight = barLeft + static_cast<int>(loadbarConfig["size"].Integer() * loadbarConfig["amount"].Integer());
			const int gap = std::max(pos.w - barRight - 25, 14);
			if(gap + cancelButton->pos.w + 14 <= barLeft - 27)
				at = Point(gap, static_cast<int>(loadbarConfig["y"].Integer()) + barShift.y - 5);
		}
		cancelButton->moveBy(at);
	}
	cancelButton->setEnabled(false);
}

void CLoadingScreen::setPhase(const std::string & text)
{
	if(!phaseLabel || phaseLabel->getText() == text)
		return;
	phaseLabel->setText(text);
	if(!text.empty())
		logGlobal->info("Load screen: %s", text);
}

CLoadingScreen::~CLoadingScreen()
{
}

void CLoadingScreen::tick(uint32_t msPassed)
{
	if(cancelButton)
	{
		const bool offer = MapGenerators::isRunning() && !cancelPressed;
		if(offer != cancelShown)
		{
			cancelShown = offer;
			cancelButton->setEnabled(offer);
		}
	}

	if(!progressBlocks.empty())
	{
		int status = float(get()) / 255.f * progressBlocks.size();
		
		for(int i = 0; i < status; ++i)
		{
			progressBlocks.at(i)->activate();
			progressBlocks.at(i)->visible = true;
		}
	}
}

ImagePath CLoadingScreen::getBackground()
{
	// DMB: the pictures the player dropped into their LoadingScreens folder join the game's own in the pool; general.loadingScreen is
	// "random" (one of them each time a game loads), "default" (the game's own) or one picture's id ("file:<name>"); an id no longer in
	// the folder is "random" again
	customLoadingPicture.clear();
	const auto & pictures = MenuBackgrounds::loadingScreens();
	if(!pictures.empty())
	{
		std::vector<std::string> pool = {"default"};
		for(const auto & picture : pictures)
			pool.push_back(picture.id);
		std::string chosen = settings["general"]["loadingScreen"].String();
		if(!vstd::contains(pool, chosen))
			chosen = *RandomGeneratorUtil::nextItem(pool, CRandomGenerator::getDefault());
		for(const auto & picture : pictures)
			if(picture.id == chosen)
			{
				customLoadingPicture = "DMBLoad-" + picture.slug;
				logGlobal->info("Loading screen: %s", chosen);
				return ImagePath::builtin(customLoadingPicture);
			}
	}

	ImagePath fname = ImagePath::builtin("loadbar");
	const auto & conf = CMainMenuConfig::get().getConfig()["loading"];

	if(conf.isStruct())
	{
		if(conf["background"].isVector())
			return ImagePath::fromJson(*RandomGeneratorUtil::nextItem(conf["background"].Vector(), CRandomGenerator::getDefault()));
		
		if(conf["background"].isString())
			return ImagePath::fromJson(conf["background"]);
		
		return fname;
	}
	
	if(conf.isVector() && !conf.Vector().empty())
		return ImagePath::fromJson(*RandomGeneratorUtil::nextItem(conf.Vector(), CRandomGenerator::getDefault()));
	
	return fname;
}
