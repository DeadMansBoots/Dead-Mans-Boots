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
#include "lobby/BattleOnlyMap.h"
#include "lobby/LastScenarios.h"
#include "lobby/ScenarioListBuilder.h"

#include "../lib/StartInfo.h"
#include "../lib/DmbRelease.h"
#include "../lib/networkPacks/PacksForLobby.h"
#include "../lib/GameLibrary.h"
#include "../lib/VCMIDirs.h"
#include "../lib/modding/CModHandler.h"
#include "../lib/modding/ModDescription.h"
#include "../lib/modding/ModIncompatibility.h"

#include "../lib/CRandomGenerator.h"
#include "../lib/campaign/CampaignHandler.h"
#include "../lib/entities/faction/CTownHandler.h"
#include "../lib/filesystem/Filesystem.h"
#include "../lib/filesystem/CZipLoader.h"
#include "../lib/filesystem/CZipSaver.h"
#include "../lib/filesystem/MinizipExtensions.h"
#include "../lib/filesystem/SavegamePath.h"
#include "../lib/json/JsonNode.h"
#include "../lib/mapping/MapFormatJson.h"

#include <fstream>
#include "../lib/gameState/CGameState.h"
#include "../lib/gameState/SaveMetadata.h"
#include "../lib/json/JsonValidator.h"
#include "../lib/mapping/CMap.h"
#include "../lib/mapping/CMapInfo.h"
#include "../lib/mapping/CMapHeader.h"
#include "../lib/serializer/GameConnection.h"

/// Campaigns are not limited to Maps/, campaign sets use campaigns from Data/
static bool isCampaignResource(const std::string & fileURI)
{
	return CResourceHandler::get()->existsResource(ResourcePath(fileURI, EResType::CAMPAIGN));
}

/// Shows on the client that selected map or campaign can not be started
static void sendInvalidMapMessage(GameConnection & connection, const std::string & reason)
{
	LobbyShowMessage message;
	message.message.appendTextID("vcmi.client.errors.invalidMap");
	message.message.replaceRawString(reason);
	connection.sendPack(message);
}

/// Returns true if canonical path points to an entry inside directory, and not to directory itself
static bool isInsideDirectory(const boost::filesystem::path & canonicalPath, const boost::filesystem::path & directory)
{
	boost::system::error_code ec;
	const auto canonicalDirectory = boost::filesystem::canonical(directory, ec);
	if(ec)
		return false;

	const auto [directoryEnd, pathEnd] = std::mismatch(canonicalDirectory.begin(), canonicalDirectory.end(), canonicalPath.begin(), canonicalPath.end());
	return directoryEnd == canonicalDirectory.end() && pathEnd != canonicalPath.end();
}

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

void ClientPermissionsCheckerNetPackVisitor::visitLobbyQueryState(LobbyQueryState & pack)
{
	// Anyone can query lobby state without being a registered player
	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbyQueryState(LobbyQueryState & pack)
{
	auto lms = srv.describeLobby();
	connection->sendPack(lms);
	result = false;
}

void ApplyOnServerAfterAnnounceNetPackVisitor::visitLobbyQueryState(LobbyQueryState & pack)
{
	// Do nothing - query response is sent directly, no broadcast needed
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbyQuickLoadGame(LobbyQuickLoadGame & pack)
{
	// only host can load quicksave
	result = srv.isClientHost(connection->connectionID) && srv.getState() == EServerState::GAMEPLAY;
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbyRequestQuickLoadInfo(LobbyRequestQuickLoadInfo & pack)
{
	result = srv.isClientHost(connection->connectionID) && srv.getState() == EServerState::GAMEPLAY;
}

static std::string getQuickSavePath(const CGameState & gs)
{
	return SavegamePath::getPath(*gs.getStartInfo(), gs.getMap(), "Quicksave");
}

/// Returns reason why the quick save can not be loaded into the running game, or empty string if it can
static std::string checkQuickSave(const CGameState & gs, const std::string & path)
{
	if(!CResourceHandler::get()->existsResource(ResourcePath(path, EResType::SAVEGAME)))
		return "No quick save found at " + path;

	CMapInfo mapInfo;
	try
	{
		mapInfo.saveInit(ResourcePath(path, EResType::SAVEGAME));
	}
	catch(const std::exception & e)
	{
		return std::string("Failed to load quick save: ") + e.what();
	}

	// initial start info from quick load slot
	const auto * startInfo1 = mapInfo.scenarioOptionsOfSave.get();
	// initial start info from game state (not current start info)
	const auto * startInfo2 = gs.getInitialStartInfo();

	if(!startInfo1)
		return "Missing quick load start info.";
	if(!startInfo2)
		return "Missing server start info.";
	if(startInfo1->startTime != startInfo2->startTime)
		return "Different initial start time.";
	if(startInfo1->mapname != startInfo2->mapname)
		return "Different map name.";
	if(startInfo1->difficulty != startInfo2->difficulty)
		return "Different difficulty.";
	const auto & playerInfos1 = startInfo1->playerInfos;
	const auto & playerInfos2 = startInfo2->playerInfos;
	if(playerInfos1.size() != playerInfos2.size())
		return "Different number of players.";
	if(!std::equal(playerInfos1.begin(), playerInfos1.end(), playerInfos2.begin(), playerInfos2.end(),
		[](const auto & p1, const auto & p2) { return p1.first == p2.first && p1.second.connectedPlayerIDs == p2.second.connectedPlayerIDs; }))
		return "Different players.";
	return {};
}

void ApplyOnServerNetPackVisitor::visitLobbyRequestQuickLoadInfo(LobbyRequestQuickLoadInfo & pack)
{
	LobbyQuickLoadInfo reply;
	reply.error = checkQuickSave(*srv.gh->gs, getQuickSavePath(*srv.gh->gs));
	connection->sendPack(reply);
	result = false;
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbyClientConnected(LobbyClientConnected & pack)
{
	result = srv.getState() == EServerState::LOBBY;
	// DMB (S095 row 95.6; S077, 11-07: "make sure it doesn't cause incompatability for me and the others in our multiplayer games though"): the observer
	// suite and the per-seat AI settings change what the lobby and the game send, so a player whose game writes another format cannot play in this one.
	// Stock VCMI talks down to an older client; here the player is told in one line, and the connection ends
	if(result && srv.refuseOtherVersion(connection, pack))
		result = false;
}

void ApplyOnServerNetPackVisitor::visitLobbyClientConnected(LobbyClientConnected & pack)
{
	if(pack.version < ESerializationVersion::MINIMAL_LOBBY)
	{
		// client of an older version can not read packs of the current lobby protocol
		logNetwork->error("Rejecting client with incompatible serialization version %d", static_cast<int>(pack.version));
		connection->getConnection()->close();
		vstd::erase(srv.activeConnections, connection);
		result = false;
		return;
	}

	auto compatibleVersion = std::min(pack.version, ESerializationVersion::CURRENT);
	connection->setSerializationVersion(compatibleVersion);

	srv.clientConnected(connection, pack.names, pack.uuid, pack.mode);

	// Server need to pass some data to newly connected client
	pack.clientId = connection->connectionID;
	pack.mode = srv.si->mode;
	pack.hostClientId = srv.hostClientId;
	pack.version = DMB_JOINING_VERSION; // S757

	result = true;
}

void ApplyOnServerAfterAnnounceNetPackVisitor::visitLobbyClientConnected(LobbyClientConnected & pack)
{
	// other clients already have map info, only the new client needs it
	LobbyUpdateMapInfo lumi;
	lumi.mapInfo = srv.mi;
	for(const auto & connection : srv.activeConnections)
		if(connection->connectionID == pack.clientId)
			connection->sendPack(lumi);

	srv.updateAndPropagateLobbyState();
	srv.replayLobbyView(pack.clientId); // the page the host is on (October 9th)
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
	const std::string path = getQuickSavePath(*srv.gh->gs);
	LobbyQuickLoadInfo info;
	info.error = checkQuickSave(*srv.gh->gs, path);
	if(!info.error.empty())
	{
		logNetwork->error("Rejecting quick load: %s", info.error);
		connection->sendPack(info);
		result = false;
		return;
	}

	*srv.si = *srv.gh->gs->getStartInfo();
	srv.prepareToRestart();
	// modify StartInfo to load the quicksave
	srv.si->mode = EStartMode::LOAD_GAME;
	srv.si->mapname = path;
	result = true;
}

void ApplyOnServerAfterAnnounceNetPackVisitor::visitLobbyQuickLoadGame(LobbyQuickLoadGame & pack)
{
	for(const auto & connection : srv.activeConnections)
		connection->enterLobbyConnectionMode();
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbySetMap(LobbySetMap & pack)
{
	result = srv.isClientHost(connection->connectionID);

	const auto & selection = pack.selection;
	bool valid = false;
	switch(selection.type)
	{
		case ScenarioSelection::EType::NONE:
			valid = true;
			break;
		case ScenarioSelection::EType::MAP:
			valid = boost::algorithm::istarts_with(selection.fileURI, "Maps/");
			break;
		case ScenarioSelection::EType::CAMPAIGN:
			valid = isCampaignResource(selection.fileURI);
			break;
		case ScenarioSelection::EType::SAVE:
			valid = boost::algorithm::istarts_with(selection.fileURI, "Saves/");
			break;
		case ScenarioSelection::EType::RANDOM_MAP:
			valid = pack.mapGenOpts != nullptr;
			break;
		case ScenarioSelection::EType::BATTLE_ONLY:
			valid = srv.battleOnlyModeStartInfo != nullptr;
			break;
	}

	if(!valid)
	{
		logNetwork->error("Rejecting selection of '%s' with type %d", selection.fileURI, static_cast<int>(selection.type));
		result = false;
	}
}

static std::shared_ptr<CMapInfo> createMapInfo(const LobbySetMap & pack, const BattleOnlyModeStartInfo * battleOnlyModeStartInfo)
{
	auto mapInfo = std::make_shared<CMapInfo>();
	switch(pack.selection.type)
	{
		case ScenarioSelection::EType::NONE:
			return nullptr;
		case ScenarioSelection::EType::MAP:
			mapInfo->mapInit(pack.selection.fileURI);
			break;
		case ScenarioSelection::EType::SAVE:
		{
			// header of a save made with other mods may be read without error but refer to wrong entities
			const ResourcePath file(pack.selection.fileURI, EResType::SAVEGAME);
			JsonValidator validator;
			SaveMetadata::verifyMods(ScenarioListEntry::fromSave(file, validator).metadata);
			mapInfo->saveInit(file);
			break;
		}
		case ScenarioSelection::EType::CAMPAIGN:
			mapInfo->fileURI = pack.selection.fileURI;
			mapInfo->campaignInit();
			break;
		case ScenarioSelection::EType::RANDOM_MAP:
			mapInfo->randomMapInit(*pack.mapGenOpts);
			break;
		case ScenarioSelection::EType::BATTLE_ONLY:
			BattleOnlyMap::write(*battleOnlyModeStartInfo);
			mapInfo->mapInit(BattleOnlyMap::fileURI);
			break;
	}
	return mapInfo;
}

/// Returns entry of the selected file with its status against active mods, nullopt for selections without a listed file
static std::optional<ScenarioListEntry> readSelectedEntry(const ScenarioSelection & selection)
{
	switch(selection.type)
	{
		case ScenarioSelection::EType::MAP:
			return ScenarioListBuilder(ScenarioListEntry::EType::MAP, ELoadMode::NONE).readEntry(ResourcePath(selection.fileURI, EResType::MAP));
		case ScenarioSelection::EType::CAMPAIGN:
			return ScenarioListBuilder(ScenarioListEntry::EType::CAMPAIGN, ELoadMode::NONE).readEntry(ResourcePath(selection.fileURI, EResType::CAMPAIGN));
		case ScenarioSelection::EType::SAVE:
			return ScenarioListBuilder(ScenarioListEntry::EType::SAVE, ELoadMode::NONE).readEntry(ResourcePath(selection.fileURI, EResType::SAVEGAME));
		default:
			return std::nullopt;
	}
}

void ApplyOnServerNetPackVisitor::visitLobbySetMap(LobbySetMap & pack)
{
	if(srv.getState() != EServerState::LOBBY)
	{
		result = false;
		return;
	}

	if(pack.reloadMods)
	{
		std::optional<ScenarioListEntry> entry;
		try
		{
			entry = readSelectedEntry(pack.selection);
		}
		catch(const std::runtime_error & e)
		{
			// loading below reports the error to the host
			logGlobal->error("Failed to read %s: %s", pack.selection.fileURI, e.what());
		}

		// selection that needs no reload is selected as usual, an incompatible one fails to load below
		const bool needsReload = entry && entry->getStatus() == ScenarioListEntry::EStatus::MODS_INACTIVE;
		if(needsReload && !srv.reloadLibrary(entry->metadata["mods"], entry->isExactModList(), pack.selection.fileURI, connection))
		{
			result = false;
			return;
		}
	}

	std::shared_ptr<CMapInfo> mapInfo;
	try
	{
		mapInfo = createMapInfo(pack, srv.battleOnlyModeStartInfo.get());
	}
	catch(const ModIncompatibility & e)
	{
		logGlobal->error("Failed to load %s: %s", pack.selection.fileURI, e.what());

		LobbyShowMessage message;
		message.message.appendRawString(e.getFullErrorMsg());
		connection->sendPack(message);
	}
	catch(const std::exception & e)
	{
		// list entry is built from metadata, so the rest of the file may still be invalid
		logGlobal->error("Failed to load %s: %s", pack.selection.fileURI, e.what());

		sendInvalidMapMessage(*connection, e.what());
	}

	// tutorial and debug start select maps without listing them
	const auto & listRequest = srv.lastScenarioListRequest;
	if(mapInfo && pack.selection.type == ScenarioSelection::EType::MAP && listRequest && listRequest->type == ScenarioListEntry::EType::MAP)
		LastScenarios::rememberMap(pack.selection.fileURI);
	if(mapInfo && pack.selection.type == ScenarioSelection::EType::CAMPAIGN && listRequest && listRequest->type == ScenarioListEntry::EType::CAMPAIGN)
		LastScenarios::rememberCampaign(pack.selection.fileURI);

	srv.updateStartInfoOnMapChange(mapInfo, pack.mapGenOpts);

	// map info contains whole map header and clients receive it in LobbyUpdateMapInfo, so pack is not announced
	srv.updateAndPropagateLobbyState();
	result = false;
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbySetCampaign(LobbySetCampaign & pack)
{
	result = srv.isClientHost(connection->connectionID) && isCampaignResource(pack.fileURI);
	if(!result)
		logNetwork->error("Rejecting campaign '%s'", pack.fileURI);
}

void ApplyOnServerNetPackVisitor::visitLobbySetCampaign(LobbySetCampaign & pack)
{
	if(srv.getState() != EServerState::LOBBY)
	{
		logNetwork->error("Rejecting campaign selection outside of lobby");
		result = false;
		return;
	}

	std::shared_ptr<CampaignState> campaign;
	try
	{
		campaign = std::make_shared<CampaignState>(CampaignHandler::getCampaign(pack.fileURI));
	}
	catch(const std::exception & e)
	{
		// campaign header is listed without its maps, which may be in an unsupported format, for example HotA maps without HotA mod
		logGlobal->error("Failed to load campaign %s: %s", pack.fileURI, e.what());

		sendInvalidMapMessage(*connection, e.what());
		result = false;
		return;
	}

	// without a scenario to play, setCampaign would leave map info unset
	if(campaign->isCampaignFinished())
	{
		logGlobal->error("Rejecting campaign %s: it has no available scenario", pack.fileURI);

		LobbyShowMessage message;
		message.message.appendTextID("vcmi.client.errors.invalidMap");
		message.message.replaceTextID("vcmi.client.errors.noAvailableScenario");
		connection->sendPack(message);
		result = false;
		return;
	}

	campaign->campaignSet = pack.campaignSet;
	srv.setCampaign(campaign);
	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbySetCampaignMap(LobbySetCampaignMap & pack)
{
	if(srv.getState() != EServerState::LOBBY || !srv.si->campState)
	{
		logNetwork->error("Rejecting campaign scenario selection without campaign in lobby");
		result = false;
		return;
	}

	if(!srv.si->campState->getCampaign().allScenarios().contains(pack.mapId) || !srv.si->campState->isAvailable(pack.mapId))
	{
		logNetwork->error("Rejecting selection of unavailable campaign scenario %d", pack.mapId.getNum());
		result = false;
		return;
	}

	srv.setCampaignMap(pack.mapId);
	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbySetCampaignBonus(LobbySetCampaignBonus & pack)
{
	if(srv.getState() != EServerState::LOBBY || !srv.si->campState || srv.campaignMap == CampaignScenarioID::NONE)
	{
		logNetwork->error("Rejecting campaign bonus selection without campaign scenario in lobby");
		result = false;
		return;
	}

	const auto & bonuses = srv.si->campState->getCampaign().scenario(srv.campaignMap).travelOptions.bonusesToChoose;
	if(pack.bonusId < 0 || pack.bonusId >= static_cast<int>(bonuses.size()))
	{
		logNetwork->error("Rejecting invalid campaign bonus %d", pack.bonusId);
		result = false;
		return;
	}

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

void ClientPermissionsCheckerNetPackVisitor::visitLobbyNextCampaignScenario(LobbyNextCampaignScenario & pack)
{
	result = srv.isClientHost(connection->connectionID) && srv.getState() == EServerState::GAMEPLAY;
}

void ApplyOnServerNetPackVisitor::visitLobbyNextCampaignScenario(LobbyNextCampaignScenario & pack)
{
	auto campaign = srv.gh->gs->getStartInfo()->campState;
	if(!campaign || !campaign->currentScenario() || !campaign->isConquered(*campaign->currentScenario()) || campaign->isCampaignFinished())
	{
		logNetwork->error("Rejecting next campaign scenario: current scenario is not won or campaign is finished");
		result = false;
		return;
	}

	srv.prepareToRestart();
	srv.si = std::make_shared<StartInfo>();
	srv.mi.reset();
	srv.setCampaign(campaign);
	result = true;
}

void ApplyOnServerAfterAnnounceNetPackVisitor::visitLobbyNextCampaignScenario(LobbyNextCampaignScenario & pack)
{
	// clients have dropped their lobby state and wait for the one of the next scenario
	srv.updateAndPropagateLobbyState();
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
	
	// StartInfo of the started game, e.g. with players as generated by RMG. Mode tells clients whether game was loaded
	pack.initializedStartInfo = std::make_shared<StartInfo>(*srv.gh->gameState().getStartInfo());
	pack.initializedStartInfo->mode = srv.si->mode;
	pack.initializedGameState = srv.gh->gs;
	result = true;
}

void ApplyOnServerAfterAnnounceNetPackVisitor::visitLobbyStartGame(LobbyStartGame & pack)
{
	srv.startGameImmediately();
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

// DMB (S1006: "players should have the ability to change their own seat color and team")
void ClientPermissionsCheckerNetPackVisitor::visitLobbySetSeatColor(LobbySetSeatColor & pack)
{
	if(srv.isClientHost(connection->connectionID))
	{
		result = true;
		return;
	}

	// their own seat, and never a color another person's seat is drawn in: picking a taken color swaps the two
	const auto mine = srv.getAllClientPlayers(connection->connectionID);
	result = mine.count(pack.color) && std::none_of(srv.si->playerInfos.begin(), srv.si->playerInfos.end(), [&](const auto & other)
	{
		return !mine.count(other.first) && !other.second.isControlledByAI() && other.second.shown() == pack.shown;
	});
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbySetPlayerHandicap(LobbySetPlayerHandicap & pack)
{
	if(srv.isClientHost(connection->connectionID))
	{
		result = true;
		return;
	}

	const auto seat = srv.si->playerInfos.find(pack.color);
	if(seat == srv.si->playerInfos.end() || !srv.getAllClientPlayers(connection->connectionID).count(pack.color))
	{
		result = false;
		return;
	}

	// from a joined player the team is all that is taken; the rest of the seat stays as the host set it
	Handicap teamOnly = seat->second.handicap;
	const auto team = pack.handicap.seatValues.find("team");
	if(team != pack.handicap.seatValues.end() && team->second >= 1 && team->second <= PlayerColor::PLAYER_LIMIT_I)
		teamOnly.seatValues["team"] = team->second;
	else
		teamOnly.seatValues.erase("team");
	pack.handicap = teamOnly;
	result = true;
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
	// DMB (S303, S424; the player's S376 B mockup, "a taken colour swaps the two seats"): the seat is drawn in the picked colour; a seat that was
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
	auto difficulty = static_cast<EMapDifficulty>(std::clamp<uint8_t>(pack.difficulty, 0, 4));
	if(srv.mi && srv.mi->mapHeader)
		difficulty = srv.mi->mapHeader->allowedDifficulties.closest(difficulty);
	srv.si->difficulty = static_cast<uint8_t>(difficulty);
	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbyForceSetPlayer(LobbyForceSetPlayer & pack)
{
	srv.si->playerInfos[pack.targetPlayerColor].connectedPlayerIDs.insert(pack.targetConnectedPlayer);
	srv.watching.erase(pack.targetConnectedPlayer);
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

	// the list on the host's screen shows the new name, as after a deletion (visitLobbyDelete)
	if(srv.lastScenarioListRequest)
	{
		LobbyScenarioList reply;
		reply.list = ScenarioListBuilder(srv.lastScenarioListRequest->type, srv.lastScenarioListRequest->loadMode).build(srv.lastScenarioListRequest->folder);
		connection->sendPack(reply);
	}
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbyDelete(LobbyDelete & pack)
{
	result = srv.isClientHost(connection->connectionID);

	// list shown after deletion is the last one requested
	if(!srv.lastScenarioListRequest)
	{
		logNetwork->error("Rejecting deletion of files before any list was requested");
		result = false;
	}

	for(const auto & file : pack.files)
	{
		const auto type = file.getType();
		if(type != EResType::SAVEGAME && type != EResType::DIRECTORY && type != EResType::MAP)
		{
			logNetwork->error("Rejecting deletion of '%s' of type %d", file.getOriginalName(), static_cast<int>(type));
			result = false;
		}
	}
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbyRequestScenarioList(LobbyRequestScenarioList & pack)
{
	// DMB (November 4th: "can't see regular scenarios on client pc's in a multiplayer lobby"): a guest may ask for the list of maps, to look at
	result = srv.isClientHost(connection->connectionID) || pack.type == ScenarioListEntry::EType::MAP;

	const bool validLoadMode = pack.loadMode == ELoadMode::SINGLE || pack.loadMode == ELoadMode::MULTI || pack.loadMode == ELoadMode::CAMPAIGN || pack.loadMode == ELoadMode::TUTORIAL;
	const bool validType = pack.type == ScenarioListEntry::EType::MAP || pack.type == ScenarioListEntry::EType::CAMPAIGN || (pack.type == ScenarioListEntry::EType::SAVE && validLoadMode);
	if(!validType)
	{
		logNetwork->error("Rejecting scenario list request with invalid type %d or load mode %d", static_cast<int>(pack.type), static_cast<int>(pack.loadMode));
		result = false;
	}
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbySetBattleOnlyModeStartInfo(LobbySetBattleOnlyModeStartInfo & pack)
{
	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbySetBattleOnlyModeStartInfo(LobbySetBattleOnlyModeStartInfo & pack)
{
	srv.battleOnlyModeStartInfo = pack.startInfo;
	result = true;
}

void ApplyOnServerNetPackVisitor::visitLobbyRequestScenarioList(LobbyRequestScenarioList & pack)
{
	const ScenarioListBuilder builder(pack.type, pack.loadMode);
	LobbyScenarioList reply;
	if(!pack.selectFile.empty() && pack.type == ScenarioListEntry::EType::SAVE)
		reply.list = builder.buildForSave(pack.selectFile, reply.selectedFile);
	else if(!pack.selectFile.empty())
		reply.list = builder.buildForFile(pack.selectFile, reply.selectedFile);
	else if(pack.selectLast && pack.type == ScenarioListEntry::EType::MAP)
		reply.list = builder.buildForFile(LastScenarios::getMap(), reply.selectedFile);
	else if(pack.selectLast && pack.type == ScenarioListEntry::EType::CAMPAIGN)
		reply.list = builder.buildForFile(LastScenarios::getCampaign(), reply.selectedFile);
	else if(pack.selectLast)
		reply.list = builder.buildForSave(LastScenarios::getSave(pack.loadMode), reply.selectedFile);
	else
		reply.list = builder.build(pack.folder);
	connection->sendPack(reply);
	result = false;

	if(!srv.isClientHost(connection->connectionID))
		return; // DMB: a guest's look changes nothing of the list on the host's screen
	srv.lastScenarioListRequest = pack;
	srv.lastScenarioListRequest->folder = reply.list.folder;
	srv.lastScenarioListRequest->selectLast = false;
	srv.lastScenarioListRequest->selectFile.clear();
}

void ClientPermissionsCheckerNetPackVisitor::visitLobbyRequestScenarioInfo(LobbyRequestScenarioInfo & pack)
{
	result = srv.isClientHost(connection->connectionID);

	if(pack.selection.type != ScenarioSelection::EType::SAVE || !boost::algorithm::istarts_with(pack.selection.fileURI, "Saves/"))
	{
		logNetwork->error("Rejecting scenario info request for '%s' of type %d", pack.selection.fileURI, static_cast<int>(pack.selection.type));
		result = false;
	}
}

void ApplyOnServerNetPackVisitor::visitLobbyRequestScenarioInfo(LobbyRequestScenarioInfo & pack)
{
	LobbyScenarioInfo reply;
	reply.selection = pack.selection;
	try
	{
		auto mapInfo = std::make_shared<CMapInfo>();
		mapInfo->saveInit(ResourcePath(pack.selection.fileURI, EResType::SAVEGAME));
		reply.mapInfo = mapInfo;
	}
	catch(const std::exception & e)
	{
		// list entry is built from metadata, so the rest of the file may still be invalid
		logGlobal->error("Failed to load %s: %s", pack.selection.fileURI, e.what());
		reply.error = e.what();
	}
	connection->sendPack(reply);
	result = false;
}

static void deleteFile(const ResourcePath & res)
{
	if(res.getType() == EResType::SAVEGAME || res.getType() == EResType::MAP)
	{
		auto name = CResourceHandler::get()->getResourceName(res);
		if (!name)
		{
			logGlobal->error("Failed to find resource with name '%s'", res.getOriginalName());
			return;
		}

		boost::system::error_code ec;
		auto file = boost::filesystem::canonical(*name, ec);
		const auto directory = res.getType() == EResType::SAVEGAME ? VCMIDirs::get().userSavePath() : VCMIDirs::get().userDataPath() / "Maps" / "RandomMaps";

		if (ec)
		{
			logGlobal->error("Failed to delete file '%s'. Reason: %s", res.getOriginalName(), ec.message());
		}
		else if (!isInsideDirectory(file, directory))
		{
			logGlobal->error("Refusing to delete file '%s' outside of directory '%s'", res.getOriginalName(), directory.string());
		}
		else
		{
			boost::filesystem::remove(file);
			if(boost::filesystem::is_empty(file.parent_path()))
				boost::filesystem::remove(file.parent_path());
		}
	}
	else if(res.getType() == EResType::DIRECTORY)
	{
		auto name = CResourceHandler::get()->getResourceName(res);
		if (!name)
		{
			logGlobal->error("Failed to find folder with name '%s'", res.getOriginalName());
			return;
		}

		boost::system::error_code ec;
		auto folder = boost::filesystem::canonical(*name, ec);
		if (ec)
		{
			logGlobal->error("Failed to delete folder '%s'. Reason: %s", res.getOriginalName(), ec.message());
		}
		else if (!isInsideDirectory(folder, VCMIDirs::get().userSavePath()))
		{
			logGlobal->error("Refusing to delete folder '%s' outside of directory '%s'", res.getOriginalName(), VCMIDirs::get().userSavePath().string());
		}
		else
		{
			boost::filesystem::remove_all(folder);
		}
	}
}

void ApplyOnServerNetPackVisitor::visitLobbyDelete(LobbyDelete & pack)
{
	for(const auto & file : pack.files)
		deleteFile(file);

	LobbyScenarioList reply;
	reply.list = ScenarioListBuilder(srv.lastScenarioListRequest->type, srv.lastScenarioListRequest->loadMode).build(srv.lastScenarioListRequest->folder);
	connection->sendPack(reply);
	result = false;
}
