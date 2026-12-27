/*
 * CQuery.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "CQuery.h"

#include "QueriesProcessor.h"

#include "../CGameHandler.h"
#include "../IGameServer.h"

#include "../../lib/networkPacks/PacksForServer.h"

std::ostream & operator<<(std::ostream & out, const CQuery & query)
{
	return out << query.toString();
}

std::ostream & operator<<(std::ostream & out, QueryPtr query)
{
	return out << "[" << query.get() << "] " << query->toString();
}

CQuery::CQuery(CGameHandler * gameHandler)
	: owner(gameHandler->queries.get())
	, gh(gameHandler)
{
	queryID = ++gameHandler->QID;
	logGlobal->trace("Created a new query with id %d", queryID);
}

CQuery::~CQuery()
{
	logGlobal->trace("Destructed the query with id %d", queryID);
}

void CQuery::addPlayer(PlayerColor color)
{
	if(!color.isValidPlayer())
		return;

	if(vstd::contains(players, color))
		return;

	players.push_back(color);
}

std::string CQuery::toString() const
{
	const auto size = players.size();
	const std::string plural = size > 1 ? "s" : "";
	std::string names;

	for(size_t i = 0; i < size; i++)
	{
		names += boost::to_upper_copy<std::string>(players[i].toString());

		if(i < size - 2)
			names += ", ";
		else if(size > 1 && i == size - 2)
			names += " and ";
	}
	std::string ret = boost::str(boost::format("A query of type '%s' and qid = %d affecting player%s %s")
		% typeid(*this).name()
		% queryID 
		% plural
		% names
	);
	return ret;
}

bool CQuery::endsByPlayerAnswer() const
{
	return false;
}

void CQuery::onRemoval(PlayerColor color)
{

}

bool CQuery::blocksPack(const CPackForServer * pack) const
{
	return false;
}

void CQuery::notifyObjectAboutRemoval(const CGObjectInstance * visitedObject, const CGHeroInstance * visitingHero) const
{

}

void CQuery::onExposure(QueryPtr topQuery)
{

}

void CQuery::onAdding(PlayerColor color)
{

}

void CQuery::onAdded(PlayerColor color)
{

}

void CQuery::onInterfaceLost(PlayerColor color)
{

}

void CQuery::onInterfaceReady(PlayerColor color)
{

}

bool CQuery::acceptsAnswerWithoutValue() const
{
	return false;
}

void CQuery::setReply(std::optional<int32_t> reply)
{

}

bool CQuery::blockAllButReply(const CPackForServer * pack) const
{
	//We accept only query replies from correct player
	if(auto reply = dynamic_cast<const QueryReply*>(pack))
		return !vstd::contains(players, reply->player);

	return true;
}

CDialogQuery::CDialogQuery(CGameHandler * owner):
	CQuery(owner)
{

}

bool CDialogQuery::endsByPlayerAnswer() const
{
	return true;
}

bool CDialogQuery::blocksPack(const CPackForServer * pack) const
{
	return blockAllButReply(pack);
}

void CDialogQuery::onAdded(PlayerColor color)
{
	if(!gh->seatHasInterface(color))
		unseenBy.insert(color);
}

void CDialogQuery::onExposure(QueryPtr topQuery)
{
	// an answer given while another query lay above this one counts now
	if(isAnswered())
	{
		owner->popIfTop(*this);
		return;
	}

	for(const auto & color : players)
		askIfUnseen(color);
}

void CDialogQuery::onInterfaceLost(PlayerColor color)
{
	unseenBy.insert(color);
}

void CDialogQuery::onInterfaceReady(PlayerColor color)
{
	askIfUnseen(color);
}

void CDialogQuery::setReply(std::optional<int32_t> reply)
{
	if(reply.has_value())
		answer = *reply;
}

bool CDialogQuery::isAnswered() const
{
	return answer.has_value();
}

void CDialogQuery::askIfUnseen(PlayerColor color)
{
	if(!unseenBy.count(color) || !gh->seatHasInterface(color) || owner->topQuery(color).get() != this)
		return;

	setSeen(color);
	logGlobal->info("Player %s is asked again: %s", color.toString(), toString());
	askAgain(color);
}

void CDialogQuery::setSeen(PlayerColor color)
{
	unseenBy.erase(color);
}

CGenericQuery::CGenericQuery(CGameHandler * gh, PlayerColor color, const std::function<void(std::optional<int32_t>)> & callback):
	CDialogQuery(gh), callback(callback)
{
	addPlayer(color);
}

bool CGenericQuery::acceptsAnswerWithoutValue() const
{
	return true;
}

bool CGenericQuery::isAnswered() const
{
	return replied;
}

void CGenericQuery::askAgain(PlayerColor color)
{
	if(selection)
		gh->gameServer().sendPackToPlayer(*selection, color);
	else
		logGlobal->error("Player %s cannot be asked again, the question was not kept: %s", color.toString(), toString());
}

void CGenericQuery::setReply(std::optional<int32_t> receivedReply)
{
	reply = receivedReply;
	replied = true;
}

void CGenericQuery::onRemoval(PlayerColor color)
{
	callback(reply);
}
