/*
 * HostControlsButton.h, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#pragma once

#include "../widgets/Buttons.h"
#include "../../lib/constants/EntityIdentifiers.h"

/// DMB (S750, S756): the host's button in the side panel that opens Host Controls. K, December 24th: "i think that you all should generate a different character
/// for every color, and the character a player gets on their host options is the character that wears the color corresponding to their player color, with up to
/// two other player color characters in the background, depending on what other colors are in the game". The picture follows the game by itself: it looks at the
/// seats while the map is in front, so a player who goes, comes back, takes another seat or is beaten needs no call from anywhere
class HostControlsButton : public CButton
{
	bool small;
	PlayerColor seat;
	std::vector<int> shown; // the colors on the button now, the one in front first

	std::vector<int> cast() const;
	/// the button with these characters on it, made the first time it is asked for
	static AnimationPath picture(const std::vector<int> & cast, bool small);

public:
	HostControlsButton(const Point & position, bool small, const std::pair<std::string, std::string> & help);

	/// the seat whose panel this is
	void setSeat(const PlayerColor & player);
	void tick(uint32_t msPassed) override;
};
