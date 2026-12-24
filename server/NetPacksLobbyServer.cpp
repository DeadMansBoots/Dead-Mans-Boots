/*
 * NetPacksLobbyServer.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "LobbyNetPackVisitors.h"

#include "CVCMIServer.h"
#include "CGameHandler.h"

#include "../lib/StartInfo.h"
#include "../lib/DmbRelease.h"
#include "../lib/networkPacks/PacksForLobby.h"
#include "../lib/GameLibrary.h"
#include "../lib/VCMIDirs.h"

#include "../lib/CRandomGenerator.h"
#include "../lib/campaign/CampaignState.h"
#include "../lib/entities/faction/CTownHandler.h"
#include "../lib/filesystem/Filesystem.h"
#include "../lib/filesystem/CZipLoader.h"
#include "../lib/filesystem/CZipSaver.h"
#include "../lib/filesystem/MinizipExtensions.h"
#include "../lib/json/JsonNode.h"
#include "../lib/mapping/MapFormatJson.h"

#include <fstream>
#include "../lib/gameState/CGameState.h"
#include "../lib/mapping/CMapInfo.h"
#include "../lib/mapping/CMapHeader.h"
#include "../lib/serializer/GameConnection.h"

void ClientPermissionsCheckerNetPackVisitor::visitForLobby(CPackForLobby & pack)
{
	if(pack.isForServer())
	{
		result = srv.isClientHost(connection->connectionID);
	}
}

void ApplyOnServerAfterAnnounceNetPackVisitor::visitForLobby(CPackForLobby & pack)
{
	// Propagate options after every CLobbyPackToServer
	if(pack.isForServer())
	{
		srv.updateAndPropagateLobbyState();
	}
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbyQuickLoadGame(LobbyQuickLoadGame & pack)
{
	// only host can load quicksave
	result = srv.isClientHost(connection->connectionID);
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbyClientConnected(LobbyClientConnected & pack)
{
	result = srv.getState() == EServerState::LOBBY;
	// DMB (S095 row 95.6; S077, K 11-07: "make sure it doesn't cause incompatability for me and the others in our multiplayer games though"): the observer
	// suite and the per-seat AI settings change what the lobby and the game send, so a player whose game writes another format cannot play in this one.
	// Stock VCMI talks down to an older client; here the player is told in one line, and the connection ends
	if(result && pack.version != ESerializationVersion::CURRENT)
	{
		logNetwork->warn("A player with another game data format (%d, this game %d) asked to join: told that both need the same Dead Man's Boots version",
			static_cast<int>(pack.version), static_cast<int>(ESerializationVersion::CURRENT));
		try
		{
			connection->setSerializationVersion(std::min(pack.version, ESerializationVersion::CURRENT)); // the message in the player's own format
			LobbyShowMessage why;
			why.message.appendRawString(std::string("You cannot join this game: the host runs Dead Man's Boots ") + DMB_RELEASE_TEXT
				+ ", a different version from yours. Everyone in a game needs the same version: update in the launcher, then join again.");
			connection->sendPack(why);
		}
		catch(const std::exception &)
		{
		}
		if(auto network = connection->getConnection())
			network->close();
		result = false;
	}
}

void ApplyOnServerNetPackVisitor::visitLobbyClientConnected(LobbyClientConnected & pack)
{
	auto compatibleVersion = std::min(pack.version, ESerializationVersion::CURRENT);
	connection->setSerializationVersion(compatibleVersion);

	srv.clientConnected(connection, pack.names, pack.uuid, pack.mode);

	// Server need to pass some data to newly connected client
	pack.clientId = connection->connectionID;
	pack.mode = srv.si->mode;
	pack.hostClientId = srv.hostClientId;
	pack.version = compatibleVersion;

	result = true;
}

void ApplyOnServerAfterAnnounceNetPackVisitor::visitLobbyClientConnected(LobbyClientConnected & pack)
{
	srv.updateAndPropagateLobbyState();
	srv.replayLobbyView(pack.clientId); // the page the host is on (K, October 9th)
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbyClientDisconnected(LobbyClientDisconnected & pack)
{
	if(pack.clientId != connection->connectionID)
	{
		result = false;
		return;
	}

	if(pack.shutdownServer)
	{
		if(!srv.wasStartedByClient())
		{
			result = false;
			return;
		}

		if(connection->connectionID != srv.hostClientId)
		{
			result = false;
			return;
		}
	}

	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbyClientDisconnected(LobbyClientDisconnected & pack)
{
	connection->getConnection()->close();
	srv.clientDisconnected(connection);
	result = true;
}

void ApplyOnServerAfterAnnounceNetPackVisitor::visitLobbyClientDisconnected(LobbyClientDisconnected & pack)
{
	srv.updateAndPropagateLobbyState();
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbyChatMessage(LobbyChatMessage & pack)
{
	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbyQuickLoadGame(LobbyQuickLoadGame & pack)
{
	*srv.si = *srv.gh->gs->getStartInfo();
	srv.prepareToRestart();
	// modify StartInfo to load the quicksave
	srv.si->mode = EStartMode::LOAD_GAME;
	srv.si->mapname = pack.saveFilePath;
	result = true;
}

void ApplyOnServerAfterAnnounceNetPackVisitor::visitLobbyQuickLoadGame(LobbyQuickLoadGame & pack)
{
	for(const auto & connection : srv.activeConnections)
		connection->enterLobbyConnectionMode();
}

void ApplyOnServerNetPackVisitor::visitLobbySetMap(LobbySetMap & pack)
{
	if(srv.getState() != EServerState::LOBBY)
	{
		result = false;
		return;
	}

	srv.updateStartInfoOnMapChange(pack.mapInfo, pack.mapGenOpts);

	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbySetCampaign(LobbySetCampaign & pack)
{
	srv.si->mapname = pack.ourCampaign->getFilename();
	srv.si->mode = EStartMode::CAMPAIGN;
	srv.si->campState = pack.ourCampaign;
	srv.si->turnTimerInfo = TurnTimerInfo{};

	bool isCurrentMapConquerable = pack.ourCampaign->currentScenario() && pack.ourCampaign->isAvailable(*pack.ourCampaign->currentScenario());

	auto scenarios = pack.ourCampaign->allScenarios();
	for(auto scenarioID : boost::adaptors::reverse(scenarios)) // reverse -> on multiple scenario selection set lowest id at the end
	{
		if(pack.ourCampaign->isAvailable(scenarioID))
		{
			if(!isCurrentMapConquerable || (isCurrentMapConquerable && scenarioID == *pack.ourCampaign->currentScenario()))
			{
				srv.setCampaignMap(scenarioID);
			}
		}
	}
	
	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbySetCampaignMap(LobbySetCampaignMap & pack)
{
	srv.setCampaignMap(pack.mapId);

	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbySetCampaignBonus(LobbySetCampaignBonus & pack)
{
	srv.setCampaignBonus(pack.bonusId);

	result = true;
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbyGuiAction(LobbyGuiAction & pack)
{
	result = srv.isClientHost(connection->connectionID);
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbyRestartGame(LobbyRestartGame & pack)
{
	result = srv.isClientHost(connection->connectionID);
}

void ApplyOnServerNetPackVisitor::visitLobbyRestartGame(LobbyRestartGame & pack)
{
	*srv.si = srv.startInfoForRestart(*srv.gh->gs->getInitialStartInfo());
	srv.prepareToRestart();

	result = true;
}

void ApplyOnServerAfterAnnounceNetPackVisitor::visitLobbyRestartGame(LobbyRestartGame & pack)
{
	for(const auto & connection : srv.activeConnections)
		connection->enterLobbyConnectionMode();
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbyPrepareStartGame(LobbyPrepareStartGame & pack)
{
	result = srv.isClientHost(connection->connectionID);
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbyStartGame(LobbyStartGame & pack)
{
	result = srv.isClientHost(connection->connectionID);
}

void ApplyOnServerNetPackVisitor::visitLobbyStartGame(LobbyStartGame & pack)
{
	try
	{
		srv.verifyStateBeforeStart(true);
	}
	catch(const std::exception &)
	{
		result = false;
		return;
	}
	
	// Server will prepare gamestate and we announce StartInfo to clients
	if(!srv.prepareToStartGame())
	{
		result = false;
		return;
	}
	
	pack.initializedStartInfo = std::make_shared<StartInfo>(*srv.gh->gameState().getInitialStartInfo());
	pack.initializedGameState = srv.gh->gs;
	result = true;
}

void ApplyOnServerAfterAnnounceNetPackVisitor::visitLobbyStartGame(LobbyStartGame & pack)
{
	srv.startGameImmediately();
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbyChangeHost(LobbyChangeHost & pack)
{
	result = srv.isClientHost(connection->connectionID);
}

void ApplyOnServerNetPackVisitor::visitLobbyChangeHost(LobbyChangeHost & pack)
{
	result = true;
}

void ApplyOnServerAfterAnnounceNetPackVisitor::visitLobbyChangeHost(LobbyChangeHost & pack)
{
	auto result = srv.passHost(pack.newHostConnectionId);
	
	if(!result)
	{
		logGlobal->error("passHost returned false. What does it mean?");
	}
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbyChangePlayerOption(LobbyChangePlayerOption & pack)
{
	if(srv.isClientHost(connection->connectionID))
	{
		result = true;
		return;
	}

	if(vstd::contains(srv.getAllClientPlayers(connection->connectionID), pack.color))
	{
		result = true;
		return;
	}

	result = false;
}

void ApplyOnServerNetPackVisitor::visitLobbyChangePlayerOption(LobbyChangePlayerOption & pack)
{
	// reject option changes for a player not present in the current map (invalid color, or campaign/random-map lobby without a header)
	if(!srv.mi || !srv.mi->mapHeader || pack.color.getNum() >= srv.mi->mapHeader->players.size())
	{
		srv.announceMessage("Cannot change options for player " + pack.color.toString() + " - not present in the current map");
		return;
	}

	switch(pack.what)
	{
	case LobbyChangePlayerOption::TOWN_ID:
		srv.optionSetCastle(pack.color, FactionID(pack.value));
		break;
	case LobbyChangePlayerOption::TOWN:
		srv.optionNextCastle(pack.color, pack.value);
		break;
	case LobbyChangePlayerOption::HERO_ID:
		srv.optionSetHero(pack.color, HeroTypeID(pack.value));
		break;
	case LobbyChangePlayerOption::HERO:
		srv.optionNextHero(pack.color, pack.value);
		break;
	case LobbyChangePlayerOption::BONUS_ID:
		srv.optionSetBonus(pack.color, static_cast<PlayerStartingBonus>(pack.value));
		break;
	case LobbyChangePlayerOption::BONUS:
		srv.optionNextBonus(pack.color, pack.value);
		break;
	}
	
	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbySetPlayer(LobbySetPlayer & pack)
{
	srv.setPlayer(pack.clickedColor);
	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbySetPlayerName(LobbySetPlayerName & pack)
{
	srv.setPlayerName(pack.color, pack.name);
	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbySetPlayerHandicap(LobbySetPlayerHandicap & pack)
{
	srv.setPlayerHandicap(pack.color, pack.handicap);
	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbySetPlayerAI(LobbySetPlayerAI & pack)
{
	// DMB (S002): the host's choice of one seat's AI and tier, stored in the seat. Only the host gets here (visitForLobby's check).
	// An AI name is kept as text and resolved by the client that runs the seat (CClient::aiNameForPlayer); a name too long to be an
	// AI's or a tier outside -1 to 4 is refused, and the seat keeps what it had
	auto seat = srv.si->playerInfos.find(pack.color);
	if(seat == srv.si->playerInfos.end() || pack.aiTier < -1 || pack.aiTier > 4 || pack.aiAdventure.size() > 64 || pack.aiBattle.size() > 64)
	{
		result = false;
		return;
	}
	seat->second.aiAdventure = pack.aiAdventure;
	seat->second.aiBattle = pack.aiBattle;
	seat->second.aiTier = pack.aiTier;
	seat->second.aiThoughts = pack.aiThoughts;
	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbySetSeatColor(LobbySetSeatColor & pack)
{
	// DMB (S303, S424; K's S376 B mockup, "a taken colour swaps the two seats"): the seat is drawn in the picked colour; a seat that was
	// drawn in it takes the picker's old colour. Only the host gets here (visitForLobby's check). A seat drawn in its own colour stores none
	auto seat = srv.si->playerInfos.find(pack.color);
	if(seat == srv.si->playerInfos.end() || !pack.shown.isValidPlayer())
	{
		result = false;
		return;
	}
	const PlayerColor previous = seat->second.shown();
	for(auto & other : srv.si->playerInfos)
		if(other.first != pack.color && other.second.shown() == pack.shown)
			other.second.shownColor = previous == other.first ? PlayerColor::CANNOT_DETERMINE : previous;
	seat->second.shownColor = pack.shown == pack.color ? PlayerColor::CANNOT_DETERMINE : pack.shown;
	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbySetSimturns(LobbySetSimturns & pack)
{
	srv.si->simturnsInfo = pack.simturnsInfo;
	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbySetTurnTime(LobbySetTurnTime & pack)
{
	srv.si->turnTimerInfo = pack.turnTimerInfo;
	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbySetExtraOptions(LobbySetExtraOptions & pack)
{
	srv.si->extraOptionsInfo = pack.extraOptionsInfo;
	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbySetDifficulty(LobbySetDifficulty & pack)
{
	srv.si->difficulty = std::clamp<uint8_t>(pack.difficulty, 0, 4);
	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbyForceSetPlayer(LobbyForceSetPlayer & pack)
{
	srv.si->playerInfos[pack.targetPlayerColor].connectedPlayerIDs.insert(pack.targetConnectedPlayer);
	result = true;
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbyPvPAction(LobbyPvPAction & pack)
{
	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbyPvPAction(LobbyPvPAction & pack)
{
	std::vector<FactionID> allowedTowns;

	for (auto const & factionID : LIBRARY->townh->getDefaultAllowed())
		if(std::find(pack.bannedTowns.begin(), pack.bannedTowns.end(), factionID) == pack.bannedTowns.end())
			allowedTowns.push_back(factionID);

	std::vector<FactionID> randomFaction1;
	std::sample(allowedTowns.begin(), allowedTowns.end(), std::back_inserter(randomFaction1), 1, std::mt19937{std::random_device{}()});
	std::vector<FactionID> randomFaction2;
	std::sample(allowedTowns.begin(), allowedTowns.end(), std::back_inserter(randomFaction2), 1, std::mt19937{std::random_device{}()});

	MetaString txt;

	switch(pack.action) {
		case LobbyPvPAction::COIN:
			txt.appendTextID("vcmi.lobby.pvp.coin.hover");
			txt.appendRawString(" - " + std::to_string(CRandomGenerator::getDefault().nextInt(1)));
			srv.announceTxt(txt);
			break;
		case LobbyPvPAction::RANDOM_TOWN:
			if(!allowedTowns.size())
				break;
			txt.appendTextID("core.overview.3");
			txt.appendRawString(" - ");
			txt.appendTextID(LIBRARY->townh->getById(randomFaction1[0])->getNameTextID());
			srv.announceTxt(txt);
			break;
		case LobbyPvPAction::RANDOM_TOWN_VS:
			if(!allowedTowns.size())
				break;
			txt.appendTextID("core.overview.3");
			txt.appendRawString(" - ");
			txt.appendTextID(LIBRARY->townh->getById(randomFaction1[0])->getNameTextID());
			txt.appendRawString(" ");
			txt.appendTextID("vcmi.lobby.pvp.versus");
			txt.appendRawString(" ");
			txt.appendTextID(LIBRARY->townh->getById(randomFaction2[0])->getNameTextID());
			srv.announceTxt(txt);
			break;
	}
	result = true;
}

namespace
{
/// DMB: a generated map's name as the scenario list shows it is the "name" of its header.json, inside the
/// .vmap (a zip). Writes `newName` there: the map is unpacked to a scratch folder, the header changed, and a
/// new archive of the same files written beside the map and moved over it. Returns the reason it could not,
/// empty when it did.
std::string renameMapHeader(const boost::filesystem::path & mapFile, const std::string & newName)
{
	boost::system::error_code ec;
	const auto scratch = boost::filesystem::temp_directory_path(ec) / boost::filesystem::unique_path("dmb-rename-%%%%-%%%%", ec);
	const auto rewritten = boost::filesystem::path(mapFile.string() + ".renaming");
	std::string problem;
	try
	{
		std::vector<std::string> names;
		{
			ZipArchive archive(mapFile);
			names = archive.listFiles();
			if(!archive.extract(scratch, names))
				throw std::runtime_error("the map could not be unpacked");
		}

		const auto headerName = std::string(CMapFormatJson::HEADER_FILE_NAME);
		std::ifstream headerIn((scratch / headerName).string(), std::ios::binary);
		const std::string headerText((std::istreambuf_iterator<char>(headerIn)), std::istreambuf_iterator<char>());
		JsonNode header(reinterpret_cast<const std::byte *>(headerText.data()), headerText.size(), headerName);
		JsonNode & strings = header["name"]["exactStrings"];
		if(!strings.isVector() || strings.Vector().empty())
			throw std::runtime_error("this map keeps its name in a form the game cannot rewrite");
		strings.Vector()[0].String() = newName;
		const std::string headerOut = header.toString();

		{
			CZipSaver saver(std::make_shared<CDefaultIOApi>(), rewritten);
			for(const auto & name : names)
			{
				if(boost::algorithm::ends_with(name, "/"))
					continue;
				std::string data = headerOut;
				if(name != headerName)
				{
					std::ifstream in((scratch / name).string(), std::ios::binary);
					data.assign((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
				}
				auto stream = saver.addFile(name);
				if(stream->write(reinterpret_cast<const ui8 *>(data.data()), data.size()) != static_cast<si64>(data.size()))
					throw std::runtime_error("the renamed map could not be written");
			}
		}
		boost::filesystem::rename(rewritten, mapFile, ec);
		if(ec)
			throw std::runtime_error("the renamed map could not replace the old one: " + ec.message());
	}
	catch(const std::exception & e)
	{
		problem = e.what();
		boost::filesystem::remove(rewritten, ec);
	}
	boost::filesystem::remove_all(scratch, ec);
	return problem;
}
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbyRename(LobbyRename & pack)
{
	result = srv.isClientHost(connection->connectionID);
}

void ApplyOnServerNetPackVisitor::visitLobbyRename(LobbyRename & pack)
{
	// DMB: only a generated map, only from the user's Maps/RandomMaps (as a delete of one is), and a name that
	// is something a person typed
	std::string newName = boost::algorithm::trim_copy(pack.newName);
	newName.erase(std::remove_if(newName.begin(), newName.end(), [](unsigned char c) { return c < 32; }), newName.end());
	if(newName.empty() || newName.size() > 80)
	{
		logGlobal->error("Not renaming '%s': the new name is empty or longer than 80 characters", pack.name);
		return;
	}
	const auto res = ResourcePath(pack.name, EResType::MAP);
	const auto name = CResourceHandler::get()->getResourceName(res);
	if(!name)
	{
		logGlobal->error("Failed to find resource with name '%s'", res.getOriginalName());
		return;
	}
	boost::system::error_code ec;
	const auto file = boost::filesystem::canonical(*name, ec);
	boost::system::error_code folderEc;
	const auto randomMaps = boost::filesystem::canonical(VCMIDirs::get().userDataPath() / "Maps" / "RandomMaps", folderEc);
	const auto relative = ec || folderEc ? boost::filesystem::path() : file.lexically_relative(randomMaps);
	if(relative.empty() || *relative.begin() == "..")
	{
		logGlobal->error("Not renaming '%s': a random map is renamed only inside Maps/RandomMaps", res.getOriginalName());
		return;
	}
	const std::string problem = renameMapHeader(file, newName);
	if(!problem.empty())
		logGlobal->error("Failed to rename '%s': %s", file.string(), problem);
	else
		logGlobal->info("Map %s renamed to '%s'", file.string(), newName);

	LobbyUpdateState lus;
	lus.state = srv;
	lus.refreshList = true;
	srv.announcePack(lus);
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbyDelete(LobbyDelete & pack)
{
	result = srv.isClientHost(connection->connectionID);
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbySetBattleOnlyModeStartInfo(LobbySetBattleOnlyModeStartInfo & pack)
{
	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbyDelete(LobbyDelete & pack)
{
	if(pack.type == LobbyDelete::EType::SAVEGAME || pack.type == LobbyDelete::EType::RANDOMMAP)
	{
		auto res = ResourcePath(pack.name, pack.type == LobbyDelete::EType::SAVEGAME ? EResType::SAVEGAME : EResType::MAP);
		auto name = CResourceHandler::get()->getResourceName(res);
		if (!name)
		{
			logGlobal->error("Failed to find resource with name '%s'", res.getOriginalName());
			return;
		}

		boost::system::error_code ec;
		auto file = boost::filesystem::canonical(*name, ec);

		// DMB: a random map goes only from the user's Maps/RandomMaps, whatever map the client names (the
		// scenario list can now ask from its RandomMaps folder, where the rest of the list is a step away)
		bool outsideRandomMaps = false;
		if(!ec && pack.type == LobbyDelete::EType::RANDOMMAP)
		{
			boost::system::error_code folderEc;
			const auto randomMaps = boost::filesystem::canonical(VCMIDirs::get().userDataPath() / "Maps" / "RandomMaps", folderEc);
			const auto relative = file.lexically_relative(randomMaps);
			outsideRandomMaps = folderEc || relative.empty() || *relative.begin() == "..";
		}

		if (ec)
		{
			logGlobal->error("Failed to delete file '%s'. Reason: %s", res.getOriginalName(), ec.message());
		}
		else if (outsideRandomMaps)
		{
			logGlobal->error("Not deleting '%s': a random map is deleted only from Maps/RandomMaps", file.string());
		}
		else
		{
			boost::filesystem::remove(file);
			if(boost::filesystem::is_empty(file.parent_path()))
				boost::filesystem::remove(file.parent_path());
		}
	}
	else if(pack.type == LobbyDelete::EType::SAVEGAME_FOLDER)
	{
		auto res = ResourcePath("Saves/" + pack.name, EResType::DIRECTORY);
		auto name = CResourceHandler::get()->getResourceName(res);
		if (!name)
		{
			logGlobal->error("Failed to find folder with name '%s'", res.getOriginalName());
			return;
		}

		boost::system::error_code ec;
		auto folder = boost::filesystem::canonical(*name);
		if (ec)
		{
			logGlobal->error("Failed to delete folder '%s'. Reason: %s", res.getOriginalName(), ec.message());
		}
		else
		{
			boost::filesystem::remove_all(folder);
		}
	}

	LobbyUpdateState lus;
	lus.state = srv;
	lus.refreshList = true;
	srv.announcePack(lus);
}
