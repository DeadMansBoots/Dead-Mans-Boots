/*
 * VCMIDirs.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */

#include "StdInc.h"
#include "VCMIDirs.h"
#include "json/JsonNode.h"
#include "texts/TextOperations.h"

#ifdef VCMI_IOS
#include "iOS_utils.h"
#elif defined(VCMI_ANDROID)
#include "CAndroidVMHelper.h"
#endif

namespace bfs = boost::filesystem;

// Dead Man's Boots keeps its own user folders beside stock VCMI's, so the two never share settings,
// mods or saves (stock VCMI drops every setting its schema does not list). They were "DMB" and "dmb"
// until the player ruled the acronym too likely to be another program's folder (September 27th); an earlier
// DMB's folders take the new names on the first start (renameEarlierFolders).
static const char * const USER_DIR_NAME = "Dead Man's Boots"; // Windows (Documents\My Games) and macOS
static const char * const USER_DIR_NAME_XDG = "dead-mans-boots"; // Linux, lower case and plain like the XDG folders around it
static const char * const EARLIER_USER_DIR_NAME = "DMB";
static const char * const EARLIER_USER_DIR_NAME_XDG = "dmb";

const char * IVCMIDirs::userDirName() const { return keptEarlierNames ? EARLIER_USER_DIR_NAME : USER_DIR_NAME; }
const char * IVCMIDirs::userDirNameXdg() const { return keptEarlierNames ? EARLIER_USER_DIR_NAME_XDG : USER_DIR_NAME_XDG; }

bfs::path IVCMIDirs::userLogsPath() const { return userCachePath(); }

bfs::path IVCMIDirs::userSavePath() const { return userDataPath() / "Saves"; }

bfs::path IVCMIDirs::userExtractedPath() const { return userCachePath() / "extracted"; }

std::string IVCMIDirs::genHelpString() const
{
	std::vector<std::string> tempVec;
	for (const bfs::path & path : dataPaths())
		tempVec.push_back(TextOperations::filesystemPathToUtf8(path));
	const auto gdStringA = boost::algorithm::join(tempVec, ":");

	return
		"  game data:\t\t" + gdStringA + "\n"
		"  server:\t\t\t" + TextOperations::filesystemPathToUtf8(serverPath()) + "\n"
		"\n"
		"  user data:\t\t" + TextOperations::filesystemPathToUtf8(userDataPath()) + "\n"
		"  user cache:\t\t" + TextOperations::filesystemPathToUtf8(userCachePath()) + "\n"
		"  user config:\t\t" + TextOperations::filesystemPathToUtf8(userConfigPath()) + "\n"
		"  user logs:\t\t" + TextOperations::filesystemPathToUtf8(userLogsPath()) + "\n"
		"  user saves:\t\t" + TextOperations::filesystemPathToUtf8(userSavePath()) + "\n"
		"  user extracted:\t" + TextOperations::filesystemPathToUtf8(userExtractedPath()) + "\n";
}

bfs::path IVCMIDirs::stockVcmiPath(const bfs::path & path) const
{
	// the last component carrying DMB's folder name is where stock VCMI says "vcmi" (on Windows the
	// config folder sits inside the data folder, so it is not always the last component)
	std::vector<bfs::path> parts(path.begin(), path.end());
	for(auto it = parts.rbegin(); it != parts.rend(); ++it)
	{
		if(*it == USER_DIR_NAME || *it == USER_DIR_NAME_XDG || *it == EARLIER_USER_DIR_NAME || *it == EARLIER_USER_DIR_NAME_XDG)
		{
			*it = "vcmi";
			bfs::path result;
			for(const auto & part : parts)
				result /= part;
			return result;
		}
	}
	return {};
}

namespace
{
/// Whether a folder by DMB's earlier name was made by DMB: it holds what no other program leaves there
/// (an upgrade checks a folder's contents, not its name). Every DMB since 0.1.0-rc.1 leaves at least
/// one: the catalog's pins, a map generator's log, a build approved for testing, or a line only DMB
/// logs (the launcher's catalog pins and look, the client's OmniAI folder). The paths cover Windows,
/// where logs and cache are inside the data folder, and the separate cache and logs folders elsewhere.
bool madeByDmb(const bfs::path & folder)
{
	boost::system::error_code ec;
	for(const char * trace : {"cache/downloads/dmbCodePins.json", "downloads/dmbCodePins.json", "logs/extmapgen_log.txt", "extmapgen_log.txt",
		"config/dmbTestedCode.json", "dmbTestedCode.json"})
		if(bfs::is_regular_file(folder / trace, ec))
			return true;
	const std::vector<std::pair<const char *, std::vector<std::string>>> logs = {
		{"VCMI_Launcher_log.txt", {"DMB's mod catalog", "Launcher look:"}},
		{"VCMI_Client_log.txt", {"OmniAI's folder:"}},
	};
	for(const auto & [log, lines] : logs)
		for(const auto & path : {folder / "logs" / log, folder / log})
		{
			std::ifstream in(path.c_str(), std::ios::binary);
			std::string head(1 << 20, '\0');
			in.read(head.data(), static_cast<std::streamsize>(head.size()));
			head.resize(static_cast<size_t>(in.gcount()));
			for(const auto & line : lines)
				if(head.find(line) != std::string::npos)
					return true;
		}
	return false;
}

/// A path for a message. Never throws: a path this system cannot convert must not keep DMB from starting.
std::string pathText(const bfs::path & path)
{
	try
	{
		return path.string();
	}
	catch(const std::exception &)
	{
		return "(a path this system cannot show)";
	}
}

/// Whether a current folder holds settings of its own, and not only game files an installer copied in
bool hasOwnSettings(const bfs::path & folder)
{
	boost::system::error_code ec;
	return bfs::exists(folder / "config" / "settings.json", ec) || bfs::exists(folder / "settings.json", ec);
}
}

namespace VCMIDirs
{
bool renameEarlierUserFolders(const std::vector<std::pair<bfs::path, bfs::path>> & folders, std::vector<std::string> & steps, std::vector<std::string> & standing)
{
	boost::system::error_code ec;
	std::vector<std::pair<bfs::path, bfs::path>> earlier;
	bool dmbMadeThem = false;
	for(const auto & pair : folders)
	{
		if(vstd::contains(earlier, pair) || !bfs::is_directory(pair.first, ec))
			continue;
		earlier.push_back(pair);
		// one trace in any of them is enough: on Linux the pins are in the cache folder, the saves in the data folder
		dmbMadeThem = dmbMadeThem || madeByDmb(pair.first);
	}
	if(earlier.empty())
		return true;
	if(!dmbMadeThem)
	{
		for(const auto & folder : earlier)
			standing.push_back("left alone, as nothing in it is DMB's: " + pathText(folder.first));
		return true;
	}

	std::vector<std::pair<bfs::path, bfs::path>> renamed;
	for(const auto & [from, to] : earlier)
	{
		if(bfs::exists(to, ec) && hasOwnSettings(to))
		{
			standing.push_back("both " + pathText(from) + " and " + pathText(to) + " exist; the second is used and the first left as it is");
			continue;
		}
		if(bfs::exists(to, ec))
		{
			// only game files an installer copied in: the earlier folder's contents join them, whatever
			// is in both staying as the current folder has it
			std::vector<bfs::path> entries;
			for(bfs::directory_iterator it(from, ec), end; !ec && it != end; it.increment(ec))
				entries.push_back(it->path());
			for(const auto & entry : entries)
			{
				boost::system::error_code moveError;
				if(!bfs::exists(to / entry.filename(), moveError))
					bfs::rename(entry, to / entry.filename(), moveError);
				if(moveError)
					steps.push_back("could not move " + pathText(entry) + ": " + moveError.message());
			}
			boost::system::error_code removeError;
			if(bfs::is_empty(from, removeError) && bfs::remove(from, removeError))
				steps.push_back("moved the contents of " + pathText(from) + " into " + pathText(to));
			else
				steps.push_back("moved what " + pathText(to) + " lacked from " + pathText(from) + ", where the rest stays");
			continue;
		}
		bfs::rename(from, to, ec);
		boost::system::error_code checkError;
		if(ec && !bfs::exists(from, checkError) && bfs::exists(to, checkError))
		{
			steps.push_back(pathText(from) + " was renamed by another DMB program starting at the same time");
			continue;
		}
		if(ec)
		{
			steps.push_back("could not rename " + pathText(from) + " to " + pathText(to) + ": " + ec.message());
			// all or nothing: this run keeps the earlier names, and the next start tries again
			for(const auto & [back, done] : renamed)
			{
				boost::system::error_code backError;
				bfs::rename(done, back, backError);
				if(backError)
					steps.push_back("could not rename " + pathText(done) + " back: " + backError.message());
			}
			steps.push_back("this run uses the earlier name; the next start tries again");
			return false;
		}
		renamed.emplace_back(from, to);
		steps.push_back("renamed " + pathText(from) + " to " + pathText(to));
	}
	return true;
}
}

std::vector<bfs::path> IVCMIDirs::namedUserFolders() const { return {}; }

void IVCMIDirs::renameEarlierFolders()
{
	// each default folder carrying DMB's name, beside the earlier name in the same place: one on
	// Windows, where every other folder is inside it; data, config and cache on Linux; data and logs on macOS
	std::vector<std::pair<bfs::path, bfs::path>> folders; // earlier, current
	for(const auto & folder : namedUserFolders())
	{
		const auto name = folder.filename();
		if(name == USER_DIR_NAME || name == USER_DIR_NAME_XDG)
			folders.emplace_back(folder.parent_path() / (name == USER_DIR_NAME ? EARLIER_USER_DIR_NAME : EARLIER_USER_DIR_NAME_XDG), folder);
	}
	std::vector<std::string> steps;
	std::vector<std::string> standing;
	keptEarlierNames = !VCMIDirs::renameEarlierUserFolders(folders, steps, standing);
	renameSteps = steps;
	if(steps.empty() && standing.empty())
		return;

	// the steps go to the logs folder of the names now in use; a standing line only once
	boost::system::error_code ec;
	bfs::create_directories(userLogsPath(), ec);
	const auto reportPath = userLogsPath() / "rename_log.txt";
	std::string written;
	{
		std::ifstream in(reportPath.c_str(), std::ios::binary);
		written.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	}
	for(const auto & line : standing)
		if(written.find(line + "\n") == std::string::npos)
			steps.push_back(line);
	if(steps.empty())
		return;
	std::ofstream report(reportPath.c_str(), std::ios::app | std::ios::binary);
	for(const auto & step : steps)
	{
		logGlobal->info("User folders: %s", step);
		report << step << "\n";
	}
}

void IVCMIDirs::init()
{
	try
	{
		renameEarlierFolders();
	}
	catch(const std::exception &)
	{
		// a path the system cannot convert, say: the folders keep their names, and DMB still starts
	}
	// TODO: Log errors
	bfs::create_directories(userDataPath());
	bfs::create_directories(userCachePath());
	bfs::create_directories(userConfigPath());
	bfs::create_directories(userLogsPath());
	bfs::create_directories(userSavePath());
}

#ifdef VCMI_WINDOWS

#include <windows.h>
#include <shlobj.h>

class VCMIDirsWIN32 final : public IVCMIDirs
{
	public:
		VCMIDirsWIN32();
		bfs::path userDataPath() const override;
		bfs::path userCachePath() const override;
		bfs::path userConfigPath() const override;
		bfs::path userLogsPath() const override;
		bfs::path userSavePath() const override;
		std::optional<bfs::path> legacyUserDataPath() const override;

		std::vector<bfs::path> dataPaths() const override;

		bfs::path clientPath() const override;
		bfs::path mapEditorPath() const override;
		bfs::path serverPath() const override;

		bfs::path binaryPath() const override;

	protected:
		static std::optional<bfs::path> knownFolderPath(const KNOWNFOLDERID & folder);

		std::unique_ptr<JsonNode> dirsConfig;

		std::vector<bfs::path> namedUserFolders() const override;
		bfs::path getPathFromConfigOrDefault(const std::string& key, const std::function<bfs::path()>& fallbackFunc) const;
		bfs::path getDefaultUserDataPath() const;

		std::wstring utf8ToWstring(const std::string& str) const;
		std::string pathToUtf8(const bfs::path& path) const;
};


VCMIDirsWIN32::VCMIDirsWIN32()
{
	wchar_t currentPath[MAX_PATH];
	GetModuleFileNameW(nullptr, currentPath, MAX_PATH);
	auto configPath = bfs::path(currentPath).parent_path() / "config" / "dirs.json";

	if (!bfs::exists(configPath))
		return;

	std::ifstream in(configPath.wstring(), std::ios::binary);
	if (!in)
		return;

	std::string buffer((std::istreambuf_iterator<char>(in)), {});
	dirsConfig = std::make_unique<JsonNode>(reinterpret_cast<const std::byte*>(buffer.data()), buffer.size(), pathToUtf8(configPath));
}

std::string VCMIDirsWIN32::pathToUtf8(const bfs::path& path) const
{
	std::wstring wstr = path.wstring();
	int size = WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), -1, nullptr, 0, nullptr, nullptr);
	std::string result(size - 1, 0);
	WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), -1, result.data(), size, nullptr, nullptr);
	return result;
}

std::wstring VCMIDirsWIN32::utf8ToWstring(const std::string& str) const
{
	std::wstring result;
	int size_needed = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, nullptr, 0);
	if (size_needed > 0)
	{
		result.resize(size_needed - 1);
		MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, result.data(), size_needed);
	}
	return result;
}

bfs::path VCMIDirsWIN32::getPathFromConfigOrDefault(const std::string& key, const std::function<bfs::path()>& fallbackFunc) const
{
	if (!dirsConfig || !dirsConfig->isStruct())
		return fallbackFunc();

	const JsonNode& node = (*dirsConfig)[key];
	if (!node.isString())
		return fallbackFunc();

	std::wstring raw = utf8ToWstring(node.String());
	wchar_t expanded[MAX_PATH];
	if (ExpandEnvironmentStringsW(raw.c_str(), expanded, MAX_PATH))
		return bfs::path(expanded);
	else
		return bfs::path(raw);
}

std::optional<bfs::path> VCMIDirsWIN32::knownFolderPath(const KNOWNFOLDERID & folder)
{
	PWSTR rawPath = nullptr;
	std::optional<bfs::path> result;
	if (SUCCEEDED(SHGetKnownFolderPath(folder, 0, nullptr, &rawPath)))
		result = bfs::path(rawPath);
	CoTaskMemFree(rawPath); // must be freed even on failure
	return result;
}

bfs::path VCMIDirsWIN32::getDefaultUserDataPath() const
{
	// DMB: its own folder under My Games, where it has always been (VCMI 1.8.0 went to AppData\Local with stock's; ours does not move)
	auto documents = knownFolderPath(FOLDERID_Documents);
	if (documents)
		return *documents / "My Games" / userDirName();
	return bfs::path(".");
}

std::vector<bfs::path> VCMIDirsWIN32::namedUserFolders() const
{
	if(dirsConfig && dirsConfig->isStruct() && (*dirsConfig)["userDataPath"].isString())
		return {};
	return {getDefaultUserDataPath()};
}

std::optional<bfs::path> VCMIDirsWIN32::legacyUserDataPath() const
{
	// DMB: never offered. The folder VCMI 1.8.0 would move from here is stock VCMI's own, which DMB leaves alone
	return std::nullopt;
}

bfs::path VCMIDirsWIN32::userDataPath() const
{
	return getPathFromConfigOrDefault("userDataPath", [this] { return getDefaultUserDataPath(); });
}

bfs::path VCMIDirsWIN32::userCachePath() const
{
	return getPathFromConfigOrDefault("userCachePath", [this] { return userDataPath() / "cache"; });
}

bfs::path VCMIDirsWIN32::userConfigPath() const
{
	return getPathFromConfigOrDefault("userConfigPath", [this] { return userDataPath() / "config"; });
}

bfs::path VCMIDirsWIN32::userLogsPath() const
{
	return getPathFromConfigOrDefault("userLogsPath", [this] { return userDataPath() / "logs"; });
}

bfs::path VCMIDirsWIN32::userSavePath() const
{
	return getPathFromConfigOrDefault("userSavePath", [this] { return userDataPath() / "Saves"; });
}

std::vector<bfs::path> VCMIDirsWIN32::dataPaths() const
{
	return std::vector<bfs::path>(1, bfs::path("."));
}

bfs::path VCMIDirsWIN32::clientPath() const { return binaryPath() / "VCMI_client.exe"; }
bfs::path VCMIDirsWIN32::mapEditorPath() const { return binaryPath() / "VCMI_mapeditor.exe"; }
bfs::path VCMIDirsWIN32::serverPath() const { return binaryPath() / "VCMI_server.exe"; }

bfs::path VCMIDirsWIN32::binaryPath() const { return ".";  }
#elif defined(VCMI_UNIX)
class IVCMIDirsUNIX : public IVCMIDirs
{
	public:
		bfs::path clientPath() const override;
		bfs::path mapEditorPath() const override;
		bfs::path serverPath() const override;

		virtual bool developmentMode() const;
};

bool IVCMIDirsUNIX::developmentMode() const
{
	// We want to be able to run VCMI from single directory. E.g to run from build output directory
	const bool hasConfigs = bfs::exists("config") && bfs::exists("Mods");
	const bool hasBinaries = bfs::exists("vcmiclient")
		|| bfs::exists("vcmiserver")
		|| bfs::exists("vcmilobby")
		|| bfs::exists("vcmieditor")
		|| bfs::exists("vcmitest");
	return hasConfigs && hasBinaries;
}

bfs::path IVCMIDirsUNIX::clientPath() const { return binaryPath() / "vcmiclient"; }
bfs::path IVCMIDirsUNIX::mapEditorPath() const { return binaryPath() / "vcmieditor"; }
bfs::path IVCMIDirsUNIX::serverPath() const { return binaryPath() / "vcmiserver"; }

#ifdef VCMI_APPLE
class VCMIDirsApple : public IVCMIDirsUNIX
{
public:
	bfs::path userConfigPath() const override;
};

bfs::path VCMIDirsApple::userConfigPath() const { return userDataPath() / "config"; }

#ifdef VCMI_IOS
class VCMIDirsIOS final : public VCMIDirsApple
{
public:
	bfs::path userDataPath() const override;
	bfs::path userCachePath() const override;
	bfs::path userLogsPath() const override;

	std::vector<bfs::path> dataPaths() const override;

	bfs::path binaryPath() const override;
};

bfs::path VCMIDirsIOS::userDataPath() const { return {iOS_utils::documentsPath()}; }
bfs::path VCMIDirsIOS::userCachePath() const { return {iOS_utils::cachesPath()}; }
bfs::path VCMIDirsIOS::userLogsPath() const { return {iOS_utils::documentsPath()}; }

std::vector<bfs::path> VCMIDirsIOS::dataPaths() const
{
	std::vector<bfs::path> paths;
	paths.reserve(2);
#ifdef VCMI_IOS_SIM
	paths.emplace_back(iOS_utils::hostApplicationSupportPath());
#endif
	paths.emplace_back(binaryPath());
	return paths;
}

bfs::path VCMIDirsIOS::binaryPath() const { return {iOS_utils::bundlePath()}; }
#elif defined(VCMI_MAC)
class VCMIDirsOSX final : public VCMIDirsApple
{
public:
	bfs::path userDataPath() const override;
	bfs::path userCachePath() const override;
	bfs::path userLogsPath() const override;

	std::vector<bfs::path> dataPaths() const override;

	bfs::path binaryPath() const override;

	void init() override;

protected:
	std::vector<bfs::path> namedUserFolders() const override { return {userDataPath(), userLogsPath()}; }
};

void VCMIDirsOSX::init()
{
	// Call base (init dirs)
	IVCMIDirsUNIX::init();

	auto moveDirIfExists = [](const bfs::path& from, const bfs::path& to)
	{
		if (!bfs::is_directory(from))
			return; // Nothing to do here. Flies away.

		if (bfs::is_empty(from))
		{
			bfs::remove(from);
			return; // Nothing to do here. Flies away.
		}

		if (!bfs::is_directory(to))
		{
			// IVCMIDirs::init() should create all destination directories.
			// TODO: Log fact, that we shouldn't be here.
			bfs::create_directories(to);
		}

		for (bfs::directory_iterator file(from); file != bfs::directory_iterator(); ++file)
		{
			const bfs::path& srcFilePath = file->path();
			const bfs::path  dstFilePath = to / srcFilePath.filename();

			// TODO: Application should ask user what to do when file exists:
			// replace/ignore/stop process/replace all/ignore all
			if (!bfs::exists(dstFilePath))
				bfs::rename(srcFilePath, dstFilePath);
		}

		if (!bfs::is_empty(from)); // TODO: Log warn. Some files not moved. User should try to move files.
		else
			bfs::remove(from);
	};

	moveDirIfExists(userDataPath() / "Games", userSavePath());
}

bfs::path VCMIDirsOSX::userDataPath() const
{
	// This is Cocoa code that should be normally used to get path to Application Support folder but can't use it here for now...
	// NSArray* urls = [[NSFileManager defaultManager] URLsForDirectory:NSApplicationSupportDirectory inDomains:NSUserDomainMask];
	// UserPath = path([urls[0] path] + "/vcmi").string();

	// ...so here goes a bit of hardcode instead

	const char* homeDir = getenv("HOME"); // Should be std::getenv?
	if (homeDir == nullptr)
		homeDir = ".";
	return bfs::path(homeDir) / "Library" / "Application Support" / userDirName();
}
bfs::path VCMIDirsOSX::userCachePath() const { return userDataPath(); }

bfs::path VCMIDirsOSX::userLogsPath() const
{
	// TODO: use proper objc code from Foundation framework
	if(const auto homeDir = std::getenv("HOME"))
		return bfs::path{homeDir} / "Library" / "Logs" / userDirName();
	return IVCMIDirsUNIX::userLogsPath();
}

std::vector<bfs::path> VCMIDirsOSX::dataPaths() const
{
	std::vector<bfs::path> ret;
	//FIXME: need some proper codepath for detecting running from build output directory
	if(developmentMode())
	{
		ret.push_back(".");
	}
	else
	{
		ret.push_back("../Resources/Data");
	}
	return ret;
}

bfs::path VCMIDirsOSX::binaryPath() const { return "."; }
#endif // VCMI_IOS, VCMI_MAC

#elif defined(VCMI_ANDROID)
class VCMIDirsAndroid : public IVCMIDirsUNIX
{
	std::string basePath;
	std::string internalPath;
public:
	bfs::path binaryPath() const override;
	bfs::path userDataPath() const override;
	bfs::path userCachePath() const override;
	bfs::path userConfigPath() const override;

	std::vector<bfs::path> dataPaths() const override;

	void init() override;
};

bfs::path VCMIDirsAndroid::binaryPath() const { return "."; }
bfs::path VCMIDirsAndroid::userDataPath() const { return basePath; }
bfs::path VCMIDirsAndroid::userCachePath() const { return userDataPath() / "cache"; }
bfs::path VCMIDirsAndroid::userConfigPath() const { return userDataPath() / "config"; }

std::vector<bfs::path> VCMIDirsAndroid::dataPaths() const
{
	return {
		internalPath,
	};
}

void VCMIDirsAndroid::init()
{
	// asks java code to retrieve needed paths from environment
	CAndroidVMHelper envHelper;
	basePath = envHelper.callStaticStringMethod(CAndroidVMHelper::NATIVE_METHODS_DEFAULT_CLASS, "dataRoot");
	internalPath = envHelper.callStaticStringMethod(CAndroidVMHelper::NATIVE_METHODS_DEFAULT_CLASS, "internalDataRoot");
	IVCMIDirsUNIX::init();
}

#elif defined(VCMI_PORTMASTER)
class VCMIDirsPM : public IVCMIDirsUNIX
{
public:
	bfs::path userDataPath() const override;
	bfs::path userCachePath() const override;
	bfs::path userConfigPath() const override;

	std::vector<bfs::path> dataPaths() const override;

	bfs::path binaryPath() const override;
};

bfs::path VCMIDirsPM::userDataPath() const
{
	const char* homeDir;
	if((homeDir = getenv("PORTMASTER_HOME")))
		return bfs::path(homeDir) / "data";
	else
		return bfs::path(".") / "data";
}
bfs::path VCMIDirsPM::userCachePath() const
{
	// $XDG_CACHE_HOME, default: $HOME/.cache
	const char * tempResult;
	if ((tempResult = getenv("PORTMASTER_HOME")))
		return bfs::path(tempResult) / "cache";
	else
		return bfs::path(".") / "cache";
}
bfs::path VCMIDirsPM::userConfigPath() const
{
	// $XDG_CONFIG_HOME, default: $HOME/.config
	const char * tempResult;
	if ((tempResult = getenv("PORTMASTER_HOME")))
		return bfs::path(tempResult) / "save";
	else
		return bfs::path(".") / "save";
}

std::vector<bfs::path> VCMIDirsPM::dataPaths() const
{
	// $XDG_DATA_DIRS, default: /usr/local/share/:/usr/share/

	// construct list in reverse.
	// in specification first directory has highest priority
	// in vcmi fs last directory has highest priority
	std::vector<bfs::path> ret;
	const char * tempResult;
	if ((tempResult = getenv("PORTMASTER_HOME")))
	{
		ret.push_back(bfs::path(tempResult) / "data");
		ret.push_back(bfs::path(tempResult));
	}

	ret.push_back(bfs::path(".") / "data");
	ret.push_back(bfs::path("."));
	return ret;
}

bfs::path VCMIDirsPM::binaryPath() const
{
	const char * tempResult;
	if ((tempResult = getenv("PORTMASTER_HOME")))
		return bfs::path(tempResult) / "bin";
	else
		return M_BIN_DIR;
}

#elif defined(VCMI_XDG)
class VCMIDirsXDG : public IVCMIDirsUNIX
{
public:
	bfs::path userDataPath() const override;
	bfs::path userCachePath() const override;
	bfs::path userConfigPath() const override;

	std::vector<bfs::path> dataPaths() const override;

	bfs::path binaryPath() const override;

protected:
	std::vector<bfs::path> namedUserFolders() const override { return {userDataPath(), userCachePath(), userConfigPath()}; }
};

bfs::path VCMIDirsXDG::userDataPath() const
{
	// $XDG_DATA_HOME, default: $HOME/.local/share
	const char* homeDir;
	if((homeDir = getenv("XDG_DATA_HOME")))
		return bfs::path(homeDir) / userDirNameXdg();
	else if((homeDir = getenv("HOME")))
		return bfs::path(homeDir) / ".local" / "share" / userDirNameXdg();
	else
		return ".";
}
bfs::path VCMIDirsXDG::userCachePath() const
{
	// $XDG_CACHE_HOME, default: $HOME/.cache
	const char * tempResult;
	if ((tempResult = getenv("XDG_CACHE_HOME")))
		return bfs::path(tempResult) / userDirNameXdg();
	else if ((tempResult = getenv("HOME")))
		return bfs::path(tempResult) / ".cache" / userDirNameXdg();
	else
		return ".";
}
bfs::path VCMIDirsXDG::userConfigPath() const
{
	// $XDG_CONFIG_HOME, default: $HOME/.config
	const char * tempResult = getenv("XDG_CONFIG_HOME");
	if (tempResult)
		return bfs::path(tempResult) / userDirNameXdg();

	tempResult = getenv("HOME");
	if (tempResult)
		return bfs::path(tempResult) / ".config" / userDirNameXdg();

	return ".";
}

std::vector<bfs::path> VCMIDirsXDG::dataPaths() const
{
	// $XDG_DATA_DIRS, default: /usr/local/share/:/usr/share/

	// construct list in reverse.
	// in specification first directory has highest priority
	// in vcmi fs last directory has highest priority
	std::vector<bfs::path> ret;

	if(developmentMode())
	{
		//For now we'll disable usage of system directories when VCMI running from bin directory
		ret.emplace_back(".");
	}
	else
	{
		ret.emplace_back(M_DATA_DIR);
		const char * tempResult;
		if((tempResult = getenv("XDG_DATA_DIRS")) != nullptr)
		{
			std::string dataDirsEnv = tempResult;
			std::vector<std::string> dataDirs;
			boost::split(dataDirs, dataDirsEnv, boost::is_any_of(":"));
			for (auto & entry : std::views::reverse(dataDirs))
				ret.push_back(bfs::path(entry) / "vcmi");
		}
		else
		{
			ret.push_back(bfs::path("/usr/share") / "vcmi");
			ret.push_back(bfs::path("/usr/local/share") / "vcmi");
		}

		// Debian and other distributions might want to use it while it's not part of XDG
		ret.push_back(bfs::path("/usr/share/games") / "vcmi");
	}

	return ret;
}

bfs::path VCMIDirsXDG::binaryPath() const
{
	if(developmentMode())
		return ".";
	else
		return M_BIN_DIR;
}

#endif // VCMI_APPLE, VCMI_ANDROID, VCMI_XDG
#endif // VCMI_WINDOWS, VCMI_UNIX

// Getters for interfaces are separated for clarity.
namespace VCMIDirs
{
	const IVCMIDirs& get()
	{
		#ifdef VCMI_WINDOWS
			static VCMIDirsWIN32 singleton;
		#elif defined(VCMI_ANDROID)
			static VCMIDirsAndroid singleton;
		#elif defined(VCMI_PORTMASTER)
			static VCMIDirsPM singleton;
		#elif defined(VCMI_XDG)
			static VCMIDirsXDG singleton;
		#elif defined(VCMI_MAC)
			static VCMIDirsOSX singleton;
		#elif defined(VCMI_IOS)
			static VCMIDirsIOS singleton;
		#endif

		static std::once_flag flag;
		std::call_once(flag, [] { singleton.init(); });
		return singleton;
	}

	const std::string & appIdentifier()
	{
		static const std::string identifier = []() -> std::string
		{
#ifdef VCMI_ANDROID
			// package name differs between release, daily and debug builds
			CAndroidVMHelper envHelper;
			return envHelper.callStaticStringMethod(CAndroidVMHelper::NATIVE_METHODS_DEFAULT_CLASS, "applicationId");
#elif defined(VCMI_FLATPAK)
			return "eu.vcmi.VCMI";
#elif defined(VCMI_XDG)
			// matches vcmiclient.desktop, which is needed for window icon lookup
			return "vcmiclient";
#else
			return "eu.vcmi.VCMI";
#endif
		}();
		return identifier;
	}
}
