/*
 * ExtraOptionsInfo.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */

#pragma once

struct DLL_LINKAGE ExtraOptionsInfo
{
	bool cheatsAllowed = true;
	bool unlimitedReplay = false;
	/// DMB (S632, K, November 29th: "let's just make all versions have both by default. with the setting off, the game behaves as it does in
	/// vanilla"): every adventure-map dwelling offers the basic and the upgraded versions of its creatures
	bool dwellingsOfferUpgrades = true;
	/// if set, client stores every received netpack on disk so the whole game can be replayed later
	bool recordGame = false;

	bool operator == (const ExtraOptionsInfo & other) const = default;

	template <typename Handler>
	void serialize(Handler &h)
	{
		h & cheatsAllowed;
		h & unlimitedReplay;
		if(h.version >= Handler::Version::DMB_DWELLING_VERSIONS)
			h & dwellingsOfferUpgrades;
		else if(!h.saving)
			dwellingsOfferUpgrades = false; // a game from before the option was set up as stock
		if(h.hasFeature(Handler::Version::GAME_REPLAY_RECORDING))
			h & recordGame;
		else
			recordGame = false;
	}
};
