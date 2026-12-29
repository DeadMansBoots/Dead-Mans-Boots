/*
 * SharedTradeTest.cpp, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#include "StdInc.h"

#include "ServerFixture.h"

// A trade of two allies is one window on both screens. The message that closes it names no heroes, so it is for persons alone.

class SharedTrade : public ServerFixture
{
protected:
	QueryID trade()
	{
		gh->heroExchange(allyHero->id, hero->id);
		return gh->queries->topQuery(RED)->queryID;
	}

	int timesSent(PlayerColor player, bool heroes) const
	{
		return static_cast<int>(std::count_if(server.shown.begin(), server.shown.end(), [&](const FakeServer::Shown & each)
		{
			return each.type == std::type_index(typeid(ExchangeDialog)) && each.player == player && each.heroes == heroes;
		}));
	}
};

TEST_F(SharedTrade, closesForBothPersons)
{
	const QueryID open = trade();
	EXPECT_EQ(timesSent(RED, true), 1);
	EXPECT_EQ(timesSent(BLUE, true), 1);

	EXPECT_TRUE(gh->queryReply(open, 0, RED));

	EXPECT_EQ(timesSent(RED, false), 1);
	EXPECT_EQ(timesSent(BLUE, false), 1);
	EXPECT_FALSE(gh->queries->topQuery(BLUE));
}

TEST_F(SharedTrade, closingIsNotSentToAComputerThatTookTheSeat)
{
	const QueryID open = trade();
	server.persons = {RED};

	EXPECT_TRUE(gh->queryReply(open, 0, RED));

	EXPECT_EQ(timesSent(BLUE, false), 0) << "a computer reads the names of the heroes in it";
	EXPECT_EQ(timesSent(RED, false), 1);
	EXPECT_FALSE(gh->queries->topQuery(BLUE));
}

TEST_F(SharedTrade, answerOfAComputerClosesThePersonsWindow)
{
	const QueryID open = trade();
	server.persons = {RED};

	EXPECT_TRUE(gh->queryReply(open, 0, BLUE));

	EXPECT_EQ(timesSent(RED, false), 1);
	EXPECT_EQ(timesSent(BLUE, false), 0);
	EXPECT_FALSE(gh->queries->topQuery(RED));
}

TEST_F(SharedTrade, windowIsNotSentToAComputerInAPersonsSeat)
{
	server.persons = {RED};
	const QueryID open = trade();
	EXPECT_EQ(timesSent(RED, true), 1);
	EXPECT_EQ(timesSent(BLUE, true), 0);

	EXPECT_TRUE(gh->queryReply(open, 0, RED));

	EXPECT_EQ(timesSent(BLUE, false), 0);
	EXPECT_FALSE(gh->queries->topQuery(BLUE));
}

TEST_F(SharedTrade, openedWhileTheAllyIsAwayClosesTheWindowWhenItEnds)
{
	for(const bool person : {true, false})
	{
		server.persons = {RED};
		server.shown.clear();
		const QueryID open = trade();
		if(person)
			server.persons = {RED, BLUE};

		newInterfaceInSeat(BLUE);
		EXPECT_EQ(timesSent(RED, false), isOnTop(RED, open) ? 0 : 1) << "a window stays open exactly as long as its trade";

		EXPECT_TRUE(gh->queryReply(open, 0, RED));
		EXPECT_EQ(timesSent(RED, false), 1);
		EXPECT_FALSE(gh->queries->topQuery(RED));
		EXPECT_FALSE(gh->queries->topQuery(BLUE));
	}
}

TEST_F(SharedTrade, openedByAComputerShowsThePersonNoWindow)
{
	server.persons = {BLUE};
	const QueryID open = trade();
	EXPECT_EQ(timesSent(RED, true), 1);
	EXPECT_EQ(timesSent(BLUE, true), 0);

	EXPECT_TRUE(gh->queryReply(open, 0, RED));

	EXPECT_EQ(timesSent(RED, false), 0) << "a computer reads the names of the heroes in it";
	EXPECT_FALSE(gh->queries->topQuery(BLUE));
}
