/*
 * IGameServer.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../lib/serializer/GameConnectionID.h"

VCMI_LIB_NAMESPACE_BEGIN
class PlayerColor;
class MetaString;
struct CPackForClient;

VCMI_LIB_NAMESPACE_END

enum class EServerState : ui8
{
	LOBBY,
	GAMEPLAY,
	SHUTDOWN
};

/// Interface through which GameHandler can interact with server that controls it
class IGameServer
{
public:
	virtual ~IGameServer() = default;

	virtual void setState(EServerState value) = 0;
	virtual EServerState getState() const = 0;
	virtual bool isPlayerHost(const PlayerColor & color) const = 0;
	virtual bool hasPlayerAt(PlayerColor player, GameConnectionID connectionID) const = 0;
	/// DMB (S236): the seat went back from this connection's stand-in AI to its returning player; a request of the stand-in still on the wire is refused quietly
	virtual bool seatHandedBackFrom(const PlayerColor & player, GameConnectionID connectionID) const { return false; }
	/// DMB (S236): a battle has ended; a player who waits to come back to a seat that was in it is offered the seat
	virtual void battleEnded() {}
	/// DMB (S611): the host's !waiting asks again about every seat that waits for a player who dropped
	virtual void askAboutDroppedSeats() {}
	/// DMB (S717-KICK): one line in the host's chat, for a command only the host can type
	virtual void tellHost(const MetaString & text) {}
	/// DMB (S751): only inactive seats are left, the game stands still until the host lets somebody play
	virtual void nobodyIsLeftToPlay() {}
	/// DMB: a person plays the seat now: neither a computer, nor nobody because the player dropped
	virtual bool personHasSeat(const PlayerColor & player) const { return true; }
	virtual bool hasBothPlayersAtSameConnection(PlayerColor left, PlayerColor right) const = 0;
	virtual void applyPack(CPackForClient & pack) = 0;
	virtual void sendPack(CPackForClient & pack, GameConnectionID connectionID) = 0;
	/// DMB: to the client that plays the seat now, and to nobody else (the host's client plays a seat without a player)
	virtual void sendPackToPlayer(CPackForClient & pack, const PlayerColor & player) {}
	/// DMB (S170): the game is over (everyone lost, or a human won); stock shuts the server down here at once
	virtual void endGameWhenClientsLeave() { setState(EServerState::SHUTDOWN); }
	virtual bool gameHasEnded() const { return getState() == EServerState::SHUTDOWN; }
};
