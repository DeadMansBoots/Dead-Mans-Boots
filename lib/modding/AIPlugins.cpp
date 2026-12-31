/*
 * AIPlugins.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "AIPlugins.h"

#include "AddonCode.h"
#include "AIAbi.h"
#include "CModHandler.h"
#include "ModDescription.h"

#include "../DmbRelease.h"
#include "../GameLibrary.h"
#include "../VCMIDirs.h"
#include "../callback/CDynLibHandler.h"
#include "../json/JsonNode.h"

std::optional<AIPluginInfo> AIPlugins::read(const ModDescription & mod)
{
	const JsonNode & section = mod.getLocalValue("aiPlugin");
	if(!section.isStruct())
		return std::nullopt;

	AIPluginInfo info;
	info.modID = mod.getID();
	info.name = section["name"].String();
	info.library = section["library"].String();
	info.builtFor = section["builtFor"].String();
	if(section["abi"].isNumber())
		info.abi = static_cast<int>(section["abi"].Integer());
	info.thoughts = section["thoughts"].Bool();
	for(const auto & kind : section["kinds"].Vector())
	{
		info.adventure = info.adventure || kind.String() == "adventure";
		info.battle = info.battle || kind.String() == "battle";
	}

	// DMB: the library is one file in the folder the trust check hashes; a path ("../x", "C:/x") would load a file the check never saw
	const bool plainName = info.library != "." && info.library != ".." && info.library.find_first_of("/\\:") == std::string::npos;

	// the library is no resource any filesystem lists, so it is found on disk in the mod's own folder
	const auto folder = AddonCode::modFolder(info.modID);
	if(folder && !info.library.empty() && plainName)
		info.path = *folder / "ai" / CDynLibHandler::libraryFile(info.library);

#ifdef VCMI_DLL_STATIC
	info.problem = "this build of the game cannot load AI libraries";
#else
	if(info.name.empty() || info.library.empty())
		info.problem = "its mod.json gives no name or no library";
	else if(!plainName)
		info.problem = "its library must be a plain file name in its ai folder, and its mod.json gives \"" + info.library + "\"";
	else if(!info.adventure && !info.battle)
		info.problem = "its mod.json names no kind (adventure or battle)";
	else if((info.otherVersion = (info.abi >= 0 ? info.abi != AIAbi::VERSION : info.builtFor != DMB_VERSION_STRING)) && info.abi >= 0)
		// S293 (OmniAI Dev's rerun: both sides read "DMB 0.1.0"): each side's full version name, the beta number included
		info.problem = "it was built for AI ABI " + std::to_string(info.abi) + (info.builtFor.empty() ? std::string() : " (DMB " + info.builtFor + ")")
			+ ", and this game is AI ABI " + std::to_string(AIAbi::VERSION) + " (DMB " DMB_VERSION_STRING "-" DMB_RELEASE_LABEL_TEXT "); rebuild it against the SDK of this DMB";
	else if(info.abi < 0 && info.builtFor != DMB_VERSION_STRING)
		info.problem = "it was built for DMB " + (info.builtFor.empty() ? std::string("(none named)") : info.builtFor) + ", and this is DMB " DMB_VERSION_STRING
			+ "; a plugin built against DMB's AI SDK names its \"abi\" and then loads in every DMB with the same AI ABI";
	else if(!folder)
		info.problem = "its folder was not found";
	else if(boost::system::error_code ec; !boost::filesystem::is_regular_file(info.path, ec))
	{
		// DMB: a folder that cannot be read is this plugin's problem, where the throwing exists() ended the whole list
		if(ec && ec != boost::system::errc::no_such_file_or_directory)
			info.problem = "its library could not be checked: ai/" + CDynLibHandler::libraryFile(info.library) + ": " + ec.message();
		else
			info.problem = "its library is missing: ai/" + CDynLibHandler::libraryFile(info.library);
	}
	else
	{
		bool answerable = false;
		info.problem = AddonCode::trustProblem(info.modID, *folder / "ai", &answerable);
		info.untrusted = !info.problem.empty() && answerable;
	}
#endif
	return info;
}

std::vector<AIPluginInfo> AIPlugins::active()
{
	std::vector<AIPluginInfo> result;
	if(!LIBRARY || !LIBRARY->modh.get())
		return result;

	for(const auto & modID : LIBRARY->modh->getActiveMods())
	{
		auto info = read(LIBRARY->modh->getModInfo(modID));
		if(info)
			result.push_back(*info);
	}
	return result;
}
