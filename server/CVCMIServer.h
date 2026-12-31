/*
 * CVCMIServer.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "IGameServer.h"

#include "../lib/network/NetworkInterface.h"
#include "../lib/networkPacks/PacksForLobby.h"
#include "../lib/StartInfo.h"
#include "../lib/DmbChatRouting.h"

class CMapInfo;

struct CPack;
struct CPackForLobby;
struct LobbyGuiAction;
struct LobbyClientConnected;
struct JoinRequestAnswer;
struct ModFilesOfPlayer;
struct SeatDroppedAnswer;
struct ObserverControl;
struct AssignSeat;
struct JoinPolicy;

class GameConnection;
struct StartInfo;
struct LobbyInfo;
struct PlayerSettings;
class PlayerColor;
class MetaString;
struct PlayerMessageClient;

class CGameHandler;
class CBaseForServerApply;
class CBaseForGHApply;
class GlobalLobbyProcessor;
class IServerLibraryReloader;

class CVCMIServer : public LobbyInfo, public INetworkServerListener, public INetworkTimerListener, public IServerDiscoveryAnnouncer, public IGameServer
{
	std::chrono::steady_clock::time_point gameplayStartTime;
	std::chrono::steady_clock::time_point lastTimerUpdateTime;

	std::unique_ptr<INetworkHandler> networkHandler;
	/// Network server instance that receives and processes incoming connections on active socket
	std::unique_ptr<INetworkServer> networkServer;

	/// Handles connection with global lobby. Must be constructed and destroyed after network handler
	std::unique_ptr<GlobalLobbyProcessor> lobbyProcessor;

	/// Null if game library of this server can not be reloaded
	std::unique_ptr<IServerLibraryReloader> libraryReloader;

	EServerState state = EServerState::LOBBY;

	std::shared_ptr<GameConnection> findConnection(const std::shared_ptr<INetworkConnection> &);

	/// DMB: requests from players held while the host's observer bar pauses the game (DmbObserverPause), in arrival order
	std::deque<std::pair<std::shared_ptr<GameConnection>, std::unique_ptr<CPack>>> heldPacks;
	void releaseHeldPacks();
	/// S704: what the observer bars share: whether a person has a seat (as last told), whose requests the pause holds, and whether anyone watching may end it
	bool observerHumanSeated = false;
	bool humanHasSeat(const PlayerColor & seat) const;
	bool anyHumanSeated() const;
	bool observerPauseHolds(const PlayerColor & player) const;
	bool someoneMayControlTime(bool humanSeated) const;
	void sendObserverState();
	void updateObserverTime();

	GameConnectionID currentClientId;
	PlayerConnectionID currentPlayerId;
	uint16_t port;
	bool runByClient;

	std::shared_ptr<IServerDiscoveryListener> discoveryListener;

	/// Map info last sent to clients in LobbyUpdateMapInfo
	std::shared_ptr<CMapInfo> announcedMapInfo;

	bool loadSavedGame(CGameHandler & handler, const StartInfo & info);

	/// DMB: hot join step 1, "come back" (setting server.allowRejoin). Each connection with seats is given a secret (sendRejoinSecretTo), kept here and sent to
	/// that connection alone; when the connection drops, its seats are kept under the secret. A connection that arrives in a running game waits in
	/// pendingRejoin, outside activeConnections (so no game pack is sent to it), and is let in only when it shows a secret that has kept seats.
	struct PendingRejoin
	{
		std::shared_ptr<GameConnection> connection;
		std::chrono::steady_clock::time_point since;
		std::string secret; // shown by the client, and found among the kept seats
		/// the player was offered the seats and has not answered: the request the client sent, kept until it does
		bool offered = false;
		std::shared_ptr<LobbyClientConnected> request;
		/// hot join: a new player waiting for the host's answer (requestId names the request the host was shown)
		bool joiner = false;
		uint32_t requestId = 0;
		/// S236, S619: the player came back while a battle was going on; offered the seats when no battle is left (battleEnded)
		bool waitsForBattle = false;
		/// S619: a new player the host let in while a battle was going on; let in as a spectator when no battle is left (battleEnded)
		bool letInAfterBattle = false;
		/// S757: turned away for its game's version; it stays connected while the player reads why, and nothing it sends counts
		bool refused = false;
	};
	void battleEnded() override;
	/// S619: a battle is going on somewhere in the game. The game state a joining or returning client is sent (LobbyStartGame) carries no
	/// battle (CGameState::serialize has no currentBattles), so that client cannot apply the battle's later packs: it waits until none is left
	bool anyBattleRunning() const;
	/// one of the seats kept under this secret is in a battle (for the one-line answer to the waiting player)
	bool rejoinSeatInBattle(const std::string & secret) const;
	uint32_t nextJoinRequest = 1;
	bool joinOpen() const;
	/// the host's choice (JoinPolicy), when it made one: it replaces the settings server.allowJoin and server.allowRejoin
	std::optional<bool> joinPolicy;
	std::optional<bool> rejoinPolicy;
	void answerJoin(const std::shared_ptr<GameConnection> & host, const JoinRequestAnswer & answer);
	/// S764M: a player has mods of the same version as the host's with other rule files: the player and the host are told which, once for each player and game
	void compareModFiles(const std::shared_ptr<GameConnection> & player, const ModFilesOfPlayer & theirs);
	/// the players (GameConnection::uuid) whose mods were compared, or who came back to their seat and heard it before
	std::set<std::string> modFilesCompared;
	/// S611: seats whose player dropped and that wait for the host's choice or for the player (the name the player had)
	std::map<PlayerColor, std::string> droppedSeats;
	void answerSeatDropped(const std::shared_ptr<GameConnection> & host, const SeatDroppedAnswer & answer);
	/// S611, S239: the seats that wait for their player and whose battle an AI on the host's connection fights (AiTakeOver::battleOnly). It leaves the seat as
	/// soon as the battle and what it asks are over; it is never given a turn. Looked at with the timers, and when a player drops or a battle ends
	std::set<PlayerColor> battleStandIns;
	void updateBattleStandIns(bool justDropped = false);
	/// S704: an observer's pause, step or speed, or a new bar asking what they are (DmbObserverPause::mayPause and maySetSpeed say who may change them); then every connection is told the state
	void applyObserverControl(const std::shared_ptr<GameConnection> & from, const ObserverControl & control);
	void computerTakesSeat(const PlayerColor & seat);
	/// S751: nobody plays the seat from now on (Host Controls, or the question about a player who dropped); a computer that played it lets go
	void makeSeatInactive(const std::shared_ptr<GameConnection> & host, const PlayerColor & seat);
	/// S751: the seat is played again, by a computer or a person: its mark goes, and a game that stood still goes on
	void wakeSeat(const PlayerColor & seat);
	/// S751: an inactive seat owes nobody an answer and holds no turn: open questions are answered with the first choice, and a turn it is in ends. A battle
	/// goes to the host's stand-in first (updateBattleStandIns). Looked at with the timers
	void settleInactiveSeats();

	/// Drops lobby state that refers to entities of the game library, keeps options that do not
	void resetLobbyForReload();
public:
	/// DMB: what somebody who is about to join is shown first (LobbyQueryState): the mods and who is here
	LobbyModsCheck describeLobby() const;

	/// S611: the host's !waiting: the question about every seat that waits is asked again
	void askAboutDroppedSeats() override;
	void tellHost(const MetaString & text) override;
	void nobodyIsLeftToPlay() override;
private:
	void assignSeat(const std::shared_ptr<GameConnection> & host, const AssignSeat & assign);
	/// S009: seats the host gave to watching clients that have not answered yet
	std::map<GameConnectionID, PlayerColor> seatOffers;
	void answerSeatOffer(const std::shared_ptr<GameConnection> & watcher, const PlayerColor & seat, bool accept);
	/// a computer plays the seat, it is still in the game, and no battle is going on: a person can take it
	bool seatCanBeTaken(const PlayerColor & seat) const;
	/// the seat is `person`'s from now on; the host's AI that played it lets go
	void personTakesSeat(const PlayerColor & seat, PlayerConnectionID person);
	/// the running game sent to one connection: the lobby state as a loaded game, then the game state
	void sendRunningGame(const std::shared_ptr<GameConnection> & connection);
	void tellOne(const std::shared_ptr<GameConnection> & connection, const MetaString & text);
	std::map<GameConnectionID, std::string> connectionSecrets;
	std::map<std::string, std::vector<PlayerColor>> rejoinSeats;
	/// DMB (Q1225B): whom each kept seat waits for, by the name on it
	std::map<std::string, std::map<PlayerColor, std::string>> rejoinSeatNames;
	/// DMB (Q1225B): a new game begins: a seat stays kept only when it waits in this game for the same player
	void forgetSeatsOfOtherGames();
	std::vector<PendingRejoin> pendingRejoin;
	void purgePendingRejoin();
	bool rejoinOpen() const;
	/// true when the message came from a connection that is waiting to come back (and was dealt with)
	bool handleRejoinPack(const std::shared_ptr<INetworkConnection> & connection, const std::vector<std::byte> & message);
	void rejoinConnected(const std::shared_ptr<GameConnection> & connection, const LobbyClientConnected & request, const std::string & secret);
public:
	/// DMB: hot join step 1. Gives the connection its secret (made on the first call) and sends it to that connection alone; the host gets none
	void sendRejoinSecretTo(GameConnectionID connectionID);
	/// DMB (S095 row 95.6, S757): a player whose game is another version is told so in one line and does not come in
	bool refuseOtherVersion(const std::shared_ptr<GameConnection> & connection, const LobbyClientConnected & request);
	uint16_t getPort() const override
	{
		return port;
	}

	bool isInLobby() const override;

	// IGameServer impl
	void setState(EServerState value) override;
	EServerState getState() const override;
	bool isPlayerHost(const PlayerColor & color) const override;
	bool hasPlayerAt(PlayerColor player, GameConnectionID connectionID) const override;
	/// DMB (S236): the seats whose stand-in AI on the host's connection let go to their returning player (AiTakeOver take=false), until a stand-in takes them again
	std::set<PlayerColor> seatsHandedBack;
	bool seatHandedBackFrom(const PlayerColor & player, GameConnectionID connectionID) const override;
	bool hasBothPlayersAtSameConnection(PlayerColor left, PlayerColor right) const override;
	void applyPack(CPackForClient & pack) override;
	void sendPack(CPackForClient & pack, GameConnectionID connectionID) override;
	/// DMB (S170, K November 12th: "I was defeated and so it just ripped Meg out of the game (she wasn't defeated yet)"): when the game is over the server keeps
	/// its connections until the clients leave (the host leaving still ends it, clientDisconnected); stock stops the network at once, and a guest still reading
	/// the game's last packs lost them (it saw the connection drop instead of its own defeat or victory)
	void endGameWhenClientsLeave() override;
	bool gameHasEnded() const override { return gameEnded; }
	bool gameEnded = false;

	/// DMB: a chat line goes only where its channel reaches (DmbChatRouting.h); the line is stamped with the channel it went out on
	void sendChatMessage(PlayerMessageClient & pack, GameConnectionID senderConnection, EChatChannel requested);
	bool canSaveGame() const override;
	void applyPackAfter(CPackForClient & pack, const std::function<void()> & taskBeforeApply) override;

	/// List of all active connections
	std::vector<std::shared_ptr<GameConnection>> activeConnections;

	/// DMB (K, October 9th): the host's last LobbyGuiAction, told to a client that joins after it
	std::shared_ptr<LobbyGuiAction> lastGuiAction;
	std::shared_ptr<LobbyGuiAction> lastGeneratorAction; // the last OPEN_GENERATOR that carried settings
	void replayLobbyView(GameConnectionID clientId);

	/// Last list requested by the host, sent again after files are deleted
	std::optional<LobbyRequestScenarioList> lastScenarioListRequest;

	/// Heroes and battlefield of battle-only mode, last sent by a client
	std::shared_ptr<BattleOnlyModeStartInfo> battleOnlyModeStartInfo;

	uint16_t prepare(bool connectToLobby, bool listenForConnections);

	// INetworkListener impl
	void onDisconnected(const std::shared_ptr<INetworkConnection> & connection, const std::string & errorMessage) override;
	void onPacketReceived(const std::shared_ptr<INetworkConnection> & connection, const std::vector<std::byte> & message) override;
	void onNewConnection(const std::shared_ptr<INetworkConnection> &) override;
	void onTimer() override;

	std::shared_ptr<CGameHandler> gh;

	CVCMIServer(uint16_t port, bool runByClient, std::unique_ptr<IServerLibraryReloader> libraryReloader);
	~CVCMIServer();

	void run();

	bool wasStartedByClient() const;
	bool prepareToStartGame();
	/// S323: each computer seat named after its adventure AI ("Nullkiller 2", "OmniAI"), where stock says "Computer"
	void nameComputerSeats();
	void prepareToRestart();
	/// DMB (S611): the settings a restart begins with: those of the game's start, each seat with the person who has it now
	StartInfo startInfoForRestart(const StartInfo & atStart);
	/// DMB (S611): asks the host about each seat of the game that just started whose player is gone (a restart after a drop), as after the drop itself
	void askAboutSeatsWithoutPlayer();
	void startGameImmediately();
	uint16_t startAcceptingIncomingConnections(bool listenForConnections);

	void threadHandleClient(std::shared_ptr<GameConnection> c);

	void announcePack(CPackForLobby & pack);

	void announceTxt(const MetaString & txt, const std::string & playerName = "System");
	void announceTxt(const std::string & txt, const std::string & playerName = "System");

	void setPlayerConnectedId(PlayerSettings & pset, PlayerConnectionID player) const;
	void updateStartInfoOnMapChange(std::shared_ptr<CMapInfo> mapInfo, std::shared_ptr<CMapGenOptions> mapGenOpt = {});

	/// Replaces game library with a library of provided mods, as "mods" section of scenario metadata. Clients reload theirs on LobbyReloadMods.
	/// Returns false if the library is unchanged, after the reason is shown to the host. Disconnects the host if it has reloaded its library while this server has not
	bool reloadLibrary(const JsonNode & mods, bool exact, const std::string & selectedFile, const std::shared_ptr<GameConnection> & host);

	void clientConnected(std::shared_ptr<GameConnection> c, const std::vector<std::string> & names, const std::string & uuid, EStartMode mode);
	void clientDisconnected(std::shared_ptr<GameConnection> c);

	void announceMessage(const MetaString & txt);
	void announceMessage(const std::string & txt);

	void handleReceivedPack(std::shared_ptr<GameConnection> connection, CPackForLobby & pack);

	void updateAndPropagateLobbyState();

	INetworkHandler & getNetworkHandler();
	INetworkServer & getNetworkServer();

	// Work with LobbyInfo
	void setPlayer(PlayerColor clickedColor);
	void setPlayerName(PlayerColor player, const std::string & name);
	void setPlayerHandicap(PlayerColor player, Handicap handicap);
	void optionNextHero(PlayerColor player, int dir); //dir == -1 or +1
	void optionSetHero(PlayerColor player, HeroTypeID id);
	HeroTypeID nextAllowedHero(PlayerColor player, HeroTypeID id, int direction);
	bool canUseThisHero(PlayerColor player, HeroTypeID ID);
	std::vector<HeroTypeID> getUsedHeroes();
	void optionNextBonus(PlayerColor player, int dir); //dir == -1 or +1
	void optionSetBonus(PlayerColor player, PlayerStartingBonus id);
	void optionNextCastle(PlayerColor player, int dir); //dir == -1 or +
	void optionSetCastle(PlayerColor player, FactionID id);

	// Campaigns
	/// Selects campaign and its first available scenario, or its current scenario if it can still be played
	void setCampaign(std::shared_ptr<CampaignState> campaign);
	void setCampaignMap(CampaignScenarioID mapId);
	void setCampaignBonus(int bonusId);

	PlayerConnectionID getIdOfFirstUnallocatedPlayer() const;

	void multiplayerWelcomeMessage();
	void startDiscoveryListener();
	void stopDiscoveryListener();
};
