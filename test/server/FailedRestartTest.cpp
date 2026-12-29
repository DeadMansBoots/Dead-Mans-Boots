/*
 * FailedRestartTest.cpp, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#include "StdInc.h"

#include "../../server/CGameHandler.h"
#include "../../server/CVCMIServer.h"

#include "../../lib/CPlayerState.h"
#include "../../lib/GameLibrary.h"
#include "../../lib/entities/faction/CTownHandler.h"
#include "../../lib/StartInfo.h"
#include "../../lib/callback/GameRandomizer.h"
#include "../../lib/gameState/CGameState.h"
#include "../../lib/mapping/CMapHeader.h"
#include "../../lib/mapping/CMapInfo.h"
#include "../../lib/networkPacks/DmbRejoin.h"
#include "../../lib/networkPacks/PacksForClient.h"
#include "../../lib/networkPacks/PacksForLobby.h"
#include "../../lib/networkPacks/PacksForServer.h"
#include "../../lib/rmg/CMapGenOptions.h"
#include "../../lib/serializer/GameConnection.h"

#include <cstdlib>

namespace
{
constexpr auto HOST = static_cast<GameConnectionID>(1);
constexpr auto GUEST = static_cast<GameConnectionID>(2);
constexpr auto HOST_PLAYER = static_cast<PlayerConnectionID>(1);
constexpr auto GUEST_PLAYER = static_cast<PlayerConnectionID>(2);

/// One player's PC as the server sees it: keeps what it is sent
class Client final : public INetworkConnection, public std::enable_shared_from_this<Client>
{
	std::vector<std::vector<std::byte>> received;
	size_t forgotten = 0;

public:
	std::string lastMessage; // of the last count<LobbyShowMessage>()

	void sendPacket(const std::vector<std::byte> & message) override { received.push_back(message); }
	void setAsyncWritesEnabled(bool on) override {}
	void close() override {}

	void send(CVCMIServer & server, const CPack & pack)
	{
		const auto wire = std::make_shared<Client>();
		GameConnection(wire).sendPack(pack);
		server.onPacketReceived(shared_from_this(), wire->received.at(0));
	}

	template<typename Pack>
	int count()
	{
		std::vector<std::shared_ptr<CGameState>> games; // what is sent in a game is read with that game, as a client does
		GameConnection reader(weak_from_this());
		int result = 0;
		for(size_t i = 0; i < received.size(); ++i)
		{
			auto pack = reader.retrievePack(received[i]); // also the forgotten ones: a later message refers to texts of the earlier ones
			if(const auto * start = dynamic_cast<const LobbyStartGame *>(pack.get()))
			{
				reader.setCallback(*start->initializedGameState);
				games.push_back(start->initializedGameState);
			}
			if(i < forgotten || !dynamic_cast<const Pack *>(pack.get()))
				continue;
			++result;
			if(const auto * told = dynamic_cast<const LobbyShowMessage *>(pack.get()))
				lastMessage = told->message.toString();
		}
		return result;
	}

	void forget() { forgotten = received.size(); }

	/// what the game's client does when it hears that the game is restarted or loaded: it leaves its game and asks for the start (only the host's counts)
	void followToNextGame(CVCMIServer & server)
	{
		if(count<LobbyRestartGame>() + count<LobbyQuickLoadGame>() == 0)
			return;
		send(server, LobbyPrepareStartGame());
		send(server, LobbyStartGame());
	}
};

/// A server with a host (Red) and a guest (Blue)
class TwoPlayers : public ::testing::Test
{
protected:
	std::shared_ptr<Client> host = std::make_shared<Client>();
	std::shared_ptr<Client> guest = std::make_shared<Client>();
	std::unique_ptr<CVCMIServer> server;

	void SetUp() override
	{
#ifdef _WIN32
		_putenv_s("DMB_NO_LAN_DISCOVERY", "1");
#else
		setenv("DMB_NO_LAN_DISCOVERY", "1", 1);
#endif
		server = std::make_unique<CVCMIServer>(0, true);
		server->onNewConnection(host);
		server->onNewConnection(guest);
		server->activeConnections.at(0)->connectionID = HOST;
		server->activeConnections.at(1)->connectionID = GUEST;
		server->hostClientId = HOST;
		server->playerNames[HOST_PLAYER] = ClientPlayer{HOST, "Host"};
		server->playerNames[GUEST_PLAYER] = ClientPlayer{GUEST, "Guest"};

		server->mi = std::make_shared<CMapInfo>();
		server->mi->mapHeader = std::make_unique<CMapHeader>();
	}

	StartInfo randomMap() const
	{
		StartInfo start;
		start.mode = EStartMode::NEW_GAME;
		start.mapGenOptions = std::make_shared<CMapGenOptions>();
		start.playerInfos[PlayerColor(0)].color = PlayerColor(0);
		start.playerInfos[PlayerColor(0)].name = "Host";
		start.playerInfos[PlayerColor(0)].connectedPlayerIDs = {HOST_PLAYER};
		start.playerInfos[PlayerColor(1)].color = PlayerColor(1);
		start.playerInfos[PlayerColor(1)].name = "Guest";
		start.playerInfos[PlayerColor(1)].connectedPlayerIDs = {GUEST_PLAYER};
		return start;
	}
};

/// A running game on a map of a map generator that is not there any more, so the map cannot be made again
class FailedRestart : public TwoPlayers
{
protected:
	std::shared_ptr<CGameHandler> runningGame;

	void SetUp() override
	{
		TwoPlayers::SetUp();
		StartInfo start = randomMap();
		start.mapGenOptions->setExternalGenerator("no-such-generator");
		server->si = std::make_shared<StartInfo>(start);

		// the state of the running game needs no map here, only what it was started with
		const auto state = std::make_shared<CGameState>();
		state->preInit(LIBRARY);
		GameRandomizer randomizer(*state);
		Load::ProgressAccumulator progress;
		EXPECT_ANY_THROW(state->init(nullptr, &start, randomizer, progress));
		ASSERT_NE(state->getInitialStartInfo(), nullptr);
		runningGame = std::make_shared<CGameHandler>(*server, state);
		server->gh = runningGame;
		server->setState(EServerState::GAMEPLAY);
	}

	void expectTheGameGoesOn()
	{
		host->followToNextGame(*server);
		guest->followToNextGame(*server);

		EXPECT_EQ(server->getState(), EServerState::GAMEPLAY);
		EXPECT_EQ(server->gh, runningGame);
		EXPECT_EQ(server->si->mode, EStartMode::NEW_GAME);
		EXPECT_EQ(server->getAllClientPlayers(GUEST).count(PlayerColor(1)), 1);
		for(const auto & client : {host, guest})
		{
			// nobody has left the game, and everybody was told why it goes on
			EXPECT_EQ(client->count<LobbyRestartGame>(), 0);
			EXPECT_EQ(client->count<LobbyQuickLoadGame>(), 0);
			EXPECT_EQ(client->count<LobbyShowMessage>(), 1);
		}
		// a guest of any version opens a loading screen for a progress with the generator's stage
		EXPECT_EQ(guest->count<LobbyLoadProgress>(), 0);
	}
};

/// A running game on a random map of two players, which can be made again. This one needs the whole library, the original game's data included
class Restart : public TwoPlayers
{
protected:
	void SetUp() override
	{
		if(LIBRARY->townh->objects.empty())
			GTEST_SKIP() << "no original game data";
		TwoPlayers::SetUp();
		StartInfo start = randomMap();
		auto & map = *start.mapGenOptions;
		map.setWidth(CMapHeader::MAP_SIZE_MIDDLE);
		map.setHeight(CMapHeader::MAP_SIZE_MIDDLE);
		map.setLevels(1);
		map.setHumanOrCpuPlayerCount(2);
		map.setCompOnlyPlayerCount(0);
		for(const auto & [color, seat] : start.playerInfos)
			map.setPlayerTypeForStandardPlayer(color, EPlayerType::HUMAN);
		map.setWaterContent(EWaterContent::NONE);
		map.setMapTemplate("vcmi:2SM0k"); // two start places; on the smallest size the generator sometimes leaves a player without a town
		ASSERT_NE(map.getMapTemplate(), nullptr);
		server->si = std::make_shared<StartInfo>(start);
		ASSERT_TRUE(server->prepareToStartGame()) << (host->count<LobbyShowMessage>(), host->lastMessage);
		server->startGameImmediately();
		ASSERT_EQ(playersOnTurn(), std::set<PlayerColor>{PlayerColor(0)});
		host->forget();
		guest->forget();
	}

	std::set<PlayerColor> playersOnTurn() const { return server->gh->gameState().actingPlayers; }

	void endTurnOfHost()
	{
		EndTurn request;
		request.player = PlayerColor(0);
		host->send(*server, request);
	}
};
}

TEST_F(Restart, newGameReplacesTheRunningOne)
{
	const auto oldGame = server->gh;
	host->send(*server, LobbyRestartGame());

	EXPECT_NE(server->gh, nullptr);
	EXPECT_NE(server->gh, oldGame);
	EXPECT_EQ(server->getState(), EServerState::GAMEPLAY);
	EXPECT_EQ(playersOnTurn(), std::set<PlayerColor>{PlayerColor(0)});
	for(const auto & client : {host, guest})
	{
		// one step: the end of the old game and the start of the new one
		EXPECT_EQ(client->count<LobbyRestartGame>(), 1);
		EXPECT_EQ(client->count<LobbyStartGame>(), 1);
		EXPECT_EQ(client->count<LobbyShowMessage>(), 0);
	}

	// what the clients ask for when they leave the old game starts no second one
	const auto newGame = server->gh;
	host->followToNextGame(*server);
	guest->followToNextGame(*server);
	EXPECT_EQ(server->gh, newGame);
	EXPECT_EQ(guest->count<LobbyStartGame>(), 1);
}

TEST_F(Restart, requestOfTheOldGameIsNotOneOfTheNewGame)
{
	host->send(*server, LobbyRestartGame());
	endTurnOfHost(); // was on its way when the old game ended
	EXPECT_EQ(playersOnTurn(), std::set<PlayerColor>{PlayerColor(0)});

	host->followToNextGame(*server);
	endTurnOfHost();
	EXPECT_EQ(playersOnTurn(), std::set<PlayerColor>{PlayerColor(1)});
}

TEST_F(Restart, aClientTwoGamesBehindHasToLeaveBoth)
{
	host->send(*server, LobbyRestartGame());
	guest->send(*server, LobbyPrepareStartGame());
	server->prepareNextGame(server->startInfoForRestart(*server->gh->gameState().getInitialStartInfo())); // again, and the host has not left the first game yet
	server->startNextGame();

	host->send(*server, LobbyPrepareStartGame()); // the first game is left
	endTurnOfHost();
	EXPECT_EQ(playersOnTurn(), std::set<PlayerColor>{PlayerColor(0)});

	host->send(*server, LobbyPrepareStartGame());
	endTurnOfHost();
	EXPECT_EQ(playersOnTurn(), std::set<PlayerColor>{PlayerColor(1)});
}

TEST_F(FailedRestart, runningGameGoesOnWhenTheMapCannotBeMade)
{
	host->send(*server, LobbyRestartGame());
	expectTheGameGoesOn();
}

TEST_F(FailedRestart, itCanBeTriedAgain)
{
	host->send(*server, LobbyRestartGame());
	host->forget();
	guest->forget();
	host->send(*server, LobbyRestartGame());
	expectTheGameGoesOn();
}

TEST_F(FailedRestart, runningGameGoesOnWhenAQuickLoadIsRefused)
{
	// the save's mods are not all here
	server->mi->mapHeader->mods["no-such-mod"].name = "No such mod";
	LobbyQuickLoadGame load;
	load.saveFilePath = "Saves/Quicksave";
	host->send(*server, load);
	expectTheGameGoesOn();
}

// the client of the host asks for a start whenever it leaves a game; in a running game that must not begin another one
TEST_F(FailedRestart, startIsNotTakenInARunningGame)
{
	host->send(*server, LobbyPrepareStartGame());
	host->send(*server, LobbyStartGame());
	EXPECT_EQ(server->gh, runningGame);
	EXPECT_EQ(guest->count<LobbyPrepareStartGame>(), 0);
	EXPECT_EQ(guest->count<LobbyShowMessage>(), 0);
}

TEST_F(Restart, seatOfADroppedPlayerStillWaitsWhenTheRestartFails)
{
	server->onDisconnected(guest, "");
	host->forget();
	server->askAboutDroppedSeats();
	ASSERT_EQ(host->count<SeatDropped>(), 1);

	server->gh->gameState().getInitialStartInfo()->mapGenOptions->setExternalGenerator("no-such-generator");
	host->send(*server, LobbyRestartGame());
	EXPECT_EQ(host->count<LobbyShowMessage>(), 1);
	host->forget();
	server->askAboutDroppedSeats();
	EXPECT_EQ(host->count<SeatDropped>(), 1);
}
