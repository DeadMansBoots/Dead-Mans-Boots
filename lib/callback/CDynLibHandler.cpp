/*
 * CDynLibHandler.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "CDynLibHandler.h"

#include "CGlobalAI.h"

#include "../VCMIDirs.h"
#include "../CConfigHandler.h"
#include "../StartInfo.h"
#include "../modding/AIPlugins.h"
#include "../modding/AIAbi.h"

#ifdef STATIC_AI
#  ifdef ENABLE_NULLKILLER_AI
#    include "../../AI/Nullkiller/AIGateway.h"
#  endif
#  ifdef ENABLE_NULLKILLER2_AI
#    include "../../AI/Nullkiller2/AIGateway.h"
#  endif
#  ifdef ENABLE_BATTLE_AI
#    include "../../AI/BattleAI/BattleAI.h"
#  endif
#  ifdef ENABLE_STUPID_AI
#    include "../../AI/StupidAI/StupidAI.h"
#  endif
#  ifdef ENABLE_MMAI
#    include "../../AI/MMAI/MMAI.h"
#  endif
#  include "../../AI/EmptyAI/CEmptyAI.h"
#else
# ifdef VCMI_WINDOWS
#  include <windows.h> //for .dll libs
# else
#  include <dlfcn.h>
# endif // VCMI_WINDOWS
#endif // STATIC_AI

VCMI_LIB_NAMESPACE_BEGIN

/// DMB: a library the game will not run (its ABI number is not the engine's, or its factory gave no AI); the game's own AI plays instead
class AIRefused : public std::runtime_error
{
public:
	using std::runtime_error::runtime_error;
};

/// DMB: a library the game will not run because its ABI number is not the engine's (lib/modding/AIAbi.h)
class AIAbiMismatch : public AIRefused
{
public:
	using AIRefused::AIRefused;
};

std::string CDynLibHandler::abiProblem(bool hasAbi, int abi, const char * builtFor)
{
	if(hasAbi && abi == AIAbi::VERSION)
		return {};
	if(!hasAbi)
		return "it carries no AI ABI number (it was built before DMB checked them, or without DMB's AI SDK); rebuild it against the SDK "
			"of this DMB (AI ABI " + std::to_string(AIAbi::VERSION) + ", DMB " DMB_VERSION_STRING ")";
	return "it was built for AI ABI " + std::to_string(abi) + (builtFor && *builtFor ? std::string(" (DMB ") + builtFor + ")" : std::string())
		+ ", and this game is AI ABI " + std::to_string(AIAbi::VERSION) + " (DMB " DMB_VERSION_STRING "); rebuild it against the SDK of this DMB";
}

/// `checkAbi`: an AI library carries the AI ABI number; a scripting module does not, and is not refused for that
template<typename rett>
std::shared_ptr<rett> createAny(const boost::filesystem::path & libpath, const std::string & methodName, bool checkAbi = true)
{
#ifdef STATIC_AI
	// android currently doesn't support loading libs dynamically, so the access to the known libraries
	// is possible only via specializations of this template
	throw std::runtime_error("Could not resolve ai library " + libpath.generic_string());
#else
	using TGetAIFun = void (*)(std::shared_ptr<rett> &);
	using TGetNameFun = void (*)(char *);

	// DMB: GetAiName writes a C string of its own length and takes no size, so nothing here can bound it. The buffer is generous, and the check
	// after the call refuses a name that filled it; a name of 1024 characters or more has already run past it by then, so a plugin's name
	// must stay under 1024 characters (the old buffer held 149)
	std::array<char, 1024> temp{};

	TGetAIFun getAI = nullptr;
	TGetNameFun getName = nullptr;
	using TGetAbiFun = int (*)();
	using TGetBuiltForFun = const char * (*)();
	TGetAbiFun getAbi = nullptr;
	TGetBuiltForFun getBuiltFor = nullptr;

#ifdef VCMI_WINDOWS
#ifdef __MINGW32__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-function-type"
#endif
	HMODULE dll = LoadLibraryExW(libpath.c_str(), NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
	if (dll)
	{
		getName = reinterpret_cast<TGetNameFun>(GetProcAddress(dll, "GetAiName"));
		getAI = reinterpret_cast<TGetAIFun>(GetProcAddress(dll, methodName.c_str()));
		getAbi = reinterpret_cast<TGetAbiFun>(GetProcAddress(dll, "GetAiAbiVersion"));
		getBuiltFor = reinterpret_cast<TGetBuiltForFun>(GetProcAddress(dll, "GetAiBuiltFor"));
	}
#ifdef __MINGW32__
#pragma GCC diagnostic pop
#endif
#else // !VCMI_WINDOWS
	void *dll = dlopen(libpath.string().c_str(), RTLD_LOCAL | RTLD_LAZY);
	if (dll)
	{
		getName = reinterpret_cast<TGetNameFun>(dlsym(dll, "GetAiName"));
		getAI = reinterpret_cast<TGetAIFun>(dlsym(dll, methodName.c_str()));
		getAbi = reinterpret_cast<TGetAbiFun>(dlsym(dll, "GetAiAbiVersion"));
		getBuiltFor = reinterpret_cast<TGetBuiltForFun>(dlsym(dll, "GetAiBuiltFor"));
	}
	else
	{
		logGlobal->error("Cannot open dynamic library '%s'. Reason: %s", libpath.string(), dlerror());
	}
#endif // VCMI_WINDOWS

	if (!dll)
	{
		logGlobal->error("Cannot open dynamic library (%s). Throwing...", libpath.string());
		throw std::runtime_error("Cannot open dynamic library");
	}
	else if(!getName || !getAI)
	{
		logGlobal->error("%s does not export method %s", libpath.string(), methodName);
#ifdef VCMI_WINDOWS
		FreeLibrary(dll);
#else
		dlclose(dll);
#endif
		throw std::runtime_error("Cannot find method " + methodName);
	}

	// DMB: the library's ABI number is read from the library itself, before anything of it runs
	if(const std::string problem = checkAbi ? CDynLibHandler::abiProblem(getAbi != nullptr, getAbi ? getAbi() : 0, getBuiltFor ? getBuiltFor() : nullptr) : std::string(); !problem.empty())
	{
		logGlobal->error("%s cannot be used: %s", libpath.string(), problem);
#ifdef VCMI_WINDOWS
		FreeLibrary(dll);
#else
		dlclose(dll);
#endif
		throw AIAbiMismatch(problem);
	}

	getName(temp.data());
	if(temp.back() != '\0')
	{
		logGlobal->error("%s gives a name longer than %d characters", libpath.string(), static_cast<int>(temp.size() - 1));
#ifdef VCMI_WINDOWS
		FreeLibrary(dll);
#else
		dlclose(dll);
#endif
		throw AIRefused("its GetAiName gives a name longer than " + std::to_string(temp.size() - 1) + " characters");
	}
	logGlobal->info("Loaded %s", temp.data());

	std::shared_ptr<rett> ret;
	getAI(ret);
	if(!ret)
	{
		// DMB: a factory that gives no AI is refused here, so the caller never runs on an empty pointer
		logGlobal->error("%s: %s gave no AI", libpath.string(), methodName);
#ifdef VCMI_WINDOWS
		FreeLibrary(dll);
#else
		dlclose(dll);
#endif
		throw AIRefused("its " + methodName + " gave no AI");
	}

	return ret;
#endif // STATIC_AI
}

#ifdef STATIC_AI

template<>
std::shared_ptr<CGlobalAI> createAny(const boost::filesystem::path & libpath, const std::string & methodName, bool checkAbi)
{
#ifdef ENABLE_NULLKILLER2_AI
	if(libpath.stem() == "libNullkiller2")
		return std::make_shared<NK2AI::AIGateway>();
#endif

#ifdef ENABLE_NULLKILLER_AI
	if(libpath.stem() == "libNullkiller")
		return std::make_shared<NKAI::AIGateway>();
#endif

	return std::make_shared<CEmptyAI>();
}

template<>
std::shared_ptr<CBattleGameInterface> createAny(const boost::filesystem::path & libpath, const std::string & methodName, bool checkAbi)
{
#ifdef ENABLE_BATTLE_AI
	if(libpath.stem() == "libBattleAI")
		return std::make_shared<CBattleAI>();
#endif

#ifdef ENABLE_STUPID_AI
	if(libpath.stem() == "libStupidAI")
		return std::make_shared<CStupidAI>();
#endif

#ifdef ENABLE_MMAI
	if(libpath.stem() == "libMMAI")
		return std::make_shared<MMAI::BAI::Router>();
#endif

	return std::make_shared<CEmptyAI>();
}

#endif // STATIC_AI

boost::filesystem::path CDynLibHandler::findAILibrary(const std::string & aiName, bool battle)
{
#ifdef STATIC_AI
	// no libraries to look for: createAny picks the built-in AI by name
	return VCMIDirs::get().fullLibraryPath("AI", aiName);
#else
	const boost::filesystem::path stock = VCMIDirs::get().fullLibraryPath("AI", aiName);
	if(boost::filesystem::exists(stock))
		return stock;

	for(const auto & plugin : AIPlugins::active())
	{
		if(plugin.name != aiName || !(battle ? plugin.battle : plugin.adventure))
			continue;
		if(plugin.problem.empty())
			return plugin.path;
		// DMB (rule 38): code DMB's mod catalog does not vouch for runs only after the player answered its notice (CServerHandler::sendStartGame asks at
		// every start). One that reaches here unanswered is refused, and no stock AI plays in its place
		if(plugin.untrusted)
		{
			logGlobal->error("AI plugin %s (mod %s) is refused: %s, and the player has not chosen to run it anyway", plugin.name, plugin.modID, plugin.problem);
			throw std::runtime_error("AI plugin " + plugin.name + " cannot run: " + plugin.problem + ", and the player has not chosen to run it anyway");
		}
		logGlobal->warn("AI plugin %s (mod %s) cannot load: %s", plugin.name, plugin.modID, plugin.problem);
	}
	return {};
#endif
}

/// VCMI's own AIs, tried in this order when the one asked for cannot run
static std::vector<std::string> aiFallbacks(bool battle)
{
	return battle ? std::vector<std::string>{"BattleAI", "StupidAI"} : std::vector<std::string>{"Nullkiller2", "Nullkiller", "EmptyAI"};
}

#ifndef STATIC_AI
/// A plugin's library asked for its AI ABI number without making any AI: a mod.json can promise a version the library is not. Asked once for
/// each file as it is (the lobby draws its seats often)
static CDynLibHandler::Playing::Why probeLibrary(const boost::filesystem::path & libpath, bool battle, std::string & detail)
{
	using Why = CDynLibHandler::Playing::Why;
	static std::mutex mutex;
	static std::map<std::string, std::pair<Why, std::string>> known;
	boost::system::error_code ec;
	const std::string key = libpath.string() + (battle ? "|battle|" : "|adventure|") + std::to_string(boost::filesystem::file_size(libpath, ec)) + "|"
		+ std::to_string(static_cast<int64_t>(boost::filesystem::last_write_time(libpath, ec)));
	const std::scoped_lock lock(mutex);
	if(const auto found = known.find(key); found != known.end())
	{
		detail = found->second.second;
		return found->second.first;
	}
	const auto answer = [&](Why why, const std::string & text)
	{
		known[key] = {why, text};
		detail = text;
		return why;
	};
	const char * const factory = battle ? "GetNewBattleAI" : "GetNewAI";
	using TGetAbiFun = int (*)();
	using TGetBuiltForFun = const char * (*)();
#ifdef VCMI_WINDOWS
	HMODULE dll = LoadLibraryExW(libpath.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
	if(!dll)
		return answer(Why::BROKEN, "its library cannot be opened (Windows error " + std::to_string(GetLastError()) + ")");
	const bool complete = GetProcAddress(dll, "GetAiName") && GetProcAddress(dll, factory);
	const auto getAbi = reinterpret_cast<TGetAbiFun>(GetProcAddress(dll, "GetAiAbiVersion"));
	const auto getBuiltFor = reinterpret_cast<TGetBuiltForFun>(GetProcAddress(dll, "GetAiBuiltFor"));
#else
	void * dll = dlopen(libpath.string().c_str(), RTLD_LOCAL | RTLD_LAZY);
	if(!dll)
		return answer(Why::BROKEN, "its library cannot be opened");
	const bool complete = dlsym(dll, "GetAiName") && dlsym(dll, factory);
	const auto getAbi = reinterpret_cast<TGetAbiFun>(dlsym(dll, "GetAiAbiVersion"));
	const auto getBuiltFor = reinterpret_cast<TGetBuiltForFun>(dlsym(dll, "GetAiBuiltFor"));
#endif
	const std::string other = CDynLibHandler::abiProblem(getAbi != nullptr, getAbi ? getAbi() : 0, getBuiltFor ? getBuiltFor() : nullptr);
#ifdef VCMI_WINDOWS
	FreeLibrary(dll);
#else
	dlclose(dll);
#endif
	if(!complete)
		return answer(Why::BROKEN, std::string("its library does not export GetAiName and ") + factory);
	return other.empty() ? answer(Why::LOADS, "") : answer(Why::OTHER_VERSION, other);
}
#endif

CDynLibHandler::Playing CDynLibHandler::whoPlays(const std::string & wanted, bool battle)
{
	Playing result{wanted, Playing::Why::LOADS, {}};
#ifndef STATIC_AI
	if(wanted.empty() || boost::filesystem::exists(VCMIDirs::get().fullLibraryPath("AI", wanted)))
		return result;
	result.why = Playing::Why::NOT_INSTALLED;
	result.detail = "no active mod provides it";
	for(const auto & plugin : AIPlugins::active())
	{
		if(plugin.name != wanted || !(battle ? plugin.battle : plugin.adventure))
			continue;
		if(plugin.untrusted) // the start asks about it before it runs (CServerHandler::aiPluginsAnswered)
			return {wanted, Playing::Why::LOADS, {}};
		if(plugin.problem.empty())
		{
			result.why = probeLibrary(plugin.path, battle, result.detail);
			if(result.why == Playing::Why::LOADS)
				return result;
		}
		else
		{
			result.why = plugin.otherVersion ? Playing::Why::OTHER_VERSION : Playing::Why::BROKEN;
			result.detail = plugin.problem;
		}
	}
	for(const auto & fallback : aiFallbacks(battle))
		if(boost::filesystem::exists(VCMIDirs::get().fullLibraryPath("AI", fallback)))
		{
			result.name = fallback;
			break;
		}
#endif
	return result;
}

std::string CDynLibHandler::computerSeatAI(const PlayerSettings & seat, bool alliedToHuman)
{
	const auto loads = [](const std::string & ai) { return !ai.empty() && whoPlays(ai, false).why == Playing::Why::LOADS; };
	if(loads(seat.aiAdventure))
		return seat.aiAdventure;
	const JsonNode & overrides = settings["ai"]["playerAIOverrides"];
	const std::string own = overrides[seat.color.toString()].String();
	if(loads(own))
		return own;
	return whoPlays(settings["ai"][alliedToHuman ? "adventureAlliedAI" : "adventureEnemyAI"].String(), false).name;
}

template<typename rett>
std::shared_ptr<rett> createAnyAI(const std::string & dllname, const std::string & methodName)
{
	const bool battle = methodName == "GetNewBattleAI";
	std::string name = dllname;
	boost::filesystem::path filePath = CDynLibHandler::findAILibrary(name, battle);

	// DMB: an AI the settings name but the game does not have (a plugin removed, or built for another DMB, say)
	// falls back to the first of VCMI's own that is here, where it used to end the game. A plugin DMB's mod
	// catalog does not vouch for never gets here: findAILibrary refuses it
	if(filePath.empty())
	{
		for(const auto & fallback : aiFallbacks(battle))
		{
			filePath = CDynLibHandler::findAILibrary(fallback, battle);
			if(!filePath.empty())
			{
				logGlobal->warn("AI %s is not installed or cannot load; %s plays instead", dllname, fallback);
				name = fallback;
				break;
			}
		}
		if(filePath.empty())
			filePath = VCMIDirs::get().fullLibraryPath("AI", dllname); // nothing better: fail as before
	}

	logGlobal->info("Opening %s from %s", name, filePath.string());
	std::shared_ptr<rett> ret;
	try
	{
		ret = createAny<rett>(filePath, methodName);
	}
	catch(const AIRefused & refusal)
	{
		// DMB: a library built for another AI ABI, or whose factory gave no AI, is not run; VCMI's own AI plays, as when the plugin is
		// missing, and the log says why
		logGlobal->warn("AI %s is refused: %s", name, refusal.what());
		for(const auto & fallback : aiFallbacks(battle))
		{
			const auto path = CDynLibHandler::findAILibrary(fallback, battle);
			if(path.empty() || fallback == name)
				continue;
			try
			{
				logGlobal->info("Opening %s from %s", fallback, path.string());
				ret = createAny<rett>(path, methodName);
				name = fallback;
				break;
			}
			catch(const std::exception & e)
			{
				logGlobal->warn("AI %s cannot be used either: %s", fallback, e.what());
			}
		}
		if(!ret)
			throw;
	}
	ret->dllName = name;
	return ret;
}

std::shared_ptr<CGlobalAI> CDynLibHandler::getNewAI(const std::string & dllname)
{
	return createAnyAI<CGlobalAI>(dllname, "GetNewAI");
}

std::shared_ptr<CBattleGameInterface> CDynLibHandler::getNewBattleAI(const std::string & dllname)
{
	return createAnyAI<CBattleGameInterface>(dllname, "GetNewBattleAI");
}

#if SCRIPTING_ENABLED
std::shared_ptr<scripting::Module> CDynLibHandler::getNewScriptingModule(const boost::filesystem::path & dllname)
{
	return createAny<scripting::Module>(dllname, "GetNewModule", false);
}
#endif

VCMI_LIB_NAMESPACE_END
