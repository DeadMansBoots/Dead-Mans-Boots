/*
 * StartInfo.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "vstd/DateUtils.h"

#include "GameConstants.h"
#include "TurnTimerInfo.h"
#include "ExtraOptionsInfo.h"
#include "campaign/CampaignConstants.h"
#include "mapping/MapDifficulty.h"
#include "serializer/GameConnectionID.h"
#include "serializer/Serializeable.h"
#include "serializer/PlayerConnectionID.h"
#include "mapObjects/army/CStackBasicDescriptor.h"
#include "ResourceSet.h"

class CMapGenOptions;
class ITranslator;
class CampaignState;
class CMapInfo;
struct PlayerInfo;
class PlayerColor;

struct DLL_LINKAGE SimturnsInfo
{
	/// Minimal number of turns that must be played simultaneously even if contact has been detected
	int requiredTurns = 0;
	/// Maximum number of turns that might be played simultaneously unless contact is detected
	int optionalTurns = 0;
	/// If set to true, human and 1 AI can act at the same time
	bool allowHumanWithAI = false;
	/// If set to true, allied players can play simultaneously even after contacting each other
	bool ignoreAlliedContacts = true;

	bool operator == (const SimturnsInfo & other) const
	{
		return requiredTurns == other.requiredTurns &&
				optionalTurns == other.optionalTurns &&
				ignoreAlliedContacts == other.ignoreAlliedContacts &&
				allowHumanWithAI == other.allowHumanWithAI;
	}

	template <typename Handler>
	void serialize(Handler &h)
	{
		h & requiredTurns;
		h & optionalTurns;
		h & allowHumanWithAI;
		h & ignoreAlliedContacts;
	}
};

enum class PlayerStartingBonus : int8_t
{
	RANDOM   = -1,
	ARTIFACT =  0,
	GOLD     =  1,
	RESOURCE =  2,
	// DMB (S065, K 11-07: "as long is it started with the same conditions as nullkiller"): no bonus, so two seats can start alike
	NONE     =  3
};

struct DLL_LINKAGE Handicap {
	TResources startBonus = TResources();
	int percentIncome = 100;
	int percentGrowth = 100;
	/// DMB (S332, K 11-19: "for ai's that have implicit handicap/cheats, we should dynamically load those (based on the ai and difficulty
	/// level) and allow the player to adjust them as they see fit"): the host's "Sees map" for a computer seat: -1 as the AI and its tier
	/// decide (Nullkiller's openMap, with cheats allowed and no human ally), 0 never, 1 always
	int8_t seesMap = -1;
	/// DMB (S380, K 11-19: "Yes, build all of them in this order: your four ticked ones first, then the rest"): the four K ticked: the seat's
	/// heroes' movement points (land and sea) and spell points as a percent of normal, the starting heroes' troops as a percent, and an
	/// artifact for its first hero. 100 and NONE are none; each comes on top of an AI's own bonuses
	int percentMovement = 100;
	int percentMana = 100;
	int percentArmy = 100;
	ArtifactID startArtifact = ArtifactID::NONE;
	/// DMB (S380, the rest of the S330 table; S396 row 29): the number rows by name (DmbSeatBonuses.h), each stored only when it is not its
	/// row's neutral value; the starting hero's spell and secondary skill, the home town's starting buildings, and a creature stack (with its
	/// count in seatValues "stackCount") for the first hero
	std::map<std::string, int32_t> seatValues;
	SpellID startSpell = SpellID::NONE;
	SecondarySkill startSkill = SecondarySkill::NONE;
	std::vector<BuildingID> startBuildings;
	CreatureID stackCreature = CreatureID::NONE;
	/// DMB (S495 items 17 and 20, K 11-24: all twenty seat options ticked): the first hero's name and portrait (another hero's), and the home
	/// town's name, as the host typed or picked them; empty and NONE keep the game's own
	std::string heroName;
	HeroTypeID heroPortrait = HeroTypeID::NONE;
	std::string townName;

	/// a seat's number row, or the row's neutral value when the seat has none
	int32_t seatValue(const std::string & key, int32_t neutral) const
	{
		auto it = seatValues.find(key);
		return it == seatValues.end() ? neutral : it->second;
	}

	/// a seat whose handicap differs from stock's (the lobby's gear, S332); S519, S520: heroName, heroPortrait and townName are off and do not count
	bool isCustom() const
	{
		return !startBonus.empty() || percentIncome != 100 || percentGrowth != 100 || seesMap >= 0 || percentMovement != 100 || percentMana != 100
			|| percentArmy != 100 || startArtifact != ArtifactID::NONE || !seatValues.empty() || startSpell != SpellID::NONE
			|| startSkill != SecondarySkill::NONE || !startBuildings.empty() || stackCreature != CreatureID::NONE;
	}

	template <typename Handler>
	void serialize(Handler &h)
	{
		h & startBonus;
		h & percentIncome;
		h & percentGrowth;
		if(h.version >= Handler::Version::DMB_SEAT_SEES_MAP)
			h & seesMap;
		if(h.version >= Handler::Version::DMB_SEAT_BONUSES)
		{
			h & percentMovement;
			h & percentMana;
			h & percentArmy;
			h & startArtifact;
		}
		if(h.version >= Handler::Version::DMB_SEAT_BONUSES_2)
		{
			h & seatValues;
			h & startSpell;
			h & startSkill;
			h & startBuildings;
			h & stackCreature;
		}
		if(h.version >= Handler::Version::DMB_SEAT_BONUSES_3)
		{
			h & heroName;
			h & heroPortrait;
			h & townName;
		}
	}
};

/// Struct which describes the name, the color, the starting bonus of a player
struct DLL_LINKAGE PlayerSettings
{
	PlayerStartingBonus bonus;
	FactionID castle;
	HeroTypeID hero;
	HeroTypeID heroPortrait; //-1 if default, else ID

	std::string heroNameTextId;
	PlayerColor color; //from 0 -

	Handicap handicap;

	std::string name;
	std::set<PlayerConnectionID> connectedPlayerIDs; //Empty - AI, or connectrd player ids
	bool compOnly; //true if this player is a computer only player; required for RMG
	/// DMB (S002, K 11-07: "any mix of any ai at any difficulty in any slot"): the seat's own AI, set by the host in the lobby's AI
	/// Settings. Empty = the launcher's default (Adventure Map Enemies or Allies; Enemy AI in battles). Kept while a human holds the
	/// seat, so the same AI takes it back (hot join, a dropped player)
	std::string aiAdventure;
	std::string aiBattle;
	/// the seat's AI tier, 0 (Pawn) to 4 (King); -1 = as the map (StartInfo::difficulty)
	int8_t aiTier = -1;
	/// DMB (S073, K 11-07: "toggle chat \"thought\" entries per AI slot in the pre-game per-ai config menu"): the seat's AI writes its
	/// thoughts to the chat; off by default; only an AI whose plugin declares thoughts uses it
	bool aiThoughts = false;
	/// DMB (S303, S424): the colour the seat is drawn in, picked in its Seat Settings; CANNOT_DETERMINE = its own (DmbSeatColours.h)
	PlayerColor shownColor = PlayerColor::CANNOT_DETERMINE;
	/// DMB (S751, K, December 24th: "there should also be an option to let the seat go cold/inactive (no ai or player)"): nobody plays the seat; its turns are
	/// passed over (TurnOrderProcessor), everything it owns stays. Set by the host in Host Controls. The last field: an AI library reads those before it
	bool inactive = false;
	PlayerColor shown() const { return shownColor.isValidPlayer() ? shownColor : color; }
	template <typename Handler>
	void serialize(Handler &h)
	{
		h & castle;
		h & hero;
		h & heroPortrait;
		h & heroNameTextId;
		// DMB (S065): a client or save from before DMB_AI_SEATS knows no NONE; it is given RANDOM's place in that view only
		if(h.saving && h.version < Handler::Version::DMB_AI_SEATS && bonus == PlayerStartingBonus::NONE)
		{
			PlayerStartingBonus older = PlayerStartingBonus::RANDOM;
			h & older;
		}
		else
			h & bonus;
		h & color;
		h & handicap;
		h & name;
		h & connectedPlayerIDs;
		h & compOnly;
		if(h.version >= Handler::Version::DMB_AI_SEATS)
		{
			h & aiAdventure;
			h & aiBattle;
			h & aiTier;
			h & aiThoughts;
		}
		if(h.version >= Handler::Version::DMB_SEAT_COLOURS)
			h & shownColor;
		if(h.version >= Handler::Version::DMB_INACTIVE_SEATS)
			h & inactive;
	}
	/// DMB (S002): the seat's tier when the host set one (0 to 4), else the map's difficulty
	int aiTierOr(int mapDifficulty) const { return aiTier >= 0 && aiTier <= 4 ? aiTier : mapDifficulty; }
	/// DMB (S375, K 11-19: "all should first and foremost abide to the general game settings ... ai seat starting resources change based on
	/// their own difficulty if it is later changed independently"): the difficulty whose config/difficulty.json row this seat starts from:
	/// a human seat the game's, a computer seat its own tier (else the game's). The handicap's startBonus comes on top of that row, so a
	/// later change of the seat's tier re-picks the row and keeps what the host added
	int startingTier(bool human, int gameDifficulty) const { return std::clamp(human ? gameDifficulty : aiTierOr(gameDifficulty), 0, 4); }
	/// the resources of that row ("human" or "ai" block of config/difficulty.json, with mods)
	static TResources difficultyResources(bool human, int tier);

	PlayerSettings();
	bool isControlledByAI() const;
	bool isControlledByHuman() const;

	FactionID getCastleValidated() const;
	HeroTypeID getHeroValidated() const;
};

enum class EStartMode : int32_t
{
	NEW_GAME,
	LOAD_GAME,
	CAMPAIGN,
	INVALID = 255
};

enum class ELoadMode : ui8
{
	NONE = 0, SINGLE, MULTI, CAMPAIGN, TUTORIAL
};

/// Struct which describes the difficulty, the turn time,.. of a heroes match.
struct DLL_LINKAGE StartInfo : public Serializeable
{
	EStartMode mode;
	ui8 difficulty; //0=easy; 4=impossible

	using TPlayerInfos = std::map<PlayerColor, PlayerSettings>;
	TPlayerInfos playerInfos; //color indexed

	time_t startTime;
	std::string saveDirectory;
	std::string fileURI;
	SimturnsInfo simturnsInfo;
	TurnTimerInfo turnTimerInfo;
	ExtraOptionsInfo extraOptionsInfo;
	std::string mapname; // empty for random map, otherwise name of the map or savegame
	bool createRandomMap() const { return mapGenOptions != nullptr; }
	std::shared_ptr<CMapGenOptions> mapGenOptions;

	std::shared_ptr<CampaignState> campState;

	/// DMB (S751): nobody plays this seat
	bool isSeatInactive(const PlayerColor & seat) const;
	PlayerSettings & getIthPlayersSettings(const PlayerColor & no);
	const PlayerSettings & getIthPlayersSettings(const PlayerColor & no) const;
	PlayerSettings * getPlayersSettings(PlayerConnectionID connectedPlayerId);

	// TODO: Must be client-side
	std::string getCampaignName(const ITranslator * translator) const;

	/// Controls check for handling of garrisons by AI in Restoration of Erathia campaigns to match H3 behavior
	bool restrictedGarrisonsForAI() const;

	EMapDifficulty getDifficulty() const;

	template <typename Handler>
	void serialize(Handler &h)
	{
		h & mode;
		h & difficulty;
		h & playerInfos;
		h & startTime;
		h & fileURI;
		h & simturnsInfo;
		h & turnTimerInfo;
		h & extraOptionsInfo;
		h & mapname;
		h & mapGenOptions;
		h & campState;
		if(h.hasFeature(Handler::Version::GAME_SESSION_DIRECTORY))
			h & saveDirectory;
		else if(!h.saving)
			saveDirectory.clear();
	}

	StartInfo()
		: mode(EStartMode::INVALID)
		, difficulty(1)
		, startTime(std::time(nullptr))
	{

	}
};

struct ClientPlayer
{
	GameConnectionID connection;
	std::string name;

	template <typename Handler> void serialize(Handler &h)
	{
		h & connection;
		h & name;
	}
};

struct DLL_LINKAGE LobbyState
{
	std::shared_ptr<StartInfo> si;
	std::map<PlayerConnectionID, ClientPlayer> playerNames; // id of player <-> player name;
	GameConnectionID hostClientId = GameConnectionID::INVALID;
	// TODO: Campaign-only and we don't really need either of them.
	// Before start both go into CCampaignState that is part of StartInfo
	CampaignScenarioID campaignMap;
	int campaignBonus;
	LobbyState() : si(new StartInfo()), campaignMap(CampaignScenarioID::NONE), campaignBonus(-1) {}

	template <typename Handler> void serialize(Handler &h)
	{
		h & si;
		h & playerNames;
		h & hostClientId;
		h & campaignMap;
		h & campaignBonus;
	}
};

struct DLL_LINKAGE LobbyInfo : public LobbyState
{
	/// Selected map, save or campaign; sent separately from LobbyState in LobbyUpdateMapInfo
	std::shared_ptr<CMapInfo> mi;
	std::string uuid;

	/// DMB (Q1225A, S001): the people who gave up their seat in the lobby to watch. A map needs no seat for them, and another map gives them none. Not sent:
	/// the server marks them when a seat is given up, each client sees it from one lobby state to the next (noteWatching)
	std::set<PlayerConnectionID> watching;

	LobbyInfo() {}

	/// DMB (Q1225A): called with the state the lobby had before: who had a seat on the same map and has none now watches; who has a seat does not
	void noteWatching(const LobbyState & before);
	/// DMB (Q1225A): the people in the lobby a map needs a seat for
	size_t peopleWhoPlay() const;

	void verifyStateBeforeStart(bool ignoreNoHuman = false) const;

	bool isClientHost(GameConnectionID clientId) const;
	bool isPlayerHost(const PlayerColor & color) const;
	std::set<PlayerColor> getAllClientPlayers(GameConnectionID clientId) const;
	std::vector<PlayerConnectionID> getConnectedPlayerIdsForClient(GameConnectionID clientId) const;

	// Helpers for lobby state access
	std::set<PlayerColor> clientHumanColors(GameConnectionID clientId);
	PlayerColor clientFirstColor(GameConnectionID clientId) const;
	bool isClientColor(GameConnectionID clientId, const PlayerColor & color) const;
	PlayerConnectionID clientFirstId(GameConnectionID clientId) const; // Used by chat only!
	PlayerInfo & getPlayerInfo(PlayerColor color);
	TeamID getPlayerTeamId(const PlayerColor & color);
};

class DLL_LINKAGE BattleOnlyModeStartInfo : public Serializeable
{
public:
	TerrainId selectedTerrain;
	FactionID selectedTown;

	std::array<HeroTypeID, 2> selectedHero;
	std::array<std::array<CStackBasicDescriptor, GameConstants::ARMY_SIZE>, 2> selectedArmy;

	std::array<std::array<int, GameConstants::PRIMARY_SKILLS>, 2> primSkillLevel;
	std::array<std::array<std::pair<SecondarySkill, MasteryLevel::Type>, 8>, 2> secSkillLevel;

	std::array<std::map<ArtifactPosition, ArtifactID>, 2> artifacts;
	std::array<std::vector<SpellID>, 2> spells;

	std::array<bool, 2> warMachines;

	std::array<bool, 2> spellBook;

	BattleOnlyModeStartInfo();

	void serializeJson(JsonSerializeFormat & handler);

	template <typename Handler> void serialize(Handler &h)
	{
		h & selectedTerrain;
		h & selectedTown;
		h & selectedHero;
		h & selectedArmy;
		h & primSkillLevel;
		h & secSkillLevel;
		h & artifacts;
		h & warMachines;
		h & spellBook;
		h & spells;
	}
};
