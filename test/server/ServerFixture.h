/*
 * ServerFixture.h, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#pragma once

#include "../../server/CGameHandler.h"
#include "../../server/CVCMIServer.h"

#include "../../lib/CPlayerState.h"
#include "../../lib/GameLibrary.h"
#include "../../lib/StartInfo.h"
#include "../../lib/entities/faction/CTownHandler.h"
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

namespace ServerTest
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
	bool closed = false;

	void sendPacket(const std::vector<std::byte> & message) override { received.push_back(message); }
	void setAsyncWritesEnabled(bool on) override {}
	void close() override { closed = true; }

	void send(CVCMIServer & server, const CPack & pack)
	{
		const auto wire = std::make_shared<Client>();
		GameConnection(wire).sendPack(pack);
		server.onPacketReceived(shared_from_this(), wire->received.at(0));
	}

	/// what was sent of this kind since the last forget()
	template<typename Pack>
	std::vector<std::unique_ptr<Pack>> packs()
	{
		std::vector<std::shared_ptr<CGameState>> games; // what is sent in a game is read with that game, as a client does
		GameConnection reader(weak_from_this());
		std::vector<std::unique_ptr<Pack>> result;
		for(size_t i = 0; i < received.size(); ++i)
		{
			auto pack = reader.retrievePack(received[i]); // also the forgotten ones: a later message refers to texts of the earlier ones
			if(const auto * start = dynamic_cast<const LobbyStartGame *>(pack.get()))
			{
				reader.setCallback(*start->initializedGameState);
				games.push_back(start->initializedGameState);
			}
			if(i >= forgotten && dynamic_cast<Pack *>(pack.get()))
				result.emplace_back(static_cast<Pack *>(pack.release()));
		}
		return result;
	}

	template<typename Pack>
	int count() { return static_cast<int>(packs<Pack>().size()); }

	/// the notices shown in a window (LobbyShowMessage), one after the other
	std::string shown()
	{
		std::string result;
		for(const auto & message : packs<LobbyShowMessage>())
			result += message->message.toString() + "\n";
		return result;
	}

	void forget() { forgotten = received.size(); }
};

/// A server with a host (Red) and a guest (Blue)
class TwoPlayers : public ::testing::Test
{
protected:
	std::shared_ptr<Client> host = std::make_shared<Client>();
	std::shared_ptr<Client> guest = std::make_shared<Client>();
	std::shared_ptr<Client> third = std::make_shared<Client>(); // in the lobby only when a third name is given
	std::unique_ptr<CVCMIServer> server;

	void SetUp() override { startServer({"Host", "Guest"}); }

	/// a server with these people in its lobby, the first of them the host; they come in as a client does, so they get their numbers from the server
	void startServer(const std::vector<std::string> & people)
	{
#ifdef _WIN32
		_putenv_s("DMB_NO_LAN_DISCOVERY", "1");
#else
		setenv("DMB_NO_LAN_DISCOVERY", "1", 1);
#endif
		server = std::make_unique<CVCMIServer>(0, true);
		for(size_t i = 0; i < people.size(); ++i)
		{
			const auto & client = i == 0 ? host : i == 1 ? guest : third;
			server->onNewConnection(client);
			LobbyClientConnected request;
			request.uuid = "program " + std::to_string(i);
			request.names = {people[i]};
			request.mode = EStartMode::NEW_GAME;
			request.version = DMB_JOINING_VERSION;
			client->send(*server, request);
		}
		host->forget();
		guest->forget();
		third->forget();

		server->mi = std::make_shared<CMapInfo>();
		server->mi->mapHeader = std::make_unique<CMapHeader>();
	}
};

/// A running game on a random map: Red the host, Blue the guest and, when asked for, a computer in Tan's place. It needs the whole library, the original game's data included
class RunningGame : public TwoPlayers
{
protected:
	int computers = 0;
	bool thirdPerson = false; // Tan is a person's in place of the computer's; that person leaves as the game begins

	void SetUp() override
	{
		if(LIBRARY->townh->objects.empty())
			GTEST_SKIP() << "no original game data";
		TwoPlayers::SetUp();

		StartInfo start;
		start.mode = EStartMode::NEW_GAME;
		start.mapGenOptions = std::make_shared<CMapGenOptions>();
		for(int i = 0; i < 2 + computers; ++i)
			start.playerInfos[PlayerColor(i)].color = PlayerColor(i);
		start.playerInfos[PlayerColor(0)].name = "Host";
		start.playerInfos[PlayerColor(0)].connectedPlayerIDs = {HOST_PLAYER};
		start.playerInfos[PlayerColor(1)].name = "Guest";
		start.playerInfos[PlayerColor(1)].connectedPlayerIDs = {GUEST_PLAYER};
		if(thirdPerson)
		{
			start.playerInfos[PlayerColor(2)].name = "Third";
			start.playerInfos[PlayerColor(2)].connectedPlayerIDs = {static_cast<PlayerConnectionID>(3)};
		}
		auto & map = *start.mapGenOptions;
		map.setWidth(CMapHeader::MAP_SIZE_MIDDLE);
		map.setHeight(CMapHeader::MAP_SIZE_MIDDLE);
		map.setLevels(1);
		map.setHumanOrCpuPlayerCount(2 + computers);
		map.setCompOnlyPlayerCount(0);
		for(const auto & [color, seat] : start.playerInfos)
			map.setPlayerTypeForStandardPlayer(color, seat.connectedPlayerIDs.empty() ? EPlayerType::AI : EPlayerType::HUMAN);
		map.setWaterContent(EWaterContent::NONE);
		if(!computers)
		{
			map.setMapTemplate("vcmi:2SM0k"); // two start places; on the smallest size the generator sometimes leaves a player without a town
			ASSERT_NE(map.getMapTemplate(), nullptr);
		}
		server->si = std::make_shared<StartInfo>(start);
		ASSERT_TRUE(server->prepareToStartGame()) << host->shown();
		server->startGameImmediately();
		host->forget();
		guest->forget();
	}

	std::string secretOfTheGuest()
	{
		server->sendRejoinSecretTo(GUEST);
		const auto sent = guest->packs<RejoinSecret>();
		return sent.empty() ? std::string() : sent.back()->secret;
	}

	/// the program started again (or the same one) takes the seat back; the connection it comes on
	std::shared_ptr<Client> comeBack(const std::string & secret, const std::string & uuid)
	{
		auto back = std::make_shared<Client>();
		server->onNewConnection(back);
		RejoinProof proof;
		proof.secret = secret;
		back->send(*server, proof);
		LobbyClientConnected request;
		request.uuid = uuid;
		request.names = {"Guest"};
		request.mode = EStartMode::LOAD_GAME;
		request.version = DMB_JOINING_VERSION;
		back->send(*server, request);
		RejoinAnswer yes;
		yes.accept = true;
		back->send(*server, yes);
		return back;
	}
};
}
