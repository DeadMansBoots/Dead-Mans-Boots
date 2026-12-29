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

#include "lobby/OptionsTab.h"
#include "lobby/RandomMapTab.h"
#include "lobby/TurnOptionsTab.h"
#include "lobby/ExtraOptionsTab.h"
#include "lobby/SelectionTab.h"
#include "lobby/CBonusSelection.h"
#include "lobby/BattleOnlyModeTab.h"
#include "globalLobby/GlobalLobbyWindow.h"
#include "globalLobby/GlobalLobbyServerSetup.h"
#include "globalLobby/GlobalLobbyClient.h"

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
#include "../lib/campaign/CampaignState.h"
#include "../lib/serializer/GameConnection.h"
#include "../lib/texts/CGeneralTextHandler.h"

void ApplyOnLobbyHandlerNetPackVisitor::visitLobbyQuickLoadGame(LobbyQuickLoadGame & pack)
{
	assert(handler.getState() == EClientState::GAMEPLAY);

	handler.leaveForNextGame();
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
		if(handler.mapToStart)
		{
			handler.setMapInfo(handler.mapToStart);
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

			while (!ENGINE->windows().findWindows<GlobalLobbyWindow>().empty())
			{
				// if global lobby is open, pop all dialogs on top of it as well as lobby itself
				ENGINE->windows().popWindows(1);
			}

			bool hideScreen = handler.campaignStateToSend && (!handler.campaignStateToSend->campaignSet.empty() || handler.campaignStateToSend->lastScenario());
			ENGINE->windows().createAndPushWindow<CLobbyScreen>(handler.screenType, hideScreen);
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
		if(auto w = ENGINE->windows().topWindow<CLoadingScreen>())
			ENGINE->windows().popWindow(w);

		// DMB (S757): turned away at the door, the player reads why: the "Connecting..." window goes, the message on it stays. Stock closes the top window, the message
		const auto joining = ENGINE->windows().findWindows<CSimpleJoinScreen>();
		if(!joining.empty() && ENGINE->windows().findWindows<CLobbyScreen>().empty())
		{
			for(const auto & window : joining)
				ENGINE->windows().removeWindow(window);
			return;
		}

		// DMB (S699): the lobby ends here, with whatever lies on it. Stock closes the top window only: when the host left while a map was made, that was the
		// message that the map was not made, and the guest stayed in a lobby without a host
		if(!ENGINE->windows().findWindows<CLobbyScreen>().empty())
			while(!ENGINE->windows().topWindow<CLobbyScreen>())
				ENGINE->windows().popWindows(1);

		if(ENGINE->windows().count() > 0)
			ENGINE->windows().popWindows(1);
		return;
	}

	if(lobby)
		lobby->onRemoteClientLobbyStateChanged();
}

void ApplyOnLobbyScreenNetPackVisitor::visitLobbyChatMessage(LobbyChatMessage & pack)
{
	handler.getGameChat().onNewLobbyMessageReceived(pack.playerName, pack.message.toString());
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

	handler.leaveForNextGame();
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
	if(handler.si->mode != EStartMode::LOAD_GAME)
	{
		auto modeBackup = handler.si->mode;
		handler.si = pack.initializedStartInfo;
		handler.si->mode = modeBackup;
	}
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

void ApplyOnLobbyHandlerNetPackVisitor::visitLobbyUpdateState(LobbyUpdateState & pack)
{
	pack.hostChanged = pack.state.hostClientId != handler.hostClientId;
	const LobbyState before = handler;
	static_cast<LobbyState &>(handler) = pack.state;
	if(!handler.client) // in a game a seat is left for other reasons
		handler.noteWatching(before); // DMB (Q1225A)
	DmbSeatColours::update(handler.si.get()); // DMB (S424): the lobby's rows, flags and seat windows in each seat's picked colour
	// DMB (S170): a watching host whose game is over waits for the other PCs to leave (NetPacksClient's visitPlayerEndsGame); the server says so here when one goes
	if(handler.client && handler.client->watchEndStatistic && !handler.otherClientConnected() && ENGINE)
		ENGINE->dispatchMainThread([](){ GAME->server().endWatchedGame(); });
	if(handler.mapToStart && handler.mi)
	{
		handler.startMapAfterConnection(nullptr);
		handler.sendStartGame();
	}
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
		if(!handler.si->campState->conqueredScenarios().size() && !handler.si->campState->getIntroVideo().empty() && ENGINE->video().open(handler.si->campState->getIntroVideo(), 1))
		{
			ENGINE->music().stopMusic();
			auto rim = handler.si->campState->getVideoRim().empty() ? ImagePath::builtin("INTRORIM") : handler.si->campState->getVideoRim();
			if(handler.si->campState->getVideoRim() == ImagePath::builtin("NONE"))
				rim = ImagePath();
			ENGINE->windows().createAndPushWindow<VideoWindow>(handler.si->campState->getIntroVideo(), rim, false, 1, [bonusSel](bool skipped){
				if(!GAME->server().si->campState->getMusic().empty())
					ENGINE->music().playMusic(GAME->server().si->campState->getMusic(), true, false);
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

	if(pack.hostChanged || pack.refreshList)
		lobby->toggleMode(handler.isHost());
}

void ApplyOnLobbyScreenNetPackVisitor::visitLobbyShowMessage(LobbyShowMessage & pack)
{
	if(!lobby) //stub: ignore message for game mode
	{
		// DMB: a player coming back to a running game is told by the server why it cannot yet (its seat is in a battle); the lobby screen is not open then
		if(handler.getState() == EClientState::CONNECTING)
			handler.showServerError(pack.message.toString());
		// DMB (S009): the host and a watcher are told in the running game too (a seat that cannot be given, a watcher who said no)
		// and why a restart or a quick load did not happen
		else if(handler.getState() == EClientState::GAMEPLAY && !handler.client)
		{
			DmbRejoin::askNoMore(); // there is no game left to come back to
			handler.leaveUnstartedGame(pack.message.toString()); // from a host of an earlier version, which ends the running game first
		}
		else if(handler.getState() == EClientState::GAMEPLAY && ENGINE)
		{
			handler.closeLoadingScreenOverGame();
			CInfoWindow::showInfoDialog(pack.message.toString(), {});
		}
		return;
	}

	lobby->buttonStart->block(handler.isGuest()); // DMB (S764M): a guest can get a message too, and "Begin" is the host's
	handler.showServerError(pack.message.toString());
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
