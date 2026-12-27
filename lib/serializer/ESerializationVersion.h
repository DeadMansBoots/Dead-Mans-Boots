/*
 * ESerializationVersion.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

/// This enumeration controls save compatibility support.
/// - 'MINIMAL' represents the oldest supported version counter. A saved game can be loaded if its version is at least 'MINIMAL'.
/// - 'CURRENT' represents the current save version. Saved games are created using the 'CURRENT' version.
///
/// To make a save-breaking change:
/// - change 'MINIMAL' to a value higher than 'CURRENT'
/// - remove all keys in enumeration between 'MINIMAL' and 'CURRENT' as well as all their usage (will be detected by compiler)
/// - change 'CURRENT' to 'CURRENT = MINIMAL'
///
/// To make a non-breaking change:
/// - add new enumeration value before 'CURRENT'
/// - change 'CURRENT' to 'CURRENT = NEW_TEST_KEY'.
///
/// To check for version in serialize() call use form
/// if (h.hasFeature(Handler::Version::NEW_TEST_KEY))
///     h & newKey; // loading/saving save of a new version
/// else
///     newKey = saneDefaultValue; // loading of old save
enum class ESerializationVersion : int32_t
{
	NONE = 0,

	RELEASE_160 = 873,
	MINIMAL = RELEASE_160,

	MAP_HEADER_DISPOSED_HEROES, // map header contains disposed heroes list
	NO_RAW_POINTERS_IN_SERIALIZER, // large rework that removed all non-owning pointers from serializer
	STACK_INSTANCE_EXPERIENCE_FIX, // stack experience is stored as total, not as average
	STACK_INSTANCE_ARMY_FIX, // remove serialization of army that owns stack instance
	STORE_UID_COUNTER_IN_CMAP,  // fix crash caused by conflicting instanceName after loading game
	REWARDABLE_EXTENSIONS, // new functionality for rewardable objects
	FLAGGABLE_BONUS_SYSTEM_NODE, // flaggable objects now contain bonus system node
	RANDOMIZATION_REWORK, // random rolls logic has been moved to server
	CUSTOM_BONUS_ICONS, // support for custom icons in bonuses
	SERVER_STATISTICS, // statistics now only saved on server
	OPPOSITE_SIDE_LIMITER_OWNER, // opposite side limiter no longer stores owner in itself
	UNIVERSITY_CONFIG, // town university is configurable
	CAMPAIGN_BONUSES, // new format for scenario bonuses in campaigns
	BONUS_HIDDEN, // hidden bonus
	MORE_MAP_LAYERS, // more map layers
	CONFIGURABLE_RESOURCES, // configurable resources
	CUSTOM_NAMES, // custom names
	BATTLE_ONLY, // battle only mode
	CAMPAIGN_VIDEO, // second video for prolog/epilog in campaigns
	HOTA_MAP_STACK_COUNT, // support Hota 1.7 stack count feature
	HOTA_MAP_FORMAT_EXTENSIONS, // support multiple Hota 1.7 map format features
	SPELL_RESEARCH_IMPROVEMENTS, // support counting past spell rerolls
	NAME_MAP_LAYERS, // name map layers
	HOTA_MAP_FORMAT_EXTENSIONS_2, // more Hota 1.7 map format features
	TIMER_MOVEMENT_POINTS, // movement points for timer
	DISABLE_TACTICS, // disable tactics
	REWARDABLE_EXTENSIONS_2, // movement points limiter for rewardables
	BONUS_TRIGGER, // bonus that allows triggered effects in combat
	CUSTOM_GARRISON_TITLE, // GarrisonDialog pack now has custom title parameter
	DMB_EXTERNAL_MAP_GENERATOR, // DMB: a random map's options can name a map generator mod that makes it
	DMB_LOAD_PHASES, // DMB: the load screen's progress carries the stage a map generator has reached
	DMB_ARTIFACT_TRANSITION_SLOT, // DMB: an artifact set saves its transition slot, so a picked artifact survives a save
	DMB_CHAT_CHANNELS, // DMB: a chat line carries its channel (all, team, spectators)
	DMB_AI_SEATS, // DMB: a seat carries its own AI (aiAdventure, aiBattle, aiTier) for the lobby's per-seat AI settings; also the unseated host and observers (no field of its own)
	DMB_SEAT_SEES_MAP, // DMB (S332): a seat's handicap carries the host's "Sees map" choice for its AI (Nullkiller's map cheat)
	DMB_SEAT_COLOURS, // DMB (S303, S424): a seat carries the colour it is drawn in (PlayerSettings::shownColor)
	DMB_SEAT_BONUSES, // DMB (S380): a seat's handicap carries its movement, spell point and army percents and a starting artifact
	DMB_SEAT_BONUSES_2, // DMB (S380, S396): the rest of the seat bonuses (number rows by name, a starting spell, skill, buildings and creature stack)
	DMB_SEAT_BONUSES_3, // DMB (S495 items 17, 20): a seat's typed hero name, hero portrait and town name
	DMB_DWELLING_VERSIONS, // DMB (S632): the Extra Option "Dwellings Offer Upgrades" (ExtraOptionsInfo::dwellingsOfferUpgrades)
	DMB_INACTIVE_SEATS, // DMB (S751): a seat that neither a person nor a computer plays (PlayerSettings::inactive)

	RELEASE_170 = HOTA_MAP_STACK_COUNT,
	RELEASE_174 = CUSTOM_GARRISON_TITLE,
	CURRENT = DMB_INACTIVE_SEATS,
};

/// DMB (S757): what a game calls itself when it joins another (LobbyClientConnected::version). Beta 19.12 took over fixes that change what every player's own
/// game reckons, and neither a pack nor a save, so saves keep CURRENT and only the joining number moves: 19.11 and 19.12 refuse each other with the sentence
/// both already have. Add another 1000 when that happens again without a new save format. Done for the version after beta 19.13 (S764M): a new pack, ModFilesOfPlayer
/// Done again for the version after beta 19.14: HeroLevelUp and CommanderLevelUp say whether the level was raised before
constexpr auto DMB_JOINING_VERSION = static_cast<ESerializationVersion>(static_cast<int>(ESerializationVersion::CURRENT) + 3000);

static_assert(ESerializationVersion::MINIMAL <= ESerializationVersion::CURRENT, "Invalid serialization version definition!");
