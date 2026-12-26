/*
 * DmbRejoin.h, part of VCMI client (Dead Man's Boots)
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include <chrono>
#include <string>
#include <utility>

/// DMB: hot join step 1. The secret the server sent this client (RejoinSecret); shown first when the client connects (RejoinProof). Empty when the game it
/// was in did not have server.allowRejoin on.
namespace DmbRejoin
{
	inline std::string & secret()
	{
		static std::string value;
		return value;
	}

	/// DMB (S764J, the Opus Reviewer's H3): the host that gave the secret (address and port). It is shown to that host alone, as the one in the file is
	inline std::pair<std::string, uint16_t> & givenBy()
	{
		static std::pair<std::string, uint16_t> value;
		return value;
	}

	/// the secret this program has is that host's
	inline bool hasSecretOf(const std::string & address, uint16_t port)
	{
		return !secret().empty() && givenBy() == std::make_pair(address, port);
	}

	/// DMB: set when this client answered a RejoinOffer yes (by hand or by itself): the game it comes back to shows its map at once, as no turn start may be coming for it
	inline bool & returning()
	{
		static bool value = false;
		return value;
	}

	/// DMB (automatic reconnect): until this time a RejoinOffer is answered yes without asking (the player lost the connection and the client is bringing it back by itself)
	inline std::chrono::steady_clock::time_point & autoAnswerUntil()
	{
		static std::chrono::steady_clock::time_point value;
		return value;
	}

	/// DMB (Q1225B, S012, S611): the proof of this player's seat, kept in the player's own configuration folder (dmbSeat.json) while the game goes on, so that a
	/// player whose program ended (a crash, the PC off) gets the seat back by themselves. It was only in the running program before
	struct KeptSeat
	{
		std::string secret; // empty: nothing is kept
		std::string address;
		uint16_t port = 0;
		bool ask = false; // whether the player is asked about it when the program starts
	};
	KeptSeat keptSeat();
	/// the server sent the secret: written down with the host's address
	void keepSeat(const std::string & address, uint16_t port);
	/// the player left by choice or said no: not asked again at the next start; joining that host by hand still shows the proof
	void askNoMore();
	/// the game is over for this player: the proof is gone, here and in the file
	void gameOver();
}
