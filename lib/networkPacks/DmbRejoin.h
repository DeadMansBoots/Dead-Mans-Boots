/*
 * DmbRejoin.h, part of VCMI engine (Dead Man's Boots)
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "PacksForLobby.h"
#include "../StartInfo.h"
#include "../modding/ModFiles.h"

/// DMB: hot join step 1. The secret a client must show to take its seats back after its connection dropped (setting server.allowRejoin). The server makes it
/// and sends it to that client alone, once its interface is ready; it is in no broadcast, no lobby state and no log.
struct DLL_LINKAGE RejoinSecret : public CPackForClient
{
	std::string secret;

	void visitTyped(ICPackVisitor & visitor) override;

	template <typename Handler> void serialize(Handler & h)
	{
		h & secret;
	}
};

/// DMB: hot join step 1. A client says that its interface is there and can take packs: it is given its secret for coming back, and its turn again if it came back
/// in the middle of it. VCMI 1.8.0 no longer sends this pack and keeps it as a dead number (RegisterTypes.h, 260); it is ours now
struct DLL_LINKAGE AdvInterfaceReady final : public CPackForServer
{
	void visitTyped(ICPackVisitor & visitor) override;

	template <typename Handler> void serialize(Handler & h)
	{
		h & static_cast<CPackForServer &>(*this);
	}
};

/// DMB: hot join step 1. A client that holds a secret sends it first when it connects, before its LobbyClientConnected. A server in a lobby, or with the
/// setting off, does nothing with it (the permission check refuses every lobby pack for the server that is not from the host).
struct DLL_LINKAGE RejoinProof : public CLobbyPackToServer
{
	std::string secret;

	void visitTyped(ICPackVisitor & visitor) override;

	template <typename Handler> void serialize(Handler & h)
	{
		h & secret;
	}
};

/// DMB: hot join step 1. A seat has its player again: the others' "player left" windows for that colour close
struct DLL_LINKAGE PlayerBack : public CPackForClient
{
	PlayerColor player;

	void visitTyped(ICPackVisitor & visitor) override;

	template <typename Handler> void serialize(Handler & h)
	{
		h & player;
	}
};

/// DMB: a client that came back to a running game is asked, on its own screen, whether it takes its seats back (K, October 31st: "rejoins should be a prompt to the
/// player that dropped"). The server sends the colours it kept for that client.
struct DLL_LINKAGE RejoinOffer : public CLobbyPackToPropagate
{
	std::vector<std::string> colours;

	void visitTyped(ICPackVisitor & visitor) override;

	template <typename Handler> void serialize(Handler & h)
	{
		h & colours;
	}
};

/// DMB: the player's answer to the offer; only a yes gives the seats back, a no leaves them kept for the next time
struct DLL_LINKAGE RejoinAnswer : public CLobbyPackToServer
{
	bool accept = false;

	void visitTyped(ICPackVisitor & visitor) override;

	template <typename Handler> void serialize(Handler & h)
	{
		h & accept;
	}
};

/// DMB (K, October 31st: a player who left stops the game for the others): the seat of a player who left is played by an AI from the host's client until the player
/// comes back. Sent to the host's connection alone: take = install an AI interface for the seat and give it the turn; not take = the player is back, let the AI go.
struct DLL_LINKAGE AiTakeOver : public CPackForClient
{
	PlayerColor player;
	bool take = true;
	/// the AI only fights the battle the seat is in, and answers what that battle asks (a level gained): it is never given a turn. The seat goes on waiting
	/// for its player (S611, S239)
	bool battleOnly = false;

	void visitTyped(ICPackVisitor & visitor) override;

	template <typename Handler> void serialize(Handler & h)
	{
		h & player;
		h & take;
		h & battleOnly;
	}
};

/// DMB (S611, K, November 28th: "The host needs to be prompted"): a human's connection dropped in a running game; the host chooses whether the seat waits
/// for the player or the computer plays it (server to the host's client). back = the player came back or the computer took the seat: close the question
struct DLL_LINKAGE SeatDropped : public CPackForClient
{
	PlayerColor player;
	std::string name;
	bool back = false;
	/// the seat is in a battle now, which the host's stand-in finishes (AiTakeOver::battleOnly): the question says so
	bool inBattle = false;

	void visitTyped(ICPackVisitor & visitor) override;

	template <typename Handler> void serialize(Handler & h)
	{
		h & player;
		h & name;
		h & back;
		h & inBattle;
	}
};

/// DMB (S611): the host's answer for a dropped seat (client to server): computerPlays = the computer plays it until the player comes back; otherwise it waits.
/// S751: inactive = nobody plays the seat from now on, and its turns are passed over; for a computer's seat too. computerPlays wakes an inactive seat
struct DLL_LINKAGE SeatDroppedAnswer : public CLobbyPackToServer
{
	PlayerColor player;
	bool computerPlays = false;
	bool inactive = false;

	void visitTyped(ICPackVisitor & visitor) override;

	template <typename Handler> void serialize(Handler & h)
	{
		h & player;
		h & computerPlays;
		h & inactive;
	}
};

/// DMB (S704): an observer sets what every observer shares (client to server): pause = 1 pauses, 0 resumes, -1 leaves it; steps = steps to let through while
/// paused; speed = the enemy heroes' ms a tile, -1 leaves it. The server answers every connection with ObserverState.
struct DLL_LINKAGE ObserverControl : public CLobbyPackToServer
{
	int8_t pause = -1;
	int32_t steps = 0;
	int32_t speed = -1;

	void visitTyped(ICPackVisitor & visitor) override;

	template <typename Handler> void serialize(Handler & h)
	{
		h & pause;
		h & steps;
		h & speed;
	}
};

/// DMB (S704): the pause, the steps asked so far and the speed every observer shares, and whether a person has a seat (server to every connection)
struct DLL_LINKAGE ObserverState : public CPackForClient
{
	bool paused = false;
	int32_t stepsTotal = 0;
	int32_t speed = -1;
	bool humanSeated = false;

	void visitTyped(ICPackVisitor & visitor) override;

	template <typename Handler> void serialize(Handler & h)
	{
		h & paused;
		h & stepsTotal;
		h & speed;
		h & humanSeated;
	}
};

/// DMB hot join: a new player connected to the running game; the host is asked (server to the host's client)
struct DLL_LINKAGE JoinRequestNotice : public CPackForClient
{
	uint32_t requestId = 0;
	std::string name;

	void visitTyped(ICPackVisitor & visitor) override;

	template <typename Handler> void serialize(Handler & h)
	{
		h & requestId;
		h & name;
	}
};

/// DMB hot join: the host's answer to a join request (client to server)
struct DLL_LINKAGE JoinRequestAnswer : public CLobbyPackToServer
{
	uint32_t requestId = 0;
	bool accept = false;

	void visitTyped(ICPackVisitor & visitor) override;

	template <typename Handler> void serialize(Handler & h)
	{
		h & requestId;
		h & accept;
	}
};

/// DMB hot join: the newcomer was let in and watches (server to the host's client): the host can give it a seat
struct DLL_LINKAGE JoinAdmitted : public CPackForClient
{
	int32_t spectator = 0;
	std::string name;

	void visitTyped(ICPackVisitor & visitor) override;

	template <typename Handler> void serialize(Handler & h)
	{
		h & spectator;
		h & name;
	}
};

/// DMB hot join: the host gives a watching newcomer the seat of an AI (client to server)
struct DLL_LINKAGE AssignSeat : public CLobbyPackToServer
{
	int32_t spectator = 0;
	PlayerColor seat;

	void visitTyped(ICPackVisitor & visitor) override;

	template <typename Handler> void serialize(Handler & h)
	{
		h & spectator;
		h & seat;
	}
};

/// DMB (S009, S011; K, November 5th: the host "should also be able to assign them a player seat, or to assign them to a seat long after they join in the host
/// controls"): the host gives this watching client a seat; it is asked, and goes on watching if it says no (server to that client)
struct DLL_LINKAGE SeatOffer : public CPackForClient
{
	PlayerColor seat;

	void visitTyped(ICPackVisitor & visitor) override;

	template <typename Handler> void serialize(Handler & h)
	{
		h & seat;
	}
};

/// DMB (S009): who plays a seat from now on, for every game state (the server's and each client's). A seat a computer had from the start is a computer's in the
/// game state too (PlayerState::human, the StartInfo): its income, its turn timer and the end of the game follow that (server to all)
struct DLL_LINKAGE SeatPlayerChanged : public CPackForClient
{
	PlayerSettings settings;

	void visitTyped(ICPackVisitor & visitor) override;

	template <typename Handler> void serialize(Handler & h)
	{
		h & settings;
	}
};

/// DMB (S009): the watcher's answer. With yes it leaves the game it watches and is sent the game again, with the seat (client to server)
struct DLL_LINKAGE SeatOfferAnswer : public CLobbyPackToServer
{
	bool accept = false;
	PlayerColor seat; // the seat the question named: the host may have offered another since

	void visitTyped(ICPackVisitor & visitor) override;

	template <typename Handler> void serialize(Handler & h)
	{
		h & accept;
		h & seat;
	}
};

/// DMB (S764M): the mods a player has on, with the number of each one's rule files, once the player is in the lobby or in the running game. The server names the
/// mods of the same version with other files; nobody is turned away for it (client to server)
struct DLL_LINKAGE ModFilesOfPlayer : public CLobbyPackToServer
{
	std::map<std::string, ModFiles::InstalledMod> mods;

	void visitTyped(ICPackVisitor & visitor) override;

	template <typename Handler> void serialize(Handler & h)
	{
		h & mods;
	}
};

/// DMB hot join control: the host's choice to let players join (a new player, asked of the host) and come back (a dropped player) in the running game, set in the lobby's
/// extra options and the in-game settings window (client to server; only the host's is obeyed). Without one the settings server.allowJoin and server.allowRejoin decide.
struct DLL_LINKAGE JoinPolicy : public CLobbyPackToServer
{
	bool allowJoin = false;
	bool allowRejoin = false;

	void visitTyped(ICPackVisitor & visitor) override;

	template <typename Handler> void serialize(Handler & h)
	{
		h & allowJoin;
		h & allowRejoin;
	}
};
