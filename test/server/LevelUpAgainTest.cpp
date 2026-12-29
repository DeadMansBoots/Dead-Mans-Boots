/*
 * LevelUpAgainTest.cpp, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#include "StdInc.h"

#include "ServerFixture.h"

// The pack that asks which skill to learn also raises the level, on the server and on every client. An interface that is asked again gets the question alone.

class LevelUpAgain : public ServerFixture
{
};

TEST_F(LevelUpAgain, levelUpIsAskedAgainAndRaisesTheLevelOnce)
{
	gh->onAdvInterfaceReady(BLUE);
	HeroLevelUp levelUp;
	levelUp.player = BLUE;
	levelUp.heroId = hero->id;
	levelUp.skills = {SecondarySkill::PATHFINDING, SecondarySkill::ARCHERY};
	auto query = std::make_shared<CHeroLevelUpDialogQuery>(gh.get(), levelUp, hero.get());
	gh->queries->addQuery(query);
	ASSERT_EQ(server.timesShown<HeroLevelUp>(query->queryID), 1);
	ASSERT_EQ(hero->level, 2);
	ASSERT_EQ(heroOfClient->level, 2);

	newInterfaceInSeat(BLUE);

	EXPECT_TRUE(isOnTop(BLUE, query->queryID));
	EXPECT_EQ(server.timesShown<HeroLevelUp>(query->queryID), 2);
	EXPECT_EQ(hero->level, 2);
	EXPECT_EQ(heroOfClient->level, 2);
}

TEST_F(LevelUpAgain, commanderLevelUpIsAskedAgainAndRaisesTheLevelOnce)
{
	const auto & commander = giveCommander(*hero);
	const auto & commanderOfClient = giveCommander(*heroOfClient);
	CommanderLevelUp levelUp;
	levelUp.player = BLUE;
	levelUp.heroId = hero->id;
	levelUp.skills = {ECommander::ATTACK, ECommander::DEFENSE};
	auto query = std::make_shared<CCommanderLevelUpDialogQuery>(gh.get(), levelUp, hero.get());
	gh->queries->addQuery(query);
	ASSERT_EQ(server.timesShown<CommanderLevelUp>(query->queryID), 1);
	ASSERT_EQ(commander.level, 2);
	ASSERT_EQ(commanderOfClient.level, 2);

	newInterfaceInSeat(BLUE);

	EXPECT_TRUE(isOnTop(BLUE, query->queryID));
	EXPECT_EQ(server.timesShown<CommanderLevelUp>(query->queryID), 2);
	EXPECT_EQ(commander.level, 2);
	EXPECT_EQ(commanderOfClient.level, 2);
}

TEST_F(LevelUpAgain, levelGainedInAnEmptySeatIsRaisedAtOnceAndAskedLater)
{
	gh->onAdvInterfaceReady(BLUE);
	gh->onPlayerRejoined(BLUE);
	HeroLevelUp levelUp;
	levelUp.player = BLUE;
	levelUp.heroId = hero->id;
	levelUp.skills = {SecondarySkill::PATHFINDING, SecondarySkill::ARCHERY};
	auto query = std::make_shared<CHeroLevelUpDialogQuery>(gh.get(), levelUp, hero.get());
	gh->queries->addQuery(query);
	EXPECT_EQ(hero->level, 2);
	EXPECT_EQ(server.timesShown<HeroLevelUp>(query->queryID), 0);

	gh->onAdvInterfaceReady(BLUE);

	EXPECT_EQ(server.timesShown<HeroLevelUp>(query->queryID), 1);
	EXPECT_EQ(hero->level, 2);
	EXPECT_EQ(heroOfClient->level, 2);
}

TEST_F(LevelUpAgain, resultAndLevelUpAfterABattleAreToldInOrder)
{
	fightNeutrals(BLUE);
	gh->onAdvInterfaceReady(BLUE);
	const auto result = gh->queries->topQuery(BLUE);
	stack(BLUE).pop_back(); // the result was confirmed, and the hero had gained a level
	HeroLevelUp levelUp;
	levelUp.player = BLUE;
	levelUp.heroId = hero->id;
	levelUp.skills = {SecondarySkill::PATHFINDING, SecondarySkill::ARCHERY};
	auto query = std::make_shared<CHeroLevelUpDialogQuery>(gh.get(), levelUp, hero.get());
	gh->queries->addQuery(query);
	server.shown.clear();

	newInterfaceInSeat(BLUE);

	ASSERT_EQ(server.shown.size(), 2);
	EXPECT_EQ(server.shown[0].type, std::type_index(typeid(BattleResult)));
	EXPECT_EQ(server.shown[0].queryID, QueryID::NONE) << "nothing is left to confirm";
	EXPECT_EQ(server.shown[1].type, std::type_index(typeid(HeroLevelUp)));
	EXPECT_EQ(server.shown[1].queryID, query->queryID);
}
