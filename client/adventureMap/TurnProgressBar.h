/*
 * TurnProgressBar.h, part of VCMI engine (DMB addition)
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../gui/CIntObject.h"

#include "../../lib/Color.h"
#include "../../lib/constants/EntityIdentifiers.h"

#include "TurnProgressMath.h"
#include "../render/EFont.h"

class TurnTimerWidget;

/// DMB (K, October 16th and 17th): a bar at the top left of the adventure map showing how much of a player's turn is done, in the player's colour over the game's
/// own marble texture. Display only: it reads the game state the client already holds and changes no rule, timer or AI. Measured against a snapshot taken when the
/// day starts (the new day resets every player's movement and building at once, whatever the turn order): K, October 23rd 13:0x, "1. Heroes to move 2. Towns
/// that can be built in": hero movement spent, and a structure built in each town that can build one, a town weighted by what is left on its list
/// (TurnProgressMath::percent and townWeight); full when neither applies, and when the player has ended the turn this day. One fill colour at every level, for the
/// acting player and the others alike.
/// Its pos is everything it draws: the frame, the end pieces either side and the player's name above. The map view paints the tiles under pos fresh every frame
/// (AdventureMapInterface::show asks it to), and the bar is drawn over them: the glass darkens the terrain as it is in that frame, and nothing drawn earlier stays.
class IImage;

VCMI_LIB_NAMESPACE_BEGIN
class CGHeroInstance;
class CGTownInstance;
VCMI_LIB_NAMESPACE_END

class TurnProgressBar : public CIntObject
{
	PlayerColor player;
	std::vector<TurnProgressMath::HeroStart> heroes;
	std::vector<TurnProgressMath::TownStart> towns;
	bool snapshotTaken = false;
	/// the day the snapshot was taken on; a different day in the game state takes a new one
	int snapshotDay = -1;
	/// the day the player ended the turn on; the bar is full while it is the snapshot's day
	int endedDay = -2;
	/// the game state counts the player as acting (CGameState::actingPlayers)
	bool acting = false;
	int percent = 0;
	/// the last percent written to the log (BARPERCENT lines: the same player on the same day must read the same on every client)
	int loggedPercent = -1;
	uint32_t sinceUpdate = 0;
	/// the gold frame and what it holds, relative to pos: the end pieces reach past its sides and the name sits above it
	Rect frame;
	/// the percent as drawn: it eases toward `percent`
	double shown = 0;
	uint32_t clockMs = 0;
	/// the name of the tracked player, drawn above the bar
	std::string playerName;
public:
	/// a text drawn white with a black outline, kept as an image until it changes: the outline is the text drawn nine times, laid out glyph by glyph
	struct OutlinedText
	{
		std::string text;
		ColorRGBA colour;
		std::shared_ptr<Canvas> image;
		Point size;
	};
	/// draws `text` centred on `centre`, from the kept image when it is the same text as last time
	static void drawOutlined(Canvas & to, OutlinedText & kept, const std::string & text, const Point & centre, EFonts font, const ColorRGBA & colour);
	/// a seat's turn time as the stock turn timer box writes it (TurnTimerWidget::updateTextLabel, adventure map), and the colour its digits are drawn in (S556, S558)
	static std::string timeFor(PlayerColor seat);
	static ColorRGBA timeColourFor(PlayerColor seat);
private:
	OutlinedText percentText;
	OutlinedText nameText;
	/// S554 (K, November 26th: "A: each player's time at the right end of that player's own bar, the box removed"): a human seat's turn time, right of the
	/// frame's right end piece, in a font about the frame's height, when the game has a turn timer; timeReserve is the room kept for the widest time
	bool showsTime = false;
	OutlinedText timeText;
	int timeReserve = 0;
	/// which trim is drawn (0 the first trim, 1 and 2 the game's own frame pieces); the corner jewels, rails and gold lines come from AdvMap.pcx at run time
	static int trimStyle(const PlayerColor & player);
	void drawStockTrim(Canvas & to, const Rect & outer, int style);
	/// the screen frame's own picture in this player's colour, as the adventure screen's frame wears it (loaded when first drawn)
	std::shared_ptr<IImage> trimArt;

	/// reads the player's heroes and towns as they are now and hands them, with the snapshot, to TurnProgressMath::percent
	int compute() const;
	/// a town's list as it is now: how many structures are left on it, and whether one can be built now
	static TurnProgressMath::TownStart readTownStart(const CGTownInstance * town);
	/// a step to a neighbouring tile is still affordable with the hero's movement left
	static bool canStillMove(const CGHeroInstance * hero);
	/// the name the lobby shows for the player, and pos fitted to it
	void readName();
	/// pos widens to the right for a name wider than the frame and its end pieces, so pos stays all the bar draws
	void fitName();
	/// the snapshot of what the player's heroes and towns have now, taken when the day changes, or at the first look of a game loaded from a save
	void takeSnapshot(int day);
	void tick(uint32_t msPassed) override;
	void showAll(Canvas & to) override;
	void show(Canvas & to) override;
	/// everything the bar draws, at pos
	void drawBar(Canvas & to);
	/// S565: the bar is drawn shrunk by drawScale about drawAnchor (the column's top left) when the list is taller than the map left in view; 1 draws at pos
	Point drawAnchor;
	double drawScale = 1.0;

public:
	/// position is the top left of all the bar draws (its pos)
	TurnProgressBar(const Point & position, PlayerColor player);
	void setDrawTransform(const Point & anchor, double scale);
	/// where the bar is drawn on screen: pos, or pos shrunk about the anchor
	Rect drawnRect() const;

	PlayerColor getPlayer() const;
	/// where the frame sits inside pos
	Point frameOffset() const;

	/// reads the game state now: a new day takes a new snapshot, and whether the player is acting
	void update();
	/// the player ended the turn (the server's PlayerEndsTurn, or this client's own end of turn): the bar shows full until the day changes
	void endTurn();
};

/// DMB (K, November 5th, S015: "there should be a minimize button (I think we should make it the top-left corner ui button, we can make it light up
/// when a player hovers over it, and have it blink when a player clicks it as visual feedback)"): a small framed button at the top left of the turn bars, left of
/// the first bar's frame. A click folds the bars to one line (the button and a square in each listed player's colour) and a second click unfolds them; the choice
/// is kept in settings (adventure.turnBarFolded, per PC). It lights while the pointer is over it and flashes once when clicked.
class TurnBarFoldButton : public CIntObject
{
	std::function<void()> onClick;
	bool hovered = false;
	/// the time left of the flash a click starts, in milliseconds
	int flashMs = 0;
	bool folded = false;

	void hover(bool on) override;
	void clickPressed(const Point & cursorPosition) override;
	void tick(uint32_t msPassed) override;
	void showAll(Canvas & to) override;
	void show(Canvas & to) override;

public:
	static constexpr int SIZE = 14;
	TurnBarFoldButton(std::function<void()> onClick);
	void setFolded(bool value);
};

/// DMB (K, November 14th, S162, Meg's proposal: "in the minimized screen, that you be able to select specific colors to enable their turn progress bars individually.
/// hitting + and - again would reset effectively"; S216 "WHY? BUILD IT"): a square of the folded strip in one player's colour. A click picks the player, and that
/// player's bar shows under the strip while the rest stay folded; a second click on the same square puts the bar away again. Picked squares wear a bright rim.
class TurnBarColourSquare : public CIntObject
{
	PlayerColor player;
	std::function<void(PlayerColor)> onClick;
	bool hovered = false;
	bool picked = false;

	void hover(bool on) override;
	void clickPressed(const Point & cursorPosition) override;
	void showAll(Canvas & to) override;
	void show(Canvas & to) override;

public:
	TurnBarColourSquare(PlayerColor player, std::function<void(PlayerColor)> onClick);
	PlayerColor getPlayer() const;
	void setPicked(bool value);
};

/// DMB (S564, K, November 27th: "Enemy timers should indeed show seperately. ... The system should intelligently figure out what enemies are currently taking their
/// turns, and only display the timers when their turns are being taken. for enemies with timers, or timers for anyone that the player doesn't see bars for that aren't
/// on the same team, all of the timers should be consolidated in a box below the allied turn meters and timers, and that box the enemy timers get put in should have a
/// maximize/minimize function similar to the turn bars, and the ability to turn any player's timer on or off from being displayed, similar to the turn bar
/// configurability"; S566: "Yes, remember the picks."): under the turn bars, a minimize button and a row per listed seat that is taking its turn now (the game's
/// acting players: one at a time in turn order, several at once on simultaneous days): its colour, its name and its time in its colour. Listed: every human seat in the
/// game with a turn timer that has no bar in this player's list, and this player's own seat when it has no bar (one human with no ally). Folded, the button stands with
/// a square per listed seat, and only the picked seats' rows show (while they play). The fold and the picks are kept in settings (adventure.enemyTimersFolded,
/// adventure.enemyTimersPicked) between games. It replaces the stock turn timer box on the adventure map, which keeps ticking unseen for its end-of-turn sounds.
class EnemyTimersBox : public CIntObject
{
	std::shared_ptr<TurnBarFoldButton> foldButton;
	std::vector<std::shared_ptr<TurnBarColourSquare>> squares;
	/// the seats listed, and those whose row shows now
	std::vector<PlayerColor> listed;
	std::vector<PlayerColor> rows;
	bool folded = false;
	std::set<PlayerColor> picked;
	std::map<PlayerColor, TurnProgressBar::OutlinedText> nameTexts;
	std::map<PlayerColor, TurnProgressBar::OutlinedText> timeTexts;
	/// the rows' panel under the button or strip, empty when no row shows
	Rect panel;
	/// a square was clicked: the box is placed again at the next update, so the square is not touched from inside its own click
	bool pendingPlace = true;
	Point lastTopLeft{-1, -1};

	void toggleFold();
	void togglePick(PlayerColor seat);
	void savePicks() const;
	void place(const Point & topLeft);
	void showAll(Canvas & to) override;
	void show(Canvas & to) override;

public:
	EnemyTimersBox();
	/// the listed seats now and the box's top left (under the bars); places it again when either, the acting players, the fold or a pick changed
	void update(const std::vector<PlayerColor> & seats, const Point & topLeft);
	/// everything the box draws, for the map to paint the tiles under it fresh, and its buttons' areas for clicks
	Rect drawnArea() const;
	std::vector<Rect> clickRects() const;
	/// where it was before it moved, shrank or went: the map paints those tiles fresh once
	std::vector<Rect> vacated;
};

/// DMB (K, October 18th: "it should show my allies, their names, their colors, their progress"): the viewing player's bar first, then one for each ally in colour order,
/// AI allies included, stacked downward from the top left of the map, under the turn timer when there is one. Who is listed is read from the game state at every
/// frame: an ally who is eliminated loses the bar, and in hot seat the list follows the player whose screen it is. Shown when more than one human plays or the
/// viewer has an ally. One column always (S563).
class TurnProgressBars : public CIntObject
{
	/// the stock turn timer box when the game has a timer. S554 (K, November 26th: "A: each player's time at the right end of that player's own bar, the box
	/// removed"): each human seat's time is on its bar and the box is not drawn, except while a human seat in the game has no bar showing (an enemy, the bars
	/// folded, one human with no ally): then it is drawn as stock, under the bars (lead, November 26th: a player never loses a time). It ticks either way
	std::shared_ptr<TurnTimerWidget> timer;
	/// S564: the stock box is never drawn now (it ticks for its sounds); the enemy timers box takes its place under the bars (called every tick)
	void placeTimer();
	std::shared_ptr<EnemyTimersBox> enemyBox;
	/// the map view's area
	Rect mapArea;
	/// S565 (K, November 27th: "they should always fit in the game adventure map space, or be reduced in pixel size so they can"): the part of the view the map
	/// covers (the rest shows the marble round the map, up to half the view when it is centred near an edge); the button, squares and bars move by the marble's
	/// width and height to the map's visible corner, and are drawn smaller when the column is still taller than the map left under it
	std::function<Rect()> coveredArea;
	Rect lastCovered;
	/// the scale the bars are drawn at (1 away from the edges)
	double barScale = 1.0;
	/// the stock corner (24, 24) moved by the marble at the view's left and top
	Point stockCorner() const;
	int humans;
	std::vector<std::shared_ptr<TurnProgressBar>> bars;
	/// S015: the minimize button, and whether the bars are folded to the one-line strip of colour squares
	std::shared_ptr<TurnBarFoldButton> foldButton;
	bool folded = false;
	/// the strip's squares when folded: one per listed player, right of the button, in the order the bars stand
	std::vector<std::shared_ptr<TurnBarColourSquare>> squares;
	/// S162: the players whose bars show under the folded strip, picked by a click on their square; cleared by the minimize button ("+" then "-" resets)
	std::set<PlayerColor> picked;
	/// a square was clicked: the bars are placed again at the next tick, so the square is not touched from inside its own click
	bool pendingRefresh = false;
	/// where bars were before they moved or went: the map paints those tiles fresh once
	std::vector<Rect> vacated;

	/// the players listed now: the viewer, then the viewer's allies in colour order, each still in the game
	std::vector<PlayerColor> members() const;
	/// matches the bars to the members, keeping each bar that stays, and places them (force: place them again, after a fold or an unfold)
	void refresh(bool force = false);
	void toggleFold();
	/// S162: a click on a player's square in the folded strip shows that player's bar, or puts it away when it shows
	void togglePick(PlayerColor player);
	void tick(uint32_t msPassed) override;
	void showAll(Canvas & to) override;
	void show(Canvas & to) override;

public:
	TurnProgressBars(std::shared_ptr<TurnTimerWidget> timer, const Rect & mapArea, int humans);
	~TurnProgressBars();
	/// S565: where to read the part of the map view the map covers (AdventureMapInterface: the map view's mapCoveredArea)
	void setCoveredArea(std::function<Rect()> area);

	/// the minimize button's area on screen while it is shown, and the folded strip's squares (S162): a click there is theirs, not the map's (MapViewActions::receiveEvent)
	static std::vector<Rect> clickAreas;
	/// S564: the enemy timers box's minimize button and squares
	static std::vector<Rect> boxClickAreas;
	static bool coversPoint(const Point & point);

	/// the screen areas whose tiles the map paints fresh this frame: every bar, and where a bar was before it moved or went
	std::vector<Rect> takeRepaintAreas();
	/// reads the game state now (the members, and each bar's day and acting): called when a player's turn starts, before that player can act
	void update();
	/// a player ended the turn
	void endTurn(PlayerColor player);
};
