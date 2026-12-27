/*
 * BattleResultAgainTest.cpp, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#include "StdInc.h"

#include "ServerFixture.h"

// A battle ends when its result is confirmed. An interface that takes the seat in between is told the result, or the battle would never end.

class BattleResultAgain : public ServerFixture
{
};

TEST_F(BattleResultAgain, battleResultIsToldAgainToAStandIn)
{
	const BattleID battle = fightNeutrals(BLUE);
	const QueryID question = gh->queries->topQuery(BLUE)->queryID;
	ASSERT_EQ(server.timesShown<BattleResult>(question), 1);

	newInterfaceInSeat(BLUE);

	EXPECT_TRUE(isOnTop(BLUE, question));
	EXPECT_EQ(server.timesShown<BattleResult>(question), 2);
	EXPECT_NE(gh->gameState().getBattle(battle), nullptr);
}
