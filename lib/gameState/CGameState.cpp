/*
 * CGameState.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "CGameState.h"

#include "EVictoryLossCheckResult.h"
#include "InfoAboutArmy.h"
#include "TavernHeroesPool.h"
#include "CGameStateCampaign.h"
#include "GameStatePackVisitor.h"
#include "SThievesGuildInfo.h"
#include "QuestInfo.h"

#include "../GameSettings.h"
#include "../DmbSeatBonuses.h"
#include "../CCreatureHandler.h"
#include "../mapObjects/CGDwelling.h"
#include "../CSkillHandler.h"
#include "../spells/CSpellHandler.h"
#include "../entities/building/CBuilding.h"
#include "../entities/hero/CHeroHandler.h"
#include "../texts/CGeneralTextHandler.h"
#include "../texts/Languages.h"
#include "../texts/TextOperations.h"
#include "../CPlayerState.h"
#include "../CStopWatch.h"
#include "../IGameSettings.h"
#include "../StartInfo.h"
#include "../TerrainHandler.h"
#include "../BattleFieldHandler.h"
#include "../VCMIDirs.h"
#include "../GameLibrary.h"
#include "../bonuses/BonusParameters.h"
#include "../bonuses/Limiters.h"
#include "../bonuses/Propagators.h"
#include "../bonuses/Updaters.h"
#include "../pathfinder/TurnInfo.h"
#include "../battle/BattleInfo.h"
#include "../callback/IGameInfoCallback.h"
#include "../callback/IGameRandomizer.h"
#include "../campaign/CampaignState.h"
#include "../constants/StringConstants.h"
#include "../entities/artifact/ArtifactUtils.h"
#include "../entities/artifact/CArtHandler.h"
#include "../entities/faction/CTownHandler.h"
#include "../entities/hero/CHero.h"
#include "../entities/hero/CHeroClass.h"
#include "../filesystem/ResourcePath.h"
#include "../json/JsonBonus.h"
#include "../json/JsonUtils.h"
#include "../mapObjectConstructors/AObjectTypeHandler.h"
#include "../mapObjectConstructors/CObjectClassesHandler.h"
#include "../mapObjectConstructors/DwellingInstanceConstructor.h"
#include "../mapObjects/CGHeroInstance.h"
#include "../mapObjects/CGTownInstance.h"
#include "../mapObjects/Quest.h"
#include "../mapObjects/MiscObjects.h"
#include "../mapping/CCastleEvent.h"
#include "../mapping/CMap.h"
#include "../mapping/CMapEditManager.h"
#include "../mapping/CMapService.h"
#include "../modding/IdentifierResolver.h"
#include "../modding/IdentifierStorage.h"
#include "../modding/MapGenerators.h"
#include "../modding/ModScope.h"
#include "../ScopeGuard.h"
#include "../networkPacks/NetPacksBase.h"
#include "../pathfinder/CPathfinder.h"
#include "../pathfinder/PathfinderOptions.h"
#include "../rmg/CMapGenerator.h"
#include "../serializer/CMemorySerializer.h"
#include "../spells/CSpell.h"
#include "../ScopeGuard.h"
#include "UpgradeInfo.h"
#include "mapObjects/CGPandoraBox.h"

#include <vcmi/scripting/MapEventDispatcher.h>
#include <vcmi/scripting/Service.h>
#include <vstd/RNG.h>

std::shared_mutex CGameState::mutex;

const Services * GameStateEnvironment::services() const
{
	return LIBRARY;
}

const Environment::BattleCb * GameStateEnvironment::battle(const BattleID & battleID) const
{
	return owner.getBattle(battleID);
}

const Environment::GameCb * GameStateEnvironment::game() const
{
	return &owner;
}

HeroTypeID CGameState::pickNextHeroType(vstd::RNG & randomGenerator, const PlayerColor & owner)
{
	const PlayerSettings &ps = scenarioOps->getIthPlayersSettings(owner);
	if(ps.hero.isValid() && !isUsedHero(HeroTypeID(ps.hero))) //we haven't used selected hero
	{
		return HeroTypeID(ps.hero);
	}

	return pickUnusedHeroTypeRandomly(randomGenerator, owner);
}

HeroTypeID CGameState::pickUnusedHeroTypeRandomly(vstd::RNG & randomGenerator, const PlayerColor & owner)
{
	//list of available heroes for this faction and others
	std::vector<HeroTypeID> factionHeroes;
	std::vector<HeroTypeID> otherHeroes;

	const PlayerSettings &ps = scenarioOps->getIthPlayersSettings(owner);
	for(const HeroTypeID & hid : getUnusedAllowedHeroes())
	{
		if(hid.toHeroType()->getHeroClass()->faction == ps.castle && isHeroAllowedForPlayer(hid, owner))
			factionHeroes.push_back(hid);
		else if (isHeroAllowedForPlayer(hid, owner))
			otherHeroes.push_back(hid);
	}

	// select random hero native to "our" faction
	if(!factionHeroes.empty())
	{
		return *RandomGeneratorUtil::nextItem(factionHeroes, randomGenerator);
	}

	logGlobal->warn("Cannot find free hero of appropriate faction for player %s - trying to get first available...", owner.toString());
	if(!otherHeroes.empty())
	{
		return *RandomGeneratorUtil::nextItem(otherHeroes, randomGenerator);
	}

	logGlobal->error("No free allowed heroes!");
	auto notAllowedHeroesButStillBetterThanCrash = getUnusedAllowedHeroes(true);
	if(!notAllowedHeroesButStillBetterThanCrash.empty())
		return *notAllowedHeroesButStillBetterThanCrash.begin();

	logGlobal->error("No free heroes at all!");
	throw std::runtime_error("Can not allocate hero. All heroes are already used.");
}

bool CGameState::isHeroAllowedForPlayer(const HeroTypeID & hid, const PlayerColor & owner)
{
	for(const auto & disposedHero : map->disposedHeroes)
	{
		if(disposedHero.heroId == hid)
            return disposedHero.players.count(owner);
	}
	return true;
}

Calendar CGameState::getCalendar() const
{
	return Calendar(getSettings(), day);
}

CGameState::CGameState()
	:globalEffects(BonusNodeType::GLOBAL_EFFECTS)
{
	heroesPool = std::make_unique<TavernHeroesPool>(this);
	scriptingEnvironment = std::make_unique<GameStateEnvironment>(*this);
	scriptingPool = LIBRARY->scripts()->createPoolInstance(scriptingEnvironment.get());
}

CGameState::~CGameState()
{
	// explicitly delete all ongoing battles first - BattleInfo destructor requires valid CGameState
	currentBattles.clear();
}

const IGameSettings & CGameState::getSettings() const
{
	return map->getSettings();
}

void CGameState::setSaveDirectory(const std::string & value)
{
	scenarioOps->saveDirectory = value;
	initialOpts->saveDirectory = value;

	if(scenarioOps->campState)
		scenarioOps->campState->setSaveDirectory(value);
	if(initialOpts->campState)
		initialOpts->campState->setSaveDirectory(value);
}

void CGameState::preInit(const Services * newServices)
{
	services = newServices;
}

void CGameState::init(const IMapService * mapService, StartInfo * si, IGameRandomizer & gameRandomizer, Load::ProgressAccumulator & progressTracking, bool allowSavingRandomMap)
{
	assert(services);
	// campaign is shared instead of deep-copied, only scenarioOps records the conquest
	StartInfo withoutCampaign = *si;
	withoutCampaign.campState = nullptr;
	scenarioOps = CMemorySerializer::deepCopy(withoutCampaign);
	initialOpts = CMemorySerializer::deepCopy(withoutCampaign);
	if(si->campState)
	{
		scenarioOps->campState = std::make_shared<CampaignState>(*si->campState);
		initialOpts->campState = std::make_shared<CampaignState>(*si->campState);
	}
	si = nullptr;
	auto & randomGenerator = gameRandomizer.getDefault();

	switch(scenarioOps->mode)
	{
	case EStartMode::NEW_GAME:
		initNewGame(mapService, randomGenerator, allowSavingRandomMap, progressTracking);
		break;
	case EStartMode::CAMPAIGN:
		initCampaign();
		break;
	default:
		logGlobal->error("Wrong mode: %d", static_cast<int>(scenarioOps->mode));
		return;
	}
	logGlobal->info("Map loaded!");

	day = 0;

	logGlobal->debug("Initialization:");

	initScriptVariables();
	// script `init` runs from here, so it sees the map before object randomization and hero placement -
	// it can only bind handlers by instance name, not inspect object contents
	mapEventDispatcher = LIBRARY->scripts()->createMapScriptDispatcher(*this, true);
	initGlobalBonuses();
	initPlayerStates();
	if (campaign)
		campaign->placeCampaignHeroes(randomGenerator);
	map->resolveHeroPlaceholderObjectives();
	removeHeroPlaceholders();
	initGrailPosition(randomGenerator);
	initRandomFactionsForPlayers(randomGenerator);
	randomizeMapObjects(gameRandomizer);
	placeStartingHeroes(randomGenerator);
	initOwnedObjects();
	initDifficulty();
	adjustObjectsToMapBounds();
	initHeroes(gameRandomizer);
	initStartingBonus(gameRandomizer);
	initTowns(randomGenerator);
	initTownNames(randomGenerator);
	initSeatTownBonuses(); // DMB (S380)
	placeHeroesInTowns();
	initHeroBoats(gameRandomizer);
	initMapObjects(gameRandomizer);
	buildBonusSystemTree();
	// DMB (S380): a seat's heroes start with full spell points, as stock's initHero means them to ("after all bonuses are taken into account");
	// the seat's bonuses (spell points percent, Knowledge, the starting level and artifact) reach a hero only here, when it joins its player
	for(auto & elem : players)
		if(scenarioOps->playerInfos.count(elem.first) && scenarioOps->playerInfos.at(elem.first).handicap.isCustom())
			for(auto * hero : elem.second.getHeroes())
				{
					hero->mana = hero->manaLimit();
					// S495 diagnostic (OmniAI Dev, November 24th: "Always top morale" and "Always top luck" do not show on the hero)
					// S495 Movement row (OmniAI Dev, November 24th: "Movement 150 reaches the server; not shown on a hero"): the hero's land and
					// sea movement limits, which the day's movement is set from
					logGlobal->info("S495: a hero of %s in the bonus tree: has MAX_MORALE %d, MAX_LUCK %d, morale %d, luck %d, attack %d; the player has MAX_MORALE %d; movement limit %d",
						elem.first.toString(), hero->hasBonusOfType(BonusType::MAX_MORALE), hero->hasBonusOfType(BonusType::MAX_LUCK), hero->moraleVal(),
						hero->luckVal(), hero->getPrimSkillLevel(PrimarySkill::ATTACK), elem.second.hasBonusOfType(BonusType::MAX_MORALE),
						hero->movementPointsLimit());
					// S495 "No terrain penalty" (OmniAI Dev, November 26th: a sand step costs 150 with the box ticked): the bonus on the player and on
					// the hero, and what the hero's turn information (the pathfinder's) says for sand and swamp
					{
						const auto sandSelector = Selector::typeSubtype(BonusType::NO_TERRAIN_PENALTY, BonusSubtypeID(TerrainId(ETerrainId::SAND)));
						const auto turnInfo = hero->getTurnInfo(0);
						logGlobal->info("S495: no terrain penalty of %s: the player has %d such bonuses (sand %d), the hero %d (sand %d); the hero's turn info sand %d, swamp %d",
							elem.first.toString(), static_cast<int>(elem.second.getBonuses(Selector::type()(BonusType::NO_TERRAIN_PENALTY))->size()),
							elem.second.hasBonus(sandSelector), static_cast<int>(hero->getBonuses(Selector::type()(BonusType::NO_TERRAIN_PENALTY))->size()),
							hero->hasBonus(sandSelector), turnInfo->hasNoTerrainPenalty(ETerrainId::SAND), turnInfo->hasNoTerrainPenalty(ETerrainId::SWAMP));
					}
				}
	initVisitingAndGarrisonedHeroes();
	initFogOfWar();

	for(auto & elem : teams)
	{
		map->obelisksVisited[elem.first] = 0;
	}

	logGlobal->debug("\tChecking objectives");
	map->checkForObjectives(); //needs to be run when all objects are properly placed
	rebuildObjectControlHistory();
}

void CGameState::updateEntity(Metatype metatype, int32_t index, const JsonNode & data)
{
	switch(metatype)
	{
	case Metatype::ARTIFACT_INSTANCE:
		logGlobal->error("Artifact instance update is not implemented");
		break;
	case Metatype::CREATURE_INSTANCE:
		logGlobal->error("Creature instance update is not implemented");
		break;
	case Metatype::HERO_INSTANCE:
	{
		//index is hero type
		HeroTypeID heroID(index);
		auto heroOnMap = map->getHero(heroID);
		auto heroInPool = map->tryGetFromHeroPool(heroID);

		if(heroOnMap)
		{
			heroOnMap->updateFrom(data);
		}
		else if (heroInPool)
		{
			heroInPool->updateFrom(data);
		}
		else
		{
			logGlobal->error("Update entity: hero index %s is out of range", index);
		}
		break;
	}
	case Metatype::MAP_OBJECT_INSTANCE:
	{
		CGObjectInstance * obj = getObjInstance(ObjectInstanceID(index));
		if(obj)
		{
			obj->updateFrom(data);
		}
		else
		{
			logGlobal->error("Update entity: object index %s is out of range", index);
		}
		break;
	}
	default:
		logGlobal->error("This metatype update is not implemented");
		break;
	}
}

void CGameState::updateOnLoad(const StartInfo & si)
{
	assert(services);
	repairTownHeroLinks();

	scenarioOps->playerInfos = si.playerInfos;
	for(auto & i : si.playerInfos)
	{
		// a random-map save stores the original (unpruned) StartInfo, which may list players absent from the actual game state
		if(!players.count(i.first))
			continue;
		players.at(i.first).human = i.second.isControlledByHuman();
		logGlobal->debug("Player %d is controlled by %s, team %d", i.first.getNum(), i.second.isControlledByHuman() ? "human" : "AI", players.at(i.first).team.getNum());
	}
	// pre-TOWN_NAME_TEXT_ID saves carry renames as free-form text; move them into the map container
	for(auto * town : getMap().getObjects<CGTownInstance>())
		if(!town->legacyCustomName.empty())
		{
			town->setCustomName(getMap(), town->legacyCustomName);
			town->legacyCustomName.clear();
		}

	// pre-SEER_HUT_NAME_TEXT_ID saves carry the rolled seer name as free-form text
	for(auto * hut : getMap().getObjects<SeerHut>())
		if(!hut->legacySeerName.empty())
		{
			hut->setSeerName(getMap(), hut->legacySeerName);
			hut->legacySeerName.clear();
		}

	scenarioOps->extraOptionsInfo = si.extraOptionsInfo;
	scenarioOps->turnTimerInfo = si.turnTimerInfo;
	scenarioOps->simturnsInfo = si.simturnsInfo;
}

void CGameState::repairTownHeroLinks()
{
	for(auto * town : map->getObjects<CGTownInstance>())
	{
		for(auto * slot : {&town->visitingHero, &town->garrisonHero})
		{
			const auto * hero = getHero(*slot);
			const bool garrisoned = slot == &town->garrisonHero;
			if(!slot->hasValue() || (hero && hero->getVisitedTown() == town && hero->isGarrisoned() == garrisoned && hero->visitablePos() == town->visitablePos()))
				continue;

			logGlobal->warn("Town %s: removing invalid hero assignment %d", town->getNameTextID(), slot->getNum());
			if(hero && hero->getVisitedTown() == town)
				town->setTownHero(*slot, nullptr, false);
			else
				*slot = {};
		}
		town->updateMoraleBonusFromArmy();
	}

	for(auto * hero : map->getObjects<CGHeroInstance>())
	{
		const auto * town = hero->getVisitedTown();
		if(!town || town->getVisitingHero() == hero || town->getGarrisonHero() == hero)
			continue;

		logGlobal->warn("Hero %s: removing invalid link to town %s", hero->getNameTextID(), town->getNameTextID());
		hero->detachFromBonusSystem(*this);
		hero->setVisitedTown(nullptr, false);
		hero->attachToBonusSystem(*this);
	}
}

void CGameState::initNewGame(const IMapService * mapService, vstd::RNG & randomGenerator, bool allowSavingRandomMap, Load::ProgressAccumulator & progressTracking)
{
	if(scenarioOps->createRandomMap() && !scenarioOps->mapGenOptions->getExternalGenerator().empty())
	{
		// DMB: a map generator mod makes this random map, here, where VCMI's own generator would: once
		// every player has made their choices at Begin, towns included (lib/modding/MapGenerators.h).
		// The map it writes stays in Maps/RandomMaps, and the game starts on it as on any map.
		CStopWatch sw;
		// the players' load screens follow the stages the generator announces (MapGenerators::Phase); the
		// tracker lets go of it however generation ends, a throw included
		Load::Progress generation;
		progressTracking.include(generation);
		auto letGo = vstd::makeScopeGuard([&progressTracking, &generation]()
		{
			generation.finish();
			progressTracking.exclude(generation);
		});
		const auto file = MapGenerators::generateForGame(*scenarioOps->mapGenOptions, *scenarioOps, randomGenerator.nextInt(), &generation);
		std::ifstream in(file.string(), std::ios::binary);
		const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		if(bytes.empty())
			throw std::runtime_error("the generated map could not be read: " + file.string());
		const std::string encoding = Languages::getLanguageOptions(Languages::getPreferredLanguage()).encoding;
		map = mapService->loadMap(reinterpret_cast<const uint8_t *>(bytes.data()), static_cast<int>(bytes.size()),
			file.filename().string(), ModScope::scopeBuiltin(), encoding, this);

		// as below for VCMI's own, except that the players keep the towns they chose; a player who left it on
		// Random gets the town the generator gave them, and a colour the map has not stops playing
		for(int i = 0; i < map->players.size(); ++i)
		{
			const auto & playerInfo = map->players[i];
			if(!playerInfo.canAnyonePlay())
			{
				scenarioOps->playerInfos.erase(PlayerColor(i));
				continue;
			}
			PlayerSettings & playerSettings = scenarioOps->playerInfos[PlayerColor(i)];
			playerSettings.compOnly = !playerInfo.canHumanPlay;
			if(!playerSettings.castle.hasValue())
				playerSettings.castle = playerInfo.defaultCastle();
			if(playerSettings.isControlledByAI() && playerSettings.name.empty())
				playerSettings.name = LIBRARY->generaltexth->allTexts[468];
			playerSettings.color = PlayerColor(i);
		}
		logGlobal->info("Map generator made the game's map in %i ms: %s", sw.getDiff(), file.string());
	}
	else if(scenarioOps->createRandomMap())
	{
		logGlobal->info("Create random map.");
		CStopWatch sw;

		// Gen map
		CMapGenerator mapGenerator(*scenarioOps->mapGenOptions, this, randomGenerator.nextInt());
		progressTracking.include(mapGenerator);

		map = mapGenerator.generate();
		progressTracking.exclude(mapGenerator);

		// Update starting options
		for(int i = 0; i < map->players.size(); ++i)
		{
			const auto & playerInfo = map->players[i];
			if(playerInfo.canAnyonePlay())
			{
				PlayerSettings & playerSettings = scenarioOps->playerInfos[PlayerColor(i)];
				playerSettings.compOnly = !playerInfo.canHumanPlay;
				playerSettings.castle = playerInfo.defaultCastle();
				if(playerSettings.isControlledByAI() && playerSettings.name.empty())
				{
					playerSettings.name = LIBRARY->generaltexth->allTexts[468];
				}
				playerSettings.color = PlayerColor(i);
			}
			else
			{
				scenarioOps->playerInfos.erase(PlayerColor(i));
			}
		}

		if(allowSavingRandomMap)
		{
			try
			{
				auto path = VCMIDirs::get().userDataPath() / "Maps" / "RandomMaps";
				boost::filesystem::create_directories(path);

				std::shared_ptr<CMapGenOptions> options = scenarioOps->mapGenOptions;

				const std::string templateName = options->getMapTemplate()->getName();
				const std::string dt = vstd::getDateTimeISO8601Basic(std::time(nullptr));

				const std::string fileName = boost::str(boost::format("%s_%s.vmap") % templateName % dt);
				const auto fullPath = path / fileName;

				mapService->saveMap(map, fullPath);

				logGlobal->info("Random map has been saved to:");
				logGlobal->info(TextOperations::filesystemPathToUtf8(fullPath));
			}
			catch(...)
			{
				logGlobal->error("Saving random map failed with exception");
			}
		}


		logGlobal->info("Generated random map in %i ms.", sw.getDiff());
	}
	else
	{
		logGlobal->info("Open map file: %s", scenarioOps->mapname);
		const ResourcePath mapURI(scenarioOps->mapname, EResType::MAP);
		map = mapService->loadMap(mapURI, this);
	}
}

void CGameState::initCampaign()
{
	campaign = std::make_unique<CGameStateCampaign>(this);
	map = campaign->getCurrentMap();
}

void CGameState::initScriptVariables()
{
	for(const auto & declaration : map->scriptVariableDefinitions)
		map->getScriptVariables().set(ModScope::scopeMap(), declaration.name, declaration.initialValue);

	if(scenarioOps->campState) // campaigns might override initial value
		scenarioOps->campState->seedPersistentVariables(*map);
}

void CGameState::initGlobalBonuses()
{
	const JsonNode & baseBonuses = getSettings().getValue(EGameSettings::BONUSES_GLOBAL);
	logGlobal->debug("\tLoading global bonuses");
	InstantIdentifierResolver resolver(*LIBRARY->identifiers());
	for(const auto & b : baseBonuses.Struct())
	{
		auto bonus = JsonUtils::parseBonus(b.second, resolver);
		bonus->source = BonusSource::GLOBAL;//for all
		bonus->sid = BonusSourceID(); //there is one global object
		globalEffects.addNewBonus(bonus);
	}
}

void CGameState::initDifficulty()
{
	logGlobal->debug("\tLoading difficulty settings");
	JsonNode config = JsonUtils::assembleFromFiles("config/difficulty.json");
	config.setModScope(ModScope::scopeGame()); // FIXME: should be set to actual mod

	const bool isTutorialScenario = boost::iequals(scenarioOps->mapname, "Maps/Tutorial");

	auto setDifficulty = [this, &config, isTutorialScenario](PlayerState & state, const JsonNode & json)
	{
		InstantIdentifierResolver resolver(*LIBRARY->identifiers());

		//set starting resources
		if (isTutorialScenario && state.human)
			state.resources.resolveFromJson(config["tutorial"]["resources"], resolver);
		else
			state.resources.resolveFromJson(json["resources"], resolver);

		//handicap
		const PlayerSettings &ps = scenarioOps->getIthPlayersSettings(state.color);
		state.resources += ps.handicap.startBonus;
		// DMB (S375): the bonus is kept relative to the row, so a computer seat moved to an easier tier after the host lowered its amounts could
		// land below 0; stock's own help says the total is limited to 0 (vcmi.lobby.handicap.resource)
		state.resources.removeNegative();

		// DMB (S380): the seat's movement and spell point percents, as bonuses on the player the way difficulty.json's globalBonuses are
		const auto percentBonus = [&state](BonusType type, BonusSubtypeID subtype, int percent)
		{
			if(percent == 100)
				return;
			state.addNewBonus(std::make_shared<Bonus>(BonusDuration::PERMANENT, type, BonusSource::OTHER, percent - 100, BonusSourceID(), subtype, BonusValueType::PERCENT_TO_ALL));
		};
		percentBonus(BonusType::MOVEMENT, BonusCustomSubtype::heroMovementLand, ps.handicap.percentMovement);
		percentBonus(BonusType::MOVEMENT, BonusCustomSubtype::heroMovementSea, ps.handicap.percentMovement);
		percentBonus(BonusType::MANA_PER_KNOWLEDGE_PERCENTAGE, BonusSubtypeID(), ps.handicap.percentMana);

		// DMB (S380): rows 6 to 19 of the S330 table, bonuses on the player the same way; the player passes them to its heroes, towns and
		// their troops. A number outside its row's range (DmbSeatBonuses.h) is read as the nearest end
		const auto seatNumber = [&ps](const char * key)
		{
			const DmbSeatBonusRow * row = dmbSeatBonusRow(key);
			return std::clamp<int32_t>(ps.handicap.seatValue(key, row->neutral), row->min, row->max);
		};
		const auto seatBonus = [&state](BonusType type, int value, BonusSubtypeID subtype = BonusSubtypeID(), BonusValueType valueType = BonusValueType::BASE_NUMBER)
		{
			state.addNewBonus(std::make_shared<Bonus>(BonusDuration::PERMANENT, type, BonusSource::OTHER, value, BonusSourceID(), subtype, valueType));
		};
		const auto seatAmount = [&seatBonus](BonusType type, int value, BonusSubtypeID subtype = BonusSubtypeID(), BonusValueType valueType = BonusValueType::BASE_NUMBER)
		{
			if(value != 0)
				seatBonus(type, value, subtype, valueType);
		};
		seatAmount(BonusType::MANA_REGENERATION, seatNumber("manaRegen"));
		seatAmount(BonusType::HERO_EXPERIENCE_GAIN_PERCENT, seatNumber("experience") - 100);
		seatAmount(BonusType::PRIMARY_SKILL, seatNumber("attack"), BonusSubtypeID(PrimarySkill::ATTACK));
		seatAmount(BonusType::PRIMARY_SKILL, seatNumber("defense"), BonusSubtypeID(PrimarySkill::DEFENSE));
		seatAmount(BonusType::PRIMARY_SKILL, seatNumber("power"), BonusSubtypeID(PrimarySkill::SPELL_POWER));
		seatAmount(BonusType::PRIMARY_SKILL, seatNumber("knowledge"), BonusSubtypeID(PrimarySkill::KNOWLEDGE));
		seatAmount(BonusType::LUCK, seatNumber("luck"));
		seatAmount(BonusType::MORALE, seatNumber("morale"));
		seatAmount(BonusType::SIGHT_RADIUS, seatNumber("scouting"));
		seatAmount(BonusType::STACKS_SPEED, seatNumber("speed"));
		seatAmount(BonusType::STACK_HEALTH, seatNumber("health"), BonusSubtypeID(), BonusValueType::PERCENT_TO_ALL);
		seatAmount(BonusType::GENERAL_DAMAGE_PREMY, seatNumber("damage"));
		for(int resource = 0; resource < 7; ++resource)
			seatAmount(BonusType::RESOURCES_CONSTANT_BOOST, seatNumber(("daily" + std::to_string(resource)).c_str()), BonusSubtypeID(GameResID(resource)));
		seatAmount(BonusType::UNDEAD_RAISE_PERCENTAGE, seatNumber("necromancy"));
		seatAmount(BonusType::STACK_EXPERIENCE_GAIN_PERCENT, seatNumber("creatureExperience") - 100);
		seatAmount(BonusType::SURRENDER_DISCOUNT, seatNumber("surrender"));
		// row 18: rough ground costs as much as road-free grass (the discount stops at the base cost), boarding keeps the movement, and water
		// walking and flying as the expert spells give them (no penalty)
		if(seatNumber("roughGround"))
			seatBonus(BonusType::ROUGH_TERRAIN_DISCOUNT, 1000);
		if(seatNumber("freeBoarding"))
			seatBonus(BonusType::FREE_SHIP_BOARDING, 1);
		if(seatNumber("waterWalking"))
			seatBonus(BonusType::WATER_WALKING, 0, BonusSubtypeID(), BonusValueType::INDEPENDENT_MIN);
		if(seatNumber("flying"))
			seatBonus(BonusType::FLYING_MOVEMENT, 0, BonusSubtypeID(), BonusValueType::INDEPENDENT_MIN);
		// row 19: the guild shows everything it can (five taverns' worth)
		if(seatNumber("thievesGuild"))
			seatBonus(BonusType::THIEVES_GUILD_ACCESS, 5);
		// S495 (K, November 24th, all twenty seat options ticked; S496 "make sure the bonuses among these get put into the bonus settings
		// page"): items 1 to 15, each the bonus the stock skill or artifact it mirrors gives, on the player as above
		seatAmount(BonusType::SPELL_DAMAGE, seatNumber("spellDamage"), BonusSubtypeID(SpellSchool::ANY)); // Sorcery's
		seatAmount(BonusType::SPELL_DURATION, seatNumber("spellDuration")); // the Cape of Conjuring's
		seatAmount(BonusType::MAGIC_RESISTANCE, seatNumber("magicResistance")); // Resistance's
		if(seatNumber("learnBattleSpells"))
		{
			// Eagle Eye's chance and, as at expert, spells up to level 4 (the limit must be set for the chance to count)
			seatBonus(BonusType::LEARN_BATTLE_SPELL_CHANCE, seatNumber("learnBattleSpells"));
			seatBonus(BonusType::LEARN_BATTLE_SPELL_LEVEL_LIMIT, 4, BonusSubtypeID(), BonusValueType::INDEPENDENT_MAX);
		}
		if(seatNumber("scholarLevel"))
			seatBonus(BonusType::LEARN_MEETING_SPELL_LIMIT, seatNumber("scholarLevel"), BonusSubtypeID(), BonusValueType::INDEPENDENT_MAX);
		if(seatNumber("whirlpool"))
			seatBonus(BonusType::WHIRLPOOL_PROTECTION, 0);
		if(seatNumber("noTerrainPenalty"))
		{
			// the bonus is per terrain (the Sand Walker's sand), so one for every land terrain; native terrain's battle bonuses stay as they are
			for(const auto * terrain : LIBRARY->terrainTypeHandler->getObjects())
				if(terrain && terrain->isLand())
					seatBonus(BonusType::NO_TERRAIN_PENALTY, 0, BonusSubtypeID(terrain->getId()));
		}
		seatAmount(BonusType::WANDERING_CREATURES_JOIN_BONUS, seatNumber("diplomacy")); // Diplomacy's
		seatAmount(BonusType::MARKETPLACE_ACCESS, seatNumber("markets")); // counted as marketplaces for trade rates
		if(seatNumber("twoSpells"))
			seatBonus(BonusType::HERO_SPELL_CASTS_PER_COMBAT_TURN, 1); // on top of the game's one
		{
			static const std::array<SpellSchool, 4> schools = {SpellSchool::AIR, SpellSchool::FIRE, SpellSchool::WATER, SpellSchool::EARTH};
			const int school = seatNumber("tomeSchool");
			if(school >= 1 && school <= 4)
				seatBonus(BonusType::SPELLS_OF_SCHOOL, 0, BonusSubtypeID(schools[school - 1])); // the school's Tome
		}
		seatAmount(BonusType::MAX_LEARNABLE_SPELL_LEVEL, seatNumber("wisdom")); // Wisdom's, on top of the game's 2
		if(seatNumber("legionGrowth"))
			for(int level = 1; level <= 7; ++level)
				seatBonus(BonusType::CREATURE_GROWTH, seatNumber("legionGrowth"), BonusCustomSubtype::creatureLevel(level)); // the Legion pieces'
		if(seatNumber("maxMorale"))
			seatBonus(BonusType::MAX_MORALE, 0);
		if(seatNumber("maxLuck"))
			seatBonus(BonusType::MAX_LUCK, 0);
		seatAmount(BonusType::MANA_PERCENTAGE_REGENERATION, seatNumber("manaPercentRegen")); // the Wizard's Well's

		//set global bonuses
		for(auto & jsonBonus : json["globalBonuses"].Vector())
			if(auto bonus = JsonUtils::parseBonus(jsonBonus, resolver))
				state.addNewBonus(bonus);

		//set battle bonuses
		for(auto & jsonBonus : json["battleBonuses"].Vector())
			if(auto bonus = JsonUtils::parseBonus(jsonBonus, resolver))
				state.battleBonuses.push_back(*bonus);

	};

	for (auto & elem : players)
	{
		PlayerState &p = elem.second;
		// DMB (S375): a computer seat with its own tier starts from that tier's row (resources and bonuses), a human seat and a computer
		// seat without one from the game's difficulty, as stock
		const int tier = scenarioOps->getIthPlayersSettings(p.color).startingTier(p.human, scenarioOps->difficulty);
		setDifficulty(p, config[p.human ? "human" : "ai"][GameConstants::DIFFICULTY_NAMES[tier]]);
		logGlobal->info("Starting resources of %s: the %s row of %s, gold %d", p.color.toString(), p.human ? "human" : "ai", GameConstants::DIFFICULTY_NAMES[tier], p.resources[EGameResID::GOLD]);
	}

	if (campaign)
		campaign->initStartingResources();
}

void CGameState::initGrailPosition(vstd::RNG & randomGenerator)
{
	if(map->grailRadius < 0)
	{
		// DMB: the map turned the Grail off (a grail object with the radius -1, MapFormatJson); nothing is picked and no dig finds it
		map->grailPos = int3(-1, -1, -1);
		logGlobal->info("Grail is off for this map: no position picked");
		return;
	}
	logGlobal->debug("\tPicking grail position");
	//pick grail location
	if(map->grailPos.x < 0 || map->grailRadius) //grail not set or set within a radius around some place
	{
		if(!map->grailRadius) //radius not given -> anywhere on map
			map->grailRadius = map->width * 2;

		std::vector<int3> allowedPos;
		static const int BORDER_WIDTH = 9; // grail must be at least 9 tiles away from border

		// add all not blocked tiles in range

		for (int z = 0; z < map->levels(); z++)
		{
			for(int x = BORDER_WIDTH; x < map->width - BORDER_WIDTH ; x++)
			{
				for(int y = BORDER_WIDTH; y < map->height - BORDER_WIDTH; y++)
				{
					const TerrainTile &t = map->getTile(int3(x, y, z));
					if(!t.blocked()
					   && !t.visitable()
						&& t.isLand()
						&& t.getTerrain()->isPassable()
						&& (int)map->grailPos.dist2dSQ(int3(x, y, z)) <= (map->grailRadius * map->grailRadius))
						allowedPos.emplace_back(x, y, z);
				}
			}
		}

		//remove tiles with holes
		for(auto & elem : map->getObjects())
			if(elem && elem->ID == Obj::HOLE)
				allowedPos -= elem->anchorPos();

		if(!allowedPos.empty())
		{
			map->grailPos = *RandomGeneratorUtil::nextItem(allowedPos, randomGenerator);
		}
		else
		{
			logGlobal->warn("Grail cannot be placed, no appropriate tile found!");
		}
	}
}

void CGameState::initRandomFactionsForPlayers(vstd::RNG & randomGenerator)
{
	logGlobal->debug("\tPicking random factions for players");
	for(auto & elem : scenarioOps->playerInfos)
	{
		if(elem.second.castle==FactionID::RANDOM)
		{
			auto randomID = randomGenerator.nextInt((int)map->players[elem.first.getNum()].allowedFactions.size() - 1);
			auto iter = map->players[elem.first.getNum()].allowedFactions.begin();
			std::advance(iter, randomID);

			elem.second.castle = *iter;
		}
	}
}

void CGameState::randomizeMapObjects(IGameRandomizer & gameRandomizer)
{
	logGlobal->debug("\tRandomizing objects");
	for(const auto & object : map->getObjects())
	{
		object->pickRandomObject(gameRandomizer);

		//handle Favouring Winds - mark tiles under it
		if(object->ID == Obj::FAVORABLE_WINDS)
		{
			for (int i = 0; i < object->getWidth() ; i++)
			{
				for (int j = 0; j < object->getHeight() ; j++)
				{
					int3 pos = object->anchorPos() - int3(i,j,0);
					if(map->isInTheMap(pos)) map->getTile(pos).extTileFlags |= 128;
				}
			}
		}
	}

	for(auto & obj : map->getObjects<CGPandoraBox>())
		if (!obj->presentOnDifficulties.contains(getStartInfo()->getDifficulty()))
			map->eraseObject(obj->id);
}

void CGameState::rebuildObjectControlHistory()
{
	for(const auto & object : map->getObjects())
	{
		if(!object)
			continue;

		const auto owner = object->getOwner();
		if(!owner.isValidPlayer())
			continue;

		markObjectControlled(owner, object->id);
	}
}

void CGameState::initOwnedObjects()
{
	for(const auto & object : map->getObjects())
	{
		if (object && object->getOwner().isValidPlayer())
			getPlayerState(object->getOwner())->addOwnedObject(object);
	}
}

void CGameState::initPlayerStates()
{
	logGlobal->debug("\tCreating player entries in gs");
	for(auto & elem : scenarioOps->playerInfos)
	{
		players.try_emplace(elem.first, this);
		PlayerState & p = players.at(elem.first);
		p.color=elem.first;
		p.human = elem.second.isControlledByHuman();
		p.team = map->players[elem.first.getNum()].team;
		// S495 item 18 (K, November 24th, all twenty seat options ticked: a team per seat): a seat the host put in team N (Seat Settings) plays
		// in team N, the map's own team numbers being the same 1 to 8; 0 keeps the map's team
		const int chosenTeam = elem.second.handicap.seatValue("team", 0);
		if(chosenTeam >= 1 && chosenTeam <= PlayerColor::PLAYER_LIMIT_I)
		{
			logGlobal->info("S495: seat %s plays in team %d (the map has it in team %d)", elem.first.toString(), chosenTeam, p.team.getNum() + 1);
			p.team = TeamID(chosenTeam - 1);
		}
		logGlobal->debug("Player %d is controlled by %s, team %d", elem.first.getNum(), p.human ? "human" : "AI", p.team.getNum());
		teams[p.team].id = p.team;//init team
		teams[p.team].players.insert(elem.first);//add player to team
	}
}

void CGameState::placeStartingHero(const PlayerColor & playerColor, const HeroTypeID & heroTypeId, int3 townPos)
{
	for (const auto & townID : map->getAllTowns())
	{
		auto town = getTown(townID);
		if(town->anchorPos() == townPos)
		{
			townPos = town->visitablePos();
			break;
		}
	}

	auto hero = map->tryTakeFromHeroPool(heroTypeId);

	if (!hero)
	{
		auto & handler = LIBRARY->objtypeh->getHandlerFor(Obj::HERO, heroTypeId.toHeroType()->getHeroClass()->getIndex());
		auto object = handler.create(this, handler.getTemplates().front());
		hero = std::dynamic_pointer_cast<CGHeroInstance>(object);
		hero->ID = Obj::HERO;
		hero->setHeroType(heroTypeId);
		assert(hero->appearance != nullptr);
	}

	hero->tempOwner = playerColor;
	hero->setAnchorPos(townPos + hero->getVisitableOffset());
	map->getEditManager()->insertObject(hero);
}

void CGameState::placeStartingHeroes(vstd::RNG & randomGenerator)
{
	logGlobal->debug("\tGiving starting hero");

	// DMB (K, October 14th: "a random hero instead of the hero they pick", on the first start of a game): a hero a player picked in the lobby that
	// the map already holds as a prisoner belongs to the player; the prisoner becomes another hero. The lobby cannot know: a map generator makes the map
	// at Begin, after the picks, and pickNextHeroType below drops a pick that is "used" by any hero object, prisons included.
	for(auto & playerSettingPair : scenarioOps->playerInfos)
	{
		const HeroTypeID picked = playerSettingPair.second.hero;
		if(!picked.isValid())
			continue;
		CGHeroInstance * holder = getUsedHero(picked);
		if(!holder || holder->ID != Obj::PRISON || holder->getOwner().isValidPlayer())
			continue;

		// the replacement: an unused allowed hero of the same faction, else of any faction, never a hero another player picked
		std::vector<HeroTypeID> sameFaction;
		std::vector<HeroTypeID> otherFaction;
		for(const HeroTypeID & candidate : getUnusedAllowedHeroes())
		{
			if(candidate == picked)
				continue;
			if(candidate.toHeroType()->getHeroClass()->faction == picked.toHeroType()->getHeroClass()->faction)
				sameFaction.push_back(candidate);
			else
				otherFaction.push_back(candidate);
		}
		const auto & pool = sameFaction.empty() ? otherFaction : sameFaction;
		if(pool.empty())
		{
			logGlobal->warn("Player %s picked %s, which the map holds as a prisoner, and no unused hero is left to take the prisoner's place: the pick is lost", playerSettingPair.first.toString(), picked.toHeroType()->getJsonKey());
			continue;
		}
		const HeroTypeID replacement = *RandomGeneratorUtil::nextItem(pool, randomGenerator);
		logGlobal->info("Player %s picked %s, which the map holds as a prisoner: the prisoner becomes %s", playerSettingPair.first.toString(), picked.toHeroType()->getJsonKey(), replacement.toHeroType()->getJsonKey());
		holder->setHeroType(replacement);
	}

	for(auto & playerSettingPair : scenarioOps->playerInfos)
	{
		auto playerColor = playerSettingPair.first;
		auto & playerInfo = map->players[playerColor.getNum()];
		if(playerInfo.generateHeroAtMainTown && playerInfo.hasMainTown)
		{
			// Do not place a starting hero if the hero was already placed due to a campaign bonus
			if (campaign && campaign->playerHasStartingHero(playerColor))
				continue;

			bool townHasHero = false;
			for (const auto & townID : map->getAllTowns())
			{
				const auto * town = getTown(townID);
				if (town->anchorPos() != playerInfo.posOfMainTown)
					continue;

				if (const auto * heroInTown = map->getHeroAtTownEntrance(*town))
				{
					logGlobal->warn("Main town of player %s already has hero '%s' at its entrance, starting hero will not be generated", playerColor.toString(), heroInTown->instanceName);
					townHasHero = true;
				}
			}

			if (townHasHero)
				continue;

			HeroTypeID heroTypeId = pickNextHeroType(randomGenerator, playerColor);
			if(playerSettingPair.second.hero == HeroTypeID::NONE || playerSettingPair.second.hero == HeroTypeID::RANDOM)
				playerSettingPair.second.hero = heroTypeId;

			placeStartingHero(playerColor, HeroTypeID(heroTypeId), playerInfo.posOfMainTown);

			// DMB (S380 row 25): the seat's extra starting heroes, each on the nearest free land tile beside the home town's entrance (the
			// entrance has the first hero; a town has room for one visiting hero)
			const DmbSeatBonusRow * extraRow = dmbSeatBonusRow("extraHeroes");
			const int extra = std::clamp<int32_t>(playerSettingPair.second.handicap.seatValue("extraHeroes", extraRow->neutral), extraRow->min, extraRow->max);
			int3 entrance = playerInfo.posOfMainTown;
			for(const auto & townID : map->getAllTowns())
				if(getTown(townID)->anchorPos() == playerInfo.posOfMainTown)
					entrance = getTown(townID)->visitablePos();
			for(int added = 0; added < extra; ++added)
			{
				int3 spot(-1, -1, -1);
				for(int radius = 1; radius <= 3 && !map->isInTheMap(spot); ++radius)
					for(int dy = -radius; dy <= radius && !map->isInTheMap(spot); ++dy)
						for(int dx = -radius; dx <= radius && !map->isInTheMap(spot); ++dx)
						{
							const int3 tile = entrance + int3(dx, dy, 0);
							if(std::max(std::abs(dx), std::abs(dy)) != radius || !map->isInTheMap(tile))
								continue;
							const TerrainTile & t = map->getTile(tile);
							if(t.isLand() && !t.blocked() && !t.visitable() && t.visitableObjects.empty() && t.blockingObjects.empty())
								spot = tile;
						}
				const HeroTypeID another = pickUnusedHeroTypeRandomly(randomGenerator, playerColor);
				if(!map->isInTheMap(spot) || !another.isValid())
				{
					logGlobal->warn("Seat bonuses of %s: no %s for an extra starting hero", playerColor.toString(), another.isValid() ? "free tile" : "unused hero");
					break;
				}
				placeStartingHero(playerColor, another, spot);
				logGlobal->info("Seat bonuses of %s: extra starting hero %s at %s", playerColor.toString(), another.toHeroType()->getJsonKey(), spot.toString());
			}
		}
	}
}

void CGameState::removeHeroPlaceholders()
{
	// remove any hero placeholders that remain on map after (potential) campaign heroes placement
	for(auto obj : map->getObjects<CGHeroPlaceholder>())
	{
		map->eraseObject(obj->id);
	}
}

void CGameState::adjustObjectsToMapBounds()
{
	for(auto & obj : map->getObjects())
	{
		if(!obj->isVisitable())
			continue;

		const auto oldVisitablePos = obj->visitablePos();
		if(!map->adjustToMapBounds(obj))
			continue;

		const auto newVisitablePos = obj->visitablePos();
		logGlobal->warn(
			"Object %s has out of map bounds visitable position %s. Shifted to %s.",
			obj->getObjectNameTextID(), oldVisitablePos.toString(), newVisitablePos.toString());
	}
}

void CGameState::initHeroes(IGameRandomizer & gameRandomizer)
{
	//heroes instances initialization
	for (auto heroID : map->getHeroesOnMap())
	{
		auto hero = getHero(heroID);
		if (hero->getOwner() == PlayerColor::UNFLAGGABLE)
		{
			logGlobal->warn("Hero with uninitialized owner!");
			continue;
		}
		hero->initHero(gameRandomizer);
		hero->armyChanged();
	}

	std::set<HeroTypeID> heroesToCreate = getUnusedAllowedHeroes(); //ids of heroes to be created and put into the pool

	for(const HeroTypeID & htype : heroesToCreate) //all not used allowed heroes go with default state into the pool
	{
		CGHeroInstance * heroInPool = map->tryGetFromHeroPool(htype);

		// some heroes are created as part of map loading (sod+ h3m maps)
		// instances for h3 heroes from roe/ab h3m maps and heroes from mods at this point don't exist -> create them
		if (!heroInPool)
		{
			auto newHeroPtr = std::make_shared<CGHeroInstance>(this);
			newHeroPtr->subID = htype.getNum();
			map->addToHeroPool(newHeroPtr);
			heroInPool = newHeroPtr.get();
		}
		map->generateUniqueInstanceName(heroInPool);
		heroInPool->initHero(gameRandomizer);
		heroesPool->addHeroToPool(htype);
	}

	for(auto & elem : map->disposedHeroes)
		heroesPool->setAvailability(elem.heroId, elem.players);

	if (campaign)
		campaign->initHeroes();
}

void CGameState::initFogOfWar()
{
	logGlobal->debug("\tFog of war"); //FIXME: should be initialized after all bonuses are set

	int layers = map->levels();
	for(auto & elem : teams)
	{
		auto & fow = elem.second.fogOfWarMap;
		fow = MapTilesStorage<uint8_t>(int3(map->width, map->height, layers));

		for(const auto & obj : map->getObjects())
		{
			if(!vstd::contains(elem.second.players, obj->getOwner()))
				continue; //not a flagged object

			FowTilesType tiles;
			getTilesInRange(tiles, obj->getSightCenter(), obj->getSightRadius(), ETileVisibility::HIDDEN, obj->tempOwner);
			for(const int3 & tile : tiles)
			{
				elem.second.fogOfWarMap[tile] = 1;
			}
		}
	}
}

void CGameState::initStartingBonus(IGameRandomizer & gameRandomizer)
{
	if (scenarioOps->mode == EStartMode::CAMPAIGN)
		return;
	// These are the single scenario bonuses; predefined
	// campaign bonuses are spread out over other init* functions.

	logGlobal->debug("\tStarting bonuses");
	for(auto & elem : players)
	{
		//starting bonus
		if(scenarioOps->playerInfos[elem.first].bonus == PlayerStartingBonus::RANDOM)
			scenarioOps->playerInfos[elem.first].bonus = static_cast<PlayerStartingBonus>(gameRandomizer.getDefault().nextInt(2));

		switch(scenarioOps->playerInfos[elem.first].bonus)
		{
		case PlayerStartingBonus::GOLD:
			elem.second.resources[EGameResID::GOLD] += gameRandomizer.getDefault().nextInt(5, 10) * 100;
			break;
		case PlayerStartingBonus::NONE: // DMB (S065): the map's start and nothing more
			break;
		case PlayerStartingBonus::RESOURCE:
			{
				auto res = (*LIBRARY->townh)[scenarioOps->playerInfos[elem.first].castle]->getTown()->primaryRes;
				int amount = 0;
				if(res == EGameResID::WOOD_AND_ORE)
				{
					amount = gameRandomizer.getDefault().nextInt(5, 10);
					elem.second.resources[EGameResID::WOOD] += amount;
					elem.second.resources[EGameResID::ORE] += amount;
				}
				else
				{
					amount = gameRandomizer.getDefault().nextInt(3, 6);
					elem.second.resources[res] += amount;
				}
				// DMB (S017): on a Random town the town was rolled just before (initRandomFactionsForPlayers), so the resource is the rolled town's
				static const std::array<const char *, 7> resourceNames = {"wood", "mercury", "ore", "sulfur", "crystal", "gems", "gold"};
				const bool known = initialOpts && initialOpts->playerInfos.count(elem.first);
				const bool lobbyRandom = known && initialOpts->playerInfos.at(elem.first).castle == FactionID::RANDOM;
				const bool lobbyResource = known && initialOpts->playerInfos.at(elem.first).bonus == PlayerStartingBonus::RESOURCE;
				logGlobal->info("S017: starting bonus of %s: Resource (in the lobby: %s), town %s (in the lobby: %s), its resource %s, %d added; now wood %d, ore %d, mercury %d, sulfur %d, crystal %d, gems %d",
					elem.first.toString(), lobbyResource ? "Resource" : "Random, rolled", scenarioOps->playerInfos[elem.first].castle.toEntity(LIBRARY)->getJsonKey(), lobbyRandom ? "Random" : "chosen",
					res == EGameResID::WOOD_AND_ORE ? "wood and ore" : (res.getNum() >= 0 && res.getNum() < 7 ? resourceNames[res.getNum()] : "other"), amount,
					elem.second.resources[EGameResID::WOOD], elem.second.resources[EGameResID::ORE], elem.second.resources[EGameResID::MERCURY],
					elem.second.resources[EGameResID::SULFUR], elem.second.resources[EGameResID::CRYSTAL], elem.second.resources[EGameResID::GEMS]);
				break;
			}
		case PlayerStartingBonus::ARTIFACT:
			{
				if(elem.second.getHeroes().empty())
				{
					logGlobal->error("Cannot give starting artifact - no heroes!");
					break;
				}
				const Artifact * toGive = gameRandomizer.rollArtifact(EArtifactClass::ART_TREASURE).toEntity(LIBRARY);

				CGHeroInstance *hero = elem.second.getHeroes()[0];
				if(!giveHeroArtifact(hero, toGive->getId()))
					logGlobal->error("Cannot give starting artifact - no free slots!");
			}
			break;
		}

		// DMB (S380): the seat's own starting army percent and starting artifact (the lobby's Seat Settings)
		const Handicap & seat = scenarioOps->playerInfos[elem.first].handicap;
		if(seat.percentArmy != 100)
			for(auto * hero : elem.second.getHeroes())
				for(const auto & slot : hero->Slots())
				{
					const TQuantity scaled = std::max<TQuantity>(1, static_cast<TQuantity>(static_cast<int64_t>(slot.second->getCount()) * seat.percentArmy / 100));
					hero->setStackCount(slot.first, scaled);
				}
		if(seat.startArtifact != ArtifactID::NONE && seat.startArtifact.hasValue() && !elem.second.getHeroes().empty())
		{
			if(!giveHeroArtifact(elem.second.getHeroes()[0], seat.startArtifact))
				logGlobal->error("Cannot give the seat's starting artifact - no free slots!");
		}
		// S495 item 16 (K, November 24th, all twenty seat options ticked): the war machines the seat's first hero starts with; a hero that
		// already has one keeps it
		if(!elem.second.getHeroes().empty())
		{
			auto * first = elem.second.getHeroes()[0];
			const std::vector<std::pair<const char *, ArtifactID>> machines = {{"ballista", ArtifactID::BALLISTA}, {"ammoCart", ArtifactID::AMMO_CART},
				{"firstAidTent", ArtifactID::FIRST_AID_TENT}};
			for(const auto & [key, machine] : machines)
				if(seat.seatValue(key, 0) && !first->hasArt(machine) && !giveHeroArtifact(first, machine))
					logGlobal->error("Cannot give the seat's %s - no free slot", key);
		}
		logGlobal->info("Seat bonuses of %s: movement %d%%, spell points %d%%, army %d%%, artifact %s", elem.first.toString(), seat.percentMovement,
			seat.percentMana, seat.percentArmy, seat.startArtifact == ArtifactID::NONE ? std::string("none") : seat.startArtifact.toEntity(LIBRARY)->getJsonKey());

		// DMB (S380 rows 22 to 24, S396 row 29): the first hero's level, spell, secondary skill and creature stack
		if(elem.second.getHeroes().empty())
			continue;
		CGHeroInstance * first = elem.second.getHeroes()[0];
		const DmbSeatBonusRow * levelRow = dmbSeatBonusRow("heroLevel");
		const int level = std::clamp<int32_t>(seat.seatValue("heroLevel", levelRow->neutral), levelRow->min, levelRow->max);
		if(level > first->level && level <= static_cast<int>(LIBRARY->heroh->maxSupportedLevel()))
		{
			first->setExperience(LIBRARY->heroh->reqExp(level), ChangeValueMode::ABSOLUTE);
			first->levelUpAutomatically(gameRandomizer);
		}
		if(seat.startSpell != SpellID::NONE && seat.startSpell.hasValue())
		{
			if(!first->hasSpellbook() && !giveHeroArtifact(first, ArtifactID::SPELLBOOK))
				logGlobal->error("Cannot give the seat's starting hero a spellbook for its spell");
			first->addSpellToSpellbook(seat.startSpell);
		}
		if(seat.startSkill != SecondarySkill::NONE && seat.startSkill.hasValue() && first->getSecSkillLevel(seat.startSkill) == 0)
		{
			if(first->canLearnSkill())
				first->setSecSkillLevel(seat.startSkill, 1, ChangeValueMode::ABSOLUTE);
			else
				logGlobal->error("Cannot give the seat's starting skill - the hero has no free skill slot");
		}
		const int stackCount = seat.seatValue("stackCount", 0);
		if(seat.stackCreature != CreatureID::NONE && seat.stackCreature.hasValue() && stackCount > 0)
		{
			const SlotID slot = first->getSlotFor(seat.stackCreature);
			if(slot.validSlot())
				first->addToSlot(slot, seat.stackCreature, stackCount);
			else
				logGlobal->error("Cannot give the seat's creature stack - the hero's army has no free slot");
		}
		// S519 (K, November 26th: "lets disable these two for now"): item 17's typed hero name and other hero's portrait have no effect; a seat
		// set before keeps the stock hero. The fields stay in the handicap (save format unchanged); the code that applied them is in 23224760f
		logGlobal->info("Seat bonuses of %s: hero %s level %d, spell %s, skill %s, stack %d %s, %d number rows set", elem.first.toString(),
			first->getHeroTypeID().toEntity(LIBRARY)->getJsonKey(), static_cast<int>(first->level),
			seat.startSpell == SpellID::NONE ? std::string("none") : seat.startSpell.toEntity(LIBRARY)->getJsonKey(),
			seat.startSkill == SecondarySkill::NONE ? std::string("none") : seat.startSkill.toEntity(LIBRARY)->getJsonKey(),
			stackCount, seat.stackCreature == CreatureID::NONE ? std::string("none") : seat.stackCreature.toEntity(LIBRARY)->getJsonKey(),
			static_cast<int>(seat.seatValues.size()));
	}
}

void CGameState::initSeatTownBonuses()
{
	// DMB (S380 rows 26 and 27): the home town's starting buildings and garrison, after initTowns has set the town's own buildings
	for(auto & elem : players)
	{
		if(!scenarioOps->playerInfos.count(elem.first))
			continue;
		const Handicap & seat = scenarioOps->playerInfos[elem.first].handicap;
		const DmbSeatBonusRow * weeksRow = dmbSeatBonusRow("garrisonWeeks");
		const int weeks = std::clamp<int32_t>(seat.seatValue("garrisonWeeks", weeksRow->neutral), weeksRow->min, weeksRow->max);
		if(seat.startBuildings.empty() && weeks == 0)
			continue;

		// the home town: the map's main town of the player, else its first town
		CGTownInstance * home = nullptr;
		const auto & playerInfo = map->players[elem.first.getNum()];
		for(const auto & townID : map->getAllTowns())
		{
			auto * town = getTown(townID);
			if(town->getOwner() != elem.first)
				continue;
			if(!home || (playerInfo.hasMainTown && town->anchorPos() == playerInfo.posOfMainTown))
				home = town;
		}
		if(!home)
		{
			logGlobal->warn("Seat bonuses of %s: no town for its starting buildings, garrison and name", elem.first.toString());
			continue;
		}

		// S520 (K, November 26th: "Let's save this ... for later and not turn it on for now"): item 20's typed town name has no effect; the
		// code that applied it (CGTownInstance::setCustomName after initTownNames) is in 23224760f

		// a building comes with what it needs (a Citadel with its Fort, Mage Guild level 3 with levels 1 and 2)
		std::function<void(const BuildingID &, int)> build = [&](const BuildingID & id, int depth)
		{
			if(depth > 20 || home->hasBuilt(id) || !home->getTown()->buildings.count(id) || !home->getTown()->buildings.at(id))
				return;
			const auto & building = home->getTown()->buildings.at(id);
			if(building->upgrade != BuildingID::NONE)
				build(building->upgrade, depth + 1);
			// named before the loop: CI's MSVC reads a lambda's braces inside a range-for's range expression as a braced list (S561, CI run 46059012872)
			const auto hasBuilt = [&](const BuildingID & b) { return home->hasBuilt(b); };
			const auto candidates = building->requirements.getFulfillmentCandidates(hasBuilt);
			for(const BuildingID & needed : candidates)
				build(needed, depth + 1);
			home->addBuilding(id);
		};
		for(const BuildingID & id : seat.startBuildings)
			build(id, 0);

		// the garrison: each built dwelling's creatures for the chosen weeks of growth (the upgraded ones where the upgrade is built)
		if(weeks > 0)
		{
			const auto & creatures = home->getTown()->creatures;
			for(size_t level = 0; level < creatures.size() && level < 7; ++level)
			{
				if(creatures[level].empty())
					continue;
				const bool upgraded = creatures[level].size() > 1 && home->hasBuilt(BuildingID::getDwellingFromLevel(static_cast<int>(level), 1));
				if(!upgraded && !home->hasBuilt(BuildingID::getDwellingFromLevel(static_cast<int>(level), 0)))
					continue;
				const CreatureID creature = creatures[level][upgraded ? 1 : 0];
				const int amount = creature.toCreature()->getGrowth() * weeks;
				const SlotID slot = home->getSlotFor(creature);
				if(amount > 0 && slot.validSlot())
					home->addToSlot(slot, creature, amount);
			}
		}
		std::string built;
		for(const auto & id : home->getBuildings())
			built += std::to_string(id.getNum()) + " ";
		logGlobal->info("Seat bonuses of %s: home town %s, garrison weeks %d, buildings now %s", elem.first.toString(), home->getNameTextID(), weeks, built);
	}
}

void CGameState::initTownNames(vstd::RNG & randomGenerator)
{
	std::map<FactionID, std::vector<int>> availableNames;
	for(const auto & faction : LIBRARY->townh->getDefaultAllowed())
	{
		std::vector<int> potentialNames;
		if(faction.toFaction()->getTown()->getRandomNamesCount() > 0)
		{
			for(int i = 0; i < faction.toFaction()->getTown()->getRandomNamesCount(); ++i)
				potentialNames.push_back(i);

			availableNames[faction] = potentialNames;
		}
	}

	for (const auto & townID : map->getAllTowns())
	{
		auto vti = getTown(townID);

		if(!vti->getNameTextID().empty())
			continue;

		FactionID faction = vti->getFactionID();

		if(availableNames.empty())
		{
			logGlobal->warn("Failed to find available name for a random town!");
			vti->setNameTextId("core.genrltxt.508"); // Unnamed
			continue;
		}

		// If town has no available names (for example - all were picked) - pick names from some other faction that still has names available
		if(!availableNames.count(faction))
			faction = RandomGeneratorUtil::nextItem(availableNames, randomGenerator)->first;

		auto nameIt = RandomGeneratorUtil::nextItem(availableNames[faction], randomGenerator);
		vti->setNameTextId(faction.toFaction()->getTown()->getRandomNameTextID(*nameIt));

		availableNames[faction].erase(nameIt);
		if(availableNames[faction].empty())
			availableNames.erase(faction);
	}
}

void CGameState::initTowns(vstd::RNG & randomGenerator)
{
	logGlobal->debug("\tTowns");

	if (campaign)
		campaign->initTowns();

	for (const auto & townID : map->getAllTowns())
	{
		auto vti = getTown(townID);

		assert(vti->getTown()->creatures.size() <= GameConstants::CREATURES_PER_TOWN);

		constexpr std::array basicDwellings = { BuildingID::DWELL_LVL_1, BuildingID::DWELL_LVL_2, BuildingID::DWELL_LVL_3, BuildingID::DWELL_LVL_4, BuildingID::DWELL_LVL_5, BuildingID::DWELL_LVL_6, BuildingID::DWELL_LVL_7, BuildingID::DWELL_LVL_8 };
		constexpr std::array upgradedDwellings = { BuildingID::DWELL_LVL_1_UP, BuildingID::DWELL_LVL_2_UP, BuildingID::DWELL_LVL_3_UP, BuildingID::DWELL_LVL_4_UP, BuildingID::DWELL_LVL_5_UP, BuildingID::DWELL_LVL_6_UP, BuildingID::DWELL_LVL_7_UP, BuildingID::DWELL_LVL_8_UP };
		constexpr std::array hordes = { BuildingID::HORDE_PLACEHOLDER1, BuildingID::HORDE_PLACEHOLDER2, BuildingID::HORDE_PLACEHOLDER3, BuildingID::HORDE_PLACEHOLDER4, BuildingID::HORDE_PLACEHOLDER5, BuildingID::HORDE_PLACEHOLDER6, BuildingID::HORDE_PLACEHOLDER7, BuildingID::HORDE_PLACEHOLDER8 };

		//init buildings
		if(vti->hasBuilt(BuildingID::DEFAULT)) //give standard set of buildings
		{
			vti->removeBuilding(BuildingID::DEFAULT);
			vti->addBuilding(BuildingID::VILLAGE_HALL);
			if(vti->tempOwner != PlayerColor::NEUTRAL)
				vti->addBuilding(BuildingID::TAVERN);

			auto definesBuildingsChances = getSettings().getVector(EGameSettings::TOWNS_STARTING_DWELLING_CHANCES);

			for(int i = 0; i < definesBuildingsChances.size(); i++)
			{
				if((randomGenerator.nextInt(1,100) <= definesBuildingsChances[i]))
				{
					vti->addBuilding(basicDwellings[i]);
				}
			}
		}

		// village hall must always exist
		vti->addBuilding(BuildingID::VILLAGE_HALL);

		//init hordes
		for (int i = 0; i < vti->getTown()->creatures.size(); i++)
		{
			if(vti->hasBuilt(hordes[i])) //if we have horde for this level
			{
				vti->removeBuilding(hordes[i]);//remove old ID
				if (vti->getTown()->hordeLvl.at(0) == i)//if town first horde is this one
				{
					vti->addBuilding(BuildingID::HORDE_1);//add it
					//if we have upgraded dwelling as well
					if(vti->hasBuilt(upgradedDwellings[i]))
						vti->addBuilding(BuildingID::HORDE_1_UPGR);//add it as well
				}
				if (vti->getTown()->hordeLvl.at(1) == i)//if town second horde is this one
				{
					vti->addBuilding(BuildingID::HORDE_2);
					if(vti->hasBuilt(upgradedDwellings[i]))
						vti->addBuilding(BuildingID::HORDE_2_UPGR);
				}
			}
		}

		//#1444 - remove entries that don't have buildings defined (like some unused extra town hall buildings)
		//But DO NOT remove horde placeholders before they are replaced
		for(const auto & building : vti->getBuildings())
		{
			if(!vti->getTown()->buildings.count(building) || !vti->getTown()->buildings.at(building))
				vti->removeBuilding(building);
		}

		if(vti->hasBuilt(BuildingID::SHIPYARD) && vti->shipyardStatus()==IBoatGenerator::TILE_BLOCKED)
			vti->removeBuilding(BuildingID::SHIPYARD);//if we have harbor without water - erase it (this is H3 behaviour)

		//Early check for #1444-like problems
		for([[maybe_unused]] const auto & building : vti->getBuildings())
		{
			assert(vti->getTown()->buildings.at(building) != nullptr);
		}

		//town events
		for(CCastleEvent &ev : vti->events)
		{
			for (int i = 0; i<vti->getTown()->creatures.size(); i++)
				if (vstd::contains(ev.buildings,hordes[i])) //if we have horde for this level
				{
					ev.buildings.erase(hordes[i]);
					if (vti->getTown()->hordeLvl.at(0) == i)
						ev.buildings.insert(BuildingID::HORDE_1);
					if (vti->getTown()->hordeLvl.at(1) == i)
						ev.buildings.insert(BuildingID::HORDE_2);
				}
		}
		//init spells
		vti->spells.resize(GameConstants::SPELL_LEVELS);
		vti->possibleSpells -= SpellID::PRESET;

		for(ui32 z=0; z<vti->obligatorySpells.size();z++)
		{
			const auto * s = vti->obligatorySpells[z].toSpell();
			vti->spells[s->getLevel()-1].push_back(s->id);
			vti->possibleSpells -= s->id;
		}

		vstd::erase_if(vti->possibleSpells, [&](const SpellID & spellID)
		{
			const auto * spell = spellID.toSpell();

			if (spell->getProbability(vti->getFactionID()) == 0)
				return true;

			if (spell->isSpecial() || spell->isCreatureAbility())
				return true;

			if (!isAllowed(spellID))
				return true;

			return false;
		});

		std::vector<int> spellWeights;
		for (auto & spellID : vti->possibleSpells)
			spellWeights.push_back(spellID.toSpell()->getProbability(vti->getFactionID()));


		while(!vti->possibleSpells.empty())
		{
			size_t index = RandomGeneratorUtil::nextItemWeighted(spellWeights, randomGenerator);

			const auto * s = vti->possibleSpells[index].toSpell();
			vti->spells[s->getLevel()-1].push_back(s->id);

			vti->possibleSpells.erase(vti->possibleSpells.begin() + index);
			spellWeights.erase(spellWeights.begin() + index);
		}
	}
}

void CGameState::initMapObjects(IGameRandomizer & gameRandomizer)
{
	logGlobal->debug("\tObject initialization");

	for(auto & obj : map->getObjects())
		obj->initObj(gameRandomizer);

	// DMB (S632, K, November 29th: "craeture generation structures should also offer the upgrade versions ... with the setting off, the game
	// behaves as it does in vanilla"): the Extra Option "Dwellings Offer Upgrades", on by default; off leaves every dwelling as stock has it
	if(scenarioOps && scenarioOps->extraOptionsInfo.dwellingsOfferUpgrades)
	{
		int dwellings = 0;
		for(auto & dwelling : map->getObjects<CGDwelling>())
		{
			dwelling->addAllVersions();
			++dwellings;
		}
		logGlobal->info("S632: dwellings offer every version of their creatures (%d dwellings)", dwellings);
	}

	logGlobal->debug("\tObject initialization done");

	// getObjects<CGMonolith>() also yields CGSubterraneanGate, paired separately below instead
	for(auto & obj : map->getObjects<CGMonolith>())
		obj->assignTeleportChannel();

	// getObjects<SeerHut>() already yields exactly seer huts + quest guards
	for(auto & q : map->getObjects<SeerHut>())
		q->setObjToKill();
	for(auto & q : map->getObjects<QuestSource>())
		q->resolveRequiredHero(*map);
	CGSubterraneanGate::postInit(this); //pairing subterranean gates

	map->calculateGuardingGreaturePositions(); //calculate once again when all the guards are placed and initialized
	map->calculateSpecialTerrain();
}

void CGameState::initHeroBoats(IGameRandomizer & gameRandomizer)
{
	for (auto heroID : map->getHeroesOnMap())
	{
		auto hero = getHero(heroID);
		const auto pos = hero->visitablePos();

		if(!map->isInTheMap(pos))
		{
			logGlobal->warn(
				"initHeroBoats: hero %s has invalid visitablePos %s (outside map) – skipping boat generation",
				hero->getNameTextID(), pos.toString());
			continue;
		}

		const auto & tile = map->getTile(hero->visitablePos());

		if (hero->ID == Obj::PRISON)
			continue;

		if (tile.isWater())
		{
			auto & handler = LIBRARY->objtypeh->getHandlerFor(Obj::BOAT, hero->getBoatType().getNum());
			auto boat = std::dynamic_pointer_cast<CGBoat>(handler.create(this, nullptr));
			handler.configureObject(boat.get(), gameRandomizer);

			boat->setAnchorPos(hero->anchorPos());
			boat->appearance = handler.getTemplates().front();
			map->generateUniqueInstanceName(boat.get());
			map->addNewObject(boat);
			map->hideObject(boat.get());
			hero->setBoat(boat.get());
		}
	}
}

void CGameState::placeHeroesInTowns()
{
	for(auto & player : players)
	{
		if(player.first == PlayerColor::NEUTRAL)
			continue;

		for(CGHeroInstance * h : player.second.getHeroes())
		{
			for(CGTownInstance * t : player.second.getTowns())
			{
				bool heroOnTownBlockableTile = t->blockingAt(h->visitablePos());

				// current hero position is at one of blocking tiles of current town
				// assume that this hero should be visiting the town (H3M format quirk) and move hero to correct position
				if (heroOnTownBlockableTile)
				{
					int3 correctedPos = h->convertFromVisitablePos(t->visitablePos());
					map->moveObject(h->id, correctedPos);
					assert(t->visitableAt(h->visitablePos()));
				}
			}
		}
	}
}

void CGameState::initVisitingAndGarrisonedHeroes()
{
	for(auto & player : players)
	{
		if(player.first == PlayerColor::NEUTRAL)
			continue;

		//init visiting and garrisoned heroes
		for(CGHeroInstance * h : player.second.getHeroes())
		{
			CGTownInstance * t = getTown(map->getTile(h->visitablePos()).objectVisitedBy(h->id));
			if(t && t->getOwner() == player.first)
			{
				assert(t->getVisitingHero() == nullptr);
				t->setVisitingHero(h);
			}
		}
	}

	for (auto heroID : map->getHeroesOnMap())
	{
		auto hero = getHero(heroID);
		if (hero->getVisitedTown())
			assert(hero->getVisitedTown()->getVisitingHero() == hero);
	}
}

const BattleInfo * CGameState::getBattle(const PlayerColor & player) const
{
	if (!player.isValidPlayer())
		return nullptr;

	for (const auto & battlePtr : currentBattles)
		if (battlePtr->getSide(BattleSide::ATTACKER).color == player || battlePtr->getSide(BattleSide::DEFENDER).color == player)
			return battlePtr.get();

	return nullptr;
}

const BattleInfo * CGameState::getBattle(const BattleID & battle) const
{
	for (const auto & battlePtr : currentBattles)
		if (battlePtr->battleID == battle)
			return battlePtr.get();

	return nullptr;
}

BattleInfo * CGameState::getBattle(const BattleID & battle)
{
	for (const auto & battlePtr : currentBattles)
		if (battlePtr->battleID == battle)
			return battlePtr.get();

	return nullptr;
}

BattleField CGameState::getSpecialTerrainAt(const int3 & tile) const
{
	return map->getSpecialTerrain(tile);
}

CBonusSystemNode & CGameState::getSpecialTerrainNode(BattleField terrain)
{
	auto & node = specialTerrainNodes[terrain];
	if(!node)
	{
		node = std::make_unique<CBonusSystemNode>(BonusNodeType::UNKNOWN);
		for(const auto & bonus : terrain.getInfo()->bonuses)
			node->addNewBonus(bonus);
	}
	return *node;
}

BattleField CGameState::battleGetBattlefieldType(int3 tile, vstd::RNG & randomGenerator) const
{
	assert(tile.isValid());

	if(!tile.isValid())
		return BattleField::NONE;

	const TerrainTile &t = map->getTile(tile);

	ObjectInstanceID topObjectID = t.visitableObjects.front();
	const CGObjectInstance * topObject = getObjInstance(topObjectID);
	if(topObject && topObject->getBattlefield() != BattleField::NONE)
	{
		return topObject->getBattlefield();
	}

	BattleField specialTerrain = getSpecialTerrainAt(tile);
	if(specialTerrain != BattleField::NONE)
		return specialTerrain;

	if(map->isCoastalTile(tile)) //coastal tile is always ground
		return BattleField(*LIBRARY->identifiers()->getIdentifier("core", "battlefield.sand_shore"));

	auto currentLayer = map->mapLayers.at(tile.z);
	const auto & terrainBattlefields = t.getTerrain()->battleFields;

	if (terrainBattlefields.empty())
		throw std::runtime_error("Failed to find battlefield for terrain " + t.getTerrain()->getJsonKey());

	return BattleFieldHandler::selectRandomBattlefield(terrainBattlefields, currentLayer, randomGenerator);
}

PlayerRelations CGameState::getPlayerRelations( PlayerColor color1, PlayerColor color2 ) const
{
	if ( color1 == color2 )
		return PlayerRelations::SAME_PLAYER;
	if(color1 == PlayerColor::NEUTRAL || color2 == PlayerColor::NEUTRAL) //neutral player has no friends
		return PlayerRelations::ENEMIES;

	const TeamState * ts = getPlayerTeam(color1);
	if (ts && vstd::contains(ts->players, color2))
		return PlayerRelations::ALLIES;
	return PlayerRelations::ENEMIES;
}

bool CGameState::isContactAllowed(PlayerColor color1, PlayerColor color2) const
{
	if (color1 == color2)
		return true;

	if (color2 < color1)
		std::swap(color1, color2);

	return !blockedContacts.count({color1, color2});
}

void CGameState::apply(CPackForClient & pack)
{
	// recorded first, so that a snapshot taken here holds the pre-pack state
	if(replayLog.isRecordingPacks())
		replayLog.recordPack(pack, *this);

	GameStatePackVisitor visitor(*this);
	pack.visit(visitor);
}

void CGameState::calculatePaths(const std::shared_ptr<PathfinderConfig> & config) const
{
	CPathfinder pathfinder(*this, config);
	pathfinder.calculatePaths();
}

/**
 * Tells if the tile is guarded by a monster as well as the position
 * of the monster that will attack on it.
 *
 * @return int3(-1, -1, -1) if the tile is unguarded, or the position of
 * the monster guarding the tile.
 */
std::vector<const CGObjectInstance*> CGameState::guardingCreatures (int3 pos) const
{
	std::vector<const CGObjectInstance*> guards;
	const int3 originalPos = pos;
	if (!map->isInTheMap(pos))
		return guards;

	if (map->guardingCreaturePosition(pos) == int3(-1, -1, -1))
		return guards;

	const TerrainTile &posTile = map->getTile(pos);
	if (posTile.visitable())
	{
		for (ObjectInstanceID objectID : posTile.visitableObjects)
		{
			const CGObjectInstance * object = getObjInstance(objectID);
			if(object->isBlockedVisitable())
			{
				if (object->ID == Obj::MONSTER) // Monster
					guards.push_back(object);
			}
		}
	}
	pos -= int3(1, 1, 0); // Start with top left.
	for (int dx = 0; dx < 3; dx++)
	{
		for (int dy = 0; dy < 3; dy++)
		{
			if (map->isInTheMap(pos))
			{
				const auto & tile = map->getTile(pos);
				if (tile.visitable() && (tile.isWater() == posTile.isWater()))
				{
					for (ObjectInstanceID objectID : tile.visitableObjects)
					{
						const CGObjectInstance * object = getObjInstance(objectID);

						if (object->ID == Obj::MONSTER  &&  map->checkForVisitableDir(pos, &map->getTile(originalPos), originalPos)) // Monster being able to attack investigated tile
						{
							guards.push_back(object);
						}
					}
				}
			}

			pos.y++;
		}
		pos.y -= 3;
		pos.x++;
	}
	return guards;
}

bool CGameState::isVisibleFor(int3 pos, PlayerColor player) const
{
	if (!map->isInTheMap(pos))
		return false;
	if(player == PlayerColor::NEUTRAL)
		return false;
	if(player.isSpectator())
		return true;

	return getPlayerTeam(player)->fogOfWarMap[pos];
}

bool CGameState::isVisibleFor(const CGObjectInstance * obj, PlayerColor player) const
{
	if(player == obj->tempOwner)
		return true;

	if(player == PlayerColor::NEUTRAL) //-> TODO ??? needed?
		return false;

	return obj->isVisibleFor(player);
}

EVictoryLossCheckResult CGameState::checkForVictoryAndLoss(const PlayerColor & player) const
{
	const MetaString messageWonSelf = MetaString::createFromTextID("core.genrltxt.659");
	const MetaString messageWonOther = MetaString::createFromTextID("core.genrltxt.5");
	const MetaString messageLostSelf = MetaString::createFromTextID("core.genrltxt.7");
	const MetaString messageLostOther = MetaString::createFromTextID("core.genrltxt.8");

	auto evaluateEvent = [this, player](const EventCondition & condition)
	{
		return this->checkForVictory(player, condition);
	};

	const PlayerState *p = CGameInfoCallback::getPlayerState(player);

	//cheater or tester, but has entered the code...
	if (p->enteredWinningCheatCode)
		return EVictoryLossCheckResult::victory(messageWonSelf, messageWonOther);

	if (p->enteredLosingCheatCode)
		return EVictoryLossCheckResult::defeat(messageLostSelf, messageLostOther);

	for(const TriggeredEvent & event : map->triggeredEvents)
	{
		if(event.effect.type == EventEffect::VICTORY)
		{
			// DMB (K, October 17th: "do it how VCMI does it"): a JSON map whose event carries no text (a generator module's map writer wrote none, and the JSON
			// reader drops a missing one) gets what CMapHeader::setupEvents gives an H3M map: genrltxt .659 to the winner and .5 to the others on victory, .7 to the
			// loser and .8 to the others on defeat. A text the map does carry is used as written
			if(event.trigger.test(evaluateEvent))
				return EVictoryLossCheckResult::victory(event.onFulfill.empty() ? messageWonSelf : event.onFulfill, event.effect.toOtherMessage.empty() ? messageWonOther : event.effect.toOtherMessage);
		}
		else if(event.effect.type == EventEffect::DEFEAT)
		{
			if(event.trigger.test(evaluateEvent))
				return EVictoryLossCheckResult::defeat(event.onFulfill.empty() ? messageLostSelf : event.onFulfill, event.effect.toOtherMessage.empty() ? messageLostOther : event.effect.toOtherMessage);
		}
	}

	if (checkForStandardLoss(player))
	{
		return EVictoryLossCheckResult::defeat(messageLostSelf, messageLostOther);
	}
	return EVictoryLossCheckResult();
}

bool CGameState::checkForVictory(const PlayerColor & player, const EventCondition & condition) const
{
	const PlayerState *p = CGameInfoCallback::getPlayerState(player);
	switch(condition.condition)
	{
		case EventCondition::STANDARD_WIN:
		{
			return player == checkForStandardWin();
		}
		case EventCondition::HAVE_ARTIFACT: //check if any hero has winning artifact
		{
			for(const auto & elem : p->getHeroes())
				if(elem->hasArt(condition.objectType.as<ArtifactID>()))
					return true;
			return false;
		}
		case EventCondition::HAVE_CREATURES:
		{
			//check if in players armies there is enough creatures
			// NOTE: only heroes & towns are checked, in line with H3.
			// Garrisons, mines, and guards of owned dwellings(!) are excluded
			int totalCreatures = 0;
			for(const auto & hero : p->getHeroes())
				for(const auto & elem : hero->Slots()) //iterate through army
					if(elem.second->getId() == condition.objectType.as<CreatureID>()) //it's searched creature
						totalCreatures += elem.second->getCount();

			for(const auto & town : p->getTowns())
				for(const auto & elem : town->Slots()) //iterate through army
					if(elem.second->getId() == condition.objectType.as<CreatureID>()) //it's searched creature
						totalCreatures += elem.second->getCount();

			return totalCreatures >= condition.value;
		}
		case EventCondition::HAVE_RESOURCES:
		{
			return p->resources[condition.objectType.as<GameResID>()] >= condition.value;
		}
		case EventCondition::HAVE_BUILDING:
		{
			if(condition.objectID != ObjectInstanceID::NONE) // specific town
			{
				const auto * t = getTown(condition.objectID);
				return (t->tempOwner == player && t->hasBuilt(condition.objectType.as<BuildingID>()));
			}
			else // any town
			{
				for(const CGTownInstance * t : p->getTowns())
				{
					if(t->hasBuilt(condition.objectType.as<BuildingID>()))
						return true;
				}
				return false;
			}
		}
		case EventCondition::DESTROY:
		{
			// Preserve hero-placeholder objectives as in HotA / OH3 so the map remains playable.
			if(condition.objectType.as<MapObjectID>() == Obj::HERO_PLACEHOLDER)
				return false;

			if(condition.objectID != ObjectInstanceID::NONE) // mode A - destroy specific object of this type
			{
				return p->destroyedObjects.contains(condition.objectID);
			}
			else
			{
				for(const auto & elem : map->getObjects()) // mode B - destroy all objects of this type
				{
					if(elem && elem->ID == condition.objectType.as<MapObjectID>())
						return false;
				}
				return true;
			}
		}
		case EventCondition::CONTROL:
		{
			const auto * team = CGameInfoCallback::getPlayerTeam(player);

			// Preserve hero-placeholder objectives as in HotA / OH3 so the map remains playable.
			if(condition.objectType.as<MapObjectID>() == Obj::HERO_PLACEHOLDER)
				return true;

			if(condition.objectID != ObjectInstanceID::NONE)
			{
				const auto * object = getObjInstance(condition.objectID);

				if(!object)
					return !hasEverControlled(player, condition.objectID);

				if(team->players.contains(object->getOwner()))
					return true;

				return !hasEverControlled(player, condition.objectID);
			}

			for(const auto & elem : map->getObjects())
			{
				if(elem && elem->ID == condition.objectType.as<MapObjectID>() && !team->players.contains(elem->getOwner()))
					return false;
			}

				return true;
			}
		case EventCondition::CONTROL_CURRENT:
		{
			const auto * team = CGameInfoCallback::getPlayerTeam(player);

			// Preserve hero-placeholder objectives as in HotA / OH3 so the map remains playable.
			if(condition.objectType.as<MapObjectID>() == Obj::HERO_PLACEHOLDER)
				return true;

			if(condition.objectID != ObjectInstanceID::NONE)
			{
				const auto * object = getObjInstance(condition.objectID);
				return object && team->players.contains(object->getOwner());
			}

			for(const auto & elem : map->getObjects())
			{
				if(elem && elem->ID == condition.objectType.as<MapObjectID>() && !team->players.contains(elem->getOwner()))
					return false;
			}

			return true;
		}
		case EventCondition::TRANSPORT:
		{
			const auto * t = getTown(condition.objectID);
			bool garrisonedWon = t->getGarrisonHero() && t->getGarrisonHero()->getOwner() == player && t->getGarrisonHero()->hasArt(condition.objectType.as<ArtifactID>());
			bool visitingWon = t->getVisitingHero() && t->getVisitingHero()->getOwner() == player && t->getVisitingHero()->hasArt(condition.objectType.as<ArtifactID>());

			return garrisonedWon || visitingWon;
		}
		case EventCondition::DAYS_PASSED:
		{
			return day > condition.value;
		}
		case EventCondition::IS_HUMAN:
		{
			return p->human ? condition.value == 1 : condition.value == 0;
		}
		case EventCondition::DAYS_WITHOUT_TOWN:
		{
			if(p->daysWithoutCastle)
				return p->daysWithoutCastle >= condition.value;
			else
				return false;
		}
		case EventCondition::CONST_VALUE:
		{
			return condition.value; // just convert to bool
		}
		default:
			logGlobal->error("Invalid event condition type: %d", (int)condition.condition);
			return false;
	}
}

PlayerColor CGameState::checkForStandardWin() const
{
	//std victory condition is:
	//all enemies lost
	PlayerColor supposedWinner = PlayerColor::NEUTRAL;
	TeamID winnerTeam = TeamID::NO_TEAM;
	for(const auto & elem : players)
	{
		if(elem.second.status == EPlayerStatus::WINNER)
			return elem.second.color;

		if(elem.second.status == EPlayerStatus::INGAME && elem.first.isValidPlayer())
		{
			if(supposedWinner == PlayerColor::NEUTRAL)
			{
				//first player remaining ingame - candidate for victory
				supposedWinner = elem.second.color;
				winnerTeam = elem.second.team;
			}
			else if(winnerTeam != elem.second.team)
			{
				//current candidate has enemy remaining in game -> no vicotry
				return PlayerColor::NEUTRAL;
			}
			else if(!players.at(supposedWinner).human && elem.second.human)
			{
				//prefer a human winner over an AI ally from the same surviving team
				supposedWinner = elem.second.color;
			}
		}
	}

	return supposedWinner;
}

bool CGameState::checkForStandardLoss(const PlayerColor & player) const
{
	//std loss condition is: player lost all towns and heroes
	const PlayerState & pState = *CGameInfoCallback::getPlayerState(player);
	return pState.checkVanquished();
}

void CGameState::markObjectControlled(PlayerColor player, ObjectInstanceID id)
{
	if(auto * playerState = tryGetPlayerState(player))
		playerState->markObjectControlled(id);
}

bool CGameState::hasEverControlled(PlayerColor player, ObjectInstanceID id) const
{
	const auto * playerState = tryGetPlayerState(player);
	return playerState && playerState->hasEverControlled(id);
}

void CGameState::obtainPlayersStats(SThievesGuildInfo & tgi, int level) const
{
	auto playerInactive = [&](const PlayerColor & color)
	{
		 return color == PlayerColor::NEUTRAL || players.at(color).status != EPlayerStatus::INGAME;
	};

#define FILL_FIELD(FIELD, VAL_GETTER) \
	{ \
		std::vector< std::pair< PlayerColor, si64 > > stats; \
		for(auto g = players.begin(); g != players.end(); ++g) \
		{ \
			if(playerInactive(g->second.color)) \
				continue; \
			std::pair< PlayerColor, si64 > stat; \
			stat.first = g->second.color; \
			stat.second = VAL_GETTER; \
			stats.push_back(stat); \
		} \
		tgi.FIELD = Statistic::getRank(stats); \
	}

	for(auto & elem : players)
	{
		if(!playerInactive(elem.second.color))
			tgi.playerColors.push_back(elem.second.color);
	}

	if (tgi.playerColors.empty())
	{
		logGlobal->error("CGameState::obtainPlayersStats: all players are inactive, unable to obtain stats!");
		return;
	}

	if(level >= 0) //num of towns & num of heroes
	{
		//num of towns
		FILL_FIELD(numOfTowns, g->second.getTowns().size())
		//num of heroes
		FILL_FIELD(numOfHeroes, g->second.getHeroes().size())
	}
	if(level >= 1) //best hero's portrait
	{
		for(const auto & player : players)
		{
			if(playerInactive(player.second.color))
				continue;
			const CGHeroInstance * best = Statistic::findBestHero(this, player.second.color);
			InfoAboutHero iah;
			iah.initFromHero(best, (level >= 2) ? InfoAboutHero::EInfoLevel::DETAILED : InfoAboutHero::EInfoLevel::BASIC);
			iah.army.clear();
			tgi.colorToBestHero[player.second.color] = iah;
		}
	}
	if(level >= 2) //gold
	{
		FILL_FIELD(gold, g->second.resources[EGameResID::GOLD])
	}
	if(level >= 2) //wood & ore
	{
		FILL_FIELD(woodOre, g->second.resources[EGameResID::WOOD] + g->second.resources[EGameResID::ORE])
	}
	if(level >= 3) //mercury, sulfur, crystal, gems
	{
		FILL_FIELD(mercSulfCrystGems, g->second.resources[EGameResID::MERCURY] + g->second.resources[EGameResID::SULFUR] + g->second.resources[EGameResID::CRYSTAL] + g->second.resources[EGameResID::GEMS])
	}
	if(level >= 3) //obelisks found
	{
		FILL_FIELD(obelisks, Statistic::getObeliskVisited(this, getPlayerTeam(g->second.color)->id))
	}
	if(level >= 4) //artifacts
	{
		FILL_FIELD(artifacts, Statistic::getNumberOfArts(&g->second))
	}
	if(level >= 4) //army strength
	{
		FILL_FIELD(army, Statistic::getArmyStrength(&g->second, false, true))
	}
	if(level >= 5) //income
	{
		FILL_FIELD(income, Statistic::getIncome(this, &g->second))
	}
	if(level >= 2) //best hero's stats
	{
		//already set in  lvl 1 handling
	}
	if(level >= 3) //personality
	{
		for(const auto & player : players)
		{
			if(playerInactive(player.second.color)) //do nothing for neutral player
				continue;
			if(player.second.human)
			{
				tgi.personality[player.second.color] = EAiTactic::NONE;
			}
			else //AI
			{
				tgi.personality[player.second.color] = map->players[player.second.color.getNum()].aiTactic;
			}

		}
	}
	if(level >= 4) //best creature
	{
		//best creatures belonging to player (highest AI value)
		for(const auto & player : players)
		{
			if(playerInactive(player.second.color)) //do nothing for neutral player
				continue;
			CreatureID bestCre; //best creature's ID
			for(const auto & elem : player.second.getHeroes())
			{
				for(const auto & it : elem->Slots())
				{
					CreatureID toCmp = it.second->getId(); //ID of creature we should compare with the best one
					if(bestCre == CreatureID::NONE || bestCre.toEntity(LIBRARY)->getAIValue() < toCmp.toEntity(LIBRARY)->getAIValue())
					{
						bestCre = toCmp;
					}
				}
			}
			tgi.bestCreature[player.second.color] = bestCre;
		}
	}

#undef FILL_FIELD
}

void CGameState::buildBonusSystemTree()
{
	buildGlobalTeamPlayerTree();
	for(auto & armed : map->getObjects<CGObjectInstance>())
		armed->attachToBonusSystem(*this);
}

void CGameState::calculateSpecialTerrain()
{
	map->calculateSpecialTerrain();
}

void CGameState::restoreBonusSystemTree()
{
	heroesPool->setGameState(this);

	buildGlobalTeamPlayerTree();
	for(auto & armed : map->getObjects<CGObjectInstance>())
		armed->restoreBonusSystem(*this);

	for(auto & art : map->getArtifacts())
		art->attachToBonusSystem(*this);

	for(auto & heroID : map->getHeroesInPool())
		map->tryGetFromHeroPool(heroID)->artDeserializationFix(*this, map->tryGetFromHeroPool(heroID));

	if (campaign)
		campaign->setGamestate(this);

	rebuildObjectControlHistory();
}

void CGameState::buildGlobalTeamPlayerTree()
{
	for(auto & team : teams)
	{
		TeamState * t = &team.second;
		t->attachTo(globalEffects);

		for(const PlayerColor & teamMember : team.second.players)
		{
			PlayerState *p = getPlayerState(teamMember);
			assert(p);
			p->attachTo(*t);
		}
	}
}

bool CGameState::giveHeroArtifact(CGHeroInstance * h, const ArtifactID & aid)
{
	 CArtifactInstance * ai = createArtifact(aid);
	 auto slot = ArtifactUtils::getArtAnyPosition(h, aid);
	 if(ArtifactUtils::isSlotEquipment(slot) || ArtifactUtils::isSlotBackpack(slot))
	 {
		 map->putArtifactInstance(*h, ai->getId(), slot);
		 return true;
	 }
	 else
	 {
		 return false;
	 }
}

std::set<HeroTypeID> CGameState::getUnusedAllowedHeroes(bool alsoIncludeNotAllowed) const
{
	std::set<HeroTypeID> ret = map->allowedHeroes;

	for(const auto & playerSettingPair : scenarioOps->playerInfos) //remove uninitialized yet heroes picked for start by other players
	{
		if(playerSettingPair.second.hero != HeroTypeID::RANDOM)
			ret -= HeroTypeID(playerSettingPair.second.hero);
	}

	for (auto heroID : map->getHeroesOnMap())
		ret -= getHero(heroID)->getHeroTypeID();

	return ret;
}

bool CGameState::isUsedHero(const HeroTypeID & hid) const
{
	return getUsedHero(hid);
}

CGHeroInstance * CGameState::getUsedHero(const HeroTypeID & hid) const
{
	for(auto hero : map->getObjects<CGHeroInstance>()) //prisons
	{
		if (hero->getHeroTypeID() == hid)
			return hero;
	}

	return nullptr;
}

TeamState::TeamState()
	:CBonusSystemNode(BonusNodeType::TEAM)
{}

CArtifactInstance * CGameState::createScroll(const SpellID & spellId)
{
	return map->createScroll(spellId);
}

CArtifactInstance * CGameState::createArtifact(const ArtifactID & artID, const SpellID & spellId)
{
	return map->createArtifact(artID, spellId);
}

void CGameState::saveHeader(BinarySerializer & h) const
{
	// header is needed only to show saved game in lobby, texts of the entire map are part of the gamestate
	h & getMapHeader()->copyWithOwnTextsOnly();
	h & *getStartInfo();
}

void CGameState::saveGame(BinarySerializer & h, BinarySerializer & replay)
{
	logGlobal->info("Saving game state");

	std::vector<std::vector<std::byte>> snapshots = replayLog.extractSnapshots();
	auto restoreSnapshots = vstd::makeScopeGuard([this, &snapshots]()
	{
		replayLog.restoreSnapshots(std::move(snapshots));
	});

	h & *this;
	replay & snapshots;
}

void CGameState::loadReplaySnapshots(BinaryDeserializer & replay)
{
	std::vector<std::vector<std::byte>> snapshots;
	replay & snapshots;
	replayLog.restoreSnapshots(std::move(snapshots));
}

std::vector<std::byte> CGameState::saveToMemory()
{
	// a snapshot is stored inside the replay log itself, so the log must not be part of it.
	// Swapping keeps the serialized layout identical - an empty log is written instead.
	ReplayLog logBackup;
	std::swap(logBackup, replayLog);

	std::shared_ptr<const Campaign> campaignBackup = scenarioOps->campState ? scenarioOps->campState->getCampaignPtr() : nullptr;
	setCampaign(nullptr);

	CMemorySerializer serializer;
	serializer.oser & *this;

	setCampaign(campaignBackup);
	std::swap(logBackup, replayLog);

	return serializer.extractBuffer();
}

void CGameState::setCampaign(std::shared_ptr<const Campaign> campaign)
{
	if(scenarioOps->campState)
		scenarioOps->campState->setCampaign(campaign);
	if(initialOpts->campState)
		initialOpts->campState->setCampaign(campaign);
}

void CGameState::loadFromMemory(std::vector<std::byte> data, std::shared_ptr<const Campaign> campaign)
{
	// battles are not part of serialize(), so leftovers of the discarded state have to go explicitly
	currentBattles.clear();

	CMemorySerializer serializer(std::move(data));
	serializer.iser.loadingGamestate = true;
	serializer.iser.cb = this;
	serializer.iser & *this;

	if(scenarioOps->campState && !campaign)
		throw std::runtime_error("Snapshot of campaign " + scenarioOps->mapname + " is loaded without its campaign");
	setCampaign(campaign);
}

void CGameState::loadGame(BinaryDeserializer & h)
{
	logGlobal->info("Loading game state...");
	h & *this;

	// older saves hold a separate copy of the campaign in each start info
	if(!h.hasFeature(ESerializationVersion::CAMPAIGN_STATIC_DATA) && initialOpts->campState)
		initialOpts->campState->setCampaign(scenarioOps->campState->getCampaignPtr());

	// Runtime-only object, not serialized; rebuild from the loaded script source.
	mapEventDispatcher = LIBRARY->scripts()->createMapScriptDispatcher(*this, false);
}

const scripting::Pool & CGameState::getScriptContextPool() const
{
	return *scriptingPool;
}
