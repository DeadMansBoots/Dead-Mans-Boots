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

#include "AIFactory.h"
#include "CGlobalAI.h"

#include "../CConfigHandler.h"
#include "../StartInfo.h"
#include "../modding/AIPlugins.h"
#include "../modding/AIAbi.h"

// DMB: VCMI 1.8.0 builds its own computer players into the engine library (AIFactory.cpp) and dropped the loader for others. This file is that loader, for the
// computer players that come as a mod (OmniAI). The engine is one shared library on the desktop, which a computer player's library links against
#ifdef VCMI_DLL_STATIC
#  define DMB_NO_AI_LIBRARIES
#elif defined(VCMI_WINDOWS)
#  include <windows.h> //for .dll libs
#else
#  include <dlfcn.h>
#endif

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

std::string CDynLibHandler::libraryFile(const std::string & library)
{
#ifdef VCMI_WINDOWS
	return library + ".dll";
#elif defined(VCMI_APPLE)
	return "lib" + library + ".dylib";
#else
	return "lib" + library + ".so";
#endif
}

template<typename rett>
static std::shared_ptr<rett> createAny(const boost::filesystem::path & libpath, const std::string & methodName)
{
#ifdef DMB_NO_AI_LIBRARIES
	throw AIRefused("this build of the game cannot load AI libraries");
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
	if(const std::string problem = CDynLibHandler::abiProblem(getAbi != nullptr, getAbi ? getAbi() : 0, getBuiltFor ? getBuiltFor() : nullptr); !problem.empty())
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
#endif // DMB_NO_AI_LIBRARIES
}

boost::filesystem::path CDynLibHandler::findAILibrary(const std::string & aiName, bool battle)
{
	if(AIFactory::isBuiltIn(aiName, battle))
		return aiName;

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
}

/// VCMI's own AIs, tried in this order when the one asked for cannot run
static std::vector<std::string> aiFallbacks(bool battle)
{
	return battle ? std::vector<std::string>{"BattleAI", "StupidAI"} : std::vector<std::string>{"Nullkiller2", "EmptyAI"};
}

#ifndef DMB_NO_AI_LIBRARIES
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
	if(AIFactory::isBuiltIn(wanted, battle))
		return result;
	const auto useOwn = [&result, battle]() // the first of VCMI's own that this build has
	{
		for(const auto & fallback : aiFallbacks(battle))
			if(AIFactory::isBuiltIn(fallback, battle))
			{
				result.name = fallback;
				break;
			}
		return result;
	};
	if(wanted.empty()) // nobody chose one: no fault, and the messages name the one that plays
		return useOwn();
	result.why = Playing::Why::NOT_INSTALLED;
	result.detail = wanted == "Nullkiller" ? "VCMI 1.8.0 no longer has the first Nullkiller" : "no active mod provides it";
#ifndef DMB_NO_AI_LIBRARIES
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
#endif
	return useOwn();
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

/// The computer player `name` out of an active mod; when none can run, VCMI's own plays and the log says why. A plugin DMB's mod catalog does not vouch for and the
/// player has not allowed is refused by findAILibrary, and no other plays in its place
template<typename rett>
static std::shared_ptr<rett> fromPlugin(const std::string & name, bool battle, std::shared_ptr<rett> (*builtIn)(const std::string &))
{
	std::string why = "it is not installed or cannot load";
	if(const boost::filesystem::path path = CDynLibHandler::findAILibrary(name, battle); !path.empty())
	{
		logGlobal->info("Opening %s from %s", name, path.string());
		try
		{
			auto ret = createAny<rett>(path, battle ? "GetNewBattleAI" : "GetNewAI");
			ret->dllName = name;
			return ret;
		}
		catch(const std::exception & e)
		{
			why = e.what();
		}
	}
	for(const auto & fallback : aiFallbacks(battle))
	{
		if(fallback == name || !AIFactory::isBuiltIn(fallback, battle))
			continue;
		logGlobal->warn("AI %s cannot be used: %s; %s plays instead", name, why, fallback);
		return builtIn(fallback);
	}
	throw std::runtime_error("AI " + name + " cannot be used: " + why + ", and this build has none of its own");
}

std::shared_ptr<CGlobalAI> CDynLibHandler::pluginAdventureAI(const std::string & name)
{
	return fromPlugin<CGlobalAI>(name, false, &AIFactory::createAdventureAI);
}

std::shared_ptr<CBattleGameInterface> CDynLibHandler::pluginBattleAI(const std::string & name)
{
	return fromPlugin<CBattleGameInterface>(name, true, &AIFactory::createBattleAI);
}

std::shared_ptr<CGlobalAI> CDynLibHandler::getNewAI(const std::string & name)
{
	return AIFactory::createAdventureAI(name);
}

std::shared_ptr<CBattleGameInterface> CDynLibHandler::getNewBattleAI(const std::string & name)
{
	return AIFactory::createBattleAI(name);
}
