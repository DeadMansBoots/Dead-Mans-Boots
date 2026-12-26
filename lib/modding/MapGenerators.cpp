/*
 * MapGenerators.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "MapGenerators.h"

#include "AddonCode.h"
#include "CModHandler.h"
#include "ModDescription.h"

#include "../GameLibrary.h"
#include "../LoadProgress.h"
#include "../ScopeGuard.h"
#include "../StartInfo.h"
#include "../texts/CGeneralTextHandler.h"
#include "../VCMIDirs.h"
#include "../filesystem/Filesystem.h"
#include "../json/JsonNode.h"
#include "../rmg/CMapGenOptions.h"

#include <fstream>

#include <boost/algorithm/string.hpp>

#if BOOST_VERSION >= 108600
// the v1 API, as the engine's own launcher code uses it
#include <boost/process/v1/child.hpp>
#include <boost/process/v1/io.hpp>
#include <boost/process/v1/extend.hpp>
#ifdef VCMI_WINDOWS
#include <boost/process/v1/windows.hpp>
#endif
#else
#include <boost/process/child.hpp>
#include <boost/process/io.hpp>
#include <boost/process/extend.hpp>
#ifdef VCMI_WINDOWS
#include <boost/process/windows.hpp>
#endif
#endif

#ifdef VCMI_WINDOWS
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

VCMI_LIB_NAMESPACE_BEGIN

namespace
{
/// S699, S701, S702: the generator is a tree of programs (cmd.exe starts node through generate.cmd), and ending the child ends cmd.exe
/// only; the node under it kept running, at full speed, after a limit, a cancel or a quit. On Windows the tree lives in a job object
/// that is set to kill everything in it when it is closed, so it ends whole however the game ends: a cancel, the run finishing,
/// an exception, the game quitting, and a crash of the game itself (the handle closes with the process)
class ProcessTree
{
#ifdef VCMI_WINDOWS
	HANDLE job = nullptr;
#endif
	std::atomic<bool> joined{false};

public:
	ProcessTree()
	{
#ifdef VCMI_WINDOWS
		job = CreateJobObjectW(nullptr, nullptr);
		if(job)
		{
			JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
			info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
			if(!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &info, sizeof(info)))
			{
				logGlobal->warn("Map generator: the job object could not be set to end its programs when closed (error %d)", static_cast<int>(GetLastError()));
				CloseHandle(job);
				job = nullptr;
			}
		}
		else
			logGlobal->warn("Map generator: no job object could be made (error %d)", static_cast<int>(GetLastError()));
#endif
	}

	~ProcessTree()
	{
#ifdef VCMI_WINDOWS
		if(job)
			CloseHandle(job); // ends every program still in it
#endif
	}

	ProcessTree(const ProcessTree &) = delete;
	ProcessTree & operator=(const ProcessTree &) = delete;

	/// puts the freshly started (still suspended) process in the tree; false when that failed
	bool add(void * process)
	{
#ifdef VCMI_WINDOWS
		if(job && AssignProcessToJobObject(job, static_cast<HANDLE>(process)))
		{
			joined = true;
			return true;
		}
		logGlobal->warn("Map generator: its process could not be put in the job object (error %d); only the first program is ended when it is cancelled", static_cast<int>(GetLastError()));
#endif
		return false;
	}

	/// ends every program of the tree, or only `first` when the tree could not be made
	void end(boost::process::child & first)
	{
#ifdef VCMI_WINDOWS
		if(joined)
		{
			TerminateJobObject(job, 1);
			return;
		}
#endif
		first.terminate();
	}
};

/// the game is a window program, so on Windows a console program it starts, cmd.exe for a .cmd
/// included, would open a console window over the game unless told not to. S699: on Windows the process
/// starts suspended and runs once it is in `tree`, so nothing it starts can be outside the job
template<typename... Properties>
std::unique_ptr<boost::process::child> startChild(const std::shared_ptr<ProcessTree> & tree, Properties &&... properties)
{
#ifdef VCMI_WINDOWS
	return std::make_unique<boost::process::child>(std::forward<Properties>(properties)..., boost::process::windows::create_no_window,
		boost::process::extend::on_setup = [](auto & exec) { exec.creation_flags |= CREATE_SUSPENDED; },
		boost::process::extend::on_success = [tree](auto & exec)
		{
			tree->add(exec.proc_info.hProcess);
			ResumeThread(exec.proc_info.hThread);
		});
#else
	return std::make_unique<boost::process::child>(std::forward<Properties>(properties)...);
#endif
}

std::atomic<int> cancelEpoch{0};
std::atomic<int> runsAnnouncing{0};

std::mutex phaseMutex;
MapGenerators::Phase phaseNow;

void setPhase(const MapGenerators::Phase & phase)
{
	std::scoped_lock lock(phaseMutex);
	phaseNow = phase;
}

/// The stages a generator announced in its log since `offset`, whole lines only (a line still being
/// written is read next time): the last one becomes the current phase and sets `progress`
void readPhases(const MapGeneratorInfo & generator, const boost::filesystem::path & logPath, std::streamoff & offset, Load::Progress * progress)
{
	std::ifstream log(logPath.c_str(), std::ios::binary);
	if(!log || !log.seekg(offset))
		return;
	std::string line;
	std::optional<MapGenerators::Phase> latest;
	while(std::getline(log, line))
	{
		if(log.eof())
			break;
		offset = log.tellg();
		boost::algorithm::trim_right(line);
		if(!boost::algorithm::starts_with(line, "[phase] "))
			continue;
		std::istringstream fields(line.substr(8));
		MapGenerators::Phase phase;
		char slash = 0;
		std::string id;
		if(!(fields >> phase.step >> slash >> phase.total >> id) || slash != '/' || phase.step < 1 || phase.total < phase.step)
			continue;
		const TextIdentifier textID("vcmi.mapGen.phase." + id);
		if(LIBRARY && LIBRARY->generaltexth && LIBRARY->generaltexth->identifierExists(textID))
			phase.text = LIBRARY->generaltexth->translate(textID.get());
		latest = phase;
	}
	if(!latest)
		return;
	logGlobal->debug("Map generator %s: stage %d of %d, %s", generator.name, latest->step, latest->total, latest->text);
	setPhase(*latest);
	if(progress)
		progress->set(static_cast<Load::Type>(int64_t{std::numeric_limits<Load::Type>::max()} * (latest->step - 1) / latest->total)); // DMB: in 64 bits, a step past 8 million overflowed int
}
}

MapGenerators::Phase MapGenerators::currentPhase()
{
	std::scoped_lock lock(phaseMutex);
	return phaseNow;
}

std::optional<MapGeneratorInfo> MapGenerators::read(const ModDescription & mod)
{
	const JsonNode & section = mod.getLocalValue("mapGenerator");
	if(!section.isStruct())
		return std::nullopt;

	MapGeneratorInfo info;
	info.modID = mod.getID();
	info.name = section["name"].String();
	info.tab = section["tab"].String();
	info.atBegin = section["atBegin"].Bool();
	for(const auto & argument : section["arguments"].Vector())
		info.arguments.insert(argument.String());
	const std::string command = boost::filesystem::path(section["command"].String()).lexically_normal().generic_string();

	const auto folder = AddonCode::modFolder(info.modID);
	if(folder)
	{
		info.codeFolder = *folder / "generator";
		info.command = *folder / command;
	}

	bool tabFound = false;
	try
	{
		// the mod's own filesystem, so two generators' layouts never shadow each other
		tabFound = !info.tab.empty() && CResourceHandler::get(info.modID)->existsResource(JsonPath::builtin(info.tab));
	}
	catch(const std::out_of_range &)
	{
		// the mod's filesystem is not loaded: the mod is not active
	}

	if(info.name.empty() || command.empty() || info.tab.empty())
		info.problem = "its mod.json gives no name, command or tab";
	else if(!boost::starts_with(command, "generator/") || boost::contains(command, ".."))
		info.problem = "its command is not inside the mod's generator folder";
	else if(!folder)
		info.problem = "its folder was not found";
	else if(!boost::filesystem::exists(info.command))
		info.problem = "its command is missing: " + command;
	else if(!tabFound)
		info.problem = "its tab layout is missing from the mod: " + info.tab;
	return info;
}

std::vector<MapGeneratorInfo> MapGenerators::active()
{
	std::vector<MapGeneratorInfo> result;
	if(!LIBRARY || !LIBRARY->modh)
		return result;

	for(const auto & modID : LIBRARY->modh->getActiveMods())
	{
		auto info = read(LIBRARY->modh->getModInfo(modID));
		if(info)
			result.push_back(*info);
	}
	return result;
}

std::vector<std::string> MapGenerators::gameArguments(const MapGeneratorInfo & generatorInfo, const CMapGenOptions & options, const StartInfo & start, int seed,
	boost::filesystem::path & outPath)
{
	const MapGeneratorInfo * generator = &generatorInfo;
	// the generator's settings as the host's lobby tab left them (MapGenTab::updateMapInfoByHost)
	const JsonNode & chosen = options.getExternalSettings();
	const auto mapSetting = [&chosen](const std::string & key) -> const JsonNode &
	{
		return chosen["map"][key];
	};

	// the game's players as the lobby left them, in colour order (playerInfos is a map by colour): the
	// first colours, red, blue, tan and on, as the lobby's slots are (its counts are never Random,
	// MapGenTab::updateMapInfoByHost), which is where a generator places its players
	int players = 0;
	int seated = 0;
	std::vector<std::string> factions;
	std::vector<std::string> humanColors;
	std::map<TeamID, std::vector<std::string>> teams;
	for(const auto & [color, player] : start.playerInfos)
	{
		players++;
		const std::string colorName = color.toString();
		if(player.isControlledByHuman())
		{
			seated++;
			humanColors.push_back(colorName);
		}
		factions.push_back(player.castle == FactionID::RANDOM || !player.castle.hasValue() ? "random" : FactionID::encode(player.castle.getNum()));
		const auto & settings = options.getPlayersSettings();
		if(const auto found = settings.find(color); found != settings.end() && found->second.getTeam() != TeamID::NO_TEAM)
			teams[found->second.getTeam()].push_back(colorName);
	}
	std::string teamList;
	for(const auto & team : teams)
		if(team.second.size() > 1)
			teamList += (teamList.empty() ? "" : ";") + boost::algorithm::join(team.second, ",");
	// The players only the computer takes are the options' count: VCMI's lobby shows every slot of a
	// random map as a human's or the computer's, and its own generator picks the computer's only when
	// it runs. Never fewer human slots than the humans seated.
	const int compOnlyCount = options.getCompOnlyPlayerCount() == CMapGenOptions::RANDOM_SIZE ? 0 : options.getCompOnlyPlayerCount();
	const int humans = std::max(players - std::clamp(compOnlyCount, 0, players), seated);
	int playersGiven = players;
	int humansGiven = humans;
	int compOnlyGiven = players - humans;
	const bool takesColours = generator->arguments.count("humanColors") != 0;
	if(takesColours)
	{
		// the lobby left a count on Random unrolled (MapGenTab::lobbyOptions): the generator rolls it, and
		// the seated humans keep the colours they took (--humanColors); -1 is Random
		const int optionsHumans = options.getHumanOrCpuPlayerCount();
		const int optionsCompOnly = options.getCompOnlyPlayerCount();
		humansGiven = optionsHumans == CMapGenOptions::RANDOM_SIZE ? -1 : std::max(optionsHumans, seated);
		compOnlyGiven = optionsCompOnly == CMapGenOptions::RANDOM_SIZE ? -1 : optionsCompOnly;
		playersGiven = humansGiven < 0 || compOnlyGiven < 0 ? -1 : humansGiven + compOnlyGiven;
	}

	const auto outDir = VCMIDirs::get().userDataPath() / "Maps" / "RandomMaps";
	// a size left on Random (-1) with no custom size is rolled by the generator from the seed (the lobby shows a middle size meanwhile)
	const bool randomSize = mapSetting("size").isNumber() && mapSetting("size").Integer() < 0
		&& !(mapSetting("width").isNumber() && mapSetting("width").Integer() > 0 && mapSetting("height").isNumber() && mapSetting("height").Integer() > 0);
	outPath = outDir / ("mapgen_" + (randomSize ? std::string("random") : std::to_string(options.getWidth()) + "x" + std::to_string(options.getHeight()))
		+ "_p" + (playersGiven < 0 ? std::string("R") : std::to_string(playersGiven)) + "_s" + std::to_string(seed) + ".vmap");

	std::vector<std::string> args {
		"--w", randomSize ? std::string("random") : std::to_string(options.getWidth()),
		"--h", randomSize ? std::string("random") : std::to_string(options.getHeight()),
		"--players", std::to_string(playersGiven),
		"--humans", std::to_string(humansGiven),
		"--seed", std::to_string(seed),
		"--out", outPath.string(),
		// each player's town, in colour order, and the players only the computer takes (MapGen's flags,
		// September 27th). With --humanColors the lobby's slots are every colour from red, so each entry
		// is that colour's town.
		"--factions", boost::algorithm::join(factions, ","),
		"--bio.compOnly", std::to_string(compOnlyGiven),
	};
	if(options.getLevels() > 1)
	{
		args.push_back("--underground");
		args.push_back("1");
	}
	if(!teamList.empty())
	{
		args.push_back("--teams");
		args.push_back(teamList);
	}
	// the colours the seated humans took in the lobby, for a generator that takes them: the player count
	// stays a surprise until Begin, as in VCMI, so the humans are not always the first colours (K)
	if(takesColours && !humanColors.empty())
	{
		args.push_back("--humanColors");
		args.push_back(boost::algorithm::join(humanColors, ","));
	}
	// the heroes the players picked in the lobby, for a generator that declares the "heroes" argument: it never places those heroes (a prison hero equal to a
	// pick cost the player the pick, K, October 14th). Colour=hero pairs, only the players who picked one.
	if(generator->arguments.count("heroes"))
	{
		std::vector<std::string> picked;
		for(const auto & [color, player] : start.playerInfos)
			if(player.hero.isValid())
				picked.push_back(color.toString() + "=" + HeroTypeID::encode(player.hero.getNum()));
		if(!picked.empty())
		{
			args.push_back("--heroes");
			args.push_back(boost::algorithm::join(picked, ","));
		}
	}
	args.push_back("--declaremods");
	args.push_back(mapSetting("declareMods").isNumber() && mapSetting("declareMods").Integer() ? "1" : "0");
	const auto noTrailingSlash = [](std::string s)
	{
		while(s.size() > 3 && (s.back() == '\\' || s.back() == '/'))
			s.pop_back();
		return s;
	};
	const auto dataPaths = VCMIDirs::get().dataPaths();
	if(!dataPaths.empty())
	{
		args.push_back("--vcmiroot");
		args.push_back(noTrailingSlash(boost::filesystem::absolute(dataPaths.front()).lexically_normal().string()));
	}
	args.push_back("--vcmiuserdir");
	args.push_back(noTrailingSlash(VCMIDirs::get().userDataPath().lexically_normal().string()));
	if(mapSetting("template").isString() && !mapSetting("template").String().empty())
	{
		args.push_back("--template");
		args.push_back(mapSetting("template").String());
	}
	if(chosen["preset"].isString() && !chosen["preset"].String().empty())
	{
		args.push_back("--preset");
		args.push_back(chosen["preset"].String());
	}
	// a setting the tab never stored is absent, and the generator uses its own default; compOnly is
	// the game's count, given above (the tab's may say Random)
	for(const auto & lever : chosen["params"].Struct())
	{
		if(!lever.second.isNumber() || lever.first == "compOnly")
			continue;
		std::ostringstream value;
		value << lever.second.Float();
		// rivers is a generator flag of its own, not a --bio setting
		args.push_back(lever.first == "rivers" ? "--rivers" : "--bio." + lever.first);
		args.push_back(value.str());
	}
	if(generator->arguments.count("settingsVersion") && chosen["settingsVersion"].isNumber()) // S385: the numbers above are the player's own
	{
		args.push_back("--settingsVersion");
		args.push_back(std::to_string(chosen["settingsVersion"].Integer()));
	}
	return args;
}

std::optional<int> MapGenerators::forgetOldDefaults(JsonNode & store, const JsonNode & list)
{
	const JsonNode & stored = store;
	const JsonNode & version = list["settingsVersion"];
	if(!version.isNumber() || (stored["settingsVersion"].isNumber() && stored["settingsVersion"].Integer() >= version.Integer()))
		return std::nullopt;

	int erased = 0;
	if(stored["params"].isStruct())
	{
		JsonMap & params = store["params"].Struct();
		for(const auto & [lever, defaults] : list["params"].Struct())
		{
			const auto found = params.find(lever);
			if(found == params.end() || !found->second.isNumber())
				continue;
			const double value = found->second.Float();
			for(const auto & old : defaults.Vector())
				if(old.isNumber() && std::abs(value - old.Float()) <= 1e-6 * std::max(1.0, std::abs(old.Float())))
				{
					params.erase(found);
					++erased;
					break;
				}
		}
	}
	store["settingsVersion"].Integer() = version.Integer();
	return erased;
}

bool MapGenerators::settleWaterTemplate(JsonNode & store, const JsonNode & layoutDefaults)
{
	constexpr int CONTENT_NONE = 0;
	constexpr int CONTENT_NORMAL = 1;
	constexpr int CONTENT_TEMPLATE = 3;
	constexpr int SHAPE_TEMPLATE = 8;

	const JsonNode & rest = layoutDefaults["params"]["waterContent"];
	const JsonNode & stored = store;
	if(!rest.isNumber() || rest.Integer() != CONTENT_TEMPLATE || stored["waterTemplate"].isNumber())
		return false;

	const JsonNode & params = stored["params"];
	const double amount = params["waterCoverage"].isNumber() ? params["waterCoverage"].Float() : -1; // below 0: the bar's own Template notch
	const bool layoutUntouched = params["waterShape"].isNumber() && static_cast<int>(params["waterShape"].Float()) == SHAPE_TEMPLATE;
	int content = -1;
	if(!params["waterContent"].isNumber())
		content = amount > 0 ? CONTENT_NORMAL : amount == 0 ? CONTENT_NONE : CONTENT_TEMPLATE;
	else if(static_cast<int>(params["waterContent"].Float()) == CONTENT_NONE && layoutUntouched && amount <= 0)
		content = CONTENT_TEMPLATE;

	store["waterTemplate"].Integer() = 1;
	if(content < 0)
		return false;
	store["params"]["waterContent"].Integer() = content;
	if(content == CONTENT_TEMPLATE)
		store["params"].Struct().erase("waterCoverage"); // the 0 beside an old None is no order either
	return true;
}

boost::filesystem::path MapGenerators::generateForGame(const CMapGenOptions & options, const StartInfo & start, int seed, Load::Progress * progress)
{
	std::optional<MapGeneratorInfo> generator;
	for(const auto & found : active())
		if(found.modID == options.getExternalGenerator())
			generator = found;
	if(!generator)
		throw std::runtime_error("the map generator of the mod " + options.getExternalGenerator() + " is not enabled");
	if(!generator->problem.empty())
		throw std::runtime_error(generator->name + " cannot run: " + generator->problem);
	if(!generator->atBegin)
		throw std::runtime_error(generator->name + " makes maps from its own tab, not when a game starts");
	const std::string refused = AddonCode::trustProblem(generator->modID, generator->codeFolder);
	if(!refused.empty())
		throw std::runtime_error(generator->name + " cannot run: " + refused);

	boost::filesystem::path outPath;
	const std::vector<std::string> args = gameArguments(*generator, options, start, seed, outPath);
	boost::filesystem::create_directories(outPath.parent_path());
	const auto logPath = VCMIDirs::get().userLogsPath() / "extmapgen_log.txt";
	logGlobal->info("Map generator %s (mod %s) makes the game's map: %s -> %s", generator->name, generator->modID, generator->command.string(), outPath.string());
	// DMB: a map an earlier run left under this name (another template or other factions, same size, players and seed) is not this
	// game's; it goes first, so only a map this run wrote is taken
	boost::system::error_code removeError;
	boost::filesystem::remove(outPath, removeError);
	if(removeError)
		throw std::runtime_error(generator->name + ": the map an earlier run left at " + outPath.string() + " could not be removed: " + removeError.message());
	// S699, S701, S702 (K, December 10th: "WE NEED TO REMOVE THAT"): no time limit; a big map takes as long as it takes, and the player
	// can cancel it (MapGenerators::cancel, the loading screen's button)
	const int exitCode = run(*generator, args, logPath, std::nullopt, progress);
	if(exitCode != 0 || !boost::filesystem::exists(outPath))
	{
		const std::string reason = errorLine(logPath);
		throw std::runtime_error(generator->name + ": " + (reason.empty() ? "the map generator failed, see extmapgen_log.txt in the logs folder" : reason));
	}
	return outPath;
}

void MapGenerators::cancel()
{
	logGlobal->info("Map generator: the runs going are cancelled (%d)", runsAnnouncing.load());
	cancelEpoch++;
}

bool MapGenerators::isRunning()
{
	return runsAnnouncing > 0;
}

int MapGenerators::run(const MapGeneratorInfo & generator, const std::vector<std::string> & args,
	const boost::filesystem::path & logPath, std::optional<std::chrono::seconds> timeout, Load::Progress * progress, bool announcesPhases)
{
	// the stages this run announces; none once it ends, however it ends. A run that does not announce them (the lobby's preview) leaves them to a game's run
	if(announcesPhases)
		setPhase({});
	auto clearPhase = vstd::makeScopeGuard([announcesPhases]() { if(announcesPhases) setPhase({}); });
	// S699: a run that announces phases is the one the player waits for and may cancel (cancel() moves the epoch on)
	const int startedAtEpoch = cancelEpoch;
	if(announcesPhases)
		runsAnnouncing++;
	auto notRunning = vstd::makeScopeGuard([announcesPhases]() { if(announcesPhases) runsAnnouncing--; });
	std::streamoff logRead = 0;

	const std::string command = generator.command.string();
	const std::string ext = boost::algorithm::to_lower_copy(generator.command.extension().string());
	// DMB: the log starts empty: the progress poll reads it from its start, and an earlier run's last line ("stage 31 of 31, Inking the Map") made it skip
	// every stage of this run (the Reviewer's REVIEW-loading-inking-1023.md); errorLine then reads only this run's error
	boost::system::error_code removeLog;
	boost::filesystem::remove(logPath, removeLog);
	std::error_code ec;
	// S699, S701, S702: the tree is declared before the child, so it is closed after it, and closing it ends whatever the generator left
	const auto tree = std::make_shared<ProcessTree>();
	std::unique_ptr<boost::process::child> child;
	// one handle for both streams: two handles on the file each write from its start and overwrite each
	// other, the "Error: " line the player is shown included (MapGen's finding)
	if(ext == ".cmd" || ext == ".bat")
	{
		child = startChild(tree, batchCommandLine(command, args), ec, (boost::process::std_out & boost::process::std_err) > logPath);
	}
	else
		child = startChild(tree, command, args, ec, (boost::process::std_out & boost::process::std_err) > logPath);
	if(ec)
		throw std::runtime_error(generator.name + " could not start: " + ec.message());

	// Boost's wait_for is deprecated as unreliable, so the child is looked at five times a second
	// instead, reading the stages it announced meanwhile
	const auto deadline = timeout ? std::chrono::steady_clock::now() + *timeout : std::chrono::steady_clock::time_point::max();
	while(child->running())
	{
		if(announcesPhases && cancelEpoch != startedAtEpoch)
		{
			tree->end(*child);
			child->wait();
			logGlobal->info("Map generator %s: cancelled, its programs ended", generator.name);
			throw MapGenerators::Cancelled(generator.name + " was cancelled");
		}
		if(std::chrono::steady_clock::now() > deadline)
		{
			tree->end(*child);
			child->wait();
			throw std::runtime_error(generator.name + " did not finish in " + std::to_string(timeout->count() / 60) + " minutes");
		}
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
		if(announcesPhases)
			readPhases(generator, logPath, logRead, progress);
	}
	child->wait();
	return child->exit_code();
}

std::string MapGenerators::batchCommandLine(const std::string & script, const std::vector<std::string> & args)
{
	// batch scripts need the shell. cmd /c splits `cmd /c "quoted path" args` at the first space
	// inside the quotes; the form that parses is one more quote pair around the whole tail:
	// cmd /c ""path" args", passed verbatim as one string. DMB: an argument is quoted when cmd would read
	// part of it as something else: an empty one, one with a space or another of the batch argument
	// separators (tab , ; =), and one with & | < > ^ ( ), which cmd reads as text inside quotes. Every
	// other argument goes bare, as before, so a script reading %1 without the ~ still gets --w, not "--w".
	// cmd has no escape for a quote or a percent sign inside quotes, so an argument with one is refused
	// with its name
	const auto checked = [](const std::string & text) -> const std::string &
	{
		if(text.find_first_of("\"%\r\n") != std::string::npos)
			throw std::runtime_error("a .cmd or .bat map generator cannot be given " + text + ": cmd.exe passes no quote, percent sign or line break intact");
		return text;
	};
	const auto needsQuotes = [](const std::string & text)
	{
		return text.empty() || text.find_first_of(" \t,;=&|<>^()") != std::string::npos;
	};
	std::string tail = "cmd /c \"\"" + checked(script) + "\"";
	for(const auto & a : args)
		tail += needsQuotes(checked(a)) ? " \"" + a + "\"" : " " + a;
	tail += '"';
	return tail;
}

std::string MapGenerators::errorLine(const boost::filesystem::path & logPath)
{
	// a generator that refuses a combination says why on a line starting "Error: "
	std::string reason;
	std::ifstream log(logPath.c_str()); // DMB: the wide path on Windows, as readPhases opens it; string() lost letters outside the code page
	std::string line;
	while(std::getline(log, line))
		if(boost::algorithm::starts_with(line, "Error: "))
			reason = boost::algorithm::trim_right_copy(line.substr(7));
	return reason;
}

VCMI_LIB_NAMESPACE_END
