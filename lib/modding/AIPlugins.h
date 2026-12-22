/*
 * AIPlugins.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

VCMI_LIB_NAMESPACE_BEGIN

class ModDescription;

/// DMB: an AI plugin is a mod that carries an AI library. Its mod.json declares it:
///     "aiPlugin" : { "library" : "OmniAI", "name" : "OmniAI", "kinds" : [ "adventure" ], "builtFor" : "0.1.0" }
/// and the library sits in the mod's own "ai" folder (ai/OmniAI.dll, ai/libOmniAI.so, ai/libOmniAI.dylib),
/// exporting VCMI's usual GetAiName plus GetNewAI and/or GetNewBattleAI. A C++ AI shares classes with
/// the engine and has no stable binary interface, so a plugin loads only in the DMB version it was
/// built for, and only when DMB's mod catalog pins its "ai" folder (AddonCode.h).
struct DLL_LINKAGE AIPluginInfo
{
	std::string modID;
	/// what the AI menus show and the settings store
	std::string name;
	/// the library's base name, "OmniAI"
	std::string library;
	bool adventure = false;
	bool battle = false;
	/// DMB (S073): the AI can write its thoughts to the chat ("thoughts" : true in its mod.json's aiPlugin)
	bool thoughts = false;
	std::string builtFor;
	/// the AI ABI number the plugin declares (lib/modding/AIAbi.h); -1 when it declares none, and then builtFor must be this DMB's version
	int abi = -1;
	/// the library, absolute; set when the mod's folder was found
	boost::filesystem::path path;
	/// empty when the plugin can load, else why it cannot
	std::string problem;
	/// the problem is that it was made for another version of the game (a different AI ABI, or another DMB when it declares no ABI)
	bool otherVersion = false;
	/// true when the only thing keeping it from loading is that DMB's mod catalog does not vouch for its code (and the player has not chosen to run it anyway;
	/// a folder that cannot be read is a plain problem, never this):
	/// a notice with a choice, asked before the game starts (CServerHandler::sendStartGame), never a silent fallback: the loader refuses it unanswered (CDynLibHandler::findAILibrary)
	bool untrusted = false;
};

namespace AIPlugins
{
	/// The plugin a mod declares, from its installed mod.json; nothing if it declares none
	DLL_LINKAGE std::optional<AIPluginInfo> read(const ModDescription & mod);

	/// The plugins among the game's active mods, in load order
	DLL_LINKAGE std::vector<AIPluginInfo> active();
}

VCMI_LIB_NAMESPACE_END
