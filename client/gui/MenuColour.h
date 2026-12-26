/*
 * MenuColour.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../../lib/CConfigHandler.h"
#include "../../lib/constants/EntityIdentifiers.h"
#include "../../lib/constants/StringConstants.h"

/// DMB (S339, K November 19th: "the color under the gold/the outline should follow whatever background menu color the player is using. this
/// is blue by default ... make sure they are dynamically linked"): the colour of the menus outside a game, from the one setting
/// general.menuColour (blue by default). Every window that drew a fixed blue when no player owns the screen reads this instead, so a
/// change of the setting reaches the frames, the lobby's backgrounds and the seat windows' stock fallback together
inline PlayerColor menuColour()
{
	// S379: the launcher's preview pictures are drawn in a colour of their own, for that run only (MenuPreviewMaker)
	const std::string & preview = settings["session"]["menuColour"].String();
	const std::string & name = preview.empty() ? settings["general"]["menuColour"].String() : preview;
	for(int i = 0; i < PlayerColor::PLAYER_LIMIT_I; ++i)
		if(name == GameConstants::PLAYER_COLOR_NAMES[i])
			return PlayerColor(i);
	return PlayerColor(1);
}

/// DMB (S382, K November 19th: "do all the metal buttons in DMB in this grain style, but remember it needs to handle any color the user wants with the
/// same affects"): the colour of the metal buttons DMB adds, from the one setting general.metalColour (gold, the art as it is, by default); see lib/MetalTint.h. The game's
/// own metal buttons stay gold (S445, K, November 21st: "No, only the buttons DMB adds; the game's own stay gold")
inline const std::string & metalColour()
{
	const std::string & preview = settings["session"]["metalColour"].String();
	return preview.empty() ? settings["general"]["metalColour"].String() : preview;
}
