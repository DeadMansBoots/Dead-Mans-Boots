/*
 * NetworkLagPredictedPack.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../../lib/networkPacks/NetPacksBase.h"
#include "../../lib/networkPacks/PacksForClient.h"
#include "../../lib/serializer/BinarySerializer.h"

/// Class that contains data for a single pack that client expects to receive from server
class NetworkLagPredictedPack final
{
public:
	/// Serialized data of predicted pack, for comparison with version from server
	std::vector<std::byte> predictedPackData;

	/// List of packs that must be applied on client in case of failed prediction
	std::vector<std::unique_ptr<CPackForClient>> rollbackPacks;

	/// DMB (S757D): tiles that a hero's step uncovers. They are no part of predictedPackData: whether a tile is new depends on what an ally's hero saw a moment before,
	/// and a step that differs in nothing else is the same step
	std::vector<int3> uncovered; // in the order of FowTilesType

	/// DMB (S1009): the hero that walks and the tiles of this step, for a step
	ObjectInstanceID walker;
	std::vector<int3> walked;
	/// DMB (S1009): true for a foretold arrangement of an army
	bool arranges = false;

	/// Keeps the pack in the form in which prediction and answer are compared
	void remember(const CPackForClient & pack)
	{
		BinarySerializer serializer;
		arranges = dynamic_cast<const CGarrisonOperationPack *>(&pack) != nullptr;
		if(const auto * step = dynamic_cast<const TryMoveHero *>(&pack))
		{
			TryMoveHero bare = *step;
			bare.fowRevealed.clear();
			uncovered.assign(step->fowRevealed.begin(), step->fowRevealed.end());
			walker = step->id;
			walked = {step->start, step->end};
			const CPackForClient * barePack = &bare;
			serializer & barePack;
		}
		else
		{
			serializer & &pack;
		}
		predictedPackData = serializer.extractBuffer();
	}
};
