/*
 * MapQueries.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "MapQueries.h"

#include "QueriesProcessor.h"
#include "../CGameHandler.h"
#include "../IGameServer.h"
#include "../TurnTimerHandler.h"
#include "../../lib/callback/IGameInfoCallback.h"
#include "../../lib/mapObjects/CGHeroInstance.h"
#include "../../lib/mapObjects/MiscObjects.h"
#include "../../lib/networkPacks/PacksForServer.h"
#include "../../lib/networkPacks/PacksForClient.h"

TimerPauseQuery::TimerPauseQuery(CGameHandler * owner, PlayerColor player):
	CQuery(owner)
{
	addPlayer(player);
}

bool TimerPauseQuery::blocksPack(const CPackForServer * pack) const
{
	if(dynamic_cast<const SaveGame *>(pack) != nullptr)
		return false;

	if(dynamic_cast<const AdvInterfaceReady *>(pack) != nullptr)
		return false;

	return blockAllButReply(pack);
}

void TimerPauseQuery::onExposure(QueryPtr topQuery)
{
	// do nothing - don't self-pop (base onExposure)
	// is removed explicitly when the pause ends (timer/handler triggers popQuery)

	// an interface that took the seat while another query lay above the pause has not been told what to answer
	const PlayerColor player = players.front();
	if(turnGiven || !gh->seatHasInterface(player))
		return;
	turnGiven = true;
	PlayerStartsTurn pst;
	pst.player = player;
	pst.queryID = queryID;
	gh->gameServer().sendPackToPlayer(pst, player);
}

void TimerPauseQuery::onInterfaceLost(PlayerColor color)
{
	turnGiven = false;
}

void TimerPauseQuery::setTurnGiven()
{
	turnGiven = true;
}

void TimerPauseQuery::onAdding(PlayerColor color)
{
	turnGiven = gh->seatHasInterface(color);
	gh->turnTimerHandler->setTimerEnabled(color, false);
}

void TimerPauseQuery::onRemoval(PlayerColor color)
{
	gh->turnTimerHandler->setTimerEnabled(color, true);
}

bool TimerPauseQuery::endsByPlayerAnswer() const
{
	return true;
}

void CGarrisonDialogQuery::notifyObjectAboutRemoval(const CGObjectInstance * visitedObject, const CGHeroInstance * visitingHero) const
{
	visitedObject->garrisonDialogClosed(*gh, visitingHero);
}

CGarrisonDialogQuery::CGarrisonDialogQuery(CGameHandler * owner, const CArmedInstance * up, const CArmedInstance * down):
	CDialogQuery(owner)
{
	exchangingArmies[0] = up;
	exchangingArmies[1] = down;

	if(up->tempOwner.isValidPlayer())
		addPlayer(up->tempOwner);
	if(down->tempOwner.isValidPlayer())
		addPlayer(down->tempOwner);
}

void CGarrisonDialogQuery::onRemoval(PlayerColor color)
{
	// The exchange window is closed. An artifact picked in it and not placed goes back to its hero.
	for(const auto * army : exchangingArmies)
	{
		const auto * hero = dynamic_cast<const CGHeroInstance *>(army);
		if(hero && hero->getOwner() == color)
			gh->returnPickedArtifact(hero);
	}

	// DMB: a shared trade window closes on both screens: an exchange dialog without heroes closes the window of this query (a player who pressed OK
	// has closed his already, and the message finds nothing to close)
	if(sharedWith.isValidPlayer())
	{
		// the trade ends for both: the other player may have a dialog above it, where popQuery would leave it
		const PlayerColor other = color == sharedWith ? exchangingArmies[0]->getOwner() : sharedWith;
		if(auto self = gh->queries->getQuery(queryID))
			gh->queries->removeQuery(other, self);
		gh->closedSharedTrades.insert(queryID);
		ExchangeDialog close;
		close.queryID = queryID;
		close.player = color;
		close.hero1 = ObjectInstanceID::NONE;
		close.hero2 = ObjectInstanceID::NONE;
		gh->sendAndApply(close);
	}
}

void CGarrisonDialogQuery::askAgain(PlayerColor color)
{
	if(trade && (color == trade->player || color == sharedWith))
	{
		ExchangeDialog again = *trade;
		again.player = color;
		gh->gameServer().sendPackToPlayer(again, color);
	}

	// the owner of a garrison that an ally's hero visits is only blocked by the visit, and has no window
	if(garrison && color == exchangingArmies[1]->getOwner())
		gh->gameServer().sendPackToPlayer(*garrison, color);
}

bool CGarrisonDialogQuery::blocksPack(const CPackForServer * pack) const
{
	std::set<ObjectInstanceID> ourIds;
	ourIds.insert(this->exchangingArmies[0]->id);
	ourIds.insert(this->exchangingArmies[1]->id);

	if(auto stacks = dynamic_cast<const ArrangeStacks*>(pack))
		return !vstd::contains(ourIds, stacks->id1) || !vstd::contains(ourIds, stacks->id2);

	if(auto stacks = dynamic_cast<const BulkSplitStack*>(pack))
		return !vstd::contains(ourIds, stacks->srcOwner);

	if(auto stacks = dynamic_cast<const BulkMergeStacks*>(pack))
		return !vstd::contains(ourIds, stacks->srcOwner);

	if(auto stacks = dynamic_cast<const BulkSplitAndRebalanceStack*>(pack))
		return !vstd::contains(ourIds, stacks->srcOwner);

	if(auto stacks = dynamic_cast<const BulkMoveArmy*>(pack))
		return !vstd::contains(ourIds, stacks->srcArmy) || !vstd::contains(ourIds, stacks->destArmy);

	if(auto arts = dynamic_cast<const ExchangeArtifacts*>(pack))
	{
		auto id1 = arts->src.artHolder;
		if(id1.hasValue() && !vstd::contains(ourIds, id1))
			return true;

		auto id2 = arts->dst.artHolder;
		if(id2.hasValue() && !vstd::contains(ourIds, id2))
			return true;

		return false;
	}
	if(auto dismiss = dynamic_cast<const DisbandCreature*>(pack))
		return !vstd::contains(ourIds, dismiss->id);

	if(auto arts = dynamic_cast<const BulkExchangeArtifacts*>(pack))
		return !vstd::contains(ourIds, arts->srcHero) || !vstd::contains(ourIds, arts->dstHero);

	if(auto arts = dynamic_cast<const ManageBackpackArtifacts*>(pack))
		return !vstd::contains(ourIds, arts->artHolder);

	if(auto art = dynamic_cast<const EraseArtifactByClient*>(pack))
	{
		auto id = art->al.artHolder;
		if(id.hasValue())
			return !vstd::contains(ourIds, id);
	}

	if(auto dismiss = dynamic_cast<const AssembleArtifacts*>(pack))
		return !vstd::contains(ourIds, dismiss->heroID);

	if(auto upgrade = dynamic_cast<const UpgradeCreature*>(pack))
		return !vstd::contains(ourIds, upgrade->id);

	if(auto formation = dynamic_cast<const SetFormation*>(pack))
		return !vstd::contains(ourIds, formation->hid);

	if(auto tactics = dynamic_cast<const SetTactics*>(pack))
		return !vstd::contains(ourIds, tactics->hid);

	return CDialogQuery::blocksPack(pack);
}

void CBlockingDialogQuery::notifyObjectAboutRemoval(const CGObjectInstance * visitedObject, const CGHeroInstance * visitingHero) const
{
	if(!answer)
	{
		logGlobal->error("Query %d is removed without an answer: the object is not told", queryID);
		return;
	}
	caller->blockingDialogAnswered(*gh, visitingHero, *answer);
}

CBlockingDialogQuery::CBlockingDialogQuery(CGameHandler * owner, const IObjectInterface * caller, const BlockingDialog & bd):
	CDialogQuery(owner),
	caller(caller)
{
	this->bd = bd;
	this->bd.queryID = queryID;
	addPlayer(bd.player);
}

void CBlockingDialogQuery::askAgain(PlayerColor color)
{
	gh->gameServer().sendPackToPlayer(bd, color);
}

OpenWindowQuery::OpenWindowQuery(CGameHandler * owner, const CGHeroInstance * hero, const OpenWindow & window)
	: CDialogQuery(owner)
	, window(window)
{
	this->window.queryID = queryID;
	addPlayer(hero->getOwner());
}

void OpenWindowQuery::askAgain(PlayerColor color)
{
	gh->gameServer().sendPackToPlayer(window, color);
}

bool OpenWindowQuery::blocksPack(const CPackForServer * pack) const
{
	const EOpenWindowMode mode = window.window;

	if (mode == EOpenWindowMode::RECRUITMENT_FIRST || mode == EOpenWindowMode::RECRUITMENT_ALL)
	{
		if(dynamic_cast<const RecruitCreatures*>(pack) != nullptr)
			return false;

		// If hero has no free slots, he might get some stacks merged automatically
		if(dynamic_cast<const ArrangeStacks*>(pack) != nullptr)
			return false;
	}

	if (mode == EOpenWindowMode::TAVERN_WINDOW)
	{
		if(dynamic_cast<const HireHero*>(pack) != nullptr)
			return false;
	}

	if (mode == EOpenWindowMode::UNIVERSITY_WINDOW)
	{
		if(dynamic_cast<const TradeOnMarketplace*>(pack) != nullptr)
			return false;
	}

	if (mode == EOpenWindowMode::MARKET_WINDOW)
	{
		if(dynamic_cast<const ExchangeArtifacts*>(pack) != nullptr)
			return false;

		if(dynamic_cast<const BulkExchangeArtifacts*>(pack) != nullptr)
			return false;

		if(dynamic_cast<const ManageBackpackArtifacts*>(pack) != nullptr)
			return false;

		if(dynamic_cast<const AssembleArtifacts*>(pack))
			return false;

		if(dynamic_cast<const EraseArtifactByClient*>(pack))
			return false;

		if(dynamic_cast<const TradeOnMarketplace*>(pack) != nullptr)
			return false;
	}

	return CDialogQuery::blocksPack(pack);
}

void CTeleportDialogQuery::notifyObjectAboutRemoval(const CGObjectInstance * visitedObject, const CGHeroInstance * visitingHero) const
{
	if(!answer)
	{
		logGlobal->error("Query %d is removed without an answer: the object is not told", queryID);
		return;
	}
	auto obj = dynamic_cast<const CGTeleport*>(visitedObject);
	if(obj)
		obj->teleportDialogAnswered(*gh, visitingHero, *answer, td.exits);
	else
		logGlobal->error("Invalid instance in teleport query");
}

CTeleportDialogQuery::CTeleportDialogQuery(CGameHandler * owner, const TeleportDialog & td) : CDialogQuery(owner)
{
	this->td = td;
	this->td.queryID = queryID;
	addPlayer(gh->gameInfo().getHero(td.hero)->getOwner());
}

void CTeleportDialogQuery::askAgain(PlayerColor color)
{
	gh->gameServer().sendPackToPlayer(td, color);
}

CHeroLevelUpDialogQuery::CHeroLevelUpDialogQuery(CGameHandler * owner, const HeroLevelUp & Hlu, const CGHeroInstance * Hero):
	CDialogQuery(owner), hero(Hero)
{
	hlu = Hlu;
	addPlayer(hero->tempOwner);
}

void CHeroLevelUpDialogQuery::onRemoval(PlayerColor color)
{
	if(!answer)
	{
		logGlobal->error("Query %d is removed without an answer: %s gets no skill for the level", queryID, hero->getObjectName());
		return;
	}
	logGlobal->trace("Completing hero level-up query. %s gains skill %d", hero->getObjectName(), answer.value());
	gh->levelUpHero(hero, hlu.skills[*answer]);
}

void CHeroLevelUpDialogQuery::onAdded(PlayerColor color)
{
	if(prompted || answer)
		return;

	if(owner->topQuery(color).get() != this)
		return;

	if(!gh->uiReadyForDialogs.contains(color))
		return;

	prompted = true;
	hlu.queryID = queryID;
	gh->sendAndApply(hlu);
}

void CHeroLevelUpDialogQuery::onExposure(QueryPtr topQuery)
{
	if(prompted)
		return;

	if(answer)
	{
		owner->popIfTop(*this);
		return;
	}

	for(auto color : players)
	{
		if(owner->topQuery(color).get() != this)
			continue;

		if(!gh->uiReadyForDialogs.contains(color))
			continue;

		prompted = true;
		hlu.queryID = queryID;
		gh->sendAndApply(hlu);
		break;
	}
}

void CHeroLevelUpDialogQuery::onInterfaceReady(PlayerColor color)
{
	// one that waited for an interface is asked now
	onExposure(owner->topQuery(color));
}

void CHeroLevelUpDialogQuery::askAgain(PlayerColor color)
{
	// the pack that asks also raises the level, so it cannot be sent twice
}

void CHeroLevelUpDialogQuery::notifyObjectAboutRemoval(const CGObjectInstance * visitedObject, const CGHeroInstance * visitingHero) const
{
	visitedObject->heroLevelUpDone(*gh, visitingHero);
}

CCommanderLevelUpDialogQuery::CCommanderLevelUpDialogQuery(CGameHandler * owner, const CommanderLevelUp & Clu, const CGHeroInstance * Hero):
	CDialogQuery(owner), hero(Hero)
{
	clu = Clu;
	addPlayer(hero->tempOwner);
}

void CCommanderLevelUpDialogQuery::onRemoval(PlayerColor color)
{
	if(!answer)
	{
		logGlobal->error("Query %d is removed without an answer: %s gets no skill for the level", queryID, hero->getObjectName());
		return;
	}
	logGlobal->trace("Completing commander level-up query. Commander of hero %s gains skill %s", hero->getObjectName(), answer.value());
	gh->levelUpCommander(hero->getCommander(), clu.skills[*answer]);
}

void CCommanderLevelUpDialogQuery::onExposure(QueryPtr topQuery)
{
	if(answer)
	{
		owner->popIfTop(*this);
		return;
	}

	if(prompted)
		return;

	for(const auto & color : players)
	{
		if(owner->topQuery(color).get() == this)
		{
			prompted = true;
			clu.queryID = queryID;
			gh->sendAndApply(clu);
			break;
		}
	}
}

void CCommanderLevelUpDialogQuery::onAdded(PlayerColor color)
{
	if(prompted || answer)
		return;

	if(owner->topQuery(color).get() != this)
		return;

	prompted = true;
	clu.queryID = queryID;
	gh->sendAndApply(clu);
}

void CCommanderLevelUpDialogQuery::onInterfaceReady(PlayerColor color)
{
	// one that waited for an interface is asked now
	onExposure(owner->topQuery(color));
}

void CCommanderLevelUpDialogQuery::askAgain(PlayerColor color)
{
	// the pack that asks also raises the level, so it cannot be sent twice
}

void CCommanderLevelUpDialogQuery::notifyObjectAboutRemoval(const CGObjectInstance * visitedObject, const CGHeroInstance * visitingHero) const
{
	visitedObject->heroLevelUpDone(*gh, visitingHero);
}

CHeroMovementQuery::CHeroMovementQuery(CGameHandler * owner, const TryMoveHero & Tmh, const CGHeroInstance * Hero, bool VisitDestAfterVictory):
	CQuery(owner), tmh(Tmh), visitDestAfterVictory(VisitDestAfterVictory), hero(Hero)
{
	players.push_back(hero->tempOwner);
}

void CHeroMovementQuery::onExposure(QueryPtr topQuery)
{
	assert(players.size() == 1);

	if(visitDestAfterVictory && hero->tempOwner == players[0]) //hero still alive, so he won with the guard
	{
		logGlobal->trace("Hero %s after victory over guard finishes visit to %s", hero->getNameTranslated(), tmh.end.toString());
		//finish movement
		visitDestAfterVictory = false;
		gh->visitObjectOnTile(*gh->gameInfo().getTile(hero->convertToVisitablePos(tmh.end)), hero);
	}

	owner->popIfTop(*this);
}

void CHeroMovementQuery::onRemoval(PlayerColor color)
{
	PlayerBlocked pb;
	pb.player = color;
	pb.reason = PlayerBlocked::ONGOING_MOVEMENT;
	pb.startOrEnd = PlayerBlocked::BLOCKADE_ENDED;
	gh->sendAndApply(pb);
}

void CHeroMovementQuery::onAdding(PlayerColor color)
{
	PlayerBlocked pb;
	pb.player = color;
	pb.reason = PlayerBlocked::ONGOING_MOVEMENT;
	pb.startOrEnd = PlayerBlocked::BLOCKADE_STARTED;
	gh->sendAndApply(pb);
}
