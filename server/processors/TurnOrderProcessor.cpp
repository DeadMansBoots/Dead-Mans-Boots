/*
 * TurnOrderProcessor.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "TurnOrderProcessor.h"
#include "PlayerMessageProcessor.h"

#include "../activities/ActivityProcessor.h"
#include "../activities/MapActivities.h"
#include "../activities/VisitActivities.h"
#include "../CGameHandler.h"
#include "../CVCMIServer.h"
#include "HeroPoolProcessor.h"
#include "NewTurnProcessor.h"
#include "../TurnTimerHandler.h"

#include "../../lib/CPlayerState.h"
#include "../../lib/GameLibrary.h"
#include "../../lib/IGameSettings.h"
#include "../../lib/StartInfo.h"
#include "../../lib/mapping/CMap.h"
#include "../../lib/mapObjects/CGObjectInstance.h"
#include "../../lib/mapObjects/CGHeroInstance.h"
#include "../../lib/mapObjects/CGTownInstance.h"
#include "../../lib/gameState/CGameState.h"
#include "../../lib/pathfinder/CPathfinder.h"
#include "../../lib/pathfinder/PathfinderOptions.h"

TurnOrderProcessor::TurnOrderProcessor(CGameHandler * owner):
	gameHandler(owner)
{

}

int TurnOrderProcessor::simturnsTurnsMaxLimit() const
{
	if (simturnsMaxDurationDays)
		return *simturnsMaxDurationDays;
	return gameHandler->gameInfo().getStartInfo()->simturnsInfo.optionalTurns;
}

int TurnOrderProcessor::simturnsTurnsMinLimit() const
{
	if (simturnsMinDurationDays)
		return *simturnsMinDurationDays;
	return gameHandler->gameInfo().getStartInfo()->simturnsInfo.requiredTurns;
}

// ---- DMB (S751): a seat nobody plays. K, December 24th: "oh! and there should also be an option to let the seat go cold/inactive (no ai or player)".
// Stock has no such seat: the turn of a player who left begins and nobody ends it. The hooks below are the whole of it in the turn order:
// passOverInactive (a new day, a game loaded, a seat that has just become inactive), onlyInactiveLeft (no day after a day without end), and
// onSeatActivityChanged (from CVCMIServer). Income, growth and the week go on, they belong to the day and not to the turn (NewTurnProcessor::onNewTurn)

bool TurnOrderProcessor::isInactive(PlayerColor which) const
{
	return gameHandler->gameInfo().getStartInfo()->isSeatInactive(which);
}

bool TurnOrderProcessor::onlyInactiveLeft() const
{
	bool any = false;
	for(const auto * group : {&awaitingPlayers, &actingPlayers, &actedPlayers})
		for(const auto & player : *group)
		{
			if(!isInactive(player))
				return false;
			any = true;
		}
	return any;
}

void TurnOrderProcessor::passOverInactive()
{
	const auto awaitingPlayersCopy = awaitingPlayers;
	for(const auto & player : awaitingPlayersCopy)
	{
		if(!isInactive(player) || !vstd::contains(awaitingPlayers, player)) // an event of the day can put a seat out of the game
			continue;
		awaitingPlayers.erase(player);
		actedPlayers.insert(player);
		const int day = gameHandler->gameInfo().getCalendar().getCurrentDay();
		logGlobal->info("S751: seat %s is inactive: its turn of day %d is passed over", player.toString(), day);
		// the tavern has new heroes for the new week, as at the end of any player's last turn of a week (NewTurnProcessor::onPlayerTurnEnded). The seven days
		// without a town are counted there too, and stand still here: a turn nobody had does not count against a player who comes back
		if(gameHandler->gameInfo().getCalendar().getDayOfWeek() == gameHandler->gameInfo().getCalendar().getDaysInWeek())
			gameHandler->heroPool->onNewWeek(player);
		gameHandler->newTurnProcessor->onTurnPassedOver(player);
	}
}

void TurnOrderProcessor::onSeatActivityChanged()
{
	passOverInactive();
	resumeTurnOrder();
}

// ---- end of S751
bool TurnOrderProcessor::isSimturnsActive() const
{
	// same day limits that computeCanActSimultaneously() applies
	int currentDay = gameHandler->gameInfo().getCalendar().getCurrentDay();
	return currentDay < simturnsTurnsMinLimit() || currentDay <= simturnsTurnsMaxLimit();
}

std::vector<TurnOrderProcessor::PlayerPair> TurnOrderProcessor::computeContactStatus() const
{
	std::vector<PlayerPair> result;

	assert(std::all_of(actedPlayers.begin(), actedPlayers.end(), [this](const auto & player) { return isInactive(player); }));
	assert(actingPlayers.empty());

	for (auto left : awaitingPlayers)
	{
		for(auto right : awaitingPlayers)
		{
			if (left == right)
				continue;

			if (computeCanActSimultaneously(left, right))
				result.push_back({left, right});
		}
	}
	return result;
}

void TurnOrderProcessor::updateAndNotifyContactStatus()
{
	auto newBlockedContacts = computeContactStatus();

	// DMB (S751): a seat that nobody plays any more has no turn at all; nobody met anybody, so nothing is said about its pairs
	vstd::erase_if(blockedContacts, [this](const PlayerPair & contact) { return isInactive(contact.a) || isInactive(contact.b); });

	if (newBlockedContacts.empty())
	{
		// Simturns between all players have ended - send single global notification
		if (!blockedContacts.empty())
			gameHandler->playerMessages->broadcastSystemMessage(MetaString::createFromTextID("vcmi.broadcast.simturn.end"));
	}
	else
	{
		// Simturns between some players have ended - notify each pair
		for (auto const & contact : blockedContacts)
		{
			if (vstd::contains(newBlockedContacts, contact))
				continue;

			MetaString message;
			message.appendTextID("vcmi.broadcast.simturn.endBetween");
			message.replaceName(contact.a);
			message.replaceName(contact.b);

			gameHandler->playerMessages->broadcastSystemMessage(message);
		}
	}

	blockedContacts = newBlockedContacts;

	sendContactStatus();
}

void TurnOrderProcessor::sendContactStatus()
{
	SimturnsContactStatus pack;

	for (const auto & contact : blockedContacts)
	{
		if (contact.a < contact.b)
			pack.blockedContacts.insert({contact.a, contact.b});
		else
			pack.blockedContacts.insert({contact.b, contact.a});
	}

	gameHandler->sendAndApply(pack);
}

bool TurnOrderProcessor::playersInContact(PlayerColor left, PlayerColor right) const
{
	// TODO: refactor, cleanup and optimize

	boost::multi_array<bool, 3> leftReachability;
	boost::multi_array<bool, 3> rightReachability;

	int3 mapSize = gameHandler->gameInfo().getMapSize();

	leftReachability.resize(boost::extents[mapSize.z][mapSize.x][mapSize.y]);
	rightReachability.resize(boost::extents[mapSize.z][mapSize.x][mapSize.y]);

	const auto * leftInfo = gameHandler->gameInfo().tryGetPlayerState(left);
	const auto * rightInfo = gameHandler->gameInfo().tryGetPlayerState(right);

	for (auto obj : gameHandler->gameState().getMap().getObjects())
	{
		if (obj->asOwnable())
		{
			int3 pos = obj->visitablePos();
			if (obj->getOwner() == left)
				leftReachability[pos.z][pos.x][pos.y] = true;
			if (obj->getOwner() == right)
				rightReachability[pos.z][pos.x][pos.y] = true;
		}
	}

	for(const auto & hero : leftInfo->getHeroes())
	{
		CPathsInfo out(mapSize, hero);
		auto config = std::make_shared<SingleHeroPathfinderConfig>(out, gameHandler->gameState(), hero);
		config->options.ignoreGuards = true;
		config->options.turnLimit = 1;
		CPathfinder pathfinder(gameHandler->gameState(), config);
		pathfinder.calculatePaths();

		for (int z = 0; z < mapSize.z; ++z)
			for (int y = 0; y < mapSize.y; ++y)
				for (int x = 0; x < mapSize.x; ++x)
					if (out.getNode({x,y,z})->reachable())
						leftReachability[z][x][y] = true;
	}

	for(const auto & hero : rightInfo->getHeroes())
	{
		CPathsInfo out(mapSize, hero);
		auto config = std::make_shared<SingleHeroPathfinderConfig>(out, gameHandler->gameState(), hero);
		config->options.ignoreGuards = true;
		config->options.turnLimit = 1;
		CPathfinder pathfinder(gameHandler->gameState(), config);
		pathfinder.calculatePaths();

		for (int z = 0; z < mapSize.z; ++z)
			for (int y = 0; y < mapSize.y; ++y)
				for (int x = 0; x < mapSize.x; ++x)
					if (out.getNode({x,y,z})->reachable())
						rightReachability[z][x][y] = true;
	}

	for (int z = 0; z < mapSize.z; ++z)
		for (int y = 0; y < mapSize.y; ++y)
			for (int x = 0; x < mapSize.x; ++x)
				if (leftReachability[z][x][y] && rightReachability[z][x][y])
					return true;

	return false;
}

bool TurnOrderProcessor::isContactAllowed(PlayerColor active, PlayerColor waiting) const
{
	assert(active != waiting);
	return !vstd::contains(blockedContacts, PlayerPair{active, waiting});
}

bool TurnOrderProcessor::computeCanActSimultaneously(PlayerColor active, PlayerColor waiting) const
{
	const auto * activeInfo = gameHandler->gameInfo().tryGetPlayerState(active);
	const auto * waitingInfo = gameHandler->gameInfo().tryGetPlayerState(waiting);

	assert(active != waiting);
	assert(activeInfo);
	assert(waitingInfo);

	if (activeInfo->human != waitingInfo->human)
	{
		// only one AI and one human can play simultaneously from single connection
		if (!gameHandler->gameInfo().getStartInfo()->simturnsInfo.allowHumanWithAI)
			return false;
	}
	else
	{
		// two AI or two humans in hotseat can't play at the same time
		if (gameHandler->hasBothPlayersAtSameConnection(active, waiting))
			return false;
	}

	int currentDay = gameHandler->gameInfo().getCalendar().getCurrentDay();
	if (currentDay < simturnsTurnsMinLimit())
		return true;

	if (currentDay > simturnsTurnsMaxLimit())
		return false;

	if (gameHandler->gameInfo().getStartInfo()->simturnsInfo.ignoreAlliedContacts && activeInfo->team == waitingInfo->team)
		return true;

	if (playersInContact(active, waiting))
		return false;

	return true;
}

bool TurnOrderProcessor::mustActBefore(PlayerColor left, PlayerColor right) const
{
	const auto * leftInfo = gameHandler->gameInfo().tryGetPlayerState(left);
	const auto * rightInfo = gameHandler->gameInfo().tryGetPlayerState(right);

	assert(left != right);
	assert(leftInfo && rightInfo);

	if (!leftInfo)
		return false;
	if (!rightInfo)
		return true;

	if (leftInfo->isHuman() && !rightInfo->isHuman())
		return true;

	return false;
}

bool TurnOrderProcessor::canStartTurn(PlayerColor which) const
{
	for (auto player : awaitingPlayers)
	{
		if (player != which && mustActBefore(player, which))
			return false;
	}

	for (auto player : actingPlayers)
	{
		if (player != which && isContactAllowed(player, which))
			return false;
	}

	return true;
}

void TurnOrderProcessor::doStartNewDay()
{
	assert(awaitingPlayers.empty());
	assert(actingPlayers.empty());

	if(onlyInactiveLeft()) // S751
	{
		if(!toldNobodyPlays)
			gameHandler->gameServer().nobodyIsLeftToPlay();
		toldNobodyPlays = true;
		return;
	}
	toldNobodyPlays = false;

	gameHandler->onNewTurn();

	if(gameHandler->checkNoPlayersLeftInGame())
		return;

	std::swap(actedPlayers, awaitingPlayers);

	passOverInactive(); // S751
	updateAndNotifyContactStatus();
	tryStartTurnsForPlayers();
}

void TurnOrderProcessor::doStartPlayerTurn(PlayerColor which)
{
	assert(gameHandler->gameInfo().getPlayerState(which));
	assert(gameHandler->gameInfo().getPlayerState(which)->status == EPlayerStatus::INGAME);

	const bool wasAlreadyActing = actingPlayers.count(which);

	actingPlayers.insert(which);
	awaitingPlayers.erase(which);

	PlayerStartsTurn pst;
	pst.player = which;

	bool timersActive = gameHandler->gameInfo().getStartInfo()->turnTimerInfo.isEnabled();
	bool isHuman = gameHandler->gameInfo().getPlayerState(which)->isHuman();

	ActivityPtr turnPause;

	if(timersActive && isHuman)
	{
		// Added by the routine below and not here, so that the turn-start visits queue up
		// behind it instead of reaching the player before they accepted their turn
		auto pause = std::make_shared<TimerPauseActivity>(gameHandler, which);
		pst.questionID = pause->askQuestion();
		turnPause = pause;
	}

	auto startTurn = [&]()
	{
		// Loading from a save resumes a turn instead of starting one, so only the pause
		// is restored
		if(wasAlreadyActing)
		{
			if(turnPause)
				gameHandler->activities->addActivity(turnPause);
			return;
		}

		gameHandler->turnTimerHandler->onPlayerGetTurn(which);

		// A level-up from a defensive battle in the previous turn may still be unanswered.
		// Turn-start visits pushed above it would have to be answered first, while the client
		// shows questions in the order they were asked.
		if(turnPause && gameHandler->activities->topActivity(which))
			gameHandler->activities->addActivity(std::exchange(turnPause, nullptr)); // client answers it right after accepting the turn
		gameHandler->activities->addActivityWhenIdle(std::make_shared<TurnStartRoutine>(gameHandler, which, turnPause));
	};

	if(isHuman)
	{
		// Send PlayerStartsTurn first so the client enters the new-turn flow before the
		// turn-start visits (e.g. Battle Scholar Academy) start producing dialogs.
		gameHandler->sendAndApply(pst);
		startTurn();
	}
	else
	{
		// AI starts acting immediately from PlayerStartsTurn/yourTurn, so keep the
		// original ordering and run the turn-start visits first.
		startTurn();
		// turn-start events may have ended the game for this player
		if(gameHandler->gameInfo().getPlayerStatus(which) != EPlayerStatus::INGAME)
			return;
		gameHandler->sendAndApply(pst);
	}

	assert(!actingPlayers.empty());
}

void TurnOrderProcessor::doEndPlayerTurn(PlayerColor which)
{
	assert(isPlayerMakingTurn(which));
	assert(gameHandler->gameInfo().getPlayerStatus(which) == EPlayerStatus::INGAME);

	actingPlayers.erase(which);
	actedPlayers.insert(which);

	PlayerEndsTurn pet;
	pet.player = which;
	gameHandler->sendAndApply(pet);

	resumeTurnOrder();

	assert(!actingPlayers.empty() || onlyInactiveLeft());
}

void TurnOrderProcessor::addPlayer(PlayerColor which)
{
	awaitingPlayers.insert(which);
}

void TurnOrderProcessor::removePlayer(PlayerColor which)
{
	awaitingPlayers.erase(which);
	actingPlayers.erase(which);
	actedPlayers.erase(which);
}

void TurnOrderProcessor::resumeTurnOrder()
{
	if (!awaitingPlayers.empty())
		tryStartTurnsForPlayers();

	if (actingPlayers.empty())
		doStartNewDay();
}

bool TurnOrderProcessor::onPlayerEndsTurn(PlayerColor which)
{
	if (!isPlayerMakingTurn(which))
	{
		gameHandler->complain("Can not end turn for player that is not acting!");
		return false;
	}

	if(gameHandler->gameInfo().getPlayerStatus(which) != EPlayerStatus::INGAME)
	{
		gameHandler->complain("Can not end turn for player that is not in game!");
		return false;
	}

	if(gameHandler->activities->topActivity(which) != nullptr)
	{
		gameHandler->complain("Cannot end turn before resolving activities!");
		return false;
	}

	gameHandler->onPlayerTurnEnded(which);

	// it is possible that player have lost - e.g. spent 7 days without town
	// in this case - don't call doEndPlayerTurn - turn transfer was already handled by resumeTurnOrder
	if(gameHandler->gameInfo().getPlayerStatus(which) == EPlayerStatus::INGAME)
		doEndPlayerTurn(which);

	return true;
}

void TurnOrderProcessor::onGameStarted()
{
	if(gameHandler->gameInfo().getMapHeader()->battleOnly)
	{
		auto towns = gameHandler->gameState().getMap().getObjects<CGTownInstance>();
		auto heroes = gameHandler->gameState().getMap().getObjects<CGHeroInstance>();
		for (auto hero : heroes)
			if (auto cmd = hero->getCommander())
				const_cast<CCommanderInstance*>(cmd)->setAlive(false); // TODO: support commanders in battle mode setup
		if(!towns.size() && heroes.size() == 2)
			gameHandler->startBattle(heroes.at(0), heroes.at(1));
		else
			towns.at(0)->onHeroVisit(*gameHandler, heroes.at(0));

		return;
	}

	passOverInactive(); // S751: a loaded game
	if (actingPlayers.empty())
		blockedContacts = computeContactStatus();

	sendContactStatus();

	// this may be game load - send notification to players that they can act
	auto actingPlayersCopy = actingPlayers;
	for (auto player : actingPlayersCopy)
		doStartPlayerTurn(player);

	tryStartTurnsForPlayers();
}

void TurnOrderProcessor::tryStartTurnsForPlayers()
{
	auto awaitingPlayersCopy = awaitingPlayers;
	for (auto player : awaitingPlayersCopy)
	{
		// starting a turn may end the game for that player and start turns of others
		if (isPlayerAwaitsTurn(player) && canStartTurn(player))
			doStartPlayerTurn(player);
	}
}

bool TurnOrderProcessor::isPlayerAwaitsTurn(PlayerColor which) const
{
	return vstd::contains(awaitingPlayers, which);
}

bool TurnOrderProcessor::isPlayerMakingTurn(PlayerColor which) const
{
	return vstd::contains(actingPlayers, which);
}

bool TurnOrderProcessor::isPlayerAwaitsNewDay(PlayerColor which) const
{
	return vstd::contains(actedPlayers, which);
}

void TurnOrderProcessor::setMinSimturnsDuration(int days)
{
	simturnsMinDurationDays = gameHandler->gameInfo().getCalendar().getCurrentDay() + days;
}

void TurnOrderProcessor::setMaxSimturnsDuration(int days)
{
	simturnsMaxDurationDays = gameHandler->gameInfo().getCalendar().getCurrentDay() + days;
}
