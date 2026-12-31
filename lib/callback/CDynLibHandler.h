/*
 * CDynLibHandler.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

class CGlobalAI;
class CBattleGameInterface;
struct PlayerSettings;

/// DMB: computer players that come as a mod (OmniAI), beside the ones VCMI builds in. AIFactory is the door for both
class DLL_LINKAGE CDynLibHandler
{
public:
	/// the same as AIFactory's two
	static std::shared_ptr<CGlobalAI> getNewAI(const std::string & name);
	static std::shared_ptr<CBattleGameInterface> getNewBattleAI(const std::string & name);

	/// for AIFactory: a name it does not know itself. VCMI's own AI plays when no mod's library of that name can run
	static std::shared_ptr<CGlobalAI> pluginAdventureAI(const std::string & name);
	static std::shared_ptr<CBattleGameInterface> pluginBattleAI(const std::string & name);

	/// the file name of a library on this system: OmniAI.dll, libOmniAI.so, libOmniAI.dylib
	static std::string libraryFile(const std::string & library);

	/// DMB: why an AI library's ABI number (lib/modding/AIAbi.h) is not the engine's, or nothing when it is.
	/// hasAbi: the library exports GetAiAbiVersion; abi: what it returned; builtFor: GetAiBuiltFor's text, if any
	static std::string abiProblem(bool hasAbi, int abi, const char * builtFor);

	/// DMB: the library an AI name stands for: that of an active mod's AI plugin of that name and kind (modding/AIPlugins.h); for one of VCMI's own, which are part of
	/// the engine, its name alone. Empty if neither can play
	static boost::filesystem::path findAILibrary(const std::string & aiName, bool battle);

	/// DMB (S323, K: "computers should get their ai-type for their name in game"): who really plays when the settings or a seat name `wanted`:
	/// `wanted` itself, or the first of VCMI's own AIs when it cannot load, and then why
	struct Playing
	{
		enum class Why { LOADS, NOT_INSTALLED, OTHER_VERSION, BROKEN };
		std::string name;
		Why why = Why::LOADS;
		/// for the log: the technical reason
		std::string detail;
	};
	static Playing whoPlays(const std::string & wanted, bool battle);
	/// The adventure AI that plays a computer seat: the seat's own choice, else the colour's override, else the launcher's default for an
	/// ally or an enemy of the people playing; each only if it loads (the last resort is VCMI's own)
	static std::string computerSeatAI(const PlayerSettings & seat, bool alliedToHuman);
};
