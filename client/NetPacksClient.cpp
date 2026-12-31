/*
 * NetPacksClient.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "ClientNetPackVisitors.h"
#include "../lib/DmbObserverPause.h"
#include "../lib/DmbSeatColours.h"

#include "Client.h"
#include "CPlayerInterface.h"
#include "PlayRecorder.h"
#include "windows/HostControlsWindow.h"
#include "windows/GUIClasses.h"
#include "windows/CCastleInterface.h"
#include "mapView/mapHandler.h"
#include "mainmenu/CMainMenu.h"
#include "adventureMap/AdventureMapInterface.h"
#include "adventureMap/CInGameConsole.h"
#include "battle/BattleInterface.h"
#include "battle/BattleWindow.h"
#include "GameEngine.h"
#include "GameInstance.h"
#include "gui/WindowHandler.h"
#include "widgets/MiscWidgets.h"
#include "widgets/Buttons.h"
#include "widgets/Images.h"
#include "windows/CWindowObject.h"
#include "CMT.h"
#include "GameChatHandler.h"
#include "CServerHandler.h"
#include "UIHelper.h"

#include "../lib/callback/CCallback.h"
#include "../lib/filesystem/Filesystem.h"
#include "../lib/filesystem/FileInfo.h"
#include "../lib/texts/CGeneralTextHandler.h"
#include "../lib/GameLibrary.h"
#include "../lib/mapping/CMap.h"
#include "../lib/VCMIDirs.h"
#include "../lib/CSoundBase.h"
#include "../lib/StartInfo.h"
#include "../lib/CConfigHandler.h"
#include "../lib/mapObjects/MiscObjects.h"
#include "../lib/mapObjects/CGMarket.h"
#include "../lib/mapObjects/CGTownInstance.h"
#include "../lib/gameState/CGameState.h"
#include "../lib/CStack.h"
#include "../lib/battle/BattleInfo.h"
#include "../lib/GameConstants.h"
#include "../lib/CPlayerState.h"
#include "DmbRejoin.h"
#include "windows/InfoWindows.h"
#include "windows/GUIClasses.h"
#include "CServerHandler.h"
#include "widgets/TextControls.h"
#include "../lib/texts/MetaString.h"
#include "../lib/serializer/GameConnection.h"

// TODO: as Tow suggested these template should all be part of CClient
// This will require rework spectator interface properly though

template<typename T, typename ... Args, typename ... Args2>
bool callOnlyThatInterface(CClient & cl, PlayerColor player, void (T::*ptr)(Args...), Args2 && ...args)
{
	if(vstd::contains(cl.playerint, player))
	{
		((*cl.playerint[player]).*ptr)(std::forward<Args2>(args)...);
		return true;
	}
	return false;
}

template<typename T, typename ... Args, typename ... Args2>
bool callInterfaceIfPresent(CClient & cl, PlayerColor player, void (T::*ptr)(Args...), Args2 && ...args)
{
	bool called = callOnlyThatInterface(cl, player, ptr, std::forward<Args2>(args)...);
	return called;
}

template<typename T, typename ... Args, typename ... Args2>
void callOnlyThatBattleInterface(CClient & cl, PlayerColor player, void (T::*ptr)(Args...), Args2 && ...args)
{
	if(vstd::contains(cl.battleints,player))
		((*cl.battleints[player]).*ptr)(std::forward<Args2>(args)...);

	if(cl.additionalBattleInts.count(player))
	{
		for(auto bInt : cl.additionalBattleInts[player])
			((*bInt).*ptr)(std::forward<Args2>(args)...);
	}
}

template<typename T, typename ... Args, typename ... Args2>
void callBattleInterfaceIfPresent(CClient & cl, PlayerColor player, void (T::*ptr)(Args...), Args2 && ...args)
{
	callOnlyThatInterface(cl, player, ptr, std::forward<Args2>(args)...);
}

//calls all normal interfaces and privileged ones, playerints may be updated when iterating over it, so we need a copy
template<typename T, typename ... Args, typename ... Args2>
void callAllInterfaces(CClient & cl, void (T::*ptr)(Args...), Args2 && ...args)
{
	for(auto pInt : cl.playerint)
		((*pInt.second).*ptr)(std::forward<Args2>(args)...);
}

//calls all normal interfaces and privileged ones, playerints may be updated when iterating over it, so we need a copy
template<typename T, typename ... Args, typename ... Args2>
void callBattleInterfaceIfPresentForBothSides(CClient & cl, const BattleID & battleID, void (T::*ptr)(Args...), Args2 && ...args)
{
	assert(cl.gameState().getBattle(battleID));

	if(!cl.gameState().getBattle(battleID))
	{
		logGlobal->error("Attempt to call battle interface without ongoing battle!");
		return;
	}

	callOnlyThatBattleInterface(cl, cl.gameState().getBattle(battleID)->getSide(BattleSide::ATTACKER).color, ptr, std::forward<Args2>(args)...);
	callOnlyThatBattleInterface(cl, cl.gameState().getBattle(battleID)->getSide(BattleSide::DEFENDER).color, ptr, std::forward<Args2>(args)...);
	if(cl.spectatesBattle(battleID) && GAME->interface()->battleInt)
	{
		callOnlyThatBattleInterface(cl, PlayerColor::SPECTATOR, ptr, std::forward<Args2>(args)...);
	}
}

/// as in H3, the AI keeps playing if the prompt after its turn is left unanswered
static constexpr uint32_t aiSoloPromptTimeoutMs = 2000;

/// gosolo replaces the very interfaces a netpack visitor iterates over, so it runs after the visitor
static void requestAiSoloToggle(EAiSoloMode mode, bool ownVision = false)
{
	ENGINE->dispatchMainThread([mode, ownVision]()
	{
		if(GAME->server().client)
			GAME->server().client->toggleAiSolo(mode, ownVision);
	});
}

/// Gives control back, but never in the middle of a turn the AI is still playing
static void requestAiSoloStop()
{
	if(!settings["session"]["aiSolo"].Bool())
		return;

	const PlayerColor player = GAME->interface() ? GAME->interface()->playerID : PlayerColor::NEUTRAL;

	if(GAME->server().client && GAME->server().client->gameState().actingPlayers.count(player))
	{
		// taking over now would leave the half finished turn of the AI behind
		Settings session = settings.write["session"];
		session["aiSoloStopRequested"].Bool() = true;

		GAME->server().getGameChat().onNewSystemMessageReceived(
			LIBRARY->generaltexth->translate("vcmi.adventureMap.aiSoloStopsNextTurn"));
		return;
	}

	requestAiSoloToggle(EAiSoloMode::NONE);
}

static void showEagleEyeLearnedSpellsDialog(CClient & cl, ObjectInstanceID heroId, const std::set<SpellID> & spells, PlayerColor player)
{
	if(spells.empty())
		return;

	const auto * hero = cl.gameInfo().getHero(heroId);
	assert(hero);
	// spells learned at the start of a battle arrive with the battle window already open, which hides the info bar
	callInterfaceIfPresent(cl, player, &CGameInterface::showInfoDialog, EInfoWindowMode::MODAL, UIHelper::getEagleEyeInfoWindowText(*hero, spells), UIHelper::getSpellsComponents(spells), soundBase::soundID(0));
}

void ApplyClientNetPackVisitor::visitSetResources(SetResources & pack)
{
	//todo: inform on actual resource set transferred
	callInterfaceIfPresent(cl, pack.player, &IGameEventsReceiver::receivedResource);
}

void ApplyClientNetPackVisitor::visitSetHeroExperience(SetHeroExperience & pack)
{
	const CGHeroInstance * h = cl.gameInfo().getHero(pack.id);
	if(!h)
	{
		logNetwork->error("Cannot find hero with pack.id %d", pack.id.getNum());
		return;
	}
	callInterfaceIfPresent(cl, h->tempOwner, &IGameEventsReceiver::heroExperienceChanged, h, pack.val);
}

void ApplyClientNetPackVisitor::visitSetPrimarySkill(SetPrimarySkill & pack)
{
	const CGHeroInstance * h = cl.gameInfo().getHero(pack.id);
	if(!h)
	{
		logNetwork->error("Cannot find hero with pack.id %d", pack.id.getNum());
		return;
	}
	callInterfaceIfPresent(cl, h->tempOwner, &IGameEventsReceiver::heroPrimarySkillChanged, h, pack.which, pack.val);
}

void ApplyClientNetPackVisitor::visitSetSecSkill(SetSecSkill & pack)
{
	const CGHeroInstance *h = cl.gameInfo().getHero(pack.id);
	if(!h)
	{
		logNetwork->error("Cannot find hero with pack.id %d", pack.id.getNum());
		return;
	}
	callInterfaceIfPresent(cl, h->tempOwner, &IGameEventsReceiver::heroSecondarySkillChanged, h, pack.which, pack.val);
}

void ApplyClientNetPackVisitor::visitHeroVisitCastle(HeroVisitCastle & pack)
{
	const CGHeroInstance *h = cl.gameInfo().getHero(pack.hid);

	if(pack.start())
	{
		callInterfaceIfPresent(cl, h->tempOwner, &IGameEventsReceiver::heroVisitsTown, h, gs.getTown(pack.tid));
	}
}

void ApplyClientNetPackVisitor::visitSetMana(SetMana & pack)
{
	const CGHeroInstance *h = cl.gameInfo().getHero(pack.hid);
	callInterfaceIfPresent(cl, h->tempOwner, &IGameEventsReceiver::heroManaPointsChanged, h);

	if(settings["session"]["headless"].Bool())
		return;

	for(auto window : ENGINE->windows().findWindows<BattleWindow>())
		window->heroManaPointsChanged(h);
}

void ApplyClientNetPackVisitor::visitSetMovePoints(SetMovePoints & pack)
{
	const CGHeroInstance *h = cl.gameInfo().getHero(pack.hid);
	callAllInterfaces(cl, &CGameInterface::invalidatePaths);
	callInterfaceIfPresent(cl, h->tempOwner, &IGameEventsReceiver::heroMovePointsChanged, h);
}

void ApplyClientNetPackVisitor::visitSetResearchedSpells(SetResearchedSpells & pack)
{
	for(const auto & win : ENGINE->windows().findWindows<CMageGuildScreen>())
		win->updateSpells(pack.tid);
}

void ApplyClientNetPackVisitor::visitFoWChange(FoWChange & pack)
{
	for(auto &i : cl.playerint)
	{
		if(cl.gameInfo().getPlayerRelations(i.first, pack.player) == PlayerRelations::SAME_PLAYER && pack.waitForDialogs && GAME->interface() == i.second.get())
		{
			GAME->interface()->waitWhileDialog();
		}
		if(cl.gameInfo().getPlayerRelations(i.first, pack.player) != PlayerRelations::ENEMIES)
		{
			if(pack.mode == ETileVisibility::REVEALED)
				i.second->tileRevealed(pack.tiles);
			else
				i.second->tileHidden(pack.tiles);
		}
	}
	callAllInterfaces(cl, &CGameInterface::invalidatePaths);
}

// DMB: a change to an ally's hero reaches the ally's interface only; this screen's player may be watching that hero in a shared trade window
static void refreshTradeWindow(std::initializer_list<PlayerColor> notified, ObjectInstanceID id1, ObjectInstanceID id2 = ObjectInstanceID())
{
	auto * pi = GAME->interface();
	if(pi && !vstd::contains(notified, pi->playerID))
		pi->tradeArmiesChanged(id1, id2);
}

static void dispatchGarrisonChange(CClient & cl, ObjectInstanceID army1, ObjectInstanceID army2)
{
	auto obj1 = cl.gameInfo().tryGetObj(army1);
	if(!obj1)
	{
		logNetwork->error("Cannot find army with pack.id %d", army1.getNum());
		return;
	}

	// army affects movement, e.g. creatures that are not native to the terrain slow the hero down
	callAllInterfaces(cl, &CGameInterface::invalidatePaths);
	callInterfaceIfPresent(cl, obj1->tempOwner, &IGameEventsReceiver::garrisonsChanged, army1, army2);

	if(army2 != ObjectInstanceID() && army2 != army1)
	{
		auto obj2 = cl.gameInfo().tryGetObj(army2);
		if(!obj2)
		{
			logNetwork->error("Cannot find army with pack.id %d", army2.getNum());
			return;
		}

		if(obj1->tempOwner != obj2->tempOwner)
			callInterfaceIfPresent(cl, obj2->tempOwner, &IGameEventsReceiver::garrisonsChanged, army1, army2);
		refreshTradeWindow({obj1->tempOwner, obj2->tempOwner}, army1, army2);
	}
	else
		refreshTradeWindow({obj1->tempOwner}, army1);
}

void ApplyClientNetPackVisitor::visitChangeStackCount(ChangeStackCount & pack)
{
	dispatchGarrisonChange(cl, pack.army, ObjectInstanceID());
}

void ApplyClientNetPackVisitor::visitSetStackType(SetStackType & pack)
{
	dispatchGarrisonChange(cl, pack.army, ObjectInstanceID());
}

void ApplyClientNetPackVisitor::visitEraseStack(EraseStack & pack)
{
	dispatchGarrisonChange(cl, pack.army, ObjectInstanceID());
}

void ApplyClientNetPackVisitor::visitSwapStacks(SwapStacks & pack)
{
	dispatchGarrisonChange(cl, pack.srcArmy, pack.dstArmy);
}

void ApplyClientNetPackVisitor::visitInsertNewStack(InsertNewStack & pack)
{
	dispatchGarrisonChange(cl, pack.army, ObjectInstanceID());
}

void ApplyClientNetPackVisitor::visitRebalanceStacks(RebalanceStacks & pack)
{
	dispatchGarrisonChange(cl, pack.srcArmy, pack.dstArmy);
}

void ApplyClientNetPackVisitor::visitBulkRebalanceStacks(BulkRebalanceStacks & pack)
{
	if(!pack.moves.empty())
	{
		auto destArmy = pack.moves[0].srcArmy == pack.moves[0].dstArmy
			? ObjectInstanceID()
			: pack.moves[0].dstArmy;
		dispatchGarrisonChange(cl, pack.moves[0].srcArmy, destArmy);
	}
}

void ApplyClientNetPackVisitor::visitPutArtifact(PutArtifact & pack)
{
	callInterfaceIfPresent(cl, cl.gameState().getOwner(pack.al.artHolder), &IGameEventsReceiver::artifactPut, pack.al);
	if(pack.askAssemble)
		callInterfaceIfPresent(cl, cl.gameState().getOwner(pack.al.artHolder), &IGameEventsReceiver::askToAssembleArtifact, pack.al);
	refreshTradeWindow({cl.gameState().getOwner(pack.al.artHolder)}, pack.al.artHolder);
}

void ApplyClientNetPackVisitor::visitBulkEraseArtifacts(BulkEraseArtifacts & pack)
{
	for(const auto & slotErase : pack.posPack)
		callInterfaceIfPresent(cl, cl.gameState().getOwner(pack.artHolder), &IGameEventsReceiver::artifactRemoved, ArtifactLocation(pack.artHolder, slotErase));
	refreshTradeWindow({cl.gameState().getOwner(pack.artHolder)}, pack.artHolder);
}

void ApplyClientNetPackVisitor::visitBulkMoveArtifacts(BulkMoveArtifacts & pack)
{
	const auto srcOwner = cl.gameState().getOwner(pack.srcArtHolder);
	const auto dstOwner = cl.gameState().getOwner(pack.dstArtHolder);
	const auto applyMove = [this, &pack, srcOwner, dstOwner](const std::vector<MoveArtifactInfo> & artsPack)
	{
		for(const auto & slotToMove : artsPack)
		{
			const auto srcLoc = ArtifactLocation(pack.srcArtHolder, slotToMove.srcPos);
			const auto dstLoc = ArtifactLocation(pack.dstArtHolder, slotToMove.dstPos);

			callInterfaceIfPresent(cl, pack.interfaceOwner, &IGameEventsReceiver::artifactMoved, srcLoc, dstLoc);
			if(slotToMove.askAssemble)
				callInterfaceIfPresent(cl, pack.interfaceOwner, &IGameEventsReceiver::askToAssembleArtifact, dstLoc);
			if(pack.interfaceOwner != dstOwner)
				callInterfaceIfPresent(cl, dstOwner, &IGameEventsReceiver::artifactMoved, srcLoc, dstLoc);
			// The owner of the source hero may be an ally trading in the same exchange window
			if(srcOwner != pack.interfaceOwner && srcOwner != dstOwner)
				callInterfaceIfPresent(cl, srcOwner, &IGameEventsReceiver::artifactMoved, srcLoc, dstLoc);
		}
	};

	size_t possibleAssemblyNumOfArts = 0;
	const auto calcPossibleAssemblyNumOfArts = [&possibleAssemblyNumOfArts](const auto & slotToMove)
	{
		if(slotToMove.askAssemble)
			possibleAssemblyNumOfArts++;
	};
	std::for_each(pack.artsPack0.cbegin(), pack.artsPack0.cend(), calcPossibleAssemblyNumOfArts);
	std::for_each(pack.artsPack1.cbegin(), pack.artsPack1.cend(), calcPossibleAssemblyNumOfArts);


	// Begin a session of bulk movement of arts. It is not necessary but useful for the client optimization.
	callInterfaceIfPresent(cl, pack.interfaceOwner, &IGameEventsReceiver::bulkArtMovementStart,
		pack.artsPack0.size() + pack.artsPack1.size(), possibleAssemblyNumOfArts);
	if(pack.interfaceOwner != dstOwner)
		callInterfaceIfPresent(cl, dstOwner, &IGameEventsReceiver::bulkArtMovementStart,
			pack.artsPack0.size() + pack.artsPack1.size(), possibleAssemblyNumOfArts);

	applyMove(pack.artsPack0);
	if(!pack.artsPack1.empty())
		applyMove(pack.artsPack1);
	refreshTradeWindow({pack.interfaceOwner, dstOwner, cl.gameState().getOwner(pack.srcArtHolder)}, pack.srcArtHolder, pack.dstArtHolder);
}

void ApplyClientNetPackVisitor::visitAssembledArtifact(AssembledArtifact & pack)
{
	callInterfaceIfPresent(cl, cl.gameState().getOwner(pack.al.artHolder), &IGameEventsReceiver::artifactAssembled, pack.al);
	refreshTradeWindow({cl.gameState().getOwner(pack.al.artHolder)}, pack.al.artHolder);
}

void ApplyClientNetPackVisitor::visitDisassembledArtifact(DisassembledArtifact & pack)
{
	callInterfaceIfPresent(cl, cl.gameState().getOwner(pack.al.artHolder), &IGameEventsReceiver::artifactDisassembled, pack.al);
	refreshTradeWindow({cl.gameState().getOwner(pack.al.artHolder)}, pack.al.artHolder);
}

void ApplyClientNetPackVisitor::visitHeroVisit(HeroVisit & pack)
{
	auto hero = cl.gameInfo().getHero(pack.heroId);
	auto obj = cl.gameInfo().tryGetObj(pack.objId);
	callInterfaceIfPresent(cl, pack.player, &IGameEventsReceiver::heroVisit, hero, obj, pack.starting);
}

void ApplyClientNetPackVisitor::visitNewTurn(NewTurn & pack)
{
	callAllInterfaces(cl, &CGameInterface::invalidatePaths);

	if(pack.newWeekNotification)
	{
		const auto & newWeek = *pack.newWeekNotification;

		std::string str = newWeek.text.toString(&GAME->translator());
		callAllInterfaces(cl, &CGameInterface::showInfoDialog, newWeek.type, str, newWeek.components,(soundBase::soundID)newWeek.soundID);
	}
}

void ApplyClientNetPackVisitor::visitGiveBonus(GiveBonus & pack)
{
	callAllInterfaces(cl, &CGameInterface::invalidatePaths);

	switch(pack.who)
	{
	case GiveBonus::ETarget::OBJECT:
		{
			const CGHeroInstance *h = gs.getHero(pack.id.as<ObjectInstanceID>());
			if(h)
				callInterfaceIfPresent(cl, h->tempOwner, &IGameEventsReceiver::heroBonusChanged, h, pack.bonus, true);
		}
		break;
	case GiveBonus::ETarget::PLAYER:
		{
			callInterfaceIfPresent(cl, pack.id.as<PlayerColor>(), &IGameEventsReceiver::playerBonusChanged, pack.bonus, true);
		}
		break;
	}
}

void ApplyFirstClientNetPackVisitor::visitChangeObjPos(ChangeObjPos & pack)
{
	const CGObjectInstance *obj = gs.getObjInstance(pack.objid);
	GAME->map().onObjectFadeOut(obj, pack.initiator);
	GAME->map().waitForOngoingAnimations();
}

void ApplyClientNetPackVisitor::visitChangeObjPos(ChangeObjPos & pack)
{
	const CGObjectInstance *obj = gs.getObjInstance(pack.objid);
	GAME->map().onObjectFadeIn(obj, pack.initiator);
	GAME->map().waitForOngoingAnimations();
	callAllInterfaces(cl, &CGameInterface::invalidatePaths);
}

void ApplyClientNetPackVisitor::visitPlayerEndsGame(PlayerEndsGame & pack)
{
	// DMB (S077 R8): who won or lost, and on which day, in this PC's play log (the pack reaches every client already)
	PlayRecorder::get().event("result", "\"player\":\"" + pack.player.toString() + "\",\"result\":\""
		+ (pack.victoryLossCheckResult.victory() ? "victory" : "defeat") + "\",\"day\":" + std::to_string(cl.gameInfo().getCalendar().getCurrentDay()));
	callAllInterfaces(cl, &IGameEventsReceiver::gameOver, pack.player, pack.victoryLossCheckResult);

	// DMB (S611, S170): the seat of a player who left is still marked human and is played by an AI on the host's PC. Its defeat was taken for the host's own: the host, who
	// had just won, saw the defeat picture, and everybody else was thrown out of the game
	const bool localHuman = vstd::contains(cl.playerint, pack.player) && cl.gameInfo().getPlayerState(pack.player)->human && !cl.playsForSomebodyWhoLeft(pack.player);
	bool localHumanWinsGame = localHuman && pack.victoryLossCheckResult.victory();
	bool lastHumanEndsGame = GAME->server().howManyPlayerInterfaces() == 1 && localHuman && !settings["session"]["spectate"].Bool();

	// DMB (S170, K November 12th: "I was defeated and so it just ripped Meg out of the game (she wasn't defeated yet)"): stock ends this client's game when its only
	// human is defeated, and when this client is the host, its leaving ends the game for everyone (CVCMIServer::clientDisconnected). The host stays and watches
	// while a human on another PC still plays
	if(lastHumanEndsGame && pack.victoryLossCheckResult.loss() && !pack.silentEnd && cl.hostStaysToWatch(pack.player))
	{
		cl.watchAfterDefeat(pack.player);
		lastHumanEndsGame = false;
	}
	// and once no human on another PC plays (one won or lost, or the game is over), the watching host's game ends as stock ends a defeated player's
	else if(cl.watchingAfterDefeat && !cl.humanPlaysElsewhere())
	{
		cl.watchEndStatistic = std::make_shared<StatisticDataSet>(pack.statistic);
		// the server stays up until its clients have left (CVCMIServer::endGameWhenClientsLeave), and this host leaving would end it: while another PC is
		// still connected (its player reading its own defeat or victory) the watcher waits for it to leave (visitLobbyUpdateState)
		if(GAME->server().otherClientConnected())
		{
			logNetwork->info("DMB (S170): after %s's end no human on another PC plays: the watching host's game ends once the other PCs have left", pack.player.toString());
			return;
		}
		logNetwork->info("DMB (S170): after %s's end no human on another PC plays: the watching host's game ends", pack.player.toString());
		GAME->server().endWatchedGame();
		return; // this client's game is over (the client is gone)
	}

	if(lastHumanEndsGame || localHumanWinsGame || pack.silentEnd)
	{
		DmbRejoin::gameOver();
		assert(adventureInt);
		if(adventureInt)
		{
			ENGINE->windows().popWindows(ENGINE->windows().count());
			adventureInt.reset();
		}

		if(!pack.silentEnd)
			GAME->server().showHighScoresAndEndGameplay(pack.player, pack.victoryLossCheckResult.victory(), pack.statistic);
		else
		{
			GAME->server().endGameplay();
			GAME->mainmenu()->menu->switchToTab("main");
		}
	}

	if(!settings["session"]["testmap"].isNull())
	{
		// In auto testing mode close client once game is over for all players
		bool allPlayersEndedGame = std::none_of(gs.players.begin(), gs.players.end(), [](const auto & player)
		{
			return player.second.status == EPlayerStatus::INGAME;
		});
		if (allPlayersEndedGame)
		{
		logAi->info("All players have ended the game. Ending game.");

		if(settings["session"]["spectate"].Bool() || !ENGINE)
			GAME->onShutdownRequested(settings["session"]["spectate"].Bool()); // if spectator is active ask to close client or not; without a window the network thread ends, and the program with it
		else
			ENGINE->dispatchMainThread([](){ throw GameShutdownException(); }); // the main loop ends it (thrown here, on the network thread, nothing caught it: abort and a crash dump)
		}
	}
}

void ApplyClientNetPackVisitor::visitRemoveBonus(RemoveBonus & pack)
{
	switch(pack.who)
	{
	case GiveBonus::ETarget::OBJECT:
		{
			const CGHeroInstance *h = gs.getHero(pack.whoID.as<ObjectInstanceID>());
			if(h)
				callInterfaceIfPresent(cl, h->tempOwner, &IGameEventsReceiver::heroBonusChanged, h, pack.bonus, false);
		}
		break;
	case GiveBonus::ETarget::PLAYER:
		{
			//const PlayerState *p = gs.getPlayerState(pack.id);
			callInterfaceIfPresent(cl, pack.whoID.as<PlayerColor>(), &IGameEventsReceiver::playerBonusChanged, pack.bonus, false);
		}
		break;
	}
}

void ApplyFirstClientNetPackVisitor::visitRemoveObject(RemoveObject & pack)
{
	const CGObjectInstance *o = cl.gameInfo().tryGetObj(pack.objectID);
	if(!o)
		return;
	const auto * h = dynamic_cast<const CGHeroInstance*>(o);

	GAME->map().onObjectFadeOut(o, pack.initiator);
	if (h && h->inBoat())
	{
		GAME->map().waitForOngoingAnimations();
		GAME->map().onObjectFadeOut(h->getBoat(), pack.initiator);
	}

	//notify interfaces about removal
	for(auto i=cl.playerint.begin(); i!=cl.playerint.end(); i++)
	{
		//below line contains little cheat for AI so it will be aware of deletion of enemy heroes that moved or got re-covered by FoW
		//TODO: loose requirements as next AI related crashes appear, for example another pack.player collects object that got re-covered by FoW, unsure if AI code workarounds this
		const auto * playerState = cl.gameInfo().tryGetPlayerState(i->first);
		if(gs.isVisibleFor(o, i->first) || (playerState && !playerState->human && o->ID == Obj::HERO && o->tempOwner != i->first))
		{
			i->second->objectRemoved(o, pack.initiator);
			if (h && h->inBoat())
				i->second->objectRemoved(h->getBoat(), pack.initiator);
		}
	}

	GAME->map().waitForOngoingAnimations();
}

void ApplyClientNetPackVisitor::visitRemoveObject(RemoveObject & pack)
{
	callAllInterfaces(cl, &CGameInterface::invalidatePaths);

	for(auto i=cl.playerint.begin(); i!=cl.playerint.end(); i++)
		i->second->objectRemovedAfter();
}

void ApplyFirstClientNetPackVisitor::visitTryMoveHero(TryMoveHero & pack)
{
	const CGHeroInstance *h = gs.getHero(pack.id);

	switch (pack.result)
	{
		case TryMoveHero::EMBARK:
			GAME->map().onBeforeHeroEmbark(h, pack.start, pack.end);
			GAME->map().waitForOngoingAnimations(); // required - hero must play fade-out animation on his pre-embark position
			break;
		case TryMoveHero::TELEPORTATION:
			GAME->map().onBeforeHeroTeleported(h, pack.start, pack.end);
			break;
		case TryMoveHero::DISEMBARK:
			GAME->map().onBeforeHeroDisembark(h, pack.start, pack.end);
			break;
	}
}

void ApplyClientNetPackVisitor::visitTryMoveHero(TryMoveHero & pack)
{
	const CGHeroInstance *h = cl.gameInfo().getHero(pack.id);
	callAllInterfaces(cl, &CGameInterface::invalidatePaths);

	switch(pack.result)
	{
		case TryMoveHero::SUCCESS:
			GAME->map().onHeroMoved(h, pack.start, pack.end, pack.layer);
			break;
		case TryMoveHero::EMBARK:
			GAME->map().onAfterHeroEmbark(h, pack.start, pack.end);
			break;
		case TryMoveHero::TELEPORTATION:
			GAME->map().onAfterHeroTeleported(h, pack.start, pack.end);
			break;
		case TryMoveHero::DISEMBARK:
			GAME->map().onAfterHeroDisembark(h, pack.start, pack.end);
			break;
	}

	PlayerColor player = h->tempOwner;

	for(auto &i : cl.playerint)
		if(cl.gameInfo().getPlayerRelations(i.first, player) != PlayerRelations::ENEMIES)
			i.second->tileRevealed(pack.fowRevealed);

	for(auto i=cl.playerint.begin(); i!=cl.playerint.end(); i++)
	{
		if(i->first != PlayerColor::SPECTATOR && gs.checkForStandardLoss(i->first)) // Do not notify vanquished pack.player's interface
			continue;

		if(gs.isVisibleFor(h->convertToVisitablePos(pack.start), i->first)
			|| gs.isVisibleFor(h->convertToVisitablePos(pack.end), i->first))
		{
			// pack.src and pack.dst of enemy hero move may be not visible => 'verbose' should be false
			const bool verbose = cl.gameInfo().getPlayerRelations(i->first, player) != PlayerRelations::ENEMIES;
			i->second->heroMoved(pack, verbose);
		}
	}

	GAME->map().waitForOngoingAnimations();
}

void ApplyClientNetPackVisitor::visitNewStructures(NewStructures & pack)
{
	const CGTownInstance *town = gs.getTown(pack.tid);
	for(const auto & id : pack.bid)
	{
		callInterfaceIfPresent(cl, town->getOwner(), &IGameEventsReceiver::buildChanged, town, id, 1);
	}

	// invalidate section of map view with our object and force an update
	GAME->map().onObjectInstantRemove(town, town->getOwner());
	GAME->map().onObjectInstantAdd(town, town->getOwner());
}

void ApplyClientNetPackVisitor::visitRazeStructures(RazeStructures & pack)
{
	const CGTownInstance * town = gs.getTown(pack.tid);
	for(const auto & id : pack.bid)
	{
		callInterfaceIfPresent(cl, town->getOwner(), &IGameEventsReceiver::buildChanged, town, id, 2);
	}

	// invalidate section of map view with our object and force an update
	GAME->map().onObjectInstantRemove(town, town->getOwner());
	GAME->map().onObjectInstantAdd(town, town->getOwner());
}

void ApplyClientNetPackVisitor::visitSetAvailableCreatures(SetAvailableCreatures & pack)
{
	const CGDwelling * dw = static_cast<const CGDwelling*>(cl.gameInfo().getObj(pack.tid));

	PlayerColor p;
	if(dw->ID == Obj::WAR_MACHINE_FACTORY) //War Machines Factory is not flaggable, it's "owned" by visitor
		p = cl.gameInfo().getObjInstance(cl.gameInfo().getTile(dw->visitablePos())->visitableObjects.back())->getOwner();
	else
		p = dw->tempOwner;

	callInterfaceIfPresent(cl, p, &IGameEventsReceiver::availableCreaturesChanged, dw);
}

void ApplyClientNetPackVisitor::visitChangeSpells(ChangeSpells & pack)
{
	if(!pack.learn || pack.spells.empty())
		return;

	const auto * hero = cl.gameInfo().getHero(pack.hid);
	if(!hero)
		return;

	if (pack.eagleEyeBonus)
		showEagleEyeLearnedSpellsDialog(cl, pack.hid, pack.spells, hero->tempOwner);
}

void ApplyClientNetPackVisitor::visitSetHeroesInTown(SetHeroesInTown & pack)
{
	const CGTownInstance * t = gs.getTown(pack.tid);
	const CGHeroInstance * hGarr  = gs.getHero(pack.garrison);
	const CGHeroInstance * hVisit = gs.getHero(pack.visiting);

	//inform all players that see this object
	for(auto i = cl.playerint.cbegin(); i != cl.playerint.cend(); ++i)
	{
		if(!i->first.isValidPlayer())
			continue;

		if(gs.isVisibleFor(t, i->first) ||
			(hGarr && gs.isVisibleFor(hGarr, i->first)) ||
			(hVisit && gs.isVisibleFor(hVisit, i->first)))
		{
			cl.playerint[i->first]->heroInGarrisonChange(t);
		}
	}
}

void ApplyClientNetPackVisitor::visitHeroRecruited(HeroRecruited & pack)
{
	const auto * h = gs.getMap().getHero(pack.hid);
	if(h->getHeroTypeID() != pack.hid)
	{
		logNetwork->error("Something wrong with hero recruited!");
	}

	if(callInterfaceIfPresent(cl, h->tempOwner, &IGameEventsReceiver::heroCreated, h))
	{
		if(const CGTownInstance *t = gs.getTown(pack.tid))
			callInterfaceIfPresent(cl, h->getOwner(), &IGameEventsReceiver::heroInGarrisonChange, t);
	}
	GAME->map().onObjectInstantAdd(h, h->getOwner());
}

void ApplyClientNetPackVisitor::visitGiveHero(GiveHero & pack)
{
	const CGHeroInstance *h = gs.getHero(pack.id);
	GAME->map().onObjectInstantAdd(h, h->getOwner());
	callInterfaceIfPresent(cl, h->tempOwner, &IGameEventsReceiver::heroCreated, h);
}

void ApplyFirstClientNetPackVisitor::visitGiveHero(GiveHero & pack)
{
}

void ApplyClientNetPackVisitor::visitInfoWindow(InfoWindow & pack)
{
	std::string str = pack.text.toString(&GAME->translator());
	if(pack.journalInfo)
		callInterfaceIfPresent(cl, pack.player, &IGameEventsReceiver::scenarioEventJournalChanged);

	if(!callInterfaceIfPresent(cl, pack.player, &CGameInterface::showInfoDialog, pack.type, str, pack.components,(soundBase::soundID)pack.soundID))
		logNetwork->warn("We received InfoWindow for not our player...");
}

void ApplyFirstClientNetPackVisitor::visitSetObjectProperty(SetObjectProperty & pack)
{
	//inform all players that see this object
	for(auto it = cl.playerint.cbegin(); it != cl.playerint.cend(); ++it)
	{
		if(gs.isVisibleFor(gs.getObjInstance(pack.id), it->first))
			callInterfaceIfPresent(cl, it->first, &IGameEventsReceiver::beforeObjectPropertyChanged, &pack);
	}

	// invalidate section of map view with our object and force an update with new flag color
	if(pack.what == ObjProperty::OWNER)
	{
		auto object = gs.getObjInstance(pack.id);
		GAME->map().onObjectInstantRemove(object, object->getOwner());
	}
}

void ApplyClientNetPackVisitor::visitSetObjectProperty(SetObjectProperty & pack)
{
	//inform all players that see this object
	for(auto it = cl.playerint.cbegin(); it != cl.playerint.cend(); ++it)
	{
		if(gs.isVisibleFor(gs.getObjInstance(pack.id), it->first))
			callInterfaceIfPresent(cl, it->first, &IGameEventsReceiver::objectPropertyChanged, &pack);
	}

	// invalidate section of map view with our object and force an update with new flag color
	if(pack.what == ObjProperty::OWNER)
	{
		auto object = gs.getObjInstance(pack.id);
		GAME->map().onObjectInstantAdd(object, object->getOwner());
	}
}

void ApplyClientNetPackVisitor::visitHeroLevelUp(HeroLevelUp & pack)
{
	const CGHeroInstance * hero = cl.gameInfo().getHero(pack.heroId);
	assert(hero);
	callOnlyThatInterface(cl, pack.player, &CGameInterface::heroGotLevel, hero, pack.primskill, pack.skills, pack.moreLevelsFollow, pack.questionID);
}

void ApplyClientNetPackVisitor::visitCommanderLevelUp(CommanderLevelUp & pack)
{
	const CGHeroInstance * hero = cl.gameInfo().getHero(pack.heroId);
	assert(hero);
	const auto & commander = hero->getCommander();
	assert(commander);
	assert(commander->getArmy()); //is it possible for Commander to exist beyond armed instance?
	callOnlyThatInterface(cl, pack.player, &CGameInterface::commanderGotLevel, commander, pack.skills, pack.moreLevelsFollow, pack.questionID);
}

void ApplyClientNetPackVisitor::visitBlockingDialog(BlockingDialog & pack)
{
	std::string str = pack.text.toString(&GAME->translator());

	if(!callOnlyThatInterface(cl, pack.player, &CGameInterface::showBlockingDialog, str, pack.components, pack.questionID, (soundBase::soundID)pack.soundID, pack.selection(), pack.cancel(), pack.safeToAutoaccept()))
		logNetwork->warn("We received YesNoDialog for not our player...");
}

void ApplyClientNetPackVisitor::visitGarrisonDialog(GarrisonDialog & pack)
{
	const CGHeroInstance *h = cl.gameInfo().getHero(pack.hid);
	const CArmedInstance *obj = static_cast<const CArmedInstance*>(cl.gameInfo().getObj(pack.objid));

	callOnlyThatInterface(cl, h->getOwner(), &CGameInterface::showGarrisonDialog, obj, h, pack.questionID, pack.customTitle);
}

void ApplyClientNetPackVisitor::visitPlayerBack(PlayerBack & pack)
{
	if(!ENGINE)
		return;
	// the window the server showed when this player's connection ended (CGameHandler::handleClientDisconnection) closes: nobody has to click away a notice that is no longer true
	MetaString left;
	left.appendTextID("vcmi.server.errors.playerLeft");
	left.replaceName(pack.player);
	const std::string expected = left.toString(&GAME->translator());
	for(const auto & window : ENGINE->windows().findWindows<CInfoWindow>())
		if(window->text && window->text->label && window->text->label->getText() == expected)
			CInfoWindow::closeAnywhere(window); // another notice or question can lie on it: close() threw then, and the program ended
}

void ApplyClientNetPackVisitor::visitAiTakeOver(AiTakeOver & pack)
{
	// DMB (S072): every client keeps who plays the seat now, so an AI's chat lines follow the AI chat sound setting
	GAME->server().getGameChat().setSeatTakenByAI(pack.player, pack.take && !pack.battleOnly);
	// only the host's client plays the AI seats
	if(!GAME->server().isHost())
		return;
	if(pack.take)
		cl.takeOverByAI(pack.player, pack.battleOnly);
	else
		cl.releaseAI(pack.player);
}

namespace
{
/// DMB (S611, K, November 28th: "The host needs to be prompted"): a human's connection dropped; the host chooses whether the seat waits for them or the computer
/// plays it. Either button closes the window (the host is never held in it); "!waiting" in the chat brings the question back while the seat still waits
class SeatDroppedWindow : public CWindowObject
{
	std::shared_ptr<FilledTexturePlayerColored> background;
	std::shared_ptr<CTextBox> text;
	std::shared_ptr<CButton> waitButton;
	std::shared_ptr<CButton> computerButton;
	std::shared_ptr<CButton> inactiveButton; // S751

	void answer(bool computerPlays, bool inactive = false)
	{
		SeatDroppedAnswer reply;
		reply.player = seat;
		reply.computerPlays = computerPlays;
		reply.inactive = inactive;
		logNetwork->info("S611: the host chose %s for seat %s", inactive ? "Leave It Inactive" : computerPlays ? "Let The Computer Play" : "Wait For Them", seat.toString());
		GAME->server().sendLobbyPack(reply);
		if(GAME->server().client)
			GAME->server().client->seatQuestions.erase(seat);
		close();
	}

public:
	const PlayerColor seat;

	SeatDroppedWindow(PlayerColor seat, const std::string & name, bool inBattle)
		: CWindowObject(BORDERED)
		, seat(seat)
	{
		OBJECT_CONSTRUCTION;
		pos.w = 740;
		pos.h = 256;
		background = std::make_shared<FilledTexturePlayerColored>(Rect(0, 0, pos.w, pos.h));
		const std::string colour = DmbSeatColours::name(seat); // S335
		const std::string who = name.empty() ? colour : name + " (" + colour + ")";
		const std::string message = (inBattle
			? who + " lost the connection in the middle of a battle. The computer finishes that battle for them.\n\nThen wait for them to come back"
			: who + " lost the connection.\n\nWait for them to come back") + ", let the computer play their seat until they do,\nor leave it inactive: nobody plays it, and its turns are passed over.\n"
			"They can come back by themselves, even after their program ended or their PC was off:\nthey are asked when they start it again.\n"
			"To choose again later, type !waiting in the chat or press F7.";
		text = std::make_shared<CTextBox>(message, Rect(20, 20, pos.w - 40, 126), 0, FONT_SMALL, ETextAlignment::CENTER, Colors::WHITE);
		// DMB's own buttons, as AI Settings' and Seat Settings' are (K, S381, S382, S445: the grain on every DMB metal button): the generated plate
		// (AssetGenerator's RanShowButtonSmall, 32 pixels tall) with its words engraved at 14-pixel capitals
		const auto plateButton = [](const Point & at, const std::string & words, const std::function<void()> & onClick)
		{
			auto button = std::make_shared<CButton>(at, AnimationPath::builtin("SPRITES/RanShowButtonSmall340"), CButton::tooltip(), onClick);
			auto lettering = std::make_shared<CEngravedLabel>(0, 0, FONT_BIG, ETextAlignment::CENTER, words);
			lettering->setLetteringCapitals(14);
			button->setOverlay(lettering);
			return button;
		};
		waitButton = plateButton(Point(20, 160), "Wait For Them", [this]() { answer(false); });
		computerButton = plateButton(Point(380, 160), "Let The Computer Play", [this]() { answer(true); });
		inactiveButton = plateButton(Point(200, 204), "Leave It Inactive", [this]() { answer(false, true); });
		center();
	}

	/// the host's own turn can begin while the question is open: it stays, or the seat would wait and nobody be asked (found by the Opus Reviewer, December 25th)
	bool awaitsAnswer() const override
	{
		return true;
	}
};
}

void showSeatDroppedWindow(PlayerColor seat, const std::string & name, bool inBattle)
{
	ENGINE->windows().createAndPushWindow<SeatDroppedWindow>(seat, name, inBattle);
}

void CClient::showSeatQuestions() const
{
	if(ENGINE)
		for(const auto & [seat, question] : seatQuestions)
			ENGINE->windows().createAndPushWindow<SeatDroppedWindow>(seat, question.first, question.second);
}

void ApplyClientNetPackVisitor::visitSeatDropped(SeatDropped & pack)
{
	// only the host is asked
	if(!GAME->server().isHost() || !ENGINE)
		return;
	// a question already open for the seat goes: it is asked again (!waiting), or the player came back, or the computer took the seat
	for(const auto & window : ENGINE->windows().findWindows<SeatDroppedWindow>())
		if(window->seat == pack.player)
			ENGINE->windows().removeWindow(window); // the question about another seat can lie on it: close() threw then, and the host's program ended
	cl.seatQuestions.erase(pack.player);
	if(pack.back)
		cl.seatsWaiting.erase(pack.player);
	else
		cl.seatsWaiting[pack.player] = pack.name;
	for(const auto & page : ENGINE->windows().findWindows<HostControlsWindow>())
		page->refresh();
	if(pack.back)
		return;
	cl.seatQuestions[pack.player] = {pack.name, pack.inBattle};
	logNetwork->info("S611: the host is asked about seat %s ('%s')", pack.player.toString(), pack.name);
	showSeatDroppedWindow(pack.player, pack.name, pack.inBattle);
}

void ApplyClientNetPackVisitor::visitObserverState(ObserverState & pack)
{
	// S704: what every observer shares; the observer bars follow it (ObserverBar::tick), and the host's writes OmniAI's PAUSE and STEP files from it
	logNetwork->info("S704: the observers' game is %s, %d step(s) asked, speed %d ms a tile", pack.paused ? "paused" : "running", pack.stepsTotal, pack.speed);
	DmbObserverPause::seenPaused = pack.paused;
	DmbObserverPause::seenStepsTotal = pack.stepsTotal;
	DmbObserverPause::seenSpeedMs = pack.speed;
	DmbObserverPause::seenHumanSeated = pack.humanSeated;
}

void ApplyClientNetPackVisitor::visitJoinRequestNotice(JoinRequestNotice & pack)
{
	// only the host is asked
	if(!GAME->server().isHost() || !ENGINE)
		return;
	const uint32_t id = pack.requestId;
	const auto answer = [id](bool accept)
	{
		JoinRequestAnswer reply;
		reply.requestId = id;
		reply.accept = accept;
		GAME->server().sendLobbyPack(reply);
	};
	CInfoWindow::showLastingQuestion(pack.name + " wants to join the game. Let in?", [answer]() { answer(true); }, [answer]() { answer(false); });
}

void ApplyClientNetPackVisitor::visitJoinAdmitted(JoinAdmitted & pack)
{
	if(!GAME->server().isHost() || !ENGINE)
		return;
	// the host picks one of the seats its AI plays, or one nobody plays (S751), as in Host Controls; closing the list leaves the newcomer watching
	auto seats = cl.aiSeats();
	for(const auto & [seat, info] : cl.gameInfo().getStartInfo()->playerInfos)
	{
		const auto * state = cl.gameInfo().tryGetPlayerState(seat);
		if(info.inactive && state && state->status == EPlayerStatus::INGAME && !vstd::contains(seats, seat))
			seats.push_back(seat);
	}
	std::sort(seats.begin(), seats.end());
	if(seats.empty())
		return;
	std::vector<std::string> names;
	for(const auto & seat : seats)
		names.push_back(DmbSeatColours::name(seat)); // S335
	const int32_t spectator = pack.spectator;
	ENGINE->windows().createAndPushWindow<CObjectListWindow>(names, nullptr, pack.name + " is watching", "Choose the seat to give " + pack.name,
		[seats, spectator](int index)
		{
			if(index < 0 || index >= static_cast<int>(seats.size()))
				return;
			AssignSeat assign;
			assign.spectator = spectator;
			assign.seat = seats[index];
			GAME->server().sendLobbyPack(assign);
		});
}

void ApplyClientNetPackVisitor::visitSeatOffer(SeatOffer & pack)
{
	const auto answer = [seat = pack.seat](bool accept)
	{
		SeatOfferAnswer reply;
		reply.accept = accept;
		reply.seat = seat;
		GAME->server().sendLobbyPack(reply);
	};
	if(!ENGINE)
	{
		answer(true); // no screen to ask on
		return;
	}
	MetaString text;
	text.appendTextID("vcmi.dmb.seatOffer.ask");
	text.replaceRawString(DmbSeatColours::name(pack.seat));
	CInfoWindow::showLastingQuestion(text.toString(&GAME->translator()), [answer]() { answer(true); }, [answer]() { answer(false); });
}

void ApplyClientNetPackVisitor::visitSeatPlayerChanged(SeatPlayerChanged & pack)
{
	// S009: the seat is this client's own from now on and the game is on its way again: its map is shown at once (CServerHandler::startGameplay). Set here
	// and not with the answer, which the server can still turn down
	const auto & server = GAME->server();
	for(const auto & id : pack.settings.connectedPlayerIDs)
	{
		const auto person = server.playerNames.find(id);
		if(person != server.playerNames.end() && server.logicConnection && person->second.connection == server.logicConnection->connectionID)
			DmbRejoin::returning() = true;
	}
	// S751: the host's page names who plays the seat from now on (it is told after the lobby's state, which draws the page too)
	if(ENGINE)
		for(const auto & page : ENGINE->windows().findWindows<HostControlsWindow>())
			page->refresh();
}

void ApplyClientNetPackVisitor::visitRejoinSecret(RejoinSecret & pack)
{
	DmbRejoin::secret() = pack.secret;
	DmbRejoin::givenBy() = {GAME->server().getCurrentHostname(), GAME->server().getCurrentPort()};
	if(GAME->server().isDirectGuest())
		DmbRejoin::keepSeat(GAME->server().getCurrentHostname(), GAME->server().getCurrentPort());
}

void ApplyClientNetPackVisitor::visitExchangeDialog(ExchangeDialog & pack)
{
	callInterfaceIfPresent(cl, pack.player, &IGameEventsReceiver::heroExchangeStarted, pack.hero1, pack.hero2, pack.questionID);
}

void ApplyClientNetPackVisitor::visitTeleportDialog(TeleportDialog & pack)
{
	const CGHeroInstance *h = cl.gameInfo().getHero(pack.hero);
	callOnlyThatInterface(cl, h->getOwner(), &CGameInterface::showTeleportDialog, h, pack.channel, pack.exits, pack.impassable, pack.questionID);
}

void ApplyClientNetPackVisitor::visitMapObjectSelectDialog(MapObjectSelectDialog & pack)
{
	callOnlyThatInterface(cl, pack.player, &CGameInterface::showMapObjectSelectDialog, pack.questionID, pack.icon, pack.title, pack.description, pack.objects);
}

void ApplyFirstClientNetPackVisitor::visitBattleStart(BattleStart & pack)
{
	// Cannot use the usual code because curB is not set yet
	callOnlyThatBattleInterface(cl, pack.info->getSide(BattleSide::ATTACKER).color, &IBattlePacksReceiver::battleStartBefore, pack.battleID, pack.info->getSideArmy(BattleSide::ATTACKER), pack.info->getSideArmy(BattleSide::DEFENDER),
		pack.info->tile, pack.info->getSideHero(BattleSide::ATTACKER), pack.info->getSideHero(BattleSide::DEFENDER));
	callOnlyThatBattleInterface(cl, pack.info->getSide(BattleSide::DEFENDER).color, &IBattlePacksReceiver::battleStartBefore, pack.battleID, pack.info->getSideArmy(BattleSide::ATTACKER), pack.info->getSideArmy(BattleSide::DEFENDER),
		pack.info->tile, pack.info->getSideHero(BattleSide::ATTACKER), pack.info->getSideHero(BattleSide::DEFENDER));
	callOnlyThatBattleInterface(cl, PlayerColor::SPECTATOR, &IBattlePacksReceiver::battleStartBefore, pack.battleID, pack.info->getSideArmy(BattleSide::ATTACKER), pack.info->getSideArmy(BattleSide::DEFENDER),
		pack.info->tile, pack.info->getSideHero(BattleSide::ATTACKER), pack.info->getSideHero(BattleSide::DEFENDER));
}

void ApplyClientNetPackVisitor::visitBattleStart(BattleStart & pack)
{
	cl.battleStarted(pack.battleID);
}

void ApplyFirstClientNetPackVisitor::visitBattleNextRound(BattleNextRound & pack)
{
	callBattleInterfaceIfPresentForBothSides(cl, pack.battleID, &IBattlePacksReceiver::battleNewRoundFirst, pack.battleID);
}

void ApplyClientNetPackVisitor::visitBattleNextRound(BattleNextRound & pack)
{
	callBattleInterfaceIfPresentForBothSides(cl, pack.battleID, &IBattlePacksReceiver::battleNewRound, pack.battleID);
}

void ApplyClientNetPackVisitor::visitBattleTacticsEnded(BattleTacticsEnded & pack)
{
	callBattleInterfaceIfPresentForBothSides(cl, pack.battleID, &IBattlePacksReceiver::battleTacticsEnded, pack.battleID);
}

void ApplyClientNetPackVisitor::visitBattleSetActiveStack(BattleSetActiveStack & pack)
{
	if(pack.reason == BattleUnitTurnReason::AUTOMATIC_ACTION)
		return;

	const auto * battle = gs.getBattle(pack.battleID);
	const CStack * activated = battle->battleGetStackByID(pack.stack);

	cl.startPlayerBattleAction(pack.battleID, battle->battleGetOwner(activated));
}

void ApplyClientNetPackVisitor::visitBattleLogMessage(BattleLogMessage & pack)
{
	callBattleInterfaceIfPresentForBothSides(cl, pack.battleID, &IBattlePacksReceiver::battleLogMessage, pack.battleID, pack.lines);
}

void ApplyClientNetPackVisitor::visitBattleAnimationPlayed(BattleAnimationPlayed & pack)
{
	callBattleInterfaceIfPresentForBothSides(cl, pack.battleID, &IBattlePacksReceiver::battleAnimationPlayed, pack.battleID, pack);
}

void ApplyClientNetPackVisitor::visitBattleTriggerEffect(BattleTriggerEffect & pack)
{
	callBattleInterfaceIfPresentForBothSides(cl, pack.battleID, &IBattlePacksReceiver::battleTriggerEffect, pack.battleID, pack);
}

void ApplyFirstClientNetPackVisitor::visitBattleUpdateGateState(BattleUpdateGateState & pack)
{
	callBattleInterfaceIfPresentForBothSides(cl, pack.battleID, &IBattlePacksReceiver::battleGateStateChanged, pack.battleID, pack.state);
}

void ApplyFirstClientNetPackVisitor::visitBattleResult(BattleResult & pack)
{
	callBattleInterfaceIfPresentForBothSides(cl, pack.battleID, &IBattlePacksReceiver::battleEnd, pack.battleID, &pack, pack.questionID);
	cl.battleFinished(pack.battleID);
}

void ApplyFirstClientNetPackVisitor::visitBattleStackMoved(BattleStackMoved & pack)
{
	const CStack * movedStack = gs.getBattle(pack.battleID)->battleGetStackByID(pack.stack);
	callBattleInterfaceIfPresentForBothSides(cl, pack.battleID, &IBattlePacksReceiver::battleStackMoved, pack.battleID, movedStack, pack.tilesToMove, pack.distance, pack.teleporting);
}

void ApplyFirstClientNetPackVisitor::visitBattleAttack(BattleAttack & pack)
{
	callBattleInterfaceIfPresentForBothSides(cl, pack.battleID, &IBattlePacksReceiver::battleAttack, pack.battleID, &pack);

	// battleStacksAttacked should be executed before BattleAttack.applyGs() to play animation before damaging unit
	// so this has to be here instead of ApplyClientNetPackVisitor::visitBattleAttack()
	callBattleInterfaceIfPresentForBothSides(cl, pack.battleID, &IBattlePacksReceiver::battleStacksAttacked, pack.battleID, pack.bsa, pack.shot());
}

void ApplyClientNetPackVisitor::visitBattleAttack(BattleAttack & pack)
{
}

void ApplyFirstClientNetPackVisitor::visitStartAction(StartAction & pack)
{
	cl.currentBattleAction = std::make_unique<BattleAction>(pack.ba);
	callBattleInterfaceIfPresentForBothSides(cl, pack.battleID, &IBattlePacksReceiver::actionStarted, pack.battleID, pack.ba);
}

void ApplyClientNetPackVisitor::visitBattleSpellCast(BattleSpellCast & pack)
{
	callBattleInterfaceIfPresentForBothSides(cl, pack.battleID, &IBattlePacksReceiver::battleSpellCast, pack.battleID, &pack);
}

void ApplyClientNetPackVisitor::visitSetStackEffect(SetStackEffect & pack)
{
	//informing about effects
	callBattleInterfaceIfPresentForBothSides(cl, pack.battleID, &IBattlePacksReceiver::battleStacksEffectsSet, pack.battleID, pack);
}

void ApplyFirstClientNetPackVisitor::visitStacksInjured(StacksInjured & pack)
{
	callBattleInterfaceIfPresentForBothSides(cl, pack.battleID, &IBattlePacksReceiver::battleStacksAttacked, pack.battleID, pack.stacks, false);
}

void ApplyClientNetPackVisitor::visitBattleResultsApplied(BattleResultsApplied & pack)
{
	showEagleEyeLearnedSpellsDialog(cl, pack.learnedSpells.hid, pack.learnedSpells.spells, pack.victor);

	if(!pack.movingArtifacts.empty())
	{
		const auto * artSet = cl.gameState().getArtSet(ArtifactLocation(pack.movingArtifacts.front().dstArtHolder));
		assert(artSet);
		std::vector<Component> artComponents;
		for(const auto & artPack : pack.movingArtifacts)
		{
			auto packComponents = UIHelper::getArtifactsComponents(*artSet, artPack.artsPack0);
			artComponents.insert(artComponents.end(), std::make_move_iterator(packComponents.begin()), std::make_move_iterator(packComponents.end()));
		}
		callInterfaceIfPresent(cl, pack.victor, &CGameInterface::showInfoDialog, EInfoWindowMode::MODAL, UIHelper::getArtifactsInfoWindowText(artComponents.size()),
			artComponents, soundBase::soundID(0));
	}

	for(auto & artPack : pack.movingArtifacts)
		visitBulkMoveArtifacts(artPack);

	if(pack.raisedStack.getCreature())
		callInterfaceIfPresent(cl, pack.victor, &CGameInterface::showInfoDialog, EInfoWindowMode::AUTO,
			UIHelper::getNecromancyInfoWindowText(pack.raisedStack), std::vector<Component>{Component(ComponentType::CREATURE, pack.raisedStack.getId(),
			pack.raisedStack.getCount())}, UIHelper::getNecromancyInfoWindowSound());

	callInterfaceIfPresent(cl, pack.victor, &IGameEventsReceiver::battleResultsApplied);
	callInterfaceIfPresent(cl, pack.loser, &IGameEventsReceiver::battleResultsApplied);
	callInterfaceIfPresent(cl, PlayerColor::SPECTATOR, &IGameEventsReceiver::battleResultsApplied);
}

void ApplyClientNetPackVisitor::visitBattleEnded(BattleEnded & pack)
{
	callInterfaceIfPresent(cl, pack.victor, &IGameEventsReceiver::battleEnded);
	callInterfaceIfPresent(cl, pack.loser, &IGameEventsReceiver::battleEnded);
	callInterfaceIfPresent(cl, PlayerColor::SPECTATOR, &IGameEventsReceiver::battleEnded);
}

void ApplyClientNetPackVisitor::visitBattleUnitsChanged(BattleUnitsChanged & pack)
{
	callBattleInterfaceIfPresentForBothSides(cl, pack.battleID, &IBattlePacksReceiver::battleUnitsChanged, pack.battleID, pack.changedStacks);
}

void ApplyClientNetPackVisitor::visitBattleObstaclesChanged(BattleObstaclesChanged & pack)
{
	//inform interfaces about the changed obstacle
	callBattleInterfaceIfPresentForBothSides(cl, pack.battleID, &IBattlePacksReceiver::battleObstaclesChanged, pack.battleID, pack.change);
}

void ApplyClientNetPackVisitor::visitCatapultAttack(CatapultAttack & pack)
{
	//inform interfaces about catapult attack
	callBattleInterfaceIfPresentForBothSides(cl, pack.battleID, &IBattlePacksReceiver::battleCatapultAttacked, pack.battleID, pack);
}

void ApplyClientNetPackVisitor::visitEndAction(EndAction & pack)
{
	callBattleInterfaceIfPresentForBothSides(cl, pack.battleID, &IBattlePacksReceiver::actionFinished, pack.battleID, *cl.currentBattleAction);
	cl.currentBattleAction.reset();
}

void ApplyClientNetPackVisitor::visitPackageApplied(PackageApplied & pack)
{
	callInterfaceIfPresent(cl, pack.player, &IGameEventsReceiver::requestRealized, &pack);
	cl.requestAnswered(pack.requestID); // S236: the request's seat is no longer needed
	if(!cl.waitingRequest.tryRemovingElement(pack.requestID))
		logNetwork->warn("Surprising server message! PackageApplied for unknown requestID!");
}

void ApplyClientNetPackVisitor::visitQuestionResolved(QuestionResolved & pack)
{
	callAllInterfaces(cl, &IGameEventsReceiver::questionResolved, pack.questionID);
}

void ApplyClientNetPackVisitor::visitSystemMessage(SystemMessage & pack)
{
	// usually used to receive error messages from server
	logNetwork->error("System message: %s", pack.text.toString(&GAME->translator()));

	GAME->server().getGameChat().onNewSystemMessageReceived(pack.text.toString(&GAME->translator()));
}

void ApplyClientNetPackVisitor::visitPlayerBlocked(PlayerBlocked & pack)
{
	callInterfaceIfPresent(cl, pack.player, &IGameEventsReceiver::playerBlocked, pack.reason, pack.startOrEnd == PlayerBlocked::BLOCKADE_STARTED);
}

void ApplyClientNetPackVisitor::visitPlayerStartsTurn(PlayerStartsTurn & pack)
{
	logNetwork->debug("Server gives turn to %s", pack.player.toString());

	// DMB (S077 R2, R3): an AI seat this client runs gets the human's start-of-turn snapshot; another PC's human never does
	if(vstd::contains(cl.playerint, pack.player) && !cl.playerint.at(pack.player)->human)
		PlayRecorder::get().snapshot(pack.player, "start of turn (AI)");

	callAllInterfaces(cl, &IGameEventsReceiver::playerStartsTurn, pack.player);
	if(cl.fightsOnly(pack.player))
		logNetwork->info("S611: seat %s waits for its player: the stand-in fights its battle and is not given the turn", pack.player.toString());
	else
		callOnlyThatInterface(cl, pack.player, &CGameInterface::yourTurn, pack.questionID);
}

void ApplyClientNetPackVisitor::visitPlayerEndsTurn(PlayerEndsTurn & pack)
{
	logNetwork->debug("Server ends turn of %s", pack.player.toString());

	callAllInterfaces(cl, &IGameEventsReceiver::playerEndsTurn, pack.player);

	if(!settings["session"]["aiSolo"].Bool() || !GAME->interface() || GAME->interface()->playerID != pack.player)
		return;

	// the AI has finished the turn it was asked to stop after
	if(settings["session"]["aiSoloStopRequested"].Bool())
	{
		Settings session = settings.write["session"];
		session["aiSoloStopRequested"].Bool() = false;

		requestAiSoloToggle(EAiSoloMode::NONE);
		return;
	}

	// gosolo without a mode asks after every turn whether the AI shall keep playing
	if(settings["session"]["aiSoloAskEachTurn"].Bool())
	{
		GAME->interface()->showYesNoDialog(
			LIBRARY->generaltexth->translate("vcmi.adventureMap.confirmAiSoloContinue"),
			nullptr,
			requestAiSoloStop,
			{},
			aiSoloPromptTimeoutMs);
	}
}

void ApplyClientNetPackVisitor::visitTurnTimeUpdate(TurnTimeUpdate & pack)
{
	logNetwork->debug("Server sets turn timer {turn: %d, base: %d, battle: %d, creature: %d} for %s", pack.turnTimer.turnTimer, pack.turnTimer.baseTimer, pack.turnTimer.battleTimer, pack.turnTimer.unitTimer, pack.player.toString());
}

void ApplyClientNetPackVisitor::visitPlayerMessageClient(PlayerMessageClient & pack)
{
	logNetwork->debug("pack.player %s sends a message: %s", pack.player.toString(), pack.text);

	GAME->server().getGameChat().onNewGameMessageReceived(pack.player, pack.text, pack.channel);
}

void ApplyClientNetPackVisitor::visitAdvmapSpellCast(AdvmapSpellCast & pack)
{
	callAllInterfaces(cl, &CGameInterface::invalidatePaths);

	auto caster = cl.gameInfo().getHero(pack.casterID);
	if(caster)
		//consider notifying other interfaces that see hero?
		callInterfaceIfPresent(cl, caster->getOwner(), &IGameEventsReceiver::advmapSpellCast, caster, pack.spellID);
	else
		logNetwork->error("Invalid hero instance");
}

void ApplyClientNetPackVisitor::visitShowWorldViewEx(ShowWorldViewEx & pack)
{
	callOnlyThatInterface(cl, pack.player, &CGameInterface::showWorldViewEx, pack.objectPositions, pack.showTerrain);
}

void ApplyClientNetPackVisitor::visitOpenWindow(OpenWindow & pack)
{
	switch(pack.window)
	{
	case EOpenWindowMode::RECRUITMENT_FIRST:
	case EOpenWindowMode::RECRUITMENT_ALL:
		{
			const CGDwelling *dw = dynamic_cast<const CGDwelling*>(cl.gameInfo().getObj(ObjectInstanceID(pack.object)));
			const CArmedInstance *dst = dynamic_cast<const CArmedInstance*>(cl.gameInfo().getObj(ObjectInstanceID(pack.visitor)));
			callInterfaceIfPresent(cl, dst->tempOwner, &IGameEventsReceiver::showRecruitmentDialog, dw, dst, pack.window == EOpenWindowMode::RECRUITMENT_FIRST ? 0 : -1, pack.questionID);
		}
		break;
	case EOpenWindowMode::SHIPYARD_WINDOW:
		{
			assert(pack.questionID == QuestionID::NONE);
			const auto * sy = dynamic_cast<const IShipyard *>(cl.gameInfo().getObj(ObjectInstanceID(pack.object)));
			callInterfaceIfPresent(cl, sy->getObject()->getOwner(), &IGameEventsReceiver::showShipyardDialog, sy);
		}
		break;
	case EOpenWindowMode::THIEVES_GUILD:
		{
			assert(pack.questionID == QuestionID::NONE);
			//displays Thieves' Guild window (when hero enters Den of Thieves)
			const CGObjectInstance *obj = cl.gameInfo().getObj(ObjectInstanceID(pack.object));
			const CGHeroInstance *hero = cl.gameInfo().getHero(ObjectInstanceID(pack.visitor));
			callInterfaceIfPresent(cl, hero->getOwner(), &IGameEventsReceiver::showThievesGuildWindow, obj);
		}
		break;
	case EOpenWindowMode::UNIVERSITY_WINDOW:
		{
			//displays University window (when hero enters University on adventure map)
			const auto * market = cl.gameState().getMarket(ObjectInstanceID(pack.object));
			const CGHeroInstance *hero = cl.gameInfo().getHero(ObjectInstanceID(pack.visitor));
			callInterfaceIfPresent(cl, hero->tempOwner, &IGameEventsReceiver::showUniversityWindow, market, hero, pack.questionID);
		}
		break;
	case EOpenWindowMode::MARKET_WINDOW:
		{
			//displays Thieves' Guild window (when hero enters Den of Thieves)
			const CGObjectInstance *obj = cl.gameInfo().getObj(ObjectInstanceID(pack.object));
			const CGHeroInstance *hero = cl.gameInfo().getHero(ObjectInstanceID(pack.visitor));
			const auto market = cl.gameState().getMarket(pack.object);
			const auto * tile = cl.gameInfo().getTile(obj->visitablePos());
			const auto * topObject = cl.gameInfo().getObjInstance(tile->visitableObjects.back());
			callInterfaceIfPresent(cl, topObject->getOwner(), &IGameEventsReceiver::showMarketWindow, market, hero, pack.questionID);
		}
		break;
	case EOpenWindowMode::HILL_FORT_WINDOW:
		{
			assert(pack.questionID == QuestionID::NONE);
			//displays Hill fort window
			const CGObjectInstance *obj = cl.gameInfo().getObj(ObjectInstanceID(pack.object));
			const CGHeroInstance *hero = cl.gameInfo().getHero(ObjectInstanceID(pack.visitor));
			const auto * tile = cl.gameInfo().getTile(obj->visitablePos());
			const auto * topObject = cl.gameInfo().getObjInstance(tile->visitableObjects.back());
			callInterfaceIfPresent(cl, topObject->getOwner(), &IGameEventsReceiver::showHillFortWindow, obj, hero);
		}
		break;
	case EOpenWindowMode::PUZZLE_MAP:
		{
			assert(pack.questionID == QuestionID::NONE);
			const CGHeroInstance *hero = cl.gameInfo().getHero(ObjectInstanceID(pack.visitor));
			callInterfaceIfPresent(cl, hero->getOwner(), &IGameEventsReceiver::showPuzzleMap);
		}
		break;
	case EOpenWindowMode::TAVERN_WINDOW:
		{
			const CGObjectInstance *obj1 = cl.gameInfo().getObj(ObjectInstanceID(pack.object));
			const CGHeroInstance * hero = cl.gameInfo().getHero(ObjectInstanceID(pack.visitor));
			callInterfaceIfPresent(cl, hero->tempOwner, &IGameEventsReceiver::showTavernWindow, obj1, hero, pack.questionID);
		}
		break;
	}
}

void ApplyClientNetPackVisitor::visitCenterView(CenterView & pack)
{
	callInterfaceIfPresent(cl, pack.player, &IGameEventsReceiver::centerView, pack.pos, pack.focusTime);
}

void ApplyClientNetPackVisitor::visitNewObject(NewObject & pack)
{
	callAllInterfaces(cl, &CGameInterface::invalidatePaths);

	const CGObjectInstance * obj = pack.newObject.get();
	GAME->map().onObjectFadeIn(obj, pack.initiator);

	for(auto i=cl.playerint.begin(); i!=cl.playerint.end(); i++)
	{
		if(gs.isVisibleFor(obj, i->first))
			i->second->newObject(obj);
	}

	GAME->map().waitForOngoingAnimations();
}

void ApplyClientNetPackVisitor::visitSetAvailableArtifacts(SetAvailableArtifacts & pack)
{
	if(!pack.id.hasValue()) //artifact merchants globally
	{
		callAllInterfaces(cl, &IGameEventsReceiver::availableArtifactsChanged, nullptr);
	}
	else
	{
		const CGBlackMarket *bm = dynamic_cast<const CGBlackMarket *>(cl.gameInfo().getObj(ObjectInstanceID(pack.id)));
		assert(bm);
		const auto * tile = cl.gameInfo().getTile(bm->visitablePos());
		// Objects without a visitable tile (e.g. some objects from mods) are never added to this list.
		// Such a market cannot be visited by anyone, so there is no player to notify.
		if(!tile || tile->visitableObjects.empty())
			return;

		const auto * topObject = cl.gameInfo().getObjInstance(tile->visitableObjects.back());

		callInterfaceIfPresent(cl, topObject->getOwner(), &IGameEventsReceiver::availableArtifactsChanged, bm);
	}
}

void ApplyClientNetPackVisitor::visitEntitiesChanged(EntitiesChanged & pack)
{
	callAllInterfaces(cl, &CGameInterface::invalidatePaths);
}

void ApplyClientNetPackVisitor::visitPlayerCheated(PlayerCheated & pack)
{
	if(pack.colorScheme != ColorScheme::KEEP && vstd::contains(cl.playerint, pack.player))
		cl.playerint[pack.player]->setColorScheme(pack.colorScheme);

	// the cheat reaches every client, only the one playing that color hands its turn over
	if(pack.aiSolo != EAiSoloMode::NONE && GAME->interface() && GAME->interface()->playerID == pack.player)
	{
		if(settings["session"]["aiSolo"].Bool())
			requestAiSoloStop();
		else
			requestAiSoloToggle(pack.aiSolo, pack.localOnlyCheat); // only a counted cheat may reveal the enemies
	}
}

void ApplyClientNetPackVisitor::visitChangeTownName(ChangeTownName & pack)
{
	if(!adventureInt)
		return;

	const CGTownInstance *town = gs.getTown(pack.tid);
	if(town)
	{
		adventureInt->onTownChanged(town);
		ENGINE->windows().totalRedraw();
	}
}

void ApplyClientNetPackVisitor::visitResponseStatistic(ResponseStatistic & pack)
{
	callInterfaceIfPresent(cl, pack.player, &IGameEventsReceiver::responseStatistic, pack.statistic);
}
