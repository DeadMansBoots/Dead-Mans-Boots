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
#include "GameInstance.h"
#include "adventureMap/AdventureMapInterface.h"
#include "LobbyClientNetPackVisitors.h"
#include "ServerRunner.h"
#include "Discord.h"

#include "globalLobby/GlobalLobbyClient.h"

#include "gui/WindowHandler.h"

#include "lobby/CSelectionBase.h"
#include "lobby/CLobbyScreen.h"
#include "lobby/CBonusSelection.h"
#include "lobby/MapGenTab.h"

#include "netlag/NetworkLagCompensator.h"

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
#include "../lib/modding/MapGenerators.h"
#include "../lib/modding/ModIncompatibility.h"
#include "../lib/modding/CModHandler.h"
#include "../lib/modding/ModDescription.h"
#include "../lib/modding/ModVerificationInfo.h"
#include "../lib/constants/IdentifierBase.h"
#include "lobby/CLobbyScreen.h"
#include "../lib/rmg/CMapGenOptions.h"
#include "../lib/serializer/GameConnection.h"
#include "../lib/UnlockGuard.h"

#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <boost/uuid/uuid_generators.hpp>

#include <vcmi/events/EventBus.h>
#include <SDL_thread.h>
#include "DmbRejoin.h"

#include <boost/lexical_cast.hpp>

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
	if (serverRunner)
		serverRunner->shutdown();
	networkEnding = true;
	networkHandler->stop();

	if (serverRunner)
		serverRunner->wait();
	serverRunner.reset();
	if (threadNetwork.joinable())
	{
		// Nothing was locked in headless, so nothing needs unlocking.
		if(ENGINE)
		{
			auto unlockInterface = vstd::makeUnlockGuard(ENGINE->interfaceMutex);
			threadNetwork.join();
		}
		else
			threadNetwork.join();
	}
}

void CServerHandler::endNetwork()
{
	networkEnding = true;
	if (client)
		client->endNetwork();
	networkHandler->stop();

	if (threadNetwork.joinable())
	{
		// Nothing was locked in headless, so nothing needs unlocking.
		if(ENGINE)
		{
			auto unlockInterface = vstd::makeUnlockGuard(ENGINE->interfaceMutex);
			threadNetwork.join();
		}
		else
			threadNetwork.join();
	}
}

CServerHandler::CServerHandler()
	: networkHandler(INetworkHandler::createHandler())
	, lobbyClient(std::make_unique<GlobalLobbyClient>())
	, gameChat(std::make_unique<GameChatHandler>())
	, threadNetwork(&CServerHandler::threadRunNetwork, this)
	, state(EClientState::NONE)
	, serverPort(0)
	, campaignStateToSend(nullptr)
	, screenType(ESelectionScreen::unknown)
	, serverMode(EServerMode::NONE)
	, loadMode(ELoadMode::NONE)
	, hotseatMode(false)
	, battleMode(false)
	, client(nullptr)
{
	uuid = boost::uuids::to_string(boost::uuids::random_generator()());
}

void CServerHandler::threadRunNetwork()
{
	setThreadName("runNetwork");
	logGlobal->info("Starting network thread");
	// DMB (S254, K's crash of November 15th 17:26): a game quit while this thread waited in it (the "quit to main menu?" box was open when another
	// player's hero moved: heroMoved waits for the box) ends that wait by a TerminationRequestedException at endGameplay. Stock (1.7.5 and develop)
	// then ended this thread, and every later Host or Join in the same session waited forever on its connection ("Connecting...", K cancelled it, and
	// the quick Host after the cancel was his crash). Only the program's own end (endNetwork, the destructor) ends this thread now; a game's
	// ended wait is left behind and the thread serves the next game
	for(;;)
	{
		try {
			networkHandler->run();
			break;
		}
		catch (const TerminationRequestedException &)
		{
			if(networkEnding)
			{
				// VCMI can run SDL methods on network thread, leading to usage of thread-local storage by SDL
				// Such storage needs to be cleaned up manually for threads that were not created by SDL
				SDL_TLSCleanup();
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
	SDL_TLSCleanup();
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
	mapToStart = nullptr;
	hotseatMode = false;
	battleMode = false;
	th = std::make_unique<CStopWatch>();
	setLogicConnection(nullptr);
	si = std::make_shared<StartInfo>();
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
	// DMB (S254, K's crash of November 15th 17:26: Host, the connection cancelled, then Host again 12 seconds later): a cancelled connection only asks the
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

	auto lastDifficulty = settings["general"]["lastDifficulty"];
	si->difficulty = lastDifficulty.Integer();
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
	serverRunner->start(loadMode == ELoadMode::MULTI, connectToLobby, si);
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
	assert(getState() == EClientState::CONNECTING);

	auto interfaceLock = lockInterfaceIfPresent();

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
	sendClientConnecting();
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
	mapToStart = nullptr;
	// DMB (Meg's crash, October 24th, Sentry DMB-4): a connection that was lost already (onDisconnected reset it) has nothing to send the goodbye on or to close; a
	// guest whose host went away and who then pressed the lobby's back button crashed here on the throw of a send on a closed connection
	if(networkConnection && logicConnection)
	{
		LobbyClientDisconnected lcd;
		lcd.clientId = logicConnection->connectionID;
		logNetwork->info("Connection has been requested to be closed.");
		if(isServerLocal())
		{
			lcd.shutdownServer = true;
			// a game that is restarted runs until its next map is made, and the server reads this goodbye only after that: a map generator is not waited for
			MapGenerators::cancel();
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
}

void CServerHandler::setCampaignState(std::shared_ptr<CampaignState> newCampaign)
{
	setState(EClientState::LOBBY_CAMPAIGN);
	LobbySetCampaign lsc;
	lsc.ourCampaign = newCampaign;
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

void CServerHandler::setMapInfo(std::shared_ptr<CMapInfo> to, std::shared_ptr<CMapGenOptions> mapGenOpts) const
{
	LobbySetMap lsm;
	lsm.mapInfo = to;
	lsm.mapGenOpts = mapGenOpts;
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
			out.push_back({name, false, false, false}); // the engine's own AIs write no thoughts
	for(const auto & plugin : AIPlugins::active())
	{
		if(battle ? !plugin.battle : !plugin.adventure)
			continue;
		if(!plugin.problem.empty() && !plugin.untrusted)
			continue; // it cannot load at all (another DMB version, a missing library): not offered
		if(std::any_of(out.begin(), out.end(), [&](const SeatAIChoice & c) { return c.name == plugin.name; }))
			continue;
		out.push_back({plugin.name, true, plugin.untrusted, plugin.thoughts});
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
	// DMB (K, October 24th: the multiplayer difficulty must survive shutdowns, restarts and crashes): the choice is saved the moment it is made, not only when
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
	if(command == "!passhost")
	{
		std::string id;
		readed >> id;
		if(id.length())
		{
			LobbyChangeHost lch;
			lch.newHostConnectionId = static_cast<GameConnectionID>(boost::lexical_cast<int>(id));
			sendLobbyPack(lch);
		}
	}
	else if(command == "!forcep")
	{
		std::string connectedId;
		std::string playerColorId;
		readed >> connectedId;
		readed >> playerColorId;
		if(connectedId.length() && playerColorId.length())
		{
			auto connected = static_cast<PlayerConnectionID>(boost::lexical_cast<int>(connectedId));
			auto color = PlayerColor(boost::lexical_cast<int>(playerColorId));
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
	if(!isHost())
		return; // the server refuses it without a word, and the loading screen would stay

	// DMB: asked before the game ends, so the cross leaves the game being played; the restart's own start then finds the answer (sendStartGame)
	if(!aiPluginsAnswered([this]() { sendRestartGame(); }))
		return;

	// DMB: one ENGINE check around VCMI's if/else. An if(ENGINE) in front of each branch bound the
	// else to the inner if, so a game without a campaign background got no loading screen.
	if(ENGINE)
	{
		if(si->campState && !si->campState->getLoadingBackground().empty())
			ENGINE->windows().createAndPushWindow<CLoadingScreen>(si->campState->getLoadingBackground());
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
		showServerError(message.toString());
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

	if(!settings["session"]["headless"].Bool() && ENGINE) // DMB: one ENGINE check, see sendRestartGame
	{
		if(si->campState && !si->campState->getLoadingBackground().empty())
			ENGINE->windows().createAndPushWindow<CLoadingScreen>(si->campState->getLoadingBackground());
		else
			ENGINE->windows().createAndPushWindow<CLoadingScreen>();
	}
	
	LobbyPrepareStartGame lpsg;
	sendLobbyPack(lpsg);

	LobbyStartGame lsg;
	sendLobbyPack(lsg);
	return true;
}

void CServerHandler::startMapAfterConnection(std::shared_ptr<CMapInfo> to)
{
	mapToStart = to;
}

void CServerHandler::enableLagCompensation(bool on)
{
	if (on)
		networkLagCompensator = std::make_unique<NetworkLagCompensator>(getNetworkHandler(),  client->gameStatePtr());
	else
		networkLagCompensator.reset();
}

void CServerHandler::startGameplay(std::shared_ptr<CGameState> gameState)
{
	if(GAME->mainmenu())
		GAME->mainmenu()->disable();

	if (isGuest())
		networkLagCompensator = std::make_unique<NetworkLagCompensator>(getNetworkHandler(), gameState);

	switch(si->mode)
	{
	case EStartMode::NEW_GAME:
		client->newGame(gameState);
		break;
	case EStartMode::CAMPAIGN:
		if(si->campState->conqueredScenarios().empty())
			si->campState->highscoreParameters.clear();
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
}

void CServerHandler::showHighScoresAndEndGameplay(PlayerColor player, bool victory, const StatisticDataSet & statistic)
{
	HighScoreParameter param = HighScore::prepareHighScores(&client->gameState(), player, victory);

	if(victory && client->gameState().getStartInfo()->campState)
	{
		startCampaignScenario(param, client->gameState().getStartInfo()->campState, statistic);
	}
	else
	{
		HighScoreCalculation scenarioHighScores;
		scenarioHighScores.parameters.push_back(param);
		scenarioHighScores.isCampaign = false;

		endGameplay();
		GAME->mainmenu()->menu->switchToTab("main");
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

void CServerHandler::endGameplay()
{
	// DMB (S254): counted first, while this thread has the interface lock: a thread whose wait ended before the termination below (the "quit to
	// main menu?" box's own Yes frees the dialog wait) gets the lock only after this game is deleted, and must see it ended (leaveIfGameEnded)
	++gamesEnded;
	if(!endedByLostConnection)
		DmbRejoin::askNoMore();
	client->endNetwork();
	client->finishGameplay();

	// Game is ending
	// Tell the network thread to reach a stable state
	sendClientDisconnecting();
	logNetwork->info("Closed connection.");

	client->endGame();
	client.reset();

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

std::optional<std::string> CServerHandler::canQuickLoadGame(const std::string & path) const
{
	auto mapInfo = std::make_shared<CMapInfo>();
	try
	{
		mapInfo->saveInit(ResourcePath(path, EResType::SAVEGAME));
	}
	catch(const IdentifierResolutionException & e)
	{
		return "Identifier not found.";
	}
	catch(const std::exception & e)
	{
		return "Generic error loading save.";
	}

	// initial start info from quick load slot
	const auto * startInfo1 = mapInfo->scenarioOptionsOfSave.get();
	// initial start info from game state (not current start info)
	const auto * startInfo2 = client->gameState().getInitialStartInfo();

	if (!startInfo1)
		return "Missing quick load start info.";
	if (!startInfo2)
		return "Missing server start info.";
	if (startInfo1->startTime != startInfo2->startTime)
		return "Different initial start time.";
	if (startInfo1->mapname != startInfo2->mapname)
		return "Different map name.";
	if (startInfo1->difficulty != startInfo2->difficulty)
		return "Different difficulty.";
	const auto & playerInfos1 = startInfo1->playerInfos;
	const auto & playerInfos2 = startInfo2->playerInfos;
	if (playerInfos1.size() != playerInfos2.size())
		return "Different number of players.";
	if (!std::equal(playerInfos1.begin(), playerInfos1.end(), playerInfos2.begin(), playerInfos2.end(),
		[](const auto& p1, const auto& p2) { return p1.first == p2.first && p1.second.connectedPlayerIDs == p2.second.connectedPlayerIDs; }))
		return "Different players.";
	return std::nullopt;
}

void CServerHandler::quickLoadGame(const std::string & path)
{
	if(!isHost())
		return; // as for a restart

	// DMB: asked before the game ends, as for a restart (sendRestartGame), so the cross leaves the game being played
	if(!aiPluginsAnswered([this, path]() { quickLoadGame(path); }))
		return;

	// as for a restart (sendRestartGame): the game stays under the loading screen until the server has loaded the save
	if(ENGINE)
		ENGINE->windows().createAndPushWindow<CLoadingScreen>();

	LobbyQuickLoadGame pack;
	pack.saveFilePath = path;
	sendLobbyPack(pack);
}

void CServerHandler::restartGameplay()
{
	client->finishGameplay();
	client->endGame();
	client.reset();

	logicConnection->enterLobbyConnectionMode();
}

void CServerHandler::leaveForNextGame()
{
	restartGameplay();
	// the server checked the start, and the host answered for its AI plugins, before the old game ended: no question and no refusal may stand between the two games
	aiAnsweredNow = true;
	sendStartGame(true, false);
	aiAnsweredNow = false;
}

void CServerHandler::leaveUnstartedGame(const std::string & reason)
{
	logNetwork->error("The game that was to replace the ended one does not come: %s", reason);
	comingBack = false;
	sendClientDisconnecting();
	if(!ENGINE)
		return;
	ENGINE->windows().clear();
	GAME->mainmenu()->enable();
	GAME->mainmenu()->playMusic();
	GAME->mainmenu()->makeActiveInterface();
	GAME->mainmenu()->menu->switchToTab("main");
	CInfoWindow::showInfoDialog(reason, {});
}

void CServerHandler::closeLoadingScreenOverGame() const
{
	if(ENGINE->windows().findWindows<AdventureMapInterface>().empty())
		return; // the game itself is still loading
	for(const auto & window : ENGINE->windows().findWindows<CLoadingScreen>())
		ENGINE->windows().removeWindow(window);
}

void CServerHandler::startCampaignScenario(HighScoreParameter param, std::shared_ptr<CampaignState> cs, const StatisticDataSet & statistic)
{
	std::shared_ptr<CampaignState> ourCampaign = cs;

	if (!cs)
		ourCampaign = si->campState;

	param.campaignName = cs->getNameTranslated();
	cs->highscoreParameters.push_back(param);
	auto campaignScoreCalculator = std::make_shared<HighScoreCalculation>();
	campaignScoreCalculator->isCampaign = true;
	campaignScoreCalculator->parameters = cs->highscoreParameters;

	endGameplay();

	auto & epilogue = ourCampaign->scenario(*ourCampaign->lastScenario()).epilog;
	auto finisher = [ourCampaign, campaignScoreCalculator, statistic]()
	{
		if(ourCampaign->campaignSet != "" && ourCampaign->isCampaignFinished())
		{
			Settings entry = persistentStorage.write["completedCampaigns"][ourCampaign->getFilename()];
			entry->Bool() = true;
		}

		if(!ourCampaign->isCampaignFinished())
			GAME->mainmenu()->openCampaignLobby(ourCampaign);
		else
		{
			GAME->mainmenu()->openCampaignScreen(ourCampaign->campaignSet);
			if(!ourCampaign->getOutroVideo().empty() && ENGINE->video().open(ourCampaign->getOutroVideo(), 1))
			{
				ENGINE->music().stopMusic();
				auto rim = ourCampaign->getVideoRim().empty() ? ImagePath::builtin("INTRORIM") : ourCampaign->getVideoRim();
				if(ourCampaign->getVideoRim() == ImagePath::builtin("NONE"))
					rim = ImagePath();
				ENGINE->windows().createAndPushWindow<VideoWindow>(ourCampaign->getOutroVideo(), rim, false, 1, [campaignScoreCalculator, statistic](bool skipped){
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
	auto mapInfo = std::make_shared<CMapInfo>();
	if(save)
	{
		resetStateForLobby(EStartMode::LOAD_GAME, ESelectionScreen::loadGame, EServerMode::LOCAL, {});
		mapInfo->saveInit(ResourcePath(filename, EResType::SAVEGAME));
	}
	else
	{
		resetStateForLobby(EStartMode::NEW_GAME, ESelectionScreen::newGame, EServerMode::LOCAL, {});
		mapInfo->mapInit(filename);
	}
	if(settings["session"]["donotstartserver"].Bool())
		connectToServer(getLocalHostname(), getLocalPort());
	else
		startLocalServerAndConnect(false);

	// Wait for the connection itself and the server's hello (the state turns to LOBBY then). A fixed 100 ms pause was not
	// enough on a busy PC: the lobby packs below went through a connection that did not exist yet, a null read in
	// sendLobbyPack ("Attempt to read from 0x30", OmniAI's test lanes, October 7th 2026).
	{
		const auto giveUp = std::chrono::steady_clock::now() + std::chrono::seconds(180);
		while(getState() != EClientState::LOBBY)
		{
			if(std::chrono::steady_clock::now() > giveUp)
			{
				logGlobal->error("Debug test: no connection to the server after 180 s, giving up");
				return;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
	}

	while(!settings["session"]["headless"].Bool() && !ENGINE->windows().topWindow<CLobbyScreen>())
		std::this_thread::sleep_for(std::chrono::milliseconds(50));

	while(!mi || mapInfo->fileURI != mi->fileURI)
	{
		setMapInfo(mapInfo);
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
	// "Click" on color to remove us from it
	setPlayer(myFirstColor());
	while(myFirstColor() != PlayerColor::CANNOT_DETERMINE)
		std::this_thread::sleep_for(std::chrono::milliseconds(50));

	// Difficulty for an unattended run. The lobby screen is the only thing
	// that normally calls setDifficulty and --testmap skips the lobby, so
	// every headless match used to run at whatever the scenario defaulted
	// to. Pinning it is what lets one AI be matched against another at a
	// chosen tier. The server owns StartInfo and clamps this to 0..4.
	{
		const JsonNode & wanted = settings["ai"]["testmapDifficulty"];
		if(wanted.isNumber() && wanted.Integer() >= 0 && wanted.Integer() <= 4)
		{
			logGlobal->info("Test map difficulty pinned to %d", int(wanted.Integer()));
			setDifficulty(int(wanted.Integer()));
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
	}

	// DMB (S065, K 11-07: "as long is it started with the same conditions as nullkiller"): every seat's starting bonus pinned for an
	// unattended run, as the difficulty is ("none", "gold", "resource", "artifact"; absent or anything else leaves the stock RANDOM)
	{
		const std::string wanted = settings["ai"]["testmapStartingBonus"].String();
		const std::map<std::string, PlayerStartingBonus> names = {{"none", PlayerStartingBonus::NONE}, {"gold", PlayerStartingBonus::GOLD},
			{"resource", PlayerStartingBonus::RESOURCE}, {"artifact", PlayerStartingBonus::ARTIFACT}};
		const auto pin = names.find(wanted);
		if(pin != names.end() && si)
		{
			for(const auto & seat : si->playerInfos)
				setPlayerOption(LobbyChangePlayerOption::BONUS_ID, static_cast<int32_t>(pin->second), seat.first);
			logGlobal->info("Test map starting bonus pinned to %s for every seat", wanted);
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
	}

	while(true)
	{
		try
		{
			if(!sendStartGame()) // DMB: refused (an AI plugin the catalog does not vouch for, and no window to ask in): the run ends with a failure, it does not wait for a game that will not start
			{
				logGlobal->error("The test map cannot start: see the AI plugin line above. The run ends.");
				std::exit(3);
			}
			break;
		}
		catch(const std::exception & e)
		{
			// DMB (S764): stock tries again for ever without a word; a map that asks for a mod part that is off looked like a program that stands still
			if(settings["session"]["headless"].Bool())
			{
				const auto * mods = dynamic_cast<const ModIncompatibility *>(&e);
				logGlobal->error("The test map cannot start: %s. The run ends.", mods ? mods->getFullErrorMsg() : std::string(e.what()));
				std::exit(3);
			}
		}
		catch(...)
		{

		}
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
	}
}

class ServerHandlerCPackVisitor : public VCMI_LIB_WRAP_NAMESPACE(ICPackVisitor)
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

	// DMB (S084, Zach's crash, November 7th, Sentry DMB-5 to DMB-7): the host's lobby state names content (a hero of a mod) that this PC's mods may not have. The identifier that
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
		// the mods the host's map declares, with their versions, when the lobby state that was just read carries them
		ModCompatibilityInfo hostMods;
		if(pack)
			if(const auto * update = dynamic_cast<const LobbyUpdateState *>(pack.get()))
				if(update->state.mi && update->state.mi->mapHeader)
					hostMods = update->state.mi->mapHeader->mods;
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

		const auto installed = LIBRARY->modh->getAllMods();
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
	// DMB (K, October 19th: M3G's connection to his host died, "The semaphore timeout period has expired"): the developers hear of a lost connection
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

	// DMB (automatic reconnect, K): a guest of a direct connection that holds its rejoin secret does not go back to the main menu with an error; it is asked whether to come back (S012)
	bool comeBack = false;
	const std::string comeBackAddress = serverHostname;
	const ui16 comeBackPort = serverPort;
	if(client)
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
	else if(getState() == EClientState::GAMEPLAY) // between the end of a game and the start of the one that was to replace it
	{
		leaveUnstartedGame(LIBRARY->generaltexth->translate("vcmi.server.errors.disconnected"));
		return;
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

	// DMB (S012, K 10-31: "rejoins should be a prompt to the player that dropped"; 11-05: "Reconnect should be optional for the party that got dropped"):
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
	if (networkLagCompensator && networkLagCompensator->verifyReply(clientPack))
		return;

	client->handlePack(clientPack);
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

	// DMB: a connection lost a moment ago (the host went away) throws on a send; a button pressed in that moment must not crash the game (Meg's crash, October 24th)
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

	// DMB: as sendLobbyPack, a request made in the moment the connection is lost is logged, not thrown into the game (Meg's crash, October 24th)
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
