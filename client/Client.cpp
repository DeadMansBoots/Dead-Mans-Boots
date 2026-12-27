/*
 * Client.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "../lib/DmbSeatColours.h"
#include "Global.h"
#include "Client.h"

#include "CPlayerInterface.h"
#include "PlayRecorder.h"
#include "PlayerLocalState.h"
#include "CServerHandler.h"
#include "ClientNetPackVisitors.h"
#include "adventureMap/AdventureMapInterface.h"
#include "battle/BattleInterface.h"
#include "GameEngine.h"
#include "GameInstance.h"
#include "gui/WindowHandler.h"
#include "mapView/mapHandler.h"

#include "../lib/CConfigHandler.h"
#include "../lib/GameLibrary.h"
#include "../lib/texts/CGeneralTextHandler.h"
#include "windows/InfoWindows.h"
#include "../lib/battle/BattleInfo.h"
#include "../lib/CStack.h"
#include "../lib/battle/CPlayerBattleCallback.h"
#include "../lib/callback/CCallback.h"
#include "../lib/callback/CDynLibHandler.h"
#include "lobby/AISettingsWindow.h"
#include "../lib/callback/CGlobalAI.h"
#include "../lib/callback/IGameInfoCallback.h"
#include "../lib/filesystem/Filesystem.h"
#include "../lib/gameState/CGameState.h"
#include "../lib/CPlayerState.h"
#include "../lib/CThreadHelper.h"
#include "../lib/VCMIDirs.h"
#include "../lib/UnlockGuard.h"
#include "../lib/mapObjects/army/CArmedInstance.h"
#include "../lib/mapping/CMapService.h"
#include "../lib/pathfinder/CGPathNode.h"
#include "../lib/serializer/GameConnection.h"

#include <memory>
#include <vcmi/events/EventBus.h>

#if SCRIPTING_ENABLED
#include "../lib/ScriptHandler.h"
#endif

#ifdef VCMI_ANDROID
#include "lib/CAndroidVMHelper.h"
#endif

CPlayerEnvironment::CPlayerEnvironment(PlayerColor player_, CClient * cl_, std::shared_ptr<CCallback> mainCallback_)
	: player(player_),
	cl(cl_),
	mainCallback(mainCallback_)
{

}

const Services * CPlayerEnvironment::services() const
{
	return LIBRARY;
}

vstd::CLoggerBase * CPlayerEnvironment::logger() const
{
	return logGlobal;
}

events::EventBus * CPlayerEnvironment::eventBus() const
{
	return cl->eventBus();//always get actual value
}

const CPlayerEnvironment::BattleCb * CPlayerEnvironment::battle(const BattleID & battleID) const
{
	return mainCallback->getBattle(battleID).get();
}

const CPlayerEnvironment::GameCb * CPlayerEnvironment::game() const
{
	return mainCallback.get();
}

CClient::CClient()
{
	waitingRequest.clear();
}

CClient::~CClient() = default;

IGameInfoCallback & CClient::gameInfo()
{
	return *gamestate;
}

const Services * CClient::services() const
{
	return LIBRARY; //todo: this should be LIBRARY
}

const CClient::BattleCb * CClient::battle(const BattleID & battleID) const
{
	return nullptr; //todo?
}

const CClient::GameCb * CClient::game() const
{
	return gamestate.get();
}

vstd::CLoggerBase * CClient::logger() const
{
	return logGlobal;
}

events::EventBus * CClient::eventBus() const
{
	return clientEventBus.get();
}

void CClient::newGame(std::shared_ptr<CGameState> initializedGameState)
{
	GAME->server().th->update();
	assert(initializedGameState);
	gamestate = initializedGameState;
	gamestate->preInit(LIBRARY);
	DmbSeatColours::update(gamestate->getStartInfo()); // DMB (S424): every seat drawn in the colour picked for it in the lobby
	logNetwork->trace("\tCreating gamestate: %i", GAME->server().th->getDiff());

	initMapHandler();
	reinitScripting();
	initPlayerEnvironments();
	initPlayerInterfaces();
}

void CClient::loadGame(std::shared_ptr<CGameState> initializedGameState)
{
	logNetwork->info("Loading procedure started!");

	logNetwork->info("Game state was transferred over network, loading.");
	gamestate = initializedGameState;
	gamestate->preInit(LIBRARY);
	// DMB (S323): the server named the computer seats after the AIs that play them as it loaded the save; the lobby's list here, which counts for who plays
	// what, still calls them "Computer"
	StartInfo seats = *GAME->server().si;
	for(auto & [color, seat] : seats.playerInfos)
	{
		const auto named = gamestate->getStartInfo()->playerInfos.find(color);
		if(named == gamestate->getStartInfo()->playerInfos.end())
			continue;
		if(seat.isControlledByAI() && !named->second.name.empty())
			seat.name = named->second.name;
		seat.inactive = named->second.inactive; // S751: the server settled it when somebody took the seat; a list still saying "inactive" left them without a game
	}
	gamestate->updateOnLoad(seats);
	DmbSeatColours::update(gamestate->getStartInfo()); // DMB (S424): a saved game keeps its seats' colours
	logNetwork->info("Game loaded, initialize interfaces.");

	initMapHandler();
	reinitScripting();
	initPlayerEnvironments();
	initPlayerInterfaces();
}

void CClient::endNetwork()
{
	GAME->map().endNetwork();

	if (CPlayerInterface::battleInt)
		CPlayerInterface::battleInt->endNetwork();

	for(auto & i : playerint)
	{
		auto interface = std::dynamic_pointer_cast<CPlayerInterface>(i.second);
		if (interface)
			interface->endNetwork();
	}
}

void CClient::finishGameplay()
{
	waitingRequest.requestTermination();

	//suggest interfaces to finish their stuff (AI should interrupt any bg working threads)
	for(auto & i : playerint)
		i.second->finish();
}

void CClient::endGame()
{
#if SCRIPTING_ENABLED
	clientScripts.reset();
#endif

	logNetwork->info("Ending current game!");
	removeGUI();

	GAME->setMapInstance(nullptr);

	logNetwork->info("Deleted mapHandler and gameState.");

	CPlayerInterface::battleInt.reset();
	playerint.clear();
	battleints.clear();
	battleCallbacks.clear();
	playerEnvironments.clear();

	//FIXME: gamestate->currentBattles.clear() will use gamestate. So it shoule be callded before gamestate.reset()
	gamestate->currentBattles.clear();
	gamestate.reset();

	// DMB: a game this client watched turned the watching settings on (session settings live until the program ends): the next game starts as before it
	endDmbWatching();

	logNetwork->info("Deleted playerInts.");
	logNetwork->info("Client stopped.");
}

namespace
{
/// the session settings of a watching client (the command line can give each of them too: --spectate and its companions)
const std::vector<std::string> dmbWatchingKeys = { "spectate", "spectate-skip-battle-result", "spectate-ignore-hero", "spectate-skip-battle" };
}

void CClient::startDmbWatching()
{
	if(settings["session"]["dmb-watching"].Bool())
		return;
	JsonNode before;
	for(const auto & key : dmbWatchingKeys)
		before[key].Bool() = settings["session"][key].Bool();
	Settings session = settings.write["session"];
	session["dmb-watching-before"] = before;
	session["dmb-watching"].Bool() = true;
	for(const auto & key : dmbWatchingKeys)
		session[key].Bool() = true;
}

void CClient::endDmbWatching()
{
	if(!settings["session"]["dmb-watching"].Bool())
		return;
	const JsonNode before = settings["session"]["dmb-watching-before"];
	Settings session = settings.write["session"];
	for(const auto & key : dmbWatchingKeys)
		session[key].Bool() = before[key].Bool();
	session["dmb-watching"].Bool() = false;
	session["dmb-watching-before"] = JsonNode();
}

bool CClient::humanPlaysElsewhere() const
{
	if(!gamestate)
		return false;
	for(const auto & entry : gamestate->players)
	{
		if(entry.second.status != EPlayerStatus::INGAME || !entry.second.isHuman())
			continue;
		if(playerint.count(entry.first))
			continue; // played here: this client's own human, or an AI it runs for a seat whose player left
		return true;
	}
	return false;
}

bool CClient::hostStaysToWatch(PlayerColor defeated) const
{
	if(watchingAfterDefeat || settings["session"]["spectate"].Bool() || settings["session"]["headless"].Bool())
		return false;
	if(!GAME->server().isHost())
		return false;
	const auto own = playerint.find(defeated);
	if(own == playerint.end() || !dynamic_cast<CPlayerInterface *>(own->second.get()))
		return false;
	if(GAME->server().howManyPlayerInterfaces() != 1)
		return false;
	return humanPlaysElsewhere();
}

void CClient::watchAfterDefeat(PlayerColor defeated)
{
	logNetwork->info("DMB (S170): %s, this host's only human, is defeated while a human on another PC still plays: this client stays and watches, and the game goes on", defeated.toString());
	watchingAfterDefeat = defeated;
	startDmbWatching();

	playerEnvironments[PlayerColor::SPECTATOR] = std::make_shared<CPlayerEnvironment>(PlayerColor::SPECTATOR, this, std::make_shared<CCallback>(gamestate, std::nullopt, this));

	// the defeated player's map closes as stock closes it at a defeat; the watcher's map, made by the watcher's interface, opens in its place
	if(ENGINE)
		ENGINE->windows().popWindows(ENGINE->windows().count());
	installNewPlayerInterface(std::make_shared<CPlayerInterface>(PlayerColor::SPECTATOR), PlayerColor::SPECTATOR, true);
	if(ENGINE && adventureInt)
		ENGINE->windows().pushWindow(adventureInt);
}

void CClient::initMapHandler()
{
	// TODO: CMapHandler initialization can probably go somewhere else
	// It's can't be before initialization of interfaces
	// During loading CPlayerInterface from serialized state it's depend on MH
	// Created in headless too, and it has to be.
	//
	// The pack handlers call GAME->map() unconditionally, in 27 places, and
	// GameInstance::map() throws when there is no instance. So the first time
	// anything built a structure or moved an object, the network thread threw
	// and stopped processing packs, leaving any AI waiting on a request
	// blocked forever. That is why headless has never completed a turn.
	//
	// Making one costs nothing: the constructor only stores the map pointer,
	// and every method just forwards to its observer list, which is empty
	// when there is no view attached.
	GAME->setMapInstance(std::make_unique<CMapHandler>(&gameState().getMap()));
	logNetwork->trace("Creating mapHandler: %d ms", GAME->server().th->getDiff());
}

void CClient::initPlayerEnvironments()
{
	playerEnvironments.clear();

	auto allPlayers = GAME->server().getAllClientPlayers(GAME->server().logicConnection->connectionID);
	bool hasHumanPlayer = false;
	for(auto & color : allPlayers)
	{
		// getAllClientPlayers is derived from lobby StartInfo, which still lists players
		// pruned during random map generation; skip those absent from the actual game
		if(color.isValidPlayer() && !gameState().players.count(color))
			continue;

		logNetwork->info("Preparing environment for player %s", color.toString());
		playerEnvironments[color] = std::make_shared<CPlayerEnvironment>(color, this, std::make_shared<CCallback>(gamestate, color, this));

		if(color.isValidPlayer() && !hasHumanPlayer && gameState().players.at(color).isHuman())
			hasHumanPlayer = true;
	}

	if(!hasHumanPlayer && !settings["session"]["headless"].Bool())
	{
		// DMB (K, November 5th: "i don't want to watch battles"; the Opus Reviewer, S001 row O12): a game where the viewer holds no seat starts with the battles skipped; the bar's
		// Battles switch flips it, and the command line's --spectate-skip-battle gives the same. The settings are put back when the game ends (endGame)
		startDmbWatching();
	}
	
	if(settings["session"]["spectate"].Bool())
	{
		playerEnvironments[PlayerColor::SPECTATOR] = std::make_shared<CPlayerEnvironment>(PlayerColor::SPECTATOR, this, std::make_shared<CCallback>(gamestate, std::nullopt, this));
	}
}

void CClient::initPlayerInterfaces()
{
	for(const auto & playerInfo : gameState().getStartInfo()->playerInfos)
	{
		PlayerColor color = playerInfo.first;
		if(!vstd::contains(GAME->server().getAllClientPlayers(GAME->server().logicConnection->connectionID), color))
			continue;
		if(playerInfo.second.inactive) // DMB (S751): a loaded game with a seat nobody plays
		{
			logNetwork->info("S751: seat %s is inactive, no computer is made for it", color.toString());
			continue;
		}

		if(!vstd::contains(playerint, color))
		{
			logNetwork->info("Preparing interface for player %s", color.toString());
			if(playerInfo.second.isControlledByAI() || settings["session"]["onlyai"].Bool())
			{
				bool alliedToHuman = false;
				for(const auto & allyInfo : gameState().getStartInfo()->playerInfos)
					if (gameState().getPlayerTeam(allyInfo.first) == gameState().getPlayerTeam(playerInfo.first) && allyInfo.second.isControlledByHuman())
						alliedToHuman = true;

				auto AiToGive = aiNameForPlayer(playerInfo.second, false, alliedToHuman);
				logNetwork->info("Player %s will be lead by %s", color.toString(), AiToGive);
				installNewPlayerInterface(CDynLibHandler::getNewAI(AiToGive), color);
			}
			else
			{
				logNetwork->info("Player %s will be lead by human", color.toString());
				installNewPlayerInterface(std::make_shared<CPlayerInterface>(color), color);
			}

			if(!advInterfaceReadySent.contains(color))
			{
				advInterfaceReadySent.insert(color);
				AdvInterfaceReady air;
				sendRequest(air, color, /* waitTillRealize = */ false);
			}
		}
	}

	if(settings["session"]["spectate"].Bool())
	{
		installNewPlayerInterface(std::make_shared<CPlayerInterface>(PlayerColor::SPECTATOR), PlayerColor::SPECTATOR, true);
	}

	if(GAME->server().getAllClientPlayers(GAME->server().logicConnection->connectionID).count(PlayerColor::NEUTRAL))
		installNewBattleInterface(CDynLibHandler::getNewBattleAI(CDynLibHandler::whoPlays(settings["ai"]["combatNeutralAI"].String(), true).name), PlayerColor::NEUTRAL);

	// DMB (S002, S323): tell the host which chosen AIs cannot play here and what plays instead (a mod removed since the save, or one made for
	// another version), the ones for battles too: the computer seats' own or the launcher's, the neutral creatures' and the auto combat's
	if(GAME->server().isHost())
	{
		const auto battle = [this](const std::string & wanted, const std::vector<PlayerColor> & seats)
		{
			const auto answer = CDynLibHandler::whoPlays(wanted, true);
			if(answer.why != CDynLibHandler::Playing::Why::LOADS)
				noteAIReplaced({wanted, answer.name, static_cast<int>(answer.why), seats, true}, answer.detail);
		};
		for(const auto & [color, seat] : gameState().getStartInfo()->playerInfos)
			if(seat.isControlledByAI() && gameState().players.count(color))
			{
				if(!seat.aiBattle.empty())
					battle(seat.aiBattle, {color});
				battle(settings["ai"]["combatEnemyAI"].String(), {color});
			}
		battle(settings["ai"]["combatNeutralAI"].String(), {});
		battle(settings["ai"]["combatAlliedAI"].String(), {});
	}
	showAIReplaced();

	logNetwork->trace("Initialized player interfaces %d ms", GAME->server().th->getDiff());
}

void CClient::takeOverByAI(PlayerColor color, bool battleOnly)
{
	const auto & infos = gameState().getStartInfo()->playerInfos;
	const auto info = infos.find(color);
	if(!battleOnly && battleStandIns.erase(color) && vstd::contains(playerint, color))
	{
		// S611: the host lets the computer play while the stand-in is still in the seat's battle: the same AI plays on, and is given the turn now
		logNetwork->info("Player %s: the stand-in of its battle plays the seat from here", color.toString());
		advInterfaceReadySent.insert(color);
		AdvInterfaceReady air;
		sendRequest(air, color, /* waitTillRealize = */ false);
		return;
	}
	if(battleOnly && vstd::contains(playerint, color) && !dynamic_cast<CPlayerInterface *>(playerint.at(color).get()))
	{
		// S751: the host made a computer's seat inactive in the middle of a battle: the same computer fights it to its end and is given no more turns
		logNetwork->info("S751: the computer of seat %s fights its battle and nothing more", color.toString());
		battleStandIns.insert(color);
		return;
	}
	if(info == infos.end() || vstd::contains(playerint, color))
		return;
	// the seat's own start info says human; the AI is picked as for an AI that plays beside a human
	const std::string aiName = aiNameForPlayer(info->second, false, true);
	if(battleOnly)
		battleStandIns.insert(color);
	logNetwork->info(battleOnly ? "Player %s left the game: %s fights the seat's battle and nothing more" : "Player %s left the game: %s takes over the seat", color.toString(), aiName);
	// this client made environments only for the seats it had at the start (R13: playerEnvironments.at threw out_of_range and ended the host's game)
	if(!playerEnvironments.count(color))
		playerEnvironments[color] = std::make_shared<CPlayerEnvironment>(color, this, std::make_shared<CCallback>(gamestate, color, this));
	installNewPlayerInterface(CDynLibHandler::getNewAI(aiName), color);
	seatsOfPlayersWhoLeft.insert(color);
	advInterfaceReadySent.insert(color);
	AdvInterfaceReady air;
	sendRequest(air, color, /* waitTillRealize = */ false);

	// S239 (K 11-15, the host froze at 14:22 after "zach's cat batted at his ethernet cable and yanked it out" mid-battle): a seat that leaves in the
	// middle of its battle hands the battle to the stand-in too. The AI was made after the battle began, so it never had battleStart and nobody played
	// the seat's units: the battle query stayed open, and the AI's turn asked the server for map actions it refused 300 times in 17 seconds ("has to answer
	// queries"), each one shown to every player. Now the AI gets the battle as at its start (its turn then waits for the battle's end, as an AI's does),
	// and the move the seat owes now
	if(const BattleInfo * battle = gameState().getBattle(color))
	{
		const BattleID battleID = battle->getBattleID();
		const auto & leftSide = battle->getSide(BattleSide::LEFT_SIDE);
		const auto & rightSide = battle->getSide(BattleSide::RIGHT_SIDE);
		const BattleSide side = leftSide.color == color ? BattleSide::LEFT_SIDE : BattleSide::RIGHT_SIDE;
		logNetwork->info("Player %s left in the middle of a battle: %s plays the battle from here (S239)", color.toString(), aiName);
		if(battleCallbacks.count(color))
			battleCallbacks[color]->onBattleStarted(battle);
		if(battleints.count(color))
			battleints[color]->battleStart(battleID, leftSide.getArmy(), rightSide.getArmy(), battle->tile, leftSide.getHero(), rightSide.getHero(), side, battle->replayAllowed);
		// the player left after the last blow: the server tells the result next, and nobody has a move to make
		if(decidedBattles.count(battleID))
			logNetwork->info("Player %s: the battle is decided, only what follows it is left to the stand-in", color.toString());
		else if(battle->tacticDistance && battle->getSide(battle->tacticsSide).color == color && battleints.count(color))
			battleints[color]->yourTacticPhase(battleID, battle->tacticDistance);
		else if(const CStack * active = battle->battleGetStackByID(battle->activeStack, false))
		{
			const PlayerColor owner = active->isHypnotized()
				? (leftSide.color == active->unitOwner() ? rightSide.color : leftSide.color)
				: active->unitOwner();
			if(owner == color)
			{
				logNetwork->info("Player %s: the stand-in makes the move its unit owes (S239)", color.toString());
				startPlayerBattleAction(battleID, color);
			}
		}
	}
}

std::vector<PlayerColor> CClient::aiSeats()
{
	std::vector<PlayerColor> seats;
	for(const auto & each : playerint)
	{
		if(!each.first.isValidPlayer() || dynamic_cast<CPlayerInterface *>(each.second.get()) || fightsOnly(each.first))
			continue;
		const auto * state = gameInfo().getPlayerState(each.first, false);
		if(state && state->status == EPlayerStatus::INGAME)
			seats.push_back(each.first);
	}
	return seats;
}

void CClient::releaseAI(PlayerColor color)
{
	logNetwork->info("Player %s is back: the AI lets go of the seat", color.toString());
	// S236: this runs on the network thread, the one that delivers every answer. The AI's turn thread may be waiting for one (K's hosts froze at 13:53 and
	// 14:01 on November 15th: MoveHero and HireHero requests, then ~AIGateway here waited for that thread forever). So, as stock's finishGameplay does for
	// a whole game: the seat's waits end first and it sends nothing more, then the AI stops its own threads (finish), then it is destroyed
	std::vector<int> pending;
	{
		std::scoped_lock lock(requestSeatsMutex);
		releasingSeats.insert(color);
		for(const auto & [id, seat] : requestSeats)
			if(seat == color)
				pending.push_back(id);
		droppedRequests.insert(pending.begin(), pending.end());
	}
	for(int id : pending)
		if(waitingRequest.tryRemovingElement(id))
			logNetwork->info("Player %s: the AI's request %d will not be answered here; its wait ends (S236)", color.toString(), id);
	const auto iface = playerint.find(color);
	if(iface != playerint.end())
		iface->second->finish();
	playerint.erase(color);
	battleints.erase(color);
	battleCallbacks.erase(color);
	advInterfaceReadySent.erase(color);
	battleStandIns.erase(color);
	seatsOfPlayersWhoLeft.erase(color);
	{
		std::scoped_lock lock(requestSeatsMutex);
		releasingSeats.erase(color);
		for(int id : pending)
		{
			droppedRequests.erase(id);
			requestSeats.erase(id);
		}
	}
	logNetwork->info("Player %s: the AI has let go of the seat (S236)", color.toString());
}

std::string CClient::aiNameForPlayer(const PlayerSettings & ps, bool battleAI, bool alliedToHuman) const
{
	const char * const kind = battleAI ? "battle" : "adventure";
	// every choice below that cannot play here is noted with the seat, and what plays instead once that is known
	std::vector<std::pair<std::string, CDynLibHandler::Playing>> cannot;
	const auto plays = [&](const std::string & wanted)
	{
		const auto answer = CDynLibHandler::whoPlays(wanted, battleAI);
		if(answer.why == CDynLibHandler::Playing::Why::LOADS)
			return true;
		cannot.emplace_back(wanted, answer);
		return false;
	};
	const auto decided = [&](const std::string & ai)
	{
		for(const auto & [wanted, answer] : cannot)
			noteAIReplaced({wanted, ai, static_cast<int>(answer.why), {ps.color}, battleAI}, answer.detail);
		return ai;
	};
	// DMB (S002, K 11-07: "any mix of any ai at any difficulty in any slot"): the seat's own AI, set by the host in the lobby's AI
	// Settings, comes first. One the host's PC does not have (a mod removed since the save) falls through to the rules below
	const std::string & seatAI = battleAI ? ps.aiBattle : ps.aiAdventure;
	if(!seatAI.empty() && plays(seatAI))
	{
		logNetwork->info("Player %s: the seat's own %s AI %s", ps.color.toString(), kind, seatAI);
		return seatAI;
	}
	// DMB: an AI plugin from an active mod counts as installed too (CDynLibHandler::findAILibrary)
	if(ps.name.size() && CDynLibHandler::whoPlays(ps.name, battleAI).why == CDynLibHandler::Playing::Why::LOADS)
		return decided(ps.name);

	// Per-colour adventure AI override, so two different AIs can be put on
	// one map with nobody watching.
	//
	// The engine's own way of picking an AI per slot is PlayerSettings::name,
	// and it works, but nothing fills that name in for an AI-only game. The
	// name comes from the connected client's player name, and the server
	// gives every AI slot the localised word "Computer" instead
	// (CVCMIServer.cpp). So the name never matches a dll, every slot falls
	// through to ai.adventureEnemyAI, and an AI-only game has always been the
	// same AI playing itself. That makes a head-to-head impossible to set up,
	// which is the one measurement that says whether this AI is any good.
	//
	// settings.json:
	//   "ai": { "playerAIOverrides": { "red": "OmniAI", "blue": "Nullkiller" } }
	//
	// Adventure AI only. Battles stay on ai.combatNeutralAI for both sides so
	// the comparison measures adventure play rather than two battle AIs.
	//
	// This key has to be declared in config/schemas/settings.json, and the
	// reason is worth writing down because it is not the obvious one. An
	// unknown enum VALUE is safe, which is why adventureEnemyAI = "OmniAI"
	// works without a schema edit: JsonUtils::validate only warns and keeps
	// it. An unknown KEY is deleted. SettingsStorage::init calls maximize,
	// maximize calls eraseOptionalNodes, and that erases every entry of a
	// struct that the schema's "required" list does not name. Without the
	// schema entry this node is gone before the client reads it, and the
	// match silently runs one AI against itself.
	if(!battleAI)
	{
		const JsonNode & overrides = settings["ai"]["playerAIOverrides"];
		if(overrides.isStruct())
		{
			const auto & m = overrides.Struct();
			const auto it = m.find(ps.color.toString());
			if(it != m.end() && it->second.isString() && !it->second.String().empty())
			{
				const std::string & wanted = it->second.String();
				if(plays(wanted))
				{
					logNetwork->info("Player %s overridden to adventure AI %s",
						ps.color.toString(), wanted);
					return decided(wanted);
				}
			}
		}
	}

	// S323: the launcher's default too, when it cannot load, is replaced here and not silently in the loader
	const std::string byDefault = aiNameForPlayer(battleAI, alliedToHuman);
	return decided(plays(byDefault) ? byDefault : cannot.back().second.name);
}

void CClient::noteAIReplaced(const AIReplaced & what, const std::string & detail) const
{
	const std::string seat = what.seats.empty() ? std::string("neutral creatures or auto combat") : "player " + what.seats.front().toString();
	logGlobal->warn("S323: the %s AI %s cannot play for %s: %s; %s plays instead", what.battle ? "battle" : "adventure", what.wanted, seat, detail, what.instead);
	for(auto & known : aiReplaced)
		if(known.wanted == what.wanted && known.instead == what.instead && known.why == what.why && known.battle == what.battle)
		{
			for(const auto & color : what.seats)
				if(!vstd::contains(known.seats, color))
					known.seats.push_back(color);
			return;
		}
	aiReplaced.push_back(what);
}

void CClient::showAIReplaced() const
{
	// DMB (S323, K, November 17th: "computers should get their ai-type for their name in game"): one window for the whole start, in plain words; the
	// game goes on behind it and OK closes it
	if(aiReplaced.empty() || !ENGINE || settings["session"]["headless"].Bool() || ENGINE->windows().findWindows<AdventureMapInterface>().empty())
		return;
	const auto list = std::move(aiReplaced);
	aiReplaced.clear();
	std::string text = "{" + LIBRARY->generaltexth->translate("vcmi.dmb.aiReplaced.title") + "}";
	static const std::array<std::string, 4> whys = {"notInstalled", "notInstalled", "otherVersion", "broken"};
	for(const auto & each : list)
	{
		std::string line = LIBRARY->generaltexth->translate("vcmi.dmb.aiReplaced." + whys.at(each.why));
		boost::algorithm::replace_all(line, "%wanted", AISettingsWindow::displayName(each.wanted));
		std::string instead = LIBRARY->generaltexth->translate(each.battle ? "vcmi.dmb.aiReplaced.insteadBattle" : "vcmi.dmb.aiReplaced.instead");
		boost::algorithm::replace_all(instead, "%instead", AISettingsWindow::displayName(each.instead));
		boost::algorithm::replace_all(line, "%plays", instead);
		text += "\n\n" + line;
	}
	ENGINE->dispatchMainThread([text]() { CInfoWindow::showInfoDialog(text, {}); });
}

std::string CClient::aiNameForPlayer(bool battleAI, bool alliedToHuman) const
{
	const int sensibleAILimit = settings["session"]["oneGoodAI"].Bool() ? 1 : PlayerColor::PLAYER_LIMIT_I;
	std::string goodAdventureAI = alliedToHuman ? settings["ai"]["adventureAlliedAI"].String() : settings["ai"]["adventureEnemyAI"].String();
	std::string goodBattleAI = settings["ai"]["combatNeutralAI"].String();
	std::string goodAI = battleAI ? goodBattleAI : goodAdventureAI;
	std::string badAI = battleAI ? "StupidAI" : "EmptyAI";

	//TODO what about human players
	if(battleints.size() >= sensibleAILimit)
		return badAI;

	return goodAI;
}

void CClient::installNewPlayerInterface(std::shared_ptr<CGameInterface> gameInterface, PlayerColor color, bool battlecb)
{
	playerint[color] = gameInterface;

	logGlobal->trace("\tInitializing the interface for player %s", color.toString());
	auto cb = std::make_shared<CCallback>(gamestate, color, this);
	battleCallbacks[color] = cb;
	gameInterface->initGameInterface(playerEnvironments.at(color), cb);

	installNewBattleInterface(gameInterface, color, battlecb);
}

void CClient::installNewBattleInterface(std::shared_ptr<CBattleGameInterface> battleInterface, PlayerColor color, bool needCallback)
{
	battleints[color] = battleInterface;

	if(needCallback)
	{
		logGlobal->trace("\tInitializing the battle interface for player %s", color.toString());
		auto cbc = std::make_shared<CBattleCallback>(color, this);
		battleCallbacks[color] = cbc;
		battleInterface->initBattleInterface(playerEnvironments.at(color), cbc);
	}
}

void CClient::handlePack(CPackForClient & pack)
{
	PlayRecorder::get().clientPack(pack); // DMB play recorder: what the game answered, seen before it is applied
	ApplyClientNetPackVisitor afterVisitor(*this, gameState());
	ApplyFirstClientNetPackVisitor beforeVisitor(*this, gameState());

	pack.visit(beforeVisitor);
	logNetwork->trace("\tMade first apply on cl: %s", typeid(pack).name());
	{
		std::unique_lock lock(CGameState::mutex);
		gameState().apply(pack);
	}
	logNetwork->trace("\tApplied on gs: %s", typeid(pack).name());
	pack.visit(afterVisitor);
	logNetwork->trace("\tMade second apply on cl: %s", typeid(pack).name());
}

std::optional<BattleAction> CClient::makeSurrenderRetreatDecision(PlayerColor player, const BattleID & battleID, const BattleStateInfoForRetreat & battleState)
{
	return playerint[player]->makeSurrenderRetreatDecision(battleID, battleState);
}

int CClient::sendRequest(const CPackForServer & request, PlayerColor player, bool waitTillRealize)
{
	ui32 requestID = requestCounter++;
	logNetwork->trace("Sending a request \"%s\". It'll have an ID=%d.", typeid(request).name(), requestID);

	{
		// S236: a seat whose stand-in AI is letting go sends nothing more; its AI's turn ends as at a game's end
		std::scoped_lock lock(requestSeatsMutex);
		if(releasingSeats.count(player))
		{
			logNetwork->info("Request \"%s\" of seat %s not sent: its AI is letting go of the seat (S236)", typeid(request).name(), player.toString());
			throw TerminationRequestedException();
		}
		requestSeats[requestID] = player;
		// under the same lock, so releaseAI never collects a request that is not yet in waitingRequest
		waitingRequest.pushBack(requestID);
	}
	request.requestID = requestID;
	request.player = player;
	if(vstd::contains(playerint, player))
	{
		// DMB play recorder: what the human player asked for, and (S077 R1) what an AI seat this client runs asked for, with its name
		const auto & iface = playerint[player];
		if(dynamic_cast<CPlayerInterface *>(iface.get()))
			PlayRecorder::get().request(request, player);
		else
			PlayRecorder::get().request(request, player, iface->dllName.empty() ? std::string("AI") : iface->dllName);
	}
	GAME->server().sendGamePack(request);
	if(vstd::contains(playerint, player))
		playerint[player]->requestSent(&request, requestID);

	if(waitTillRealize)
	{
		logGlobal->trace("We'll wait till request %d is answered.\n", requestID);
		auto gsUnlocker = vstd::makeUnlockSharedGuard(CGameState::mutex);
		waitingRequest.waitWhileContains(requestID);
		// S236: the wait ended because the seat's AI is letting go (releaseAI), not because the server answered
		bool dropped = false;
		{
			std::scoped_lock lock(requestSeatsMutex);
			dropped = droppedRequests.erase(requestID) > 0;
			requestSeats.erase(requestID);
		}
		if(dropped)
		{
			logNetwork->info("Request %d of seat %s: the wait ended without an answer, the seat's AI lets go (S236)", requestID, player.toString());
			throw TerminationRequestedException();
		}
	}

	return requestID;
}

void CClient::requestAnswered(int requestID)
{
	std::scoped_lock lock(requestSeatsMutex);
	requestSeats.erase(requestID);
}

void CClient::battleStarted(const BattleID & battleID)
{
	const BattleInfo * info = gameState().getBattle(battleID);
	decidedBattles.erase(battleID);

	std::shared_ptr<CPlayerInterface> att;
	std::shared_ptr<CPlayerInterface> def;
	const auto & leftSide = info->getSide(BattleSide::LEFT_SIDE);
	const auto & rightSide = info->getSide(BattleSide::RIGHT_SIDE);

	// DMB: whether a watching client shows this battle is decided here, at its start (settings session.spectate-skip-battle: the command line, the observer bar's switch)
	const bool spectatorWatches = settings["session"]["spectate"].Bool() && !settings["session"]["spectate-skip-battle"].Bool();
	if(spectatorWatches)
		spectatedBattles.insert(battleID);

	for(auto & battleCb : battleCallbacks)
	{
		if(!battleCb.first.isValidPlayer() || battleCb.first == leftSide.color || battleCb.first == rightSide.color)
			battleCb.second->onBattleStarted(info);
	}

	//If quick combat is not, do not prepare interfaces for battleint
	auto callBattleStart = [&](PlayerColor color, BattleSide side)
	{
		if(vstd::contains(battleints, color))
			battleints[color]->battleStart(info->battleID, leftSide.getArmy(), rightSide.getArmy(), info->tile, leftSide.getHero(), rightSide.getHero(), side, info->replayAllowed);
	};
	
	callBattleStart(leftSide.color, BattleSide::LEFT_SIDE);
	callBattleStart(rightSide.color, BattleSide::RIGHT_SIDE);
	callBattleStart(PlayerColor::UNFLAGGABLE, BattleSide::RIGHT_SIDE);
	if(spectatorWatches)
		callBattleStart(PlayerColor::SPECTATOR, BattleSide::RIGHT_SIDE);
	
	if(vstd::contains(playerint, leftSide.color) && playerint[leftSide.color]->human)
		att = std::dynamic_pointer_cast<CPlayerInterface>(playerint[leftSide.color]);

	if(vstd::contains(playerint, rightSide.color) && playerint[rightSide.color]->human)
		def = std::dynamic_pointer_cast<CPlayerInterface>(playerint[rightSide.color]);
	
	//Remove player interfaces for auto battle (quickCombat option)
	if((att && att->isAutoFightOn) || (def && def->isAutoFightOn))
	{
		auto endTacticPhaseIfEligible = [info](const CPlayerInterface * interface)
		{
			if (interface->cb->getBattle(info->battleID)->battleGetTacticDist())
			{
				auto side = interface->cb->getBattle(info->battleID)->playerToSide(interface->playerID);

				if(interface->playerID == info->getSide(info->tacticsSide).color)
				{
					auto action = BattleAction::makeEndOFTacticPhase(side);
					interface->cb->battleMakeTacticAction(info->battleID, action);
				}
			}
		};

		if(att && att->isAutoFightOn)
			endTacticPhaseIfEligible(att.get());
		else // def && def->isAutoFightOn
			endTacticPhaseIfEligible(def.get());

		att.reset();
		def.reset();
	}

	if(!settings["session"]["headless"].Bool())
	{
		if(att || def)
		{
			CPlayerInterface::battleInt = std::make_shared<BattleInterface>(info->getBattleID(), leftSide.getArmy(), rightSide.getArmy(), leftSide.getHero(), rightSide.getHero(), att, def);
		}
		else if(spectatorWatches)
		{
			//TODO: This certainly need improvement
			auto spectratorInt = std::dynamic_pointer_cast<CPlayerInterface>(playerint[PlayerColor::SPECTATOR]);
			spectratorInt->cb->onBattleStarted(info);
			CPlayerInterface::battleInt = std::make_shared<BattleInterface>(info->getBattleID(), leftSide.getArmy(), rightSide.getArmy(), leftSide.getHero(), rightSide.getHero(), att, def, spectratorInt);
		}
	}

	if(info->tacticDistance)
	{
		auto tacticianColor = info->getSide(info->tacticsSide).color;

		if (vstd::contains(battleints, tacticianColor))
			battleints[tacticianColor]->yourTacticPhase(info->battleID, info->tacticDistance);
	}
}

void CClient::battleFinished(const BattleID & battleID)
{
	decidedBattles.insert(battleID);

	for(auto side : { BattleSide::ATTACKER, BattleSide::DEFENDER })
	{
		const PlayerColor color = gameState().getBattle(battleID)->getSide(side).color;
		if(battleCallbacks.count(color) && interfaceFights(color, battleID))
			battleCallbacks[color]->onBattleEnded(battleID);
	}

	if(spectatedBattles.erase(battleID))
	{
		battleCallbacks[PlayerColor::SPECTATOR]->onBattleEnded(battleID);

		// the spectator interface's own callback was given the battle in battleStarted (a different object from battleCallbacks[SPECTATOR]) and, left engaged, kept
		// a pointer to a battle the game state had deleted: the map renderer read it (attackedMonsterDirection) on the next redraw and crashed a watched game
		const auto spectatorInt = std::dynamic_pointer_cast<CPlayerInterface>(playerint[PlayerColor::SPECTATOR]);
		if(spectatorInt && spectatorInt->cb && spectatorInt->cb->getActiveBattles().count(battleID))
			spectatorInt->cb->onBattleEnded(battleID);
	}
}

bool CClient::interfaceFights(PlayerColor color, const BattleID & battleID) const
{
	const auto callback = battleCallbacks.find(color);
	return callback == battleCallbacks.end() || callback->second->getActiveBattles().count(battleID) != 0;
}

void CClient::startPlayerBattleAction(const BattleID & battleID, PlayerColor color)
{
	if (battleints.count(color) == 0)
		return; // not our combat in MP

	auto battleint = battleints.at(color);

	if (!battleint->human && ENGINE)
	{
		// we want to avoid locking gamestate and causing UI to freeze while AI is making turn
		const auto gamesBefore = GAME->server().endedGames();
		{
			auto unlockInterface = vstd::makeUnlockGuard(ENGINE->interfaceMutex);
			battleint->activeStack(battleID, gameState().getBattle(battleID)->battleGetStackByID(gameState().getBattle(battleID)->activeStack, false));
		}
		GAME->server().leaveIfGameEnded(gamesBefore); // DMB (S254)
	}
	else
	{
		battleint->activeStack(battleID, gameState().getBattle(battleID)->battleGetStackByID(gameState().getBattle(battleID)->activeStack, false));
	}
}

void CClient::reinitScripting()
{
	clientEventBus = std::make_unique<events::EventBus>();
#if SCRIPTING_ENABLED
	clientScripts.reset(new scripting::PoolImpl(this));
#endif
}

void CClient::removeGUI() const
{
	// CClient::endGame
	if(ENGINE) // none in a headless client (DMB, October 14th: the headless cleanup ends the game too)
		ENGINE->windows().clear();
	adventureInt.reset();
	logGlobal->info("Removed GUI.");

	GAME->setInterfaceInstance(nullptr);
}

void CClient::registerBattleInterface(std::shared_ptr<IBattleEventsReceiver> battleEvents, PlayerColor color)
{
	additionalBattleInts[color].push_back(battleEvents);
}

void CClient::unregisterBattleInterface(std::shared_ptr<IBattleEventsReceiver> battleEvents, PlayerColor color)
{
	additionalBattleInts[color] -= battleEvents;
}
