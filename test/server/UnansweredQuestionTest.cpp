/*
 * UnansweredQuestionTest.cpp, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#include "StdInc.h"

#include "ServerFixture.h"

// A question stays open until it is answered, and a map object never hears of a question nobody answered.

class UnansweredQuestion : public ServerFixture
{
};

TEST_F(UnansweredQuestion, newInterfaceDoesNotEndTheQuestion)
{
	const QueryID question = askAboutObject();

	newInterfaceInSeat(BLUE);

	EXPECT_EQ(object->answers, std::vector<int>{}) << "nobody has answered";
	EXPECT_TRUE(isOnTop(BLUE, question));
	EXPECT_TRUE(gh->queryReply(question, 1, BLUE));
	EXPECT_EQ(object->answers, std::vector<int>{1});
}

TEST_F(UnansweredQuestion, objectIsNotToldOfAQuestionRemovedWithoutAnswer)
{
	askAboutObject();

	gh->queries->popQuery(gh->queries->topQuery(BLUE));

	EXPECT_EQ(object->answers, std::vector<int>{});
	EXPECT_FALSE(gh->queries->topQuery(BLUE)) << "the visit ends all the same";
}

TEST_F(UnansweredQuestion, tradeThatEndsAboveAQuestionLeavesItOpen)
{
	const QueryID question = askAboutObject();
	gh->heroExchange(allyHero->id, hero->id);
	const QueryID trade = gh->queries->topQuery(RED)->queryID;

	EXPECT_TRUE(gh->queryReply(trade, 0, RED));

	EXPECT_EQ(object->answers, std::vector<int>{}) << "nobody has answered";
	EXPECT_TRUE(isOnTop(BLUE, question));
	EXPECT_EQ(server.timesShown<BlockingDialog>(question), 1) << "its window is still on the player's screen";

	EXPECT_TRUE(gh->queryReply(question, 1, BLUE));
	EXPECT_EQ(object->answers, std::vector<int>{1});
}

TEST_F(UnansweredQuestion, answerGivenBelowATradeCountsWhenTheTradeEnds)
{
	const QueryID question = askAboutObject();
	gh->heroExchange(allyHero->id, hero->id);
	const QueryID trade = gh->queries->topQuery(RED)->queryID;

	gh->queryReply(question, 1, BLUE);
	EXPECT_EQ(object->answers, std::vector<int>{});
	EXPECT_TRUE(gh->queryReply(trade, 0, RED));
	EXPECT_EQ(object->answers, std::vector<int>{1});
}

TEST_F(UnansweredQuestion, replyWithoutAnswerLeavesTheQuestionOpen)
{
	const QueryID question = askAboutObject();

	EXPECT_FALSE(gh->queryReply(question, std::nullopt, BLUE));
	EXPECT_TRUE(isOnTop(BLUE, question));
	EXPECT_EQ(object->answers, std::vector<int>{});
}

TEST_F(UnansweredQuestion, interfaceThatWasAskedIsNotAskedAgain)
{
	const QueryID question = askAboutObject();
	gh->onAdvInterfaceReady(BLUE);
	gh->onAdvInterfaceReady(BLUE);

	EXPECT_TRUE(isOnTop(BLUE, question));
	EXPECT_EQ(server.timesShown<BlockingDialog>(question), 1);
}

TEST_F(UnansweredQuestion, questionCanBeAnsweredForASeatWithoutInterface)
{
	const QueryID question = askAboutObject();
	gh->onPlayerRejoined(BLUE);

	EXPECT_TRUE(gh->queryReply(question, 0, BLUE));
	EXPECT_EQ(object->answers, std::vector<int>{0});
}
