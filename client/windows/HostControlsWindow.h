/*
 * HostControlsWindow.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "CWindowObject.h"

VCMI_LIB_NAMESPACE_BEGIN
class PlayerColor;
VCMI_LIB_NAMESPACE_END

class CButton;
class CLabel;
class CTextBox;
class CToggleButton;
class FilledTexturePlayerColored;
class LRClickableAreaWText;
class IStatusBar;
class TransparentFilledRectangle;

/// DMB (S009, S011, S612; K, November 5th: "Host controls (to include hotjoin management, player to seat assignments, etc.)"; join permission "changeable
/// anytime"; "assign them to a seat long after they join in the host controls"): the host's page during a game. The switch for new players, every seat
/// with who plays it, a player who dropped and is waited for (S611), and the people who watch, each of whom can be given a seat a computer plays. Nobody but the host can open it.
class HostControlsWindow : public CWindowObject
{
	struct Watcher
	{
		int32_t connection = 0;
		std::string name;
	};

	std::shared_ptr<FilledTexturePlayerColored> background;
	std::shared_ptr<CToggleButton> mayJoin;
	std::shared_ptr<CButton> closeButton;
	std::vector<std::shared_ptr<CLabel>> labels;
	std::vector<std::shared_ptr<TransparentFilledRectangle>> frames;
	std::vector<std::shared_ptr<CButton>> giveButtons;
	std::shared_ptr<CTextBox> watching;
	std::vector<std::shared_ptr<LRClickableAreaWText>> wholeNames; ///< over names that did not fit
	/// what the box beside the pointer says under each hover text
	std::map<std::string, std::string> explained;
	/// the box beside the pointer (widgets/HoverTip.h): the adventure map's status bar lies under this window
	std::shared_ptr<IStatusBar> hoverTip;

	/// people connected to the game with no seat, the host left out
	std::vector<Watcher> watchers() const;
	void giveSeat(const PlayerColor & seat);
	/// the host's answer about a seat that waits for a player who dropped (S611), the one the question's own button gives
	void letComputerPlay(const PlayerColor & seat);
	/// S751: nobody plays the seat from now on, its turns are passed over
	void leaveInactive(const PlayerColor & seat);
	void build();

public:
	HostControlsWindow();
	/// the host, in a running game
	static bool canOpen();
	/// one page at a time
	static void open();
	/// the lobby state changed: somebody came, went, or took a seat
	void refresh();
};
