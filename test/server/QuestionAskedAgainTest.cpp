/*
 * QuestionAskedAgainTest.cpp, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#include "StdInc.h"

#include "ServerFixture.h"

// When a player's interface is gone and another one takes the seat, the player's own or a computer's, that interface is asked the open question again,
// under the same id.

class QuestionAskedAgain : public ServerFixture
{
};

TEST_F(QuestionAskedAgain, yesNoQuestionIsAskedAgainAndAnswered)
{
	const QueryID question = askAboutObject();
	EXPECT_EQ(server.timesShown<BlockingDialog>(question), 1);

	newInterfaceInSeat(BLUE);

	EXPECT_EQ(object->answers, std::vector<int>{}) << "nobody has answered";
	EXPECT_TRUE(isOnTop(BLUE, question));
	EXPECT_EQ(server.timesShown<BlockingDialog>(question), 2);

	EXPECT_TRUE(gh->queryReply(question, 1, BLUE));
	EXPECT_EQ(object->answers, std::vector<int>{1});
	EXPECT_FALSE(gh->queries->topQuery(BLUE)) << "the visit ends with the answer";
}

TEST_F(QuestionAskedAgain, secondDropAsksOnceMore)
{
	const QueryID question = askAboutObject();
	newInterfaceInSeat(BLUE);
	gh->onPlayerRejoined(BLUE); // gone again before it was ready
	newInterfaceInSeat(BLUE);

	EXPECT_TRUE(isOnTop(BLUE, question));
	EXPECT_EQ(server.timesShown<BlockingDialog>(question), 3);
	EXPECT_EQ(object->answers, std::vector<int>{});
}

TEST_F(QuestionAskedAgain, questionForAnEmptySeatWaitsForItsInterface)
{
	gh->onPlayerRejoined(BLUE);
	const QueryID question = askAboutObject();
	gh->onAdvInterfaceReady(BLUE);

	EXPECT_TRUE(isOnTop(BLUE, question));
	EXPECT_EQ(server.timesShown<BlockingDialog>(question), 1) << "an interface that is asked twice answers twice";
}

TEST_F(QuestionAskedAgain, questionBelowATradeIsAskedAgainWhenTheTradeEnds)
{
	const QueryID question = askAboutObject();
	auto trade = std::make_shared<CGarrisonDialogQuery>(gh.get(), allyHero.get(), hero.get());
	gh->queries->addQuery(trade);
	newInterfaceInSeat(BLUE);
	EXPECT_TRUE(isOnTop(BLUE, trade->queryID)) << "the other player still has the trade open";

	gh->queryReply(trade->queryID, 0, RED);

	EXPECT_TRUE(isOnTop(BLUE, question));
	EXPECT_EQ(server.timesShown<BlockingDialog>(question), 2);
	EXPECT_EQ(object->answers, std::vector<int>{});
}

TEST_F(QuestionAskedAgain, windowOfAMapObjectIsOpenedAgain)
{
	for(const auto window : {EOpenWindowMode::RECRUITMENT_ALL, EOpenWindowMode::TAVERN_WINDOW, EOpenWindowMode::MARKET_WINDOW, EOpenWindowMode::UNIVERSITY_WINDOW})
	{
		gh->showObjectWindow(object.get(), window, hero.get(), true);
		const QueryID question = gh->queries->topQuery(BLUE)->queryID;
		EXPECT_EQ(server.timesShown<OpenWindow>(question), 1);

		newInterfaceInSeat(BLUE);

		EXPECT_TRUE(isOnTop(BLUE, question));
		EXPECT_EQ(server.timesShown<OpenWindow>(question), 2);
		EXPECT_TRUE(gh->queryReply(question, 0, BLUE));
	}
}

TEST_F(QuestionAskedAgain, pauseBelowATradeGivesTheTurnOnlyToAPlayerWhoHasIt)
{
	for(const bool hasTurn : {false, true})
	{
		if(hasTurn)
			(gh->turnOrder.get()->*memberOf(ActingPlayers())).insert(BLUE);
		auto pause = std::make_shared<TimerPauseQuery>(gh.get(), BLUE);
		gh->queries->addQuery(pause);
		auto trade = std::make_shared<CGarrisonDialogQuery>(gh.get(), allyHero.get(), hero.get());
		gh->queries->addQuery(trade);
		newInterfaceInSeat(BLUE);

		EXPECT_TRUE(gh->queryReply(trade->queryID, 0, RED));

		EXPECT_TRUE(isOnTop(BLUE, pause->queryID));
		EXPECT_EQ(server.timesShown<PlayerStartsTurn>(pause->queryID), hasTurn ? 1 : 0);
		gh->queries->popQuery(pause);
	}
}

TEST_F(QuestionAskedAgain, garrisonWindowIsOpenedAgain)
{
	gh->showGarrisonDialog(allyHero->id, hero->id, true, MetaString());
	const QueryID question = gh->queries->topQuery(BLUE)->queryID;

	newInterfaceInSeat(BLUE);

	EXPECT_TRUE(isOnTop(BLUE, question));
	EXPECT_EQ(server.timesShown<GarrisonDialog>(question), 2);
}

TEST_F(QuestionAskedAgain, choiceOfATownIsAskedAgain)
{
	MapObjectSelectDialog request;
	request.player = BLUE;
	request.objects = {object->id};
	std::vector<std::optional<int32_t>> replies;
	gh->spellEnv->genericQuery(&request, BLUE, [&](std::optional<int32_t> reply) { replies.push_back(reply); });

	newInterfaceInSeat(BLUE);
	EXPECT_TRUE(isOnTop(BLUE, request.queryID));
	EXPECT_EQ(server.timesShown<MapObjectSelectDialog>(request.queryID), 2);

	EXPECT_TRUE(gh->queryReply(request.queryID, std::nullopt, BLUE)) << "the player may choose nothing here";
	EXPECT_EQ(replies, std::vector<std::optional<int32_t>>{std::nullopt});
}

TEST_F(QuestionAskedAgain, turnAndQuestionComeInTheOrderTheInterfaceNeeds)
{
	(gh->turnOrder.get()->*memberOf(ActingPlayers())).insert(BLUE);
	const QueryID question = askAboutObject();
	const std::type_index turn = typeid(PlayerStartsTurn);
	const std::type_index dialog = typeid(BlockingDialog);

	for(const bool person : {true, false})
	{
		server.persons = person ? std::set<PlayerColor>{RED, BLUE} : std::set<PlayerColor>{RED};
		server.shown.clear();
		gh->onPlayerRejoined(BLUE);
		AdvInterfaceReady ready;
		ready.player = BLUE;
		ApplyGhNetPackVisitor applier(*gh, GameConnectionID(1));
		ready.visit(applier);

		ASSERT_EQ(server.shown.size(), 2);
		EXPECT_EQ(server.shown[0].type, person ? turn : dialog) << "a turn closes a person's windows, and a computer moves as soon as it has the turn";
		EXPECT_EQ(server.shown[1].type, person ? dialog : turn);
		EXPECT_TRUE(isOnTop(BLUE, question));
	}
}

TEST_F(QuestionAskedAgain, tradeOfAlliesIsOpenedAgainForTheOneWhoDropped)
{
	gh->heroExchange(allyHero->id, hero->id);
	const QueryID trade = gh->queries->topQuery(BLUE)->queryID;
	ASSERT_EQ(server.timesShown<ExchangeDialog>(trade), 2) << "one window each";

	newInterfaceInSeat(BLUE);

	EXPECT_TRUE(isOnTop(BLUE, trade));
	ASSERT_EQ(server.timesShown<ExchangeDialog>(trade), 3);
	EXPECT_EQ(server.shown.back().player, BLUE);
}
