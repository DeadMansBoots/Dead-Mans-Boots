/*
 * QuickLoadSeatTest.cpp, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#include "StdInc.h"

#include "ServerFixture.h"

#include "../../lib/filesystem/Filesystem.h"

namespace
{
using namespace ServerTest;

const PlayerColor BLUE = PlayerColor(1);
const std::string SAVE = "Saves/QuickLoadSeatTest";

class QuickLoad : public RunningGame
{
protected:
	std::string secret;

	void SetUp() override
	{
		RunningGame::SetUp();
		if(IsSkipped() || HasFatalFailure())
			return;
		secret = secretOfTheGuest();
		server->onDisconnected(guest, "");
	}

	void TearDown() override
	{
		const ResourcePath save(SAVE, EResType::SAVEGAME);
		if(CResourceHandler::get()->existsResource(save))
			boost::filesystem::remove(*CResourceHandler::get()->getResourceName(save));
	}

	void answer(bool computerPlays, bool inactive)
	{
		SeatDroppedAnswer pack;
		pack.player = BLUE;
		pack.computerPlays = computerPlays;
		pack.inactive = inactive;
		host->send(*server, pack);
	}

	void saveAndQuickLoad()
	{
		SaveGame save(SAVE, false);
		save.player = PlayerColor(0);
		host->send(*server, save);
		host->forget();

		LobbyQuickLoadGame load;
		load.saveFilePath = SAVE;
		host->send(*server, load);
		// what the host's client does when it hears of it
		host->send(*server, LobbyPrepareStartGame());
		host->send(*server, LobbyStartGame());
		ASSERT_EQ(server->getState(), EServerState::GAMEPLAY) << host->shown();
		ASSERT_EQ(host->count<LobbyStartGame>(), 1) << host->shown();
	}

	/// the questions "wait or computer?" the host was asked since the quick load (not the notices that close one)
	std::vector<std::string> askedAbout()
	{
		std::vector<std::string> names;
		for(const auto & question : host->packs<SeatDropped>())
			if(!question->back)
				names.push_back(question->name);
		return names;
	}

	int takenByTheComputer()
	{
		int result = 0;
		for(const auto & order : host->packs<AiTakeOver>())
			result += order->take && order->player == BLUE ? 1 : 0;
		return result;
	}

	/// the host's client gets the seats of the loaded game before the game itself: Blue is a person's seat that nobody there has
	void expectTheHostIsNotGivenTheSeat()
	{
		const auto states = host->packs<LobbyUpdateState>();
		ASSERT_FALSE(states.empty());
		const auto & seat = states.front()->state.si->playerInfos.at(BLUE);
		ASSERT_FALSE(seat.connectedPlayerIDs.empty());
		EXPECT_FALSE(seat.connectedPlayerIDs.count(HOST_PLAYER));
	}

	/// the last list the host's client got: nobody's number stays on a seat
	void expectTheHostHasTheSeatListOfTheServer()
	{
		const auto states = host->packs<LobbyUpdateState>();
		ASSERT_FALSE(states.empty());
		EXPECT_EQ(states.back()->state.si->playerInfos.at(BLUE).connectedPlayerIDs, server->si->playerInfos.at(BLUE).connectedPlayerIDs);
		EXPECT_TRUE(server->si->playerInfos.at(BLUE).connectedPlayerIDs.empty());
	}

	void expectTheGuestCanComeBack()
	{
		const auto back = comeBack(secret, "guest, started again");
		EXPECT_FALSE(back->closed);
		ASSERT_EQ(back->count<LobbyStartGame>(), 1);
		EXPECT_EQ(server->si->playerInfos.at(BLUE).connectedPlayerIDs.size(), 1u);
		EXPECT_FALSE(server->si->playerInfos.at(BLUE).inactive);
	}
};
}

TEST_F(QuickLoad, theComputerPlaysOnAndTheSeatStaysKept)
{
	answer(true, false);
	ASSERT_EQ(takenByTheComputer(), 1);
	ASSERT_NE(server->si->playerInfos.at(BLUE).name, "Guest"); // named after the computer now
	saveAndQuickLoad();

	EXPECT_EQ(askedAbout(), std::vector<std::string>());
	EXPECT_EQ(takenByTheComputer(), 1);
	EXPECT_TRUE(server->gh->gameState().getPlayerState(BLUE)->human); // the seat's rules stay
	expectTheHostIsNotGivenTheSeat();
	expectTheGuestCanComeBack();
}

TEST_F(QuickLoad, aSecondQuickLoadKeepsItToo)
{
	answer(true, false);
	saveAndQuickLoad();
	saveAndQuickLoad();
	EXPECT_EQ(askedAbout(), std::vector<std::string>());
	expectTheGuestCanComeBack();
}

TEST_F(QuickLoad, aWaitingSeatGoesOnWaiting)
{
	answer(false, false);
	saveAndQuickLoad();
	EXPECT_EQ(askedAbout(), std::vector<std::string>{"Guest"});
	EXPECT_EQ(takenByTheComputer(), 0);
	expectTheHostIsNotGivenTheSeat();
	expectTheHostHasTheSeatListOfTheServer();
	expectTheGuestCanComeBack();
}

TEST_F(QuickLoad, anInactiveSeatStaysInactive)
{
	answer(false, true);
	ASSERT_TRUE(server->si->isSeatInactive(BLUE));
	saveAndQuickLoad();
	EXPECT_EQ(askedAbout(), std::vector<std::string>());
	EXPECT_EQ(takenByTheComputer(), 0);
	EXPECT_TRUE(server->si->isSeatInactive(BLUE));
	expectTheHostHasTheSeatListOfTheServer();
	expectTheGuestCanComeBack();
}
