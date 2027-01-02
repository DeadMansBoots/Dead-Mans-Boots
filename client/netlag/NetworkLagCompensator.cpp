/*
 * NetworkLagCompensator.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "NetworkLagCompensator.h"

#include "NetworkLagIndependentPackVisitor.h"
#include "NetworkLagPredictionTestVisitor.h"
#include "NetworkLagReplyPrediction.h"
#include "PackRollbackGeneratorVisitor.h"

#include "../CServerHandler.h"
#include "../Client.h"
#include "../GameEngine.h"
#include "../GameInstance.h"
#include "../adventureMap/AdventureMapInterface.h"

#include "../../lib/battle/BattleInfo.h"
#include "../../lib/gameState/CGameState.h"
#include "../../lib/mapObjects/CGHeroInstance.h"
#include "../../lib/mapObjects/CGTownInstance.h"
#include "../../lib/networkPacks/PacksForClient.h"
#include "../../lib/networkPacks/PacksForClientBattle.h"
#include "../../lib/networkPacks/SetRewardableConfiguration.h"
#include "../../lib/networkPacks/SetStackEffect.h"
#include "../../lib/CPlayerState.h"
#include "../../lib/ScopeGuard.h"
#include "../../lib/serializer/BinarySerializer.h"
#include "../../lib/serializer/GameConnection.h"
#include "../../server/CGameHandler.h"

class RollbackNotSupportedException : public std::runtime_error
{
public:
	using std::runtime_error::runtime_error;
};

NetworkLagCompensator::NetworkLagCompensator(INetworkHandler & network, const std::shared_ptr<CGameState> & gs)
	: gameState(gs)
{
	antilagNetConnection = network.createAsyncConnection(*this);
	antilagGameConnection = std::make_shared<GameConnection>(antilagNetConnection);
}

NetworkLagCompensator::~NetworkLagCompensator() = default;

void NetworkLagCompensator::onDisconnected(const std::shared_ptr<INetworkConnection> & connection, const std::string & errorMessage)
{
	// should never be called
	throw std::runtime_error("AntilagServer::onDisconnected called!");
}

void NetworkLagCompensator::onPacketReceived(const std::shared_ptr<INetworkConnection> & connection, const std::vector<std::byte> & message)
{
	std::scoped_lock interfaceLock(ENGINE->interfaceMutex);

	auto basePack = antilagGameConnection->retrievePack(message);
	auto * serverPack = dynamic_cast<CPackForServer *>(basePack.get());

	NetworkLagPredictionTestVisitor packVisitor;
	serverPack->visit(packVisitor);
	if(!packVisitor.canBeApplied())
		return;

	logGlobal->trace("Predicting effects of pack '%s'", typeid(*serverPack).name());

	NetworkLagReplyPrediction newPrediction;
	newPrediction.requestID = serverPack->requestID;
	newPrediction.senderID = serverPack->player;
	predictedReplies.push_back(std::move(newPrediction));

	try
	{
		CGameHandler gameHandler(*this, gameState);
		gameHandler.handleReceivedPack(GameConnectionID::FIRST_CONNECTION, *serverPack);
	}
	catch(const RollbackNotSupportedException &)
	{
		return;
	}
}

void NetworkLagCompensator::tryPredictReply(const CPackForServer & request)
{
	antilagGameConnection->sendPack(request);
	logGlobal->trace("Scheduled prediction of effects of pack '%s'", typeid(request).name());
}

bool NetworkLagCompensator::verifyReply(CPackForClient & pack)
{
	logGlobal->trace("Verifying reply: received pack '%s'", typeid(pack).name());

	const auto * packageReceived = dynamic_cast<const PackageReceived *>(&pack);

	if(packageReceived)
	{
		assert(currentPackageID == invalidPackageID);

		if(!predictedReplies.empty() && predictedReplies.front().requestID == packageReceived->requestID)
		{
			[[maybe_unused]] const auto & nextPrediction = predictedReplies.front();
			assert(nextPrediction.senderID == packageReceived->player);
			assert(nextPrediction.requestID == packageReceived->requestID);
			currentPackageID = packageReceived->requestID;
		}
	}

	if(currentPackageID == invalidPackageID)
	{
		// this is system package or reply to actions of another player
		// unconfirmed predictions were applied on top of state that this pack may change, so they can not be kept
		NetworkLagIndependentPackVisitor visitor;
		pack.visit(visitor);
		if(!visitor.isIndependent() && !leavesPredictionsAlone(pack))
		{
			if(!predictedReplies.empty())
				logGlobal->info("Lag compensation: '%s' arrived, %d foretold answers are taken back", typeid(pack).name(), static_cast<int>(predictedReplies.size()));
			rollbackAllPredictions();
		}
		else
			keepWhatOthersUncovered(pack);
		return false;
	}

	NetworkLagPredictedPack received;
	received.remember(pack);

	if(received.predictedPackData == predictedReplies.front().writtenPacks.front().predictedPackData)
	{
		// DMB (S757D): what the server's step uncovers and ours did not is shown now, so that nothing it saw is lost
		FoWChange unseen;
		std::set_difference(received.uncovered.begin(), received.uncovered.end(), predictedReplies.front().writtenPacks.front().uncovered.begin(),
			predictedReplies.front().writtenPacks.front().uncovered.end(), std::inserter(unseen.tiles, unseen.tiles.end()));

		// Our prediction was sucessful - drop rollback information for this pack
		predictedReplies.front().writtenPacks.erase(predictedReplies.front().writtenPacks.begin());

		const bool complete = predictedReplies.front().writtenPacks.empty();
		if(complete)
		{
			predictedReplies.erase(predictedReplies.begin());
			currentPackageID = invalidPackageID;
		}

		if(const auto * step = dynamic_cast<const TryMoveHero *>(&pack); step && !unseen.tiles.empty())
			if(const auto * hero = gameState->getHero(step->id))
			{
				unseen.player = hero->getOwner();
				unseen.mode = ETileVisibility::REVEALED;
				GAME->server().client->handlePack(unseen);
			}

		if(complete)
			// predicted PackageApplied was not delivered to client, so the one from server must be
			return dynamic_cast<const PackageApplied *>(&pack) == nullptr;
	}
	else
	{
		// Prediction was incorrect. Later predictions were applied on top of this one and may depend on it,
		// so all of them are rolled back and real server packs are used instead
		rollbackAllPredictions();
		return false;
	}

	return true;
}

// DMB (S1009): the number of the battle a pack is about, or none for a pack that is not about a battle
template<typename... Packs>
static BattleID battleOf(const CPackForClient & pack)
{
	BattleID found = BattleID::NONE;
	const auto look = [&found](const auto * battlePack)
	{
		if(battlePack)
			found = battlePack->battleID;
	};
	(look(dynamic_cast<const Packs *>(&pack)), ...);
	return found;
}

// DMB (S1009): the hero a pack names in one of its fields, for the kinds listed where this is called
template<typename Pack>
static void heroNamed(const CPackForClient & pack, ObjectInstanceID Pack::* field, ObjectInstanceID & found)
{
	if(const auto * named = dynamic_cast<const Pack *>(&pack))
		found = named->*field;
}

// DMB (S1009): the player a pack of one of these kinds is about, or CANNOT_DETERMINE for a pack of another kind
template<typename... Packs>
static PlayerColor playerNamed(const CPackForClient & pack)
{
	PlayerColor found = PlayerColor::CANNOT_DETERMINE;
	const auto look = [&found](const auto * named)
	{
		if(named)
			found = named->player;
	};
	(look(dynamic_cast<const Packs *>(&pack)), ...);
	return found;
}

// DMB (S1009): a step's undo hides what the step uncovered. What an ally's pack that is left alone uncovers stays uncovered: for the server
// it is seen already and it will not be sent again.
void NetworkLagCompensator::keepWhatOthersUncovered(const CPackForClient & pack)
{
	const FowTilesType * seen = nullptr;
	PlayerColor by = PlayerColor::CANNOT_DETERMINE;
	if(const auto * step = dynamic_cast<const TryMoveHero *>(&pack))
	{
		if(const auto * mover = gameState->getHero(step->id))
		{
			by = mover->getOwner();
			seen = &step->fowRevealed;
		}
	}
	else if(const auto * fog = dynamic_cast<const FoWChange *>(&pack); fog && fog->mode == ETileVisibility::REVEALED)
	{
		by = fog->player;
		seen = &fog->tiles;
	}
	const auto * team = seen ? gameState->getPlayerTeam(by) : nullptr;
	if(!team)
		return;
	for(auto & reply : predictedReplies)
		for(auto & prediction : reply.writtenPacks)
			for(auto & undo : prediction.rollbackPacks)
				if(auto * hide = dynamic_cast<FoWChange *>(undo.get()); hide && hide->mode == ETileVisibility::HIDDEN && team->players.count(hide->player))
					for(const auto & tile : *seen)
						hide->tiles.erase(tile);
}

// DMB (S1009): 1.8.0 takes every foretold step back for any pack that is not an answer (983f9f27f0), so a
// guest's hero jumped back whenever another player did anything in simultaneous turns. What is about another player alone changes nothing the
// foretold steps stood on. Everything not judged here still takes them back.
bool NetworkLagCompensator::leavesPredictionsAlone(const CPackForClient & pack) const
{
	if(predictedReplies.empty())
		return true;

	std::set<PlayerColor> walking;
	std::set<ObjectInstanceID> walkers;
	std::vector<int3> walked;
	bool arranging = false; // an arrangement of our own army is foretold and not yet answered
	for(const auto & reply : predictedReplies)
		for(const auto & prediction : reply.writtenPacks)
		{
			arranging = arranging || prediction.arranges;
			if(prediction.walked.empty())
				continue;
			const auto * walker = gameState->getHero(prediction.walker);
			if(!walker)
				return false;
			walking.insert(walker->getOwner());
			walkers.insert(prediction.walker);
			// a step's positions are the hero's own, one to the side of the map tile it stands on
			for(const int3 & position : prediction.walked)
				walked.push_back(walker->convertToVisitablePos(position));
		}

	// true for a player who is none of those whose steps are foretold
	const auto another = [&walking](PlayerColor player)
	{
		return !walking.empty() && player.isValidPlayer() && !walking.count(player);
	};
	const auto anothersHero = [this, &another](ObjectInstanceID id)
	{
		const auto * hero = gameState->getHero(id);
		return hero && another(hero->getOwner());
	};

	// Another player's step. Only one that touches a tile of ours matters: every foretold step is compared with the server's answer anyway,
	// and allies walking together uncover the same tiles all the time.
	if(const auto * step = dynamic_cast<const TryMoveHero *>(&pack))
	{
		// (a visit from the tile beside it, which is how a pile is taken, is a step that ends on the pile; a step into a
		// guard's reach names the tile the hero is attacked from. Boarding, landing, a gate and a refused step are judged the same way.)
		const auto * mover = gameState->getHero(step->id);
		if(!mover || walking.count(mover->getOwner()))
			return false;
		if(step->attackedFrom.isValid() && vstd::contains(walked, step->attackedFrom))
			return false;
		return !vstd::contains(walked, mover->convertToVisitablePos(step->start)) && !vstd::contains(walked, mover->convertToVisitablePos(step->end));
	}

	// true for a map tile within a step of one a walking hero of ours stands on or steps to
	const auto nearOurWay = [&walked](const int3 & tile)
	{
		return std::any_of(walked.begin(), walked.end(), [&tile](const int3 & ours)
		{
			return tile.z == ours.z && std::abs(tile.x - ours.x) <= 1 && std::abs(tile.y - ours.y) <= 1;
		});
	};

	// true for an object that is not ours and is more than a step away from every tile of ours
	const auto outOfOurWay = [this, &walking, &walkers, &nearOurWay](ObjectInstanceID id)
	{
		const auto * object = std::as_const(*gameState).getObjInstance(id);
		if(walking.empty() || !object || walking.count(object->getOwner()) || walkers.count(id))
			return false;
		auto covered = object->getBlockedPos();
		if(object->isVisitable())
			covered.insert(object->visitablePos());
		return std::none_of(covered.begin(), covered.end(), nearOurWay);
	};
	if(const auto * removed = dynamic_cast<const RemoveObject *>(&pack))
		return another(removed->initiator) && outOfOurWay(removed->objectID); // taken off the map by another player
	if(const auto * changed = dynamic_cast<const SetObjectProperty *>(&pack))
		return outOfOurWay(changed->id); // a building another player's visit flags or changes

	// A battle none of whose sides is a walking player: its start and every pack after it
	const BattleID battle = battleOf<BattleStart, BattleNextRound, BattleTacticsEnded, BattleSetActiveStack, BattleCancelled, BattleResultAccepted,
		BattleResult, BattleLogMessage, BattleStackMoved, BattleUnitsChanged, BattleAttack, StartAction, EndAction, BattleSpellCast, StacksInjured,
		BattleResultsApplied, BattleEnded, BattleObstaclesChanged, CatapultAttack, BattleSetStackProperty, BattleTriggerEffect, BattleAnimationPlayed,
		BattleUpdateGateState, SetStackEffect>(pack);
	if(battle != BattleID::NONE)
	{
		const auto * start = dynamic_cast<const BattleStart *>(&pack);
		const BattleInfo * info = start ? start->info.get() : gameState->getBattle(battle);
		if(!info || walking.empty())
			return false;
		return !walking.count(info->getSidePlayer(BattleSide::ATTACKER)) && !walking.count(info->getSidePlayer(BattleSide::DEFENDER));
	}

	// A hero another player hires, not next to our way
	if(const auto * recruited = dynamic_cast<const HeroRecruited *>(&pack))
	{
		const auto * walker = walkers.empty() ? nullptr : gameState->getHero(*walkers.begin());
		return walker && another(recruited->player) && !nearOurWay(walker->convertToVisitablePos(recruited->tile));
	}

	// An army that is not a walking player's being arranged or taught, the monsters' of a battle included. While an arrangement of our own is
	// foretold beside the walk, every such pack takes back.
	const auto notOurArmy = [this, &walking, arranging](ObjectInstanceID id)
	{
		const auto * army = std::as_const(*gameState).getObjInstance(id);
		return army && !arranging && !walking.empty() && !walking.count(army->getOwner());
	};
	if(const auto * all = dynamic_cast<const BulkRebalanceStacks *>(&pack))
		return std::all_of(all->moves.begin(), all->moves.end(), [&notOurArmy](const RebalanceStacks & move)
		{
			return notOurArmy(move.srcArmy) && notOurArmy(move.dstArmy);
		});
	if(const auto * bonus = dynamic_cast<const GiveBonus *>(&pack))
	{
		if(bonus->who == GiveBonus::ETarget::PLAYER)
			return another(bonus->id.as<PlayerColor>());
		return bonus->who != GiveBonus::ETarget::BATTLE && notOurArmy(bonus->id.as<ObjectInstanceID>());
	}
	// an artifact named by itself: one that no walking hero of ours has
	const auto notOnOurHeroes = [this, &walkers](const ArtifactInstanceID & artifact)
	{
		return !walkers.empty() && std::none_of(walkers.begin(), walkers.end(), [this, &artifact](ObjectInstanceID id)
		{
			const auto * hero = gameState->getHero(id);
			return !hero || hero->getArtByInstanceId(artifact);
		});
	};
	if(const auto * grown = dynamic_cast<const GrowUpArtifact *>(&pack))
		return notOnOurHeroes(grown->id);
	if(const auto * used = dynamic_cast<const DischargeArtifact *>(&pack))
		return used->artLoc ? notOurArmy(used->artLoc->artHolder) : notOnOurHeroes(used->id);
	if(const auto * swapped = dynamic_cast<const SwapStacks *>(&pack))
		return notOurArmy(swapped->srcArmy) && notOurArmy(swapped->dstArmy);
	if(const auto * moved = dynamic_cast<const RebalanceStacks *>(&pack))
		return notOurArmy(moved->srcArmy) && notOurArmy(moved->dstArmy);
	if(const auto * added = dynamic_cast<const InsertNewStack *>(&pack))
		return notOurArmy(added->army);
	if(const auto * counted = dynamic_cast<const ChangeStackCount *>(&pack))
		return notOurArmy(counted->army);
	if(const auto * retyped = dynamic_cast<const SetStackType *>(&pack))
		return notOurArmy(retyped->army);
	if(const auto * erased = dynamic_cast<const EraseStack *>(&pack))
		return notOurArmy(erased->army);
	if(const auto * trained = dynamic_cast<const GiveStackExperience *>(&pack))
		return notOurArmy(trained->id);
	// artifacts gained, put on, passed about or lost by a hero that is not ours
	if(const auto * moved = dynamic_cast<const BulkMoveArtifacts *>(&pack))
		return notOurArmy(moved->srcArtHolder) && notOurArmy(moved->dstArtHolder);
	if(const auto * gained = dynamic_cast<const NewArtifact *>(&pack))
		return notOurArmy(gained->artHolder);
	if(const auto * put = dynamic_cast<const PutArtifact *>(&pack))
		return notOurArmy(put->al.artHolder);
	if(const auto * lost = dynamic_cast<const BulkEraseArtifacts *>(&pack))
		return notOurArmy(lost->artHolder);
	if(const auto * joined = dynamic_cast<const AssembledArtifact *>(&pack))
		return notOurArmy(joined->al.artHolder);
	if(const auto * parted = dynamic_cast<const DisassembledArtifact *>(&pack))
		return notOurArmy(parted->al.artHolder);

	// what one player is told, asked or has, by its name: their own windows and questions, their turn, resources, tavern, quests, view
	const PlayerColor named = playerNamed<PlayerBlocked, SetResources, InfoWindow, BlockingDialog, SetAvailableHero, PlayerStartsTurn,
		PlayerEndsTurn, ExchangeDialog, CommanderLevelUp, AddQuest, DaysWithoutTown, CenterView, ShowWorldViewEx, PlayerCheated,
		ChangeArtifactsCostume>(pack);
	if(named != PlayerColor::CANNOT_DETERMINE)
		return another(named);

	// what happens to one hero: another player's
	ObjectInstanceID hero = ObjectInstanceID::NONE;
	heroNamed(pack, &SetMovePoints::hid, hero);
	heroNamed(pack, &SetMana::hid, hero);
	heroNamed(pack, &SetHeroExperience::id, hero);
	heroNamed(pack, &SetPrimarySkill::id, hero);
	heroNamed(pack, &SetSecSkill::id, hero);
	heroNamed(pack, &HeroLevelUp::heroId, hero);
	heroNamed(pack, &ChangeSpells::hid, hero);
	heroNamed(pack, &SetCommanderProperty::heroid, hero);
	heroNamed(pack, &HeroVisitCastle::hid, hero);
	heroNamed(pack, &HeroVisit::heroId, hero);
	heroNamed(pack, &ChangeObjectVisitors::hero, hero); // who has been where; a pack that clears the record names no hero
	heroNamed(pack, &GarrisonDialog::hid, hero);
	heroNamed(pack, &TeleportDialog::hero, hero);
	heroNamed(pack, &OpenWindow::visitor, hero);
	heroNamed(pack, &AdvmapSpellCast::casterID, hero);
	heroNamed(pack, &ChangeFormation::hid, hero);
	heroNamed(pack, &ChangeTactics::hid, hero);
	if(hero != ObjectInstanceID::NONE)
		return anothersHero(hero);

	// closes a window by its number, or changes nothing on the map
	if(dynamic_cast<const QuestionResolved *>(&pack) || dynamic_cast<const SimturnsContactStatus *>(&pack) || dynamic_cast<const ResponseStatistic *>(&pack))
		return true;

	// what another team's heroes see is their own; what our team's see stays seen (keepWhatOthersUncovered), what is hidden from us takes back
	if(const auto * fog = dynamic_cast<const FoWChange *>(&pack))
	{
		if(fog->mode == ETileVisibility::REVEALED)
			return true;
		const auto * team = gameState->getPlayerTeam(fog->player);
		return team && !walking.empty() && std::none_of(walking.begin(), walking.end(), [team](PlayerColor ours){ return team->players.count(ours) > 0; });
	}
	if(const auto * changed = dynamic_cast<const SetRewardableConfiguration *>(&pack))
		return outOfOurWay(changed->objectID);

	if(const auto * stock = dynamic_cast<const SetAvailableCreatures *>(&pack))
	{
		// what a dwelling or a town has for hire: no step stands on it, ours too stay out of caution
		const auto * dwelling = std::as_const(*gameState).getObjInstance(stock->tid);
		return dwelling && !walking.empty() && !walking.count(dwelling->getOwner());
	}
	if(const auto * guests = dynamic_cast<const SetHeroesInTown *>(&pack))
	{
		const auto * town = gameState->getTown(guests->tid); // who stands in that town; an ally's town can be the one we stand in
		return town && another(town->getOwner()) && !nearOurWay(town->visitablePos());
	}
	if(const auto * built = dynamic_cast<const NewStructures *>(&pack))
	{
		const auto * town = gameState->getTown(built->tid);
		return town && another(town->getOwner()) && !nearOurWay(town->visitablePos());
	}
	// the stock of the artifact markets
	return dynamic_cast<const SetAvailableArtifacts *>(&pack) != nullptr;
}

void NetworkLagCompensator::rollbackAllPredictions()
{
	undoing = true; // S1009: read by HeroMovementController
	const auto undone = vstd::makeScopeGuard([](){ undoing = false; }); // also when a pack of the undo throws
	// DMB (S757T): the bars of the turns do not run back and forth while predicted steps are taken back
	const bool takingBack = !predictedReplies.empty() && adventureInt;
	if(takingBack)
		adventureInt->onTurnBarsTakingBack(true);
	// S1009: said in the log, so that a pull back can be counted in a player's own files
	int walkedBack = 0;
	for(const auto & reply : predictedReplies)
		for(const auto & prediction : reply.writtenPacks)
			for(const auto & pack : prediction.rollbackPacks)
				walkedBack += dynamic_cast<const TryMoveHero *>(pack.get()) != nullptr;
	if(walkedBack)
		logGlobal->info("Lag compensation: %d foretold steps taken back", walkedBack);

	for(auto & reply : std::views::reverse(predictedReplies))
	{
		for(auto & prediction : std::views::reverse(reply.writtenPacks))
		{
			for(auto & pack : prediction.rollbackPacks)
				GAME->server().client->handlePack(*pack);
		}
	}
	predictedReplies.clear();
	currentPackageID = invalidPackageID;
	if(takingBack)
		adventureInt->onTurnBarsTakingBack(false);
}

void NetworkLagCompensator::setState(EServerState value)
{
	// no-op
}

EServerState NetworkLagCompensator::getState() const
{
	return EServerState::GAMEPLAY;
}

bool NetworkLagCompensator::canSaveGame() const
{
	return false; // predictions must not write saves, the real server makes them
}

bool NetworkLagCompensator::isPlayerHost(const PlayerColor & color) const
{
	return false; // TODO?
}

bool NetworkLagCompensator::hasPlayerAt(PlayerColor player, GameConnectionID c) const
{
	return true; // TODO?
}

bool NetworkLagCompensator::hasBothPlayersAtSameConnection(PlayerColor left, PlayerColor right) const
{
	return false; // TODO?
}

void NetworkLagCompensator::applyPack(CPackForClient & pack)
{
	PackRollbackGeneratorVisitor visitor(*gameState);
	pack.visit(visitor);
	if(!visitor.canBeRolledBack())
	{
		logGlobal->trace("Prediction not possible: pack '%s'", typeid(pack).name());
		throw RollbackNotSupportedException(std::string("Prediction not possible ") + typeid(pack).name());
	}

	logGlobal->trace("Prediction: pack '%s'", typeid(pack).name());

	NetworkLagPredictedPack predictedPack;
	predictedPack.remember(pack);
	predictedPack.rollbackPacks = visitor.acquireRollbackPacks();
	predictedReplies.back().writtenPacks.push_back(std::move(predictedPack));

	// Client reacts to PackageApplied by sending follow-up requests, such as next step of hero movement.
	// Such requests can not be rolled back, so the client only receives PackageApplied once server confirms it
	if(dynamic_cast<const PackageApplied *>(&pack) != nullptr)
		return;

	GAME->server().client->handlePack(pack);
}

void NetworkLagCompensator::sendPack(CPackForClient & pack, GameConnectionID connectionID)
{
	applyPack(pack);
}
