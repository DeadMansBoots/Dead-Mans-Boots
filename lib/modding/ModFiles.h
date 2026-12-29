/*
 * ModFiles.h, part of VCMI engine (Dead Man's Boots)
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "CModVersion.h"

VCMI_LIB_NAMESPACE_BEGIN

/// DMB (S764M, S086, S088): a mod's download can get other files while its version number stays. One number for the files that make a mod's rules tells two such
/// copies apart: when a player joins (CVCMIServer::compareModFiles) and in the launcher, which compares an installed mod with the catalog's "rulesNumber"
namespace ModFiles
{
	/// The number of the mod in this folder, its parts (the folders under "mods") included. Every .json under Content/config, unpacked or in Content.zip, is one
	/// line "<its path in lower case> <its CRC-32 as 8 hex digits>\n"; paths with "translation" in them are left out; the lines are sorted, and the number is the
	/// CRC-32 of all of them together. Pictures, sounds, texts and mod.json do not count. Never 0, which stands for "not known"; empty when a file cannot be read.
	/// tools/rules_number.py of the mod catalog works out the same number
	DLL_LINKAGE std::optional<uint32_t> rulesNumber(const boost::filesystem::path & modFolder);

	struct InstalledMod
	{
		CModVersion version;
		uint32_t number = 0;

		template <typename Handler> void serialize(Handler & h)
		{
			h & version;
			h & number;
		}
	};

	/// stands in activeMods() for "the parts are listed too"; a side without it (an earlier version) says nothing about parts
	constexpr auto PARTS_LISTED = ".";

	/// what activeMods() lists, of the mods and parts that are on (`active`) and installed (`installed`). A mod that is on with every part that changes the game
	/// switched off is listed as "mod.", so that the other side does not take it for off
	DLL_LINKAGE std::map<std::string, InstalledMod> listed(const std::vector<std::string> & active, const std::vector<std::string> & installed,
		const std::function<bool(const std::string &)> & changesGame, const std::function<InstalledMod(const std::string &)> & describe);

	/// the mods that are on and change the game, each with the version and the number of its files (a part counts to its mod's number); beside them the parts that
	/// are on and change the game, under their ids "mod.part", and PARTS_LISTED. Worked out once in a run
	DLL_LINKAGE const std::map<std::string, InstalledMod> & activeMods();
}

VCMI_LIB_NAMESPACE_END
