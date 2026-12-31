/*
 * CRewardableObject.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */

#include "StdInc.h"
#include "CRewardableObject.h"

#include "../CPlayerState.h"
#include "../CConfigHandler.h"
#include "../CCreatureHandler.h"
#include "../GameLibrary.h"
#include "../CBonusTypeHandler.h"
#include "../CSkillHandler.h"
#include "../callback/GameRandomizer.h"
#include "../entities/ResourceTypeHandler.h"
#include "../entities/artifact/CArtifact.h"
#include "../spells/CSpellHandler.h"
#include "../texts/CGeneralTextHandler.h"
#include "../texts/Languages.h"
#include "../IGameSettings.h"
#include "../battle/BattleLayout.h"
#include "../callback/IGameInfoCallback.h"
#include "../callback/IGameEventCallback.h"
#include "../json/JsonNode.h"
#include "../gameState/CGameState.h"
#include "../mapObjectConstructors/AObjectTypeHandler.h"
#include "../mapObjectConstructors/CRewardableConstructor.h"
#include "CGHeroInstance.h"
#include "../networkPacks/PacksForClient.h"
#include "../networkPacks/PacksForClientBattle.h"
#include "../networkPacks/StackLocation.h"
#include "../serializer/JsonSerializeFormat.h"

#include <vstd/RNG.h>

#include <cctype>
#include <mutex>

const IObjectInterface * CRewardableObject::getObject() const
{
	return this;
}

void CRewardableObject::markAsScouted(IGameEventCallback & gameEvents, const CGHeroInstance * hero) const
{
	ChangeObjectVisitors cov(ChangeObjectVisitors::VISITOR_ADD_PLAYER, id, hero->id);
	gameEvents.sendAndApply(cov);
}

bool CRewardableObject::isGuarded() const
{
	return stacksCount() > 0;
}

void CRewardableObject::onHeroVisit(IGameEventCallback & gameEvents, const CGHeroInstance *hero) const
{
	if(!wasScouted(hero->getOwner()))
	{
		ChangeObjectVisitors cov(ChangeObjectVisitors::VISITOR_SCOUTED, id, hero->id);
		gameEvents.sendAndApply(cov);
	}

	if (!isGuarded())
	{
		doHeroVisit(gameEvents, hero);
	}
	else if (configuration.forceCombat)
	{
		doStartBattle(gameEvents, hero);
	}
	else
	{
		auto guardedIndexes = getAvailableRewards(hero, Rewardable::EEventType::EVENT_GUARDED);
		auto guardedReward = configuration.info.at(guardedIndexes.at(0));

		// ask player to confirm attack
		BlockingDialog bd(true, false);
		bd.player = hero->getOwner();
		bd.text = guardedReward.message;
		bd.components = getPopupComponents(hero->getOwner());

		gameEvents.showBlockingDialog(&bd);
	}
}

void CRewardableObject::experienceApplied(IGameEventCallback & gameEvents, const CGHeroInstance *hero, const JsonNode & visitState) const
{
	resumeAfterExperience(gameEvents, hero, visitState);
}

void CRewardableObject::battleFinished(IGameEventCallback & gameEvents, const CGHeroInstance *hero, const BattleResult &result) const
{
	if (result.winner == BattleSide::ATTACKER)
	{
		while(!stacks.empty())
		{
			logMod->warn("Attacker won, but defender still has remaining units in configurable map objects! Make sure that guards configuration is valid!");
			gameEvents.eraseStack(StackLocation(id, stacks.begin()->first));
		}

		doHeroVisit(gameEvents, hero);
	}
}

void CRewardableObject::garrisonDialogClosed(IGameEventCallback & gameEvents, const CGHeroInstance *hero, const JsonNode & visitState) const
{
	closeGarrisonDialog(gameEvents, hero, visitState);
}

bool CRewardableObject::closeGarrisonDialog(IGameEventCallback & gameEvents, const CGHeroInstance *hero, const JsonNode & visitState) const
{
	// if visitor received creatures as rewards, but does not have free slots, he will leave some units
	// inside rewardable object, which might get treated as guards later
	while(!stacks.empty())
		gameEvents.eraseStack(StackLocation(id, stacks.begin()->first));

	return resumeAfterGarrison(gameEvents, hero, visitState);
}

void CRewardableObject::doStartBattle(IGameEventCallback & gameEvents, const CGHeroInstance * hero) const
{
	auto layout = BattleLayout::createLayout(*cb, configuration.guardsLayout, hero, this);
	gameEvents.startBattle(hero, this, visitablePos(), hero, nullptr, layout, nullptr);
}

void CRewardableObject::blockingDialogAnswered(IGameEventCallback & gameEvents, const CGHeroInstance * hero, int32_t answer, const JsonNode & visitState) const
{
	answerBlockingDialog(gameEvents, hero, answer, visitState);
}

bool CRewardableObject::answerBlockingDialog(IGameEventCallback & gameEvents, const CGHeroInstance * hero, int32_t answer, const JsonNode & visitState) const
{
	// A reward choice carries what it offered, the question whether to attack the guards nothing
	if(!visitState.isNull())
		return onBlockingDialogAnswered(gameEvents, hero, answer, visitState);

	if(!isGuarded())
		throw std::runtime_error("Object at " + visitablePos().toString() + " got an answer to a question it did not ask");

	if(!answer)
		return false;

	doStartBattle(gameEvents, hero);
	return true;
}

void CRewardableObject::markAsVisited(IGameEventCallback & gameEvents, const CGHeroInstance * hero) const
{
	gameEvents.setObjPropertyValue(id, ObjProperty::REWARD_CLEARED, true);

	ChangeObjectVisitors cov(ChangeObjectVisitors::VISITOR_ADD_HERO, id, hero->id);
	gameEvents.sendAndApply(cov);
}

bool CRewardableObject::wasVisitedBefore(const CGHeroInstance * contextHero) const
{
	switch (configuration.visitMode)
	{
		case Rewardable::VISIT_UNLIMITED:
			return false;
		case Rewardable::VISIT_ONCE:
			return onceVisitableObjectCleared;
		case Rewardable::VISIT_PLAYER:
			return cb->getPlayerState(contextHero->getOwner())->visitedObjects.count(ObjectInstanceID(id)) != 0;
		case Rewardable::VISIT_PLAYER_GLOBAL:
			return cb->getPlayerState(contextHero->getOwner())->visitedObjectsGlobal.count({ID, subID}) != 0;
		case Rewardable::VISIT_BONUS:
			return contextHero->hasBonusFrom(BonusSource::OBJECT_TYPE, BonusSourceID(ID));
		case Rewardable::VISIT_HERO:
			return contextHero->visitedObjects.count(ObjectInstanceID(id));
		case Rewardable::VISIT_LIMITER:
			return configuration.visitLimiter.heroAllowed(contextHero);
		default:
			return false;
	}
}

bool CRewardableObject::wasVisited(PlayerColor player) const
{
	switch (configuration.visitMode)
	{
		case Rewardable::VISIT_UNLIMITED:
		case Rewardable::VISIT_BONUS:
		case Rewardable::VISIT_HERO:
		case Rewardable::VISIT_LIMITER:
			return false;
		case Rewardable::VISIT_ONCE:
		case Rewardable::VISIT_PLAYER:
			return cb->getPlayerState(player)->visitedObjects.count(ObjectInstanceID(id)) != 0;
		case Rewardable::VISIT_PLAYER_GLOBAL:
			return cb->getPlayerState(player)->visitedObjectsGlobal.count({ID, subID}) != 0;
		default:
			return false;
	}
}

bool CRewardableObject::wasScouted(PlayerColor player) const
{
	return vstd::contains(cb->getPlayerTeam(player)->scoutedObjects, ObjectInstanceID(id));
}

bool CRewardableObject::wasVisited(const CGHeroInstance * h) const
{
	switch (configuration.visitMode)
	{
		case Rewardable::VISIT_BONUS:
			return h->hasBonusFrom(BonusSource::OBJECT_TYPE, BonusSourceID(ID));
		case Rewardable::VISIT_HERO:
			return h->visitedObjects.count(ObjectInstanceID(id));
		case Rewardable::VISIT_LIMITER:
			return wasScouted(h->getOwner()) && configuration.visitLimiter.heroAllowed(h);
		default:
			return wasVisited(h->getOwner());
	}
}

namespace
{
/// DMB (K, October 8th, item 21): what an adventure map building does, shown under its pop-up text. The prize comes from the building TYPE's own reward table,
/// sampled with a randomizer of its own (never the roll this building has: that would give the prize away), as ranges; the guards are named with the game's
/// quantity words, and the threat against the selected hero is worded as upstream words it for wandering monsters.
struct Range
{
	int lo = std::numeric_limits<int>::max();
	int hi = 0;

	void add(int value)
	{
		lo = std::min(lo, value);
		hi = std::max(hi, value);
	}

	bool any() const { return hi > 0; }
	std::string text() const { return lo == hi ? std::to_string(hi) : std::to_string(lo) + " to " + std::to_string(hi); }
};

/// how long a hero bonus lasts, as a phrase that follows its value (nothing for a permanent one)
std::string bonusDuration(const Bonus & bonus)
{
	if(bonus.duration & BonusDuration::ONE_DAY)
		return " until the day ends";
	if(bonus.duration & BonusDuration::ONE_WEEK)
		return " until the week ends";
	if(bonus.duration & BonusDuration::N_DAYS)
		return " for " + std::to_string(bonus.turnsRemain) + (bonus.turnsRemain == 1 ? " day" : " days");
	if(bonus.duration & BonusDuration::ONE_BATTLE)
		return " in the next battle";
	return {};
}

struct PrizeSummary
{
	std::map<int, Range> resources;
	std::map<int, Range> costs;
	Range experience;
	Range levels;
	Range mana;
	int manaPercentage = -1; // refills spell points up to this share of the maximum
	size_t mostArtifacts = 0; // the most artifacts one reward gives
	size_t artifactsSeen = 0; // how many the sampled rolls gave in all
	size_t mostResourceKinds = 0; // the most resource kinds one roll of the table gives (a windmill gives one kind of several)
	bool dailyBonus = false; // a hero bonus that lasts until the end of the day: the well's mark that the hero used it today
	Range movement;
	std::map<int, Range> primary; // by primary skill
	bool secondary = false;
	std::set<ArtifactID> artifacts;
	std::set<EArtifactClass> artifactClasses;
	std::set<SpellID> spells;
	std::map<CreatureID, Range> creatures;
	std::set<std::string> bonusTexts; // the hero bonuses that have a wording of their own (sight radius, a bonus type's own description)
	std::map<std::string, std::pair<int, int>> signedBonuses; // morale and luck: the wording after the value (" luck in the next battle"), the lowest and highest value of the table
	bool otherBonuses = false;
	bool removesObject = false; // taking the reward makes the object vanish (a chest, a pile)
	bool known = false;
	// S615: which kinds of prize (kindsOf) every roll of the table gives, and which are drawn by chance
	std::set<std::string> certain;
	std::set<std::string> drawn;
	bool drawnTogether = false; // one visit can give two drawn kinds at once
	bool playerPicks = false; // some roll offers more than one reward to pick from
};

/// a prize kind by kind, as prizeParts words it: "r6" gold, "artifacts" any artifact, ...
std::set<std::string> kindsOf(const PrizeSummary & prize)
{
	std::set<std::string> kinds;
	const auto put = [&kinds](bool given, const std::string & kind)
	{
		if(given)
			kinds.insert(kind);
	};
	for(const auto & entry : prize.resources)
		put(true, "r" + std::to_string(entry.first));
	for(const auto & entry : prize.primary)
		put(true, "p" + std::to_string(entry.first));
	for(const auto & entry : prize.creatures)
		put(true, "c" + std::to_string(entry.first.getNum()));
	for(const auto & entry : prize.signedBonuses)
		put(true, "s" + entry.first);
	for(const auto & text : prize.bonusTexts)
		put(true, "b" + text);
	put(prize.experience.any(), "experience");
	put(prize.levels.any(), "levels");
	put(prize.mana.any(), "mana");
	put(prize.manaPercentage > 0, "manaPercentage");
	put(prize.movement.any(), "movement");
	put(prize.secondary, "secondary");
	put(!prize.artifacts.empty(), "artifacts");
	put(!prize.spells.empty(), "spells");
	put(prize.otherBonuses, "otherBonuses");
	return kinds;
}

/// the same prize with only these kinds
PrizeSummary onlyKinds(PrizeSummary prize, const std::set<std::string> & kinds)
{
	const auto dropped = [&kinds](const std::string & kind) { return !kinds.count(kind); };
	vstd::erase_if(prize.resources, [&](const auto & entry) { return dropped("r" + std::to_string(entry.first)); });
	vstd::erase_if(prize.primary, [&](const auto & entry) { return dropped("p" + std::to_string(entry.first)); });
	vstd::erase_if(prize.creatures, [&](const auto & entry) { return dropped("c" + std::to_string(entry.first.getNum())); });
	vstd::erase_if(prize.signedBonuses, [&](const auto & entry) { return dropped("s" + entry.first); });
	vstd::erase_if(prize.bonusTexts, [&](const auto & text) { return dropped("b" + text); });
	if(dropped("experience"))
		prize.experience = Range();
	if(dropped("levels"))
		prize.levels = Range();
	if(dropped("mana"))
		prize.mana = Range();
	if(dropped("manaPercentage"))
		prize.manaPercentage = -1;
	if(dropped("movement"))
		prize.movement = Range();
	if(dropped("secondary"))
		prize.secondary = false;
	if(dropped("artifacts"))
		prize.artifacts.clear();
	if(dropped("spells"))
		prize.spells.clear();
	if(dropped("otherBonuses"))
		prize.otherBonuses = false;
	return prize;
}

/// one reward of a rolled table added to the summary
void addReward(PrizeSummary & summary, const Rewardable::VisitInfo & info)
{
	summary.known = true;
	const auto & reward = info.reward;
	if(reward.removeObject)
		summary.removesObject = true;
	size_t kinds = 0;
	for(int i = 0; i < static_cast<int>(GameResID::COUNT); ++i)
	{
		const int amount = reward.resources[static_cast<size_t>(i)];
		if(amount > 0)
		{
			summary.resources[i].add(amount);
			++kinds;
		}
		else if(amount < 0)
			summary.costs[i].add(-amount);
	}
	summary.mostResourceKinds = std::max(summary.mostResourceKinds, kinds);
	if(reward.manaPercentage >= 0)
		summary.manaPercentage = std::max(summary.manaPercentage, static_cast<int>(reward.manaPercentage));
	if(reward.heroExperience > 0)
		summary.experience.add(reward.heroExperience);
	if(reward.heroLevel > 0)
		summary.levels.add(reward.heroLevel);
	if(reward.manaDiff > 0)
		summary.mana.add(reward.manaDiff);
	if(reward.movePoints > 0)
		summary.movement.add(reward.movePoints);
	for(size_t i = 0; i < reward.primary.size(); ++i)
		if(reward.primary[i] > 0)
			summary.primary[static_cast<int>(i)].add(reward.primary[i]);
	for(const auto & skill : reward.secondary)
		if(skill.second > 0)
			summary.secondary = true;
	summary.mostArtifacts = std::max(summary.mostArtifacts, reward.grantedArtifacts.size());
	summary.artifactsSeen += reward.grantedArtifacts.size();
	for(const auto & artifact : reward.grantedArtifacts)
	{
		summary.artifacts.insert(artifact);
		if(const auto * art = artifact.toArtifact())
			summary.artifactClasses.insert(art->aClass);
	}
	for(const auto & spell : reward.spells)
		summary.spells.insert(spell);
	for(const auto & scroll : reward.grantedScrolls)
		summary.spells.insert(scroll);
	for(const auto & creature : reward.creatures)
		if(creature.getCount() > 0)
			summary.creatures[creature.getId()].add(creature.getCount());
	const auto addBonus = [&summary](const std::shared_ptr<Bonus> & bonus, bool ofHero)
	{
		if(ofHero && (bonus->duration & BonusDuration::ONE_DAY))
			summary.dailyBonus = true;
		if(bonus->type == BonusType::NONE)
			return; // a mark with no effect of its own
		const std::string signedValue = std::string(bonus->val >= 0 ? "+" : "") + std::to_string(bonus->val);
		if(ofHero && (bonus->type == BonusType::MORALE || bonus->type == BonusType::LUCK))
		{
			// one table rolls several values of one kind (the Fountain of Fortune: -1 to +3 luck): one range, not one line per value
			const std::string wording = std::string(bonus->type == BonusType::MORALE ? " morale" : " luck") + bonusDuration(*bonus);
			auto found = summary.signedBonuses.find(wording);
			if(found == summary.signedBonuses.end())
				summary.signedBonuses[wording] = {bonus->val, bonus->val};
			else
			{
				found->second.first = std::min(found->second.first, static_cast<int>(bonus->val));
				found->second.second = std::max(found->second.second, static_cast<int>(bonus->val));
			}
		}
		else if(ofHero && bonus->type == BonusType::SIGHT_RADIUS)
			summary.bonusTexts.insert(signedValue + " sight radius" + bonusDuration(*bonus));
		else
		{
			// any other bonus: the game's own description of its type (the text its pop-ups and hero window use), in the game's language;
			// the lines are run together
			std::string description;
			try
			{
				description = LIBRARY->bth->bonusToString(bonus);
			}
			catch(const std::exception &)
			{
			}
			boost::algorithm::trim(description);
			if(!description.empty() && description.front() == '{')
			{
				// every English description is titled ("{Enchanter}\nCan cast Forest Power every turn."): the title is left out and the sentence is the prize
				// (October 14th, Reviewer pass 48: dropping them hid the Swan Pond and Fountain of Fortune spell prizes)
				const auto close = description.find('}');
				description = close == std::string::npos ? std::string() : description.substr(close + 1);
				boost::algorithm::trim(description);
				if(description.size() > 1 && std::isupper(static_cast<unsigned char>(description[0])) && std::islower(static_cast<unsigned char>(description[1])))
					description[0] = static_cast<char>(std::tolower(static_cast<unsigned char>(description[0])));
			}
			std::replace(description.begin(), description.end(), '\n', ' ');
			if(description.empty())
				summary.otherBonuses = true;
			else
			{
				if(description.back() == '.')
					description.pop_back();
				// the sentence says what the bonus does, not how long it lasts (Reviewer pass 49: the Swan Pond's Forest Power lasts one battle)
				// only the English wording is known here (Reviewer pass 55): in another language the sentence stays as the translation gives it
					const std::string lasts = Languages::getPreferredLanguage() == "english" ? bonusDuration(*bonus) : std::string();
				if(!lasts.empty() && description.compare(0, 12, "permanently ") == 0)
					description.erase(0, 12); // "permanently affected by Bless" for a bonus that lasts one battle
				summary.bonusTexts.insert(description + lasts);
			}
		}
	};
	for(const auto & bonus : reward.heroBonuses)
		addBonus(bonus, true);
	for(const auto & bonus : reward.playerBonuses)
		addBonus(bonus, false);
}

PrizeSummary summarizeTypeTable(const CRewardableObject & object, IGameInfoCallback * cb)
{
	static std::mutex lock;
	static std::map<std::pair<MapObjectID, MapObjectSubID>, PrizeSummary> cache;
	std::lock_guard guard(lock);

	const auto key = std::make_pair(object.ID, object.subID);
	if(cache.count(key))
		return cache.at(key);

	PrizeSummary summary;
	try
	{
		const auto * constructor = dynamic_cast<const CRewardableConstructor *>(&object.getObjectHandler());
		if(constructor && cb)
		{
			GameRandomizer randomizer(*cb);
			std::vector<std::set<std::string>> rolls; // the kinds in each roll of the table
			std::vector<std::set<std::string>> visits; // the kinds in each reward of a roll: what one visit gives
			bool picksOne = false; // one of a roll's rewards is drawn when a hero comes
			bool byCondition = false; // the first reward whose condition passes
			for(int sample = 0; sample < 120; ++sample)
			{
				const auto configuration = constructor->generateConfiguration(cb, randomizer, object.ID, {});
				std::set<std::string> roll;
				size_t rewards = 0;
				for(const auto & info : configuration.info)
				{
					if(info.visitType != Rewardable::EEventType::EVENT_FIRST_VISIT)
						continue;
					addReward(summary, info);
					PrizeSummary alone;
					addReward(alone, info);
					const auto kinds = kindsOf(alone);
					visits.push_back(kinds);
					roll.insert(kinds.begin(), kinds.end());
					++rewards;
				}
				rolls.push_back(roll);
				if(rewards > 1)
				{
					picksOne |= configuration.selectMode == Rewardable::SELECT_RANDOM;
					byCondition |= configuration.selectMode == Rewardable::SELECT_FIRST;
					summary.playerPicks |= configuration.selectMode == Rewardable::SELECT_PLAYER;
					if(configuration.selectMode == Rewardable::SELECT_ALL)
						visits.push_back(roll);
				}
			}
			// S615: a prize kind that is not in every roll is drawn by chance, whatever the select mode and whatever the object: the wagon, the lean-to and the
			// campfire roll their table (dice, a random resource) and then give its first reward. A table that is the same in every roll (the Idol of Fortune's two
			// kinds of days, a water wheel's later prize) has nothing drawn
			const auto everywhere = [](const std::vector<std::set<std::string>> & all, const std::string & kind)
			{
				return std::all_of(all.begin(), all.end(), [&kind](const auto & kinds) { return kinds.count(kind) > 0; });
			};
			for(const auto & kind : kindsOf(summary))
				(everywhere(rolls, kind) && (!picksOne || everywhere(visits, kind)) ? summary.certain : summary.drawn).insert(kind);
			if(byCondition && !summary.drawn.empty())
			{
				summary.drawn.insert(summary.certain.begin(), summary.certain.end());
				summary.certain.clear();
			}
			for(const auto & visit : visits)
				if(std::count_if(visit.begin(), visit.end(), [&summary](const auto & kind) { return summary.drawn.count(kind) > 0; }) > 1)
					summary.drawnTogether = true;
			if(!summary.drawn.empty())
				summary.certain.erase("otherBonuses"); // usually the engine's mark that a hero has visited: no prize to name beside others
		}
	}
	catch(const std::exception & e)
	{
		logGlobal->warn("Building info: the reward table of %d/%d could not be sampled: %s", object.ID.getNum(), object.subID.getNum(), e.what());
		summary = PrizeSummary();
	}
	cache[key] = summary;
	return summary;
}

std::string artifactClassWord(EArtifactClass artifactClass)
{
	switch(artifactClass)
	{
		case EArtifactClass::ART_TREASURE: return "treasure";
		case EArtifactClass::ART_MINOR: return "minor";
		case EArtifactClass::ART_MAJOR: return "major";
		case EArtifactClass::ART_RELIC: return "relic";
		default: return "special";
	}
}

std::string joinWords(const std::vector<std::string> & parts, const std::string & last = "and")
{
	std::string result;
	for(size_t i = 0; i < parts.size(); ++i)
	{
		if(i > 0)
			result += (i + 1 == parts.size()) ? " " + last + " " : ", ";
		result += parts[i];
	}
	return result;
}

std::vector<std::string> prizeParts(const PrizeSummary & prize, bool alternatives, bool leaveOutSpells)
{
	std::vector<std::string> gives;
	// every kind with the same amounts: the windmill's one kind of several
	bool sameAmounts = true;
	for(const auto & [res, range] : prize.resources)
		if(range.lo != prize.resources.begin()->second.lo || range.hi != prize.resources.begin()->second.hi)
			sameAmounts = false;
	if(prize.resources.size() > 1 && prize.mostResourceKinds == 1 && alternatives)
	{
		// among other alternatives (the Treasure Pile: wood or ore, experience, an artifact) each kind is its own choice with its amount, not "4 to 8 of one of wood or ore"
		for(const auto & [res, range] : prize.resources)
			gives.push_back(range.text() + " " + boost::to_lower_copy(GameResID(res).toResource()->getNameTranslated()));
	}
	else if(prize.resources.size() > 1 && prize.mostResourceKinds == 1 && sameAmounts)
	{
		// one roll gives one kind of several (a windmill): the amount, then which kinds it may be
		Range amount;
		std::vector<std::string> kinds;
		for(const auto & [res, range] : prize.resources)
		{
			amount.add(range.lo);
			amount.add(range.hi);
			kinds.push_back(boost::to_lower_copy(GameResID(res).toResource()->getNameTranslated()));
		}
		gives.push_back(amount.text() + " of one of " + joinWords(kinds, "or"));
	}
	else if(prize.resources.size() > 1 && prize.mostResourceKinds == 1)
	{
		// one roll gives one kind, and the amounts differ by kind: each kind with its own amount, as alternatives (not "up to the largest of any")
		std::vector<std::string> each;
		for(const auto & [res, range] : prize.resources)
			each.push_back(range.text() + " " + boost::to_lower_copy(GameResID(res).toResource()->getNameTranslated()));
		gives.push_back(joinWords(each, "or"));
	}
	else
	{
		for(const auto & [res, range] : prize.resources)
			gives.push_back(range.text() + " " + boost::to_lower_copy(GameResID(res).toResource()->getNameTranslated()));
	}
	for(const auto & [creature, range] : prize.creatures)
		gives.push_back(range.text() + " " + (range.hi == 1 ? creature.toEntity(LIBRARY)->getNameSingularTranslated() : creature.toEntity(LIBRARY)->getNamePluralTranslated()));
	if(prize.experience.any())
		gives.push_back(prize.experience.text() + " experience");
	if(prize.levels.any())
		gives.push_back(prize.levels.hi == 1 ? "a level" : prize.levels.text() + " levels");
	for(const auto & [skill, range] : prize.primary)
		gives.push_back("+" + range.text() + " " + LIBRARY->generaltexth->translate("core.priskill", skill));
	if(prize.secondary)
		gives.push_back("a secondary skill");
	if(prize.mana.any())
		gives.push_back(prize.mana.text() + " spell points");
	if(prize.manaPercentage >= 100)
		gives.push_back("spell points back to the maximum");
	else if(prize.manaPercentage > 0)
		gives.push_back("spell points up to " + std::to_string(prize.manaPercentage) + "% of the maximum");
	if(prize.movement.any())
		gives.push_back("movement");
	const size_t beforeArtifacts = gives.size();
	if(!prize.artifacts.empty())
	{
		// by name only where the rolls came back to the same one or two again and again: the Treasure Chest's artifact is so rare that 120 rolls may meet just two
		// of all it can give
		if(prize.artifacts.size() <= 2 && prize.artifactsSeen >= 10 * prize.artifacts.size())
		{
			for(const auto & artifact : prize.artifacts)
				gives.push_back(artifact.toEntity(LIBRARY)->getNameTranslated());
		}
		else
		{
			// named by what the pool holds, the class only for ordinary artifacts (K, October 14th: "war machines are not artifacts"; the Siege
			// Workshop printed "an artifact (special class)" and the Treasure Pile "(treasure class)")
			bool machines = false;
			bool scrolls = false;
			std::set<EArtifactClass> classes;
			const bool oneOnly = prize.mostArtifacts == 1; // "a minor, major or relic artifact" and not "a minor or major artifact and a relic"
			for(const auto & artifact : prize.artifacts)
			{
				const auto * art = artifact.toArtifact();
				if(!art)
					continue;
				if(art->getWarMachine().hasValue())
					machines = true;
				else if(art->isScroll())
					scrolls = true;
				else
					classes.insert(art->aClass);
			}
			if(machines)
				gives.push_back("a war machine");
			if(scrolls)
				gives.push_back("a spell scroll");
			std::vector<std::string> kinds;
			for(const auto & artifactClass : classes)
				if((artifactClass != EArtifactClass::ART_RELIC || oneOnly) && artifactClass != EArtifactClass::ART_SPECIAL)
					kinds.push_back(artifactClassWord(artifactClass));
			if(!kinds.empty())
				gives.push_back("a " + joinWords(kinds, "or") + " artifact");
			else if(classes.count(EArtifactClass::ART_SPECIAL))
				gives.push_back("an artifact");
			if(classes.count(EArtifactClass::ART_RELIC) && !oneOnly)
				gives.push_back("a relic");
		}
	}
	// a reward that gives one artifact gives one sort or the other (the Warrior's Tomb), not one of each (a Dragon Utopia)
	if(prize.mostArtifacts == 1 && gives.size() > beforeArtifacts + 1)
	{
		std::vector<std::string> sorts(gives.begin() + beforeArtifacts, gives.end());
		gives.resize(beforeArtifacts);
		gives.push_back(joinWords(sorts, "or"));
	}
	if(!prize.spells.empty() && !leaveOutSpells)
		gives.push_back(prize.spells.size() == 1 ? "the spell " + prize.spells.begin()->toEntity(LIBRARY)->getNameTranslated() : "a spell");
	for(const auto & [wording, range] : prize.signedBonuses)
	{
		const auto sign = [](int value) { return std::string(value >= 0 ? "+" : "") + std::to_string(value); };
		gives.push_back(range.first == range.second ? sign(range.first) + wording : sign(range.first) + " to " + sign(range.second) + wording);
	}
	for(const auto & text : prize.bonusTexts)
		gives.push_back(text);
	// a bonus with no words of its own is named only where the prize has nothing else to say (the rest is usually the engine's mark that a hero has visited)
	if(prize.otherBonuses && gives.empty())
		gives.push_back("a bonus");
	return gives;
}

/// S615 (the lead, December 24th: that line "is short and says more than the summary"): "3 to 6 of one of mercury, ore, sulfur, crystal or gems", for a prize that is
/// nothing but one resource out of at most five in the same amount (the windmill); empty for any other. Out of all six it is anything there is, and summed up.
/// The amounts of two kinds may lie one apart: a rare roll may not have met the lowest or highest of each
std::string oneOfFewResources(const PrizeSummary & prize)
{
	const auto & kinds = prize.resources;
	if(!prize.certain.empty() || prize.mostResourceKinds != 1 || kinds.size() != prize.drawn.size() || kinds.size() < 2 || kinds.size() > 5)
		return {};
	Range all;
	std::vector<std::string> names;
	for(const auto & [res, range] : kinds)
	{
		all.add(range.lo);
		all.add(range.hi);
		names.push_back(boost::to_lower_copy(GameResID(res).toResource()->getNameTranslated()));
	}
	for(const auto & [res, range] : kinds)
		if(range.lo > all.lo + 1 || range.hi < all.hi - 1)
			return {};
	return all.text() + " of one of " + joinWords(names, "or");
}

/// a prize part the object's own description already says, value and kind ("+1 luck" in the Idol of Fortune's "(+1 luck or +1 morale until next
/// battle)"); how long it lasts is not compared, the description words that its own way
bool statedIn(const std::string & part, const std::string & description)
{
	std::string core = boost::to_lower_copy(part);
	for(const char * lasts : {" in the next battle", " until the day ends", " until the week ends"})
	{
		const auto at = core.find(lasts);
		if(at != std::string::npos)
			core.erase(at);
	}
	return !core.empty() && boost::to_lower_copy(description).find(core) != std::string::npos;
}

/// a limiter's conditions in words, added to `out`; false when it holds something that is not worded here (the caller then keeps a general sentence)
bool limiterWords(const Rewardable::Limiter & limiter, std::vector<std::string> & out)
{
	if(!limiter.allOf.empty() || !limiter.anyOf.empty() || !limiter.noneOf.empty() || !limiter.heroes.empty() || !limiter.heroClasses.empty() || !limiter.players.empty()
		|| limiter.dayOfWeek > 0 || limiter.movePoints > 0 || limiter.movePercentage > 0 || !limiter.secondary.empty()
		|| !limiter.scrolls.empty() || !limiter.availableSlots.empty() || limiter.commanderAlive || limiter.hasExtraCreatures || !limiter.canReceiveCreatures.empty())
		return false;
	for(const auto value : limiter.primary)
		if(value > 0)
			return false;
	if(limiter.heroLevel > 0)
		out.push_back("hero level " + std::to_string(limiter.heroLevel) + " or higher");
	if(limiter.heroExperience > 0)
		out.push_back(std::to_string(limiter.heroExperience) + " experience");
	if(limiter.daysPassed > 0)
		out.push_back("day " + std::to_string(limiter.daysPassed) + " or later");
	if(limiter.manaPoints > 0)
		out.push_back(std::to_string(limiter.manaPoints) + " spell points");
	if(limiter.manaPercentage > 0)
		out.push_back(std::to_string(limiter.manaPercentage) + "% of the maximum spell points");
	if(limiter.canLearnSkills)
		out.push_back("a free skill slot");
	for(int i = 0; i < static_cast<int>(GameResID::COUNT); ++i)
		if(limiter.resources[static_cast<size_t>(i)] > 0)
			out.push_back(std::to_string(limiter.resources[static_cast<size_t>(i)]) + " " + boost::to_lower_copy(GameResID(i).toResource()->getNameTranslated()));
	for(const auto & artifact : limiter.artifacts)
		out.push_back("the " + artifact.toEntity(LIBRARY)->getNameTranslated());
	for(const auto & creature : limiter.creatures)
		out.push_back(std::to_string(creature.getCount()) + " " + (creature.getCount() == 1 ? creature.getCreature()->getNameSingularTranslated() : creature.getCreature()->getNamePluralTranslated()));
	for(const auto & spell : limiter.spells)
		out.push_back("the spell " + spell.toEntity(LIBRARY)->getNameTranslated());
	if(!limiter.canLearnSpells.empty())
	{
		// a hero learns spells of the 1st and 2nd level with no Wisdom (MAX_LEARNABLE_SPELL_LEVEL 2 in config/gameConfig.json); a 3rd level spell needs it
		bool needsWisdom = false;
		for(const auto & spell : limiter.canLearnSpells)
			if(spell.toEntity(LIBRARY)->getLevel() > 2)
				needsWisdom = true;
		out.push_back(needsWisdom ? "a spell book and enough Wisdom to learn the spell" : "a spell book");
	}
	return true;
}

/// S609: a reward limiter that is a choice of hero levels, each lowered by one secondary skill (the Library of Enlightenment: level 10, or 8, 6 and 4
/// with Basic, Advanced and Expert Diplomacy), in words; false when the limiter is anything else
bool levelChoiceWords(const Rewardable::Limiter & limiter, std::vector<std::string> & out)
{
	if(limiter.anyOf.empty() || !limiter.allOf.empty() || !limiter.noneOf.empty() || limiter.heroLevel > 0 || !limiter.secondary.empty())
		return false;
	int plain = -1;
	std::vector<std::string> lowered;
	for(const auto & branch : limiter.anyOf)
	{
		if(!branch || branch->heroLevel <= 0 || branch->secondary.size() > 1)
			return false;
		Rewardable::Limiter rest = *branch;
		rest.heroLevel = 0;
		rest.secondary.clear();
		std::vector<std::string> other;
		if(!limiterWords(rest, other) || !other.empty())
			return false;
		if(branch->secondary.empty())
			plain = branch->heroLevel;
		else
		{
			const auto & [skill, level] = *branch->secondary.begin();
			if(level < 1 || level > 3)
				return false;
			lowered.push_back(std::to_string(branch->heroLevel) + " with " + LIBRARY->generaltexth->translate("core.skilllev", level - 1) + " " + skill.toEntity(LIBRARY)->getNameTranslated());
		}
	}
	if(plain < 0)
		return false;
	out.push_back("hero level " + std::to_string(plain) + " or higher" + (lowered.empty() ? std::string() : " (" + joinWords(lowered) + ")"));
	return true;
}

/// the costs of a prize; a cost the object's own description already states (the School of Magic's "1000 gold") is left out, so the price is said once
std::string costText(const PrizeSummary & prize, const std::string & description)
{
	const std::string lowered = boost::to_lower_copy(description);
	std::vector<std::string> costs;
	for(const auto & [res, range] : prize.costs)
	{
		const std::string cost = range.text() + " " + boost::to_lower_copy(GameResID(res).toResource()->getNameTranslated());
		if(lowered.find(cost) == std::string::npos)
			costs.push_back(cost);
	}
	return joinWords(costs);
}

std::string quantityWord(int count)
{
	const auto quantityId = CCreature::getQuantityID(count);
	if(settings["gameTweaks"]["numericCreaturesQuantities"].Bool())
		return CCreature::getQuantityRangeStringForId(quantityId);
	return LIBRARY->generaltexth->translate("core.arraytxt", 172 + 3 * static_cast<int>(quantityId));
}

/// upstream's wording of a wandering monster's threat, for any guard army
std::string threatWord(uint64_t guardStrength, uint64_t heroStrength)
{
	const double ratio = heroStrength == 0 ? 1000.0 : static_cast<double>(guardStrength) / static_cast<double>(heroStrength);
	static const double limits[] = {0.1, 0.25, 0.6, 0.9, 1.1, 1.3, 1.8, 2.5, 4.0, 8.0, 20.0};
	int choice = 11;
	for(int i = 0; i < 11; ++i)
		if(ratio < limits[i])
		{
			choice = i;
			break;
		}
	return LIBRARY->generaltexth->translate("vcmi.adventureMap.monsterThreat.levels." + std::to_string(choice));
}
}

std::string CRewardableObject::getBuildingInfoText(PlayerColor player, const CGHeroInstance * hero) const
{
	if(!settings["general"]["buildingInfo"].Bool() || configuration.info.empty())
		return {};

	const bool guarded = isGuarded();
	// the engine marks a building as scouted for the whole team when a hero arrives (before the fight); until then the guards and the prize stay unknown
	const bool hidden = guarded && player.isValidPlayer() && !wasScouted(player);
	const auto prize = summarizeTypeTable(*this, cb);
	// when the visited state is cleared on a period, the use is per week (or per N days), not for good
	const int period = static_cast<int>(configuration.getResetDuration(cb->getCalendar()));
	const bool renews = period > 0 && configuration.resetParameters.visitors;
	const std::string every = period == 7 ? "each week" : period == 1 ? "each day" : "every " + std::to_string(period) + " days";
	bool learnsSpell = false; // the shrines: the pop-up already names the spell and shows its picture
	std::string kind;
	switch(configuration.visitMode)
	{
		case Rewardable::VISIT_ONCE: kind = renews ? "Only the first hero to visit " + every + " gets it." : "Only the first visitor gets it."; break;
		case Rewardable::VISIT_PLAYER:
		case Rewardable::VISIT_PLAYER_GLOBAL: kind = renews ? "Each player can use it once " + every + "." : "Each player can use it once."; break;
		case Rewardable::VISIT_HERO: kind = renews ? "Each hero can use it once " + every + "." : "Each hero can use it once."; break;
		case Rewardable::VISIT_BONUS: kind = prize.dailyBonus ? "Each hero can use it once a day." : "A hero that already has its bonus gets nothing more."; break;
		case Rewardable::VISIT_LIMITER:
		{
			std::vector<std::string> needs;
			bool worded = true;
			for(const auto & info : configuration.info)
			{
				if(info.visitType != Rewardable::EEventType::EVENT_FIRST_VISIT)
					continue;
				learnsSpell = learnsSpell || !info.limiter.canLearnSpells.empty();
				std::vector<std::string> mine;
				worded = worded && limiterWords(info.limiter, mine);
				for(const auto & need : mine)
					if(!vstd::contains(needs, need))
						needs.push_back(need);
			}
			if(worded && !needs.empty())
			{
				kind = "A hero needs " + joinWords(needs) + ".";
				if(!configuration.visitLimiter.spells.empty())
					kind += " A hero that already knows the spell gets nothing.";
			}
			else
				kind = "Only heroes that meet its condition can use it.";
			break;
		}
		default:
			kind = "It can be used again and again.";
			if(period > 0)
				kind = "It renews every " + std::to_string(period) + (period == 1 ? " day." : " days.");
			break;
	}
	// the object's OWN rewards say whether taking one removes it: a map-placed Pandora's Box has no type table (summarizeTypeTable knows nothing about it) but
	// CGPandoraBox::init() marks every reward as removing the object, and the generated text used to read "It can be used again and again." there
	bool removesItself = prize.removesObject;
	for(const auto & info : configuration.info)
		if(info.visitType == Rewardable::EEventType::EVENT_FIRST_VISIT && info.reward.removeObject)
			removesItself = true;
	if(removesItself)
		kind = "It disappears once taken.";
	// S609 (K, November 28th: "library of enlightenment doesn't say you have to be level 10 first in the right-click description"): when every prize
	// needs a hero level the visit rule above does not say (the Library is once per hero, and only from level 10), the level is said after it
	if(configuration.visitMode != Rewardable::VISIT_LIMITER)
	{
		std::vector<std::string> needs;
		bool restricted = false;
		for(const auto & info : configuration.info)
		{
			if(info.visitType != Rewardable::EEventType::EVENT_FIRST_VISIT)
				continue;
			std::vector<std::string> mine;
			if(!levelChoiceWords(info.limiter, mine))
			{
				restricted = false;
				break;
			}
			restricted = true;
			for(const auto & need : mine)
				if(!vstd::contains(needs, need))
					needs.push_back(need);
		}
		if(restricted && !needs.empty())
			kind += " A hero needs " + joinWords(needs) + ".";
	}
	std::string text = "\n\n" + std::string(guarded ? "Guarded: win the fight to claim it. " : "") + kind;

	if(hidden)
		return text + "\nGuards and prize: unknown until a hero of yours or an ally has visited.";

	if(guarded)
	{
		std::map<CreatureID, int> guards;
		for(const auto & slot : stacks)
			guards[slot.second->getCreatureID()] += slot.second->getCount();
		std::vector<std::string> names;
		for(const auto & [creature, count] : guards)
			names.push_back(quantityWord(count) + " " + creature.toEntity(LIBRARY)->getNamePluralTranslated());
		if(!names.empty())
			text += "\nGuards: " + joinWords(names);
	}

	if(prize.known)
	{
		// several rewards that the visitor picks from, or one of which is rolled, are alternatives; otherwise all of them are given
		size_t firstVisitRewards = 0;
		for(const auto & info : configuration.info)
			if(info.visitType == Rewardable::EEventType::EVENT_FIRST_VISIT)
				++firstVisitRewards;
		// a "select first" table gives only the first reward whose condition passes (the Idol of Fortune: luck on some days, morale on others), so
		// its rewards are alternatives too (K, October 22nd: the Idol's window said "+1 luck ... and +1 morale")
		const bool alternatives = firstVisitRewards > 1 && (configuration.selectMode == Rewardable::SELECT_PLAYER || configuration.selectMode == Rewardable::SELECT_RANDOM
			|| configuration.selectMode == Rewardable::SELECT_FIRST);
		const auto parts = prizeParts(prize, alternatives, learnsSpell);
		// the prize is not said twice: when the object's own description already states every part of it (K: "too redundant for a basegame heroes
		// entry"), the Gives line is left out, as costText leaves out a price the description states
		const std::string description = getDescriptionMessage(player, hero).toString(LIBRARY->staticTexts());
		const bool alreadySaid = !parts.empty() && std::all_of(parts.begin(), parts.end(), [&description](const std::string & part) { return statedIn(part, description); });
		// S615 (K, November 28th: "extremely long descriptions for randomized drops list should instead give a summary that says "gives a wide range of
		// random benefits" or something generic like that instead of giving a list of anything and everything someone might get"): a prize drawn by chance
		// with more than three possibilities is summed up; a short list (gold or an artifact) still says what it is, and what every visit gives is named
		// before it. A prize the player picks keeps its list
		const auto certain = prizeParts(onlyKinds(prize, prize.certain), false, learnsSpell);
		const auto drawn = prizeParts(onlyKinds(prize, prize.drawn), true, learnsSpell);
		const bool byChance = !prize.drawn.empty() && !prize.playerPicks;
		std::string gives;
		if(alreadySaid)
			gives.clear();
		else if(byChance && drawn.size() > 3 && !oneOfFewResources(prize).empty())
			gives = oneOfFewResources(prize);
		else if(byChance && drawn.size() > 3)
			gives = joinWords(certain) + (certain.empty() ? "" : certain.size() > 1 ? ", and " : " and ") + (prize.drawnTogether ? "" : "one of ") + "a wide range of random benefits";
		else if(byChance && drawn.size() > 1 && !prize.drawnTogether)
			gives = joinWords(certain) + (certain.empty() ? "" : ", and either ") + joinWords(drawn, "or");
		else if(byChance)
			gives = joinWords(prizeParts(prize, false, learnsSpell));
		else
			gives = (configuration.selectMode == Rewardable::SELECT_PLAYER && alternatives ? "your pick of "
				: configuration.selectMode == Rewardable::SELECT_RANDOM && alternatives && parts.size() > 1 ? "one of " : "") + joinWords(parts, alternatives ? "or" : "and");
		if(!gives.empty())
			text += std::string("\n") + (guarded ? "Prize: " : "Gives: ") + gives;
		if(configuration.selectMode == Rewardable::SELECT_FIRST && firstVisitRewards > 1)
		{
			// a reward that needs a later day is checked first (a water wheel gives more after the first week)
			for(const auto & info : configuration.info)
				if(info.visitType == Rewardable::EEventType::EVENT_FIRST_VISIT && info.limiter.daysPassed > 0)
				{
					text += "\nThe larger prize is given from day " + std::to_string(info.limiter.daysPassed) + " on.";
					break;
				}
		}
		const std::string costs = costText(prize, description);
		if(!costs.empty())
			text += "\nCosts: " + costs;
	}

	if(guarded && hero)
		text += "\nThreat: " + threatWord(estimateCombatValue(), hero->estimateHeroCombatValue());

	return text;
}

MetaString CRewardableObject::getDisplayTextImpl(PlayerColor player, const CGHeroInstance * hero, bool includeDescription) const
{
	MetaString result = getObjectName();

	auto appendOnNewLine = [&result](const MetaString & text)
	{
		result.appendEOL();
		result.append(text);
	};

	if (includeDescription)
	{
		if (!getDescriptionMessage(player, hero).empty())
			appendOnNewLine(getDescriptionMessage(player, hero));
	}
	else
	{
		// scouted version is included unconditionally into hover text (e.g. Shrines - "learn X spell")
		if (!getScoutedDescriptionMessage(hero).empty())
			appendOnNewLine(getDescriptionMessage(player, hero));
	}

	if (hero)
	{
		if(configuration.visitMode != Rewardable::VISIT_UNLIMITED)
			appendOnNewLine(wasVisited(hero) ? configuration.visitedTooltip : configuration.notVisitedTooltip);
	}
	else
	{
		if(configuration.visitMode == Rewardable::VISIT_PLAYER || configuration.visitMode == Rewardable::VISIT_ONCE || configuration.visitMode == Rewardable::VISIT_PLAYER_GLOBAL)
			appendOnNewLine(wasVisited(player) ? configuration.visitedTooltip : configuration.notVisitedTooltip);
	}
	// DMB: what the building does, its guards, its prize and the threat (the pop-up only)
	if(includeDescription)
	{
		// an odd mod building must never cost the player the pop-up (or the game): the extra text is left out
		try
		{
			result.appendRawString(getBuildingInfoText(player, hero));
		}
		catch(const std::exception & e)
		{
			logGlobal->warn("Building info: left out for object %d/%d: %s", ID.getNum(), subID.getNum(), e.what());
		}
	}
	return result;
}

MetaString CRewardableObject::getHoverText(PlayerColor player) const
{
	return getDisplayTextImpl(player, nullptr, false);
}

MetaString CRewardableObject::getHoverText(const CGHeroInstance * hero) const
{
	return getDisplayTextImpl(hero->getOwner(), hero, false);
}

MetaString CRewardableObject::getPopupText(PlayerColor player) const
{
	return getDisplayTextImpl(player, nullptr, true);
}

MetaString CRewardableObject::getPopupText(const CGHeroInstance * hero) const
{
	return getDisplayTextImpl(hero->getOwner(), hero, true);
}

MetaString CRewardableObject::getScoutedDescriptionMessage(const CGHeroInstance * hero) const
{
	if (configuration.info.empty())
		return {};

	auto rewardIndices = getAvailableRewards(hero, Rewardable::EEventType::EVENT_FIRST_VISIT);
	if (rewardIndices.empty() || !configuration.info[0].description.empty())
		return configuration.info[0].description;

	if (!configuration.info[rewardIndices.front()].description.empty())
		return configuration.info[rewardIndices.front()].description;

	return {};
}

MetaString CRewardableObject::getGenericDescriptionMessage() const
{
	return configuration.description;
}

MetaString CRewardableObject::getDescriptionMessage(PlayerColor player, const CGHeroInstance * hero) const
{
	if (!wasScouted(player) || configuration.info.empty())
		return getGenericDescriptionMessage();

	auto scoutedMessage = getScoutedDescriptionMessage(hero);
	if (!scoutedMessage.empty())
		return scoutedMessage;

	return getGenericDescriptionMessage();
}

std::vector<Component> CRewardableObject::getPopupComponentsImpl(PlayerColor player, const CGHeroInstance * hero) const
{
	if (!wasScouted(player))
		return {};

	if (isGuarded())
	{
		if (!cb->getSettings().getBoolean(EGameSettings::BANKS_SHOW_GUARDS_COMPOSITION))
			return {};

		std::map<CreatureID, int> guardsAmounts;
		std::vector<Component> result;

		for (auto const & slot : Slots())
			if (slot.second)
				guardsAmounts[slot.second->getCreatureID()] += slot.second->getCount();

		for (auto const & guard : guardsAmounts)
		{
			Component comp(ComponentType::CREATURE, guard.first, guard.second);
			result.push_back(comp);
		}
		return result;
	}
	else
	{
		if (!configuration.showScoutedPreview)
			return {};

		auto rewardIndices = getAvailableRewards(hero, Rewardable::EEventType::EVENT_FIRST_VISIT);
		if (rewardIndices.empty() && !configuration.info.empty())
		{
			// Object has valid config, but current hero has no rewards that he can receive.
			// Usually this happens if hero has already visited this object -> show reward using context without any hero
			// since reward may be context-sensitive - e.g. Witch Hut that gives 1 skill, but always at basic level
			return loadComponents(nullptr, {0});
		}

		if (rewardIndices.empty())
			return {};

		return loadComponents(hero, rewardIndices);
	}
}

std::vector<Component> CRewardableObject::getPopupComponents(PlayerColor player) const
{
	return getPopupComponentsImpl(player, nullptr);
}

std::vector<Component> CRewardableObject::getPopupComponents(const CGHeroInstance * hero) const
{
	return getPopupComponentsImpl(hero->getOwner(), hero);
}

void CRewardableObject::setPropertyDer(ObjProperty what, ObjPropertyID identifier)
{
	switch (what)
	{
		case ObjProperty::REWARD_CLEARED:
			onceVisitableObjectCleared = identifier.getNum();
			break;
	}
}

void CRewardableObject::newTurn(IGameEventCallback & gameEvents, IGameRandomizer & gameRandomizer) const
{
	auto calendar = cb->getCalendar();
	int currentDay = calendar.getCurrentDay();
	ui32 resetDuration = configuration.getResetDuration(calendar);
	if (resetDuration != 0 && currentDay > 1 && ((currentDay-1) % resetDuration) == 0)
	{
		if (configuration.resetParameters.rewards)
		{
			const auto & handler = dynamic_cast<const CRewardableConstructor &>(getObjectHandler());
			auto newConfiguration = handler.generateConfiguration(cb, gameRandomizer, ID, configuration.variables.preset);
			gameEvents.setRewardableObjectConfiguration(id, newConfiguration);
		}
		if (configuration.resetParameters.visitors)
		{
			gameEvents.setObjPropertyValue(id, ObjProperty::REWARD_CLEARED, false);
			ChangeObjectVisitors cov(ChangeObjectVisitors::VISITOR_CLEAR, id);
			gameEvents.sendAndApply(cov);
		}
	}
}

void CRewardableObject::initObj(IGameRandomizer & gameRandomizer)
{
	getObjectHandler().configureObject(this, gameRandomizer);
}

CRewardableObject::CRewardableObject(IGameInfoCallback *cb)
	:CArmedInstance(cb)
{}

void CRewardableObject::serializeJsonOptions(JsonSerializeFormat & handler)
{
	CArmedInstance::serializeJsonOptions(handler);
	handler.serializeStruct("rewardable", static_cast<Rewardable::Interface&>(*this));
}

void CRewardableObject::initializeGuards()
{
	clearSlots();

	// Workaround for default creature banks strings that has placeholder for object name
	// TODO: find better location for this code
	for (auto & visitInfo : configuration.info)
		visitInfo.message.replaceTextID(getObjectNameTextID());

	for (auto const & visitInfo : configuration.info)
	{
		for (auto const & guard : visitInfo.reward.guards)
		{
			auto slotID = getFreeSlot();
			if (!slotID.validSlot())
				return;

			putStack(slotID, std::make_unique<CStackInstance>(cb, guard.getId(), guard.getCount()));
		}
	}
}

bool CRewardableObject::isCoastVisitable() const
{
	return configuration.coastVisitable;
}
