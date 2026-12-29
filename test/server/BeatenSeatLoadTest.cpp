/*
 * BeatenSeatLoadTest.cpp, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#include "StdInc.h"

#include "ServerFixture.h"

#include "../../lib/filesystem/Filesystem.h"

#include "../../lib/filesystem/ResourcePath.h"
#include "../../lib/gameState/GameStatistics.h"
#include "../../lib/mapping/CMapService.h"

namespace
{
using namespace ServerTest;

const PlayerColor RED = PlayerColor(0);
const PlayerColor BLUE = PlayerColor(1);
const std::string SAVE = "Saves/BeatenSeatLoadTest";

/// Red the host, Blue the guest, Tan a computer, so that the game goes on when one person is beaten
class BeatenSeat : public RunningGame
{
protected:
	void SetUp() override
	{
		computers = 1;
		RunningGame::SetUp();
	}

	void TearDown() override
	{
		const ResourcePath save(SAVE, EResType::SAVEGAME);
		if(CResourceHandler::get()->existsResource(save))
			boost::filesystem::remove(*CResourceHandler::get()->getResourceName(save));
	}

	void beat(const PlayerColor & seat)
	{
		PlayerCheated cheat;
		cheat.player = seat;
		cheat.losingCheatCode = true;
		server->gh->sendAndApply(cheat);
		server->gh->checkVictoryLossConditionsForPlayer(seat);
		ASSERT_TRUE(server->gh->gameState().getPlayerState(seat)->checkVanquished());
		ASSERT_FALSE(server->gameEnded);
	}

	/// the next evening: these people open the save in the lobby and the first of them, who hosts, presses Begin
	void load(const std::vector<std::string> & people)
	{
		server->gh->save(SAVE, PlayerColor::CANNOT_DETERMINE);
		host = std::make_shared<Client>();
		guest = std::make_shared<Client>();
		third = std::make_shared<Client>();
		startServer(people);

		auto save = std::make_shared<CMapInfo>();
		save->saveInit(ResourcePath(SAVE, EResType::SAVEGAME));
		server->updateStartInfoOnMapChange(save);
		host->send(*server, LobbyStartGame());
	}

	/// whom this PC is told are out of the game
	std::vector<PlayerColor> toldOut(Client & client)
	{
		std::vector<PlayerColor> result;
		for(const auto & end : client.packs<PlayerEndsGame>())
			result.push_back(end->player);
		return result;
	}

	PlayerConnectionID sits(const PlayerColor & seat)
	{
		const auto & ids = server->si->playerInfos.at(seat).connectedPlayerIDs;
		return ids.empty() ? PlayerConnectionID::PLAYER_AI : *ids.begin();
	}
};

/// three people, so that the lobby's order can give each of them another's seat
class BeatenSeatOfThree : public BeatenSeat
{
protected:
	void SetUp() override
	{
		thirdPerson = true;
		BeatenSeat::SetUp();
	}
};
}

TEST_F(BeatenSeat, aGameSavedAfterTheHostWasBeatenStartsAndTheHostHearsSo)
{
	beat(RED);
	load({"Host", "Guest"});
	ASSERT_EQ(server->getState(), EServerState::GAMEPLAY) << host->shown();
	EXPECT_EQ(sits(RED), HOST_PLAYER);
	EXPECT_EQ(sits(BLUE), GUEST_PLAYER);
	EXPECT_EQ(toldOut(*host), std::vector<PlayerColor>{RED});
	EXPECT_EQ(toldOut(*guest), std::vector<PlayerColor>());
}

TEST_F(BeatenSeat, somebodyStillPlayingKeepsTheirSeatWhenTheBeatenPlayerIsAway)
{
	beat(RED);
	load({"Guest"}); // the lobby seats them on Red, the first colour
	ASSERT_EQ(server->getState(), EServerState::GAMEPLAY) << host->shown();
	EXPECT_EQ(sits(BLUE), HOST_PLAYER);
	EXPECT_EQ(sits(RED), PlayerConnectionID::PLAYER_AI);
	EXPECT_TRUE(server->gh->gameState().getPlayerState(BLUE)->human);
	EXPECT_EQ(toldOut(*host), std::vector<PlayerColor>());
}

TEST_F(BeatenSeat, withNobodyLeftToPlayTheSeatIsNamed)
{
	beat(RED);
	load({"Host"});
	EXPECT_EQ(server->getState(), EServerState::LOBBY);
	const std::string shown = host->shown();
	EXPECT_NE(shown.find("is out of the game"), std::string::npos) << shown;
	EXPECT_NE(shown.find("Click a seat"), std::string::npos) << shown;
}

// the number of a player who left stays on the seat; beaten since then, it stopped the quick load on a loading screen
TEST_F(BeatenSeat, aBeatenSeatWhosePlayerLeftDoesNotStopAQuickLoad)
{
	server->onDisconnected(guest, "");
	beat(BLUE);
	server->gh->save(SAVE, PlayerColor::CANNOT_DETERMINE);
	host->forget();
	LobbyQuickLoadGame quick;
	quick.saveFilePath = SAVE;
	host->send(*server, quick);
	host->send(*server, LobbyPrepareStartGame());
	host->send(*server, LobbyStartGame());
	EXPECT_EQ(server->getState(), EServerState::GAMEPLAY) << host->shown();
	EXPECT_EQ(host->count<LobbyStartGame>(), 1);
}

TEST_F(BeatenSeat, somebodyWhoseNameIsOnNoSeatIsNotToldTheyAreBeatenOnAGuess)
{
	beat(RED);
	load({"Stranger"});
	EXPECT_EQ(server->getState(), EServerState::LOBBY);
	const std::string shown = host->shown();
	EXPECT_NE(shown.find("which seat is whose"), std::string::npos) << shown;
}

// the lobby puts the first on Red and the second on Blue, which is the first one's kingdom
TEST_F(BeatenSeatOfThree, eachGetsTheirOwnSeatWhenTheBeatenPlayerIsAway)
{
	beat(RED);
	load({"Guest", "Third"});
	ASSERT_EQ(server->getState(), EServerState::GAMEPLAY) << host->shown();
	EXPECT_EQ(sits(RED), PlayerConnectionID::PLAYER_AI);
	EXPECT_EQ(sits(BLUE), HOST_PLAYER);
	EXPECT_EQ(sits(PlayerColor(2)), GUEST_PLAYER);
	EXPECT_EQ(toldOut(*host), std::vector<PlayerColor>());
	EXPECT_EQ(toldOut(*guest), std::vector<PlayerColor>());
}

TEST_F(BeatenSeatOfThree, theBeatenPlayerWhoComesLastGetsTheBeatenSeat)
{
	beat(RED);
	load({"Guest", "Third", "Host"});
	ASSERT_EQ(server->getState(), EServerState::GAMEPLAY) << host->shown();
	EXPECT_EQ(sits(RED), static_cast<PlayerConnectionID>(3));
	EXPECT_EQ(sits(BLUE), HOST_PLAYER);
	EXPECT_EQ(sits(PlayerColor(2)), GUEST_PLAYER);
	EXPECT_EQ(toldOut(*third), std::vector<PlayerColor>{RED});
	EXPECT_EQ(toldOut(*host), std::vector<PlayerColor>());
	EXPECT_EQ(toldOut(*guest), std::vector<PlayerColor>());
}
