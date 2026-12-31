/*
 * CServerHandler.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "Translator.h"

#include "../lib/CStopWatch.h"
#include "../lib/ConditionalWait.h"

#include "../lib/network/NetworkInterface.h"
#include "../lib/StartInfo.h"
#include "../lib/mapping/CMapInfo.h"
#include "../lib/mapping/CMapHeader.h"
#include "../lib/mapping/ScenarioList.h"
#include "../lib/gameState/GameStatistics.h"

class GameConnection;
class PlayerColor;
struct StartInfo;
struct TurnTimerInfo;

class CMapInfo;
class CGameState;
struct ClientPlayer;
struct CPackForLobby;
struct CPackForServer;
struct CPackForClient;
struct LobbyModsCheck;
struct LobbyReloadMods;

class HighScoreParameter;

class NetworkLagCompensator;
class GameplayReplayer;
class CClient;
class CBaseForLobbyApply;
class GlobalLobbyClient;
class GameChatHandler;
class IServerRunner;

enum class ESelectionScreen : ui8;
enum class ELoadMode : ui8;

// TODO: Add mutex so we can't set CONNECTION_CANCELLED if client already connected, but thread not setup yet
enum class EClientState : ui8
{
	NONE = 0,
	CONNECTING, // Trying to connect to server
	CONNECTION_CANCELLED, // Connection cancelled by player, stop attempts to connect
	LOBBY, // Client is connected to lobby
	LOBBY_CAMPAIGN, // Client is on scenario bonus selection screen
	STARTING, // Gameplay interfaces being created, we pause netpacks retrieving
	GAMEPLAY, // In-game, used by some UI
	DISCONNECTING, // We disconnecting, drop all netpacks
	CAMPAIGN_SCENARIO_WON, // Campaign scenario is won and its game is destroyed, drop game netpacks until the lobby of the next scenario
};

enum class EServerMode : uint8_t
{
	NONE = 0,
	LOCAL, // no global lobby
	LOBBY_HOST, // We are hosting global server available via global lobby
	LOBBY_GUEST // Connecting to a remote server via proxy provided by global lobby
};

class IServerAPI
{
protected:
	virtual void sendLobbyPack(const CPackForLobby & pack) const = 0;

public:
	virtual ~IServerAPI() {}

	virtual void sendClientConnecting() const = 0;
	virtual void sendClientDisconnecting() = 0;
	virtual void startCampaign(const std::string & fileURI, const std::string & campaignSet) const = 0;
	virtual void setCampaignMap(CampaignScenarioID mapId) const = 0;
	virtual void setCampaignBonus(int bonusId) const = 0;
	virtual void setBattleOnlyModeStartInfo(std::shared_ptr<BattleOnlyModeStartInfo> startInfo) const = 0;
	/// reloadMods: accept reload of game library if the selection needs other mods
	virtual void selectScenario(const ScenarioSelection & selection, std::shared_ptr<CMapGenOptions> mapGenOpts = {}, bool reloadMods = false) const = 0;
	virtual void setPlayer(PlayerColor color) const = 0;
	virtual void setPlayerName(PlayerColor color, const std::string & name) const = 0;
	virtual void setPlayerHandicap(PlayerColor color, Handicap handicap) const = 0;
	/// DMB (S002): the host sets one seat's adventure AI, battle AI (empty = the launcher's default), tier (-1 = as the map, 0 to 4) and
	/// whether its AI writes its thoughts to the chat (S073)
	virtual void setPlayerAI(PlayerColor color, const std::string & aiAdventure, const std::string & aiBattle, int aiTier, bool aiThoughts = false) const = 0;
	/// DMB (S424): the host picks the colour a seat is drawn in; a colour another seat has is swapped with it
	virtual void setSeatColor(PlayerColor color, PlayerColor shown) const = 0;
	virtual void setPlayerOption(ui8 what, int32_t value, PlayerColor player) const = 0;
	virtual void setDifficulty(int to) const = 0;
	virtual void setTurnTimerInfo(const TurnTimerInfo &) const = 0;
	virtual void setSimturnsInfo(const SimturnsInfo &) const = 0;
	virtual void setExtraOptionsInfo(const ExtraOptionsInfo & info) const = 0;
	virtual void sendMessage(const std::string & txt) const = 0;
	virtual void sendGuiAction(ui8 action, const std::string & generator = "", int page = -1, const std::string & state = "") const = 0; // TODO: possibly get rid of it?
	/// false when the game does not start now: the player is asked about an AI plugin first (the start follows the check mark), or it cannot start
	virtual bool sendStartGame(bool allowOnlyAI = false, bool verify = true) const = 0;
	virtual void sendRestartGame() const = 0;
};

/// structure to handle running server and connecting to it
class CServerHandler final : public IServerAPI, public LobbyInfo, public INetworkClientListener, public INetworkTimerListener, boost::noncopyable
{
	friend class ApplyOnLobbyHandlerNetPackVisitor;

	std::unique_ptr<INetworkHandler> networkHandler;
	std::shared_ptr<INetworkConnection> networkConnection;
	std::unique_ptr<GlobalLobbyClient> lobbyClient;
	std::unique_ptr<GameChatHandler> gameChat;
	std::shared_ptr<IServerRunner> serverRunner; // S757: shared, a thread that waits for a server's end keeps that server's own
	std::unique_ptr<NetworkLagCompensator> networkLagCompensator;
	std::unique_ptr<GameplayReplayer> gameplayReplayer;
	/// Selected once connected, and started once the server has loaded it
	std::optional<ScenarioSelection> scenarioToStart;
	bool reloadModsForScenarioToStart = false;
	std::vector<std::string> localPlayerNames;
	/// Quick save of the running game can be loaded, as reported by the server
	bool quickSaveAvailable = false;

	/// Texts of the map and campaign being set up. Rebuilt on every lobby update, since each one
	/// replaces the lobby state, and texts of the map that is gone must stop shadowing the new one
	std::vector<TranslatorOverlay> lobbyTextOverlays;
	/// Texts of the running game, dropped when it ends
	std::vector<TranslatorOverlay> gameplayTextOverlays;

	void installLobbyTexts();

	std::thread threadNetwork;
	/// DMB (S254): set when the game program ends its network for good (endNetwork, the destructor); until then the network thread outlives a game
	std::atomic<bool> networkEnding = false;
	/// DMB (S254): games ended in this session (endGameplay), see leaveIfGameEnded
	std::atomic<uint32_t> gamesEnded = 0;

	/// Network thread waits on it while main thread reloads game library on LobbyReloadMods, so that next packs are read with the new library
	ConditionalWait libraryReloadWait;
	/// File of the selection that caused the last reload, to select in the list of the new lobby screen
	std::string fileToSelectAfterReload;

	std::atomic<EClientState> state;
	bool lobbyPreviewMode = false;
	std::function<void()> onLobbyPreviewJoin;

	void threadRunNetwork();
	void waitForServerShutdown();
	/// Network thread, reloads game library with mods required by the server and returns once it is done
	void reloadLibrary(const LobbyReloadMods & pack);
	/// Replaces open windows with the lobby screen
	void openLobbyScreen();
	/// Closes connection to server, if any, without notifying the server
	void closeConnection();

	void onPacketReceived(const NetworkConnectionPtr &, const std::vector<std::byte> & message) override;
	/// DMB (S084): the host's lobby state could not be read here (content this PC's mods do not have): says which, and leaves the lobby
	void refuseUnreadablePack(const std::string & failure, const std::vector<std::string> & unknownContent, const ModCompatibilityInfo & hostMods);
	void onConnectionFailed(const std::string & errorMessage) override;
	void onConnectionEstablished(const NetworkConnectionPtr &) override;
	void onDisconnected(const NetworkConnectionPtr &, const std::string & errorMessage) override;
	void onTimer() override;

	void applyPackOnLobbyScreen(CPackForLobby & pack);

	/// DMB (automatic reconnect): a guest that lost its connection to a running game keeps trying to come back until this time (every 5 seconds); false when it is not trying
	bool autoRejoin = false;
	/// DMB (S012): the player chose to come back and the server was reached; until the game is here, the end of this connection means it did not work
	bool comingBack = false;
	std::chrono::steady_clock::time_point autoRejoinDeadline;
	void beginAutoRejoin(const std::string & addr, ui16 port);
	/// DMB (Q1225B): the game that is being ended was not left by the player: the connection was lost
	bool endedByLostConnection = false;
	/// Stops replay and interfaces of the running game, they still exist afterwards
	void stopGameplay();
	/// Destroys interfaces and game state of a stopped game
	void destroyGameplay();
	/// Ends won scenario of an unfinished campaign, keeping the connection for the lobby of the next scenario
	void endCampaignScenario();

	std::string serverHostname;
	ui16 serverPort;

	bool isServerLocal() const;

public:
	/// High-level connection overlay that is capable of (de)serializing network data
	std::shared_ptr<GameConnection> logicConnection;
	/// DMB (S764): set through here only. A computer player's own thread sends its requests (sendGamePack) while the player closes the game or the connection is lost:
	/// what it sends on must live until it is done, and taking it and letting it go need one lock
	void setLogicConnection(std::shared_ptr<GameConnection> connection);
	std::shared_ptr<GameConnection> connectionToSendOn() const;
	mutable std::mutex logicConnectionMutex;

	////////////////////
	// FIXME: Bunch of crutches to glue it all together

	/// Campaign started outside of the campaign list, for example from a campaign set
	struct CampaignToStart
	{
		std::string fileURI;
		std::string campaignSet;
	};
	/// Sent once connected, kept until the server selects it, or rejects it
	std::optional<CampaignToStart> campaignToStart;

	ESelectionScreen screenType; // To create lobby UI only after server is setup
	EServerMode serverMode;
	ELoadMode loadMode; // For saves filtering in SelectionTab
	bool hotseatMode;
	bool battleMode;
	////////////////////

	std::unique_ptr<CStopWatch> th;
	std::unique_ptr<CClient> client;

	CServerHandler();
	~CServerHandler();
	
	/// Drops lobby state and windows that hold data of current LIBRARY. Requires no running game
	void onLibraryUnloading();
	/// Makes main menu the active interface and starts its music
	void showMainMenu();
	void resetStateForLobby(EStartMode mode, ESelectionScreen screen, EServerMode serverMode, const std::vector<std::string> & playerNames);
	void startLocalServerAndConnect(bool connectToLobby);
	void connectToServer(const std::string & addr, const ui16 port);

	GameChatHandler & getGameChat();
	GlobalLobbyClient & getGlobalLobby();
	INetworkHandler & getNetworkHandler();

	// Helpers for lobby state access
	std::set<PlayerColor> getHumanColors();
	PlayerColor myFirstColor() const;
	bool isMyColor(PlayerColor color) const;
	PlayerConnectionID myFirstId() const; // Used by chat only!

	EClientState getState() const;
	void setState(EClientState newState);
	/// Aborts connection attempt requested by player, including already established connection to remote server
	void cancelConnection();

	bool isHost() const;
	/// DMB (K, October 9th): the page the host's lobby shows, as the last LobbyGuiAction said (a guest's screen follows it; kept here
	/// because the pack can arrive before the guest's lobby screen exists). 0 (LobbyGuiAction::NONE) until the host has said.
	ui8 hostViewAction = 0;
	std::string hostViewGenerator;
	int hostViewPage = -1;
	std::string hostStateGenerator; // whose settings those are
	std::string hostViewState; // the host's settings of that generator, as the last OPEN_GENERATOR that carried any said
	std::string hostMode; // the random map mode the host last had open: a generator's mod id, empty for VCMI's own (whatever page the host is on now)
	bool isGuest() const;
	bool hasQuickSave() const;
	/// Called after a quick save is written, before the server can be asked about it
	void onQuickSaveWritten();
	bool hasRemoteClientInLobby() const;
	bool inLobbyRoom() const;
	bool inGame() const;

	const std::string & getCurrentHostname() const;
	/// DMB (Q1225B): whether this client reached its server by an address the player can use again (a guest of a direct connection)
	bool isDirectGuest() const;
	/// DMB (S764J): ends the connection of a player who was still waiting to be let in (the host has not answered) and gives up or tries again
	void closeWaitingConnection();
	/// DMB (Q1225B): asked once when the program starts: a game this player was in when the program ended
	void offerKeptSeat();
	const std::string & getLocalHostname() const;
	const std::string & getRemoteHostname() const;

	ui16 getCurrentPort() const;
	ui16 getLocalPort() const;
	ui16 getRemotePort() const;

	// Lobby server API for UI
	void sendLobbyPack(const CPackForLobby & pack) const override;

	void sendClientConnecting() const override;
	void sendClientDisconnecting() override;
	void startCampaign(const std::string & fileURI, const std::string & campaignSet) const override;
	void setCampaignMap(CampaignScenarioID mapId) const override;
	void setCampaignBonus(int bonusId) const override;
	void setBattleOnlyModeStartInfo(std::shared_ptr<BattleOnlyModeStartInfo> startInfo) const override;
	void selectScenario(const ScenarioSelection & selection, std::shared_ptr<CMapGenOptions> mapGenOpts = {}, bool reloadMods = false) const override;
	void setPlayer(PlayerColor color) const override;
	void setPlayerName(PlayerColor color, const std::string & name) const override;
	void setPlayerHandicap(PlayerColor color, Handicap handicap) const override;
	void setPlayerAI(PlayerColor color, const std::string & aiAdventure, const std::string & aiBattle, int aiTier, bool aiThoughts = false) const override;
	void setSeatColor(PlayerColor color, PlayerColor shown) const override;

	/// DMB (S002): one AI a seat may use, for the lobby's AI Settings window
	struct SeatAIChoice
	{
		std::string name;        // what the seat stores and the loader opens ("Nullkiller2", "OmniAI", "BattleAI")
		bool fromMod = false;    // an AI plugin from an active mod
		bool untrusted = false;  // the mod catalog does not vouch for its code: the host is asked before the start
		bool thoughts = false;   // S073: it can write its thoughts to the chat (the window shows the tick box)
		std::string problem;     // S293 D1: why an AI plugin cannot load; listed (withProblems) but never picked
	};
	/// The adventure AIs (battle false) or battle AIs (battle true) a seat may pick: the engine's own that are installed, then the active
	/// mods' AI plugins that can load. EmptyAI is never offered. The launcher's default for a seat is seatAIDefault
	/// withProblems (S293 D1): the plugins that cannot load are listed too, after the others, with their problem, so the seat window can say why
	static std::vector<SeatAIChoice> seatAIChoices(bool battle, bool withProblems = false);
	/// The launcher's default, resolved to a name: Adventure Map Enemies or Allies (alliedToHuman), or Enemy or Allied AI in battles
	static std::string seatAIDefault(bool battle, bool alliedToHuman);
	void setPlayerOption(ui8 what, int32_t value, PlayerColor player) const override;
	void setDifficulty(int to) const override;
	void setTurnTimerInfo(const TurnTimerInfo &) const override;
	void setSimturnsInfo(const SimturnsInfo &) const override;
	void setExtraOptionsInfo(const ExtraOptionsInfo &) const override;
	void sendMessage(const std::string & txt) const override;
	void sendGuiAction(ui8 action, const std::string & generator = "", int page = -1, const std::string & state = "") const override;
	void sendRestartGame() const override;
	bool sendStartGame(bool allowOnlyAI = false, bool verify = true) const override;
	/// DMB (rule 38, K, October 18th): true when no AI plugin the settings choose needs the player's answer. Else false, and the player is asked
	/// (one notice each, on the main thread): the check mark runs it anyway and calls `then`, the cross leaves things as they are. A host with no
	/// window to ask in (headless) is refused, never given a stock AI in its place. Only the host is asked: its start is the one the server takes,
	/// and its client runs the AI players
	bool aiPluginsAnswered(const std::function<void()> & then) const;
	/// DMB: called when the player answers the cross to an AI plugin notice (the lobby unblocks Begin); the newest chain of notices, and whether the answer being run now is the check mark's (it is not asked again)
	mutable std::function<void()> aiQuestionDeclined;
	mutable uint64_t aiQuestionChain = 0;
	mutable bool aiAnsweredNow = false;

	void startScenarioAfterConnection(const ScenarioSelection & selection, bool reloadMods = false);
	/// Returns file to select in the list after a reload of game library, empty if there is none or it was already taken
	std::string takeFileToSelectAfterReload();
	bool validateGameStart(bool allowOnlyAI = false) const;
	void debugStartTest(std::string filename, bool save = false);

	void startGameplay(std::shared_ptr<CGameState> gameState);
	void quickLoadGame() const;
	void showHighScoresAndEndGameplay(PlayerColor player, bool victory, const StatisticDataSet & statistic);
	/// DMB (S170): the question asked before this client leaves its game, with a warning while this PC hosts, stays to watch after its player's defeat, and a
	/// human on another PC still plays (leaving ends the game for them)
	std::string leaveQuestion(const std::string & question) const;
	/// DMB (S170): another client is still connected to this game (a player or a watcher on another PC)
	bool otherClientConnected() const;
	/// DMB (S170): the watching host's game, which has ended, ends here too, as stock ends a defeated player's (high scores, main menu)
	void endWatchedGame();
	void stopNetwork();
	void waitForNetworkThread();
	void endNetwork();
	void endGameplay();
	/// DMB (S254): a thread that lets go of the interface lock to wait (a dialog, an animation, an AI's battle move) reads this before the wait and
	/// calls leaveIfGameEnded after it has the lock again: the game it was in may have been ended and deleted meanwhile
	uint32_t endedGames() const { return gamesEnded; }
	/// DMB (S254): throws TerminationRequestedException when a game ended after `before` was read, so the caller stops working in a deleted game
	void leaveIfGameEnded(uint32_t before) const;
	void restartGameplay();
	/// Called once the server has returned to lobby with the next scenario of the campaign
	void openNextCampaignScenarioLobby();
	void sendNextCampaignScenario() const;
	void startCampaignScenario(std::shared_ptr<CampaignState> ourCampaign, const StatisticDataSet & statistic);
	void showServerError(const std::string & txt) const;

	// TODO: LobbyState must be updated within game so we should always know how many player interfaces our client handle
	int howManyPlayerInterfaces();
	ELoadMode getLoadMode();

	void visitForLobby(CPackForLobby & lobbyPack);
	void visitForClient(CPackForClient & clientPack);

	GameplayReplayer & replayer();

	/// Safe to call at any time, also outside of a running game
	bool isReplayActive() const;

	void sendGamePack(const CPackForServer & pack) const;

	void startLobbyPreview(const std::string & addr, ui16 port, std::function<void()> onJoin);
	/// DMB: the program is on its way back into a game it dropped out of (beginAutoRejoin)
	bool isComingBack() const { return autoRejoin; }
	void onLobbyPreviewResponse(LobbyModsCheck & pack);
};
