/*
 * ServerFixture.h, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#pragma once

#include "../../lib/CPlayerState.h"
#include "../../lib/CSkillHandler.h"
#include "../../lib/GameLibrary.h"
#include "../../lib/GameSettings.h"
#include "../../lib/StartInfo.h"
#include "../../lib/battle/BattleInfo.h"
#include "../../lib/entities/ResourceTypeHandler.h"
#include "../../lib/entities/artifact/CArtHandler.h"
#include "../../lib/entities/faction/CTownHandler.h"
#include "../../lib/entities/hero/CHeroHandler.h"
#include "../../lib/filesystem/AdapterLoaders.h"
#include "../../lib/filesystem/CFilesystemLoader.h"
#include "../../lib/filesystem/Filesystem.h"
#include "../../lib/gameState/CGameState.h"
#include "../../lib/mapObjects/CGHeroInstance.h"
#include "../../lib/mapping/CMap.h"
#include "../../lib/networkPacks/PacksForClient.h"
#include "../../lib/networkPacks/PacksForClientBattle.h"
#include "../../lib/serializer/CMemorySerializer.h"
#include "../../lib/spells/CSpellHandler.h"
#include "../../lib/spells/SpellSchoolHandler.h"
#include "../../lib/texts/CGeneralTextHandler.h"
#include "../../server/CGameHandler.h"
#include "../../server/IGameServer.h"
#include "../../server/ServerNetPackVisitors.h"
#include "../../server/ServerSpellCastEnvironment.h"
#include "../../server/battles/BattleProcessor.h"
#include "../../server/battles/BattleResultProcessor.h"
#include "../../server/processors/TurnOrderProcessor.h"
#include "../../server/queries/BattleQueries.h"
#include "../../server/queries/MapQueries.h"
#include "../../server/queries/QueriesProcessor.h"
#include "../../server/queries/VisitQueries.h"

#include <typeindex>

/// Reaches the few private members a game without a map file has to be put together from: an explicit instantiation may name a private member
template<typename Tag, typename Tag::Type member>
struct PrivateMember
{
	friend typename Tag::Type memberOf(Tag) { return member; }
};
#define DMB_TEST_PRIVATE_MEMBER(NAME, CLASS, ...) \
	struct NAME { using Type = __VA_ARGS__; friend Type memberOf(NAME); }; \
	template struct PrivateMember<NAME, &CLASS>

DMB_TEST_PRIVATE_MEMBER(FileLoaders, CResourceHandler::knownLoaders, std::map<std::string, ISimpleResourceLoader *> *);
DMB_TEST_PRIVATE_MEMBER(HeroCommander, CGHeroInstance::commander, std::unique_ptr<CCommanderInstance> CGHeroInstance::*);
DMB_TEST_PRIVATE_MEMBER(StateMap, CGameState::map, std::unique_ptr<CMap> CGameState::*);
DMB_TEST_PRIVATE_MEMBER(StateStartInfo, CGameState::scenarioOps, std::shared_ptr<StartInfo> CGameState::*);
DMB_TEST_PRIVATE_MEMBER(StartEvents, CGameHandler::reinitScripting, void (CGameHandler::*)());
DMB_TEST_PRIVATE_MEMBER(BattleResults, BattleProcessor::resultProcessor, std::unique_ptr<BattleResultProcessor> BattleProcessor::*);
DMB_TEST_PRIVATE_MEMBER(ActingPlayers, TurnOrderProcessor::actingPlayers, std::set<PlayerColor> TurnOrderProcessor::*);
DMB_TEST_PRIVATE_MEMBER(QueryStacks, QueriesProcessor::queries, std::map<PlayerColor, std::vector<QueryPtr>> QueriesProcessor::*);

/// a map object that notes what it is told
class ProbeObject : public CGObjectInstance
{
public:
	using CGObjectInstance::CGObjectInstance;

	mutable std::vector<int> answers;

	void blockingDialogAnswered(IGameEventCallback & gameEvents, const CGHeroInstance * hero, int32_t answer) const override
	{
		answers.push_back(answer);
	}
};

/// the server's network side: notes what every client, or the client of one player, is sent, and keeps the game state of one client
class FakeServer : public IGameServer
{
public:
	struct Shown
	{
		std::type_index type;
		QueryID queryID;
		PlayerColor player; // of an exchange of heroes only
		bool heroes;        // as above: the message names heroes
	};
	std::vector<Shown> shown;
	std::set<PlayerColor> persons;
	CGameState * state = nullptr;
	CGameState * stateOfClient = nullptr;

	template<typename Pack>
	int timesShown(QueryID question) const
	{
		return static_cast<int>(std::count_if(shown.begin(), shown.end(), [question](const Shown & each)
		{
			return each.type == std::type_index(typeid(Pack)) && each.queryID == question;
		}));
	}

	void setState(EServerState value) {}
	EServerState getState() const { return EServerState::GAMEPLAY; }
	bool isPlayerHost(const PlayerColor & color) const { return false; }
	bool hasPlayerAt(PlayerColor player, GameConnectionID connectionID) const { return true; }
	bool hasBothPlayersAtSameConnection(PlayerColor left, PlayerColor right) const { return false; }
	bool personHasSeat(const PlayerColor & player) const { return persons.count(player) != 0; }

	void applyPack(CPackForClient & pack)
	{
		note(pack);
		// the other packs need the game's own data
		applyLevelUp(*state, pack);
	}

	void sendPack(CPackForClient & pack, GameConnectionID connectionID) { note(pack); }
	void sendPackToPlayer(CPackForClient & pack, const PlayerColor & player) { note(pack); }

private:
	void note(CPackForClient & pack)
	{
		if(const auto * query = dynamic_cast<const Query *>(&pack))
		{
			const auto * trade = dynamic_cast<const ExchangeDialog *>(&pack);
			shown.push_back({typeid(pack), query->queryID, trade ? trade->player : PlayerColor::CANNOT_DETERMINE, trade && trade->hero1.hasValue()});
		}
		applyLevelUp(*stateOfClient, pack);
	}

	static void applyLevelUp(CGameState & game, CPackForClient & pack)
	{
		if(const auto * levelUp = dynamic_cast<const HeroLevelUp *>(&pack))
		{
			auto sent = *levelUp;
			sent.skills.clear(); // sent by name, and the names are the game's own data
			auto received = overTheWire(sent);
			game.apply(received);
		}
		if(const auto * levelUp = dynamic_cast<const CommanderLevelUp *>(&pack))
		{
			auto received = overTheWire(*levelUp);
			// what a commander gains with a level is the game's own data, so the level itself is raised here; the pack that must not raise it is applied
			if(received.levelRaisedBefore)
				game.apply(received);
			else
				game.getHero(received.heroId)->getCommander()->level++;
		}
	}

	/// what a client reads of the pack: a member that is not serialized is lost
	template<typename Pack>
	static Pack overTheWire(const Pack & pack)
	{
		CMemorySerializer wire;
		Pack sent = pack;
		wire.oser & sent;
		Pack received;
		wire.iser & received;
		return received;
	}
};

/// a server with a running game of two allies, put together without the original game's data: two heroes and one object on an empty map
class ServerFixture : public ::testing::Test
{
protected:
	const PlayerColor RED = PlayerColor(0);
	const PlayerColor BLUE = PlayerColor(1);

	std::shared_ptr<CGameState> state;
	std::shared_ptr<CGameState> stateOfClient;
	std::shared_ptr<CGHeroInstance> allyHero; // red
	std::shared_ptr<CGHeroInstance> hero; // blue
	std::shared_ptr<CGHeroInstance> heroOfClient;
	std::shared_ptr<ProbeObject> object;
	FakeServer server;
	std::unique_ptr<CGameHandler> gh;

	static void SetUpTestSuite()
	{
		if(LIBRARY)
			return;
		// only the settings that come with the program. CResourceHandler::initialize would open the user's own folder too, and make it if there is none
		static CFilesystemList files;
		files.addLoader(std::make_unique<CFilesystemLoader>("CONFIG/", "config", 16), false);
		(*memberOf(FileLoaders()))["root"] = &files;
		LIBRARY = new GameLibrary;
		// the text handler reads the original game's tables when it is made. A map only enters its own texts in the container the handler is built on, so that
		// is all there is here: a test must not ask for a text by the handler's own members
		LIBRARY->generaltexth.reset(static_cast<CGeneralTextHandler *>(new TextLocalizationContainer)); // NOLINT
		LIBRARY->settingsHandler = std::make_unique<GameSettings>();
		LIBRARY->resourceTypeHandler = std::make_unique<ResourceTypeHandler>();
		LIBRARY->spellSchoolHandler = std::make_unique<SpellSchoolHandler>();
		LIBRARY->townh = std::make_unique<CTownHandler>();
		LIBRARY->heroh = std::make_unique<CHeroHandler>();
		LIBRARY->skillh = std::make_unique<CSkillHandler>();
		LIBRARY->arth = std::make_unique<CArtHandler>();
		LIBRARY->spellh = std::make_unique<CSpellHandler>();
	}

	void SetUp() override
	{
		state = newState();
		stateOfClient = newState();
		allyHero = addHero(*state, RED);
		hero = addHero(*state, BLUE);
		addHero(*stateOfClient, RED);
		heroOfClient = addHero(*stateOfClient, BLUE);
		object = std::make_shared<ProbeObject>(state.get());
		add(*state, object);

		server.state = state.get();
		server.stateOfClient = stateOfClient.get();
		server.persons = {RED, BLUE};
		gh = std::make_unique<CGameHandler>(server, state);
		(gh.get()->*memberOf(StartEvents()))();
	}

	/// the hero visits the object, which asks yes or no
	QueryID askAboutObject()
	{
		gh->queries->addQuery(std::make_shared<MapObjectVisitQuery>(gh.get(), object.get(), hero.get()));
		BlockingDialog dialog(true, false);
		dialog.player = BLUE;
		gh->showBlockingDialog(object.get(), &dialog);
		return dialog.queryID;
	}

	/// what the server does for a seat whose player comes back, or that a computer takes, and then the new interface's first request
	void newInterfaceInSeat(PlayerColor player)
	{
		gh->onPlayerRejoined(player);
		gh->onAdvInterfaceReady(player);
	}

	static CCommanderInstance & giveCommander(CGHeroInstance & owner)
	{
		auto & commander = owner.*memberOf(HeroCommander());
		commander = std::make_unique<CCommanderInstance>(owner.cb);
		commander->level = 1;
		return *commander;
	}

	std::vector<QueryPtr> & stack(PlayerColor player)
	{
		return (gh->queries.get()->*memberOf(QueryStacks()))[player];
	}

	bool isOnTop(PlayerColor player, QueryID question)
	{
		const auto top = gh->queries->topQuery(player);
		return top && top->queryID == question;
	}

	/// a battle of the player's hero against neutral creatures, won just now
	BattleID fightNeutrals(PlayerColor player)
	{
		auto battle = std::make_unique<BattleInfo>(state.get());
		battle->battleID = BattleID(7);
		battle->getSide(BattleSide::ATTACKER).color = player;
		battle->getSide(BattleSide::ATTACKER).heroID = hero->id;
		battle->getSide(BattleSide::ATTACKER).armyObjectID = hero->id;
		battle->getSide(BattleSide::DEFENDER).color = PlayerColor::NEUTRAL;
		const auto * info = battle.get();
		state->currentBattles.push_back(std::move(battle));

		auto query = std::make_shared<CBattleQuery>(gh.get());
		query->battleID = info->battleID;
		query->players.push_back(player);
		gh->queries->addQuery(query);
		auto & results = *(gh->battles.get()->*memberOf(BattleResults()));
		results.setBattleResult(*info, EBattleResult::NORMAL, BattleSide::ATTACKER);
		results.endBattle(*info);
		return info->battleID;
	}

private:
	std::shared_ptr<CGameState> newState()
	{
		auto created = std::make_shared<CGameState>();
		created.get()->*memberOf(StateMap()) = std::make_unique<CMap>(created.get());
		created.get()->*memberOf(StateStartInfo()) = std::make_shared<StartInfo>();
		for(const auto & color : {RED, BLUE})
		{
			auto & player = created->players.try_emplace(color, created.get()).first->second;
			player.color = color;
			player.human = true;
			player.team = TeamID(0);
			created->actingPlayers.insert(color);
		}
		created->teams[TeamID(0)].id = TeamID(0);
		created->teams[TeamID(0)].players = {RED, BLUE};
		return created;
	}

	static void add(CGameState & game, const std::shared_ptr<CGObjectInstance> & added)
	{
		added->id = ObjectInstanceID(static_cast<int>(game.getMap().objects.size()));
		game.getMap().objects.push_back(added);
	}

	static std::shared_ptr<CGHeroInstance> addHero(CGameState & game, PlayerColor owner)
	{
		auto created = std::make_shared<CGHeroInstance>(&game);
		created->tempOwner = owner;
		created->exp = 0;
		add(game, created);
		return created;
	}
};
