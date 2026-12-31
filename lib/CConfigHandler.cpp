/*
 * CConfigHandler.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "CConfigHandler.h"

#include "filesystem/Filesystem.h"
#include "GameConstants.h"
#include "VCMIDirs.h"
#include "json/JsonUtils.h"
#include "json/JsonValidator.h"

#include <boost/filesystem.hpp>
#include <boost/filesystem/fstream.hpp>


SettingsStorage settings;
SettingsStorage persistentStorage;
SettingsStorage keyBindingsConfig;

template<typename Accessor>
SettingsStorage::NodeAccessor<Accessor>::NodeAccessor(SettingsStorage & _parent, std::vector<std::string> _path):
	parent(_parent),
	path(std::move(_path))
{
}

template<typename Accessor>
SettingsStorage::NodeAccessor<Accessor> SettingsStorage::NodeAccessor<Accessor>::operator[](const std::string & nextNode) const
{
	std::vector<std::string> newPath = path;
	newPath.push_back(nextNode);
	return NodeAccessor(parent, newPath);
}

template<typename Accessor>
SettingsStorage::NodeAccessor<Accessor>::operator Accessor() const
{
	return Accessor(parent, path);
}

template<typename Accessor>
SettingsStorage::NodeAccessor<Accessor> SettingsStorage::NodeAccessor<Accessor>::operator () (std::vector<std::string> _path) const
{
	std::vector<std::string> newPath = path;
	newPath.insert( newPath.end(), _path.begin(), _path.end());
	return NodeAccessor(parent, newPath);
}

SettingsStorage::SettingsStorage():
	write(NodeAccessor<Settings>(*this, std::vector<std::string>() )),
	listen(NodeAccessor<SettingsListener>(*this, std::vector<std::string>() ))
{
}

SettingsStorage::~SettingsStorage()
{
	// hack for possible crash due to static destruction order (setting storage can be destroyed before all listeners have died)
	for(SettingsListener * listener : listeners)
		listener->terminate();
}

static bool settingsInMemory = false;

void keepSettingsInMemory()
{
	settingsInMemory = true;
}

bool writeWholeFile(const boost::filesystem::path & file, const std::string & text)
{
	const auto write = [&text](const boost::filesystem::path & to)
	{
		boost::filesystem::ofstream out(to, std::ios::out | std::ios::trunc);
		out << text;
		out.close();
		return !out.fail();
	};
	boost::system::error_code failed;
	const auto beside = file.parent_path() / boost::filesystem::unique_path(file.filename().string() + ".%%%%%%%%.new");
	if(write(beside))
	{
		boost::filesystem::rename(beside, file, failed); // takes the old file's place in one step
		if(!failed)
			return true;
	}
	// no room for a second file, or somebody has the old one open: written in place, as it always was
	boost::filesystem::remove(beside, failed);
	return write(file);
}

/// what writeWholeFile leaves beside `file` when the program ends in the middle of it; only files an hour old, so none that another program writes now
static void removeUnfinishedSaves(const boost::filesystem::path & file)
{
	boost::system::error_code failed;
	const std::string begins = file.filename().string() + ".";
	std::vector<boost::filesystem::path> old;
	for(boost::filesystem::directory_iterator it(file.parent_path(), failed), end; !failed && it != end; it.increment(failed))
	{
		const std::string name = it->path().filename().string();
		if(name.size() == begins.size() + 12 && boost::algorithm::starts_with(name, begins) && boost::algorithm::ends_with(name, ".new"))
			old.push_back(it->path());
	}
	for(const auto & each : old)
	{
		const auto written = boost::filesystem::last_write_time(each, failed);
		if(!failed && std::time(nullptr) - written > 3600)
			boost::filesystem::remove(each, failed);
	}
}

void SettingsStorage::init(const std::string & dataFilename, const std::string & schemaName)
{
	this->dataFilename = dataFilename;

	JsonPath confName = JsonPath::builtin(dataFilename);

	auto * userConfigs = CResourceHandler::get("config");

	// default values shipped with the game, if any
	config = JsonUtils::assembleFromFiles(confName.getOriginalName());

	if (userConfigs->existsResource(confName))
	{
		JsonNode userConfig(confName, *userConfigs);
		JsonUtils::merge(config, userConfig);
	}
	else
	{
		// Probably new install. Create config file to save settings to
		userConfigs->createResource(dataFilename);
		if(schemaName.empty())
			invalidateNode(std::vector<std::string>());
	}
	if(const auto saved = CResourceHandler::get()->getResourceName(confName))
		removeUnfinishedSaves(*saved);

	if(!schemaName.empty())
	{
		JsonValidator validator;
		schema = validator.getSchema(schemaName);
		JsonUtils::maximize(config, schemaName);
		validator.validate(config, schemaName, "settings");
	}
}

void SettingsStorage::invalidateNode(const std::vector<std::string> &changedPath)
{
	for(SettingsListener * listener : listeners)
		listener->nodeInvalidated(changedPath);

	if(settingsInMemory)
		return;

	JsonNode savedConf = config;
	savedConf.Struct().erase("session");
	if(!schema.isNull())
		JsonUtils::minimize(savedConf, schema);

	writeWholeFile(*CResourceHandler::get("config")->getResourceName(JsonPath::builtin(dataFilename)), savedConf.toString());
}

JsonNode & SettingsStorage::getNode(const std::vector<std::string> & path)
{
	JsonNode *node = &config;
	for(const std::string & value : path)
		node = &(*node)[value];

	return *node;
}

Settings SettingsStorage::get(const std::vector<std::string> & path)
{
	return Settings(*this, path);
}

const JsonNode & SettingsStorage::operator[](const std::string & value) const
{
	return config[value];
}

const JsonNode & SettingsStorage::toJsonNode() const
{
	return config;
}

SettingsListener::SettingsListener(SettingsStorage & _parent, std::vector<std::string> _path):
	parent(_parent),
	path(std::move(_path))
{
	parent.listeners.insert(this);
}

SettingsListener::SettingsListener(const SettingsListener &sl):
	parent(sl.parent),
	path(sl.path),
	callback(sl.callback)
{
	parent.listeners.insert(this);
}

void SettingsListener::terminate()
{
	wasTerminated = true;
}

SettingsListener::~SettingsListener()
{
	if (!wasTerminated)
		parent.listeners.erase(this);
}

void SettingsListener::nodeInvalidated(const std::vector<std::string> &changedPath)
{
	if (!callback)
		return;

	size_t min = std::min(path.size(), changedPath.size());
	size_t mismatch = std::mismatch(path.begin(), path.begin()+min, changedPath.begin()).first - path.begin();

	if (min == mismatch)
		callback(parent.getNode(path));
}

void SettingsListener::operator() (std::function<void(const JsonNode&)> _callback)
{
	callback = std::move(_callback);
}

Settings::Settings(SettingsStorage &_parent, const std::vector<std::string> &_path):
	parent(_parent),
	path(_path),
	node(_parent.getNode(_path)),
	copy(_parent.getNode(_path))
{
}

static SettingsChangeObserver settingsChangeObserver;

void setSettingsChangeObserver(SettingsChangeObserver observer)
{
	settingsChangeObserver = std::move(observer);
}

Settings::~Settings()
{
	if (node != copy)
	{
		if(settingsChangeObserver)
		{
			try
			{
				settingsChangeObserver(parent.dataFilename, path, copy, node);
			}
			catch(...)
			{
			}
		}
		parent.invalidateNode(path);
	}
}

JsonNode* Settings::operator -> ()
{
	return &node;
}

const JsonNode* Settings::operator ->() const
{
	return &node;
}

const JsonNode & Settings::operator[](const std::string & value) const
{
	return node[value];
}

JsonNode & Settings::operator[](const std::string & value)
{
	return node[value];
}

EDisplayMode getDisplayMode()
{
	if(!settings["video"]["fullscreen"].Bool())
		return EDisplayMode::WINDOWED;
	if(settings["video"]["fullscreenExclusive"].Bool())
		return EDisplayMode::FULLSCREEN_EXCLUSIVE;
	return EDisplayMode::FULLSCREEN;
}

void setDisplayMode(EDisplayMode mode)
{
	if(mode == EDisplayMode::WINDOWED)
	{
		Settings fullscreen = settings.write["video"]["fullscreen"];
		fullscreen->Bool() = false;
		return;
	}

	Settings fullscreenExclusive = settings.write["video"]["fullscreenExclusive"];
	fullscreenExclusive->Bool() = mode == EDisplayMode::FULLSCREEN_EXCLUSIVE;

	Settings fullscreen = settings.write["video"]["fullscreen"];
	fullscreen->Bool() = true;
}

void toggleFullscreenMode()
{
	Settings fullscreen = settings.write["video"]["fullscreen"];
	fullscreen->Bool() = !fullscreen->Bool();
}

// Force instantiation of the SettingsStorage::NodeAccessor class template.
// That way method definitions can sit in the cpp file
template struct SettingsStorage::NodeAccessor<SettingsListener>;
template struct SettingsStorage::NodeAccessor<Settings>;
