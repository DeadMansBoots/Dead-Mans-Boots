/*
 * ModFiles.cpp, part of VCMI engine (Dead Man's Boots)
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "ModFiles.h"

#include "AddonCode.h"
#include "CModHandler.h"
#include "ModDescription.h"
#include "ModScope.h"

#include "../GameLibrary.h"
#include "../filesystem/CZipLoader.h"
#include "../texts/TextOperations.h"

#include <boost/crc.hpp>
#include <boost/filesystem/fstream.hpp>

VCMI_LIB_NAMESPACE_BEGIN

namespace
{
using Lines = std::vector<std::string>;

/// ASCII letters only, as the catalog's tool does it: a name with other letters stays as it is written
std::string lower(std::string text)
{
	for(char & letter : text)
		if(letter >= 'A' && letter <= 'Z')
			letter = static_cast<char>(letter - 'A' + 'a');
	return text;
}

void addLine(Lines & lines, const std::string & path, uint32_t crc)
{
	if(boost::algorithm::ends_with(path, ".json") && path.find("translation") == std::string::npos)
		lines.push_back(boost::str(boost::format("%s %08x\n") % path % crc));
}

bool addFolder(Lines & lines, const boost::filesystem::path & folder, const std::string & prefix)
{
	boost::system::error_code error;
	for(boost::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
	{
		const std::string path = prefix + lower(TextOperations::filesystemPathToUtf8(it->path().filename()));
		boost::system::error_code ofFile;
		if(boost::filesystem::is_directory(it->path(), ofFile))
		{
			if(!addFolder(lines, it->path(), path + "/"))
				return false;
			continue;
		}
		if(!boost::algorithm::ends_with(path, ".json"))
			continue;
		boost::filesystem::ifstream in(it->path(), std::ios::in | std::ios::binary);
		if(!in)
			return false;
		const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
		if(in.bad())
			return false;
		boost::crc_32_type crc;
		crc.process_bytes(bytes.data(), bytes.size());
		addLine(lines, path, crc.checksum());
	}
	return !error;
}

bool addMod(Lines & lines, const boost::filesystem::path & folder, const std::string & prefix)
{
	boost::system::error_code error;
	for(boost::filesystem::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
	{
		const std::string name = lower(TextOperations::filesystemPathToUtf8(it->path().filename()));
		if(name == "content.zip")
		{
			ZipArchive archive(it->path());
			for(const auto & [packed, crc] : archive.listChecksums())
			{
				const std::string path = lower(boost::algorithm::replace_all_copy(packed, "\\", "/"));
				if(boost::algorithm::starts_with(path, "config/"))
					addLine(lines, prefix + "content/" + path, crc);
			}
			continue;
		}
		boost::system::error_code ofFile;
		if(!boost::filesystem::is_directory(it->path(), ofFile))
			continue;
		if(name == "content")
		{
			for(boost::filesystem::directory_iterator inside(it->path(), error); !error && inside != end; inside.increment(error))
				if(boost::filesystem::is_directory(inside->path(), ofFile) && lower(TextOperations::filesystemPathToUtf8(inside->path().filename())) == "config")
					if(!addFolder(lines, inside->path(), prefix + "content/config/"))
						return false;
		}
		else if(name == "mods")
		{
			for(boost::filesystem::directory_iterator part(it->path(), error); !error && part != end; part.increment(error))
				if(boost::filesystem::is_directory(part->path(), ofFile))
					if(!addMod(lines, part->path(), prefix + "mods/" + lower(TextOperations::filesystemPathToUtf8(part->path().filename())) + "/"))
						return false;
		}
		if(error)
			return false;
	}
	return !error;
}
}

std::optional<uint32_t> ModFiles::rulesNumber(const boost::filesystem::path & modFolder)
{
	Lines lines;
	try
	{
		if(!addMod(lines, modFolder, {}))
			return std::nullopt;
	}
	catch(const std::exception & e)
	{
		logMod->warn("The number of a mod's files could not be worked out: %s", e.what());
		return std::nullopt;
	}
	std::sort(lines.begin(), lines.end());
	boost::crc_32_type number;
	for(const auto & line : lines)
		number.process_bytes(line.data(), line.size());
	return number.checksum() == 0 ? 1 : number.checksum(); // 0: a mod without such files
}

std::map<std::string, ModFiles::InstalledMod> ModFiles::listed(const std::vector<std::string> & active, const std::vector<std::string> & installed,
	const std::function<bool(const std::string &)> & changesGame, const std::function<InstalledMod(const std::string &)> & describe)
{
	std::map<std::string, InstalledMod> result;
	for(const auto & id : active)
	{
		if(id == ModScope::scopeBuiltin() || !changesGame(id))
			continue;
		const std::string root = id.substr(0, id.find('.'));
		if(root != id)
			result.emplace(id, InstalledMod()); // the number of the mod covers the files of its parts, on or off
		if(!result.count(root))
			result.emplace(root, describe(root));
	}
	for(const auto & id : installed)
	{
		const std::string root = id.substr(0, id.find('.'));
		if(root != id && !result.count(root) && !result.count(root + ".") && vstd::contains(active, root) && changesGame(id))
		{
			InstalledMod quiet;
			quiet.version = describe(root).version;
			result.emplace(root + ".", quiet);
		}
	}
	result.emplace(PARTS_LISTED, InstalledMod());
	return result;
}

const std::map<std::string, ModFiles::InstalledMod> & ModFiles::activeMods()
{
	static const std::map<std::string, InstalledMod> mods = []()
	{
		const auto describe = [](const std::string & root)
		{
			InstalledMod mod;
			mod.version = LIBRARY->modh->getModInfo(root).getVersion();
			if(const auto folder = AddonCode::modFolder(root))
				mod.number = rulesNumber(*folder).value_or(0);
			return mod;
		};
		const auto changesGame = [](const std::string & id) { return LIBRARY->modh->getModInfo(id).affectsGameplay(); };
		auto result = listed(LIBRARY->modh->getActiveMods(), LIBRARY->modh->getAllMods(), changesGame, describe);
		std::string line;
		std::string parts;
		for(const auto & [id, mod] : result)
		{
			if(id.find('.') == std::string::npos)
				line += boost::str(boost::format(" %s %s %08x") % id % mod.version.toString() % mod.number);
			else
				parts += " " + id;
		}
		logMod->info("The numbers of the mods' rule files:%s", line);
		logMod->info("The parts of mods that are on:%s", parts);
		return result;
	}();
	return mods;
}

VCMI_LIB_NAMESPACE_END
