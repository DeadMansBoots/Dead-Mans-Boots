/*
 * MapQueries.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "CQuery.h"
#include "../../lib/networkPacks/PacksForClient.h"

VCMI_LIB_NAMESPACE_BEGIN
class CGHeroInstance;
class CGObjectInstance;
class IObjectInterface;
class CArmedInstance;
VCMI_LIB_NAMESPACE_END

//Created when player starts turn or when player puts game on [ause
//Removed when player accepts a turn or continur play
class TimerPauseQuery : public CQuery
{
public:	
	TimerPauseQuery(CGameHandler * owner, PlayerColor player);
	
	bool blocksPack(const CPackForServer *pack) const override;
	void onExposure(QueryPtr topQuery) override;
	void onAdding(PlayerColor color) override;
	void onRemoval(PlayerColor color) override;
	bool endsByPlayerAnswer() const override;
	void onInterfaceLost(PlayerColor color) override;

	/// the player's interface has been given the turn with the id of this query, or is given it as soon as it exists
	void setTurnGiven();
private:
	bool turnGiven = true;
};

//Created when hero attempts move and something happens
//(not necessarily position change, could be just an object interaction).
class CHeroMovementQuery : public CQuery
{
public:
	TryMoveHero tmh;
	bool visitDestAfterVictory; //if hero moved to guarded tile and it should be visited once guard is defeated
	const CGHeroInstance *hero;

	void onExposure(QueryPtr topQuery) override;

	CHeroMovementQuery(CGameHandler * owner, const TryMoveHero & Tmh, const CGHeroInstance * Hero, bool VisitDestAfterVictory = false);
	void onAdding(PlayerColor color) override;
	void onRemoval(PlayerColor color) override;
};

class CGarrisonDialogQuery : public CDialogQuery //used also for hero exchange dialogs
{
public:
	std::array<const CArmedInstance *,2> exchangingArmies;
	/// DMB: the second player of an allied trade, who has the window open too (an invalid colour when only one player has it)
	PlayerColor sharedWith = PlayerColor::CANNOT_DETERMINE;
	/// copy of the pack, with the id of this query: the trade of two heroes, or else the garrison
	std::optional<ExchangeDialog> trade;
	std::optional<GarrisonDialog> garrison;

	CGarrisonDialogQuery(CGameHandler * owner, const CArmedInstance *up, const CArmedInstance *down);
	void notifyObjectAboutRemoval(const CGObjectInstance * visitedObject, const CGHeroInstance * visitingHero) const override;
	bool blocksPack(const CPackForServer *pack) const override;
	void onRemoval(PlayerColor color) override;
protected:
	void askAgain(PlayerColor color) override;
};

//yes/no and component selection dialogs
class CBlockingDialogQuery : public CDialogQuery
{
public:
	const IObjectInterface * caller;
	BlockingDialog bd; //copy of the pack, with the id of this query

	CBlockingDialogQuery(CGameHandler * owner, const IObjectInterface * caller, const BlockingDialog &bd);

	void notifyObjectAboutRemoval(const CGObjectInstance * visitedObject, const CGHeroInstance * visitingHero) const override;
protected:
	void askAgain(PlayerColor color) override;
};

class OpenWindowQuery : public CDialogQuery
{
	OpenWindow window; //copy of the pack, with the id of this query
public:
	OpenWindowQuery(CGameHandler * owner, const CGHeroInstance *hero, const OpenWindow & window);

	bool blocksPack(const CPackForServer *pack) const override;
protected:
	void askAgain(PlayerColor color) override;
};

class CTeleportDialogQuery : public CDialogQuery
{
public:
	TeleportDialog td; //copy of the pack, with the id of this query

	CTeleportDialogQuery(CGameHandler * owner, const TeleportDialog &td);

	void notifyObjectAboutRemoval(const CGObjectInstance * visitedObject, const CGHeroInstance * visitingHero) const override;
protected:
	void askAgain(PlayerColor color) override;
};

/// The choice after a level gained by a hero or a commander. The pack that asks for it also raises the level, in the game state of everybody:
/// that happens once, and an interface that is asked again gets the question alone.
class CLevelUpDialogQuery : public CDialogQuery
{
public:
	CLevelUpDialogQuery(CGameHandler * owner, const CGHeroInstance * hero);

	void onAdded(PlayerColor color) override;
	void onExposure(QueryPtr topQuery) override;
	void onInterfaceReady(PlayerColor color) override;
	void onRemoval(PlayerColor color) final;
	void notifyObjectAboutRemoval(const CGObjectInstance * visitedObject, const CGHeroInstance * visitingHero) const override;

	const CGHeroInstance * hero;
protected:
	/// whether the level can be raised, and the player asked, already
	virtual bool canBeRaised(PlayerColor color) const = 0;
	/// raises the level for everybody; asks the player if its interface is there to answer
	virtual void raiseLevel(bool ask) = 0;
	virtual void applyChoice(ui32 choice) = 0;
private:
	bool levelRaised = false;

	void raiseOrAsk(PlayerColor color);
};

class CHeroLevelUpDialogQuery : public CLevelUpDialogQuery
{
public:
	CHeroLevelUpDialogQuery(CGameHandler * owner, const HeroLevelUp &Hlu, const CGHeroInstance * Hero);

	HeroLevelUp hlu;
protected:
	bool canBeRaised(PlayerColor color) const override;
	void raiseLevel(bool ask) override;
	void applyChoice(ui32 choice) override;
	void askAgain(PlayerColor color) override;
};

class CCommanderLevelUpDialogQuery : public CLevelUpDialogQuery
{
public:
	CCommanderLevelUpDialogQuery(CGameHandler * owner, const CommanderLevelUp &Clu, const CGHeroInstance * Hero);

	CommanderLevelUp clu;
protected:
	bool canBeRaised(PlayerColor color) const override;
	void raiseLevel(bool ask) override;
	void applyChoice(ui32 choice) override;
	void askAgain(PlayerColor color) override;
};
