/*
 * CLobbyScreen.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "CLobbyScreen.h"

#include "CBonusSelection.h"
#include "TurnOptionsTab.h"
#include "ExtraOptionsTab.h"
#include "OptionsTab.h"
#include "RandomMapTab.h"
#include "SelectionTab.h"
#include "BattleOnlyModeTab.h"
#include "MapGenTab.h"

#include "../CServerHandler.h"
#include "../GameEngine.h"
#include "../GameChatHandler.h"
#include "../GameInstance.h"
#include "../gui/Shortcut.h"
#include "../gui/WindowHandler.h"
#include "../widgets/Buttons.h"
#include "../widgets/GraphicalPrimitiveCanvas.h"
#include "../widgets/TextControls.h"
#include "../windows/InfoWindows.h"
#include "../render/Colors.h"
#include "../globalLobby/GlobalLobbyClient.h"

#include "../../lib/AsyncRunner.h"
#include "../../lib/CConfigHandler.h"
#include "../../lib/texts/CGeneralTextHandler.h"
#include "../../lib/campaign/CampaignHandler.h"
#include "../../lib/mapping/CMapInfo.h"
#include "../../lib/networkPacks/PacksForLobby.h"
#include "../../lib/rmg/CMapGenOptions.h"
#include "../../lib/modding/AddonCode.h"
#include "../../lib/modding/MapGenerators.h"
#include "../../lib/GameLibrary.h"

CLobbyScreen::CLobbyScreen(ESelectionScreen screenType, bool hideScreen)
	: CSelectionBase(screenType), bonusSel(nullptr)
{
	OBJECT_CONSTRUCTION;
	tabSel = std::make_shared<SelectionTab>(screenType);
	curTab = tabSel;

	auto initLobby = [&]()
	{
		tabSel->callOnSelect = [this](std::shared_ptr<CMapInfo> mapInfo)
		{
			GAME->server().setMapInfo(mapInfo, nullptr);
			if(curTab != tabBattleOnlyMode)
				updateStartButtonState();
		};

		buttonSelect = std::make_shared<CButton>(Point(411, 80), AnimationPath::builtin("GSPBUTT.DEF"), LIBRARY->generaltexth->zelp[45], 0, EShortcut::LOBBY_SELECT_SCENARIO);
		buttonSelect->addCallback([this]()
		{
			toggleTab(tabSel);
			if (getMapInfo() && getMapInfo()->isRandomMap)
				GAME->server().setMapInfo(tabSel->getSelectedMapInfo());
		});

		buttonOptions = std::make_shared<CButton>(Point(411, 510), AnimationPath::builtin("GSPBUTT.DEF"), LIBRARY->generaltexth->zelp[46], std::bind(&CLobbyScreen::toggleTab, this, tabOpt), EShortcut::LOBBY_ADDITIONAL_OPTIONS);
		if(settings["general"]["enableUiEnhancements"].Bool())
		{
			if(screenType == ESelectionScreen::newGame)
				buttonBattleMode = std::make_shared<CButton>(Point(619, 80), AnimationPath::builtin("GSPButton2Arrow"), CButton::tooltip("", LIBRARY->generaltexth->translate("vcmi.lobby.battleOnlyMode.help")), [this](){
					updateAfterStateChange(); // creates tabBattleOnlyMode -> cannot created by init of object because GAME->server().isGuest() isn't valid at that point
					toggleTab(tabBattleOnlyMode);
				}, EShortcut::LOBBY_BATTLE_MODE);
			buttonExtraOptions = std::make_shared<CButton>(Point(619, 510), AnimationPath::builtin("GSPButton2Arrow"), LIBRARY->generaltexth->zelp[46], std::bind(&CLobbyScreen::toggleTab, this, tabExtraOptions), EShortcut::LOBBY_EXTRA_OPTIONS);
		}
	};

	if(screenType != ESelectionScreen::campaignList && isMultiplayerNetworkLobby())
	{
		buttonChat = std::make_shared<CButton>(Point(619, 105), AnimationPath::builtin("GSPBUT2.DEF"), LIBRARY->generaltexth->zelp[48], std::bind(&CLobbyScreen::toggleChat, this), EShortcut::LOBBY_TOGGLE_CHAT);
		buttonChat->setTextOverlay(card->showChat ? LIBRARY->generaltexth->allTexts[531] : LIBRARY->generaltexth->allTexts[532], FONT_SMALL, Colors::WHITE);
	}

	switch(screenType)
	{
	case ESelectionScreen::newGame:
	{
		tabOpt = std::make_shared<OptionsTab>();
		tabTurnOptions = std::make_shared<TurnOptionsTab>();
		tabExtraOptions = std::make_shared<ExtraOptionsTab>();
		tabRand = std::make_shared<RandomMapTab>();
		tabRand->mapInfoChanged += std::bind(&IServerAPI::setMapInfo, &GAME->server(), _1, _2);

		// DMB: each map generator mod (lib/modding/MapGenerators.h) is another way to make the random map,
		// beside VCMI's own: a mode. The Random Map button opens the random map window in the mode last
		// used, and closes it, as in VCMI. Golden arrows at the top of that window, with the mode's name
		// between them, step through the modes, VCMI's own and then the generators in load order, round
		// again (K, September 27th: "the golden arrows should pick map generation mode"; a generator's own
		// pages have buttons of their own). The mode stays until changed, between games and sessions
		// (docs/modders/DMB_Map_Generation_Modes.md). Only the host sees the arrows. A generator that makes
		// the map at Begin (atBegin) gets its tab's settings as the lobby's random map; the players who
		// join need neither the generator nor its mod, since the server sends every player the whole
		// game, the map included (LobbyStartGame).
		const std::string rememberedMode = persistentStorage["dmb"]["randomMapMode"].String();
		for(const auto & found : MapGenerators::active())
		{
			if(!found.problem.empty())
			{
				logGlobal->warn("Map generator %s (mod %s) is not offered: %s", found.name, found.modID, found.problem);
				continue;
			}
			generatorTabs.push_back(std::make_shared<MapGenTab>(found));
			// the generator's code hash is worked out in the background now (cached by what the folder looks like), so Begin does not wait for it.
			// On the engine's task pool, which the game waits for before it ends, so the work never outlives what it uses
			if(found.atBegin)
				ENGINE->async().run([folder = found.codeFolder]() { AddonCode::warmFolderHash(folder); });
			if(found.modID == rememberedMode)
				randomMode = generatorTabs.size();
		}

		buttonRMG = std::make_shared<CButton>(Point(411, 105), AnimationPath::builtin("GSPBUTT.DEF"), LIBRARY->generaltexth->zelp[47], 0, EShortcut::LOBBY_RANDOM_MAP);
		buttonRMG->addCallback([this]() { pressRandomMap(); });

		if(!generatorTabs.empty())
		{
			// over the random map window, whichever mode's it is: after the tabs, so drawn above them
			const auto help = CButton::tooltipLocalized("vcmi.dmb.randomMode");
			modePrevious = std::make_shared<CButton>(Point(MODE_ARROW_LEFT, MODE_ARROW_TOP), AnimationPath::builtin("SCNRBLF"), help, [this]() { stepRandomMode(-1); });
			modeNext = std::make_shared<CButton>(Point(MODE_ARROW_RIGHT, MODE_ARROW_TOP), AnimationPath::builtin("SCNRBRT"), help, [this]() { stepRandomMode(1); });
			modeName = std::make_shared<CLabel>(MODE_NAME_CENTRE, MODE_NAME_MIDDLE, FONT_BIG, ETextAlignment::CENTER, Colors::YELLOW, "");
			updateModeBar();
			// a tab that repaints itself whole (a generator's page opened) would paint its background over
			// the bar: the lobby repaints instead, the bar last
			tabRand->setRedrawParent(true);
			for(const auto & tab : generatorTabs)
				tab->setRedrawParent(true);
			// the host's page of a generator's tab goes to the guests (K, October 9th)
			for(const auto & tab : generatorTabs)
			{
				std::weak_ptr<MapGenTab> weak = tab;
				tab->onPageShown = [this, weak](size_t)
				{
					const auto shown = weak.lock();
					if(shown && GAME->server().isHost() && curTab == shown)
						sendGeneratorView(*shown);
				};
				tab->onSettingsChanged = [this, weak]()
				{
					const auto shown = weak.lock();
					if(shown && GAME->server().isHost() && curTab == shown)
						sendGeneratorView(*shown);
				};
			}
		}

		card->iconDifficulty->addCallback(std::bind(&IServerAPI::setDifficulty, &GAME->server(), _1));

		buttonStart = std::make_shared<CButton>(Point(411, 535), AnimationPath::builtin("SCNRBEG.DEF"), LIBRARY->generaltexth->zelp[103], std::bind(&CLobbyScreen::start, this, false), EShortcut::LOBBY_BEGIN_STANDARD_GAME);
		initLobby();
		break;
	}
	case ESelectionScreen::loadGame:
	{
		tabOpt = std::make_shared<OptionsTab>();
		tabTurnOptions = std::make_shared<TurnOptionsTab>();
		tabExtraOptions = std::make_shared<ExtraOptionsTab>();
		buttonStart = std::make_shared<CButton>(Point(411, 535), AnimationPath::builtin("SCNRLOD.DEF"), LIBRARY->generaltexth->zelp[103], std::bind(&CLobbyScreen::start, this, false), EShortcut::LOBBY_LOAD_GAME);
		initLobby();
		break;
	}
	case ESelectionScreen::campaignList:
		tabSel->callOnSelect = std::bind(&IServerAPI::setMapInfo, &GAME->server(), _1, nullptr);
		buttonStart = std::make_shared<CButton>(Point(411, 535), AnimationPath::builtin("SCNRLOD.DEF"), CButton::tooltip(), std::bind(&CLobbyScreen::start, this, true), EShortcut::LOBBY_BEGIN_CAMPAIGN);
		break;
	}

	buttonStart->block(true); // to be unblocked after map list is ready

	buttonBack = std::make_shared<CButton>(Point(581, 535), AnimationPath::builtin("SCNRBACK.DEF"), LIBRARY->generaltexth->zelp[105], [&]()
	{
		bool wasInLobbyRoom = GAME->server().inLobbyRoom();
		GAME->server().sendClientDisconnecting();
		close();

		if (wasInLobbyRoom)
			GAME->server().getGlobalLobby().activateInterface();
	}, EShortcut::GLOBAL_CANCEL);

	if(hideScreen) // workaround to avoid confusing players by custom campaign list displaying for a few ms -> instead of this draw a black screen while "loading"
	{
		blackScreen = std::make_shared<GraphicalPrimitiveCanvas>(Rect(Point(0, 0), pos.dimensions()));
		blackScreen->addBox(Point(0, 0), pos.dimensions(), Colors::BLACK);
	}

	onRemoteClientLobbyStateChanged();
}

void CLobbyScreen::sendGeneratorView(const MapGenTab & tab) const
{
	GAME->server().sendGuiAction(LobbyGuiAction::OPEN_GENERATOR, tab.getGenerator().modID, static_cast<int>(tab.currentPage()), tab.stateText());
}

CLobbyScreen::~CLobbyScreen()
{
	// a guest's own generator settings, put aside while the host's were shown
	for(const auto & tab : generatorTabs)
		tab->restoreOwnState();
	// TODO: For now we always destroy whole lobby when leaving bonus selection screen
	if(GAME->server().getState() == EClientState::LOBBY_CAMPAIGN)
		GAME->server().sendClientDisconnecting();
}

bool CLobbyScreen::isMultiplayerNetworkLobby() const
{
	return GAME->server().loadMode == ELoadMode::MULTI && !GAME->server().hotseatMode;
}

bool CLobbyScreen::isMultiplayerHost() const
{
	return isMultiplayerNetworkLobby() && GAME->server().isHost();
}

bool CLobbyScreen::canStartLobbyGame() const
{
	if(GAME->server().isGuest() || GAME->server().mi == nullptr)
		return false;

	if(isMultiplayerHost() && !GAME->server().hasRemoteClientInLobby())
		return false;

	return true;
}

bool CLobbyScreen::isLanOrOnlineMultiplayerHost() const
{
	return buttonChat && isMultiplayerHost() && (GAME->server().serverMode == EServerMode::LOCAL || GAME->server().serverMode == EServerMode::LOBBY_HOST);
}

void CLobbyScreen::updateCompatibilityNotice(size_t requiredHumanPlayers)
{
	const size_t hiddenIncompatibleMaps = tabSel->getHiddenIncompatibleMapsCount();
	if(hiddenIncompatibleMaps && screenType == ESelectionScreen::newGame && GAME->server().loadMode == ELoadMode::MULTI)
	{
		MetaString warningText;
		warningText.appendTextID("vcmi.lobby.system.hidingIncompatibleMaps");
		warningText.replaceNumber(requiredHumanPlayers);
		const std::string warningTextFormatted = warningText.toString();

		if(lastCompatibilityNotice != warningTextFormatted)
		{
			logGlobal->info("%s", warningTextFormatted);
			if(!GAME->server().hotseatMode)
				GAME->server().getGameChat().onNewLobbyMessageReceived("System", warningTextFormatted);
			lastCompatibilityNotice = warningTextFormatted;
		}
	}
	else
	{
		lastCompatibilityNotice.clear();
	}
}

void CLobbyScreen::updateHostLobbyChatState()
{
	if(!isLanOrOnlineMultiplayerHost())
		return;

	buttonChat->setTextOverlay(card->showChat ? LIBRARY->generaltexth->allTexts[531] : LIBRARY->generaltexth->allTexts[532], FONT_SMALL, Colors::WHITE);

}

void CLobbyScreen::updateStartButtonState()
{
	buttonStart->block(!canStartLobbyGame());
}

void CLobbyScreen::onRemoteClientLobbyStateChanged()
{
	if(!isLanOrOnlineMultiplayerHost())
	{
		updateHostLobbyChatState();
		return;
	}

	const bool hasRemoteClient = GAME->server().hasRemoteClientInLobby();

	if(hasRemoteClient)
	{
		waitingForPlayersMessageShown = false;
	}
	else if(!waitingForPlayersMessageShown)
	{
		// Show this message exactly once per "everyone disconnected" event,
		// regardless of how many state refreshes the lobby screen performs.
		GAME->server().getGameChat().onNewLobbyMessageReceived("System", LIBRARY->generaltexth->translate("vcmi.lobby.system.waitingForPlayers"));
		waitingForPlayersMessageShown = true;
	}

	updateHostLobbyChatState();
}

std::vector<std::pair<std::string, bool>> CLobbyScreen::generatorNames() const
{
	std::vector<std::pair<std::string, bool>> names;
	for(const auto & tab : generatorTabs)
		names.emplace_back(tab->getGenerator().name, tab->getGenerator().atBegin);
	return names;
}

void CLobbyScreen::showPreviewPage(EPreviewPage page, size_t mode)
{
	if(page == EPreviewPage::RANDOM_MAP)
	{
		randomMode = std::min(mode, generatorTabs.size());
		showRandomMode(true);
	}
	else
		toggleTab(page == EPreviewPage::ADVANCED_OPTIONS ? std::static_pointer_cast<CIntObject>(tabOpt) : std::static_pointer_cast<CIntObject>(tabTurnOptions));
}

void CLobbyScreen::pressRandomMap()
{
	// the random map window in the mode last used, or closed when it is open, as VCMI's button does
	if(randomWindowShown())
	{
		toggleTab(curTab);
		return;
	}
	showRandomMode(false);
}

void CLobbyScreen::stepRandomMode(int step)
{
	const size_t modes = generatorTabs.size() + 1;
	randomMode = (randomMode + modes + step) % modes;
	Settings mode = persistentStorage.write["dmb"]["randomMapMode"];
	mode->String() = modeGenerator() ? modeGenerator()->getGenerator().modID : std::string();
	showRandomMode(true);
}

std::shared_ptr<MapGenTab> CLobbyScreen::modeGenerator() const
{
	return randomMode > 0 && randomMode <= generatorTabs.size() ? generatorTabs[randomMode - 1] : nullptr;
}

bool CLobbyScreen::randomWindowShown() const
{
	return curTab && (curTab == tabRand || vstd::contains(generatorTabs, std::dynamic_pointer_cast<MapGenTab>(curTab)));
}

void CLobbyScreen::updateModeBar()
{
	if(!modeName)
		return;
	// the arrows are the host's; the mode's name is shown to every player while the random map window is open (K,
	// October 14th: a guest saw an empty box over the host's generator page, and VCMI's own headline in VCMI's mode)
	const bool host = GAME->server().isHost();
	const bool shown = randomWindowShown();
	for(const std::shared_ptr<CIntObject> & part : {std::static_pointer_cast<CIntObject>(modePrevious), std::static_pointer_cast<CIntObject>(modeNext)})
	{
		if(shown && host)
			part->enable();
		else
			part->disable();
	}
	if(shown)
		modeName->enable();
	else
		modeName->disable();
	// the mode on screen. The host's is the tab it has open. A guest's is the host's (GAME->server().hostMode, kept from the last
	// page the host showed, whichever tab the guest has open): the guest's own remembered mode (randomMode) is its own business
	std::shared_ptr<MapGenTab> tab;
	std::string hostModeText;
	if(host)
	{
		const auto openGenerator = std::dynamic_pointer_cast<MapGenTab>(curTab);
		tab = openGenerator && vstd::contains(generatorTabs, openGenerator) ? openGenerator : nullptr;
	}
	else
	{
		for(const auto & candidate : generatorTabs)
			if(candidate->getGenerator().modID == GAME->server().hostMode)
				tab = candidate;
		if(!tab && !GAME->server().hostMode.empty())
			hostModeText = GAME->server().hostMode; // the host's generator is not among this guest's mods: its id is all there is
	}
	modeName->setText(tab ? tab->getGenerator().name : !hostModeText.empty() ? hostModeText : LIBRARY->generaltexth->translate("vcmi.dmb.randomMode.vcmi"));
	// K, September 27th/28th: "omni map gen needs centered in the box at the top, as do the arrows, and
	// the arrows should land just a few mm (maybe 5) from the text on each side, and should scale
	// dynamically with the text of whatever menu name is being displayed." The name is already centered
	// on MODE_NAME_CENTRE (CENTER alignment centers on its own x); only the arrows, fixed before, move
	// to the name's own rendered width so they sit the same close gap from it at any length.
	// moveTo takes screen-absolute coordinates (CIntObject::moveTo's own doc comment), but
	// MODE_NAME_CENTRE/MODE_ARROW_TOP are the local offsets given at construction, inside whatever was on
	// the construction stack then; moveTo'ing straight to those local numbers landed the arrows at the
	// screen's own top-left corner instead (K, September 28th, live testing: "THE ARROWS GOT
	// SIGNIFICANTLY WORSE"). modeName is never moved, so its own pos is still the correct absolute
	// placement from construction; anchor the arrows on that instead of re-deriving the parent offset.
	constexpr int nameArrowGap = 8;
	constexpr int arrowWidth = 16;
	const int halfName = static_cast<int>(modeName->getWidth() + 1) / 2;
	const Point namePos = modeName->pos.topLeft();
	modePrevious->moveTo(namePos + Point(-halfName - nameArrowGap - arrowWidth, MODE_ARROW_TOP - MODE_NAME_MIDDLE));
	modeNext->moveTo(namePos + Point(halfName + nameArrowGap, MODE_ARROW_TOP - MODE_NAME_MIDDLE));
	// VCMI's random map window names itself in the headline where the mode's name goes; the mode's
	// name takes its place while the arrows show
	tabRand->showHeadline(!shown);
}

void CLobbyScreen::showRandomMode(bool modeChanged)
{
	// a guest's random map window is the host's mode, never the mode the guest last used itself
	if(GAME->server().isGuest())
	{
		randomMode = 0;
		for(size_t i = 0; i < generatorTabs.size(); ++i)
			if(generatorTabs[i]->getGenerator().modID == GAME->server().hostMode)
				randomMode = i + 1;
	}
	if(const auto tab = modeGenerator())
	{
		if(curTab != tab)
			toggleTab(tab);
		// a generator that makes the map at Begin is the lobby's random map; one that makes maps to pick
		// leaves the lobby's map as it is until its Generate button makes one
		tab->updateMapInfoByHost();
	}
	else
	{
		if(curTab != tabRand)
			toggleTab(tabRand);
		// on a change of mode even when the lobby's map is already random, as the server may not have
		// answered the last press yet
		const auto & options = GAME->server().si->mapGenOptions;
		if (modeChanged || !getMapInfo() || !getMapInfo()->isRandomMap || (options && !options->getExternalGenerator().empty()))
			tabRand->updateMapInfoByHost();
	}
	updateModeBar();
}

void CLobbyScreen::toggleTab(std::shared_ptr<CIntObject> tab)
{
	if(tab == curTab)
		GAME->server().sendGuiAction(LobbyGuiAction::NO_TAB);
	else if(tab == tabOpt)
		GAME->server().sendGuiAction(LobbyGuiAction::OPEN_OPTIONS);
	else if(tab == tabSel)
		GAME->server().sendGuiAction(LobbyGuiAction::OPEN_SCENARIO_LIST);
	else if(tab == tabRand)
		GAME->server().sendGuiAction(LobbyGuiAction::OPEN_RANDOM_MAP_OPTIONS);
	else if(tab == tabTurnOptions)
		GAME->server().sendGuiAction(LobbyGuiAction::OPEN_TURN_OPTIONS);
	else if(tab == tabExtraOptions)
		GAME->server().sendGuiAction(LobbyGuiAction::OPEN_EXTRA_OPTIONS);
	else if(tab == tabBattleOnlyMode)
		GAME->server().sendGuiAction(LobbyGuiAction::BATTLE_MODE);
	else if(const auto generatorTab = std::dynamic_pointer_cast<MapGenTab>(tab); generatorTab && vstd::contains(generatorTabs, generatorTab))
		sendGeneratorView(*generatorTab);

	if(tab == tabBattleOnlyMode)
	{
		tabBattleOnlyMode->setStartButtonEnabled();
		card->clearSelection();
	}
	else
	{
		updateStartButtonState();
		card->changeSelection();
	}

	CSelectionBase::toggleTab(tab);
	updateModeBar();
}

void CLobbyScreen::start(bool campaign)
{
	if(curTab == tabBattleOnlyMode)
		tabBattleOnlyMode->startBattle();
	else if(campaign)
		startCampaign();
	else
		startScenario(true); // DMB (K, November 7th: "i should still be able to start a game in that state"): no human seat is allowed in a new game or a scenario (a campaign keeps the check)
}

void CLobbyScreen::startCampaign()
{
	if(!GAME->server().mi)
		return;

	try {
		auto ourCampaign = CampaignHandler::getCampaign(GAME->server().mi->fileURI);
		GAME->server().setCampaignState(ourCampaign);
	}
	catch (const std::runtime_error &e)
	{
		// handle possible exception on map loading. For example campaign that contains map in unsupported format
		// for example, wog campaigns or hota campaigns without hota map support mod
		MetaString message;
		message.appendTextID("vcmi.client.errors.invalidMap");
		message.replaceRawString(e.what());

		CInfoWindow::showInfoDialog(message.toString(), {});
	}
}

void CLobbyScreen::startScenario(bool allowOnlyAI)
{
	// the AI plugins the settings choose are asked about where every start goes (CServerHandler::sendStartGame); the map generator first, here
	startScenarioGenerator(allowOnlyAI);
}

void CLobbyScreen::startScenarioGenerator(bool allowOnlyAI)
{
	// DMB (K, October 18th: "we should never lock the user out"): a map generator whose code DMB's mod catalog does not vouch for
	// is a notice with a choice, asked here because the server that runs the generator at Begin has no window. Run it anyway is
	// remembered for that exact code (AddonCode::rememberRunAnyway), and the server then accepts it.
	if(GAME->server().si->mapGenOptions && !GAME->server().si->mapGenOptions->getExternalGenerator().empty())
	{
		for(const auto & found : MapGenerators::active())
		{
			if(found.modID != GAME->server().si->mapGenOptions->getExternalGenerator() || !found.problem.empty() || !found.atBegin)
				continue;
			bool answerable = false;
			const std::string problem = AddonCode::trustProblem(found.modID, found.codeFolder, &answerable);
			if(problem.empty())
				break;
			if(!answerable)
			{
				// its code cannot be read: a plain error, as running it anyway could not work; the lobby stays usable
				logGlobal->error("Map generator %s (mod %s) cannot run: %s", found.name, found.modID, problem);
				MetaString text;
				text.appendTextID("vcmi.dmb.mapGenerator.generate.refused");
				text.replaceRawString(found.name);
				text.replaceRawString(problem);
				CInfoWindow::showInfoDialog(text.toString(), {});
				return;
			}
			logGlobal->warn("Map generator %s (mod %s) is not one the catalog vouches for: %s; asking the player", found.name, found.modID, problem);
			MapGenTab::askRunAnyway(found, problem, [this, allowOnlyAI]()
			{
				startScenarioChecked(allowOnlyAI);
			}, []() {});
			return;
		}
	}
	startScenarioChecked(allowOnlyAI);
}

void CLobbyScreen::startScenarioChecked(bool allowOnlyAI)
{
	if (tabRand && GAME->server().si->mapGenOptions && GAME->server().si->mapGenOptions->getExternalGenerator().empty())
	{
		// Save RMG settings at game start (DMB: VCMI's own; a generator mod's tab keeps its own settings)
		tabRand->saveOptions(*GAME->server().si->mapGenOptions);
	}

	// Save chosen difficulty
	Settings lastDifficulty = settings.write["general"]["lastDifficulty"];
	lastDifficulty->Integer() = getCurrentDifficulty();

	if (GAME->server().validateGameStart(allowOnlyAI))
	{
		// DMB: Begin stays usable while the player is asked about an AI plugin, so the cross leaves the lobby as it was
		// Begin is blocked before the question too (it is one start, however it is answered); the cross unblocks it, the check mark's start keeps it blocked
		buttonStart->block(true);
		GAME->server().aiQuestionDeclined = []()
		{
			for(const auto & lobby : ENGINE->windows().findWindows<CLobbyScreen>())
				lobby->updateStartButtonState();
		};
		if(!GAME->server().sendStartGame(allowOnlyAI))
			updateStartButtonState(); // a refusal with nothing asked (headless, no connection) leaves Begin as it was; with the question open it stays blocked until the answer

	}
}

void CLobbyScreen::toggleMode(bool host)
{
	tabSel->toggleMode();
	if(screenType == ESelectionScreen::campaignList)
	{
		buttonStart->block(!host);
		return;
	}

	auto buttonColor = host ? Colors::WHITE : Colors::ORANGE;
	buttonSelect->setTextOverlay("  " + LIBRARY->generaltexth->allTexts[500], FONT_SMALL, buttonColor);
	buttonOptions->setTextOverlay(LIBRARY->generaltexth->allTexts[501], FONT_SMALL, buttonColor);

	if (buttonBattleMode)
		buttonBattleMode->setTextOverlay(LIBRARY->generaltexth->translate("vcmi.lobby.battleOnlyMode"), FONT_SMALL, buttonColor);

	if (buttonExtraOptions)
		buttonExtraOptions->setTextOverlay(LIBRARY->generaltexth->translate("vcmi.optionsTab.extraOptions.hover"), FONT_SMALL, buttonColor);

	if(buttonRMG)
	{
		buttonRMG->setTextOverlay("  " + LIBRARY->generaltexth->allTexts[740], FONT_SMALL, buttonColor);
		buttonRMG->block(!host);
	}
	updateModeBar();
	buttonSelect->block(!host);
	buttonOptions->block(!host);

	if (buttonBattleMode)
		buttonBattleMode->block(!host);

	if (buttonExtraOptions)
		buttonExtraOptions->block(!host);

	if(GAME->server().mi)
	{
		tabOpt->recreate();
		tabTurnOptions->recreate();
		tabExtraOptions->recreate();
	}

	updateStartButtonState();
}

void CLobbyScreen::toggleChat()
{
	if(!buttonChat)
		return;

	card->toggleChat();
	if(card->showChat)
		buttonChat->setTextOverlay(LIBRARY->generaltexth->allTexts[531], FONT_SMALL, Colors::WHITE);
	else
		buttonChat->setTextOverlay(LIBRARY->generaltexth->allTexts[532], FONT_SMALL, Colors::WHITE);
}

void CLobbyScreen::showHostView()
{
	if(!GAME->server().isGuest())
		return;
	std::shared_ptr<CIntObject> tab;
	std::shared_ptr<MapGenTab> generatorTab;
	// the host's settings of a generator are shown whatever page the host is on now (a guest who joined after the host moved on has them too)
	if(!GAME->server().hostViewState.empty())
		for(const auto & candidate : generatorTabs)
			if(candidate->getGenerator().modID == GAME->server().hostStateGenerator)
				candidate->applyHostState(GAME->server().hostViewState);
	switch(static_cast<LobbyGuiAction::EAction>(GAME->server().hostViewAction))
	{
	case LobbyGuiAction::NONE:
		return;
	case LobbyGuiAction::NO_TAB:
	case LobbyGuiAction::OPEN_SCENARIO_LIST:
		break; // no tab: the lobby's own page
	case LobbyGuiAction::OPEN_OPTIONS:
		tab = tabOpt;
		break;
	case LobbyGuiAction::OPEN_RANDOM_MAP_OPTIONS:
		tab = tabRand;
		break;
	case LobbyGuiAction::OPEN_TURN_OPTIONS:
		tab = tabTurnOptions;
		break;
	case LobbyGuiAction::OPEN_EXTRA_OPTIONS:
		tab = tabExtraOptions;
		break;
	case LobbyGuiAction::BATTLE_MODE:
		tab = tabBattleOnlyMode;
		break;
	case LobbyGuiAction::OPEN_GENERATOR:
		for(const auto & candidate : generatorTabs)
			if(candidate->getGenerator().modID == GAME->server().hostViewGenerator)
				generatorTab = candidate;
		tab = generatorTab; // a guest without that generator's mod has no such tab: it stays on the lobby's own page
		break;
	}
	if(!tab)
	{
		if(curTab)
			toggleTab(curTab); // closes the tab it has open
		return;
	}
	if(curTab != tab)
		toggleTab(tab);
	if(generatorTab && GAME->server().hostViewPage >= 0 && generatorTab->currentPage() != static_cast<size_t>(GAME->server().hostViewPage))
		generatorTab->showPage(static_cast<size_t>(GAME->server().hostViewPage));
}

void CLobbyScreen::updateAfterStateChange()
{
	OBJECT_CONSTRUCTION;
	onRemoteClientLobbyStateChanged();
	const bool shouldFilterByPlayerCount = screenType == ESelectionScreen::newGame && GAME->server().loadMode == ELoadMode::MULTI;
	// DMB (Q1225A, S001): stock counts everybody in the lobby, so two players and a watcher were not shown a map for two. Who gave up the seat to watch needs none
	const size_t requiredHumanPlayers = shouldFilterByPlayerCount ? std::max<size_t>(GAME->server().watching.empty() ? 2 : 1, GAME->server().peopleWhoPlay()) : 0;
	bool refiltered = false;
	if(!compatibilityFilterInitialized || (shouldFilterByPlayerCount && requiredHumanPlayers != lastRequiredHumanPlayers))
	{
		// DMB (K, November 4th: "when people join, and it changes the list of scenarios (even if they aren't currently being viewed), it switches the advanced options screen to a scenario's advanced option's screen"):
		// the first filter chooses the lobby's map as VCMI does (the last one used); a later one, after a player joined or left, only refilters the list and keeps its highlight, it does not send a map.
		// The host's map changes then only when it is a scenario with too few places for the humans now (VCMI's rule: the list's choice replaces it); a random or generated map never does.
		const bool quiet = compatibilityFilterInitialized;
		tabSel->quietSelection = quiet;
		tabSel->rememberCurrentSelection();
		tabSel->filter(-1, requiredHumanPlayers);
		tabSel->restoreLastSelection();
		tabSel->quietSelection = false;
		const auto lobbyMap = GAME->server().mi;
		if(quiet && GAME->server().isHost() && lobbyMap && !lobbyMap->isRandomMap && !tabSel->lobbyMapFits(*lobbyMap))
			GAME->server().setMapInfo(tabSel->getSelectedMapInfo());
		updateCompatibilityNotice(requiredHumanPlayers);
		compatibilityFilterInitialized = true;
		refiltered = true;
		lastRequiredHumanPlayers = requiredHumanPlayers;
	}

	if(!tabBattleOnlyMode)
	{
		tabBattleOnlyMode = std::make_shared<BattleOnlyModeTab>();
		tabBattleOnlyMode->setEnabled(false);

		if(GAME->server().battleMode)
			toggleTab(tabBattleOnlyMode);
	}

	if(GAME->server().isHost() && screenType == ESelectionScreen::newGame)
	{
		bool isMultiplayer = GAME->server().loadMode == ELoadMode::MULTI;
		ExtraOptionsInfo info = SEL->getStartInfo()->extraOptionsInfo;
		info.cheatsAllowed = isMultiplayer ? persistentStorage["startExtraOptions"]["multiPlayer"]["cheatsAllowed"].Bool() : !persistentStorage["startExtraOptions"]["singlePlayer"]["cheatsNotAllowed"].Bool();
		info.unlimitedReplay = persistentStorage["startExtraOptions"][isMultiplayer ? "multiPlayer" : "singlePlayer"]["unlimitedReplay"].Bool();
		info.dwellingsOfferUpgrades = !persistentStorage["startExtraOptions"][isMultiplayer ? "multiPlayer" : "singlePlayer"]["dwellingsVanilla"].Bool(); // DMB (S632)
		const auto & current = GAME->server().si->extraOptionsInfo; // (ExtraOptionsInfo.cpp, with its operator==, is not in lib's CMakeLists)
		if(info.cheatsAllowed != current.cheatsAllowed || info.unlimitedReplay != current.unlimitedReplay || info.dwellingsOfferUpgrades != current.dwellingsOfferUpgrades)
			GAME->server().setExtraOptionsInfo(info);
	}

	if(GAME->server().mi)
	{
		if (tabOpt)
			tabOpt->recreate();
		if (tabTurnOptions)
			tabTurnOptions->recreate();
		if (tabExtraOptions)
			tabExtraOptions->recreate();
	}

	if(curTab != tabBattleOnlyMode)
	{
		updateStartButtonState();
		card->changeSelection();
	}

	if (card->iconDifficulty)
	{
		if (screenType == ESelectionScreen::loadGame)
		{
			// When loading the game, only one button in the difficulty toggle group should be enabled, so here disable all other buttons first, then make selection
			card->iconDifficulty->setSelectedOnly(GAME->server().si->difficulty);
		}
		else
		{
			card->iconDifficulty->setSelected(GAME->server().si->difficulty);
		}
	}
	
	if(curTab && curTab == tabRand && GAME->server().si->mapGenOptions)
		tabRand->setMapGenOptions(GAME->server().si->mapGenOptions);

	// DMB (K, November 4th): a guest's list highlights the host's map when the guest has that file
	if(GAME->server().isGuest() && screenType == ESelectionScreen::newGame && GAME->server().mi)
		tabSel->showHostMap(*GAME->server().mi, refiltered);

	// DMB (K, October 9th): whatever the new state did to the page this screen shows, a guest's screen goes back to the host's page
	showHostView();
}

const StartInfo * CLobbyScreen::getStartInfo()
{
	return GAME->server().si.get();
}

const CMapInfo * CLobbyScreen::getMapInfo()
{
	return GAME->server().mi.get();
}
