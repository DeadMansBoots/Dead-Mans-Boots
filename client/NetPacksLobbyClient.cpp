/*
 * NetPacksLobbyClient.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "../lib/DmbSeatColours.h"

#include "LobbyClientNetPackVisitors.h"
#include "lobby/CSelectionBase.h"
#include "lobby/CLobbyScreen.h"
#include "lobby/CSavingScreen.h"

#include "lobby/OptionsTab.h"
#include "lobby/RandomMapTab.h"
#include "lobby/TurnOptionsTab.h"
#include "lobby/ExtraOptionsTab.h"
#include "lobby/SelectionTab.h"
#include "lobby/CBonusSelection.h"
#include "lobby/BattleOnlyModeTab.h"
#include "adventureMap/AdventureMapInterface.h"
#include "globalLobby/GlobalLobbyServerSetup.h"
#include "globalLobby/GlobalLobbyClient.h"

#include "CMT.h"
#include "CServerHandler.h"
#include "DmbRejoin.h"
#include "GameChatHandler.h"
#include "Client.h"
#include "GameEngine.h"
#include "GameInstance.h"
#include "gui/WindowHandler.h"
#include "widgets/Buttons.h"
#include "widgets/TextControls.h"
#include "media/CMusicHandler.h"
#include "media/IVideoPlayer.h"
#include "windows/GUIClasses.h"
#include "windows/HostControlsWindow.h"
#include "windows/InfoWindows.h"

#include "../lib/CConfigHandler.h"
#include "../lib/DmbRelease.h"
#include "../lib/GameLibrary.h"
#include "../lib/campaign/CampaignState.h"
#include "../lib/modding/ModIncompatibility.h"
#include "../lib/serializer/GameConnection.h"
#include "../lib/texts/CGeneralTextHandler.h"

void ApplyOnLobbyHandlerNetPackVisitor::visitLobbyQuickLoadGame(LobbyQuickLoadGame & pack)
{
	assert(handler.getState() == EClientState::GAMEPLAY);

	handler.restartGameplay();
	handler.sendStartGame();
}

void ApplyOnLobbyHandlerNetPackVisitor::visitLobbyNextCampaignScenario(LobbyNextCampaignScenario & pack)
{
	if(handler.getState() != EClientState::CAMPAIGN_SCENARIO_WON)
		throw std::runtime_error("Received next campaign scenario while not in finished campaign scenario!");

	handler.openNextCampaignScenarioLobby();
}

void ApplyOnLobbyHandlerNetPackVisitor::visitLobbyQuickLoadInfo(LobbyQuickLoadInfo & pack)
{
	if(!pack.error.empty())
		logGlobal->debug("Quick save can not be loaded: %s", pack.error);

	handler.quickSaveAvailable = pack.error.empty();
	if(adventureInt)
		adventureInt->updateActiveState();
}

void ApplyOnLobbyHandlerNetPackVisitor::visitLobbyClientConnected(LobbyClientConnected & pack)
{
	const bool isLocalClient = pack.uuid == handler.logicConnection->uuid;
	result = !isLocalClient;

	// Check if it's LobbyClientConnected for our client
	if(isLocalClient)
	{
		// DMB (S095 row 95.6): a host whose game writes an older format (a Dead Man's Boots from before this one) answers with it; the game cannot be
		// played together, so the player is told in one line and leaves, before anything of the host's lobby is read
		if(pack.version != DMB_JOINING_VERSION)
		{
			logNetwork->warn("The host's game writes another game data format (%d, this game %d): not joined", static_cast<int>(pack.version), static_cast<int>(DMB_JOINING_VERSION));
			const std::string text = std::string("You cannot join this game: the host runs a different version of Dead Man's Boots from yours (") + DMB_RELEASE_TEXT
				+ "). Everyone in a game needs the same version: the host updates in the launcher, then you join again.";
			result = false;
			if(handler.getState() != EClientState::DISCONNECTING)
				handler.sendClientDisconnecting();
			if(ENGINE)
				ENGINE->dispatchMainThread([text]()
				{
					if(auto join = ENGINE->windows().topWindow<CSimpleJoinScreen>())
						ENGINE->windows().popWindow(join);
					CInfoWindow::showInfoDialog(text, {});
				});
			return;
		}
		handler.logicConnection->setSerializationVersion(std::min(pack.version, ESerializationVersion::CURRENT));
		handler.logicConnection->connectionID = pack.clientId;

		// server of an older version does not reject clients of newer versions
		if(pack.version < ESerializationVersion::MINIMAL_LOBBY)
		{
			handler.showServerError(LIBRARY->generaltexth->translate("vcmi.server.errors.incompatibleVersion"));
			handler.sendClientDisconnecting();
			return;
		}

		if(handler.scenarioToStart)
		{
			handler.selectScenario(*handler.scenarioToStart, {}, handler.reloadModsForScenarioToStart);
		}
		else if(!settings["session"]["headless"].Bool())
		{
			if (ENGINE->windows().topWindow<CSimpleJoinScreen>())
				ENGINE->windows().popWindows(1);

			if (!ENGINE->windows().findWindows<GlobalLobbyServerSetup>().empty())
			{
				assert(handler.serverMode == EServerMode::LOBBY_HOST);
				// announce opened game room
				// TODO: find better approach?
				int roomType = settings["lobby"]["roomType"].Integer();
				int roomPlayerLimit = settings["lobby"]["roomPlayerLimit"].Integer();

				if (roomType != 0)
					handler.getGlobalLobby().sendOpenRoom("private", roomPlayerLimit);
				else
					handler.getGlobalLobby().sendOpenRoom("public", roomPlayerLimit);
			}

			handler.openLobbyScreen();
		}
		handler.setState(EClientState::LOBBY);
		if(pack.clientId != pack.hostClientId)
		{
			// DMB (S764M): the host's side compares the mods' files and names those of the same version that are not the same
			ModFilesOfPlayer files;
			files.mods = ModFiles::activeMods();
			handler.sendLobbyPack(files);
		}
	}
}

void ApplyOnLobbyHandlerNetPackVisitor::visitLobbyClientDisconnected(LobbyClientDisconnected &)
{
}

void ApplyOnLobbyHandlerNetPackVisitor::visitLobbyReloadMods(LobbyReloadMods & pack)
{
	result = false;
	handler.reloadLibrary(pack);
}

void ApplyOnLobbyScreenNetPackVisitor::visitLobbyClientConnected(LobbyClientConnected & pack)
{
	if(!lobby || pack.clientId == handler.logicConnection->connectionID)
		return;

	lobby->onRemoteClientLobbyStateChanged();
}

void ApplyOnLobbyScreenNetPackVisitor::visitLobbyClientDisconnected(LobbyClientDisconnected & pack)
{
	if(pack.clientId == handler.logicConnection->connectionID)
	{
		if(!ENGINE) // headless: no windows to close
			return;

		// DMB (S699) asked for the same: the lobby ends here, with whatever lies on it
		if(!ENGINE->windows().findWindows<CLobbyScreen>().empty())
		{
			// pop lobby screen together with all dialogs and loading screen on top of it
			while(!ENGINE->windows().findWindows<CLobbyScreen>().empty())
				ENGINE->windows().popWindows(1);
			return;
		}

		if(auto w = ENGINE->windows().topWindow<CLoadingScreen>())
			ENGINE->windows().popWindow(w);

		// DMB (S757): turned away at the door, the player reads why: the "Connecting..." window goes, the message on it stays. Stock closes the top window, the message
		const auto joining = ENGINE->windows().findWindows<CSimpleJoinScreen>();
		if(!joining.empty())
		{
			for(const auto & window : joining)
				ENGINE->windows().removeWindow(window);
			return;
		}


		if(ENGINE->windows().count() > 0)
			ENGINE->windows().popWindows(1);
		return;
	}

	if(lobby)
		lobby->onRemoteClientLobbyStateChanged();
}

void ApplyOnLobbyScreenNetPackVisitor::visitLobbyChatMessage(LobbyChatMessage & pack)
{
	handler.getGameChat().onNewLobbyMessageReceived(pack.playerName, pack.message.toString(&GAME->translator()));
}

void ApplyOnLobbyScreenNetPackVisitor::visitLobbyGuiAction(LobbyGuiAction & pack)
{
	if(!handler.isGuest())
		return;

	// DMB (K, October 9th): the host's page is remembered, and shown now, and again after every change of the lobby's state (a new map
	// closed the page a guest had open) and when the lobby screen is made after the host said (a guest who joins)
	handler.hostViewAction = pack.action;
	handler.hostViewGenerator = pack.generator;
	handler.hostViewPage = pack.page;
	if(pack.action == LobbyGuiAction::OPEN_GENERATOR)
		handler.hostMode = pack.generator;
	else if(pack.action == LobbyGuiAction::OPEN_RANDOM_MAP_OPTIONS)
		handler.hostMode.clear();
	if(!pack.state.empty())
	{
		handler.hostViewState = pack.state;
		handler.hostStateGenerator = pack.generator;
	}
	if(lobby)
		lobby->showHostView();
}

void ApplyOnLobbyHandlerNetPackVisitor::visitLobbyRestartGame(LobbyRestartGame & pack)
{
	assert(handler.getState() == EClientState::GAMEPLAY);

	handler.restartGameplay();
	handler.sendStartGame();
}

void ApplyOnLobbyHandlerNetPackVisitor::visitLobbyPrepareStartGame(LobbyPrepareStartGame & pack)
{
	handler.logicConnection->enterLobbyConnectionMode();
}

void ApplyOnLobbyHandlerNetPackVisitor::visitLobbyStartGame(LobbyStartGame & pack)
{
	// DMB (S009): a watcher who took a seat is sent the running game again, with the seat; the game on its screen ends first, as for a restart
	if(handler.client)
		handler.restartGameplay();
	handler.setState(EClientState::STARTING);
	// lobby state is not updated on restart or quick load, so StartInfo of client may be from the previous game
	handler.si = pack.initializedStartInfo;
	handler.client = std::make_unique<CClient>();
	handler.startGameplay(pack.initializedGameState);
}

void ApplyOnLobbyScreenNetPackVisitor::visitLobbyStartGame(LobbyStartGame & pack)
{
	if(auto w = ENGINE->windows().topWindow<CLoadingScreen>())
	{
		w->finish();
		w->tick(0);
		w->redraw();
	}
}

void ApplyOnLobbyScreenNetPackVisitor::visitLobbyLoadProgress(LobbyLoadProgress & pack)
{
	// DMB: a player who joined waits in the lobby while the host's server prepares the game, in VCMI;
	// when a map generator says what it is doing, they get the load screen too, to see it
	if(!pack.phase.empty() && !ENGINE->windows().topWindow<CLoadingScreen>())
		ENGINE->windows().createAndPushWindow<CLoadingScreen>();

	if(auto w = ENGINE->windows().topWindow<CLoadingScreen>())
	{
		w->set(pack.progress);
		w->setPhase(pack.phase); // DMB: the map generator's stage, when one is making the map
		w->tick(0);
		w->redraw();
	}
}

void ApplyOnLobbyHandlerNetPackVisitor::visitRejoinOffer(RejoinOffer & pack)
{
	// the lobby screen has nothing to do with it
	result = false;
	CServerHandler * server = &handler;
	const auto answer = [server](bool accept)
	{
		RejoinAnswer reply;
		reply.accept = accept;
		DmbRejoin::returning() = accept;
		server->sendLobbyPack(reply);
	};
	if(!ENGINE)
	{
		answer(true); // no screen to ask on: a headless client takes its seats back
		return;
	}
	if(std::chrono::steady_clock::now() < DmbRejoin::autoAnswerUntil())
	{
		// DMB (automatic reconnect): this client lost its connection and came back by itself, so it takes its seats back without asking
		DmbRejoin::autoAnswerUntil() = std::chrono::steady_clock::time_point();
		answer(true);
		return;
	}
	std::string colours;
	for(const auto & colour : pack.colours)
		colours += (colours.empty() ? "" : ", ") + colour;
	CInfoWindow::showYesNoDialog("You were disconnected from this game. Rejoin as " + colours + "?", {}, [answer]() { answer(true); }, [answer]() { answer(false); });
}

void ApplyOnLobbyHandlerNetPackVisitor::visitLobbyModsCheck(LobbyModsCheck & pack)
{
	handler.onLobbyPreviewResponse(pack);
}

/// DMB: the start of a map given on the command line, with what the test lanes pin for an unattended run
static void startTestGame(CServerHandler & handler)
{
	// Difficulty for an unattended run. The lobby screen is the only thing
	// that normally calls setDifficulty and --testmap skips the lobby, so
	// every headless match used to run at whatever the scenario defaulted
	// to. Pinning it is what lets one AI be matched against another at a
	// chosen tier. The server owns StartInfo and clamps this to 0..4.
	const JsonNode & difficulty = settings["ai"]["testmapDifficulty"];
	if(difficulty.isNumber() && difficulty.Integer() >= 0 && difficulty.Integer() <= 4)
	{
		logGlobal->info("Test map difficulty pinned to %d", int(difficulty.Integer()));
		handler.setDifficulty(int(difficulty.Integer()));
	}

	// DMB (S065, K 11-07: "as long is it started with the same conditions as nullkiller"): every seat's starting bonus pinned for an
	// unattended run, as the difficulty is ("none", "gold", "resource", "artifact"; absent or anything else leaves the stock RANDOM)
	const std::string bonus = settings["ai"]["testmapStartingBonus"].String();
	const std::map<std::string, PlayerStartingBonus> names = {{"none", PlayerStartingBonus::NONE}, {"gold", PlayerStartingBonus::GOLD},
		{"resource", PlayerStartingBonus::RESOURCE}, {"artifact", PlayerStartingBonus::ARTIFACT}};
	const auto pin = names.find(bonus);
	if(pin != names.end() && handler.si)
	{
		for(const auto & seat : handler.si->playerInfos)
			handler.setPlayerOption(LobbyChangePlayerOption::BONUS_ID, static_cast<int32_t>(pin->second), seat.first);
		logGlobal->info("Test map starting bonus pinned to %s for every seat", bonus);
	}

	// the packs above are read by the server before the start below
	const bool headless = settings["session"]["headless"].Bool();
	try
	{
		if(!handler.sendStartGame() && headless) // DMB: refused (an AI plugin the catalog does not vouch for, and no window to ask in): the run ends with a failure
		{
			logGlobal->error("The test map cannot start: see the AI plugin line above. The run ends.");
			std::_Exit(3);
		}
	}
	catch(const std::exception & e)
	{
		// DMB (S764): a map that asks for a mod part that is off looked like a program that stands still
		const auto * mods = dynamic_cast<const ModIncompatibility *>(&e);
		const std::string reason = mods ? mods->getFullErrorMsg() : std::string(e.what());
		logGlobal->error("The test map cannot start: %s.", reason);
		if(headless)
			std::_Exit(3); // this is the network thread: an ordinary exit would wait for itself
		handler.showServerError(reason);
	}
}

void ApplyOnLobbyHandlerNetPackVisitor::visitLobbyUpdateState(LobbyUpdateState & pack)
{
	pack.firstState = handler.hostClientId == GameConnectionID::INVALID;
	const LobbyState before = handler;
	static_cast<LobbyState &>(handler) = pack.state;
	if(!handler.client) // in a game a seat is left for other reasons
		handler.noteWatching(before); // DMB (Q1225A)
	DmbSeatColours::update(handler.si.get()); // DMB (S424): the lobby's rows, flags and seat windows in each seat's picked colour
	// DMB (S170): a watching host whose game is over waits for the other PCs to leave (NetPacksClient's visitPlayerEndsGame); the server says so here when one goes
	if(handler.client && handler.client->watchEndStatistic && !handler.otherClientConnected() && ENGINE)
		ENGINE->dispatchMainThread([](){ GAME->server().endWatchedGame(); });
	if(handler.getState() == EClientState::LOBBY && handler.si->mode == EStartMode::CAMPAIGN && handler.si->campState)
	{
		handler.setState(EClientState::LOBBY_CAMPAIGN);
		handler.campaignToStart.reset();
	}
	// the campaign state the previous texts came from is gone now
	handler.installLobbyTexts();
	if(handler.scenarioToStart && handler.mi)
	{
		// debug test games are played by AI only, so the player of this client leaves its color first
		if(settings["session"]["onlyai"].Bool() && handler.myFirstColor() != PlayerColor::CANNOT_DETERMINE)
		{
			handler.setPlayer(handler.myFirstColor());
			return;
		}

		handler.scenarioToStart.reset();
		startTestGame(handler);
	}
}

void ApplyOnLobbyHandlerNetPackVisitor::visitLobbyUpdateMapInfo(LobbyUpdateMapInfo & pack)
{
	handler.mi = pack.mapInfo;
	// the map info the previous texts came from is gone now
	handler.installLobbyTexts();
}

void ApplyOnLobbyHandlerNetPackVisitor::visitLobbyShowMessage(LobbyShowMessage & pack)
{
	// game started from command line has no lobby screen, so the error that blocks the start can not be resolved
	if(settings["session"]["testmap"].isNull() && settings["session"]["testsave"].isNull())
		return;

	const std::string message = pack.message.toString(&GAME->translator());
	if(ENGINE)
	{
		ENGINE->dispatchMainThread([message](){ handleFatalError(message, false); });
	}
	else
	{
		logGlobal->error("Failed to start game: %s", message);
		GAME->onShutdownRequested(false);
	}
	result = false;
}

void ApplyOnLobbyScreenNetPackVisitor::visitLobbyUpdateState(LobbyUpdateState & pack)
{
	if(!lobby) //stub: ignore message for game mode
	{
		// DMB (S009): the host's page shows who plays and who watches now
		if(handler.client && ENGINE)
			for(const auto & page : ENGINE->windows().findWindows<HostControlsWindow>())
				page->refresh();
		return;
	}

	if(!lobby->bonusSel && handler.si->campState && handler.getState() == EClientState::LOBBY_CAMPAIGN)
	{
		auto bonusSel = std::make_shared<CBonusSelection>();
		lobby->bonusSel = bonusSel;
		if(!handler.si->campState->conqueredScenarios().size() && !handler.si->campState->getCampaign().getIntroVideo().empty() && ENGINE->video().open(handler.si->campState->getCampaign().getIntroVideo(), 1))
		{
			ENGINE->music().stopMusic();
			auto rim = handler.si->campState->getCampaign().getVideoRim().empty() ? ImagePath::builtin("INTRORIM") : handler.si->campState->getCampaign().getVideoRim();
			if(handler.si->campState->getCampaign().getVideoRim() == ImagePath::builtin("NONE"))
				rim = ImagePath();
			ENGINE->windows().createAndPushWindow<VideoWindow>(handler.si->campState->getCampaign().getIntroVideo(), rim, false, 1, [bonusSel](bool skipped){
				if(!GAME->server().si->campState->getCampaign().getMusic().empty())
					ENGINE->music().playMusic(GAME->server().si->campState->getCampaign().getMusic(), true, false);
				ENGINE->windows().pushWindow(bonusSel);
			});
		}
		else
			ENGINE->windows().pushWindow(bonusSel);
	}

	if(lobby->bonusSel)
		lobby->bonusSel->updateAfterStateChange();
	else
		lobby->updateAfterStateChange();

	if(pack.firstState)
		lobby->toggleMode(handler.isHost());

	if(pack.firstState && handler.campaignToStart)
		handler.startCampaign(handler.campaignToStart->fileURI, handler.campaignToStart->campaignSet);
}

void ApplyOnLobbyScreenNetPackVisitor::visitLobbyScenarioList(LobbyScenarioList & pack)
{
	// in-game save screen lists saves too, but it is not a lobby screen
	auto * screen = dynamic_cast<CSelectionBase *>(SEL);
	if(screen && screen->tabSel)
		screen->tabSel->onScenarioListReceived(pack);
}

void ApplyOnLobbyScreenNetPackVisitor::visitLobbyScenarioInfo(LobbyScenarioInfo & pack)
{
	auto * screen = dynamic_cast<CSavingScreen *>(SEL);
	if(screen)
		screen->onScenarioInfoReceived(pack);
}

void ApplyOnLobbyScreenNetPackVisitor::visitLobbyShowMessage(LobbyShowMessage & pack)
{
	if(!lobby) //stub: ignore message for game mode
	{
		// DMB: a player coming back to a running game is told by the server why it cannot yet (its seat is in a battle); the lobby screen is not open then
		if(handler.getState() == EClientState::CONNECTING)
			handler.showServerError(pack.message.toString(&GAME->translator()));
		// DMB (S009): the host and a watcher are told in the running game too (a seat that cannot be given, a watcher who said no)
		else if(handler.getState() == EClientState::GAMEPLAY && ENGINE)
			CInfoWindow::showInfoDialog(pack.message.toString(&GAME->translator()), {});
		return;
	}

	if(handler.campaignToStart)
	{
		// campaign started outside of the list was rejected, and its lobby is hidden
		handler.sendClientDisconnecting();
		lobby->close();
	}
	else
	{
		lobby->buttonStart->block(handler.isGuest()); // DMB (S764M): a guest can get a message too, and "Begin" is the host's
	}
	handler.showServerError(pack.message.toString(&GAME->translator()));
}

void ApplyOnLobbyScreenNetPackVisitor::visitLobbySetBattleOnlyModeStartInfo(LobbySetBattleOnlyModeStartInfo & pack)
{
	if(lobby && lobby->tabBattleOnlyMode)
	{
		lobby->tabBattleOnlyMode->applyStartInfo(pack.startInfo);
		// DMB: applying the battle mode's start info decides Begin by the battle mode's own rules (a hero and a battlefield chosen), which the
		// default info never meets; a guest's first lobby packet therefore blocked the host's Begin of a scenario until something else redrew it.
		// Only the battle mode's own tab decides it.
		if(lobby->curTab != lobby->tabBattleOnlyMode)
			lobby->updateStartButtonState();
	}
}
