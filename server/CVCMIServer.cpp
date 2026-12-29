/*
 * CVCMIServer.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "CVCMIServer.h"
#include "../lib/DmbIssueReport.h"
#include "../lib/DmbObserverPause.h"
#include "../lib/DmbRelease.h"

#include "CGameHandler.h"
#include "queries/CQuery.h"
#include "queries/QueriesProcessor.h"
#include "GlobalLobbyProcessor.h"
#include <cctype>
#include "../lib/networkPacks/DmbRejoin.h"
#include "../lib/CConfigHandler.h"
#include "LobbyNetPackVisitors.h"
#include "processors/PlayerMessageProcessor.h"
#include "processors/TurnOrderProcessor.h"
#include "../lib/battle/BattleInfo.h"
#include "../lib/callback/CDynLibHandler.h"

#include "../lib/CThreadHelper.h"
#include "../lib/CSkillHandler.h"
#include "../lib/DmbSeatBonuses.h"
#include "../lib/DmbSeatColours.h"
#include "../lib/GameLibrary.h"
#include "../lib/CPlayerState.h"
#include "../lib/campaign/CampaignState.h"
#include "../lib/entities/building/CBuilding.h"
#include "../lib/entities/faction/CFaction.h"
#include "../lib/entities/faction/CTown.h"
#include "../lib/entities/faction/CTownHandler.h"
#include "../lib/entities/hero/CHeroHandler.h"
#include "../lib/entities/hero/CHeroClass.h"
#include "../lib/entities/ResourceTypeHandler.h"
#include "../lib/gameState/CGameState.h"
#include "../lib/mapping/CMapInfo.h"
#include "../lib/mapping/CMapHeader.h"
#include "../lib/modding/CModHandler.h"
#include "../lib/modding/MapGenerators.h"
#include "../lib/modding/ModDescription.h"
#include "../lib/modding/ModIncompatibility.h"
#include "../lib/rmg/CMapGenOptions.h"
#include "../lib/serializer/CMemorySerializer.h"
#include "../lib/serializer/GameConnection.h"
#include "../lib/texts/CGeneralTextHandler.h"
#include "../lib/texts/TextIdentifier.h"

// UUID generation
#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_io.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/program_options.hpp>

class CVCMIServerPackVisitor : public VCMI_LIB_WRAP_NAMESPACE(ICPackVisitor)
{
private:
	CVCMIServer & handler;
	std::shared_ptr<CGameHandler> gh;
	std::shared_ptr<GameConnection> connection;

public:
	CVCMIServerPackVisitor(CVCMIServer & handler, const std::shared_ptr<CGameHandler> & gh, const std::shared_ptr<GameConnection> & connection)
		: handler(handler)
		, gh(gh)
		, connection(connection)
	{
	}

	bool callTyped() override { return false; }

	void visitForLobby(CPackForLobby & packForLobby) override
	{
		handler.handleReceivedPack(connection, packForLobby);
	}

	void visitForServer(CPackForServer & serverPack) override
	{
		if (gh)
			gh->handleReceivedPack(connection->connectionID, serverPack);
		else
			logNetwork->error("Received pack for game server while in lobby!");
	}

	void visitForClient(CPackForClient & clientPack) override
	{
	}
};

CVCMIServer::CVCMIServer(uint16_t port, bool runByClient)
	: currentClientId(GameConnectionID::FIRST_CONNECTION)
	, currentPlayerId(PlayerConnectionID::FIRST_HUMAN)
	, port(port)
	, runByClient(runByClient)
{
	uuid = boost::uuids::to_string(boost::uuids::random_generator()());
	logNetwork->trace("CVCMIServer created! UUID: %s", uuid);

	networkHandler = INetworkHandler::createHandler();

	if(state == EServerState::LOBBY)
		startDiscoveryListener();
}

CVCMIServer::~CVCMIServer()
{
	stopDiscoveryListener();
}

uint16_t CVCMIServer::prepare(bool connectToLobby, bool listenForConnections) {
	if(connectToLobby) {
		lobbyProcessor = std::make_unique<GlobalLobbyProcessor>(*this);
		return 0;
	} else {
		return startAcceptingIncomingConnections(listenForConnections);
	}
}

uint16_t CVCMIServer::startAcceptingIncomingConnections(bool listenForConnections)
{
	networkServer = networkHandler->createServerTCP(*this);

	port
		? logNetwork->info("Port %d will be used", port)
		: logNetwork->info("Randomly assigned port will be used");

	// config port may be 0 => srvport will contain the OS-assigned port value

	if (listenForConnections)
	{
		auto srvport = networkServer->start(port);
		logNetwork->info("Listening for connections at port %d", srvport);
		return srvport;
	}
	else
		return 0;
}

void CVCMIServer::onNewConnection(const std::shared_ptr<INetworkConnection> & connection)
{
	if(getState() == EServerState::LOBBY)
	{
		activeConnections.push_back(std::make_shared<GameConnection>(connection));
		activeConnections.back()->enterLobbyConnectionMode();
	}
	// S764J, the Opus Reviewer's D1: the new players who wait for the host's answer have places of their own (MAX_JOINERS): they stay as long as the question does,
	// and must not keep out a player who dropped. D2: nor do those who were refused and read why
	else if(((rejoinOpen() && !rejoinSeats.empty()) || joinOpen())
		&& (purgePendingRejoin(), std::count_if(pendingRejoin.begin(), pendingRejoin.end(), [](const auto & each) { return !each.joiner && !each.refused; }) < 8))
	{
		// DMB: a player who dropped may come back; the connection waits outside activeConnections until it shows a secret that has kept seats
		PendingRejoin waiting;
		waiting.connection = std::make_shared<GameConnection>(connection);
		waiting.connection->enterLobbyConnectionMode();
		waiting.since = std::chrono::steady_clock::now();
		pendingRejoin.push_back(waiting);
	}
	else
	{
		connection->close();
	}
}

bool CVCMIServer::joinOpen() const
{
	return getState() == EServerState::GAMEPLAY && gh && (joinPolicy ? *joinPolicy : settings["server"]["allowJoin"].Bool());
}

bool CVCMIServer::rejoinOpen() const
{
	// DMB (K, November 4th: "Resync never fired apparently"): a dropped player can always come back to their own seat; the host's lobby checkbox and the in-game switch are for new players
	// (joinOpen). Only a policy that says no (an older client's) closes it; the saved setting server.allowRejoin no longer decides, so a settings file that says false does not
	return getState() == EServerState::GAMEPLAY && gh && (rejoinPolicy ? *rejoinPolicy : true);
}

void CVCMIServer::purgePendingRejoin()
{
	// a connection that has not shown a secret and a request within 20 seconds is closed, so silent ones cannot fill the places
	const auto now = std::chrono::steady_clock::now();
	for(auto waiting = pendingRejoin.begin(); waiting != pendingRejoin.end();)
	{
		// S764J: a new player stays as long as the host's question about them stands (or, let in, until the battle ends); the player ends it by leaving.
		// After three minutes the server closed the connection, and the host's yes to the question still on the screen did nothing, without a word
		if(waiting->joiner)
		{
			++waiting;
			continue;
		}
		// a connection that was offered its seats has a person to answer: 3 minutes; one that waits for its seat's battle to end: 30 minutes (S236)
		if(now - waiting->since > std::chrono::seconds(waiting->waitsForBattle ? 1800 : (waiting->offered || waiting->refused) ? 180 : 20))
		{
			if(auto network = waiting->connection->getConnection())
				network->close();
			waiting = pendingRejoin.erase(waiting);
		}
		else
			++waiting;
	}
}

bool CVCMIServer::handleRejoinPack(const std::shared_ptr<INetworkConnection> & connection, const std::vector<std::byte> & message)
{
	purgePendingRejoin();
	auto waiting = std::find_if(pendingRejoin.begin(), pendingRejoin.end(), [&](const auto & each) { return each.connection->isMyConnection(connection); });
	if(waiting == pendingRejoin.end())
		return false;
	if(waiting->refused)
		return true;
	logNetwork->info("A connection that waits to come back sent a pack");
	const auto candidate = waiting->connection;
	const std::string shown = waiting->secret;

	std::unique_ptr<CPack> pack;
	try
	{
		pack = candidate->retrievePack(message);
	}
	catch(const std::exception &)
	{
		pendingRejoin.erase(waiting);
		connection->close();
		return true;
	}
	if(const auto * proof = dynamic_cast<const RejoinProof *>(pack.get()))
	{
		// S009: a player whose seat the host gave to somebody else comes back as somebody new: the host is asked, as for any newcomer
		if(shown.empty() && joinOpen() && !vstd::contains(rejoinSeats, proof->secret))
		{
			logNetwork->info("A connection that wanted to come back has no seat kept for it anymore: it may ask to join");
			return true;
		}
		// the secret comes first; one that has no kept seats ends the connection
		if(!rejoinOpen() || !shown.empty() || !vstd::contains(rejoinSeats, proof->secret))
		{
			logNetwork->info("A connection that wanted to come back was refused: door open %d, secret shown before %d, secret has kept seats %d (%d sets of seats are kept)",
				rejoinOpen(), !shown.empty(), vstd::contains(rejoinSeats, proof->secret), rejoinSeats.size());
			pendingRejoin.erase(waiting);
			connection->close();
			return true;
		}
		waiting->secret = proof->secret;
		return true;
	}
	if(waiting->joiner)
		return true; // it waits for the host's answer
	if(const auto * joinRequest = dynamic_cast<const LobbyClientConnected *>(pack.get()))
	{
		if(refuseOtherVersion(candidate, *joinRequest)) // S757: at the door of a running game too
			return true;
		if(shown.empty() && !joinRequest->names.empty() && joinOpen())
		{
			std::shared_ptr<GameConnection> host;
			for(const auto & each : activeConnections)
				if(each->connectionID == hostClientId)
					host = each;
			constexpr int MAX_JOINERS = 4;
			if(host && std::count_if(pendingRejoin.begin(), pendingRejoin.end(), [](const auto & each) { return each.joiner; }) >= MAX_JOINERS)
			{
				logNetwork->info("A new player '%s' is turned away: %d others wait for the host's answer", joinRequest->names.front(), MAX_JOINERS);
				LobbyShowMessage full;
				full.message.appendTextID("vcmi.dmb.join.full");
				candidate->sendPack(full);
				waiting->since = std::chrono::steady_clock::now();
				waiting->refused = true; // stays while the player reads it, three minutes at most
				return true;
			}
			if(host)
			{
				waiting->joiner = true;
				waiting->requestId = nextJoinRequest++;
				waiting->request = std::make_shared<LobbyClientConnected>(*joinRequest);
				waiting->since = std::chrono::steady_clock::now();
				JoinRequestNotice notice;
				notice.requestId = waiting->requestId;
				notice.name = joinRequest->names.front();
				logNetwork->info("A new player '%s' asks to join the running game (request %d); the host is asked", notice.name, notice.requestId);
				host->sendPack(notice);
				LobbyShowMessage wait;
				wait.message.appendRawString("Waiting for the host to let you in.");
				candidate->sendPack(wait);
				return true;
			}
		}
	}
	if(waiting->offered)
	{
		// the answer to the offer: a yes gives the seats back, anything else ends this connection and leaves the seats kept
		const auto kept = waiting->request;
		pendingRejoin.erase(waiting);
		const auto * answer = dynamic_cast<const RejoinAnswer *>(pack.get());
		if(!answer || !answer->accept || !kept || !rejoinOpen() || !vstd::contains(rejoinSeats, shown))
		{
			logNetwork->info("A connection that was offered its seats back did not take them");
			connection->close();
			return true;
		}
		if(anyBattleRunning())
		{
			// a battle opened while the player was deciding: the same one-line answer as before the offer (S619: any battle, not only the seat's)
			LobbyShowMessage why;
			why.message.appendRawString(rejoinSeatInBattle(shown) ? "Your seat is in a battle that is still going on. You will be let back in when it ends."
				: "A battle is going on in the game. You will be let back in when it ends.");
			candidate->sendPack(why);
			PendingRejoin again;
			again.connection = candidate;
			again.since = std::chrono::steady_clock::now();
			again.secret = shown;
			again.request = kept;
			again.waitsForBattle = true;
			pendingRejoin.push_back(again);
			return true;
		}
		rejoinConnected(candidate, *kept, shown);
		return true;
	}
	pendingRejoin.erase(waiting);
	const auto * request = dynamic_cast<const LobbyClientConnected *>(pack.get());
	if(!request || request->names.empty() || !rejoinOpen() || shown.empty() || !vstd::contains(rejoinSeats, shown))
	{
		connection->close();
		return true;
	}
	// DMB (R12, October 31st: a client that came back with its battle open got no battle window, only a black screen): a seat that is in a battle cannot come back
	// until the battle ends. The seat stays kept for its secret, the player is told why in one line, and the connection waits (closed by the 20 second purge)
	// S619 (K, November 28th: "new crash on attempted rejoin"): any battle, not only the seat's. The game state the client is sent carries no battle
	// (CGameState::serialize has no currentBattles), so a client let back in while another player's battle was ending crashed on that battle's
	// BattleResultsApplied (restorePreBattleState found no battle). It waits for every battle to end
	if(anyBattleRunning())
	{
		logNetwork->info("Connection that wanted to come back was told to wait: %d battle(s) going on, its own seat in one: %d",
			static_cast<int>(gh->gameState().currentBattles.size()), rejoinSeatInBattle(shown));
		LobbyShowMessage why;
		why.message.appendRawString(rejoinSeatInBattle(shown) ? "Your seat is in a battle that is still going on. You will be let back in when it ends."
			: "A battle is going on in the game. You will be let back in when it ends.");
		candidate->sendPack(why);
		// S236 (OmniAI Dev's case 2, November 15th: the player stayed out after the battle): the connection waits with its secret and request until the
		// battle ends (battleEnded), then is offered its seats as below; before, it kept neither and was closed by the 20 second purge
		PendingRejoin again;
		again.connection = candidate;
		again.since = std::chrono::steady_clock::now();
		again.secret = shown;
		again.request = std::make_shared<LobbyClientConnected>(*request);
		again.waitsForBattle = true;
		pendingRejoin.push_back(again);
		return true;
	}
	// K, October 31st: "rejoins should be a prompt to the player that dropped": the client is asked before it takes its seats back
	RejoinOffer offer;
	for(const PlayerColor & seat : rejoinSeats.at(shown))
		offer.colours.push_back(DmbSeatColours::name(seat)); // S335
	candidate->sendPack(offer);
	PendingRejoin asked;
	asked.connection = candidate;
	asked.since = std::chrono::steady_clock::now();
	asked.secret = shown;
	asked.offered = true;
	asked.request = std::make_shared<LobbyClientConnected>(*request);
	pendingRejoin.push_back(asked);
	return true;
}

bool CVCMIServer::refuseOtherVersion(const std::shared_ptr<GameConnection> & connection, const LobbyClientConnected & request)
{
	if(request.version == DMB_JOINING_VERSION)
		return false;
	logNetwork->warn("A player with another version of the game (%d, this game %d) asked to join: told that both need the same Dead Man's Boots version",
		static_cast<int>(request.version), static_cast<int>(DMB_JOINING_VERSION));
	try
	{
		connection->setSerializationVersion(std::min(request.version, ESerializationVersion::CURRENT)); // the message in the player's own format
		LobbyShowMessage why;
		why.message.appendRawString(std::string("You cannot join this game: the host runs Dead Man's Boots ") + DMB_RELEASE_TEXT
			+ ", a different version from yours. Everyone in a game needs the same version: whoever has the older one updates it in the launcher, then you can join.");
		connection->sendPack(why);
	}
	catch(const std::exception &)
	{
	}
	// the end of the connection takes the top window from the screen of a game up to beta 19.11, and that is this message: the connection therefore stays,
	// among the ones that wait outside, until the player leaves or three minutes have passed
	auto waiting = std::find_if(pendingRejoin.begin(), pendingRejoin.end(), [&](const auto & each) { return each.connection == connection; });
	if(waiting == pendingRejoin.end())
	{
		vstd::erase(activeConnections, connection);
		pendingRejoin.emplace_back();
		waiting = std::prev(pendingRejoin.end());
		waiting->connection = connection;
	}
	waiting->since = std::chrono::steady_clock::now();
	waiting->refused = true;
	return true;
}

bool CVCMIServer::anyBattleRunning() const
{
	return gh && !gh->gameState().currentBattles.empty();
}

bool CVCMIServer::rejoinSeatInBattle(const std::string & secret) const
{
	if(!gh || !vstd::contains(rejoinSeats, secret))
		return false;
	for(const PlayerColor & seat : rejoinSeats.at(secret))
		if(gh->gameState().getBattle(seat))
			return true;
	return false;
}

void CVCMIServer::battleEnded()
{
	// S236: a player who came back while the seat's battle went on (the stand-in played it, S239) is offered the seats now, as the normal path does.
	// S619: only when no battle is left anywhere, since the state the client will be sent carries none
	updateBattleStandIns();
	if(anyBattleRunning())
	{
		logNetwork->info("A battle has ended and %d more are going on: whoever waits to come back or to be let in keeps waiting (S619)",
			static_cast<int>(gh->gameState().currentBattles.size()));
		return;
	}
	// S619: a new player the host let in while a battle went on is let in now, through the host's own answer
	std::vector<uint32_t> letIn;
	for(const auto & waiting : pendingRejoin)
		if(waiting.joiner && waiting.letInAfterBattle)
			letIn.push_back(waiting.requestId);
	if(!letIn.empty())
	{
		std::shared_ptr<GameConnection> host;
		for(const auto & each : activeConnections)
			if(each->connectionID == hostClientId)
				host = each;
		for(const uint32_t requestId : letIn)
		{
			logNetwork->info("No battle is left: the new player of request %d, let in by the host during a battle, comes in now (S619)", requestId);
			if(host)
			{
				JoinRequestAnswer yes;
				yes.requestId = requestId;
				yes.accept = true;
				answerJoin(host, yes);
			}
		}
	}
	for(auto & waiting : pendingRejoin)
	{
		if(!waiting.waitsForBattle || !waiting.request || !rejoinOpen() || !vstd::contains(rejoinSeats, waiting.secret))
			continue;
		RejoinOffer offer;
		for(const PlayerColor & seat : rejoinSeats.at(waiting.secret))
			offer.colours.push_back(DmbSeatColours::name(seat)); // S335
		logNetwork->info("The battle of a seat that waits to come back has ended: the connection is offered its %d seat(s) (S236)", static_cast<int>(offer.colours.size()));
		waiting.connection->sendPack(offer);
		waiting.waitsForBattle = false;
		waiting.offered = true;
		waiting.since = std::chrono::steady_clock::now();
	}
}

void CVCMIServer::sendRejoinSecretTo(GameConnectionID connectionID)
{
	if(!rejoinOpen() || connectionID == hostClientId)
		return;
	auto known = connectionSecrets.find(connectionID);
	if(known == connectionSecrets.end())
		known = connectionSecrets.emplace(connectionID, boost::uuids::to_string(boost::uuids::random_generator()())).first;
	RejoinSecret pack;
	pack.secret = known->second;
	logNetwork->info("Connection %d is sent its rejoin secret", static_cast<int>(connectionID));
	sendPack(pack, connectionID);
}

void CVCMIServer::compareModFiles(const std::shared_ptr<GameConnection> & player, const ModFilesOfPlayer & theirs)
{
	if(isClientHost(player->connectionID) || !modFilesCompared.insert(player->uuid).second)
		return;
	std::vector<std::string> names;
	for(const auto & [id, ours] : ModFiles::activeMods())
	{
		const auto other = theirs.mods.find(id);
		// another version or a missing mod is VCMI's own check; a side that does not know its number says nothing
		if(other == theirs.mods.end() || other->second.version != ours.version || !other->second.number || !ours.number || other->second.number == ours.number)
			continue;
		logNetwork->info("Connection %d has %s %s with other rule files than the host (%08x, the host %08x)", static_cast<int>(player->connectionID), id, ours.version.toString(), other->second.number, ours.number);
		names.push_back(LIBRARY->modh->getModInfo(id).getName());
	}
	logNetwork->info("The mods of connection %d were compared: %d with the same version and other files", static_cast<int>(player->connectionID), static_cast<int>(names.size()));
	if(names.empty())
		return;

	MetaString toPlayer;
	toPlayer.appendTextID("vcmi.dmb.modFiles.player");
	toPlayer.replaceRawString(boost::algorithm::join(names, ", ")); // on lines of their own nine names did not fit the window
	tellOne(player, toPlayer);

	MetaString toHost;
	toHost.appendTextID("vcmi.dmb.modFiles.host");
	const auto person = std::find_if(playerNames.begin(), playerNames.end(), [&](const auto & each) { return each.second.connection == player->connectionID; });
	toHost.replaceRawString(person == playerNames.end() ? std::string("?") : person->second.name);
	toHost.replaceRawString(boost::algorithm::join(names, ", "));
	if(getState() == EServerState::LOBBY)
		announceTxt(toHost);
	else
		tellHost(toHost);
}

void CVCMIServer::answerJoin(const std::shared_ptr<GameConnection> & host, const JoinRequestAnswer & answer)
{
	if(!isClientHost(host->connectionID) || !gh)
		return;
	auto waiting = std::find_if(pendingRejoin.begin(), pendingRejoin.end(), [&](const auto & each) { return each.joiner && each.requestId == answer.requestId; });
	if(waiting == pendingRejoin.end())
	{
		// S764J: the player left while the question was open; a yes that lets nobody in says so
		logNetwork->info("The host answered request %d of a new player who has left meanwhile", answer.requestId);
		if(answer.accept)
		{
			MetaString gone;
			gone.appendRawString("The player who asked to join has left and is not waiting anymore.");
			tellOne(host, gone);
		}
		return;
	}
	const auto c = waiting->connection;
	const auto request = waiting->request;
	pendingRejoin.erase(waiting);
	if(!answer.accept || !joinOpen() || !request)
	{
		logNetwork->info("The host did not let the new player in");
		try
		{
			LobbyShowMessage no;
			no.message.appendRawString("The host did not let you in.");
			c->sendPack(no);
		}
		catch(const std::exception &)
		{
		}
		if(auto network = c->getConnection())
			network->close();
		return;
	}
	// S619: the game state the new player is sent carries no battle, so while one is going on the player waits and is let in when none is left
	// (battleEnded calls this again with the host's yes)
	if(anyBattleRunning())
	{
		logNetwork->info("The host let the new player of request %d in while %d battle(s) are going on: it comes in when they end (S619)",
			answer.requestId, static_cast<int>(gh->gameState().currentBattles.size()));
		try
		{
			LobbyShowMessage wait;
			wait.message.appendRawString("The host let you in. A battle is going on in the game: you will come in when it ends.");
			c->sendPack(wait);
		}
		catch(const std::exception &)
		{
		}
		PendingRejoin again;
		again.connection = c;
		again.since = std::chrono::steady_clock::now();
		again.request = request;
		again.joiner = true;
		again.requestId = answer.requestId;
		again.letInAfterBattle = true;
		pendingRejoin.push_back(again);
		return;
	}
	// let in as a spectator: what a returning guest is sent, with no seat
	const auto version = std::min(request->version, ESerializationVersion::CURRENT);
	c->setSerializationVersion(version);
	c->connectionID = currentClientId;
	currentClientId = vstd::next(currentClientId, 1);
	c->uuid = request->uuid;
	for(const auto & name : request->names)
	{
		PlayerConnectionID id = currentPlayerId;
		currentPlayerId = vstd::next(currentPlayerId, 1);
		ClientPlayer cp;
		cp.connection = c->connectionID;
		cp.name = name;
		playerNames.try_emplace(id, cp);
		watching.insert(id); // Q1225A: until they are given a seat (personTakesSeat)
	}
	logNetwork->info("Connection %d joined the running game as a spectator", static_cast<int>(c->connectionID));
	LobbyClientConnected reply = *request;
	reply.clientId = c->connectionID;
	reply.mode = EStartMode::LOAD_GAME;
	reply.hostClientId = hostClientId;
	reply.version = DMB_JOINING_VERSION; // S757
	activeConnections.push_back(c);
	try
	{
		c->sendPack(reply);

		sendRunningGame(c);
		JoinAdmitted admitted;
		admitted.spectator = static_cast<int32_t>(c->connectionID);
		admitted.name = request->names.empty() ? std::string() : request->names.front();
		updateAndPropagateLobbyState(); // S009: the host's page lists the newcomer among those who watch
		host->sendPack(admitted);
	}
	catch(const std::exception & e)
	{
		logNetwork->error("The new connection %d failed while it was sent the game: %s", static_cast<int>(c->connectionID), e.what());
		if(auto network = c->getConnection())
			network->close();
	}
}

void CVCMIServer::assignSeat(const std::shared_ptr<GameConnection> & host, const AssignSeat & assign)
{
	if(!isClientHost(host->connectionID) || !gh)
		return;
	std::shared_ptr<GameConnection> target;
	for(const auto & each : activeConnections)
		if(static_cast<int32_t>(each->connectionID) == assign.spectator)
			target = each;
	const bool watches = target && std::none_of(si->playerInfos.begin(), si->playerInfos.end(), [&](const auto & seat)
	{
		return std::any_of(seat.second.connectedPlayerIDs.begin(), seat.second.connectedPlayerIDs.end(), [&](const auto & id)
		{
			const auto name = playerNames.find(id);
			return name != playerNames.end() && name->second.connection == target->connectionID;
		});
	});
	if(!watches || !seatCanBeTaken(assign.seat))
	{
		logNetwork->info("S009: seat %s cannot be given to connection %d now (watching %d)", assign.seat.toString(), assign.spectator, static_cast<int>(watches));
		MetaString no;
		no.appendTextID("vcmi.dmb.seatOffer.notNow");
		no.replaceRawString(DmbSeatColours::name(assign.seat));
		tellOne(host, no);
		return;
	}
	logNetwork->info("S009: the host offers seat %s to connection %d", assign.seat.toString(), static_cast<int>(target->connectionID));
	seatOffers[target->connectionID] = assign.seat;
	SeatOffer offer;
	offer.seat = assign.seat;
	target->sendPack(offer);
}

bool CVCMIServer::seatCanBeTaken(const PlayerColor & seat) const
{
	const auto info = si->playerInfos.find(seat);
	const auto * state = gh ? gh->gameInfo().getPlayerState(seat, false) : nullptr;
	// S619: the game a client is sent carries no battle, so nobody comes in while one goes on anywhere
	return info != si->playerInfos.end() && state && state->status == EPlayerStatus::INGAME && info->second.connectedPlayerIDs.empty() && !anyBattleRunning();
}

void CVCMIServer::tellHost(const MetaString & text)
{
	SystemMessage message;
	message.text = text;
	sendPack(message, hostClientId);
}

void CVCMIServer::tellOne(const std::shared_ptr<GameConnection> & connection, const MetaString & text)
{
	LobbyShowMessage told;
	told.message = text;
	connection->sendPack(told);
}

void CVCMIServer::answerSeatOffer(const std::shared_ptr<GameConnection> & watcher, const PlayerColor & seat, bool accept)
{
	// the newest offer counts: an answer to an earlier one, whose question was still open, changes nothing
	const auto offered = seatOffers.find(watcher->connectionID);
	if(offered == seatOffers.end() || offered->second != seat || !gh)
	{
		logNetwork->info("S009: connection %d answered an offer of seat %s that no longer stands", static_cast<int>(watcher->connectionID), seat.toString());
		return;
	}
	seatOffers.erase(offered);

	const auto person = std::find_if(playerNames.begin(), playerNames.end(), [&](const auto & each) { return each.second.connection == watcher->connectionID; });
	if(person == playerNames.end())
		return;
	if(!accept)
	{
		logNetwork->info("S009: connection %d goes on watching", static_cast<int>(watcher->connectionID));
		MetaString no;
		no.appendTextID("vcmi.dmb.seatOffer.refused");
		no.replaceRawString(person->second.name);
		no.replaceRawString(DmbSeatColours::name(seat));
		for(const auto & each : activeConnections)
			if(isClientHost(each->connectionID))
				tellOne(each, no);
		return;
	}
	if(!seatCanBeTaken(seat))
	{
		MetaString gone;
		gone.appendTextID("vcmi.dmb.seatOffer.gone");
		gone.replaceRawString(DmbSeatColours::name(seat));
		tellOne(watcher, gone);
		return;
	}
	// a player who dropped from this seat no longer has it to come back to: the host gave it to somebody else
	for(auto kept = rejoinSeats.begin(); kept != rejoinSeats.end();)
	{
		vstd::erase(kept->second, seat);
		kept = kept->second.empty() ? rejoinSeats.erase(kept) : std::next(kept);
	}
	personTakesSeat(seat, person->first);
	logNetwork->info("S009: connection %d takes seat %s and is sent the game again", static_cast<int>(watcher->connectionID), seat.toString());
	sendRunningGame(watcher);
	updateAndPropagateLobbyState(); // S009: every client knows who has the seat now
	PlayerBack back;
	back.player = seat;
	for(const auto & other : activeConnections)
		if(other != watcher)
			other->sendPack(back);
}

void CVCMIServer::personTakesSeat(const PlayerColor & seat, PlayerConnectionID person)
{
	const bool wasInactive = si->playerInfos[seat].inactive;
	si->playerInfos[seat].inactive = false; // S751
	setPlayerConnectedId(si->playerInfos[seat], person);
	watching.erase(person);
	// the host's AI that played the seat lets go
	AiTakeOver letGo;
	letGo.player = seat;
	letGo.take = false;
	sendPack(letGo, hostClientId);
	seatsHandedBack.insert(seat);
	battleStandIns.erase(seat);
	SeatPlayerChanged changed;
	changed.settings = si->playerInfos[seat];
	gh->sendAndApply(changed);
	if(wasInactive)
		gh->turnOrder->onSeatActivityChanged(); // S751: before the seat is noted as one whose turn is given again, or it would get this turn twice
	gh->onPlayerRejoined(seat);
	// S611: a seat that waited for its player has them back; the host's question about it closes
	if(droppedSeats.erase(seat))
	{
		SeatDropped back;
		back.player = seat;
		back.back = true;
		sendPack(back, hostClientId);
	}
}

void CVCMIServer::sendRunningGame(const std::shared_ptr<GameConnection> & connection)
{
	LobbyUpdateState lus;
	lus.state = *static_cast<LobbyState *>(this);
	lus.state.si = std::make_shared<StartInfo>(*si);
	lus.state.si->mode = EStartMode::LOAD_GAME;
	connection->sendPack(lus);

	LobbyStartGame start;
	start.initializedStartInfo = std::make_shared<StartInfo>(*gh->gameState().getInitialStartInfo());
	start.initializedGameState = gh->gs;
	connection->sendPack(start);

	connection->setCallback(gh->gameInfo());
}

void CVCMIServer::rejoinConnected(const std::shared_ptr<GameConnection> & c, const LobbyClientConnected & request, const std::string & secret)
{
	std::vector<PlayerColor> seats = rejoinSeats.at(secret);
	rejoinSeats.erase(secret);
	rejoinSeatNames.erase(secret);
	// DMB (Q1225B): never a seat somebody has
	vstd::erase_if(seats, [this](const PlayerColor & seat)
	{
		const auto settings = si->playerInfos.find(seat);
		return settings == si->playerInfos.end() || !settings->second.connectedPlayerIDs.empty();
	});
	if(seats.empty())
	{
		logNetwork->info("A connection that wanted to come back was refused: somebody else has its seat");
		if(auto network = c->getConnection())
			network->close();
		return;
	}

	const auto version = std::min(request.version, ESerializationVersion::CURRENT);
	c->setSerializationVersion(version);
	c->connectionID = currentClientId;
	currentClientId = vstd::next(currentClientId, 1);
	c->uuid = request.uuid;
	modFilesCompared.insert(c->uuid); // S764M: heard it when they first came
	// the secret stays with the client: it serves again if this connection drops
	connectionSecrets[c->connectionID] = secret;

	std::vector<PlayerConnectionID> ids;
	for(const auto & name : request.names)
	{
		PlayerConnectionID id = currentPlayerId;
		currentPlayerId = vstd::next(currentPlayerId, 1);
		ClientPlayer cp;
		cp.connection = c->connectionID;
		cp.name = name;
		playerNames.try_emplace(id, cp);
		ids.push_back(id);
	}
	// the seats it had, in the order it had them, one name each (the last name serves the rest)
	for(size_t i = 0; i < seats.size(); ++i)
		personTakesSeat(seats[i], ids[std::min(i, ids.size() - 1)]);
	logNetwork->info("Connection %d came back to a running game and took %d seat(s)", static_cast<int>(c->connectionID), static_cast<int>(seats.size()));

	// what a guest who loads a game is sent, to this connection alone: the answer to its request, the lobby state as a loaded game, then the whole game state
	LobbyClientConnected reply = request;
	reply.clientId = c->connectionID;
	reply.mode = EStartMode::LOAD_GAME;
	reply.hostClientId = hostClientId;
	reply.version = DMB_JOINING_VERSION; // S757
	// in the list first: if a send below fails, the connection's end is dealt with as any client's (its seats are kept again)
	activeConnections.push_back(c);
	try
	{
	c->sendPack(reply);

	sendRunningGame(c);
	updateAndPropagateLobbyState(); // S009: the lists name the player again, not the computer that played the seat meanwhile
	// the others are told the seat has its player again, so the notice that it left can go
	for(const auto & seat : seats)
	{
		PlayerBack back;
		back.player = seat;
		for(const auto & other : activeConnections)
			if(other != c)
				other->sendPack(back);
	}
	// S611: a player who was beaten while away is told so and leaves the game as they would have in their seat; they came back to an empty map without a word
	for(const auto & seat : seats)
		for(const auto & pack : gh->endOfGameFor(seat))
		{
			logNetwork->info("S611: seat %s is out of the game: its player, back again, is told", seat.toString());
			c->sendPack(*pack);
		}
	}
	catch(const std::exception & e)
	{
		logNetwork->error("The returning connection %d failed while it was sent the game: %s", static_cast<int>(c->connectionID), e.what());
		if(auto network = c->getConnection())
			network->close();
	}
}

void CVCMIServer::onPacketReceived(const std::shared_ptr<INetworkConnection> & connection, const std::vector<std::byte> & message)
{
	std::shared_ptr<GameConnection> c = findConnection(connection);
	if (c == nullptr && handleRejoinPack(connection, message))
		return;
	if (c == nullptr)
		throw std::out_of_range("Unknown connection received in CVCMIServer::findConnection");

	auto pack = c->retrievePack(message);
	// DMB hot join: the host's answers
	if(const auto * answer = dynamic_cast<const JoinRequestAnswer *>(pack.get()))
	{
		answerJoin(c, *answer);
		return;
	}
	if(const auto * seatAnswer = dynamic_cast<const SeatDroppedAnswer *>(pack.get()))
	{
		answerSeatDropped(c, *seatAnswer);
		return;
	}
	if(const auto * observerControl = dynamic_cast<const ObserverControl *>(pack.get()))
	{
		applyObserverControl(c, *observerControl);
		return;
	}
	if(const auto * policy = dynamic_cast<const JoinPolicy *>(pack.get()))
	{
		// DMB hot join control: only the host's choice counts; it works in the lobby and in the running game
		if(isClientHost(c->connectionID))
		{
			joinPolicy = policy->allowJoin;
			rejoinPolicy = policy->allowRejoin;
			logNetwork->info("The host set joining to %d and coming back to %d", policy->allowJoin, policy->allowRejoin);
			// opened in a running game: every connection is given its secret for coming back now (the game gave them out only while the door was open)
			if(rejoinOpen())
				for(const auto & each : activeConnections)
					sendRejoinSecretTo(each->connectionID);
		}
		return;
	}
	if(const auto * assign = dynamic_cast<const AssignSeat *>(pack.get()))
	{
		assignSeat(c, *assign);
		return;
	}
	if(const auto * modFiles = dynamic_cast<const ModFilesOfPlayer *>(pack.get()))
	{
		compareModFiles(c, *modFiles);
		return;
	}
	if(const auto * taken = dynamic_cast<const SeatOfferAnswer *>(pack.get()))
	{
		answerSeatOffer(c, taken->seat, taken->accept);
		return;
	}
	// DMB: while an observer bar pauses a watched game, a computer player's request waits here (and every computer request after it, so their order holds);
	// a person's requests never wait (observerPauseHolds)
	const auto * request = dynamic_cast<const CPackForServer *>(pack.get());
	if(getState() == EServerState::GAMEPLAY && request && (DmbObserverPause::paused || !heldPacks.empty()) && observerPauseHolds(request->player))
	{
		heldPacks.emplace_back(c, std::move(pack));
		releaseHeldPacks();
		return;
	}
	CVCMIServerPackVisitor visitor(*this, this->gh, c);
	pack->visit(visitor);
}

void CVCMIServer::releaseHeldPacks()
{
	// unpaused: all of them, in order; paused: one for each step the bar asked for
	while(!heldPacks.empty() && getState() == EServerState::GAMEPLAY)
	{
		// a person has taken the seat since its computer asked: that request is not theirs
		const auto * waiting = dynamic_cast<const CPackForServer *>(heldPacks.front().second.get());
		if(waiting && humanHasSeat(waiting->player))
		{
			logNetwork->info("S704: a held request of seat %s is dropped, a person has the seat now", waiting->player.toString());
			heldPacks.pop_front();
			continue;
		}
		if(DmbObserverPause::paused)
		{
			int steps = DmbObserverPause::steps.load();
			if(steps <= 0 || !DmbObserverPause::steps.compare_exchange_strong(steps, steps - 1))
				return;
		}
		auto held = std::move(heldPacks.front());
		heldPacks.pop_front();
		CVCMIServerPackVisitor visitor(*this, this->gh, held.first);
		held.second->visit(visitor);
	}
	if(getState() != EServerState::GAMEPLAY)
		heldPacks.clear();
}

bool CVCMIServer::humanHasSeat(const PlayerColor & seat) const
{
	// a seat whose person dropped and is waited for is still a person's seat
	const auto settings = si->playerInfos.find(seat);
	return settings != si->playerInfos.end() && (settings->second.isControlledByHuman() || droppedSeats.count(seat));
}

bool CVCMIServer::anyHumanSeated() const
{
	for(const auto & [color, settings] : si->playerInfos)
	{
		const auto * state = gh ? gh->gameInfo().getPlayerState(color, false) : nullptr;
		if(state && state->status == EPlayerStatus::INGAME && humanHasSeat(color))
			return true;
	}
	return false;
}

bool CVCMIServer::observerPauseHolds(const PlayerColor & player) const
{
	// S704 (K, November 5th: "time only controls the speed of the AI players"): the pause holds a computer player on its turn. A person's requests, the
	// answers a computer owes during a person's turn (and neutral creatures), and every request while a person fights a battle go through
	if(!gh || !si->playerInfos.count(player) || humanHasSeat(player) || !gh->turnOrder->isPlayerMakingTurn(player))
		return false;
	for(const auto & battle : gh->gameState().currentBattles)
		if(humanHasSeat(battle->getSidePlayer(BattleSide::ATTACKER)) || humanHasSeat(battle->getSidePlayer(BattleSide::DEFENDER)))
			return false;
	return true;
}

bool CVCMIServer::someoneMayControlTime(bool humanSeated) const
{
	// an observer bar is on a client with no seat still in the game
	for(const auto & connection : activeConnections)
	{
		bool seated = false;
		for(const auto & [color, settings] : si->playerInfos)
		{
			const auto * state = gh ? gh->gameInfo().getPlayerState(color, false) : nullptr;
			if(!state || state->status != EPlayerStatus::INGAME)
				continue;
			for(const auto & id : settings.connectedPlayerIDs)
			{
				const auto name = playerNames.find(id);
				seated = seated || (name != playerNames.end() && name->second.connection == connection->connectionID);
			}
		}
		if(!seated && DmbObserverPause::mayPause(isClientHost(connection->connectionID), humanSeated))
			return true;
	}
	return false;
}

void CVCMIServer::sendObserverState()
{
	ObserverState state;
	state.paused = DmbObserverPause::paused;
	state.stepsTotal = DmbObserverPause::stepsTotal;
	state.speed = DmbObserverPause::speedMs;
	state.humanSeated = observerHumanSeated;
	logNetwork->info("S704: the observers' game is %s, %d step(s) asked, speed %d ms a tile, %s", state.paused ? "paused" : "running", state.stepsTotal,
		state.speed, state.humanSeated ? "a person has a seat" : "computers only");
	for(const auto & each : activeConnections)
		each->sendPack(state);
}

void CVCMIServer::updateObserverTime()
{
	// S704: seats change in several ways while a game runs (a join, a drop, a hand-over to the computer, a defeat), so it is looked at with the timers:
	// the bars follow who has a seat, and a pause ends by itself when nobody left on a bar may end it
	if(!gh || getState() != EServerState::GAMEPLAY)
		return;
	const bool humanSeated = anyHumanSeated();
	bool changed = humanSeated != observerHumanSeated;
	observerHumanSeated = humanSeated;
	if(DmbObserverPause::paused && !someoneMayControlTime(humanSeated))
	{
		logNetwork->info("S704: the pause ends, nobody watching may end it");
		DmbObserverPause::paused = false;
		DmbObserverPause::steps = 0;
		changed = true;
	}
	if(changed)
		sendObserverState();
}

void CVCMIServer::setState(EServerState value)
{
	if (value == EServerState::SHUTDOWN && state == EServerState::SHUTDOWN)
		logGlobal->warn("Attempt to shutdown already shutdown server!");

	// do not attempt to restart dying server
	assert(state != EServerState::SHUTDOWN || state == value);

	if(state != EServerState::LOBBY && value == EServerState::LOBBY && discoveryListener)
		startDiscoveryListener();
	if(state == EServerState::LOBBY && value != EServerState::LOBBY && discoveryListener)
		stopDiscoveryListener();

	state = value;

	if (state == EServerState::SHUTDOWN)
	{
		// S699, S701, S702: a map generator still making the game's map is ended first, whole tree, or the stop below waits for it (and a generator
		// left running after the game was left kept the processor)
		MapGenerators::cancel();
		networkHandler->stop();
	}
}
void CVCMIServer::startDiscoveryListener()
{
	// DMB (S248, S255, November 15th: Meg's search found a hidden test lobby, which also held the port K's own host needed, "port 3030 already in use,
	// skipping"): a host with settings server.lanDiscovery off, or started with DMB_NO_LAN_DISCOVERY=1, does not answer LAN search
	const char * noDiscovery = std::getenv("DMB_NO_LAN_DISCOVERY");
	if((noDiscovery && std::string(noDiscovery) == "1") || !settings["server"]["lanDiscovery"].Bool())
	{
		logNetwork->info("LAN search is not answered by this server (settings server.lanDiscovery off or DMB_NO_LAN_DISCOVERY=1)");
		return;
	}
	if(!discoveryListener)
		discoveryListener = getNetworkHandler().createServerDiscoveryListener(*this);

	discoveryListener->start();
}

void CVCMIServer::stopDiscoveryListener()
{
	if(discoveryListener)
	{
		discoveryListener->stop();
		discoveryListener.reset();
	}
}

EServerState CVCMIServer::getState() const
{
	return state;
}

bool CVCMIServer::isInLobby() const
{
	return getState() == EServerState::LOBBY;
}

std::shared_ptr<GameConnection> CVCMIServer::findConnection(const std::shared_ptr<INetworkConnection> & netConnection)
{
	for(const auto & gameConnection : activeConnections)
	{
		if (gameConnection->isMyConnection(netConnection))
			return gameConnection;
	}

	return nullptr;
}

bool CVCMIServer::wasStartedByClient() const
{
	return runByClient;
}

void CVCMIServer::run()
{
	networkHandler->run();
}

void CVCMIServer::onTimer()
{
	purgePendingRejoin();

	// we might receive onTimer call after transitioning from GAMEPLAY to LOBBY state, e.g. on game restart
	if (getState() != EServerState::GAMEPLAY)
		return;

	static const auto serverUpdateInterval = std::chrono::milliseconds(100);

	auto timeNow = std::chrono::steady_clock::now();
	auto timePassedBefore = lastTimerUpdateTime - gameplayStartTime;
	auto timePassedNow = timeNow - gameplayStartTime;

	lastTimerUpdateTime = timeNow;

	auto msPassedBefore = std::chrono::duration_cast<std::chrono::milliseconds>(timePassedBefore);
	auto msPassedNow = std::chrono::duration_cast<std::chrono::milliseconds>(timePassedNow);
	auto msDelta = msPassedNow - msPassedBefore;

	// DMB: a paused watched game holds its timers too (the turn timers of every player), and sends on what the pause held once it ends; the next timer
	// is set first, so a held request that throws cannot stop the timer (the Reviewer's note)
	networkHandler->createTimer(*this, serverUpdateInterval);
	if (msDelta.count() && !DmbObserverPause::paused && !gameEnded) // DMB (S170): an ended game's turn timers stand still while its clients leave
		gh->tick(msDelta.count());
	updateBattleStandIns();
	settleInactiveSeats(); // S751
	updateObserverTime();
	releaseHeldPacks();
}

void CVCMIServer::endGameWhenClientsLeave()
{
	if(gameEnded)
		return;
	gameEnded = true;
	logNetwork->info("DMB (S170): the game is over; the server stays until its clients have left (%d connected)", static_cast<int>(activeConnections.size()));
	if(activeConnections.empty())
		setState(EServerState::SHUTDOWN);
}

StartInfo CVCMIServer::startInfoForRestart(const StartInfo & atStart)
{
	// S611: a player who came back has a new player number, and the game's start still names the old one. Restarted with it, the player saw their hero and their
	// turn, every request was refused as another player's, and the game stood still. si has the seats as they are now
	StartInfo result = atStart;
	const auto hasSeatNow = [this](PlayerConnectionID person)
	{
		for(const auto & [color, seat] : si->playerInfos)
			if(vstd::contains(seat.connectedPlayerIDs, person))
				return true;
		return false;
	};
	for(auto & [color, seat] : result.playerInfos)
	{
		const auto now = si->playerInfos.find(color);
		if(now == si->playerInfos.end())
			continue;
		if(!now->second.connectedPlayerIDs.empty())
		{
			if(seat.connectedPlayerIDs != now->second.connectedPlayerIDs)
				logNetwork->info("S611: the restart gives seat %s to '%s', who has it now", color.toString(), now->second.name);
			seat.connectedPlayerIDs = now->second.connectedPlayerIDs;
			seat.name = now->second.name;
			continue;
		}
		if(seat.connectedPlayerIDs.empty())
			continue; // a computer's from the start
		// a person had it at the start, and the computer plays it or nobody does: back to that person if they are here without a seat, known by their name,
		// since whoever joins again has a new number
		std::vector<PlayerConnectionID> withoutSeat;
		bool playsAnotherSeat = false;
		for(const auto & [id, person] : playerNames)
		{
			if(person.name != seat.name || vstd::contains(watching, id)) // who gave up a seat or was let in to watch is not the one who is missing (Q1225A)
				continue;
			if(hasSeatNow(id))
				playsAnotherSeat = true;
			else
				withoutSeat.push_back(id);
		}
		// DMB (Q1225B, the Opus Reviewer): a seat that is kept for somebody has its player gone, whoever else has the same name ("Player" is everybody's at first)
		const bool kept = vstd::contains_if(rejoinSeats, [seatColor = color](const auto & each) { return vstd::contains(each.second, seatColor); });
		if(withoutSeat.size() == 1)
		{
			logNetwork->info("S611: the restart gives seat %s back to '%s', who is here without a seat", color.toString(), seat.name);
			setPlayerConnectedId(seat, withoutSeat.front());
		}
		else if(playsAnotherSeat && !kept)
			setPlayerConnectedId(seat, PlayerConnectionID::PLAYER_AI);
		else if(vstd::contains_if(seat.connectedPlayerIDs, [this, kept, &seat = seat](PlayerConnectionID id) { return id >= currentPlayerId || (vstd::contains(playerNames, id) && (kept || playerNames.at(id).name != seat.name)); }))
		{
			// the person is gone and, in a game loaded from an earlier session, somebody else has the number by now (with the same name even, when the seat is
			// kept), or will have it, being the next to join: they would get this seat besides their own. The seat gets a number of its own; the next one who joins must not get it either
			seat.connectedPlayerIDs = {currentPlayerId};
			currentPlayerId = vstd::next(currentPlayerId, 1);
		}
		// the person is gone: the seat has a number nobody has, so it starts as a person's, and the host is asked about it (askAboutSeatsWithoutPlayer)
	}
	return result;
}

void CVCMIServer::askAboutSeatsWithoutPlayer()
{
	// S611 (K, November 28th: "The host needs to be prompted"): stock restarts with the number of a player who is gone, and the game stands still at a seat nobody plays
	for(auto & [color, seat] : si->playerInfos)
	{
		if(seat.connectedPlayerIDs.empty() || vstd::contains_if(seat.connectedPlayerIDs, [this](PlayerConnectionID id) { return vstd::contains(playerNames, id); }))
			continue;
		const auto * state = gh->gameInfo().getPlayerState(color, false);
		if(!state || state->status != EPlayerStatus::INGAME)
			continue;
		seat.connectedPlayerIDs.clear(); // as for a player who drops (clientDisconnected)
		droppedSeats[color] = seat.name;
		logNetwork->info("S611: seat %s ('%s') starts without its player: the host is asked whether it waits or the computer plays it", color.toString(), seat.name);
		SeatDropped ask;
		ask.player = color;
		ask.name = seat.name;
		sendPack(ask, hostClientId);
	}
}

void CVCMIServer::prepareToRestart()
{
	if(getState() != EServerState::GAMEPLAY)
	{
		assert(0);
		return;
	}

	setState(EServerState::LOBBY);
	if (si->campState)
	{
		assert(si->campState->currentScenario().has_value());
		campaignMap = si->campState->currentScenario().value_or(CampaignScenarioID(0));
		campaignBonus = si->campState->getBonusID(campaignMap).value_or(-1);
	}

	for(auto activeConnection : activeConnections)
		activeConnection->enterLobbyConnectionMode();

	droppedSeats.clear(); // S611: they waited in the game that ends here
	battleStandIns.clear();
	gh = nullptr;
}

void CVCMIServer::nameComputerSeats()
{
	// S323 (K, November 17th: "computers should get their ai-type for their name in game (color will infer the rest), but their ai type would at
	// least be better than generic "Computer""): each computer seat is named after its adventure AI, the seat's own choice or the launcher's
	// default for an ally or an enemy of the humans, as the host's client picks it (CClient::aiNameForPlayer). Stock names them all
	// "Computer" (allTexts[468], setPlayerConnectedId); every place that draws a player's name reads this one
	const auto shown = [](const std::string & ai) -> std::string
	{
		if(ai == "Nullkiller")
			return "Nullkiller 1";
		if(ai == "Nullkiller2")
			return "Nullkiller 2";
		return ai;
	};
	std::set<TeamID> humanTeams;
	for(const auto & [color, seat] : si->playerInfos)
		if(seat.isControlledByHuman() && mi && mi->mapHeader && color.getNum() < static_cast<int>(mi->mapHeader->players.size()))
			humanTeams.insert(mi->mapHeader->players[color.getNum()].team);
	for(auto & [color, seat] : si->playerInfos)
	{
		// S611: a seat that waits for the player who dropped is nobody's yet and keeps that player's name
		if(!seat.isControlledByAI() || droppedSeats.count(color) || seat.inactive) // S751: nor is an inactive one a computer's
			continue;
		const bool allied = mi && mi->mapHeader && color.getNum() < static_cast<int>(mi->mapHeader->players.size())
			&& mi->mapHeader->players[color.getNum()].team != TeamID::NO_TEAM && humanTeams.count(mi->mapHeader->players[color.getNum()].team);
		// the one that really plays: an AI that cannot load is replaced by VCMI's own, and the seat is named after that one
		const std::string ai = CDynLibHandler::computerSeatAI(seat, allied);
		if(!ai.empty())
			seat.name = shown(ai);
		logNetwork->info("S323: the computer seat %s is named %s", color.toString(), seat.name);
	}
}

// DMB (S764P, the Opus Reviewer): what went wrong is told to everybody, and a path in it has the host's Windows user name: only the names of the files stay. The log and the report have it whole
// a plain loop: std::regex throws on a line of about 600 characters, and nobody catches that in prepareToStartGame (his K1)
static std::string withoutFolders(const std::string & text)
{
	const auto slash = [](char c) { return c == '\\' || c == '/'; };
	std::string result;
	for(size_t i = 0; i < text.size();)
	{
		const char before = i ? text[i - 1] : ' ';
		const bool drive = i + 2 < text.size() && std::isalpha(static_cast<unsigned char>(text[i])) && text[i + 1] == ':' && slash(text[i + 2])
			&& !std::isalnum(static_cast<unsigned char>(before)) && before != '_';
		const bool share = text.compare(i, 2, "\\\\") == 0;
		const bool other = text[i] == '/' && std::string(" \t\r\n'\"(").find(before) != std::string::npos;
		size_t after = std::string::npos; // the place behind the last folder
		if(drive || share)
		{
			after = i + (drive ? 3 : 2);
			for(size_t k = after; k < text.size() && std::string(":*?\"<>|\n").find(text[k]) == std::string::npos; ++k)
				if(slash(text[k]))
					after = k + 1;
		}
		else if(other)
			for(size_t k = i + 1; k < text.size() && std::string("\n'\"").find(text[k]) == std::string::npos; ++k)
				if(text[k] == '/')
					after = k + 1;
		if(after == std::string::npos)
			result += text[i++];
		else
			i = after;
	}
	return result;
}

bool CVCMIServer::prepareToStartGame()
{
	gameEnded = false; // DMB (S170): a new or restarted game
	droppedSeats.clear();
	battleStandIns.clear();
	Load::ProgressAccumulator progressTracking;
	Load::Progress current(1);
	progressTracking.include(current);

	auto progressTrackingThread = std::thread([this, &progressTracking]()
	{
		setThreadName("progressTrackingThread");
		auto currentProgress = std::numeric_limits<Load::Type>::max();
		std::string currentPhase;

		while(!progressTracking.finished())
		{
			// DMB: and what a map generator making the map says it is doing (MapGenerators::Phase)
			const std::string phase = MapGenerators::currentPhase().text;
			if(progressTracking.get() != currentProgress || phase != currentPhase)
			{
				//FIXME: UNGUARDED MULTITHREADED ACCESS!!!
				currentProgress = progressTracking.get();
				currentPhase = phase;
				LobbyLoadProgress loadProgress;
				loadProgress.progress = currentProgress;
				loadProgress.phase = currentPhase;
				announcePack(loadProgress);
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
		//send final progress
		LobbyLoadProgress loadProgress;
		loadProgress.progress = std::numeric_limits<Load::Type>::max();
		announcePack(loadProgress);
	});

	auto newGH = std::make_shared<CGameHandler>(*this);
	bool started = false;
	try
	{
		switch(si->mode)
		{
		case EStartMode::CAMPAIGN:
			logNetwork->info("Preparing to start new campaign");
			si->startTime = std::time(nullptr);
			si->fileURI = mi->fileURI;
			si->campState->setCurrentMap(campaignMap);
			si->campState->setCurrentMapBonus(campaignBonus);
			newGH->init(si.get(), progressTracking);	// may throw
			started = true;
			break;
		case EStartMode::NEW_GAME:
			logNetwork->info("Preparing to start new game");
			si->startTime = std::time(nullptr);
			si->fileURI = mi->fileURI;
			nameComputerSeats();
			newGH->init(si.get(), progressTracking);	// may throw
			started = true;
			break;

		case EStartMode::LOAD_GAME:
			logNetwork->info("Preparing to start loaded game");
			for(auto & seat : si->playerInfos)
				if(seat.second.isControlledByHuman())
					seat.second.inactive = false; // S751: somebody took it in the lobby
			if(!si->campState)
				nameComputerSeats(); // the lobby named them all "Computer" again (updateStartInfoOnMapChange), and the AIs here may not be the save's
			if(loadSavedGame(*newGH, *si))
				started = true;
			break;
		default:
			logNetwork->error("Wrong mode in StartInfo!");
			assert(0);
			break;
		}
	}
	catch(const ModIncompatibility & e)
	{
		logGlobal->error("Failed to launch game: %s", e.what());
		announceMessage(e.getFullErrorMsg());
	}
	catch(const MapGenerators::Cancelled & e)
	{
		// S699: the host pressed Cancel on the loading screen (or the server is shutting down): not a failure, so no report is sent; every player is
		// told, and the lobby stays as it was
		logGlobal->info("Game start cancelled: %s", e.what());
		announceMessage(MetaString::createFromTextID("vcmi.dmb.mapGenerator.cancelled"));
	}
	catch(const IdentifierResolutionException & e)
	{
		logGlobal->error("Failed to launch game: %s", e.what());
		MetaString errorMsg;
		errorMsg.appendTextID("vcmi.server.errors.campOrMapFile.unknownEntity");
		errorMsg.replaceRawString(e.identifierName);
		announceMessage(errorMsg);
	}
	catch(const std::exception & e)
	{
		logGlobal->error("Failed to launch game: %s", e.what());
		DmbIssueReport::send("game-start-failed", std::string("The game could not start (a map generator failure is reported here too): ") + e.what());
		auto str = MetaString::createFromTextID("vcmi.broadcast.failedLoadGame");
		str.appendRawString(":\n");
		str.appendRawString(withoutFolders(e.what()));
		announceMessage(str);
	}
	current.finish();
	progressTrackingThread.join();

	if (!started)
		return false;

	// prevent loading or starting game where human player is not present on map
	// actual bug might be someplace else, from more likely to less likely:
	// a) RMG bug that fails to place player on map
	// b) this is saved game and player picked already eliminated player
	// c) corrupted map with invalid player
	movedAtLoad.clear();
	if(si->mode == EStartMode::LOAD_GAME && !seatPeopleOfLoadedGame(*newGH->gs))
		return false;
	for (const auto & [color, info] : si->playerInfos)
	{
		if (!info.isControlledByHuman())
			continue;
		const auto * ps = newGH->gameInfo().getPlayerState(color, false);
		if (!ps || (ps->checkVanquished() && si->mode != EStartMode::LOAD_GAME))
		{
			logGlobal->error("Human player %s has no heroes and no towns! Aborting game start!", color.toString());
			announceMessage(MetaString::createFromTextID("vcmi.broadcast.failedLoadGame"));
			return false;
		}
	}

	// DMB (K, October 24th: a random map made with two human allies and no other player announced the victory on day 1): a new game whose players are all
	// in one team has nothing to win, so it does not start; every player in the lobby is told, and the lobby stays as it was. A loaded game starts as stock.
	if(si->mode == EStartMode::NEW_GAME)
	{
		std::set<TeamID> teams;
		for(const auto & [color, state] : newGH->gameState().players)
			if(color.isValidPlayer() && !state.checkVanquished())
				teams.insert(state.team);
		if(teams.size() == 1)
		{
			logGlobal->error("Every player on the map is in one team; the game is not started");
			announceMessage("All players are allies, so there is nothing to win. Put a player on another team (or add a computer player on another team), then start again.");
			return false;
		}
	}

	gh = std::move(newGH);

	if(lobbyProcessor)
		lobbyProcessor->sendGameStarted();

	return true;
}

bool CVCMIServer::seatPeopleOfLoadedGame(CGameState & loaded)
{
	// the server's own people only: a seat can have the number of somebody who is gone (a quick load)
	const auto person = [this](const PlayerSettings & seat)
	{
		for(const auto & id : seat.connectedPlayerIDs)
			if(playerNames.count(id))
				return id;
		return PlayerConnectionID::PLAYER_AI;
	};
	const auto isOut = [&loaded](const PlayerColor & seat)
	{
		const auto found = loaded.players.find(seat);
		return found != loaded.players.end() && found->second.checkVanquished();
	};

	std::map<PlayerConnectionID, PlayerColor> sitting;
	std::optional<PlayerColor> beaten;
	for(const auto & [color, seat] : si->playerInfos)
	{
		const PlayerConnectionID id = person(seat);
		if(id == PlayerConnectionID::PLAYER_AI)
			continue;
		sitting.emplace(id, color);
		if(isOut(color))
			beaten = color;
	}
	if(!beaten)
		return true; // the seats stay as the lobby has them

	// after a quick load everybody sits where they sat; the file picked in the lobby can be another and older one
	const auto * save = mi && mi->fileURI == si->mapname ? mi->scenarioOptionsOfSave.get() : nullptr;
	if(save)
	{
		const auto nameInSave = [save](const PlayerColor & seat)
		{
			const auto found = save->playerInfos.find(seat);
			return found == save->playerInfos.end() || found->second.connectedPlayerIDs.empty() ? std::string() : found->second.name;
		};
		const auto nameOf = [this](PlayerConnectionID id) { return playerNames.at(id).name; };

		// The lobby seats people by the order of the colours, so anybody can be on somebody else's seat: each gets the seat that has their name in the save.
		// Whoever is on it already stays; a seat still in the game comes before a beaten one
		std::map<PlayerColor, PlayerConnectionID> seated;
		std::set<PlayerConnectionID> placed;
		const auto place = [&seated, &placed](PlayerConnectionID id, const PlayerColor & seat)
		{
			seated.emplace(seat, id);
			placed.insert(id);
		};
		for(const auto & [id, color] : sitting)
			if(nameInSave(color) == nameOf(id))
				place(id, color);
		for(const bool out : {false, true})
			for(const auto & [id, color] : sitting)
				for(const auto & [seat, info] : si->playerInfos)
					if(!placed.count(id) && !seated.count(seat) && !info.inactive && isOut(seat) == out && nameInSave(seat) == nameOf(id))
						place(id, seat);
		// somebody whose name is on no seat stays; somebody whose seat was another's takes one that is left
		for(const auto & [id, color] : sitting)
			if(!placed.count(id) && !seated.count(color))
				place(id, color);
		for(const auto & [id, color] : sitting)
		{
			for(const auto & [seat, info] : si->playerInfos)
				if(!placed.count(id) && !seated.count(seat) && !info.inactive && !nameInSave(seat).empty() && !isOut(seat))
					place(id, seat);
			for(const auto & [other, seat] : sitting)
				if(!placed.count(id) && !seated.count(seat))
					place(id, seat);
		}

		// Nobody is told they are beaten on a guess: with a seat still in the game that its own player does not have, somebody on a beaten seat has to be
		// surely its player, by a name that is not also that seat's
		for(const auto & [seat, id] : seated)
		{
			if(!isOut(seat))
				continue;
			for(const auto & [open, info] : si->playerInfos)
			{
				const std::string owner = nameInSave(open);
				const auto holder = seated.find(open);
				if(owner.empty() || isOut(open) || info.inactive || (holder != seated.end() && nameOf(holder->second) == owner))
					continue;
				if(nameInSave(seat) == nameOf(id) && owner != nameOf(id))
					continue;
				logGlobal->error("It is not clear who plays which seat of the loaded game; it is not started");
				announceMessage(DmbSeatColours::name(seat) + " is out of the game, and it is not clear which seat is whose. Click the seats in the list until each player has their own, then press Begin.");
				return false;
			}
		}

		bool moved = false;
		for(const auto & [seat, id] : seated)
			moved = moved || sitting.at(id) != seat;
		if(moved)
		{
			for(const auto & [id, color] : sitting)
			{
				auto & left = si->playerInfos.at(color);
				left.connectedPlayerIDs.clear();
				left.name = nameInSave(color);
			}
			for(const auto & [seat, id] : seated)
			{
				setPlayerConnectedId(si->playerInfos.at(seat), id);
				if(sitting.at(id) != seat)
				{
					logGlobal->info("'%s' is given their seat %s", nameOf(id), seat.toString());
					movedAtLoad.push_back(nameOf(id) + " plays " + DmbSeatColours::name(seat) + ".");
				}
			}
			loaded.updateOnLoad(*si);
		}
	}

	for(const auto & [color, seat] : si->playerInfos)
		if(person(seat) != PlayerConnectionID::PLAYER_AI && !isOut(color))
			return true; // somebody plays: whoever sits on a beaten seat hears so, and the host watches
	logGlobal->error("Nobody here has a seat that is still in the loaded game; it is not started");
	announceMessage(DmbSeatColours::name(*beaten) + " is out of the game, and nobody here has a seat that is still in it. Click a seat in the list to give it to a player, then press Begin.");
	return false;
}

void CVCMIServer::tellSeatsThatAreOut()
{
	for(const auto & [color, seat] : si->playerInfos)
		for(const auto & id : seat.connectedPlayerIDs)
		{
			const auto here = playerNames.find(id);
			if(here == playerNames.end())
				continue;
			for(const auto & pack : gh->endOfGameFor(color))
				for(const auto & connection : activeConnections)
					if(connection->connectionID == here->second.connection)
						connection->sendPack(*pack);
		}
	for(const auto & line : movedAtLoad)
		gh->playerMessages->broadcastSystemMessage(MetaString::createFromRawString(line));
	movedAtLoad.clear();
}

void CVCMIServer::startGameImmediately()
{
	for(auto activeConnection : activeConnections)
		activeConnection->setCallback(gh->gameInfo());

	for(auto activeConnection : activeConnections)
	{
		auto players = getAllClientPlayers(activeConnection->connectionID);
		std::stringstream sbuffer;
		sbuffer << "Connection " << static_cast<int>(activeConnection->connectionID) << " will handle " << players.size() << " player: ";
		for (PlayerColor color : players)
			sbuffer << color << " ";

		logGlobal->info(sbuffer.str());
	}

	gh->start(si->mode == EStartMode::LOAD_GAME);
	setState(EServerState::GAMEPLAY);
	lastTimerUpdateTime = gameplayStartTime = std::chrono::steady_clock::now();
	onTimer();

	multiplayerWelcomeMessage();
	askAboutSeatsWithoutPlayer();
	forgetSeatsOfOtherGames();
	if(si->mode == EStartMode::LOAD_GAME)
		tellSeatsThatAreOut();
}

void CVCMIServer::forgetSeatsOfOtherGames()
{
	// DMB (Q1225B, the Opus Reviewer): the kept seats outlived their game: with another map or save begun meanwhile, a player who came back was given a seat somebody else has
	for(auto kept = rejoinSeats.begin(); kept != rejoinSeats.end();)
	{
		vstd::erase_if(kept->second, [this, &kept](const PlayerColor & seat)
		{
			const auto waiting = droppedSeats.find(seat);
			return waiting == droppedSeats.end() || waiting->second != rejoinSeatNames[kept->first][seat];
		});
		if(!kept->second.empty())
		{
			++kept;
			continue;
		}
		logNetwork->info("A player who left an earlier game has no seat in this one: nothing is kept for them anymore");
		rejoinSeatNames.erase(kept->first);
		kept = rejoinSeats.erase(kept);
	}
}

void CVCMIServer::onDisconnected(const std::shared_ptr<INetworkConnection> & connection, const std::string & errorMessage)
{
	logNetwork->error("Network error receiving a pack. Connection has been closed");
	// DMB: a connection that ends with an error (not the plain end of file of a player leaving) is reported; the guest's own client reports its side
	if(!errorMessage.empty() && errorMessage.find("End of file") == std::string::npos)
		DmbIssueReport::send("connection-lost", "The server lost a client's connection: " + errorMessage);

	std::shared_ptr<GameConnection> c = findConnection(connection);

	// DMB: a connection that was waiting to come back and is gone
	pendingRejoin.erase(std::remove_if(pendingRejoin.begin(), pendingRejoin.end(), [&](const auto & each) { return each.connection->isMyConnection(connection); }), pendingRejoin.end());

	// player may have already disconnected via clientDisconnected call
	if (c)
	{
		LobbyClientDisconnected lcd;
		lcd.clientId = c->connectionID;
		handleReceivedPack(c, lcd);
	}
}

void CVCMIServer::handleReceivedPack(std::shared_ptr<GameConnection> connection, CPackForLobby & pack)
{
	ClientPermissionsCheckerNetPackVisitor checker(*this, connection);
	pack.visit(checker);

	if(checker.getResult())
	{
		ApplyOnServerNetPackVisitor applier(*this, connection);
		pack.visit(applier);
		if (applier.getResult())
		{
			if(const auto * gui = dynamic_cast<LobbyGuiAction *>(&pack))
			{
				lastGuiAction = std::make_shared<LobbyGuiAction>(*gui);
				if(gui->action == LobbyGuiAction::OPEN_GENERATOR && !gui->state.empty())
					lastGeneratorAction = lastGuiAction;
				else if(gui->action == LobbyGuiAction::OPEN_RANDOM_MAP_OPTIONS)
					lastGeneratorAction.reset(); // the host is on VCMI's own random map page: a late guest must not be told it is on a generator's
			}
			announcePack(pack);
		}
	}
}

void CVCMIServer::replayLobbyView(GameConnectionID clientId)
{
	if(!lastGuiAction)
		return;
	for(const auto & connection : activeConnections)
		if(connection->connectionID == clientId)
		{
			// the generator's settings first (a guest applies them when it has the tab), then the page the host is on now
			if(lastGeneratorAction && lastGeneratorAction != lastGuiAction)
				connection->sendPack(*lastGeneratorAction);
			connection->sendPack(*lastGuiAction);
		}
}

void CVCMIServer::announcePack(CPackForLobby & pack)
{
	for(auto activeConnection : activeConnections)
	{
		// FIXME: we need to avoid sending something to client that not yet get answer for LobbyClientConnected
		// Until UUID set we only pass LobbyClientConnected to this client
		//if(c->uuid == uuid && !dynamic_cast<LobbyClientConnected *>(pack.get()))
		//	continue;
		activeConnection->sendPack(pack);
	}

	ApplyOnServerAfterAnnounceNetPackVisitor applier(*this);
	pack.visit(applier);
}

void CVCMIServer::announceMessage(const MetaString & txt)
{
	logNetwork->info("Show message: %s", txt.toString());
	LobbyShowMessage cm;
	cm.message = txt;
	announcePack(cm);
}

void CVCMIServer::announceMessage(const std::string & txt)
{
	MetaString str;
	str.appendRawString(txt);
	announceMessage(str);
}

void CVCMIServer::announceTxt(const MetaString & txt, const std::string & playerName)
{
	logNetwork->info("%s says: %s", playerName, txt.toString());
	LobbyChatMessage cm;
	cm.playerName = playerName;
	cm.message = txt;
	announcePack(cm);
}

void CVCMIServer::announceTxt(const std::string & txt, const std::string & playerName)
{
	MetaString str;
	str.appendRawString(txt);
	announceTxt(str, playerName);
}

bool CVCMIServer::passHost(GameConnectionID toConnectionId)
{
	for(auto activeConnection : activeConnections)
	{
		if(isClientHost(activeConnection->connectionID))
			continue;
		if(activeConnection->connectionID != toConnectionId)
			continue;

		hostClientId = activeConnection->connectionID;
		announceTxt(boost::str(boost::format("Pass host to connection %d") % static_cast<int>(toConnectionId)));
		return true;
	}
	return false;
}

void CVCMIServer::clientConnected(std::shared_ptr<GameConnection> c, std::vector<std::string> & names, const std::string & uuid, EStartMode mode)
{
	assert(getState() == EServerState::LOBBY);

	c->connectionID = currentClientId;
	currentClientId = vstd::next(currentClientId, 1);
	c->uuid = uuid;

	if(hostClientId == GameConnectionID::INVALID)
	{
		hostClientId = c->connectionID;
		si->mode = mode;
	}

	logNetwork->info("Connection with client %d established. UUID: %s", static_cast<int>(c->connectionID), c->uuid);

	for(auto & name : names)
	{
		logNetwork->info("Client %d player: %s", static_cast<int>(c->connectionID), name);
		PlayerConnectionID id = currentPlayerId;
		currentPlayerId = vstd::next(currentPlayerId, 1);

		ClientPlayer cp;
		cp.connection = c->connectionID;
		cp.name = name;
		playerNames.try_emplace(id, cp);
		logNetwork->info("Player joined lobby: name='%s', playerId=%d, connectionId=%d", name, static_cast<int>(id), static_cast<int>(c->connectionID));
		MetaString joinMessage;
		joinMessage.appendTextID("vcmi.lobby.system.playerJoined");
		joinMessage.replaceRawString(name);
		announceTxt(joinMessage);

		//put new player in first slot with AI
		for(auto & elem : si->playerInfos)
		{
			if(elem.second.isControlledByAI() && !elem.second.compOnly)
			{
				setPlayerConnectedId(elem.second, id);
				break;
			}
		}
	}
}

void CVCMIServer::clientDisconnected(std::shared_ptr<GameConnection> connection)
{
	assert(vstd::contains(activeConnections, connection));
	logGlobal->trace("Received disconnection request");
	// DMB (K, October 31st): the seats this connection plays, taken before its players are erased below: an AI takes them over from the host's client
	const auto seatsOfLeaver = getAllClientPlayers(connection->connectionID);
	seatOffers.erase(connection->connectionID); // S009
	// DMB: the seats this connection had are kept for its client session to come back to (setting server.allowRejoin); the host never comes back (the server ends with it)
	const auto secretOfConnection = connectionSecrets.find(connection->connectionID);
	if(secretOfConnection != connectionSecrets.end())
	{
		const auto seats = getAllClientPlayers(connection->connectionID);
		if(rejoinOpen() && connection->connectionID != hostClientId && !seats.empty())
		{
			rejoinSeats[secretOfConnection->second] = std::vector<PlayerColor>(seats.begin(), seats.end());
			auto & names = rejoinSeatNames[secretOfConnection->second];
			names.clear();
			// the name of the game's first start: a restart asks for the seat by it (startInfoForRestart), and the one of now can be another (a save begun under other names)
			const auto & atStart = gh->gameState().getInitialStartInfo()->playerInfos;
			for(const auto & seat : seats)
				if(const auto first = atStart.find(seat); first != atStart.end())
					names[seat] = first->second.name;
		}
		logNetwork->info("Connection %d had a rejoin secret; %d seat(s) kept for it (door open %d)", static_cast<int>(connection->connectionID), static_cast<int>(seats.size()), rejoinOpen());
		connectionSecrets.erase(secretOfConnection);
	}
	vstd::erase(activeConnections, connection);

	std::vector<PlayerConnectionID> disconnectedPlayerIds;
	std::string leaverName; // S611: named in the host's question
	for(const auto & playerEntry : playerNames)
	{
		if(playerEntry.second.connection != connection->connectionID)
			continue;

		disconnectedPlayerIds.push_back(playerEntry.first);
		if(leaverName.empty())
			leaverName = playerEntry.second.name;
		logNetwork->info("Player disconnected from lobby: name='%s', connectionId=%d", playerEntry.second.name, static_cast<int>(connection->connectionID));
		MetaString disconnectMessage;
		disconnectMessage.appendTextID("vcmi.lobby.system.playerDisconnected");
		disconnectMessage.replaceRawString(playerEntry.second.name);
		announceTxt(disconnectMessage);
	}

	if(disconnectedPlayerIds.empty())
		logNetwork->info("Connection %d disconnected from lobby with no mapped player names", static_cast<int>(connection->connectionID));

	if(activeConnections.empty() || hostClientId == connection->connectionID)
	{
		setState(EServerState::SHUTDOWN);
		return;
	}

	if(gh && getState() == EServerState::GAMEPLAY)
	{
		gh->handleClientDisconnection(connection->connectionID, disconnectedPlayerIds);
	}

	for(const auto & playerId : disconnectedPlayerIds)
	{
		playerNames.erase(playerId);
		watching.erase(playerId);
	}

	for(auto & playerInfoEntry : si->playerInfos)
	{
		auto & connectedPlayerIDs = playerInfoEntry.second.connectedPlayerIDs;
		for(const auto & playerId : disconnectedPlayerIds)
			connectedPlayerIDs.erase(playerId);
	}

	// the seats with no player now read as AI seats (the host is credited with them); the host's client makes the AI and the turn is given to it
	if(gh && getState() == EServerState::GAMEPLAY)
	{
		bool asked = false;
		for(const PlayerColor & seat : seatsOfLeaver)
		{
			if(!seat.isValidPlayer())
				continue;
			const auto * state = gh->gameInfo().getPlayerState(seat, false);
			if(!state || state->status != EPlayerStatus::INGAME)
				continue;
			// S611 (K, November 28th: "BUT THE AI PLAYED A TURN FOR EACH OF US AND NOW WE HAVE TO RESTART ANYWAY", then "The host needs to be prompted"):
			// the computer no longer takes the seat at once. The seat waits with no player, as in stock 1.7.5, and the host is asked: wait for the
			// player, or let the computer play it (S013's takeover). Nothing decides for the host; the question comes again with !waiting
			droppedSeats[seat] = leaverName;
			SeatDropped ask;
			ask.player = seat;
			ask.name = leaverName;
			ask.inBattle = gh->gameState().getBattle(seat) != nullptr;
			logNetwork->info("S611: seat %s ('%s') has no player: the host is asked whether it waits or the computer plays it", seat.toString(), leaverName);
			sendPack(ask, hostClientId);
			asked = true;
		}
		// a watcher or a beaten player left: there is no question, and the line above goes to the lobby's chat, which a running game does not show
		if(!asked && !gameEnded && !leaverName.empty())
			tellHost(MetaString::createFromRawString(leaverName + " left the game."));
		updateBattleStandIns(true); // the host's question says it
	}
}

void CVCMIServer::updateBattleStandIns(bool justDropped)
{
	// S611: a seat that waits for its player still has battles: the one the player dropped in, or one a neighbour starts. With nobody to make its moves the
	// battle stood still, and so did everybody in it; and the player could not come back either, since nobody is let in while a battle goes on (S619).
	// The host's stand-in (S239) fights it, answers what the battle asks (a level gained, a prize to choose) and leaves the seat again. It gets no turn: K,
	// November 28th: "BUT THE AI PLAYED A TURN FOR EACH OF US"
	if(!gh || getState() != EServerState::GAMEPLAY)
		return;
	auto nobodysSeats = droppedSeats;
	for(const auto & [seat, info] : si->playerInfos)
		if(info.inactive)
			nobodysSeats.emplace(seat, info.name); // S751: a neighbour can attack an inactive seat too
	for(const auto & [seat, name] : nobodysSeats)
	{
		const bool fights = gh->gameState().getBattle(seat) != nullptr;
		const auto * state = gh->gameInfo().getPlayerState(seat, false);
		if(fights && !battleStandIns.count(seat))
		{
			logNetwork->info("S611: seat %s ('%s') waits for its player and is in a battle: the host's stand-in fights it", seat.toString(), name);
			battleStandIns.insert(seat);
			seatsHandedBack.erase(seat);
			AiTakeOver fight;
			fight.player = seat;
			fight.battleOnly = true;
			sendPack(fight, hostClientId);
			if(!justDropped && droppedSeats.count(seat))
				tellHost(MetaString::createFromRawString(name + " is attacked while away. The computer fights that battle for them."));
		}
		else if(!fights && battleStandIns.count(seat) && (!gh->owesAnswer(seat) || !state || state->status != EPlayerStatus::INGAME))
		{
			logNetwork->info("S611: the battle of seat %s is over: the stand-in leaves it, the seat waits for '%s' again", seat.toString(), name);
			battleStandIns.erase(seat);
			seatsHandedBack.insert(seat); // a request it sent before it heard of this is refused without a message (S236)
			AiTakeOver leave;
			leave.player = seat;
			leave.take = false;
			sendPack(leave, hostClientId);
		}
	}
}

void CVCMIServer::makeSeatInactive(const std::shared_ptr<GameConnection> & host, const PlayerColor & seat)
{
	// S751 (K, December 24th: "oh! and there should also be an option to let the seat go cold/inactive (no ai or player)")
	const auto info = si->playerInfos.find(seat);
	const auto plays = [this](const PlayerColor & which)
	{
		const auto * state = gh->gameInfo().getPlayerState(which, false);
		return state && state->status == EPlayerStatus::INGAME;
	};
	if(info == si->playerInfos.end() || !plays(seat) || !info->second.connectedPlayerIDs.empty() || info->second.inactive)
	{
		logNetwork->info("S751: seat %s cannot be made inactive now", seat.toString());
		return;
	}
	const bool somebodyGoesOn = std::any_of(si->playerInfos.begin(), si->playerInfos.end(), [&](const auto & other)
	{
		return other.first != seat && plays(other.first) && !other.second.inactive && !droppedSeats.count(other.first);
	});
	if(!somebodyGoesOn)
	{
		logNetwork->info("S751: seat %s stays as it is, nobody else would be left to play", seat.toString());
		tellOne(host, MetaString::createFromTextID("vcmi.dmb.inactiveSeat.last"));
		return;
	}
	const bool waited = droppedSeats.erase(seat) != 0;
	if(waited)
	{
		SeatDropped done;
		done.player = seat;
		done.back = true;
		sendPack(done, hostClientId);
	}
	info->second.inactive = true;
	// the running game's own start info keeps the seat's rules (its income, its timer) for whoever plays it next, as in computerTakesSeat
	SeatPlayerChanged changed;
	const auto & playing = gh->gameState().getStartInfo()->playerInfos;
	const auto known = playing.find(seat);
	changed.settings = known != playing.end() ? known->second : info->second;
	changed.settings.inactive = true;
	gh->sendAndApply(changed);
	if(!waited)
	{
		// the computer lets go: at once, also in the middle of its turn, or when the battle it is in is over (updateBattleStandIns)
		AiTakeOver letGo;
		letGo.player = seat;
		if(gh->gameState().getBattle(seat))
		{
			letGo.battleOnly = true;
			battleStandIns.insert(seat);
		}
		else
		{
			letGo.take = false;
			seatsHandedBack.insert(seat);
		}
		sendPack(letGo, hostClientId);
	}
	logNetwork->info("S751: seat %s ('%s') is inactive from now on", seat.toString(), info->second.name);
	MetaString told;
	told.appendTextID("vcmi.dmb.inactiveSeat.now");
	told.replaceRawString(DmbSeatColours::name(seat));
	gh->playerMessages->broadcastSystemMessage(told);
	updateAndPropagateLobbyState();
	settleInactiveSeats();
	gh->turnOrder->onSeatActivityChanged();
}

void CVCMIServer::wakeSeat(const PlayerColor & seat)
{
	if(!si->playerInfos[seat].inactive)
		return;
	si->playerInfos[seat].inactive = false;
	SeatPlayerChanged changed;
	changed.settings = gh->gameState().getStartInfo()->playerInfos.at(seat);
	changed.settings.inactive = false;
	gh->sendAndApply(changed);
	logNetwork->info("S751: seat %s is played again", seat.toString());
	gh->turnOrder->onSeatActivityChanged();
}

void CVCMIServer::settleInactiveSeats()
{
	if(!gh || getState() != EServerState::GAMEPLAY)
		return;
	std::vector<PlayerColor> seats;
	for(const auto & [seat, info] : si->playerInfos)
		if(info.inactive)
			seats.push_back(seat);
	for(const auto & seat : seats)
	{
		const auto * state = gh->gameInfo().getPlayerState(seat, false);
		if(!state || state->status != EPlayerStatus::INGAME || battleStandIns.count(seat) || gh->gameState().getBattle(seat))
			continue;
		for(int answered = 0; answered < 50; ++answered) // an answer can bring the next question (a second level); the rest waits for the next look
		{
			const auto top = gh->queries->topQuery(seat);
			if(!top || !top->endsByPlayerAnswer())
				break;
			logNetwork->info("S751: '%s' of the inactive seat %s is answered with the first choice", top->toString(), seat.toString());
			gh->queryReply(top->queryID, 0, seat);
		}
		if(gh->turnOrder->isPlayerMakingTurn(seat) && !gh->queries->topQuery(seat))
		{
			logNetwork->info("S751: the turn of the inactive seat %s ends", seat.toString());
			gh->turnOrder->onPlayerEndsTurn(seat);
		}
	}
}

void CVCMIServer::nobodyIsLeftToPlay()
{
	logNetwork->info("S751: only inactive seats are left: no new day begins until somebody plays");
	for(const auto & each : activeConnections)
		if(isClientHost(each->connectionID))
			tellOne(each, MetaString::createFromTextID("vcmi.dmb.inactiveSeat.nobody"));
}

void CVCMIServer::computerTakesSeat(const PlayerColor & seat)
{
	battleStandIns.erase(seat); // the same AI plays on (CClient::takeOverByAI)
	AiTakeOver takeOver;
	takeOver.player = seat;
	takeOver.take = true;
	logNetwork->info("Seat %s has no player: the host's AI takes it over", seat.toString());
	gh->onPlayerRejoined(seat); // its interface will say it is ready, and be given the turn if it is the seat's
	seatsHandedBack.erase(seat);
	sendPack(takeOver, hostClientId);
	// S009, S323: the lists name who plays the seat now, the computer's kind, and no longer the player who dropped
	nameComputerSeats();
	updateAndPropagateLobbyState();
	// the turn bars read the running game's own start info: the name alone is changed there, the seat's rules (its income, its timer) stay as they were
	const auto & playing = gh->gameState().getStartInfo()->playerInfos;
	if(const auto known = playing.find(seat); known != playing.end())
	{
		SeatPlayerChanged named;
		named.settings = known->second;
		named.settings.name = si->playerInfos[seat].name;
		gh->sendAndApply(named);
	}
}

void CVCMIServer::answerSeatDropped(const std::shared_ptr<GameConnection> & host, const SeatDroppedAnswer & answer)
{
	if(!isClientHost(host->connectionID) || !gh || getState() != EServerState::GAMEPLAY)
		return;
	if(answer.inactive)
	{
		makeSeatInactive(host, answer.player);
		return;
	}
	if(answer.computerPlays && si->isSeatInactive(answer.player))
	{
		wakeSeat(answer.player);
		computerTakesSeat(answer.player);
		return;
	}
	const auto waiting = droppedSeats.find(answer.player);
	if(waiting == droppedSeats.end())
	{
		logNetwork->info("S611: the host answered for seat %s, which no longer waits", answer.player.toString());
		return;
	}
	if(!answer.computerPlays)
	{
		logNetwork->info("S611: the host chose to wait for seat %s ('%s')", answer.player.toString(), waiting->second);
		return;
	}
	droppedSeats.erase(waiting);
	const auto * state = gh->gameInfo().getPlayerState(answer.player, false);
	if(!si->playerInfos[answer.player].connectedPlayerIDs.empty() || !state || state->status != EPlayerStatus::INGAME)
		return; // the player came back, or the seat is out of the game
	logNetwork->info("S611: the host lets the computer play seat %s", answer.player.toString());
	computerTakesSeat(answer.player);
	SeatDropped done;
	done.player = answer.player;
	done.back = true;
	sendPack(done, hostClientId);
}

void CVCMIServer::applyObserverControl(const std::shared_ptr<GameConnection> & from, const ObserverControl & control)
{
	// S704 (K, December 10th: "games are getting desynced with two players in spectator mode, the host can change the speed, but the other can't. theres no
	// sync of speed or pause state for observers, so that needs fixed"): an observer sets the pause, the steps and the speed, here, where the game holds its
	// requests (DmbObserverPause), and every connection is told what they are now, so every bar shows the same. A request that changes nothing is a bar
	// asking for the state as it is made (the start of the game, a player who joins later); anyone gets that answer
	if(!gh || getState() != EServerState::GAMEPLAY)
		return;
	observerHumanSeated = anyHumanSeated();
	const bool fromHost = isClientHost(from->connectionID);
	const bool mayPause = DmbObserverPause::mayPause(fromHost, observerHumanSeated);
	// S720 (K, December 22nd: "anyone can pause, but only the host can change the speed"): the two are decided apart, so a request that has both keeps the part it may
	const bool maySetSpeed = DmbObserverPause::maySetSpeed(fromHost);
	if(!mayPause && (control.pause >= 0 || control.steps > 0))
		logNetwork->info("S704: a pause or a step is refused: a person has a seat and the asker is not the host");
	if(!maySetSpeed && control.speed >= 0)
		logNetwork->info("S720: a change of the speed is refused: the asker is not the host");
	if(mayPause && control.pause >= 0)
	{
		DmbObserverPause::paused = control.pause != 0;
		if(!control.pause)
			DmbObserverPause::steps = 0;
	}
	if(mayPause && control.steps > 0 && DmbObserverPause::paused)
	{
		DmbObserverPause::steps += control.steps;
		DmbObserverPause::stepsTotal += control.steps;
	}
	if(maySetSpeed && control.speed >= 0)
		DmbObserverPause::speedMs = control.speed;
	sendObserverState();
	releaseHeldPacks();
}

void CVCMIServer::askAboutDroppedSeats()
{
	if(droppedSeats.empty())
	{
		tellHost(MetaString::createFromRawString("No seat is waiting for a player who dropped.")); // a client in a game drops a line of the lobby's chat
		return;
	}
	for(const auto & [seat, name] : droppedSeats)
	{
		SeatDropped ask;
		ask.player = seat;
		ask.name = name;
		ask.inBattle = gh && gh->gameState().getBattle(seat);
		logNetwork->info("S611: the host asked to be asked again about seat %s", seat.toString());
		sendPack(ask, hostClientId);
	}
}

void CVCMIServer::setPlayerConnectedId(PlayerSettings & pset, PlayerConnectionID player) const
{
	if(vstd::contains(playerNames, player))
		pset.name = playerNames.find(player)->second.name;
	else
		pset.name = LIBRARY->generaltexth->allTexts[468]; //Computer

	logGlobal->debug("Player color %d will be controlled from connection %d", pset.color, static_cast<int>(player));
	pset.connectedPlayerIDs.clear();
	if(player != PlayerConnectionID::PLAYER_AI)
		pset.connectedPlayerIDs.insert(player);
}

void CVCMIServer::updateStartInfoOnMapChange(std::shared_ptr<CMapInfo> mapInfo, std::shared_ptr<CMapGenOptions> mapGenOpts)
{
	mi = mapInfo;
	if(!mi)
		return;

	auto namesIt = playerNames.cbegin();
	// DMB (K, October 8th): a random map whose settings change keeps the players' own choices (town, hero, bonus, handicap,
	// who sits where); only a choice the new map cannot hold is reset, with a message saying which
	const auto previousInfos = si->playerInfos;
	const bool keepChoices = si->mode == EStartMode::NEW_GAME && si->mapGenOptions && mi->isRandomMap && mapGenOpts && !previousInfos.empty();
	// DMB (S627, K, November 29th: "Also, the advanced settings (seat settings) need to persist until the map generation settings are significantly
	// changed"): a seat keeps its Seat Settings (the handicap with its team, the colour it is drawn in, its own AI, tier and thoughts) through a
	// change of the generator's settings; a change of the player count, the template or the map size resets them, and the chat says so
	const bool seatSettingsReset = keepChoices
		&& (si->mapGenOptions->getHumanOrCpuPlayerCount() != mapGenOpts->getHumanOrCpuPlayerCount()
			|| si->mapGenOptions->getCompOnlyPlayerCount() != mapGenOpts->getCompOnlyPlayerCount()
			|| si->mapGenOptions->getMapTemplate() != mapGenOpts->getMapTemplate()
			|| si->mapGenOptions->getWidth() != mapGenOpts->getWidth()
			|| si->mapGenOptions->getHeight() != mapGenOpts->getHeight()
			|| si->mapGenOptions->getLevels() != mapGenOpts->getLevels());
	std::vector<PlayerColor> resetSeatSettings;
	std::vector<PlayerColor> resetTown;
	std::vector<PlayerColor> resetHero;
	std::vector<PlayerColor> removedSeats;
	// S322 (K, November 17th: "moving to some of the mapgen menus puts me back in the redslot after removing myself"): a player who left the seat to
	// watch gets none from another map or save; every change of the generator's settings sends the map again, and this seated every connected player in the
	// first free human seat. Q1225A: with a scenario too, so that two players and a watcher can go to a map for two and the two have the seats
	const auto nextSeatable = [&]()
	{
		while(namesIt != playerNames.cend() && watching.count(namesIt->first))
			++namesIt;
	};
	si->playerInfos.clear();
	if(mi->scenarioOptionsOfSave)
	{
		si = CMemorySerializer::deepCopy(*mi->scenarioOptionsOfSave);
		si->mode = EStartMode::LOAD_GAME;
		if(si->campState)
			campaignMap = si->campState->currentScenario().value();

		// S751: the people here get the seats that are played first, and one nobody played only if somebody is left over; otherwise it stays inactive
		for(auto & ps : si->playerInfos)
		{
			if(ps.second.inactive)
				continue;
			nextSeatable();
			if(!ps.second.compOnly && ps.second.connectedPlayerIDs.size() && namesIt != playerNames.cend())
			{
				setPlayerConnectedId(ps.second, namesIt++->first);
			}
			else
			{
				setPlayerConnectedId(ps.second, PlayerConnectionID::PLAYER_AI);
			}
		}
		for(auto & ps : si->playerInfos)
		{
			if(!ps.second.inactive)
				continue;
			const bool hadPerson = !ps.second.compOnly && !ps.second.connectedPlayerIDs.empty();
			ps.second.connectedPlayerIDs.clear();
			nextSeatable();
			if(hadPerson && namesIt != playerNames.cend())
				setPlayerConnectedId(ps.second, namesIt++->first);
		}
	}
	else if(si->mode == EStartMode::NEW_GAME || si->mode == EStartMode::CAMPAIGN)
	{
		if(mi->campaign)
			return;

		for(int i = 0; i < mi->mapHeader->players.size(); i++)
		{
			const PlayerInfo & pinfo = mi->mapHeader->players[i];

			//neither computer nor human can play - no player
			if(!(pinfo.canHumanPlay || pinfo.canComputerPlay))
				continue;

			PlayerSettings & pset = si->playerInfos[PlayerColor(i)];
			pset.color = PlayerColor(i);
			nextSeatable();
			if(pinfo.canHumanPlay && namesIt != playerNames.cend())
			{
				setPlayerConnectedId(pset, namesIt++->first);
			}
			else
			{
				setPlayerConnectedId(pset, PlayerConnectionID::PLAYER_AI);
				if(!pinfo.canHumanPlay)
				{
					pset.compOnly = true;
				}
			}

			pset.castle = pinfo.defaultCastle();
			pset.hero = pinfo.defaultHero();

			if(pset.hero != HeroTypeID::RANDOM && pinfo.hasCustomMainHero())
			{
				pset.hero = pinfo.mainCustomHeroId;
				pset.heroNameTextId = pinfo.mainCustomHeroNameTextId;
				pset.heroPortrait = pinfo.mainCustomHeroPortrait;
			}

			const auto previous = previousInfos.find(pset.color);
			if(keepChoices && previous != previousInfos.end() && !pinfo.hasCustomMainHero())
			{
				const PlayerSettings & before = previous->second;
				const bool townChosen = before.castle != FactionID::RANDOM && before.castle != FactionID::NONE;
				const bool townFits = before.castle == FactionID::RANDOM ? pinfo.isFactionRandom : pinfo.allowedFactions.count(before.castle) > 0;
				if(townFits && before.castle != FactionID::NONE)
					pset.castle = before.castle;
				else if(townChosen)
					resetTown.push_back(pset.color);

				if(before.hero.hasValue())
				{
					if(townFits && canUseThisHero(pset.color, before.hero))
					{
						pset.hero = before.hero;
						pset.heroNameTextId = before.heroNameTextId;
						pset.heroPortrait = before.heroPortrait;
					}
					else
						resetHero.push_back(pset.color);
				}

				pset.bonus = before.bonus;
				// S017: Resource stays on a Random town (rolled with the town); only a seat with no town at all cannot keep it
				if(pset.castle == FactionID::NONE && pset.bonus == PlayerStartingBonus::RESOURCE)
					pset.bonus = PlayerStartingBonus::RANDOM;
				if(pset.hero == HeroTypeID::NONE && pinfo.heroesNames.empty() && pset.bonus == PlayerStartingBonus::ARTIFACT)
					pset.bonus = PlayerStartingBonus::RANDOM;
				if(!seatSettingsReset)
				{
					pset.handicap = before.handicap;
					pset.shownColor = before.shownColor;
					pset.aiAdventure = before.aiAdventure;
					pset.aiBattle = before.aiBattle;
					pset.aiTier = before.aiTier;
					pset.aiThoughts = before.aiThoughts;
				}
				else if(before.handicap.isCustom() || before.shownColor.isValidPlayer() || !before.aiAdventure.empty() || !before.aiBattle.empty()
					|| before.aiTier >= 0 || before.aiThoughts)
					resetSeatSettings.push_back(pset.color);
			}
		}

		if(keepChoices)
		{
			for(const auto & before : previousInfos)
				if(!vstd::contains(si->playerInfos, before.first) && (before.second.castle.hasValue() || before.second.hero.hasValue()))
					removedSeats.push_back(before.first);

			// the players keep the colours they sat in, when the new map has all of those colours open to a human
			std::vector<std::pair<PlayerConnectionID, PlayerColor>> seats;
			for(const auto & before : previousInfos)
				if(before.second.isControlledByHuman())
					for(const auto & connectionId : before.second.connectedPlayerIDs)
						seats.emplace_back(connectionId, before.first);

			// S322: with everyone watching there is no seat to keep, and the seats stay with the computer
			bool seatsFit = !seats.empty() || !watching.empty();
			for(const auto & seat : seats)
			{
				const auto found = si->playerInfos.find(seat.second);
				seatsFit = seatsFit && found != si->playerInfos.end() && !found->second.compOnly;
			}

			if(seatsFit)
			{
				for(auto & ps : si->playerInfos)
					setPlayerConnectedId(ps.second, PlayerConnectionID::PLAYER_AI);
				for(const auto & seat : seats)
					setPlayerConnectedId(si->playerInfos.at(seat.second), seat.first);
				for(const auto & name : playerNames)
				{
					if(std::any_of(seats.begin(), seats.end(), [&](const auto & seat) { return seat.first == name.first; }))
						continue;
					if(watching.count(name.first))
						continue; // S322: still watching
					for(auto & ps : si->playerInfos)
						if(!ps.second.compOnly && !ps.second.isControlledByHuman())
						{
							setPlayerConnectedId(ps.second, name.first);
							break;
						}
				}
			}
		}

		if(mi->isRandomMap && mapGenOpts)
			si->mapGenOptions = std::shared_ptr<CMapGenOptions>(mapGenOpts);
		else
			si->mapGenOptions.reset();
	}

	if (lobbyProcessor)
	{
		std::string roomDescription;

		if (si->mapGenOptions)
		{
			if (si->mapGenOptions->getMapTemplate())
				roomDescription = si->mapGenOptions->getMapTemplate()->getName();
			// else - no template selected.
			// TODO: handle this somehow?
		}
		else
			roomDescription = mi->getNameTranslated();

		lobbyProcessor->sendChangeRoomDescription(roomDescription);
	}

	si->mapname = mi->fileURI;

	if(!resetTown.empty() || !resetHero.empty() || !removedSeats.empty())
	{
		MetaString message;
		message.appendTextID("vcmi.dmb.lobby.choicesReset");
		const auto list = [&message](const std::vector<PlayerColor> & colors, const std::string & textId)
		{
			for(const auto & color : colors)
			{
				message.appendRawString("\n");
				message.appendName(color);
				message.appendRawString(": ");
				message.appendTextID(textId);
			}
		};
		list(resetTown, "vcmi.dmb.lobby.townReset");
		list(resetHero, "vcmi.dmb.lobby.heroReset");
		list(removedSeats, "vcmi.dmb.lobby.seatRemoved");
		announceMessage(message);
	}

	// S627: one chat line naming each seat whose Seat Settings went back to the defaults, by the colour it was drawn in (and the colour it is now)
	if(!resetSeatSettings.empty())
	{
		MetaString message;
		message.appendTextID("vcmi.dmb.lobby.seatSettingsReset");
		for(size_t i = 0; i < resetSeatSettings.size(); ++i)
		{
			const PlayerColor seat = resetSeatSettings[i];
			const auto before = previousInfos.find(seat);
			const PlayerColor wasDrawn = before != previousInfos.end() ? before->second.shown() : seat;
			message.appendRawString(i == 0 ? " " : ", ");
			message.appendTextID(TextIdentifier("vcmi.capitalColors", wasDrawn.getNum()).get());
			if(wasDrawn != seat)
			{
				message.appendRawString(" (");
				message.appendTextID("vcmi.dmb.lobby.seatNowColour");
				message.appendRawString(" ");
				message.appendTextID(TextIdentifier("vcmi.capitalColors", seat.getNum()).get());
				message.appendRawString(")");
			}
		}
		announceTxt(message); // a line in the lobby chat (the approved plan), not a window to close
	}
}

void CVCMIServer::updateAndPropagateLobbyState()
{
	// Update player settings for RMG
	// TODO: find appropriate location for this code
	if(si->mapGenOptions && si->mode == EStartMode::NEW_GAME)
	{
		for(const auto & psetPair : si->playerInfos)
		{
			const auto & pset = psetPair.second;
			si->mapGenOptions->setStartingTownForPlayer(pset.color, pset.castle);
			si->mapGenOptions->setStartingHeroForPlayer(pset.color, pset.hero);
			if(pset.isControlledByHuman())
			{
				si->mapGenOptions->setPlayerTypeForStandardPlayer(pset.color, EPlayerType::HUMAN);
			}
			else
			{
				si->mapGenOptions->setPlayerTypeForStandardPlayer(pset.color, EPlayerType::AI);
			}
		}
	}

	LobbyUpdateState lus;
	lus.state = *static_cast<LobbyState*>(this);
	announcePack(lus);
}

void CVCMIServer::setPlayer(PlayerColor clickedColor)
{
	// DMB (Q1225A): who has given up the seat when this is done watches from now on (LobbyInfo::watching)
	LobbyState before = *this;
	before.si = std::make_shared<StartInfo>(*si);

	struct PlayerToRestore
	{
		PlayerColor color;
		PlayerConnectionID id;
		void reset() { id = PlayerConnectionID::INVALID; color = PlayerColor::CANNOT_DETERMINE; }
		PlayerToRestore(){ reset(); }
	};

	PlayerToRestore playerToRestore;
	PlayerSettings & clicked = si->playerInfos[clickedColor];

	//identify clicked player
	PlayerConnectionID clickedNameID = PlayerConnectionID::PLAYER_AI;
	if(clicked.isControlledByHuman())
		clickedNameID = *(clicked.connectedPlayerIDs.begin()); //if not AI - set appropriate ID

	if(clickedNameID > PlayerConnectionID::PLAYER_AI && playerToRestore.id == clickedNameID) //player to restore is about to being replaced -> put him back to the old place
	{
		PlayerSettings & restPos = si->playerInfos[playerToRestore.color];
		setPlayerConnectedId(restPos, playerToRestore.id);
		playerToRestore.reset();
	}

	PlayerConnectionID newPlayer; //which player will take clicked position

	// DMB (K, November 7th: "click my (the host's) slot color to remove myself (and then be unslotted)"): the seat of the host's own client, when that client plays one seat
	// only (a hotseat client keeps stock's cycle between its own players), is given up to the AI, not passed on to the next connected player
	bool hostLeavesSeat = false;
	if(clickedNameID > PlayerConnectionID::PLAYER_AI)
	{
		const auto clickedName = playerNames.find(clickedNameID);
		if(clickedName != playerNames.end() && isClientHost(clickedName->second.connection))
		{
			const auto ofHost = std::count_if(playerNames.begin(), playerNames.end(), [this](const auto & entry) { return isClientHost(entry.second.connection); });
			hostLeavesSeat = ofHost == 1;
		}
	}

	//who will be put here?
	if(hostLeavesSeat)
		newPlayer = PlayerConnectionID::PLAYER_AI;
	else if(clickedNameID == PlayerConnectionID::PLAYER_AI) //AI player clicked -> if possible replace computer with unallocated player
	{
		// DMB (S001, the Opus Reviewer 09:02): a guest who holds no seat is brought in before the host, who may have just left a seat (stock walks the players from the first, the host,
		// and would hand the seat straight back to the host); the host takes it only when no guest is unseated
		newPlayer = PlayerConnectionID::PLAYER_AI;
		for(const auto & entry : playerNames)
		{
			if(!isClientHost(entry.second.connection) && !si->getPlayersSettings(entry.first))
			{
				newPlayer = entry.first;
				break;
			}
		}
		if(newPlayer == PlayerConnectionID::PLAYER_AI)
			newPlayer = getIdOfFirstUnallocatedPlayer();
		// a person alone in the lobby moves to the clicked seat with one click, as in stock: nobody else is seated who could be moved by it
		if(newPlayer == PlayerConnectionID::PLAYER_AI && playerNames.size() == 1)
			newPlayer = playerNames.begin()->first;
		// DMB (S606, K, November 28th: "when a host is moving players, players that are already seated should not be moved. right now it is almost
		// impossible to move players to the right size"): stock takes the first player here when nobody is free, pulling that player out of a seat;
		// with nobody free the seat stays the computer's
	}
	else //human clicked -> take next
	{
		// S606: the next player who has no seat; a player seated elsewhere is passed over (stock takes the next one, seated or not, and moves it)
		auto i = playerNames.find(clickedNameID); //clicked one
		newPlayer = PlayerConnectionID::PLAYER_AI; //AI if no player after the clicked one is free
		for(i++; i != playerNames.end(); i++)
		{
			if(!si->getPlayersSettings(i->first))
			{
				newPlayer = i->first;
				break;
			}
		}
	}

	setPlayerConnectedId(clicked, newPlayer); //put player

	//if that player was somewhere else, we need to replace him with computer
	if(newPlayer != PlayerConnectionID::PLAYER_AI) //not AI
	{
		for(auto i = si->playerInfos.begin(); i != si->playerInfos.end(); i++)
		{
			PlayerConnectionID curNameID = *(i->second.connectedPlayerIDs.begin());
			if(i->first != clickedColor && curNameID == newPlayer)
			{
				assert(i->second.connectedPlayerIDs.size());
				playerToRestore.color = i->first;
				playerToRestore.id = newPlayer;
				setPlayerConnectedId(i->second, PlayerConnectionID::PLAYER_AI); //set computer
				break;
			}
		}
	}
	noteWatching(before);
}

void CVCMIServer::setPlayerName(PlayerColor color, const std::string & name)
{
	if(color == PlayerColor::CANNOT_DETERMINE)
		return;

	PlayerSettings & player = si->playerInfos.at(color);

	if(!player.isControlledByHuman())
		return;

	if(player.connectedPlayerIDs.empty())
		return;

	PlayerConnectionID nameID = *(player.connectedPlayerIDs.begin()); //if not AI - set appropriate ID

	playerNames[nameID].name = name;
	setPlayerConnectedId(player, nameID);
}

/// S380: what a seat has more or less than the others, for the chat: stock's resources, income and growth as stock writes them, then every bonus of the seat's
/// Bonuses window in that window's own words. False, and nothing written, when the seat has none of them
static bool appendHandicap(MetaString & str, const Handicap & handicap, const FactionID & castle)
{
	bool any = false;
	for(auto & res : LIBRARY->resourceTypeHandler->getAllObjects())
		if(handicap.startBonus[res] != 0)
		{
			str.appendRawString(" ");
			str.appendName(res);
			str.appendRawString(":");
			str.appendRawString(std::to_string(handicap.startBonus[res]));
			any = true;
		}
	if(handicap.percentIncome != 100)
	{
		str.appendRawString(" ");
		str.appendTextID("core.jktext.32");
		str.appendRawString(":");
		str.appendRawString(std::to_string(handicap.percentIncome) + "%");
		any = true;
	}
	if(handicap.percentGrowth != 100)
	{
		str.appendRawString(" ");
		str.appendTextID("core.genrltxt.194");
		str.appendRawString(":");
		str.appendRawString(std::to_string(handicap.percentGrowth) + "%");
		any = true;
	}

	// a bonus's name has blanks in it, so commas part them
	const auto words = [](const std::string & id) { return "vcmi.dmb.lobby.seatBonuses." + id; };
	const auto next = [&str, &any]()
	{
		str.appendRawString(any ? ", " : " ");
		any = true;
	};
	const auto item = [&](const std::string & id, const std::string & value)
	{
		next();
		str.appendTextID(words(id));
		if(!value.empty())
			str.appendRawString(":" + value);
	};
	if(handicap.percentMovement != 100)
		item("movement", std::to_string(handicap.percentMovement) + "%");
	if(handicap.percentMana != 100)
		item("mana", std::to_string(handicap.percentMana) + "%");
	if(handicap.percentArmy != 100)
		item("army", std::to_string(handicap.percentArmy) + "%");
	if(handicap.startArtifact != ArtifactID::NONE)
	{
		item("artifact", " ");
		str.appendName(handicap.startArtifact);
	}
	if(handicap.startSpell != SpellID::NONE)
	{
		item("spell", " ");
		str.appendName(handicap.startSpell);
	}
	if(handicap.startSkill != SecondarySkill::NONE)
	{
		item("skill", " ");
		str.appendTextID(handicap.startSkill.toEntity(LIBRARY)->getNameTextID());
	}
	const int count = handicap.seatValue("stackCount", 0);
	if(handicap.stackCreature != CreatureID::NONE && count > 0)
	{
		item("creature", " " + std::to_string(count) + " ");
		str.appendName(handicap.stackCreature, count);
	}
	for(const auto & row : dmbSeatBonusRows())
	{
		const std::string key = row.key;
		const int value = handicap.seatValue(key, row.neutral);
		if(value == row.neutral || key == "stackCount")
			continue;
		if(key == "tomeSchool")
		{
			item(key, " ");
			str.appendTextID(words("tome" + std::to_string(value)));
		}
		else if(key.rfind("daily", 0) == 0 && key != "daily6") // the window lists these six as plain resources; its gold is "Daily gold"
		{
			next();
			str.appendTextID(words("daily"));
			str.appendRawString(" ");
			str.appendTextID(words(key));
			str.appendRawString(":" + std::to_string(value));
		}
		else
			item(key, row.min == 0 && row.max == 1 ? "" : std::to_string(value));
	}
	if(!handicap.startBuildings.empty())
	{
		// named as the seat's own town names them, as in the window
		const CTown * town = castle.isValid() && castle.toFaction() ? castle.toFaction()->town.get() : nullptr;
		const CTown * anyTown = nullptr;
		for(const auto & faction : LIBRARY->townh->objects)
			if(faction && faction->town && !anyTown)
				anyTown = faction->town.get();
		item("buildings", " ");
		bool first = true;
		for(const BuildingID & building : handicap.startBuildings)
		{
			if(!first)
				str.appendRawString(" + ");
			first = false;
			int level = -1;
			for(int i = 0; i < 7; ++i)
				if(building == BuildingID::getDwellingFromLevel(i, 0))
					level = i;
			const CTown * named = town ? town : (level >= 0 ? nullptr : anyTown);
			if(named && named->buildings.count(building) && named->buildings.at(building))
				str.appendTextID(named->buildings.at(building)->getNameTextID());
			else if(level >= 0)
			{
				str.appendTextID(words("dwelling"));
				str.appendRawString(" " + std::to_string(level + 1));
			}
		}
	}
	return any;
}

void CVCMIServer::setPlayerHandicap(PlayerColor color, Handicap handicap)
{
	if(color == PlayerColor::CANNOT_DETERMINE)
		return;

	si->playerInfos[color].handicap = handicap;

	int humanPlayer = 0;
	for (const auto & pi : si->playerInfos)
		if(pi.second.isControlledByHuman())
			humanPlayer++;

	if(humanPlayer < 2) // Singleplayer
		return;

	MetaString str;
	str.appendTextID("vcmi.lobby.handicap");
	str.appendRawString(" ");
	str.appendName(color);
	str.appendRawString(":");

	if(!appendHandicap(str, handicap, si->playerInfos[color].castle))
	{
		str.appendRawString(" ");
		str.appendTextID("core.genrltxt.523");
	}
	announceTxt(str);
}

void CVCMIServer::optionNextCastle(PlayerColor player, int dir)
{
	PlayerSettings & s = si->playerInfos[player];
	FactionID & cur = s.castle;
	auto & allowed = getPlayerInfo(player).allowedFactions;
	const bool allowRandomTown = getPlayerInfo(player).isFactionRandom;

	if(cur == FactionID::NONE) //no change
		return;

	if(cur == FactionID::RANDOM) //first/last available
	{
		if(dir > 0)
			cur = *allowed.begin(); //id of first town
		else
			cur = *allowed.rbegin(); //id of last town

	}
	else // next/previous available
	{
		if((cur == *allowed.begin() && dir < 0) || (cur == *allowed.rbegin() && dir > 0))
		{
			if(allowRandomTown)
			{
				cur = FactionID::RANDOM;
			}
			else
			{
				if(dir > 0)
					cur = *allowed.begin();
				else
					cur = *allowed.rbegin();
			}
		}
		else
		{
			assert(dir >= -1 && dir <= 1); //othervice std::advance may go out of range
			auto iter = allowed.find(cur);
			std::advance(iter, dir);
			cur = *iter;
		}
	}

	if(s.hero.isValid() && !getPlayerInfo(player).hasCustomMainHero()) // remove hero unless it set to fixed one in map editor
	{
		s.hero = HeroTypeID::RANDOM;
	}
	// DMB (S017, K, November 4th: "Yes, offer Resource on a Random town and roll it with the town"): stock resets Resource on a Random town
	if(!cur.isValid() && cur != FactionID::RANDOM && s.bonus == PlayerStartingBonus::RESOURCE)
		s.bonus = PlayerStartingBonus::RANDOM;
}

void CVCMIServer::optionSetCastle(PlayerColor player, FactionID id)
{
	PlayerSettings & s = si->playerInfos[player];
	FactionID & cur = s.castle;
	auto & allowed = getPlayerInfo(player).allowedFactions;

	if(cur == FactionID::NONE) //no change
		return;

	if(allowed.find(id) == allowed.end() && id != FactionID::RANDOM) // valid id
		return;

	cur = static_cast<FactionID>(id);

	if(s.hero.isValid() && !getPlayerInfo(player).hasCustomMainHero()) // remove hero unless it set to fixed one in map editor
	{
		s.hero = HeroTypeID::RANDOM;
	}
	if(!cur.isValid() && cur != FactionID::RANDOM && s.bonus == PlayerStartingBonus::RESOURCE) // DMB (S017): kept on a Random town
		s.bonus = PlayerStartingBonus::RANDOM;
}

void CVCMIServer::setCampaignMap(CampaignScenarioID mapId)
{
	campaignMap = mapId;
	si->difficulty = si->campState->scenario(mapId).difficulty;
	campaignBonus = -1;
	updateStartInfoOnMapChange(si->campState->getMapInfo(mapId));
}

void CVCMIServer::setCampaignBonus(int bonusId)
{
	campaignBonus = bonusId;

	const CampaignScenario & scenario = si->campState->scenario(campaignMap);
	const CampaignBonus & bonus = scenario.travelOptions.bonusesToChoose.at(bonusId);
	if(bonus.getType() == CampaignBonusType::HERO || bonus.getType() == CampaignBonusType::HEROES_FROM_PREVIOUS_SCENARIO)
	{
		PlayerColor startingPlayer = bonus.getType() == CampaignBonusType::HERO ?
			bonus.getValue<CampaignBonusStartingHero>().startingPlayer :
			bonus.getValue<CampaignBonusHeroesFromScenario>().startingPlayer;

		for(auto & elem : si->playerInfos)
		{
			if(elem.first == startingPlayer)
				setPlayerConnectedId(elem.second, PlayerConnectionID::FIRST_HUMAN);
			else
				setPlayerConnectedId(elem.second, PlayerConnectionID::PLAYER_AI);
		}
	}
}

void CVCMIServer::optionNextHero(PlayerColor player, int dir)
{
	PlayerSettings & s = si->playerInfos[player];
	if(!s.castle.isValid() || s.hero == HeroTypeID::NONE)
		return;

	// map has predefined starting hero, or no starting hero at all
	if(mi->mapHeader->players.at(player.getNum()).defaultHero() == HeroTypeID::NONE)
		return;

	if(s.hero == HeroTypeID::RANDOM) // first/last available
	{
		if (dir > 0)
			s.hero = nextAllowedHero(player, HeroTypeID(-1), dir);
		else
			s.hero = nextAllowedHero(player, HeroTypeID(LIBRARY->heroh->size()), dir);
	}
	else
	{
		s.hero = nextAllowedHero(player, s.hero, dir);
	}
}

void CVCMIServer::optionSetHero(PlayerColor player, HeroTypeID id)
{
	PlayerSettings & s = si->playerInfos[player];
	if(!s.castle.isValid() || s.hero == HeroTypeID::NONE)
		return;

	// map has predefined starting hero, or no starting hero at all
	if(mi->mapHeader->players.at(player.getNum()).defaultHero() == HeroTypeID::NONE)
		return;

	if(id == HeroTypeID::RANDOM)
	{
		s.hero = HeroTypeID::RANDOM;
	}
	if(canUseThisHero(player, id))
		s.hero = static_cast<HeroTypeID>(id);
}

HeroTypeID CVCMIServer::nextAllowedHero(PlayerColor player, HeroTypeID initial, int direction)
{
	HeroTypeID first(initial.getNum() + direction);

	if(direction > 0)
	{
		for (auto i = first; i.getNum() < LIBRARY->heroh->size(); ++i)
			if(canUseThisHero(player, i))
				return i;
	}
	else
	{
		for (auto i = first; i.getNum() >= 0; --i)
			if(canUseThisHero(player, i))
				return i;
	}
	return HeroTypeID::RANDOM;
}

void CVCMIServer::optionNextBonus(PlayerColor player, int dir)
{
	PlayerSettings & s = si->playerInfos[player];
	s.bonus = static_cast<PlayerStartingBonus>(static_cast<int>(s.bonus) + dir);

	if(s.hero == HeroTypeID::NONE &&
		getPlayerInfo(player).heroesNames.empty() &&
		s.bonus == PlayerStartingBonus::ARTIFACT) //no hero - can't be artifact
	{
		if(dir < 0)
			s.bonus = PlayerStartingBonus::RANDOM;
		else
			s.bonus = PlayerStartingBonus::GOLD;
	}

	// DMB (S065): NONE comes after RESOURCE in the cycle
	if(s.bonus > PlayerStartingBonus::NONE)
		s.bonus = PlayerStartingBonus::RANDOM;
	if(s.bonus < PlayerStartingBonus::RANDOM)
		s.bonus = PlayerStartingBonus::NONE;

	// DMB (S017, K, November 4th: "Yes, offer Resource on a Random town and roll it with the town"): stock skips Resource on a Random town here;
	// the game rolls the town (initRandomFactionsForPlayers) before it gives the bonus (initStartingBonus), so the resource is the rolled town's
}

void CVCMIServer::optionSetBonus(PlayerColor player, PlayerStartingBonus id)
{
	PlayerSettings & s = si->playerInfos[player];

	if(s.hero == HeroTypeID::NONE &&
		!getPlayerInfo(player).heroesNames.size() &&
		id == PlayerStartingBonus::ARTIFACT) //no hero - can't be artifact
			return;

	if(id > PlayerStartingBonus::NONE) // DMB (S065): NONE is a choice
		return;
	if(id < PlayerStartingBonus::RANDOM)
		return;

	// DMB (S017): stock refuses Resource on a Random town here; it is rolled with the town at the game's start
	s.bonus = id;
}

bool CVCMIServer::canUseThisHero(PlayerColor player, HeroTypeID ID)
{
	if (!ID.hasValue())
		return false;

	if (ID.getNum() >= LIBRARY->heroh->size())
		return false;

	if (si->playerInfos[player].castle != ID.toHeroType()->heroClass->faction)
		return false;

	if (vstd::contains(getUsedHeroes(), ID))
		return false;

	if (!mi->mapHeader->allowedHeroes.count(ID))
		return false;

	for (const auto & disposedHero : mi->mapHeader->disposedHeroes)
		if (disposedHero.heroId == ID && !disposedHero.players.count(player))
			return false;

	return true;
}

std::vector<HeroTypeID> CVCMIServer::getUsedHeroes()
{
	std::vector<HeroTypeID> heroIds;
	for(const auto & p : si->playerInfos)
	{
		const auto & heroes = getPlayerInfo(p.first).heroesNames;
		for(const auto & hero : heroes)
			if(hero.heroId.hasValue())
				heroIds.push_back(hero.heroId);

		if(p.second.hero != HeroTypeID::RANDOM)
			heroIds.push_back(p.second.hero);
	}
	return heroIds;
}

PlayerConnectionID CVCMIServer::getIdOfFirstUnallocatedPlayer() const
{
	for(auto i = playerNames.cbegin(); i != playerNames.cend(); i++)
	{
		if(!si->getPlayersSettings(i->first))
			return i->first;
	}
	return PlayerConnectionID::PLAYER_AI;
}

void CVCMIServer::multiplayerWelcomeMessage()
{
	int humanPlayer = 0;
	for (const auto & pi : si->playerInfos)
		if(pi.second.isControlledByHuman())
			humanPlayer++;

	if(humanPlayer < 2 || mi->mapHeader->battleOnly) // Singleplayer or Battle only mode
		return;

	gh->playerMessages->broadcastSystemMessage(MetaString::createFromTextID("vcmi.broadcast.command"));

	for (const auto & pi : si->playerInfos)
	{
		MetaString str;
		str.appendTextID("vcmi.lobby.handicap");
		str.appendRawString(" ");
		str.appendName(pi.first);
		str.appendRawString(":");
		if(appendHandicap(str, pi.second.handicap, pi.second.castle))
			gh->playerMessages->broadcastSystemMessage(str);
	}

	std::vector<std::string> optionIds;
	if(si->extraOptionsInfo.cheatsAllowed)
		optionIds.emplace_back("vcmi.optionsTab.cheatAllowed.hover");
	if(si->extraOptionsInfo.unlimitedReplay)
		optionIds.emplace_back("vcmi.optionsTab.unlimitedReplay.hover");
	if(si->extraOptionsInfo.dwellingsOfferUpgrades)
		optionIds.emplace_back("vcmi.optionsTab.dwellingsOfferUpgrades.hover"); // DMB (S632)

	if(!optionIds.size()) // No settings to publish
		return;

	MetaString str;
	str.appendTextID("vcmi.optionsTab.extraOptions.hover");
	str.appendRawString(": ");
	for(int i = 0; i < optionIds.size(); i++)
	{
		str.appendTextID(optionIds[i]);
		if(i < optionIds.size() - 1)
			str.appendRawString(", ");
	}

	gh->playerMessages->broadcastSystemMessage(str);
}

INetworkHandler & CVCMIServer::getNetworkHandler()
{
	return *networkHandler;
}

INetworkServer & CVCMIServer::getNetworkServer()
{
	return *networkServer;
}

bool CVCMIServer::loadSavedGame(CGameHandler & handler, const StartInfo & info)
{
	try
	{
		handler.load(info);
	}
	catch(const ModIncompatibility & e)
	{
		logGlobal->error("Failed to load game: %s", e.what());
		announceMessage(e.getFullErrorMsg());
		return false;
	}
	catch(const IdentifierResolutionException & e)
	{
		logGlobal->error("Failed to load game: %s", e.what());
		MetaString errorMsg;
		errorMsg.appendTextID("vcmi.server.errors.saveFile.unknownEntity");
		errorMsg.replaceRawString(e.identifierName);
		announceMessage(errorMsg);
		return false;
	}

	catch(const std::exception & e)
	{
		logGlobal->error("Failed to load game: %s", e.what());
		DmbIssueReport::send("load-failed", std::string("A saved game could not be loaded: ") + e.what());
		auto str = MetaString::createFromTextID("vcmi.broadcast.failedLoadGame");
		str.appendRawString(": ");
		str.appendRawString(withoutFolders(e.what()));
		announceMessage(str);
		return false;
	}
	return true;
}

bool CVCMIServer::isPlayerHost(const PlayerColor & color) const
{
	return LobbyInfo::isPlayerHost(color);
}

bool CVCMIServer::hasPlayerAt(PlayerColor player, GameConnectionID connectionID) const
{
	return vstd::contains(getAllClientPlayers(connectionID), player);
}

bool CVCMIServer::seatHandedBackFrom(const PlayerColor & player, GameConnectionID connectionID) const
{
	// S751: an inactive seat is counted as one of the host's computers, and its computer has let go of it
	return connectionID == hostClientId && seatsHandedBack.count(player) && (!hasPlayerAt(player, connectionID) || si->isSeatInactive(player));
}

bool CVCMIServer::hasBothPlayersAtSameConnection(PlayerColor left, PlayerColor right) const
{
	for (const auto & c : activeConnections)
		if (hasPlayerAt(left, c->connectionID) && hasPlayerAt(right, c->connectionID))
			return true;

	return false;
}

void CVCMIServer::applyPack(CPackForClient & pack)
{
	logNetwork->trace("\tSending to all clients: %s", typeid(pack).name());
	for (const auto & c : activeConnections)
		c->sendPack(pack);
	gh->gs->apply(pack);
	logNetwork->trace("\tApplied on gameState(): %s", typeid(pack).name());
}

void CVCMIServer::sendChatMessage(PlayerMessageClient & pack, GameConnectionID senderConnection, EChatChannel requested)
{
	const auto teamOf = [this](const PlayerColor & color)
	{
		const auto * team = color.isValidPlayer() ? gh->gameState().getPlayerTeam(color) : nullptr;
		return team ? static_cast<int>(team->id.getNum()) : -1;
	};

	std::vector<DmbChatConnection> connections;
	for(const auto & c : activeConnections)
	{
		DmbChatConnection entry;
		entry.id = static_cast<int>(c->connectionID);
		// only a real player colour counts: a connection that controls none has no slot, which makes it a spectator
		for(const PlayerColor & color : getAllClientPlayers(c->connectionID))
			if(color.isValidPlayer())
				entry.playerTeams.push_back(teamOf(color));
		connections.push_back(std::move(entry));
	}

	const int senderTeam = pack.player.isValidPlayer() ? teamOf(pack.player) : -1;
	const auto route = dmbChatRoute(connections, static_cast<int>(senderConnection), pack.player.isSpectator(), senderTeam, requested);
	pack.channel = route.channel;
	logNetwork->trace("	Chat line on channel %d to %d connections", static_cast<int>(route.channel), route.recipients.size());
	for(const auto & c : activeConnections)
		if(std::find(route.recipients.begin(), route.recipients.end(), static_cast<int>(c->connectionID)) != route.recipients.end())
			c->sendPack(pack);
}

void CVCMIServer::sendPack(CPackForClient & pack, GameConnectionID connectionID)
{
	for (const auto & c : activeConnections)
		if (c->connectionID == connectionID)
			c->sendPack(pack);
}
