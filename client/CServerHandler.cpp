/*
 * CServerHandler.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "CServerHandler.h"
#include "../lib/DmbIssueReport.h"

#include "CPlayerInterface.h"
#include "Client.h"
#include "GameChatHandler.h"
#include "GameEngine.h"
#include "ClientLibraries.h"
#include "GameInstance.h"
#include "adventureMap/AdventureMapInterface.h"
#include "LobbyClientNetPackVisitors.h"
#include "ServerRunner.h"
#include "Discord.h"

#include "globalLobby/GlobalLobbyClient.h"
#include "globalLobby/GlobalLobbyRoomWindow.h"
#include "globalLobby/GlobalLobbyWindow.h"

#include "gui/WindowHandler.h"

#include "lobby/CSelectionBase.h"
#include "lobby/CLobbyScreen.h"
#include "lobby/CBonusSelection.h"
#include "lobby/MapGenTab.h"

#include "adventureMap/AdventureMapInterface.h"

#include "netlag/NetworkLagCompensator.h"
#include "replay/GameplayReplayer.h"

#include "render/SDL_Extensions.h"

#include "media/CMusicHandler.h"
#include "media/IVideoPlayer.h"

#include "mainmenu/CMainMenu.h"
#include "mainmenu/CPrologEpilogVideo.h"
#include "mainmenu/CHighScoreScreen.h"

#include "windows/InfoWindows.h"
#include "windows/GUIClasses.h"

#include "../lib/CConfigHandler.h"
#include "../lib/GameLibrary.h"
#include "../lib/texts/CGeneralTextHandler.h"
#include "../lib/ConditionalWait.h"
#include "../lib/CThreadHelper.h"
#include "../lib/StartInfo.h"
#include "../lib/TurnTimerInfo.h"
#include "../lib/VCMIDirs.h"
#include "../lib/campaign/CampaignState.h"
#include "../lib/gameState/CGameState.h"
#include "../lib/gameState/HighScore.h"
#include "../lib/CPlayerState.h"
#include "../lib/mapping/CMap.h"
#include "../lib/mapping/CMapInfo.h"
#include "../lib/mapObjects/CGTownInstance.h"
#include "../lib/mapObjects/MiscObjects.h"
#include "../lib/modding/AIPlugins.h"
#include "../lib/callback/CDynLibHandler.h"
#include "../lib/modding/ModIncompatibility.h"
#include "../lib/modding/CModHandler.h"
#include "../lib/modding/ModDescription.h"
#include "../lib/modding/ModVerificationInfo.h"
#include "../lib/constants/IdentifierBase.h"
#include "lobby/CLobbyScreen.h"
#include "../lib/modding/ModSnapshot.h"
#include "../lib/modding/ModManager.h"
#include "../lib/rmg/CMapGenOptions.h"
#include "../lib/serializer/GameConnection.h"
#include "../lib/UnlockGuard.h"

#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <boost/uuid/uuid_generators.hpp>

#include <vcmi/events/EventBus.h>
#include "DmbRejoin.h"


namespace
{
/// An interface lock that is empty when there is no interface.
///
/// Headless runs never construct the graphics engine, so locking its mutex is
/// a null dereference. Every caller here only wants to serialise against the
/// GUI, and with no GUI there is nothing to serialise against.
std::unique_lock<std::mutex> lockInterfaceIfPresent()
{
	if(ENGINE)
		return std::unique_lock<std::mutex>(ENGINE->interfaceMutex);
	return std::unique_lock<std::mutex>();
}
}

CServerHandler::~CServerHandler()
{
	libraryReloadWait.requestTermination();
	if (serverRunner)
		serverRunner->shutdown();
	stopNetwork();

	if (serverRunner)
		serverRunner->wait();
	serverRunner.reset();
	waitForNetworkThread();
}

void CServerHandler::stopNetwork()
{
	networkEnding = true; // DMB (S254): from here on an ended wait ends the network thread too
	networkHandler->stop();
}

void CServerHandler::waitForNetworkThread()
{
	if (threadNetwork.joinable())
	{
		if(threadNetwork.get_id() == std::this_thread::get_id())
			return;

		//ENGINE->interfaceMutex must have been locked by the current thread, otherwise an unlock will cause undefined behavior
		if(ENGINE)
		{
			auto unlockInterface = vstd::makeUnlockGuard(ENGINE->interfaceMutex);
			threadNetwork.join();
		}
		else
		{
			threadNetwork.join();
		}
	}
}

void CServerHandler::endNetwork()
{
	networkEnding = true;
	if (client)
		client->endNetwork();
	stopNetwork();
	// network thread may wait for a library reload that will never finish, since main loop is over
	libraryReloadWait.requestTermination();
	waitForNetworkThread();
}

CServerHandler::CServerHandler()
	: networkHandler(INetworkHandler::createHandler())
	, lobbyClient(std::make_unique<GlobalLobbyClient>())
	, gameChat(std::make_unique<GameChatHandler>())
	, threadNetwork(&CServerHandler::threadRunNetwork, this)
	, state(EClientState::NONE)
	, serverPort(0)
	, screenType(ESelectionScreen::unknown)
	, serverMode(EServerMode::NONE)
	, loadMode(ELoadMode::NONE)
	, hotseatMode(false)
	, battleMode(false)
	, client(nullptr)
{
	uuid = boost::uuids::to_string(boost::uuids::random_generator()());
}

void CServerHandler::onLibraryUnloading()
{
	assert(!client);
	lobbyTextOverlays.clear();
	si = std::make_shared<StartInfo>();
	mi.reset();
	if(lobbyClient)
		lobbyClient->releaseLobbyWindow();
}

void CServerHandler::reloadLibrary(const LobbyReloadMods & pack)
{
	const ModSnapshot snapshot = GAME->libraries().mods().createSnapshot(pack.mods, pack.exact);
	fileToSelectAfterReload = pack.selectedFile;
	libraryReloadWait.setBusy();

	const auto onFinished = [this](bool success)
	{
		if(serverRunner)
			serverRunner->onLibraryReloaded(success);

		// reload has closed all windows
		showMainMenu();

		if(success || (serverRunner && serverRunner->sharesLibrary()))
		{
			// new lobby screen loads its list on the first state, as for a client that has just connected
			hostClientId = GameConnectionID::INVALID;
			openLobbyScreen();
		}
		else
			sendClientDisconnecting(); // server has its new library, so the lobby can not continue with the previous one
		libraryReloadWait.setFree();
	};

	if(!ENGINE)
	{
		GAME->libraries().reloadLibrary(snapshot, onFinished);
		return;
	}

	ENGINE->dispatchMainThread([snapshot, onFinished]()
	{
		GAME->libraries().reloadLibrary(snapshot, onFinished);
	});

	auto unlockInterface = vstd::makeUnlockGuard(ENGINE->interfaceMutex);
	libraryReloadWait.waitWhileBusy();
}

void CServerHandler::openLobbyScreen()
{
	if(!ENGINE || settings["session"]["headless"].Bool())
		return;

	// if global lobby is open, pop all dialogs on top of it as well as lobby itself
	while(!ENGINE->windows().findWindows<GlobalLobbyWindow>().empty())
		ENGINE->windows().popWindows(1);

	ENGINE->windows().createAndPushWindow<CLobbyScreen>(screenType, campaignToStart.has_value());
}

void CServerHandler::threadRunNetwork()
{
	setThreadName("runNetwork");
	logGlobal->info("Starting network thread");
	// DMB (S254, crash of November 15th 17:26): a game quit while this thread waited in it (the "quit to main menu?" box was open when another
	// player's hero moved: heroMoved waits for the box) ends that wait by a TerminationRequestedException at endGameplay. Stock (1.7.5 and develop)
	// then ended this thread, and every later Host or Join in the same session waited forever on its connection ("Connecting...", the player cancelled it, and
	// the quick Host after the cancel was his crash). Only the program's own end (endNetwork, the destructor) ends this thread now; a game's
	// ended wait is left behind and the thread serves the next game
	for(;;)
	{
		try
		{
			networkHandler->run();
			break;
		}
		catch (const TerminationRequestedException &)
		{
			if(networkEnding)
			{
				// VCMI can run SDL methods on network thread, leading to usage of thread-local storage by SDL
				// Such storage needs to be cleaned up manually for threads that were not created by SDL
				CSDL_Ext::cleanupThreadLocalStorage();
				logGlobal->info("Terminating network thread");
				return;
			}
			logGlobal->info("A wait of the game that just ended was ended on the network thread: the thread goes on for the next game (S254)");
			networkHandler->restart();
			// endNetwork may have stopped the context between the check above and restart(): look again, so a stop is never undone
			if(networkEnding)
				break;
		}
	}
	CSDL_Ext::cleanupThreadLocalStorage();
	logGlobal->info("Ending network thread");
}

void CServerHandler::resetStateForLobby(EStartMode mode, ESelectionScreen screen, EServerMode newServerMode, const std::vector<std::string> & playerNames)
{
	hostClientId = GameConnectionID::INVALID;
	// a new lobby has no page or generator settings of a host yet (the last lobby's would be shown in it)
	hostViewAction = 0;
	hostViewGenerator.clear();
	hostViewPage = -1;
	hostViewState.clear();
	hostStateGenerator.clear();
	hostMode.clear();
	watching.clear();
	setState(EClientState::NONE);
	serverMode = newServerMode;
	loadMode = ELoadMode::NONE;
	scenarioToStart.reset();
	campaignToStart.reset();
	// si is replaced below - texts of the previous lobby must not shadow those of the next one
	lobbyTextOverlays.clear();
	hotseatMode = false;
	battleMode = false;
	lobbyPreviewMode = false;
	th = std::make_unique<CStopWatch>();
	closeConnection();
	si = std::make_shared<StartInfo>();
	mi.reset();
	localPlayerNames.clear();
	si->difficulty = 1;
	si->mode = mode;
	screenType = screen;
	localPlayerNames.clear();
	if(!playerNames.empty()) //if have custom set of player names - use it
		localPlayerNames = playerNames;
	else
	{
		std::string playerName = settings["general"]["playerName"].String();
		if(playerName == "Player")
			playerName = LIBRARY->generaltexth->translate("core.genrltxt.434");
		localPlayerNames.push_back(playerName);
	}

	gameChat->resetMatchState();
	lobbyClient->resetMatchState();
}

GameChatHandler & CServerHandler::getGameChat()
{
	return *gameChat;
}

GlobalLobbyClient & CServerHandler::getGlobalLobby()
{
	return *lobbyClient;
}

INetworkHandler & CServerHandler::getNetworkHandler()
{
	return *networkHandler;
}

void CServerHandler::startLocalServerAndConnect(bool connectToLobby)
{
	logNetwork->trace("\tLocal server startup has been requested");
	// DMB (S254, crash of November 15th 17:26: Host, the connection cancelled, then Host again 12 seconds later): a cancelled connection only asks the
	// server to stop (setState); it is waited for when the next connection attempt fires, which a quick new Host can come before. The earlier server is
	// stopped and waited for here, before its runner is replaced
	if(serverRunner)
	{
		logNetwork->info("A local server from an earlier start is still here: it is stopped and waited for before the new one starts (S254)");
		serverRunner->shutdown();
		serverRunner->wait();
		serverRunner.reset();
	}
#ifdef VCMI_MOBILE
	// mobile apps can't spawn separate processes - only thread mode is available
	serverRunner.reset(new ServerThreadRunner());
#else
	if (settings["server"]["useProcess"].Bool())
		serverRunner.reset(new ServerProcessRunner());
	else
		serverRunner.reset(new ServerThreadRunner());
#endif

	auto si = std::make_shared<StartInfo>();

	if (loadMode == ELoadMode::TUTORIAL)
		si->difficulty = static_cast<ui8>(EMapDifficulty::EASY);
	else
		si->difficulty = settings["general"]["lastDifficulty"].Integer();
	// DMB (the lead, October 24th): the turn timer and the simultaneous turns the host set last, as saved the moment they were set (setTurnTimerInfo, setSimturnsInfo)
	{
		const JsonNode & timer = persistentStorage["dmb"]["lobby"]["turnTimer"];
		if(timer.isStruct())
		{
			si->turnTimerInfo.turnTimer = timer["turnTimer"].Integer();
			si->turnTimerInfo.baseTimer = timer["baseTimer"].Integer();
			si->turnTimerInfo.battleTimer = timer["battleTimer"].Integer();
			si->turnTimerInfo.unitTimer = timer["unitTimer"].Integer();
			si->turnTimerInfo.accumulatingTurnTimer = timer["accumulatingTurnTimer"].Bool();
			si->turnTimerInfo.accumulatingUnitTimer = timer["accumulatingUnitTimer"].Bool();
		}
		const JsonNode & simturns = persistentStorage["dmb"]["lobby"]["simturns"];
		if(simturns.isStruct())
		{
			si->simturnsInfo.requiredTurns = simturns["requiredTurns"].Integer();
			si->simturnsInfo.optionalTurns = simturns["optionalTurns"].Integer();
			si->simturnsInfo.allowHumanWithAI = simturns["allowHumanWithAI"].Bool();
			si->simturnsInfo.ignoreAlliedContacts = simturns["ignoreAlliedContacts"].Bool();
		}
	}

	logNetwork->trace("\tStarting local server");
	serverRunner->start(loadMode == ELoadMode::MULTI && !hotseatMode, connectToLobby, si);
	logNetwork->trace("\tConnecting to local server");
	connectToServer(getLocalHostname(), getLocalPort());
	logNetwork->trace("\tWaiting for connection");
}

void CServerHandler::closeWaitingConnection()
{
	if(client || !networkConnection || isServerLocal())
		return;
	logNetwork->info("The connection that waited to be let in is closed");
	networkConnection->close();
	networkConnection.reset();
}

void CServerHandler::connectToServer(const std::string & addr, const ui16 port)
{
	// DMB (S764J): a player who waited for the host's answer, pressed Cancel and joined again had two connections. The host said yes to both, every pack came twice, and
	// the second restart of the same game crashed. Stock answers at once and has no such wait
	closeWaitingConnection();
	setState(EClientState::CONNECTING);
	serverHostname = addr;
	serverPort = port;

	if (!isServerLocal())
	{
		Settings remoteAddress = settings.write["server"]["remoteHostname"];
		remoteAddress->String() = addr;

		Settings remotePort = settings.write["server"]["remotePort"];
		remotePort->Integer() = port;

		networkHandler->connectToRemote(*this, addr, port);
	}
	else
	{
		serverRunner->connect(*networkHandler, *this);
	}
}

void CServerHandler::onConnectionFailed(const std::string & errorMessage)
{
	if(autoRejoin && getState() == EClientState::CONNECTION_CANCELLED)
	{
		autoRejoin = false; // the player pressed Cancel on the connecting window
		return;
	}
	assert(getState() == EClientState::CONNECTING);
	auto interfaceLock = lockInterfaceIfPresent();

	if (isServerLocal())
	{
		// retry - local server might be still starting up
		logNetwork->debug("\nCannot establish connection. %s. Retrying...", errorMessage);
		networkHandler->createTimer(*this, std::chrono::milliseconds(100));
	}
	else if(autoRejoin && std::chrono::steady_clock::now() < autoRejoinDeadline)
	{
		// DMB (automatic reconnect): the host is not reachable yet, try again in 5 seconds
		logNetwork->info("Reconnect: no connection yet (%s), trying again in 5 seconds", errorMessage);
		networkHandler->createTimer(*this, std::chrono::milliseconds(5000));
	}
	else
	{
		// remote server refused connection - show error message
		if(autoRejoin)
		{
			autoRejoin = false;
			DmbRejoin::autoAnswerUntil() = std::chrono::steady_clock::time_point();
			logNetwork->info("Reconnect: no connection within 3 minutes, giving up");
			DmbRejoin::askNoMore();
			ENGINE->windows().popWindows(ENGINE->windows().topWindow<CSimpleJoinScreen>() ? 1 : 0);
		}
		setState(EClientState::NONE);

		if(settings["session"]["headless"].Bool())
		{
			// headless client has no windows and only waits for the network thread, so ending the thread exits the client
			logNetwork->error("Cannot connect to server: %s", errorMessage);
			stopNetwork();
			return;
		}

		CInfoWindow::showInfoDialog(LIBRARY->generaltexth->translate("vcmi.mainMenu.serverConnectionFailed"), {});
	}
}

void CServerHandler::onTimer()
{
	auto interfaceLock = lockInterfaceIfPresent();

	if(autoRejoin)
	{
		// DMB (automatic reconnect): the next attempt to reach the host's server
		if(getState() == EClientState::CONNECTION_CANCELLED)
		{
			autoRejoin = false;
			DmbRejoin::autoAnswerUntil() = std::chrono::steady_clock::time_point();
			return;
		}
		networkHandler->connectToRemote(*this, serverHostname, serverPort);
		return;
	}

	if(getState() == EClientState::CONNECTION_CANCELLED)
	{
		logNetwork->info("Connection aborted by player!");
		serverRunner->wait();
		serverRunner.reset();
		if (ENGINE && ENGINE->windows().topWindow<CSimpleJoinScreen>() != nullptr)
			ENGINE->windows().popWindows(1);
		return;
	}

	assert(isServerLocal());
	serverRunner->connect(*networkHandler, *this);
}

void CServerHandler::onConnectionEstablished(const NetworkConnectionPtr & netConnection)
{
	auto interfaceLock = lockInterfaceIfPresent();

	if(getState() == EClientState::CONNECTION_CANCELLED)
	{
		logNetwork->info("Connection aborted by player!");
		autoRejoin = false;
		netConnection->close();
		waitForServerShutdown();
		return;
	}

	assert(getState() == EClientState::CONNECTING);
	networkConnection = netConnection;

	logNetwork->info("Connection established");
	comingBack = autoRejoin;
	autoRejoin = false; // reached the server: if it refuses the client (the door is shut) that is the end of it, no retrying a refusal

	if (serverMode == EServerMode::LOBBY_GUEST)
	{
		// say hello to lobby to switch connection to proxy mode
		getGlobalLobby().sendProxyConnectionLogin(netConnection);
	}

	auto connection = std::make_shared<GameConnection>(netConnection);
	connection->uuid = uuid;
	connection->enterLobbyConnectionMode();
	setLogicConnection(connection);

	if(lobbyPreviewMode)
	{
		LobbyQueryState lqs;
		sendLobbyPack(lqs);
	}
	else
	{
		sendClientConnecting();
	}
}

void CServerHandler::applyPackOnLobbyScreen(CPackForLobby & pack)
{
	ApplyOnLobbyScreenNetPackVisitor visitor(*this, dynamic_cast<CLobbyScreen *>(SEL));
	pack.visit(visitor);
	if(ENGINE)
		ENGINE->windows().totalRedraw();
}

std::set<PlayerColor> CServerHandler::getHumanColors()
{
	return clientHumanColors(logicConnection->connectionID);
}

PlayerColor CServerHandler::myFirstColor() const
{
	return clientFirstColor(logicConnection->connectionID);
}

bool CServerHandler::isMyColor(PlayerColor color) const
{
	return isClientColor(logicConnection->connectionID, color);
}

PlayerConnectionID CServerHandler::myFirstId() const
{
	return clientFirstId(logicConnection->connectionID);
}

EClientState CServerHandler::getState() const
{
	return state;
}

void CServerHandler::setState(EClientState newState)
{
	if (newState == EClientState::CONNECTION_CANCELLED && serverRunner != nullptr)
		serverRunner->shutdown();

	state = newState;
}

bool CServerHandler::isServerLocal() const
{
	return serverRunner != nullptr;
}

bool CServerHandler::isHost() const
{
	return logicConnection && hostClientId == logicConnection->connectionID;
}

bool CServerHandler::isGuest() const
{
	return !logicConnection || hostClientId != logicConnection->connectionID;
}

bool CServerHandler::hasRemoteClientInLobby() const
{
	for(const auto & playerEntry : playerNames)
	{
		const auto connectionId = playerEntry.second.connection;
		if(connectionId != GameConnectionID::INVALID && connectionId != hostClientId)
			return true;
	}

	return false;
}

const std::string & CServerHandler::getLocalHostname() const
{
	return settings["server"]["localHostname"].String();
}

ui16 CServerHandler::getLocalPort() const
{
	return settings["server"]["localPort"].Integer();
}

const std::string & CServerHandler::getRemoteHostname() const
{
	return settings["server"]["remoteHostname"].String();
}

ui16 CServerHandler::getRemotePort() const
{
	return settings["server"]["remotePort"].Integer();
}

const std::string & CServerHandler::getCurrentHostname() const
{
	return serverHostname;
}

ui16 CServerHandler::getCurrentPort() const
{
	return serverPort;
}

void CServerHandler::sendClientConnecting() const
{
	// DMB: hot join step 1. A client that was given a secret shows it first; a server that has no use for it ignores it
	// DMB (Q1225B): the program was started again since: the proof that was written down, if this is the same host
	if(!DmbRejoin::hasSecretOf(serverHostname, serverPort) && isDirectGuest())
		if(const auto kept = DmbRejoin::keptSeat(); !kept.secret.empty() && kept.address == serverHostname && kept.port == serverPort)
		{
			DmbRejoin::secret() = kept.secret;
			DmbRejoin::givenBy() = {serverHostname, serverPort};
		}
	if(isDirectGuest() && DmbRejoin::hasSecretOf(serverHostname, serverPort)) // through the online lobby every host has the lobby's address
	{
		RejoinProof proof;
		proof.secret = DmbRejoin::secret();
		sendLobbyPack(proof);
	}
	LobbyClientConnected lcc;
	lcc.uuid = uuid;
	lcc.names = localPlayerNames;
	lcc.mode = si->mode;
	sendLobbyPack(lcc);
}

void CServerHandler::sendClientDisconnecting()
{
	// FIXME: This is workaround needed to make sure client not trying to sent anything to non existed server
	if(getState() == EClientState::DISCONNECTING)
	{
		assert(0);
		return;
	}

	setState(EClientState::DISCONNECTING);
	scenarioToStart.reset();
	// DMB (a player's crash, October 24th, Sentry DMB-4): a connection that was lost already (onDisconnected reset it) has nothing to send the goodbye on or to close; a
	// guest whose host went away and who then pressed the lobby's back button crashed here on the throw of a send on a closed connection
	if(networkConnection && logicConnection)
	{
		LobbyClientDisconnected lcd;
		lcd.clientId = logicConnection->connectionID;
		logNetwork->info("Connection has been requested to be closed.");
		if(isServerLocal())
		{
			lcd.shutdownServer = true;
			logNetwork->info("Sent closing signal to the server");
		}
		else
		{
			logNetwork->info("Sent leaving signal to the server");
		}
		sendLobbyPack(lcd);
		networkConnection->close();
	}
	else
		logNetwork->info("Leaving a connection that was already lost");
	networkConnection.reset();
	setLogicConnection(nullptr);
	waitForServerShutdown();
	GAME->libraries().requestReturnToHomeLibrary();
}

void CServerHandler::startCampaign(const std::string & fileURI, const std::string & campaignSet) const
{
	LobbySetCampaign lsc;
	lsc.fileURI = fileURI;
	lsc.campaignSet = campaignSet;
	sendLobbyPack(lsc);
}

void CServerHandler::setCampaignMap(CampaignScenarioID mapId) const
{
	if(getState() == EClientState::GAMEPLAY) // FIXME: UI shouldn't sent commands in first place
		return;

	LobbySetCampaignMap lscm;
	lscm.mapId = mapId;
	sendLobbyPack(lscm);
}

void CServerHandler::setCampaignBonus(int bonusId) const
{
	if(getState() == EClientState::GAMEPLAY) // FIXME: UI shouldn't sent commands in first place
		return;

	LobbySetCampaignBonus lscb;
	lscb.bonusId = bonusId;
	sendLobbyPack(lscb);
}

void CServerHandler::setBattleOnlyModeStartInfo(std::shared_ptr<BattleOnlyModeStartInfo> startInfo) const
{
	LobbySetBattleOnlyModeStartInfo lsbomsui;
	lsbomsui.startInfo = startInfo;
	sendLobbyPack(lsbomsui);
}

void CServerHandler::selectScenario(const ScenarioSelection & selection, std::shared_ptr<CMapGenOptions> mapGenOpts, bool reloadMods) const
{
	LobbySetMap lsm;
	lsm.selection = selection;
	lsm.mapGenOpts = mapGenOpts;
	lsm.reloadMods = reloadMods;
	sendLobbyPack(lsm);
}

void CServerHandler::setPlayer(PlayerColor color) const
{
	LobbySetPlayer lsp;
	lsp.clickedColor = color;
	sendLobbyPack(lsp);
}

void CServerHandler::setPlayerName(PlayerColor color, const std::string & name) const
{
	LobbySetPlayerName lspn;
	lspn.color = color;
	lspn.name = name;
	sendLobbyPack(lspn);
}

void CServerHandler::setPlayerHandicap(PlayerColor color, Handicap handicap) const
{
	LobbySetPlayerHandicap lsph;
	lsph.color = color;
	lsph.handicap = handicap;
	sendLobbyPack(lsph);
}

void CServerHandler::setPlayerAI(PlayerColor color, const std::string & aiAdventure, const std::string & aiBattle, int aiTier, bool aiThoughts) const
{
	LobbySetPlayerAI lspa;
	lspa.color = color;
	lspa.aiAdventure = aiAdventure;
	lspa.aiBattle = aiBattle;
	lspa.aiTier = static_cast<int8_t>(std::clamp(aiTier, -1, 4));
	lspa.aiThoughts = aiThoughts;
	sendLobbyPack(lspa);
}

void CServerHandler::setSeatColor(PlayerColor color, PlayerColor shown) const
{
	LobbySetSeatColor pack;
	pack.color = color;
	pack.shown = shown;
	sendLobbyPack(pack);
}

std::vector<CServerHandler::SeatAIChoice> CServerHandler::seatAIChoices(bool battle, bool withProblems)
{
	std::vector<SeatAIChoice> out;
	// the engine's own, in the launcher's order (launcher/settingsView/csettingsview_moc.cpp), when the library is installed
	const std::vector<std::string> engine = battle ? std::vector<std::string>{"BattleAI", "MMAI", "StupidAI"} : std::vector<std::string>{"Nullkiller2", "Nullkiller"};
	for(const auto & name : engine)
		if(!CDynLibHandler::findAILibrary(name, battle).empty())
			out.push_back({name, false, false, false, {}}); // the engine's own AIs write no thoughts
	for(const auto & plugin : AIPlugins::active())
	{
		if(battle ? !plugin.battle : !plugin.adventure)
			continue;
		if(!plugin.problem.empty() && !plugin.untrusted)
			continue; // it cannot load at all (another DMB version, a missing library): not offered
		if(std::any_of(out.begin(), out.end(), [&](const SeatAIChoice & c) { return c.name == plugin.name; }))
			continue;
		out.push_back({plugin.name, true, plugin.untrusted, plugin.thoughts, {}});
	}
	// S293 D1 (OmniAI Dev, November 17th: a plugin that cannot load "disappears from "AI Settings" with no word"): listed last, with why
	if(withProblems)
		for(const auto & plugin : AIPlugins::active())
			if((battle ? plugin.battle : plugin.adventure) && !plugin.problem.empty() && !plugin.untrusted
				&& std::none_of(out.begin(), out.end(), [&](const SeatAIChoice & c) { return c.name == plugin.name; }))
				out.push_back({plugin.name, true, false, false, plugin.problem});
	return out;
}

std::string CServerHandler::seatAIDefault(bool battle, bool alliedToHuman)
{
	if(battle)
		return settings["ai"][alliedToHuman ? "combatAlliedAI" : "combatEnemyAI"].String();
	return settings["ai"][alliedToHuman ? "adventureAlliedAI" : "adventureEnemyAI"].String();
}

void CServerHandler::setPlayerOption(ui8 what, int32_t value, PlayerColor player) const
{
	LobbyChangePlayerOption lcpo;
	lcpo.what = what;
	lcpo.value = value;
	lcpo.color = player;
	sendLobbyPack(lcpo);
}

void CServerHandler::setDifficulty(int to) const
{
	// DMB (October 24th: the multiplayer difficulty must survive shutdowns, restarts and crashes): the choice is saved the moment it is made, not only when
	// the game starts (stock saves lastDifficulty at Begin); a new lobby opens with it (the server's StartInfo above reads it)
	{
		Settings lastDifficulty = settings.write["general"]["lastDifficulty"];
		lastDifficulty->Integer() = to;
	}
	LobbySetDifficulty lsd;
	lsd.difficulty = to;
	sendLobbyPack(lsd);
}

void CServerHandler::setSimturnsInfo(const SimturnsInfo & info) const
{
	// DMB (the lead, October 24th): saved the moment the host sets it, so a crash or restart keeps it (as the difficulty)
	{
		Settings stored = persistentStorage.write["dmb"]["lobby"]["simturns"];
		stored->Struct()["requiredTurns"].Integer() = info.requiredTurns;
		stored->Struct()["optionalTurns"].Integer() = info.optionalTurns;
		stored->Struct()["allowHumanWithAI"].Bool() = info.allowHumanWithAI;
		stored->Struct()["ignoreAlliedContacts"].Bool() = info.ignoreAlliedContacts;
	}
	LobbySetSimturns pack;
	pack.simturnsInfo = info;
	sendLobbyPack(pack);
}

void CServerHandler::setTurnTimerInfo(const TurnTimerInfo & info) const
{
	// DMB (the lead, October 24th): saved the moment the host sets it, so a crash or restart keeps it (as the difficulty)
	{
		Settings stored = persistentStorage.write["dmb"]["lobby"]["turnTimer"];
		stored->Struct()["turnTimer"].Integer() = info.turnTimer;
		stored->Struct()["baseTimer"].Integer() = info.baseTimer;
		stored->Struct()["battleTimer"].Integer() = info.battleTimer;
		stored->Struct()["unitTimer"].Integer() = info.unitTimer;
		stored->Struct()["accumulatingTurnTimer"].Bool() = info.accumulatingTurnTimer;
		stored->Struct()["accumulatingUnitTimer"].Bool() = info.accumulatingUnitTimer;
	}
	LobbySetTurnTime lstt;
	lstt.turnTimerInfo = info;
	sendLobbyPack(lstt);
}

void CServerHandler::setExtraOptionsInfo(const ExtraOptionsInfo & info) const
{
	LobbySetExtraOptions lseo;
	lseo.extraOptionsInfo = info;
	sendLobbyPack(lseo);
}

void CServerHandler::sendMessage(const std::string & txt) const
{
	std::istringstream readed;
	readed.str(txt);
	std::string command;
	readed >> command;
	if(command == "!forcep")
	{
		std::string connectedId;
		std::string playerColorId;
		readed >> connectedId;
		readed >> playerColorId;
		if(connectedId.length() && playerColorId.length())
		{
			auto connected = static_cast<PlayerConnectionID>(std::stoi(connectedId));
			auto color = PlayerColor(std::stoi(playerColorId));
			if(color.isValidPlayer() && playerNames.find(connected) != playerNames.end())
			{
				LobbyForceSetPlayer lfsp;
				lfsp.targetConnectedPlayer = connected;
				lfsp.targetPlayerColor = color;
				sendLobbyPack(lfsp);
			}
		}
	}
	else
	{
		gameChat->sendMessageLobby(playerNames.find(myFirstId())->second.name, txt);
	}
}

void CServerHandler::sendGuiAction(ui8 action, const std::string & generator, int page, const std::string & state) const
{
	LobbyGuiAction lga;
	lga.action = static_cast<LobbyGuiAction::EAction>(action);
	lga.generator = generator;
	lga.page = page;
	lga.state = state;
	sendLobbyPack(lga);
}

/// The AI plugins the settings or the seats choose whose code DMB's mod catalog does not vouch for (and the player has not chosen to run anyway)
static std::vector<AIPluginInfo> unansweredAIPlugins(const StartInfo * si)
{
	std::set<std::string> chosen = {settings["ai"]["adventureAlliedAI"].String(), settings["ai"]["adventureEnemyAI"].String(), settings["ai"]["combatEnemyAI"].String(),
		settings["ai"]["combatAlliedAI"].String(), settings["ai"]["combatNeutralAI"].String()};
	for(const auto & [colour, choice] : settings["ai"]["playerAIOverrides"].Struct())
		if(choice.isString() && !choice.String().empty())
			chosen.insert(choice.String());
	// DMB (S002): every seat's own choice too, so a seat set to an unvouched plugin is asked about before the start
	if(si)
		for(const auto & [colour, seat] : si->playerInfos)
		{
			if(!seat.aiAdventure.empty())
				chosen.insert(seat.aiAdventure);
			if(!seat.aiBattle.empty())
				chosen.insert(seat.aiBattle);
		}
	std::vector<AIPluginInfo> unanswered;
	for(const auto & plugin : AIPlugins::active())
		if(plugin.untrusted && chosen.count(plugin.name))
			unanswered.push_back(plugin);
	return unanswered;
}

/// One notice each, in turn; the check mark runs it anyway and remembers that exact code, the cross ends the questions and nothing starts
static void askAboutAIPlugins(std::vector<AIPluginInfo> list, size_t index, std::function<void()> proceed, std::function<void()> cancel, std::function<bool()> stillCurrent)
{
	if(!stillCurrent()) // a newer start has been asked for, or the game it was for is gone
		return;
	if(index >= list.size())
	{
		proceed();
		return;
	}
	const AIPluginInfo plugin = list[index];
	logGlobal->warn("AI plugin %s (mod %s) is not one the catalog vouches for: %s; asking the player", plugin.name, plugin.modID, plugin.problem);
	MapGenTab::askRunAnywayFor("vcmi.dmb.aiPlugin.notice", plugin.name, plugin.modID, plugin.path.parent_path(), plugin.problem,
		[list = std::move(list), index, proceed, cancel, stillCurrent]() mutable { askAboutAIPlugins(std::move(list), index + 1, proceed, cancel, stillCurrent); }, cancel);
}

bool CServerHandler::aiPluginsAnswered(const std::function<void()> & then) const
{
	if(aiAnsweredNow) // the continuation of the check mark: the player has just answered, and a remembered answer that could not be written must not ask again for ever
		return true;
	if(!isHost())
		return true;
	if(!logicConnection) // no game or lobby to start: nothing is asked and nothing starts
	{
		logGlobal->warn("An AI plugin question was asked with no lobby or game connected; dropped");
		return false;
	}
	std::vector<AIPluginInfo> unanswered = unansweredAIPlugins(si.get());
	if(unanswered.empty())
		return true;
	if(!ENGINE || settings["session"]["headless"].Bool())
	{
		for(const auto & plugin : unanswered)
			logGlobal->error("AI plugin %s (mod %s) is not one DMB's mod catalog vouches for (%s), and there is no window to ask in: the game does not start",
				plugin.name, plugin.modID, plugin.problem);
		return false;
	}
	// a start can come from the network thread (a quick load, a map given on the command line): the notices are shown on the main thread
	// the newest chain only: a second Begin or a start from the network thread supersedes the one before, which drops its start (no two starts), and a chain for a connection that has gone is dropped
	const uint64_t chain = ++aiQuestionChain;
	const std::weak_ptr<GameConnection> connection = logicConnection;
	auto stillCurrent = [this, chain, connection]() { return chain == aiQuestionChain && !connection.expired() && connection.lock() == logicConnection; };
	auto proceed = [this, then, stillCurrent]()
	{
		if(!stillCurrent())
			return;
		aiAnsweredNow = true;
		then();
		aiAnsweredNow = false;
	};
	auto cancel = [this, stillCurrent]()
	{
		if(stillCurrent() && aiQuestionDeclined)
		{
			DmbIssueReport::send("ai-plugin-declined", "The player declined to run an AI plugin the mod catalog does not vouch for; the start was cancelled");
			aiQuestionDeclined();
		}
	};
	ENGINE->dispatchMainThread([unanswered, proceed, cancel, stillCurrent]() { askAboutAIPlugins(unanswered, 0, proceed, cancel, stillCurrent); });
	return false;
}

void CServerHandler::sendRestartGame() const
{
	// DMB: asked before the game ends, so the cross leaves the game being played; the restart's own start then finds the answer (sendStartGame)
	if(!aiPluginsAnswered([this]() { sendRestartGame(); }))
		return;

	// DMB: one ENGINE check around VCMI's if/else. An if(ENGINE) in front of each branch bound the
	// else to the inner if, so a game without a campaign background got no loading screen.
	if(ENGINE)
	{
		if(si->campState && !si->campState->getCampaign().getLoadingBackground().empty())
			ENGINE->windows().createAndPushWindow<CLoadingScreen>(si->campState->getCampaign().getLoadingBackground());
		else
			ENGINE->windows().createAndPushWindow<CLoadingScreen>();
	}

	LobbyRestartGame endGame;
	sendLobbyPack(endGame);
}

bool CServerHandler::validateGameStart(bool allowOnlyAI) const
{
	try
	{
		verifyStateBeforeStart(allowOnlyAI ? true : settings["session"]["onlyai"].Bool());
	}
	catch(ModIncompatibility & e)
	{
		logGlobal->warn("Incompatibility exception during start scenario: %s", e.what());

		showServerError(e.getFullErrorMsg());
		return false;
	}
	catch(std::exception & e)
	{
		logGlobal->error("Exception during startScenario: %s", e.what());
		MetaString message;
		message.appendTextID("vcmi.lobby.system.unableStartMap");
		message.appendRawString("\n");
		message.appendTextID("vcmi.lobby.system.reason");
		message.replaceRawString(e.what());
		showServerError(message.toString(&GAME->translator()));
		return false;
	}

	return true;
}

bool CServerHandler::sendStartGame(bool allowOnlyAI, bool verify) const
{
	if(verify)
		verifyStateBeforeStart(allowOnlyAI ? true : settings["session"]["onlyai"].Bool());

	// DMB: every start the server takes passes here (the lobby's Begin, a campaign's scenario, a restart, a quick load, a map given on the command line),
	// so an AI plugin DMB's mod catalog does not vouch for is asked about here, and the start follows the check mark (checked again, as the lobby can change meanwhile)
	if(!aiPluginsAnswered([this, allowOnlyAI, verify]()
		{
			if(!verify || validateGameStart(allowOnlyAI))
				sendStartGame(allowOnlyAI, false);
		}))
		return false;

	// sent first, so that the server prepares the game while loading screen is constructed
	LobbyPrepareStartGame lpsg;
	sendLobbyPack(lpsg);

	LobbyStartGame lsg;
	sendLobbyPack(lsg);

	if(!settings["session"]["headless"].Bool() && ENGINE) // DMB: one ENGINE check, see sendRestartGame
	{
		if(si->campState && !si->campState->getCampaign().getLoadingBackground().empty())
			ENGINE->windows().createAndPushWindow<CLoadingScreen>(si->campState->getCampaign().getLoadingBackground());
		else
			ENGINE->windows().createAndPushWindow<CLoadingScreen>();
	}
	return true;
}

std::string CServerHandler::takeFileToSelectAfterReload()
{
	return std::exchange(fileToSelectAfterReload, {});
}

void CServerHandler::startScenarioAfterConnection(const ScenarioSelection & selection, bool reloadMods)
{
	scenarioToStart = selection;
	reloadModsForScenarioToStart = reloadMods;
}

void CServerHandler::installLobbyTexts()
{
	lobbyTextOverlays.clear();

	if(mi && mi->mapHeader)
		lobbyTextOverlays.emplace_back(mi->mapHeader->texts);
	if(mi && mi->campaign)
		lobbyTextOverlays.emplace_back(mi->campaign->getTexts());
	if(si && si->campState)
		lobbyTextOverlays.emplace_back(si->campState->getCampaign().getTexts());
}

void CServerHandler::startGameplay(std::shared_ptr<CGameState> gameState)
{
	if(GAME->mainmenu())
		GAME->mainmenu()->disable();

	// map and campaign texts are inert data - the client is what makes them resolvable.
	// Campaign overlays of earlier scenarios stay installed, so heroes transferred from
	// them keep their names in later scenarios
	gameplayTextOverlays.emplace_back(gameState->getMap().texts);
	if(si->campState)
	{
		gameplayTextOverlays.emplace_back(si->campState->getCampaign().getTexts());
		for(const auto & scenarioTexts : si->campState->getScenarioTexts())
			gameplayTextOverlays.emplace_back(scenarioTexts.second);
	}

	gameplayReplayer = std::make_unique<GameplayReplayer>();

	if (isGuest())
		networkLagCompensator = std::make_unique<NetworkLagCompensator>(getNetworkHandler(), gameState);

	switch(si->mode)
	{
	case EStartMode::NEW_GAME:
		client->newGame(gameState);
		break;
	case EStartMode::CAMPAIGN:
		client->newGame(gameState);
		break;
	case EStartMode::LOAD_GAME:
		client->loadGame(gameState);
		break;
	default:
		throw std::runtime_error("Invalid mode");
	}

	if(ENGINE)
		ENGINE->discord().setPlayingStatus(si, &gameState->getMap(), howManyPlayerInterfaces());

	// After everything initialized we can accept CPackToClient netpacks
	setState(EClientState::GAMEPLAY);

	// DMB: a client with no seat that the host let into a running game has no turn start coming for it until the next day, and the map window
	// opens at a turn start (CPlayerInterface::playerStartsTurn), so it stayed on the lobby: show the map now
	// the same for a player who came back to a running game (a rejoin, by hand or by itself): its seat may have no turn start coming either (the lobby screen stayed over the game)
	comingBack = false;
	const bool cameBack = DmbRejoin::returning();
	DmbRejoin::returning() = false;
	if(ENGINE && (settings["session"]["spectate"].Bool() || cameBack) && adventureInt && ENGINE->windows().findWindows<AdventureMapInterface>().empty())
	{
		ENGINE->windows().clear();
		ENGINE->windows().pushWindow(adventureInt);
		client->showAIReplaced(); // DMB (S323)
		if(cameBack && GAME->interface())
			adventureInt->onPlayerCameBack(GAME->interface()->playerID);
	}

	// lobby packs are not sent while starting
	quickSaveAvailable = false;
	if(isHost())
	{
		LobbyRequestQuickLoadInfo request;
		sendLobbyPack(request);
	}
}

void CServerHandler::showHighScoresAndEndGameplay(PlayerColor player, bool victory, const StatisticDataSet & statistic)
{
	if(victory && client->gameState().getStartInfo()->campState)
	{
		startCampaignScenario(client->gameState().getStartInfo()->campState, statistic);
	}
	else
	{
		HighScoreCalculation scenarioHighScores;
		scenarioHighScores.parameters.push_back(HighScore::prepareHighScores(&client->gameState(), player, victory));
		scenarioHighScores.isCampaign = false;

		endGameplay();
		GAME->mainmenu()->menu->switchToTab("main");
		if(!ENGINE->isDemoData())
			ENGINE->windows().createAndPushWindow<CHighScoreInputScreen>(victory, scenarioHighScores, statistic);
	}
}

void CServerHandler::leaveIfGameEnded(uint32_t before) const
{
	if(gamesEnded != before)
	{
		logNetwork->info("A wait woke after its game was ended: the rest of that game's work on this thread is dropped (S254)");
		throw TerminationRequestedException();
	}
}

void CServerHandler::stopGameplay()
{
	// DMB (S254): counted first, while this thread has the interface lock: a thread whose wait ended before the termination below (the "quit to
	// main menu?" box's own Yes frees the dialog wait) gets the lock only after this game is deleted, and must see it ended (leaveIfGameEnded)
	++gamesEnded;

	// a running replay holds the live session hostage - it has to be gone before anything is torn down.
	// Every caller of this method owns the interface mutex, which the replay thread needs to finish.
	if(gameplayReplayer)
	{
		gameplayReplayer->requestStop();

		if(ENGINE)
		{
			auto unlockInterface = vstd::makeUnlockGuard(ENGINE->interfaceMutex);
			gameplayReplayer->waitForFinish();
		}
		else
		{
			gameplayReplayer->waitForFinish();
		}

		gameplayReplayer.reset();
	}

	// nothing renders this map's texts any more, and the next game must not see them
	gameplayTextOverlays.clear();

	client->endNetwork();
	client->finishGameplay();
}

void CServerHandler::destroyGameplay()
{
	client->endGame();
	client.reset();
}

void CServerHandler::showMainMenu()
{
	if (GAME->mainmenu())
	{
		GAME->mainmenu()->enable();
		GAME->mainmenu()->playMusic();
		GAME->mainmenu()->makeActiveInterface();
	}

	if(ENGINE)
		ENGINE->discord().setStatus("", "", {0, 0});
}

std::string CServerHandler::leaveQuestion(const std::string & question) const
{
	if(client && client->watchingAfterDefeat && client->humanPlaysElsewhere())
		return question + "\n\n" + LIBRARY->generaltexth->translate("vcmi.dmb.leave.endsGameForOthers");
	return question;
}

bool CServerHandler::otherClientConnected() const
{
	if(!logicConnection)
		return false;
	for(const auto & entry : playerNames)
		if(entry.second.connection != logicConnection->connectionID)
			return true;
	return false;
}

void CServerHandler::endWatchedGame()
{
	if(!client || !client->watchingAfterDefeat || !client->watchEndStatistic || getState() != EClientState::GAMEPLAY)
		return;
	const PlayerColor defeated = *client->watchingAfterDefeat;
	const StatisticDataSet statistic = *client->watchEndStatistic;
	logNetwork->info("DMB (S170): the watched game is over and no other PC is connected: the watching host's game ends");
	if(ENGINE && adventureInt)
	{
		ENGINE->windows().popWindows(ENGINE->windows().count());
		adventureInt.reset();
	}
	showHighScoresAndEndGameplay(defeated, false, statistic);
}

void CServerHandler::endGameplay()
{
	if(!endedByLostConnection)
		DmbRejoin::askNoMore();

	stopGameplay();

	// Game is ending
	// Tell the network thread to reach a stable state
	sendClientDisconnecting();
	logNetwork->info("Closed connection.");

	destroyGameplay();
	showMainMenu();
}

void CServerHandler::endCampaignScenario()
{
	// the connection stays open for the lobby of the next scenario
	setState(EClientState::CAMPAIGN_SCENARIO_WON);
	stopGameplay();
	destroyGameplay();
	showMainMenu();
}

bool CServerHandler::hasQuickSave() const
{
	return quickSaveAvailable;
}

void CServerHandler::onQuickSaveWritten()
{
	quickSaveAvailable = true;
	if(adventureInt)
		adventureInt->updateActiveState();
}

void CServerHandler::quickLoadGame() const
{
	// DMB: asked before the game ends, as for a restart (sendRestartGame), so the cross leaves the game being played
	if(!aiPluginsAnswered([this]() { quickLoadGame(); }))
		return;

	LobbyQuickLoadGame pack;
	sendLobbyPack(pack);
}

void CServerHandler::restartGameplay()
{
	// Before the windows are destroyed, so that they do not send actions for the game being discarded
	setState(EClientState::LOBBY);
	stopGameplay();
	destroyGameplay();

	logicConnection->enterLobbyConnectionMode();
}

void CServerHandler::sendNextCampaignScenario() const
{
	LobbyNextCampaignScenario pack;
	sendLobbyPack(pack);
}

void CServerHandler::openNextCampaignScenarioLobby()
{
	logicConnection->enterLobbyConnectionMode();

	// the lobby of the next scenario is set up as for a client that has just connected
	hostClientId = GameConnectionID::INVALID;
	si = std::make_shared<StartInfo>();
	mi.reset();
	lobbyTextOverlays.clear();
	setState(EClientState::LOBBY);

	if(!settings["session"]["headless"].Bool())
		ENGINE->windows().createAndPushWindow<CLobbyScreen>(ESelectionScreen::campaignList, true);
}

void CServerHandler::startCampaignScenario(std::shared_ptr<CampaignState> ourCampaign, const StatisticDataSet & statistic)
{
	auto campaignScoreCalculator = std::make_shared<HighScoreCalculation>();
	campaignScoreCalculator->isCampaign = true;
	campaignScoreCalculator->parameters = ourCampaign->highscoreParameters;
	for(auto & param : campaignScoreCalculator->parameters)
		param.campaignName = ourCampaign->getCampaign().getNameTranslated(&GAME->translator());

	if(ourCampaign->isCampaignFinished())
		endGameplay();
	else
		endCampaignScenario();

	// the game just took its campaign texts down with it, but the epilogue still has to render
	// them - this keeps them up until the transition hands over to the next lobby
	auto campaignTexts = std::make_shared<TranslatorOverlay>(ourCampaign->getCampaign().getTexts());

	auto & epilogue = ourCampaign->getCampaign().scenario(*ourCampaign->lastScenario()).epilog;
	auto finisher = [ourCampaign, campaignScoreCalculator, statistic, campaignTexts]()
	{
		if(ourCampaign->campaignSet != "" && ourCampaign->isCampaignFinished())
		{
			Settings entry = persistentStorage.write["completedCampaigns"][ourCampaign->getCampaign().getFilename()];
			entry->Bool() = true;
		}

		if(!ourCampaign->isCampaignFinished())
		{
			// otherwise connection was lost during the epilogue, and the error is already shown
			if(GAME->server().getState() == EClientState::CAMPAIGN_SCENARIO_WON)
				GAME->server().sendNextCampaignScenario();
		}
		else
		{
			GAME->mainmenu()->openCampaignScreen(ourCampaign->campaignSet);
			if(!ourCampaign->getCampaign().getOutroVideo().empty() && ENGINE->video().open(ourCampaign->getCampaign().getOutroVideo(), 1))
			{
				ENGINE->music().stopMusic();
				auto rim = ourCampaign->getCampaign().getVideoRim().empty() ? ImagePath::builtin("INTRORIM") : ourCampaign->getCampaign().getVideoRim();
				if(ourCampaign->getCampaign().getVideoRim() == ImagePath::builtin("NONE"))
					rim = ImagePath();
				ENGINE->windows().createAndPushWindow<VideoWindow>(ourCampaign->getCampaign().getOutroVideo(), rim, false, 1, [campaignScoreCalculator, statistic](bool skipped){
					ENGINE->windows().createAndPushWindow<CHighScoreInputScreen>(true, *campaignScoreCalculator, statistic);
				});
			}
			else
				ENGINE->windows().createAndPushWindow<CHighScoreInputScreen>(true, *campaignScoreCalculator, statistic);
		}
	};

	if(epilogue.hasPrologEpilog)
	{
		ENGINE->windows().createAndPushWindow<CPrologEpilogVideo>(epilogue, finisher);
	}
	else
	{
		finisher();
	}
}

void CServerHandler::showServerError(const std::string & txt) const
{
	if(ENGINE)
		if(auto w = ENGINE->windows().topWindow<CLoadingScreen>())
			ENGINE->windows().popWindow(w);
	
	CInfoWindow::showInfoDialog(txt, {});
}

int CServerHandler::howManyPlayerInterfaces()
{
	int playerInts = 0;
	for(auto pint : client->playerint)
	{
		if(dynamic_cast<CPlayerInterface *>(pint.second.get()))
			playerInts++;
	}

	return playerInts;
}

ELoadMode CServerHandler::getLoadMode()
{
	if(loadMode != ELoadMode::TUTORIAL && getState() == EClientState::GAMEPLAY)
	{
		if(si->campState)
			return ELoadMode::CAMPAIGN;
		for(auto pn : playerNames)
		{
			if(pn.second.connection != logicConnection->connectionID)
				return ELoadMode::MULTI;
		}
		if(howManyPlayerInterfaces() > 1)  //this condition will work for hotseat mode OR multiplayer with allowed more than 1 color per player to control
			return ELoadMode::MULTI;

		return ELoadMode::SINGLE;
	}
	return loadMode;
}

void CServerHandler::debugStartTest(std::string filename, bool save)
{
	logGlobal->info("Starting debug test with file: %s", filename);
	ScenarioSelection selection;
	selection.fileURI = filename;
	if(save)
	{
		resetStateForLobby(EStartMode::LOAD_GAME, ESelectionScreen::loadGame, EServerMode::LOCAL, {});
		selection.type = ScenarioSelection::EType::SAVE;
	}
	else
	{
		resetStateForLobby(EStartMode::NEW_GAME, ESelectionScreen::newGame, EServerMode::LOCAL, {});
		selection.type = ScenarioSelection::EType::MAP;
	}
	startScenarioAfterConnection(selection, true);

	if(settings["session"]["donotstartserver"].Bool())
		connectToServer(getLocalHostname(), getLocalPort());
	else
		startLocalServerAndConnect(false);
}

class ServerHandlerCPackVisitor : public ::ICPackVisitor
{
private:
	CServerHandler & handler;

public:
	ServerHandlerCPackVisitor(CServerHandler & handler)
			:handler(handler)
	{
	}

	bool callTyped() override { return false; }

	void visitForLobby(CPackForLobby & lobbyPack) override
	{
		handler.visitForLobby(lobbyPack);
	}

	void visitForClient(CPackForClient & clientPack) override
	{
		handler.visitForClient(clientPack);
	}
};

void CServerHandler::onPacketReceived(const std::shared_ptr<INetworkConnection> & connection, const std::vector<std::byte> & message)
{
	auto interfaceLock = lockInterfaceIfPresent();

	if(connection != networkConnection)
		return; // DMB (S764J): what was still on its way on a connection this client has left (as in onDisconnected)

	if(getState() == EClientState::DISCONNECTING)
		return;

	if(client) // in a game: as before
	{
		auto pack = logicConnection->retrievePack(message);
		ServerHandlerCPackVisitor visitor(*this);
		pack->visit(visitor);
		return;
	}

	// DMB (S084, a player's crash, November 7th, Sentry DMB-5 to DMB-7): the host's lobby state names content (a hero of a mod) that this PC's mods may not have. The identifier that
	// could not be resolved threw on this network thread, nothing caught it, and the program ended with abort() while the guest was still joining. Now each such name is
	// collected while the pack is read, and the player is told which mods and the lobby is left. Only READING the pack is guarded: what the pack does when it is applied
	// (a game start that fails, for one) ends as it always did
	std::unique_ptr<CPack> pack;
	std::vector<std::string> unknownContent;
	std::string failure;
	{
		UnresolvedIdentifiers unresolved;
		try
		{
			pack = logicConnection->retrievePack(message);
		}
		catch(const TerminationRequestedException &)
		{
			throw;
		}
		catch(const InterruptionRequestedException &)
		{
			throw;
		}
		catch(const std::exception & e)
		{
			failure = e.what();
		}
		unknownContent = unresolved.list();
	}
	if(!pack || !unknownContent.empty())
	{
		// the mods the host's map declares, with their versions, when the map info that was just read carries them (or the one that came before it)
		ModCompatibilityInfo hostMods;
		std::shared_ptr<CMapInfo> hostMap = mi;
		if(pack)
			if(const auto * update = dynamic_cast<const LobbyUpdateMapInfo *>(pack.get()))
				hostMap = update->mapInfo;
		if(hostMap && hostMap->mapHeader)
			hostMods = hostMap->mapHeader->mods;
		refuseUnreadablePack(failure, unknownContent, hostMods);
		return;
	}

	ServerHandlerCPackVisitor visitor(*this);
	pack->visit(visitor);
}

void CServerHandler::refuseUnreadablePack(const std::string & failure, const std::vector<std::string> & unknownContent, const ModCompatibilityInfo & hostMods)
{
	logNetwork->error("The host's lobby state could not be read here: %s (%d unknown name(s))", failure.empty() ? "content this PC does not have" : failure, unknownContent.size());
	for(const auto & name : unknownContent)
		logNetwork->error("  unknown content: %s", name);

	std::string text;
	if(unknownContent.empty())
	{
		// no unknown content: whatever this was, it is not a difference in mods
		text = "Your game could not open the host's game. The problem has been reported.";
	}
	else
	{
		// the mods the host's game uses and this PC does not have as the host has them: from the mods the host's map declares (with the host's version), and from the mod each unknown
		// name belongs to (the text before its colon names the mod; a submod's id starts with its mod's id and a dot)
		const auto rootOf = [](const std::string & id) { return boost::algorithm::to_lower_copy(id.substr(0, id.find('.'))); };
		std::vector<std::string> roots;
		const auto addRoot = [&roots](const std::string & root)
		{
			if(!root.empty() && !vstd::contains(roots, root))
				roots.push_back(root);
		};
		if(!hostMods.empty())
		{
			const auto status = ModVerificationInfo::verifyListAgainstLocalMods(hostMods);
			for(const auto & [id, state] : status)
				if(state == ModVerificationStatus::NOT_INSTALLED || state == ModVerificationStatus::DISABLED || state == ModVerificationStatus::VERSION_MISMATCH)
					addRoot(rootOf(id));
		}
		for(const auto & name : unknownContent)
		{
			const size_t colon = name.find(':');
			if(colon != std::string::npos && colon > 0)
				addRoot(rootOf(name.substr(0, colon)));
		}

		const auto installed = LIBRARY->modh->getInstalledMods();
		const auto & active = LIBRARY->modh->getActiveMods();
		const std::string engine = CModVersion::GameVersion().toString();
		std::string lines;
		for(const auto & root : roots)
		{
			const auto host = hostMods.find(root);
			std::string name = root;
			std::replace(name.begin(), name.end(), '-', ' ');
			std::replace(name.begin(), name.end(), '_', ' ');
			if(host != hostMods.end() && !host->second.name.empty())
				name = host->second.name;
			std::string line;
			if(!vstd::contains(installed, root))
				line = name + ": this PC does not have it.";
			else
			{
				const auto & info = LIBRARY->modh->getModInfo(root);
				if(!info.getName().empty())
					name = info.getName();
				line = name + ": this PC has version " + info.getVersion().toString();
				if(!info.isCompatible())
				{
					const std::string needs = info.getLocalValue("compatibility")["min"].isString() ? info.getLocalValue("compatibility")["min"].String() : std::string();
					const CModVersion low = CModVersion::fromString(needs);
					if(!low.isNull() && !CModVersion::GameVersion().compatible(low, true, true))
						line += ", which needs game version " + needs + " or newer (this Dead Man's Boots runs on " + engine + "), so it is switched off";
					else
						line += ", which was made for another game version than this Dead Man's Boots runs on (" + engine + "), so it is switched off";
				}
				else if(!vstd::contains(active, root))
					line += ", which is installed but switched off";
				line += ".";
			}
			if(host != hostMods.end() && !host->second.version.isNull())
				line += " The host has version " + host->second.version.toString() + ".";
			lines += (lines.empty() ? "" : "\n") + line;
		}
		text = "You cannot join this game: the host's game uses content that this PC does not have.\n\n";
		if(!lines.empty())
			text += lines + "\n\nInstall the same version of " + (roots.size() == 1 ? "it" : "each") + " as the host (the host can read theirs in the launcher's Mods list), then join again.";
		else
			text += "Your mods are probably not the same as the host's. Open Mods in the launcher, make them the same as the host's, and join again.";
	}

	DmbIssueReport::send("host-content-unknown", "A guest could not read the host's lobby state (" + (failure.empty() ? std::string("content this PC does not have") : failure) + ", " + std::to_string(unknownContent.size()) + " unknown name(s), e.g. "
		+ (unknownContent.empty() ? std::string("none") : unknownContent.front()) + "): " + text);

	if(getState() != EClientState::DISCONNECTING)
		sendClientDisconnecting();
	if(!ENGINE) // a headless client has no windows
		return;
	ENGINE->dispatchMainThread([text]()
	{
		if(auto lobby = ENGINE->windows().topWindow<CLobbyScreen>())
			lobby->close();
		CInfoWindow::showInfoDialog(text, {});
	});
}

void CServerHandler::onDisconnected(const std::shared_ptr<INetworkConnection> & connection, const std::string & errorMessage)
{
	auto interfaceLock = lockInterfaceIfPresent();

	if (connection != networkConnection)
	{
		// ServerHandler already closed this connection on its own
		// This is the final call from network thread that informs serverHandler that connection has died
		// ignore it since serverHandler have already shut down this connection (and possibly started a new one)
		return;
	}

	waitForServerShutdown();

	// DMB: the lock was free while the server ended: the player may have begun another game, which has its own connection
	if(connection != networkConnection)
		return;

	if(getState() == EClientState::DISCONNECTING)
	{
		// Note: this branch can be reached on app shutdown, when main thread holds mutex till destruction
		logNetwork->info("Successfully closed connection to server!");
		return;
	}

	logNetwork->error("Lost connection to server! Connection has been closed");
	// DMB (October 19th: a player's connection to his host died, "The semaphore timeout period has expired"): the developers hear of a lost connection
	{
		// what the developers need to place it: who was in the game and how its turns were set (in a game; the lobby has no game state)
		std::string context;
		if(client)
		{
			const auto * startInfo = client->gameState().getStartInfo();
			context += " Players:";
			for(const auto & [color, player] : startInfo->playerInfos)
				context += " " + color.toString() + "=" + (player.isControlledByHuman() ? "human " + player.name : "AI");
			context += "; simultaneous turns " + std::to_string(startInfo->simturnsInfo.requiredTurns) + " required, " + std::to_string(startInfo->simturnsInfo.optionalTurns) + " optional; timers (ms) turn "
				+ std::to_string(startInfo->turnTimerInfo.turnTimer) + ", base " + std::to_string(startInfo->turnTimerInfo.baseTimer) + ", battle " + std::to_string(startInfo->turnTimerInfo.battleTimer) + ".";
		}
		DmbIssueReport::send("connection-lost", std::string("This client lost its connection to the server (") + (isHost() ? "it is the host" : "it is a guest") + (client ? ", in a game" : ", in the lobby") + "): " + errorMessage + "." + context);
	}
	GAME->libraries().requestReturnToHomeLibrary();

	// DMB (automatic reconnect): a guest of a direct connection that holds its rejoin secret does not go back to the main menu with an error; it is asked whether to come back (S012)
	bool comeBack = false;
	const std::string comeBackAddress = serverHostname;
	const ui16 comeBackPort = serverPort;
	if(getState() == EClientState::CAMPAIGN_SCENARIO_WON)
	{
		// main menu is already shown under the epilogue
		setState(EClientState::NONE);
		showServerError(LIBRARY->generaltexth->translate("vcmi.server.errors.disconnected"));
	}
	else if(client)
	{
		comeBack = ENGINE && !isHost() && isDirectGuest() && DmbRejoin::hasSecretOf(serverHostname, serverPort);
		endedByLostConnection = true;
		endGameplay();
		endedByLostConnection = false;
		if(ENGINE && !comeBack) // a headless client has no main menu and no windows (DMB, Reviewer pass 49)
		{
			GAME->mainmenu()->menu->switchToTab("main");
			showServerError(LIBRARY->generaltexth->translate("vcmi.server.errors.disconnected"));
		}
	}
	else
	{
		LobbyClientDisconnected lcd;
		lcd.clientId = logicConnection->connectionID;
		applyPackOnLobbyScreen(lcd);
		// DMB (S012): the player was back in the main menu without a word
		if(comingBack && ENGINE)
		{
			DmbRejoin::askNoMore();
			showServerError(LIBRARY->generaltexth->translate("vcmi.dmb.reconnect.closed"));
		}
		comingBack = false;
	}

	networkConnection.reset();

	// DMB (S012, 10-31: "rejoins should be a prompt to the player that dropped"; 11-05: "Reconnect should be optional for the party that got dropped"):
	// the player is asked first. Yes starts the return (the connecting window, and the server's offer answered yes, since the player already chose);
	// no leaves the player in the main menu with the secret kept, so starting the game again later still offers the seats (the offer asks then)
	if(comeBack)
	{
		GAME->mainmenu()->menu->switchToTab("main");
		CInfoWindow::showYesNoDialog(LIBRARY->generaltexth->translate("vcmi.dmb.reconnect.ask"), {},
			[this, comeBackAddress, comeBackPort]() { beginAutoRejoin(comeBackAddress, comeBackPort); },
			[]()
			{
				logNetwork->info("Reconnect: the player chose not to come back now");
				DmbRejoin::askNoMore();
			});
	}
}

bool CServerHandler::isDirectGuest() const
{
	return !isServerLocal() && serverMode != EServerMode::LOBBY_GUEST;
}

void CServerHandler::offerKeptSeat()
{
	const auto kept = DmbRejoin::keptSeat();
	if(kept.secret.empty() || !kept.ask)
		return;
	logNetwork->info("Reconnect: the program ended while this player was in a game: the player is asked (Q1225B)");
	CInfoWindow::showYesNoDialog(LIBRARY->generaltexth->translate("vcmi.dmb.reconnect.askStart"), {},
		[this, kept]() { beginAutoRejoin(kept.address, kept.port); },
		[]()
		{
			logNetwork->info("Reconnect: the player chose not to come back now");
			DmbRejoin::askNoMore();
		});
}

void CServerHandler::beginAutoRejoin(const std::string & addr, ui16 port)
{
	// the connecting window of a join by hand (with its Cancel button) does the connecting, and closes itself when the server answers; the lobby state is made new as the main menu does
	logNetwork->info("Reconnect: the connection to %s:%d was lost, trying to come back for up to 3 minutes", addr, port);
	autoRejoin = true;
	autoRejoinDeadline = std::chrono::steady_clock::now() + std::chrono::minutes(3);
	DmbRejoin::autoAnswerUntil() = autoRejoinDeadline + std::chrono::seconds(30);
	resetStateForLobby(EStartMode::LOAD_GAME, ESelectionScreen::loadGame, EServerMode::LOCAL, {});
	ENGINE->windows().createAndPushWindow<CSimpleJoinScreen>(false, addr, port);
}

void CServerHandler::closeConnection()
{
	if(networkConnection)
	{
		networkConnection->close();
		networkConnection.reset();
	}
	setLogicConnection(nullptr);
}

void CServerHandler::cancelConnection()
{
	setState(EClientState::CONNECTION_CANCELLED);
	lobbyPreviewMode = false;

	const bool established = networkConnection != nullptr;
	closeConnection();

	// server of a pending local connection is shut down in onTimer or onConnectionEstablished instead
	if(established)
		waitForServerShutdown();
}

void CServerHandler::waitForServerShutdown()
{
	if (!serverRunner)
		return; // may not exist for guest in MP

	// DMB (the Reviewer, December 24th): with the lock let go, the window's thread runs on: it can wait for the same server, or have put a new one here already
	const auto runner = serverRunner;
	{
		// Release interfaceMutex while waiting for server thread to finish
		// to avoid blocking the GUI thread (same pattern as endNetwork())
		// (DMB: a headless game has no engine and no such lock)
		if(ENGINE)
		{
			auto unlockInterface = vstd::makeUnlockGuard(ENGINE->interfaceMutex);
			runner->wait();
		}
		else
			runner->wait();
	}
	if(serverRunner != runner)
		return;
	int exitCode = runner->exitCode();
	serverRunner.reset();

	if (exitCode == 0)
	{
		logNetwork->info("Server closed correctly");
	}
	else
	{
		if (getState() == EClientState::CONNECTING)
		{
			showServerError(LIBRARY->generaltexth->translate("vcmi.server.errors.existingProcess"));
			setState(EClientState::CONNECTION_CANCELLED); // stop attempts to reconnect
		}
		logNetwork->error("Error: server failed to close correctly or crashed!");
		logNetwork->error("Check log file for more info");
	}

	serverRunner.reset();
}

void CServerHandler::visitForLobby(CPackForLobby & lobbyPack)
{
	ApplyOnLobbyHandlerNetPackVisitor visitor(*this);
	lobbyPack.visit(visitor);

	if(visitor.getResult())
	{
		if(!settings["session"]["headless"].Bool())
			applyPackOnLobbyScreen(lobbyPack);
	}
}

void CServerHandler::visitForClient(CPackForClient & clientPack)
{
	// the server still announces the end of the game to other players of a won campaign scenario
	if(getState() == EClientState::CAMPAIGN_SCENARIO_WON)
		return;

	if(gameplayReplayer && gameplayReplayer->isActive())
	{
		// a replay has taken the client over, so the live gamestate is not there to receive this pack.
		// Holding the network thread here keeps packs in order and applies them to the live session
		// once the replay is over - the player can end a replay at any time from its overlay
		auto unlockInterface = vstd::makeUnlockGuard(ENGINE->interfaceMutex);
		gameplayReplayer->waitForFinish();
	}

	// not done in CGameState::apply() - lag compensation applies predictions and rollbacks there
	if(client)
		client->gameState().replayLog.recordPack(clientPack, client->gameState());

	if (networkLagCompensator && networkLagCompensator->verifyReply(clientPack))
		return;

	client->handlePack(clientPack);
}

GameplayReplayer & CServerHandler::replayer()
{
	assert(gameplayReplayer);
	return *gameplayReplayer;
}

bool CServerHandler::isReplayActive() const
{
	return gameplayReplayer && gameplayReplayer->isActive();
}

void CServerHandler::sendLobbyPack(const CPackForLobby & pack) const
{
	if(getState() == EClientState::STARTING)
		return;

	const auto connection = connectionToSendOn(); // lives until the pack is sent, whatever closes meanwhile (S764)
	if(!connection)
	{
		logNetwork->warn("A lobby pack was not sent: the connection to the server is not established yet");
		return;
	}

	// DMB: a connection lost a moment ago (the host went away) throws on a send; a button pressed in that moment must not crash the game (a player's crash, October 24th)
	try
	{
		connection->sendPack(pack);
	}
	catch(const std::exception & e)
	{
		logNetwork->warn("A lobby pack (%s) was not sent: %s", typeid(pack).name(), e.what());
	}
}

bool CServerHandler::inLobbyRoom() const
{
	return serverMode == EServerMode::LOBBY_HOST || serverMode == EServerMode::LOBBY_GUEST;
}

void CServerHandler::setLogicConnection(std::shared_ptr<GameConnection> connection)
{
	std::scoped_lock lock(logicConnectionMutex);
	logicConnection.swap(connection); // the old one goes after the lock, and only when nobody sends on it any more
}

std::shared_ptr<GameConnection> CServerHandler::connectionToSendOn() const
{
	std::scoped_lock lock(logicConnectionMutex);
	return logicConnection;
}

bool CServerHandler::inGame() const
{
	return logicConnection != nullptr;
}

void CServerHandler::sendGamePack(const CPackForServer & pack) const
{
	if (networkLagCompensator)
		networkLagCompensator->tryPredictReply(pack);

	// DMB: as sendLobbyPack, a request made in the moment the connection is lost is logged, not thrown into the game (a player's crash, October 24th)
	const auto connection = connectionToSendOn(); // lives until the pack is sent, whatever closes meanwhile (S764)
	if(!connection)
	{
		logNetwork->warn("A game pack (%s) was not sent: there is no connection to the server", typeid(pack).name());
		return;
	}
	try
	{
		connection->sendPack(pack);
	}
	catch(const std::exception & e)
	{
		logNetwork->warn("A game pack (%s) was not sent: %s", typeid(pack).name(), e.what());
	}
}

void CServerHandler::startLobbyPreview(const std::string & addr, ui16 port, std::function<void()> onJoin)
{
	lobbyPreviewMode = true;
	onLobbyPreviewJoin = std::move(onJoin);
	connectToServer(addr, port);
}

void CServerHandler::onLobbyPreviewResponse(LobbyModsCheck & pack)
{
	lobbyPreviewMode = false;

	// Close the temporary query connection
	if(networkConnection)
	{
		networkConnection->close();
		networkConnection.reset();
	}
	setLogicConnection(nullptr);

	GlobalLobbyRoom roomDescription;
	roomDescription.gameVersion = pack.vcmiVersion;
	roomDescription.statusID = "open";
	roomDescription.playerLimit = 8;
	roomDescription.modList = pack.mods;
	roomDescription.hostAccountDisplayName = pack.hostAccountDisplayName;
	roomDescription.description = "";

	for(const auto & name : pack.participantNames)
	{
		GlobalLobbyAccount account;
		account.displayName = name;
		roomDescription.participants.push_back(account);
	}

	ENGINE->windows().createAndPushWindow<GlobalLobbyRoomWindow>(
		roomDescription,
		[this]()
		{
			ENGINE->windows().popWindows(1);
			if(onLobbyPreviewJoin)
				onLobbyPreviewJoin();
		},
		[]()
		{
			ENGINE->windows().popWindows(1);
			// Also close the CSimpleJoinScreen that was underneath the preview
			if(auto w = ENGINE->windows().topWindow<CSimpleJoinScreen>())
				ENGINE->windows().popWindows(1);
		});
}
