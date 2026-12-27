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
#include "../../lib/StartInfo.h"
#include "../../lib/callback/GameRandomizer.h"
#include "../../lib/gameState/CGameState.h"
#include "../../lib/mapping/CMapHeader.h"
#include "../../lib/mapping/CMapInfo.h"
#include "../../lib/networkPacks/PacksForClient.h"
#include "../../lib/networkPacks/PacksForLobby.h"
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
		GameConnection reader(weak_from_this());
		int result = 0;
		for(size_t i = 0; i < received.size(); ++i)
		{
			const auto pack = reader.retrievePack(received[i]); // also the forgotten ones: a later message refers to texts of the earlier ones
			if(i >= forgotten && dynamic_cast<const Pack *>(pack.get()))
				++result;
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

/// A running game of a host (Red) and a guest (Blue) on a map of a map generator that is not there any more, so the map cannot be made again
class FailedRestart : public ::testing::Test
{
protected:
	std::shared_ptr<Client> host = std::make_shared<Client>();
	std::shared_ptr<Client> guest = std::make_shared<Client>();
	std::unique_ptr<CVCMIServer> server;
	std::shared_ptr<CGameHandler> runningGame;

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

		StartInfo start;
		start.mode = EStartMode::NEW_GAME;
		start.mapGenOptions = std::make_shared<CMapGenOptions>();
		start.mapGenOptions->setExternalGenerator("no-such-generator");
		start.playerInfos[PlayerColor(0)].color = PlayerColor(0);
		start.playerInfos[PlayerColor(0)].name = "Host";
		start.playerInfos[PlayerColor(0)].connectedPlayerIDs = {HOST_PLAYER};
		start.playerInfos[PlayerColor(1)].color = PlayerColor(1);
		start.playerInfos[PlayerColor(1)].name = "Guest";
		start.playerInfos[PlayerColor(1)].connectedPlayerIDs = {GUEST_PLAYER};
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
