/*
 * MapGenerators.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

namespace Load
{
class Progress;
}

VCMI_LIB_NAMESPACE_BEGIN

class ModDescription;
class CMapGenOptions;
class JsonNode;
struct StartInfo;

/// DMB: a map generator is a mod that carries a program making random maps, and the layout of the
/// lobby tab that drives it (K, September 26th: MapGen is an addon, installed like any other mod).
/// Its mod.json declares it:
///     "mapGenerator" : { "name" : "MapGen", "command" : "generator/generate.cmd", "tab" : "config/widgets/mapGen/mapGenTab.json" }
/// Everything that runs lives in the mod's "generator" folder, the command included; DMB's mod
/// catalog pins that folder (AddonCode.h). The tab's layout is a resource of the mod's own Content.
/// The lobby offers the tab only while such a mod is enabled.
struct DLL_LINKAGE MapGeneratorInfo
{
	std::string modID;
	/// what the lobby's button says
	std::string name;
	/// the program, absolute; set when the mod's folder was found
	boost::filesystem::path command;
	/// the mod's "generator" folder, absolute: the code the catalog's pin covers
	boost::filesystem::path codeFolder;
	/// the tab's layout, a resource path in the mod's Content
	std::string tab;
	/// empty when the generator can be offered, else why not. The catalog is checked before each
	/// run instead (AddonCode::trustProblem), because hashing a generator takes a moment
	std::string problem;
	/// mod.json "atBegin": the generator makes a game's map when the host presses Begin, with every
	/// player's town (generateForGame). Without it, its tab's Generate button makes a map to pick.
	bool atBegin = false;
	/// mod.json "arguments": the optional arguments its command takes, which DMB passes only to a
	/// generator that lists them (a command refuses an argument it does not know): "humanColors", "heroes",
	/// "layout", "settingsVersion" (the version forgetOldDefaults left in the settings: from 2 on every number is the player's own)
	std::set<std::string> arguments;
};

namespace MapGenerators
{
	/// The generator a mod declares, from its installed mod.json; nothing if it declares none
	DLL_LINKAGE std::optional<MapGeneratorInfo> read(const ModDescription & mod);

	/// The generators among the game's active mods, in load order
	DLL_LINKAGE std::vector<MapGeneratorInfo> active();

	/// Makes the random map of a game that is starting, where VCMI's own generator would (the server,
	/// at Begin, CGameState::initNewGame): runs the generator of the mod `options` names with the
	/// lobby's final choices, and returns the .vmap it wrote, which stays in the user's Maps/RandomMaps.
	/// The command gets the tab's arguments (lobby/MapGenTab.h), where --players and --humans count the
	/// game's players and those a human may take, plus --factions "core:castle,random,..." (each
	/// player's town as map files name it, or random, in colour order: the game's players are the first
	/// colours), --bio.compOnly (the players only the computer takes) and --teams "red,blue;tan,green"
	/// (teams of two or more).
	/// Throws std::runtime_error with the reason when the generator is missing, not vouched for by
	/// DMB's mod catalog, or fails; the server shows it and the lobby stays open. It has no time limit;
	/// cancel() ends it (Cancelled).
	/// `progress`, when given, follows the generator's stages (Phase), for the players' load screens.
	DLL_LINKAGE boost::filesystem::path generateForGame(const CMapGenOptions & options, const StartInfo & start, int seed,
		Load::Progress * progress = nullptr);

	/// Thrown by run when cancel() ended the generator (S699, S701, S702)
	struct DLL_LINKAGE Cancelled : public std::runtime_error
	{
		explicit Cancelled(const std::string & what) : std::runtime_error(what) {}
	};

	/// Runs a generator's command with these arguments and waits for it. Both its output streams go to `logPath`, and it opens no
	/// console window over the game. Returns its exit code; throws std::runtime_error when it cannot start, and Cancelled when
	/// cancel() ended it.
	/// S699, S701, S702 (K: "WHY IS THERE A 10 MINUTE GLOBAL GATE ON MAPGEN", "WE NEED TO REMOVE THAT"): a map for a game or
	/// from the lobby's tab has no time limit, a big map takes as long as it takes; the player ends it with cancel() (the loading
	/// screen's "Cancel" button, the server shutting down). `timeout` is for a caller that has its own reason for a limit
	/// (the lobby's preview and its band probe, which run unseen); the game's own runs pass nothing.
	/// However the run ends (done, cancelled, timed out, an exception, the game itself quitting or crashing), the whole tree of
	/// programs the generator started ends with it: on Windows the command (cmd.exe for a .cmd, and the node it starts) lives in
	/// a job object that kills everything in it when it is closed or ended.
	/// While it runs, the stages it announces set currentPhase() and `progress`.
	/// `announcesPhases` false: the stages it announces are not read (the lobby's preview, which may run while a game's map is made),
	/// and cancel() does not end it.
	DLL_LINKAGE int run(const MapGeneratorInfo & generator, const std::vector<std::string> & args,
		const boost::filesystem::path & logPath, std::optional<std::chrono::seconds> timeout, Load::Progress * progress = nullptr, bool announcesPhases = true);

	/// Ends the generator runs that announce phases (a game's map, the tab's Generate) that are going now, whole tree included;
	/// each throws Cancelled. Any thread may call it; with none running it does nothing.
	DLL_LINKAGE void cancel();

	/// A run that announces phases is going in this process, so cancel() has something to end (the loading screen offers "Cancel" then)
	DLL_LINKAGE bool isRunning();
	/// The arguments generateForGame gives the generator for these options and this game's players (every argument it lists above),
	/// with `outPath`, the .vmap it is told to write in the user's Maps/RandomMaps, set. The lobby's preview of the current settings
	/// (client/lobby/MapGenPreview.h) runs the generator with the same arguments, so the picture is of the map Begin would make.
	DLL_LINKAGE std::vector<std::string> gameArguments(const MapGeneratorInfo & generator, const CMapGenOptions & options, const StartInfo & start, int seed,
		boost::filesystem::path & outPath);

	/// S385, S358 (K: "the sliders always dominate and rule. The exception is \"random\" or \"Template\" those defer"): an older lobby
	/// stored a number for every slider of the generator's tab, touched or not, and the generator takes a stored number as the player's order. `store` is
	/// the tab's stored settings ("params", "settingsVersion"), `list` the module's old-defaults.json: {"settingsVersion": 2, "params": {"zoneCells":
	/// [400, 250], ...}}, every number that was once a slider's plain default. A store without that version loses each number that equals an old default of
	/// its key, which is Template again; it keeps all the others and gets the version. From then on a number is the player's, whatever it is.
	/// Returns the count of numbers erased; nothing when the store has the version already or `list` names none (the store is then untouched).
	DLL_LINKAGE std::optional<int> forgetOldDefaults(JsonNode & store, const JsonNode & list);

	/// S387, S385 (K: "make sure all of the sliders (these included) default when reset to the templates neutral value and a \"template\" state"): a module whose tab
	/// rests on water content Template (its layout's "defaults": params/waterContent 3) has the word stored and sent also when nobody touched the setting: a
	/// generator that is sent nothing makes a dry map, as the "None" of an older lobby says. Works once on a `store` (mark "waterTemplate"), before
	/// forgetOldDefaults takes the numbers it looks at.
	/// No water content stored: Template; Normal beside a stored amount above 0, None beside a stored 0 (the older Reset wrote content and amount together, so an
	/// amount alone is the player's). A stored None (0) counts as untouched only while the water layout beside it is Template (8) and the amount is not above 0:
	/// pressing None has always put the layout on Lakes, and the older lobbies' Reset wrote None with layout Template.
	/// Every other stored None is the player's and stays. Returns true when it changed the water content.
	DLL_LINKAGE bool settleWaterTemplate(JsonNode & store, const JsonNode & layoutDefaults);

	/// The cmd.exe line that runs a .cmd or .bat generator `script` with `args`: cmd /c ""script" "arg" ...", every argument
	/// in quotes, so & | < > ^ ( ) in a template name or a folder are text. A quote, a percent sign or a line break cannot be
	/// given to a batch script through cmd intact; an argument with one throws std::runtime_error naming it.
	DLL_LINKAGE std::string batchCommandLine(const std::string & script, const std::vector<std::string> & args);

	/// A stage of the generator's work. A generator announces each stage it enters with a line
	///     [phase] <n>/<total> <id>
	/// in its output (OmniMapGen writes 23; K, September 27th: the load screen should say what the
	/// generator is doing while the bar waits). The text is the generator mod's translation of
	/// vcmi.mapGen.phase.<id>, empty when the mod has none.
	struct DLL_LINKAGE Phase
	{
		int step = 0;
		int total = 0;
		std::string text;
	};

	/// The stage of the generator running now; step 0 while none runs or it has announced none. Other
	/// threads may ask (the server's load progress, CVCMIServer::prepareToStartGame).
	DLL_LINKAGE Phase currentPhase();

	/// What a generator that failed said: its last line starting "Error: " in `logPath`, without that
	/// prefix; empty when it said nothing
	DLL_LINKAGE std::string errorLine(const boost::filesystem::path & logPath);
}

VCMI_LIB_NAMESPACE_END
