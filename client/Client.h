/*
 * Client.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include <memory>
#include <vcmi/Environment.h>

#include "../lib/callback/IClient.h"
#include "../lib/callback/CGameInfoCallback.h"
#include "../lib/ConditionalWait.h"
#include "../lib/ResourceSet.h"


struct CPackForClient;
struct CPackForServer;
class StatisticDataSet;
class IBattlePacksReceiver;
class CBattleGameInterface;
class CGameInterface;
class BattleAction;
class BattleInfo;
struct BankConfig;
class CCallback;
class CBattleCallback;

namespace events
{
	class EventBus;
}

class CClient;
class CBaseForCLApply;

template<typename T>
class ThreadSafeVector
{
	using TLock = std::unique_lock<std::mutex>;
	std::vector<T> items;
	std::mutex mx;
	std::condition_variable cond;
	std::atomic<bool> isTerminating = false;

public:
	void requestTermination()
	{
		isTerminating = true;
		clear();
	}

	void clear()
	{
		TLock lock(mx);
		items.clear();
		cond.notify_all();
	}

	void pushBack(const T & item)
	{
		assert(!isTerminating);

		TLock lock(mx);
		items.push_back(item);
		cond.notify_all();
	}

	void waitWhileContains(const T & item)
	{
		TLock lock(mx);
		// DMB (S764, H1): a computer player's request sent just after requestTermination() is put on the emptied list and nobody answers it: without a look at
		// isTerminating it waited for ever, and closing the game waited for that computer player
		cond.wait(lock, [this, &item](){ return isTerminating || !vstd::contains(items, item);});

		if (isTerminating)
			throw TerminationRequestedException();
	}

	bool tryRemovingElement(const T & item) //returns false if element was not present
	{
		assert(!isTerminating);

		TLock lock(mx);
		auto itr = vstd::find(items, item);
		if(itr == items.end()) //not in container
		{
			return false;
		}

		items.erase(itr);
		cond.notify_all();
		return true;
	}
};

class CPlayerEnvironment : public Environment
{
public:
	PlayerColor player;
	CClient * cl;
	std::shared_ptr<CCallback> mainCallback;

	CPlayerEnvironment(PlayerColor player_, CClient * cl_, std::shared_ptr<CCallback> mainCallback_);
	const Services * services() const override;
	const BattleCb * battle(const BattleID & battle) const override;
	const GameCb * game() const override;
};

/// Complete set of gameplay state that CClient operates on.
/// Swapped out as a whole while a replay is being shown, so that the live game is left untouched.
struct ClientSession
{
	std::shared_ptr<CGameState> gamestate;
	std::map<PlayerColor, std::shared_ptr<CGameInterface>> playerint;
	std::map<PlayerColor, std::shared_ptr<CBattleGameInterface>> battleints;
	std::map<PlayerColor, std::vector<std::shared_ptr<IBattlePacksReceiver>>> additionalBattleInts;
	std::map<PlayerColor, std::shared_ptr<CBattleCallback>> battleCallbacks;
	std::map<PlayerColor, std::shared_ptr<CPlayerEnvironment>> playerEnvironments;
	std::set<PlayerColor> advInterfaceReadySent;
};

/// Class which handles client - server logic
class CClient : public Environment, public IClient, public ClientSession
{
	int requestCounter = 1;

	/// DMB (S002, S323): the AIs the host's settings or the seats chose that cannot play here, each with the seats it was for and what plays
	/// them instead; shown to the host in one window once the interfaces are made
	struct AIReplaced
	{
		std::string wanted;
		std::string instead;
		int why = 0;
		std::vector<PlayerColor> seats;
		bool battle = false;
	};
	mutable std::vector<AIReplaced> aiReplaced;
	void noteAIReplaced(const AIReplaced & what, const std::string & detail) const;

public:
	/// Opens that window when there is something to tell and the map is on the screen. Called where the map takes the place of every open window at
	/// the start of a game: a window opened before that is gone before anyone sees it
	void showAIReplaced() const;

	/// DMB: the battles a watching client shows, decided when each one begins: the observer bar's Battles switch may change between battles, and a battle that began
	/// unseen must end unseen (its end would otherwise reach a spectator that was never told it began)
	std::set<BattleID> spectatedBattles;
	bool spectatesBattle(const BattleID & battleID) const { return spectatedBattles.count(battleID) != 0; }

	std::unique_ptr<BattleAction> currentBattleAction;

	CClient();
	~CClient();

	const Services * services() const override;
	const BattleCb * battle(const BattleID & battle) const override;
	const GameCb * game() const override;

	std::shared_ptr<CGameState> gameStatePtr() { return gamestate; }
	CGameState & gameState() { return *gamestate; }
	const CGameState & gameState() const { return *gamestate; }
	IGameInfoCallback & gameInfo();

	void newGame(std::shared_ptr<CGameState> gameState);
	void loadGame(std::shared_ptr<CGameState> gameState);

	void endNetwork();
	void finishGameplay();
	void endGame();

	void initMapHandler();
	void initPlayerEnvironments();
	void initPlayerInterfaces();
	/// DMB (October 31st): the seat of a player who left is played by an AI from this client, the host's, until the player comes back (AiTakeOver)
	/// battleOnly: the AI fights the seat's battle and gets no turn (AiTakeOver::battleOnly); a later take-over without it makes it play the seat
	void takeOverByAI(PlayerColor color, bool battleOnly = false);
	bool fightsOnly(PlayerColor color) const { return battleStandIns.count(color) != 0; }
	void releaseAI(PlayerColor color);
	/// DMB hot join: the seats this client plays with an AI (the host's), which the host may give to a newcomer
	std::vector<PlayerColor> aiSeats();
	std::map<PlayerColor, std::string> seatsWaiting; // S611, S009: on the host, the seats that wait for a player who dropped, and that player's name
	/// DMB (S611, S170): an AI here plays this seat, or fights its battle, for a player of another PC who left: its victory or defeat is not this PC's player's
	bool playsForSomebodyWhoLeft(PlayerColor color) const { return seatsOfPlayersWhoLeft.count(color) != 0; }
	std::set<PlayerColor> seatsOfPlayersWhoLeft; // from takeOverByAI until releaseAI
	/// DMB (S611): the host's open questions about players who are gone (name, whether in a battle). The map clears every window when it comes up at a game's start,
	/// so they are shown again then
	std::map<PlayerColor, std::pair<std::string, bool>> seatQuestions;
	void showSeatQuestions() const;
	std::set<PlayerColor> battleStandIns; // S611: seats that wait for their player while an AI here fights their battle

	/// DMB (S170, November 12th: "I was defeated and so it just ripped a player out of the game (she wasn't defeated yet)"): the seat of this client's only human, defeated
	/// while a human on another PC still played. Stock ends a client's game when its last human is defeated, and the host leaving ends the game for everyone
	/// (CVCMIServer::clientDisconnected), so the host stays and watches (DMB's observer mode) until no human on another PC plays; then its game ends as stock's does
	std::optional<PlayerColor> watchingAfterDefeat;
	/// the game ended while this host watched: its statistics for the high scores, kept while another PC is still connected (its player reading its own
	/// defeat or victory); the watcher's game ends when that PC has left (CServerHandler::endWatchedGame)
	std::shared_ptr<StatisticDataSet> watchEndStatistic;
	/// a player in the game who is human and is not played from this client (neither this client's own human nor an AI it runs for a seat whose player left)
	bool humanPlaysElsewhere() const;
	/// the defeat of `defeated` would end this client's game and with it the game of a human on another PC: this client hosts, `defeated` is its only human,
	/// and a human elsewhere still plays
	bool hostStaysToWatch(PlayerColor defeated) const;
	/// the host's only human is defeated: this client turns into a watcher and the game goes on for the others
	void watchAfterDefeat(PlayerColor defeated);
	/// DMB: the watching settings DMB turns on for one game (no seat on this client, or a defeated host who stays), put back as they were when that game ends
	static void startDmbWatching();
	static void endDmbWatching();
	std::string aiNameForPlayer(const PlayerSettings & ps, bool battleAI, bool alliedToHuman) const; //empty means no AI -> human
	std::string aiNameForPlayer(bool battleAI, bool alliedToHuman) const;
	void installNewPlayerInterface(std::shared_ptr<CGameInterface> gameInterface, PlayerColor color, bool battlecb = false);
	void installNewBattleInterface(std::shared_ptr<CBattleGameInterface> battleInterface, PlayerColor color, bool needCallback = true);

	//Set of metrhods that allows adding more interfaces for this player that'll receive game event call-ins.
	void registerBattleInterface(std::shared_ptr<IBattlePacksReceiver> battleEvents, PlayerColor color);
	void unregisterBattleInterface(std::shared_ptr<IBattlePacksReceiver> battleEvents, PlayerColor color);

	ThreadSafeVector<int> waitingRequest;

	/// DMB (S236, 11-15: "A PLAYER GOT EJECTED, IT TRIED TO REJOIN HIM AUTOMATICALLY, BUT CRASHED MY CLIENT"): the seat each sent request is for, and the seats
	/// whose stand-in AI is letting go (releaseAI). A request of such a seat ends its wait with TerminationRequestedException, as stock's finishGameplay ends
	/// every wait at a game's end, so the AI's turn thread returns before its interface is destroyed. Before this the network thread destroyed the AI while the
	/// AI's turn thread waited for an answer only that network thread could deliver: the host's client froze
	std::mutex requestSeatsMutex;
	std::map<int, PlayerColor> requestSeats;
	std::set<int> droppedRequests;
	std::set<PlayerColor> releasingSeats;
	void requestAnswered(int requestID);
	/// While set, this client only observes a replay and must not send anything to the server
	std::atomic<bool> observerMode = false;

	void handlePack(CPackForClient & pack); //applies the given pack and deletes it

	/// Applies the pack on gamestate only, without notifying any interface.
	/// Used by the replay system to fast-forward to the turn that shall be shown.
	/// Just like handlePack(), the caller must already hold the interface mutex.
	void applyPackSilently(CPackForClient & pack);

	/// Replaces the entire gameplay state of this client and returns the previous one
	ClientSession swapSession(ClientSession replacement);

	/// Creates a callback and a human interface for a single player of the currently installed gamestate.
	/// Unlike initPlayerInterfaces() this never creates any AI and never talks to the server.
	void installObserverInterface(PlayerColor color);

	/// Adds a human interface that only watches the game, without owning any player.
	/// Requires session/spectate to be set, see CClient::battleStarted().
	void installSpectatorInterface();
	void removeSpectatorInterface();

	/// Starts a turn on this client only, without asking the server for one.
	void giveTurnLocally(PlayerColor color);

	/// The gosolo cheat: hands every human player on this client to an AI, showing as much of the
	/// game as the mode asks for, or gives control back. Expects the interface mutex to be held, and
	/// must not be called from a netpack visitor - it replaces the very interfaces those iterate over.
	void toggleAiSolo(EAiSoloMode mode, bool ownVision = false);

	int sendRequest(const CPackForServer & request, PlayerColor player, bool waitTillRealize) override; //returns ID given to that request
	std::optional<BattleAction> makeSurrenderRetreatDecision(PlayerColor player, const BattleID & battleID, const BattleStateInfoForRetreat & battleState) override;

	void battleStarted(const BattleID & battle);
	void battleFinished(const BattleID & battleID);
	void startPlayerBattleAction(const BattleID & battleID, PlayerColor color);

	friend class CCallback; //handling players actions
	friend class CBattleCallback; //handling players actions

	void removeGUI() const;

private:
	std::optional<PlayerColor> findPlayerColorForSpectatorInterface() const;
};
