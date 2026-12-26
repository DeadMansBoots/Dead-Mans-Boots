/*
 * ObserverBar.h, part of VCMI engine (DMB addition)
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../gui/CIntObject.h"

class CLabel;
class TransparentFilledRectangle;

/// DMB observer mode (K, October 20th: "in these tests I need the ability to stop time, examine heroes, look in towns, etc."): a bar at the top of the adventure map in a
/// game the client only watches (settings session.spectate: a game with no human player). Pause / Resume holds the whole game: the server in this client holds every player's request
/// and its timers (DmbObserverPause); Step lets one request through. It also writes the PAUSE and STEP flag files in OmniAI's folder, which OmniAI polls
/// (roster\NOTE-OmniAI-Observer-Contract-for-DMB-Dev.md), and follows the PAUSE file, so the watch console's p and Enter pause the game as well. The bar
/// also shows the day. It reads the game state the client already holds and changes no rule. Its pos is everything it draws; the map view paints the tiles under it fresh
/// every frame (AdventureMapInterface::show asks it to), as for the turn progress bar.
class ObserverBar : public CIntObject
{
	std::shared_ptr<TransparentFilledRectangle> background;
	std::shared_ptr<CLabel> pauseLabel;
	std::shared_ptr<CLabel> stepLabel;
	std::shared_ptr<CLabel> dayLabel;
	std::shared_ptr<CLabel> speedLabel;
	std::shared_ptr<CLabel> battlesLabel;
	/// shown under the bar while some of this watcher's Pause, Step and Speed are grey
	std::shared_ptr<TransparentFilledRectangle> hostLineBackground;
	std::shared_ptr<CLabel> hostLine;
	Rect speedArea;
	Rect battlesArea;
	Rect pauseArea;
	Rect stepArea;
	bool paused = false;
	/// the bar of the adventure map owns the PAUSE and STEP flags (it clears them when it is made and when it goes); the bar on a battle window shares them and clears nothing
	bool ownsFlags = true;
	/// only the host's machine runs the AI: the flag files are read on that machine, so only the host's bar writes them (K, October 22nd). S704 (K, December 10th:
	/// "the host can change the speed, but the other can't"): every observer's bar controls the time, through the server, and every bar follows the server's state
	bool isHost = false;
	/// DmbObserverPause::mayPause and maySetSpeed: whether this observer's Pause and Step, and its Speed, work (they are grey and say why when not)
	bool canPause = false;
	bool canSetSpeed = false;
	/// the colors of the three buttons and the line under the bar, after canPause and canSetSpeed
	void showWhoControls();
	/// the bar has asked the server what the shared pause and speed are (tick)
	bool askedForState = false;
	int shownDay = -1;
	uint32_t sinceFlagCheck = 0;
	int stepsWritten = 0;
	/// the speed the label shows, and the host's own setting as last seen (a change in System Options is the host's change of the shared speed)
	int shownSpeed = -1;
	int hostSetting = -1;
	/// the label follows (the server's hold, DmbObserverPause::paused, is set by the server alone, on an ObserverControl)
	void setPaused(bool on);
	/// asks the server (ObserverControl) to pause, resume, step or set the speed; the bar changes when the server's answer comes
	void ask(int pause, int steps, int speed);
	/// the flag files of OmniAI's folder, made to match what the server said (the host only)
	void writeFlags(bool pausedNow, int stepsTotal);

public:
	/// where the bar sits: top centre of `area` (the map view's rectangle)
	explicit ObserverBar(const Rect & area, bool ownsFlags = true);
	~ObserverBar() override;

	/// how fast other players' heroes move on this screen, ms a tile: the speed everyone shares while watching (S704, S720), else the player's own setting.
	/// The shared speed is never written into a watcher's settings
	static double enemyMoveTime();

	/// the lower edge of all it draws on the map, the line under the bar included
	int lowerEdge() const;

	/// the flag files (OmniAI's folder, next to the game's other user data); every flag is removed at the start and the end of a watched game, so one left behind by a crash never freezes the next
	static boost::filesystem::path flagFolder();
	static void clearFlags();

	/// drawn every frame, after the map has repainted the tiles under it (AdventureMapInterface::show): the map is animated, and a bar drawn only when the interface redraws would be painted over
	void show(Canvas & to) override;
	void showAll(Canvas & to) override;
	void clickPressed(const Point & cursorPosition) override;
	void mouseMoved(const Point & cursorPosition, const Point & lastUpdateDistance) override;
	void hover(bool on) override;
	void tick(uint32_t msPassed) override;
};
