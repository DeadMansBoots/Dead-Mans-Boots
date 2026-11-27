/*
 * TurnProgressBar.cpp, part of VCMI engine (DMB addition)
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "TurnProgressBar.h"

#include "../CPlayerInterface.h"
#include "../GameEngine.h"
#include "../gui/WindowHandler.h"
#include "AdventureMapInterface.h"
#include "TurnTimerWidget.h"
#include "../GameInstance.h"
#include "../render/Colors.h"
#include "../render/Graphics.h"
#include "../render/Canvas.h"
#include "../render/IFont.h"
#include "../render/IImage.h"
#include "../render/IRenderHandler.h"
#include "../widgets/TextControls.h"

#include "../../lib/CConfigHandler.h"
#include "../../lib/DmbSeatColours.h"
#include "../../lib/constants/StringConstants.h"
#include "../../lib/CPlayerState.h"
#include "../../lib/StartInfo.h"
#include "../../lib/callback/CCallback.h"
#include "../../lib/entities/building/CBuilding.h"
#include "../../lib/entities/faction/CTown.h"
#include "../../lib/mapObjects/CGHeroInstance.h"
#include "../../lib/mapObjects/CGTownInstance.h"
#include "../../lib/mapping/TerrainTile.h"
#include "../../lib/pathfinder/CPathfinder.h"
#include "../../lib/pathfinder/PathfinderOptions.h"
#include "../../lib/spells/CSpellHandler.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iomanip>

namespace
{
/// the frame's size, and how far the diamond end pieces reach past its left and right sides
const Point FRAME_SIZE(120, 18);
const int END_PIECE = 9;
/// the player's name is centred this far above the frame's top
const int NAME_ABOVE = 8;   // the small font's line is taller than the tiny one's: its bottom stays clear of the frame
/// the name and the percent use the font of the resource bar and the date beside it (FONT_TINY drew a smooth sans face at 150 and 200 percent, K's
/// screen, while the stock text around it is the game's serif: the Reviewer's pre-read, October 22nd)
const EFonts LABEL_FONT = FONT_SMALL;
/// S554 (K: "make sure the font is about the same tallness as the meter itself"): the time's font is the stock timer box's own (FONT_BIG), its digits 14 pixels
/// tall at 800x600 beside the 18 pixel frame; it starts TIME_GAP past the right end piece
const EFonts TIME_FONT = FONT_BIG;
const int TIME_GAP = 3;
}

TurnProgressBar::TurnProgressBar(const Point & position, PlayerColor player)
	: CIntObject(TIME)
	, player(player)
{
	// the name line above the frame: its centre NAME_ABOVE over the frame, half a line and the outline above that
	const int nameHeight = static_cast<int>(ENGINE->renderHandler().loadFont(LABEL_FONT)->getLineHeight());
	const int above = std::max(16, NAME_ABOVE + nameHeight / 2 + 2);
	pos += position;
	frame = Rect(END_PIECE, above, FRAME_SIZE.x, FRAME_SIZE.y);
	pos.w = FRAME_SIZE.x + 2 * END_PIECE;
	pos.h = above + FRAME_SIZE.y;
	recActions &= ~DEACTIVATE;
	// S554: a human seat's time, when the game has a turn timer (the stock box is made on the same test, AdventureMapInterface); computers have none, as in stock
	if(GAME->interface() && GAME->interface()->cb)
	{
		const auto * startInfo = GAME->interface()->cb->getStartInfo();
		const auto seat = startInfo->playerInfos.find(player);
		showsTime = startInfo->turnTimerInfo.turnTimer != 0 && seat != startInfo->playerInfos.end() && seat->second.isControlledByHuman();
		if(showsTime)
		{
			const bool twoParts = !startInfo->turnTimerInfo.accumulatingTurnTimer && startInfo->turnTimerInfo.baseTimer != 0;
			timeReserve = static_cast<int>(ENGINE->renderHandler().loadFont(TIME_FONT)->getStringWidth(twoParts ? "88:88+88:88" : "88:88")) + 2;
			// the time's line (with its outline) is taller than the frame and centred on it: pos reaches below the frame by the overhang, so the map paints the
			// tiles under all of it fresh each frame
			const int timeHeight = static_cast<int>(ENGINE->renderHandler().loadFont(TIME_FONT)->getLineHeight()) + 2;
			pos.h += std::max(0, (timeHeight + 1) / 2 - FRAME_SIZE.y / 2);
		}
	}
	readName();
}

ColorRGBA TurnProgressBar::timeColourFor(PlayerColor seat)
{
	ColorRGBA colour = seat.isValidPlayer() && seat.getNum() < 8 ? graphics->playerColors[seat.getNum()] : Colors::WHITE;
	// S558 (K, November 27th: "i think teal needs to match its in-game color better...it looks grey to me"): the table's teal (9,156,165) has the hue of the
	// game's teal (the flags, the bar's frame and gems: PLAYERS.PAL, about 184 degrees) but less light than the other seven digits, so it reads dull on the dark
	// ground; the same hue brighter. The other seven are within 8 degrees of their flags' hue and stay as the table has them
	if(seat.isValidPlayer() && DmbSeatColours::shown(seat).getNum() == 6)
		colour = ColorRGBA(0, 190, 200, 255);
	return colour;
}

std::string TurnProgressBar::timeFor(PlayerColor player)
{
	const auto toText = [](int timeMs)
	{
		const int seconds = std::max(0, timeMs) / 1000;
		std::ostringstream text;
		text << seconds / 60 << ":" << std::setw(2) << std::setfill('0') << seconds % 60;
		return text.str();
	};
	const auto & settingsNow = GAME->interface()->cb->getStartInfo()->turnTimerInfo;
	const auto & timer = GAME->interface()->cb->getPlayerTurnTime(player);
	if(!settingsNow.accumulatingTurnTimer && settingsNow.baseTimer != 0)
		return toText(timer.baseTimer) + "+" + toText(timer.turnTimer);
	return toText(timer.baseTimer + timer.turnTimer);
}

PlayerColor TurnProgressBar::getPlayer() const
{
	return player;
}

Point TurnProgressBar::frameOffset() const
{
	return frame.topLeft();
}

void TurnProgressBar::readName()
{
	// the name the lobby shows for this player; the colour's name when the lobby has none
	playerName = player.toString();
	if(GAME->interface() && GAME->interface()->cb)
	{
		const auto & infos = GAME->interface()->cb->getStartInfo()->playerInfos;
		const auto found = infos.find(player);
		if(found != infos.end() && !found->second.name.empty())
			playerName = found->second.name;
	}
	fitName();
}

void TurnProgressBar::fitName()
{
	// the name is centred over the frame; a wider one starts at pos's left edge and pos reaches as far right as it does, with its outline
	const int nameWidth = playerName.empty() ? 0 : static_cast<int>(ENGINE->renderHandler().loadFont(LABEL_FONT)->getStringWidth(playerName)) + 2;
	const int frameReach = frame.x + frame.w + END_PIECE;
	const int nameReach = std::max(frame.x + frame.w / 2 + nameWidth / 2, nameWidth) + 1;
	// S554: the time right of the right end piece
	const int timeReach = showsTime ? frameReach + TIME_GAP + timeReserve : 0;
	// pos never narrows: the map paints fresh only the tiles under pos, so a longer name drawn before (a teammate's) would stay on the map
	// past a narrower pos until those tiles changed
	pos.w = std::max({pos.w, frameReach, nameReach, timeReach});
}

TurnProgressMath::TownStart TurnProgressBar::readTownStart(const CGTownInstance * town)
{
	const auto & cb = GAME->interface()->cb;
	TurnProgressMath::TownStart start;
	start.id = town->id.getNum();
	for(const auto & building : town->getTown()->buildings)
	{
		if(building.second->mode != CBuilding::BUILD_NORMAL || town->hasBuilt(building.first))
			continue;
		const EBuildingState buildState = cb->canBuildStructure(town, building.first);
		// still on the town's list: allowed now, or waiting for gold, a prerequisite or the next day; not forbidden there, not impossible on its ground
		if(buildState == EBuildingState::ALLOWED || buildState == EBuildingState::NO_RESOURCES || buildState == EBuildingState::CANT_BUILD_TODAY
			|| buildState == EBuildingState::PREREQUIRES || buildState == EBuildingState::MISSING_BASE || buildState == EBuildingState::ADD_MAGES_GUILD)
			start.remaining++;
		if(town->built == 0 && buildState == EBuildingState::ALLOWED)
			start.canBuild = true;
	}
	// a town that built today could build today: seen after the building, it reads the same as seen before it, on every client (Reviewer Pass 19)
	if(town->built > 0)
		start.canBuild = true;
	return start;
}

void TurnProgressBar::takeSnapshot(int day)
{
	heroes.clear();
	towns.clear();
	snapshotTaken = false;
	snapshotDay = day;
	percent = 0;
	shown = 0;

	const auto & cb = GAME->interface()->cb;
	// this client's game state holds every player's heroes and towns (stock sends every pack to every client); the callback hands out the state of a player who is not this
	// client's enemy, so it is the player's own and an ally's (CGameInfoCallback::hasAccess)
	const PlayerState * state = cb->getPlayerState(player, false);
	if(!state)
	{
		// the list holds only players the callback grants (TurnProgressBars::members), so this is a fault: said in the log, and the bar stays empty until the next day
		logGlobal->error("Turn bar: no game state for player %s on day %d; the bar stays empty this day", player.toString(), day);
		return;
	}

	for(const CGHeroInstance * hero : state->getHeroes())
	{
		TurnProgressMath::HeroStart start;
		start.id = hero->id.getNum();
		start.movement = hero->movementPointsRemaining();
		heroes.push_back(start);
	}

	for(const CGTownInstance * town : state->getTowns())
	{
		towns.push_back(readTownStart(town));
	}
	snapshotTaken = true;
}

void TurnProgressBar::update()
{
	if(!GAME->interface() || !GAME->interface()->cb)
		return;
	const auto & cb = GAME->interface()->cb;
	// the new day has reset every player's movement, mana and building in the game state (NewTurn), before any player acts on it: one snapshot a day serves
	// simultaneous, sequential and hot-seat turns alike. A game loaded from a save has no snapshot yet: it is taken now, and the bar reads what is done since
	const int day = cb->getDate(Date::DAY);
	if(day != snapshotDay)
		takeSnapshot(day);
	else if(snapshotTaken)
	{
		// a hero hired or freed during the turn joins the bar with the movement it has when first seen
		if(const PlayerState * state = cb->getPlayerState(player, false))
		{
			for(const CGHeroInstance * hero : state->getHeroes())
				if(std::none_of(heroes.begin(), heroes.end(), [hero](const TurnProgressMath::HeroStart & start) { return start.id == hero->id.getNum(); }))
					heroes.push_back({hero->id.getNum(), hero->movementPointsRemaining()});
			// a town taken during the turn joins with what it can build when first seen; a town that could not build at dawn (no gold yet) joins when it can
			for(const CGTownInstance * town : state->getTowns())
			{
				const auto known = std::find_if(towns.begin(), towns.end(), [town](const TurnProgressMath::TownStart & start) { return start.id == town->id.getNum(); });
				if(known == towns.end())
					towns.push_back(readTownStart(town));
				else if(!known->canBuild && readTownStart(town).canBuild)
					known->canBuild = true;
			}
		}
	}
	acting = cb->isPlayerMakingTurn(player);
}

void TurnProgressBar::endTurn()
{
	if(!GAME->interface() || !GAME->interface()->cb)
		return;
	endedDay = GAME->interface()->cb->getDate(Date::DAY);
	// through compute(), which reads 100 for an ended turn and keeps a test's fixed fill (DMB_BAR_FORCE): setting 100 here could draw a held bar full
	// until the next quarter-second update (the likely cause of the full tan and purple bars in the October 24th pictures)
	if(endedDay == snapshotDay)
		percent = compute();
}

int TurnProgressBar::compute() const
{
	// DMB_BAR_FORCE="red=0,blue=30,tan=67": test only, the named players' bars held at those fills (the pictures at fixed fills)
	static const std::map<std::string, int> forced = []()
	{
		std::map<std::string, int> out;
		const char * text = std::getenv("DMB_BAR_FORCE");
		if(!text)
			return out;
		std::vector<std::string> pairs;
		boost::split(pairs, std::string(text), boost::is_any_of(","));
		for(const auto & pair : pairs)
		{
			const auto at = pair.find('=');
			if(at != std::string::npos)
				out[pair.substr(0, at)] = std::clamp(std::atoi(pair.substr(at + 1).c_str()), 0, 100);
		}
		logGlobal->warn("Turn bar: DMB_BAR_FORCE holds %d bars at fixed fills (a test setting)", static_cast<int>(out.size()));
		return out;
	}();
	if(forced.count(player.toString()))
		return forced.at(player.toString());
	if(endedDay == snapshotDay)
		return 100;
	if(!snapshotTaken || !GAME->interface() || !GAME->interface()->cb)
		return 0;
	const auto & cb = GAME->interface()->cb;
	const PlayerState * state = cb->getPlayerState(player, false);
	if(!state)
		return 0;
	// what is still possible is read from the game state every client has, so the same player reads the same on every client
	std::vector<TurnProgressMath::HeroNow> heroesNow;
	for(const CGHeroInstance * hero : state->getHeroes())
	{
		TurnProgressMath::HeroNow now;
		now.id = hero->id.getNum();
		now.movement = hero->movementPointsRemaining();
		now.canMove = canStillMove(hero);
		heroesNow.push_back(now);
	}
	std::vector<TurnProgressMath::TownNow> townsNow;
	for(const CGTownInstance * town : state->getTowns())
	{
		TurnProgressMath::TownNow now;
		now.id = town->id.getNum();
		now.built = town->built;
		now.canBuild = false;
		if(town->built == 0)
		{
			for(const auto & building : town->getTown()->buildings)
			{
				if(cb->canBuildStructure(town, building.first) == EBuildingState::ALLOWED)
				{
					now.canBuild = true;
					break;
				}
			}
		}
		townsNow.push_back(now);
	}
	return TurnProgressMath::percent(heroes, towns, heroesNow, townsNow);
}

bool TurnProgressBar::canStillMove(const CGHeroInstance * hero)
{
	// a step to one of the eight neighbouring tiles that the movement left pays for, by the pathfinder's own cost rule (the diagonal exception included),
	// onto a tile the hero can enter: clear from where it stands, or holding something it can visit (a walled-in hero counts as spent, the Reviewer's read)
	const int left = hero->movementPointsRemaining();
	if(left <= 0 || !GAME->interface() || !GAME->interface()->cb)
		return false;
	const auto & cb = GAME->interface()->cb;
	const int3 at = hero->visitablePos();
	const TerrainTile * from = cb->getTile(at, false);
	if(!from)
		return true;
	PathfinderOptions options(*cb);
	CPathfinderHelper helper(*cb, hero, options);
	for(int dx = -1; dx <= 1; ++dx)
	{
		for(int dy = -1; dy <= 1; ++dy)
		{
			if(dx == 0 && dy == 0)
				continue;
			const int3 to(at.x + dx, at.y + dy, at.z);
			const TerrainTile * tile = cb->isInTheMap(to) ? cb->getTile(to, false) : nullptr;
			if(tile && (tile->isClear(from) || tile->visitable()) && helper.getMovementCost(at, to, from, tile, left, false) <= left)
				return true;
		}
	}
	return false;
}

void TurnProgressBar::tick(uint32_t msPassed)
{
	clockMs += msPassed;
	sinceUpdate += msPassed;
	// the drawn percent eases toward the real one: the liquid rises instead of jumping, and settles exactly on it once within half a percent
	shown += (percent - shown) * std::min(1.0, msPassed / 180.0);
	if(std::abs(percent - shown) < 0.5)
		shown = percent;
	// the day and whether the player acts, at every frame; the percent four times a second
	update();
	if(sinceUpdate < 250)
		return;
	sinceUpdate = 0;
	percent = compute();
	if(percent != loggedPercent)
	{
		loggedPercent = percent;
		logGlobal->info("BARPERCENT player=%s name=%s day=%d percent=%d", player.toString(), playerName, GAME->interface()->cb->getDate(Date::DAY), percent);
	}
}

void TurnProgressBar::drawOutlined(Canvas & to, OutlinedText & kept, const std::string & text, const Point & centre, EFonts fontId, const ColorRGBA & colour)
{
	if(!kept.image || kept.text != text || !(kept.colour == colour))
	{
		const auto & font = ENGINE->renderHandler().loadFont(fontId);
		kept.text = text;
		kept.colour = colour;
		kept.size = Point(static_cast<int>(font->getStringWidth(text)) + 2, static_cast<int>(font->getLineHeight()) + 2);
		kept.image = std::make_shared<Canvas>(kept.size, CanvasScalingPolicy::AUTO);
		for(int dx = -1; dx <= 1; ++dx)
			for(int dy = -1; dy <= 1; ++dy)
				if(dx != 0 || dy != 0)
					kept.image->drawText(Point(1 + dx, 1 + dy), fontId, Colors::BLACK, ETextAlignment::TOPLEFT, text);
		kept.image->drawText(Point(1, 1), fontId, colour, ETextAlignment::TOPLEFT, text);
		kept.image->applyTransparency(true);
	}
	to.draw(*kept.image, centre - kept.size / 2);
}

int TurnProgressBar::trimStyle(const PlayerColor & player)
{
	// the trim candidates (October 22nd, K: the bar's trim must match the game's own ornate frame): 0 the first trim, 1 the stock red and gold band, 2 the stock gold band;
	// chosen by DMB_BAR_TRIM while the candidates are compared
	static const char * value = std::getenv("DMB_BAR_TRIM");
	if(value && std::string(value) == "mix")
		return player.getNum() % 3;   // the candidates side by side, one per player
	return value ? std::atoi(value) : 1;
}

void TurnProgressBar::drawStockTrim(Canvas & to, const Rect & outer, int style)
{
	// the game's own frame art: AdvMap.pcx is the adventure screen's frame, and the places below are the parts of it that never hold anything else (the top rail, the
	// corner jewel); it is recoloured to this bar's player, as the screen's frame is recoloured to the player whose turn it is
	if(!trimArt)
	{
		trimArt = ENGINE->renderHandler().loadImage(ImagePath::builtin("ADVMAP"), EImageBlitMode::OPAQUE);
		if(trimArt && player.isValidPlayer())
			trimArt->playerColored(player);
	}
	const auto & art = trimArt;
	if(!art)
		return;
	// the top rail of the screen frame, rows 1 to 6 at x 300 and on: a pale gold line, its shade, two rows of red enamel, a light and a mid gold line. A rail is
	// the rows in order, the bottom one in the opposite order, so the light falls from the top as it does on the screen frame
	static const int bandRows[4] = {3, 4, 5, 6};    // style 1: enamel and gold, four rows
	static const int goldRows[4] = {1, 2, 5, 6};    // style 2: gold only (highlight, shade, light, mid)
	const int * rows = style == 1 ? bandRows : goldRows;
	const int srcX = 300;
	// the gems' size: the screen frame's corner jewel, cut as a disc of this radius and centred a pixel outside each side
	const int radius = 7;   // the jewel stays inside the frame's 18 pixels (at 8 its ring stood out by a pixel above and below)
	// the ends (K, October 22nd 17:5x: "the corners of the progress bars look like they need some fill on the corners"): the rails run on to the gems' outer edge
	// and the sides close the frame there, so each gem is set in the frame's metal and the corners above and below it show the rails and the side instead of the
	// terrain under the bar
	const int reach = radius + 1;
	const Rect closed(outer.x - reach, outer.y, outer.w + 2 * reach, outer.h);
	for(int i = 0; i < 4; ++i)
	{
		to.draw(art, Point(closed.x, closed.y + i), Rect(srcX, rows[i], closed.w, 1));
		to.draw(art, Point(closed.x, closed.y + closed.h - 1 - i), Rect(srcX, rows[i], closed.w, 1));
	}
	// the sides: the screen frame's left rail, seven columns wide; its first four columns (shade, gold, light gold, enamel) go left, mirrored on the right
	static const int sideCols[4] = {1, 2, 3, 4};
	for(int i = 0; i < 4; ++i)
	{
		to.draw(art, Point(closed.x + i, closed.y + 4), Rect(sideCols[i], 200, 1, closed.h - 8));
		to.draw(art, Point(closed.x + closed.w - 1 - i, closed.y + 4), Rect(sideCols[i], 200, 1, closed.h - 8));
	}
	// the gems: the screen frame's corner jewel, a round red stone in a silver and gold ring, cut as a disc and set over each end, centred a pixel outside the
	// frame's side on both ends (the right one stood a pixel further out than the left)
	const Point jewel(15, 14);    // the centre of the stone in AdvMap.pcx
	for(const bool right : {false, true})
	{
		const int cx = right ? outer.x + outer.w : outer.x - 1;
		const int cy = outer.y + outer.h / 2;
		for(int dy = -radius; dy <= radius; ++dy)
		{
			const int half = static_cast<int>(std::lround(std::sqrt(static_cast<double>(radius * radius - dy * dy) + 0.25)));
			to.draw(art, Point(cx - half, cy + dy), Rect(jewel.x - half, jewel.y + dy, 2 * half + 1, 1));
		}
	}
}

void TurnProgressBar::showAll(Canvas & to)
{
	show(to);
}

void TurnProgressBar::setDrawTransform(const Point & anchor, double scale)
{
	drawAnchor = anchor;
	drawScale = scale;
}

Rect TurnProgressBar::drawnRect() const
{
	if(drawScale >= 0.999)
		return pos;
	const auto scaled = [this](int v){ return static_cast<int>(std::lround(v * drawScale)); };
	return Rect(drawAnchor.x + scaled(pos.x - drawAnchor.x), drawAnchor.y + scaled(pos.y - drawAnchor.y), std::max(1, scaled(pos.w)), std::max(1, scaled(pos.h)));
}

void TurnProgressBar::show(Canvas & to)
{
	if(drawScale >= 0.999)
	{
		drawBar(to);
		return;
	}
	// S565: drawn smaller where the list is taller than the map left in view. The bar is drawn at its full size over the terrain under its smaller place,
	// enlarged, so its glass still darkens the map that is there, and the whole is drawn back at the smaller size
	const Rect target = drawnRect();
	Canvas under(target.dimensions(), CanvasScalingPolicy::AUTO);
	under.draw(Canvas(to, target), Point(0, 0));
	Canvas full(pos.dimensions(), CanvasScalingPolicy::AUTO);
	full.drawScaled(under, Point(0, 0), pos.dimensions());
	const Point place = pos.topLeft();
	pos.x = 0;
	pos.y = 0;
	drawBar(full);
	pos.x = place.x;
	pos.y = place.y;
	to.drawScaled(full, target.topLeft(), target.dimensions());
}

void TurnProgressBar::drawBar(Canvas & to)
{
	ColorRGBA base(150, 150, 150, 255);
	if(player.getNum() >= 0 && player.getNum() < 8)
		base = graphics->playerColors[player.getNum()];
	// DMB_BAR_COLOR="blue=196.145.104,green=170.131.99": test only, a player's fill colour (the pictures that put candidate colours side by side)
	static const std::map<std::string, ColorRGBA> testColors = []()
	{
		std::map<std::string, ColorRGBA> out;
		const char * text = std::getenv("DMB_BAR_COLOR");
		if(!text)
			return out;
		std::vector<std::string> pairs;
		boost::split(pairs, std::string(text), boost::is_any_of(","));
		for(const auto & pair : pairs)
		{
			const auto at = pair.find('=');
			std::vector<std::string> rgb;
			if(at != std::string::npos)
				boost::split(rgb, pair.substr(at + 1), boost::is_any_of("."));
			if(rgb.size() == 3)
				out[pair.substr(0, at)] = ColorRGBA(std::clamp(std::atoi(rgb[0].c_str()), 0, 255), std::clamp(std::atoi(rgb[1].c_str()), 0, 255), std::clamp(std::atoi(rgb[2].c_str()), 0, 255), 255);
		}
		logGlobal->warn("Turn bar: DMB_BAR_COLOR sets %d fill colours (a test setting)", static_cast<int>(out.size()));
		return out;
	}();
	if(testColors.count(player.toString()))
		base = testColors.at(player.toString());
	const auto shade = [](const ColorRGBA & c, double factor, uint8_t alpha)
	{
		return ColorRGBA(static_cast<uint8_t>(std::clamp(c.r * factor, 0.0, 255.0)), static_cast<uint8_t>(std::clamp(c.g * factor, 0.0, 255.0)), static_cast<uint8_t>(std::clamp(c.b * factor, 0.0, 255.0)), alpha);
	};

	const Rect outer = frame + pos.topLeft();
	const int style = trimStyle(player);
	const int rim = style == 0 ? 3 : 4;
	const Rect inner(outer.x + rim, outer.y + rim, outer.w - 2 * rim, outer.h - 2 * rim);

	// the map has painted the terrain under pos fresh in this frame (AdventureMapInterface::show): the glass darkens it 30 percent, so 70 percent of the terrain shows
	to.drawColorBlended(inner, ColorRGBA(0, 0, 0, 77));

	const double t = clockMs / 1000.0;
	// the liquid is one colour at every fill and whoever is acting: the dim for a player who waits or has ended the turn made every full bar dark (K, October
	// 23rd 15:2x: "oh the bar gets darker the fuller it gets. yeah we need to do away with that")
	const double dim = 1.0;
	{
		// at 100 the liquid is whole: no ripple and no glass showing at the end (the eased fill used to stop short of the end; K, October 23rd 13:2x: "it
		// shouldn't be visible at all (that is to say, no see-through gaps) when the bar is at 100%")
		const bool full = percent >= 100 && shown >= 99.0;
		const int width = full ? inner.w : std::clamp(static_cast<int>(std::lround(inner.w * shown / 100.0)), 0, inner.w);
		if(width > 0)
		{
			// the liquid: lighter at the top, darker at the bottom. Its leading edge is Gen 3 of the edge's history (K, October 24th, picking it from the GIFs of
			// 42f0ba701: "looks the cleanest"): it slants from the top down to the right across the whole height of the bar, a ripple running down it (his October
			// 23rd words: "the wavy part goes horizontally from the top down and to the right"). Beyond the edge is the plain glass of the empty trough (K, October
			// 23rd 18:5x: "get rid of the player-colorish transparency layer over or behind the bar where the waviness is")
			const int slant = full ? 0 : std::min(width, std::max(4, inner.h / 2));
			// brightening mixes toward white, so a colour keeps its hue: multiplied and clamped per channel, tan's highlight turned yellow-green beside the gold
			// rails, orange's yellow and pink's magenta (the Reviewer's REVIEW-tan-bar-1023.md); the darker rows keep the multiply
			const auto lighten = [dim](const ColorRGBA & c, double k)
			{
				const auto mix = [k, dim](uint8_t v) { return static_cast<uint8_t>(std::clamp((v + (255 - v) * k) * dim, 0.0, 255.0)); };
				return ColorRGBA(mix(c.r), mix(c.g), mix(c.b), 255);
			};
			const ColorRGBA highlight = lighten(base, 0.45);
			// every bar ripples on its own: a phase a golden angle apart and a speed of its own per player, so no two bars bob in step (K, October 24th 08:0x:
			// "the waviness of the fluid on the different players' bars must not sync up")
			static constexpr std::array<double, 8> speeds = {1.00, 0.86, 1.13, 0.93, 1.07, 0.81, 1.19, 0.97};
			const int seed = player.isValidPlayer() ? player.getNum() % 8 : 0;
			const double phase = seed * 2.39996;
			for(int row = 0; row < inner.h; ++row)
			{
				const double depth = static_cast<double>(row) / std::max(1, inner.h - 1);
				const double brightness = 1.30 - 0.85 * depth;
				const ColorRGBA tone = brightness > 1.0 ? lighten(base, (brightness - 1.0) / 0.30 * 0.20) : shade(base, brightness * dim, 255);
				int reach = width;
				if(!full)
				{
					const double wave = 1.3 * std::sin(t * 4.0 * speeds[seed] + phase - row * 0.8);
					reach = width - slant / 2 + static_cast<int>(std::lround(slant * depth + wave));
				}
				reach = std::clamp(reach, 0, inner.w);
				to.drawColor(Rect(inner.x, inner.y + row, reach, 1), tone);
				if(row == 1 && reach > 2)
					to.drawColor(Rect(inner.x, inner.y + 1, reach - 2, 1), highlight); // the soft highlight under the surface
			}
		}
	}

	if(style == 0)
	{
		// the trim: a gold frame in three lines (dark, gold, deep bronze) with a light edge on the top and left, a row of pearls along the top and bottom, flourishes at the corners and
		// diamond end pieces
		const ColorRGBA dark(45, 28, 8, 255), gold(214, 170, 70, 255), light(250, 222, 140, 255), deep(120, 82, 22, 255), pearl(255, 240, 190, 255);
		to.drawBorder(outer, dark, 1);
		to.drawBorder(Rect(outer.x + 1, outer.y + 1, outer.w - 2, outer.h - 2), gold, 1);
		to.drawBorder(Rect(outer.x + 2, outer.y + 2, outer.w - 4, outer.h - 4), deep, 1);
		to.drawLine(Point(outer.x + 2, outer.y + 1), Point(outer.x + outer.w - 3, outer.y + 1), light, light);
		to.drawLine(Point(outer.x + 1, outer.y + 2), Point(outer.x + 1, outer.y + outer.h - 3), light, light);
		for(int x = outer.x + 8; x < outer.x + outer.w - 8; x += 5)
		{
			to.drawColor(Rect(x, outer.y + 1, 1, 1), pearl); // pearls on the gold line, top and bottom
			to.drawColor(Rect(x, outer.y + outer.h - 2, 1, 1), pearl);
			to.drawColor(Rect(x + 2, outer.y + 1, 1, 1), dark); // a dark bead between each pair
			to.drawColor(Rect(x + 2, outer.y + outer.h - 2, 1, 1), dark);
		}
		for(const bool right : {false, true})
		{
			for(const bool bottom : {false, true})
			{
				// a corner flourish: a bronze plate with a gold border, a bright diagonal stroke and a pearl
				const int cx = right ? outer.x + outer.w - 6 : outer.x;
				const int cy = bottom ? outer.y + outer.h - 6 : outer.y;
				to.drawColor(Rect(cx, cy, 6, 6), deep);
				to.drawBorder(Rect(cx, cy, 6, 6), dark, 1);
				to.drawBorder(Rect(cx + 1, cy + 1, 4, 4), gold, 1);
				to.drawLine(Point(cx + (right ? 4 : 1), cy + (bottom ? 4 : 1)), Point(cx + (right ? 1 : 4), cy + (bottom ? 1 : 4)), light, light);
				to.drawPoint(Point(cx + 2 + (right ? 1 : 0), cy + 2 + (bottom ? 1 : 0)), pearl);
			}
		}
		for(const bool right : {false, true})
		{
			// a diamond end piece in the middle of each end: bronze outline, gold body, a pearl in the middle and short bars either side
			const int mx = right ? outer.x + outer.w + 3 : outer.x - 4;
			const int my = outer.y + outer.h / 2;
			for(int d = 0; d <= 5; ++d)
			{
				const int half = 5 - d;
				to.drawLine(Point(mx - half, my - d), Point(mx + half, my - d), d == 5 ? dark : gold, d == 5 ? dark : gold);
				to.drawLine(Point(mx - half, my + d), Point(mx + half, my + d), d == 5 ? dark : gold, d == 5 ? dark : gold);
			}
			to.drawBorder(Rect(mx - 2, my - 2, 5, 5), deep, 1);
			to.drawColor(Rect(mx - 1, my - 1, 3, 3), light);
			to.drawPoint(Point(mx, my), pearl);
			const int inward = right ? -6 : 6;
			to.drawColor(Rect(mx + (right ? -7 : 5), my - 1, 3, 3), gold); // a bar joining the diamond to the frame
			(void)inward;
		}

	}
	else
		drawStockTrim(to, outer, style);

	{
		// the percent and the player's name, white with a solid black outline so they read over any terrain
		drawOutlined(to, percentText, std::to_string(static_cast<int>(std::lround(shown))) + "%", Point(outer.x + outer.w / 2, outer.y + outer.h / 2), LABEL_FONT, Colors::WHITE);
		if(!playerName.empty())
		{
			// centred over the frame, or from pos's left edge when wider (fitName)
			const int nameWidth = static_cast<int>(ENGINE->renderHandler().loadFont(LABEL_FONT)->getStringWidth(playerName)) + 2;
			drawOutlined(to, nameText, playerName, Point(std::max(outer.x + outer.w / 2, pos.x + 1 + nameWidth / 2), outer.y - NAME_ABOVE), LABEL_FONT, Colors::WHITE);
		}
		// S554: the seat's turn time, its left edge TIME_GAP past the right end piece, centred on the frame's height. S556 (K, November 27th: "The top picture
		// looks correct, only we want the time remaining text in each player's color"): in the seat's own colour, the one the stock timer box gives it
		// (TurnTimerWidget, graphics->playerColors), with the same black outline as the bar's other text
		if(showsTime && GAME->interface() && GAME->interface()->cb)
		{
			const std::string time = timeFor(player);
			const int width = static_cast<int>(ENGINE->renderHandler().loadFont(TIME_FONT)->getStringWidth(time)) + 2;
			const ColorRGBA timeColour = timeColourFor(player);
			drawOutlined(to, timeText, time, Point(outer.x + outer.w + END_PIECE + TIME_GAP + width / 2, outer.y + outer.h / 2), TIME_FONT, timeColour);
		}
	}
}

TurnBarFoldButton::TurnBarFoldButton(std::function<void()> onClick)
	: CIntObject(LCLICK | HOVER | TIME)
	, onClick(onClick)
{
	pos.w = SIZE;
	pos.h = SIZE;
	recActions &= ~DEACTIVATE;
}

void TurnBarFoldButton::setFolded(bool value)
{
	folded = value;
}

void TurnBarFoldButton::hover(bool on)
{
	if(on != hovered)
		logGlobal->info("Turn bars: minimize button %s (S015)", on ? "lit, the pointer is over it" : "unlit, the pointer left it");
	hovered = on;
}

void TurnBarFoldButton::clickPressed(const Point &)
{
	// one flash as the click's feedback (K's "blink"), then the fold or unfold. DMB_FOLD_FLASH_MS: test only, a longer flash so a picture can catch it
	static const int flashLength = []()
	{
		const char * text = std::getenv("DMB_FOLD_FLASH_MS");
		if(text)
			logGlobal->warn("Turn bars: DMB_FOLD_FLASH_MS holds the minimize button's flash for %s ms (a test setting)", text);
		return text ? std::clamp(std::atoi(text), 0, 10000) : 180;
	}();
	flashMs = flashLength;
	logGlobal->info("Turn bars: minimize button clicked, flashing for %d ms (S015)", flashMs);
	if(onClick)
		onClick();
}

void TurnBarFoldButton::tick(uint32_t msPassed)
{
	flashMs = std::max(0, flashMs - static_cast<int>(msPassed));
}

void TurnBarFoldButton::showAll(Canvas & to)
{
	show(to);
}

void TurnBarFoldButton::show(Canvas & to)
{
	// a small box in the bars' own metal: dark outline, gold rim, a plum face; lit (brighter rim and face) while the pointer is over it, white-gold for the flash
	const ColorRGBA dark(45, 28, 8, 255);
	const ColorRGBA gold = flashMs > 0 ? ColorRGBA(255, 246, 200, 255) : hovered ? ColorRGBA(255, 226, 130, 255) : ColorRGBA(214, 170, 70, 255);
	const ColorRGBA face = flashMs > 0 ? ColorRGBA(250, 232, 160, 255) : hovered ? ColorRGBA(96, 40, 104, 255) : ColorRGBA(44, 10, 48, 255);
	const ColorRGBA mark = flashMs > 0 ? dark : hovered ? ColorRGBA(255, 246, 200, 255) : gold;
	to.drawColor(pos, face);
	to.drawBorder(pos, dark, 1);
	to.drawBorder(Rect(pos.x + 1, pos.y + 1, pos.w - 2, pos.h - 2), gold, 1);
	// the mark: a bar for fold, a cross for unfold. S164 (K, November 12th: "the plus and minus symbol for the turn progress bars are not symmetrical"): each stroke is
	// 2 px thick and 6 px long, even sizes on the even box, so both lie on the box's middle lines, 2 px clear of the gold rim on every side, and the cross's four arms are
	// 2 px each. The 7 px strokes before had 2 px of face on one side and 1 on the other, and the cross's right and bottom arms were a pixel longer than its left and top
	static_assert(SIZE % 2 == 0, "the mark is centred only on a box of even size");
	constexpr int stroke = 2;
	constexpr int length = 6;
	const int cx = pos.x + pos.w / 2;
	const int cy = pos.y + pos.h / 2;
	to.drawColor(Rect(cx - length / 2, cy - stroke / 2, length, stroke), mark);
	if(folded)
		to.drawColor(Rect(cx - stroke / 2, cy - length / 2, stroke, length), mark);
}

TurnBarColourSquare::TurnBarColourSquare(PlayerColor player, std::function<void(PlayerColor)> onClick)
	: CIntObject(LCLICK | HOVER)
	, player(player)
	, onClick(onClick)
{
	pos.w = TurnBarFoldButton::SIZE;
	pos.h = TurnBarFoldButton::SIZE;
	recActions &= ~DEACTIVATE;
}

PlayerColor TurnBarColourSquare::getPlayer() const
{
	return player;
}

void TurnBarColourSquare::setPicked(bool value)
{
	picked = value;
}

void TurnBarColourSquare::hover(bool on)
{
	hovered = on;
}

void TurnBarColourSquare::clickPressed(const Point &)
{
	if(onClick)
		onClick(player);
}

void TurnBarColourSquare::showAll(Canvas & to)
{
	show(to);
}

void TurnBarColourSquare::show(Canvas & to)
{
	// the player's colour in the minimize button's dark outline and gold rim, as the strip was drawn in S015; a picked square's rim is the button's lit white-gold and
	// two pixels wide, so the picked colours read at a glance; the pointer over a square lights its rim like the button's
	const ColorRGBA dark(45, 28, 8, 255);
	const ColorRGBA rim = picked ? ColorRGBA(255, 246, 200, 255) : hovered ? ColorRGBA(255, 226, 130, 255) : ColorRGBA(214, 170, 70, 255);
	const ColorRGBA colour = player.isValidPlayer() && player.getNum() < 8 ? graphics->playerColors[player.getNum()] : ColorRGBA(150, 150, 150, 255);
	to.drawColor(pos, colour);
	to.drawBorder(pos, dark, 1);
	to.drawBorder(Rect(pos.x + 1, pos.y + 1, pos.w - 2, pos.h - 2), rim, 1);
	if(picked)
		to.drawBorder(Rect(pos.x + 2, pos.y + 2, pos.w - 4, pos.h - 4), rim, 1);
}

std::vector<Rect> TurnProgressBars::clickAreas;

bool TurnProgressBars::coversPoint(const Point & point)
{
	const auto inside = [&point](const Rect & area){ return area.isInside(point); };
	return std::any_of(clickAreas.begin(), clickAreas.end(), inside) || std::any_of(boxClickAreas.begin(), boxClickAreas.end(), inside);
}

std::vector<Rect> TurnProgressBars::boxClickAreas;

TurnProgressBars::TurnProgressBars(std::shared_ptr<TurnTimerWidget> timer, const Rect & mapArea, int humans)
	: CIntObject(TIME)
	, timer(timer)
	, mapArea(mapArea)
	, humans(humans)
{
	recActions &= ~DEACTIVATE;
	folded = settings["adventure"]["turnBarFolded"].Bool();
	{
		OBJECT_CONSTRUCTION;
		foldButton = std::make_shared<TurnBarFoldButton>([this](){ toggleFold(); });
		enemyBox = std::make_shared<EnemyTimersBox>();
	}
	foldButton->setFolded(folded);
	refresh(true);
	placeTimer(); // S554: before the first frame, so the box is never drawn over the first bar
}

TurnProgressBars::~TurnProgressBars()
{
	clickAreas.clear();
	boxClickAreas.clear();
}

void TurnProgressBars::toggleFold()
{
	folded = !folded;
	Settings entry = settings.write["adventure"]["turnBarFolded"];
	entry->Bool() = folded;
	foldButton->setFolded(folded);
	// S162: "hitting + and - again would reset": either press of the button clears the picked colours, so "+" shows every bar and "-" folds them all again
	if(!picked.empty())
		logGlobal->info("Turn bars: %d picked colours cleared by the minimize button (S162)", static_cast<int>(picked.size()));
	picked.clear();
	logGlobal->info("Turn bars %s (S015 minimize button)", folded ? "folded" : "unfolded");
	refresh(true);
}

void TurnProgressBars::togglePick(PlayerColor player)
{
	const bool on = !picked.count(player);
	if(on)
		picked.insert(player);
	else
		picked.erase(player);
	logGlobal->info("Turn bars: the square of player %d clicked, its bar %s (S162, %d picked)", player.getNum(), on ? "shows under the folded strip" : "put away", static_cast<int>(picked.size()));
	pendingRefresh = true;
}

std::vector<PlayerColor> TurnProgressBars::members() const
{
	std::vector<PlayerColor> result;
	if(!GAME->interface() || !GAME->interface()->cb)
		return result;
	const auto & cb = GAME->interface()->cb;
	const PlayerColor viewer = GAME->interface()->playerID;
	// a player still in the game whose state the callback grants (the viewer and the viewer's allies, CGameInfoCallback::hasAccess); an eliminated one loses the bar
	const auto inGame = [&cb](PlayerColor player)
	{
		const PlayerState * state = cb->getPlayerState(player, false);
		return state && state->status == EPlayerStatus::INGAME;
	};
	// a spectator plays no turn of its own (its colour is no player's, and the game holds no state for it), and sees every player's bar (K, November 5th: "Observers should see
	// all player bars")
	if(!viewer.isValidPlayer())
	{
		for(auto player = PlayerColor(0); player < PlayerColor::PLAYER_LIMIT; ++player)
			if(inGame(player))
				result.push_back(player);
		return result;
	}
	if(inGame(viewer))
		result.push_back(viewer);
	for(auto player = PlayerColor(0); player < PlayerColor::PLAYER_LIMIT; ++player)
		if(player != viewer && cb->getPlayerRelations(viewer, player) == PlayerRelations::ALLIES && inGame(player))
			result.push_back(player);
	// one human and no ally of the viewer: no bar, as in beta 15
	if(humans <= 1 && result.size() <= 1)
		result.clear();
	return result;
}

void TurnProgressBars::refresh(bool force)
{
	const auto wanted = members();
	bool changed = force || wanted.size() != bars.size();
	for(size_t i = 0; !changed && i < wanted.size(); ++i)
		changed = bars[i]->getPlayer() != wanted[i];
	if(!changed)
		return;

	OBJECT_CONSTRUCTION;
	std::vector<std::shared_ptr<TurnProgressBar>> next;
	std::vector<bool> kept;
	for(const PlayerColor player : wanted)
	{
		// a bar that stays keeps its snapshot and its kept text
		const auto found = std::find_if(bars.begin(), bars.end(), [player](const auto & bar){ return bar->getPlayer() == player; });
		kept.push_back(found != bars.end());
		next.push_back(found != bars.end() ? *found : std::make_shared<TurnProgressBar>(Point(0, 0), player));
	}
	for(const auto & bar : bars)
		if(std::find(next.begin(), next.end(), bar) == next.end())
			vacated.push_back(bar->pos);
	bars = std::move(next);
	// enable() opens every action again; the bars and the button keep running while a window covers the map, as built (DEACTIVATE stays off)
	const auto setShown = [](CIntObject & widget, bool on)
	{
		widget.setEnabled(on);
		if(on)
			widget.recActions &= ~DEACTIVATE;
	};
	// the button and the strip's squares lie over the map like the bars: their old places are painted fresh once. A square that stays is kept (its hover with it);
	// the rest go when oldSquares does
	vacated.push_back(foldButton->pos);
	std::vector<std::shared_ptr<TurnBarColourSquare>> oldSquares = std::move(squares);
	squares.clear();
	for(const auto & square : oldSquares)
		vacated.push_back(square->pos);
	// a picked player who left the list (eliminated, or no longer an ally) is no longer picked
	for(auto it = picked.begin(); it != picked.end();)
		it = std::find(wanted.begin(), wanted.end(), *it) == wanted.end() ? picked.erase(it) : std::next(it);
	clickAreas.clear();
	if(bars.empty())
	{
		setShown(*foldButton, false);
		return;
	}

	// placed by what each draws: the first bar's frame is where the stock turn timer box stands (24, 24). S554: the box no longer sits above the bars; when it is
	// drawn it goes under them (placeTimer). S015: the minimize button takes that corner, level with the first bar's frame, and the bars start right of it
	const Point frame = bars.front()->frameOffset();
	// S565: the stock corner (24, 24), moved right and down by the marble showing at the view's left and top, so the button, the squares and the bars stand on
	// the map; away from the map's edges no marble shows and nothing moves
	const Rect covered = coveredArea ? coveredArea() : mapArea;
	lastCovered = covered;
	const Point corner = stockCorner();
	const int frameHeight = FRAME_SIZE.y;
	setShown(*foldButton, true);
	foldButton->moveTo(Point(corner.x, corner.y + (frameHeight - TurnBarFoldButton::SIZE) / 2));
	clickAreas.push_back(foldButton->pos);
	const int step = TurnBarFoldButton::SIZE + 4;
	// S162: folded, only the picked players' bars show
	std::vector<size_t> shown;
	for(size_t i = 0; i < bars.size(); ++i)
	{
		const bool on = !folded || picked.count(bars[i]->getPlayer());
		setShown(*bars[i], on);
		if(on)
			shown.push_back(i);
		else
			vacated.push_back(bars[i]->pos);
	}
	// the bars' frames start right of the button by the gem the trim sets over each end (END_PIECE): the first pictures had Anna's left gem over the button
	Point origin = Point(corner.x + step + END_PIECE, corner.y) - frame;
	if(folded)
	{
		// one line: a square in each listed player's colour, right of the button, in the order the bars stand; a click on one shows or puts away that player's bar
		for(size_t i = 0; i < bars.size(); ++i)
		{
			const PlayerColor player = bars[i]->getPlayer();
			const auto found = std::find_if(oldSquares.begin(), oldSquares.end(), [player](const auto & square){ return square->getPlayer() == player; });
			auto square = found != oldSquares.end() ? *found : std::make_shared<TurnBarColourSquare>(player, [this](PlayerColor clicked){ togglePick(clicked); });
			square->moveTo(Point(foldButton->pos.x + static_cast<int>(i + 1) * step, foldButton->pos.y));
			square->setPicked(picked.count(player));
			setShown(*square, true);
			clickAreas.push_back(square->pos);
			squares.push_back(square);
		}
		// the picked bars stand under the strip, their left edge where the unfolded bars' is, in the order the bars stand (not the order they were picked)
		origin.y = foldButton->pos.y + TurnBarFoldButton::SIZE + 6;
	}
	std::vector<TurnProgressMath::Size> sizes;
	for(const size_t i : shown)
		sizes.push_back({bars[i]->pos.w, bars[i]->pos.h});
	// S563 (K, November 27th: "bars should never get put into two columns"): one column always. The layout no longer starts a second column at half the map's
	// height (6ec93c899): eight bars, the most a game has, take about 380 of the map view's 546 pixels at 800x600 and its scaled equivalents
	const auto places = TurnProgressMath::layout(sizes, {origin.x, origin.y}, 6, std::numeric_limits<int>::max());
	for(size_t k = 0; k < shown.size(); ++k)
	{
		const size_t i = shown[k];
		const Point place(places[k].x, places[k].y);
		if(bars[i]->pos.topLeft() == place)
			continue;
		if(kept[i])
		{
			vacated.push_back(bars[i]->pos);
			vacated.push_back(bars[i]->drawnRect());
		}
		bars[i]->moveTo(place);
	}
	// S565: a column still taller than the map left under it is drawn smaller, about its top left, so its last bar ends 6 pixels above the map's lower edge
	// in view (eight bars at the top edge at 800x600: about 60 percent); otherwise full size
	int bottom = origin.y;
	for(size_t k = 0; k < shown.size(); ++k)
		bottom = std::max(bottom, places[k].y + sizes[k].h);
	const int room = covered.y + covered.h - 6;
	const double scale = bottom > room && bottom > origin.y ? std::clamp(static_cast<double>(room - origin.y) / (bottom - origin.y), 0.3, 1.0) : 1.0;
	if(std::abs(scale - barScale) > 0.001)
		logGlobal->info("S565: the turn bars are drawn at %d percent (the map in view ends at y %d, the column at %d)", static_cast<int>(std::lround(scale * 100)), room + 6, bottom);
	for(const auto & bar : bars)
	{
		if(std::abs(scale - barScale) > 0.001)
			vacated.push_back(bar->drawnRect());
		bar->setDrawTransform(Point(origin.x, origin.y), scale);
	}
	barScale = scale;
}

Point TurnProgressBars::stockCorner() const
{
	const Rect covered = coveredArea ? coveredArea() : mapArea;
	return Point(24 + std::max(0, covered.x - mapArea.x), 24 + std::max(0, covered.y - mapArea.y));
}

void TurnProgressBars::setCoveredArea(std::function<Rect()> area)
{
	coveredArea = std::move(area);
	pendingRefresh = true;
}

void TurnProgressBars::tick(uint32_t)
{
	// S565: the view moved so that the marble at its left or top changed (scrolled to or from an edge): the list is placed again
	if(coveredArea)
	{
		const Rect covered = coveredArea();
		if(covered.x != lastCovered.x || covered.y != lastCovered.y || covered.w != lastCovered.w || covered.h != lastCovered.h)
			pendingRefresh = true;
	}
	const bool force = pendingRefresh;
	pendingRefresh = false;
	refresh(force);
	placeTimer();
}

void TurnProgressBars::placeTimer()
{
	if(!GAME->interface() || !GAME->interface()->cb)
		return;
	const auto & cb = GAME->interface()->cb;
	// S558 (K: "the timers should get displayed or hidden based on the state of the associated turn bar and how the player has their ui setup"): a time is drawn with its
	// own bar. S564: the stock box is not drawn any more (it ticks for its end-of-turn sounds); a human seat in the game that has no bar in this player's list (an enemy
	// human, or this player alone with no ally) has its time in the enemy timers box, while it is taking its turn
	if(timer && timer->isDrawn())
	{
		vacated.push_back(timer->pos);
		timer->setDrawn(false);
		logGlobal->info("S564: the stock turn timer box is not drawn; the times with no bar are in the enemy timers box");
	}
	if(!enemyBox)
		return;
	std::vector<PlayerColor> seats;
	if(cb->getStartInfo()->turnTimerInfo.turnTimer != 0)
	{
		for(const auto & seat : cb->getStartInfo()->playerInfos)
		{
			if(!seat.second.isControlledByHuman() || cb->getPlayerStatus(seat.first, false) != EPlayerStatus::INGAME)
				continue;
			if(std::none_of(bars.begin(), bars.end(), [&seat](const auto & b){ return b->getPlayer() == seat.first; }))
				seats.push_back(seat.first);
		}
	}
	// 6 pixels under the lowest of the minimize button, the strip's squares and the bars that show; at the corner when there are no bars
	int bottom = -1;
	if(!bars.empty())
	{
		bottom = foldButton->pos.y + foldButton->pos.h;
		for(const auto & square : squares)
			bottom = std::max(bottom, square->pos.y + square->pos.h);
		for(const auto & bar : bars)
			if(!folded || picked.count(bar->getPlayer()))
				bottom = std::max(bottom, bar->drawnRect().y + bar->drawnRect().h);
	}
	// S565: at the stock corner moved onto the map as the bars are, so the box is never left on the marble
	const Point corner = stockCorner();
	const Point place = bottom < 0 ? corner : Point(corner.x, bottom + 6);
	enemyBox->update(seats, place);
	for(const Rect & area : enemyBox->vacated)
		vacated.push_back(area);
	enemyBox->vacated.clear();
	boxClickAreas = enemyBox->clickRects();
}

EnemyTimersBox::EnemyTimersBox()
	: CIntObject(TIME)
{
	recActions &= ~DEACTIVATE;
	folded = settings["adventure"]["enemyTimersFolded"].Bool();
	for(const auto & name : settings["adventure"]["enemyTimersPicked"].Vector())
	{
		const auto found = std::find_if(std::begin(GameConstants::PLAYER_COLOR_NAMES), std::end(GameConstants::PLAYER_COLOR_NAMES), [&name](const std::string & colour){ return name.String() == colour; });
		if(found != std::end(GameConstants::PLAYER_COLOR_NAMES))
			picked.insert(PlayerColor(static_cast<int>(found - std::begin(GameConstants::PLAYER_COLOR_NAMES))));
	}
	OBJECT_CONSTRUCTION;
	foldButton = std::make_shared<TurnBarFoldButton>([this](){ toggleFold(); });
	foldButton->setFolded(folded);
	foldButton->disable();
}

void EnemyTimersBox::toggleFold()
{
	folded = !folded;
	Settings entry = settings.write["adventure"]["enemyTimersFolded"];
	entry->Bool() = folded;
	foldButton->setFolded(folded);
	logGlobal->info("S564: the enemy timers box %s", folded ? "folded" : "unfolded");
	pendingPlace = true;
}

void EnemyTimersBox::togglePick(PlayerColor seat)
{
	const bool on = !picked.count(seat);
	if(on)
		picked.insert(seat);
	else
		picked.erase(seat);
	savePicks();
	logGlobal->info("S564: the enemy timer of %s %s (S566: kept between games)", seat.toString(), on ? "picked, it shows while that player plays" : "put away");
	pendingPlace = true;
}

void EnemyTimersBox::savePicks() const
{
	Settings entry = settings.write["adventure"]["enemyTimersPicked"];
	entry->Vector().clear();
	for(const PlayerColor & seat : picked)
		entry->Vector().emplace_back(seat.toString());
}

void EnemyTimersBox::update(const std::vector<PlayerColor> & seats, const Point & topLeft)
{
	std::vector<PlayerColor> nowRows;
	if(GAME->interface() && GAME->interface()->cb)
		for(const PlayerColor & seat : seats)
			if(GAME->interface()->cb->isPlayerMakingTurn(seat) && (!folded || picked.count(seat)))
				nowRows.push_back(seat);
	if(!pendingPlace && seats == listed && nowRows == rows && topLeft == lastTopLeft)
		return;
	pendingPlace = false;
	if(nowRows != rows)
		logGlobal->info("S564: enemy timers shown: %d of %d listed seats are taking their turn%s", static_cast<int>(nowRows.size()), static_cast<int>(seats.size()), folded ? " (folded: the picked ones)" : "");
	listed = seats;
	rows = nowRows;
	lastTopLeft = topLeft;
	place(topLeft);
}

void EnemyTimersBox::place(const Point & topLeft)
{
	vacated.push_back(drawnArea());
	for(const auto & square : squares)
		vacated.push_back(square->pos);
	std::vector<std::shared_ptr<TurnBarColourSquare>> oldSquares = std::move(squares);
	squares.clear();
	if(listed.empty())
	{
		foldButton->disable();
		panel = Rect();
		pos = Rect(topLeft, Point(0, 0));
		return;
	}
	foldButton->enable();
	foldButton->recActions &= ~DEACTIVATE;
	foldButton->moveTo(topLeft);
	const int step = TurnBarFoldButton::SIZE + 4;
	int right = topLeft.x + TurnBarFoldButton::SIZE;
	if(folded)
	{
		OBJECT_CONSTRUCTION;
		for(size_t i = 0; i < listed.size(); ++i)
		{
			const PlayerColor seat = listed[i];
			const auto found = std::find_if(oldSquares.begin(), oldSquares.end(), [seat](const auto & square){ return square->getPlayer() == seat; });
			auto square = found != oldSquares.end() ? *found : std::make_shared<TurnBarColourSquare>(seat, [this](PlayerColor clicked){ togglePick(clicked); });
			square->moveTo(Point(topLeft.x + static_cast<int>(i + 1) * step, topLeft.y));
			square->setPicked(picked.count(seat));
			square->enable();
			square->recActions &= ~DEACTIVATE;
			squares.push_back(square);
			right = square->pos.x + square->pos.w;
		}
	}
	// the rows' panel under the button or strip: a square of the seat's colour, its name and its time in its colour, one row each
	const int lineHeight = static_cast<int>(ENGINE->renderHandler().loadFont(TIME_FONT)->getLineHeight()) + 2;
	int nameWidth = 0;
	for(const PlayerColor & seat : rows)
	{
		std::string name = seat.toString();
		const auto & infos = GAME->interface()->cb->getStartInfo()->playerInfos;
		if(infos.count(seat) && !infos.at(seat).name.empty())
			name = infos.at(seat).name;
		nameWidth = std::max(nameWidth, static_cast<int>(ENGINE->renderHandler().loadFont(LABEL_FONT)->getStringWidth(name)) + 2);
	}
	const int timeWidth = static_cast<int>(ENGINE->renderHandler().loadFont(TIME_FONT)->getStringWidth("88:88+88:88")) + 2;
	panel = rows.empty() ? Rect() : Rect(topLeft.x, topLeft.y + TurnBarFoldButton::SIZE + 4, 6 + TurnBarFoldButton::SIZE + 6 + nameWidth + 8 + timeWidth, 4 + static_cast<int>(rows.size()) * lineHeight);
	pos = Rect(topLeft, Point(std::max(right, panel.x + panel.w) - topLeft.x, (rows.empty() ? TurnBarFoldButton::SIZE : panel.y + panel.h - topLeft.y)));
	logGlobal->info("S564: the enemy timers box at %d,%d, %d listed, %d rows, %s", topLeft.x, topLeft.y, static_cast<int>(listed.size()), static_cast<int>(rows.size()), folded ? "folded" : "unfolded");
}

Rect EnemyTimersBox::drawnArea() const
{
	return pos;
}

std::vector<Rect> EnemyTimersBox::clickRects() const
{
	std::vector<Rect> result;
	if(listed.empty())
		return result;
	result.push_back(foldButton->pos);
	for(const auto & square : squares)
		result.push_back(square->pos);
	return result;
}

void EnemyTimersBox::showAll(Canvas & to)
{
	show(to);
}

void EnemyTimersBox::show(Canvas & to)
{
	if(listed.empty())
		return;
	if(!rows.empty())
	{
		// the bars' glass and gold rim: the map shows through, darkened
		to.drawColorBlended(panel, ColorRGBA(0, 0, 0, 110));
		to.drawBorder(panel, ColorRGBA(45, 28, 8, 255), 1);
		to.drawBorder(Rect(panel.x + 1, panel.y + 1, panel.w - 2, panel.h - 2), ColorRGBA(214, 170, 70, 255), 1);
		const int lineHeight = static_cast<int>(ENGINE->renderHandler().loadFont(TIME_FONT)->getLineHeight()) + 2;
		const int timeWidth = static_cast<int>(ENGINE->renderHandler().loadFont(TIME_FONT)->getStringWidth("88:88+88:88")) + 2;
		for(size_t i = 0; i < rows.size(); ++i)
		{
			const PlayerColor seat = rows[i];
			const int middle = panel.y + 2 + static_cast<int>(i) * lineHeight + lineHeight / 2;
			const ColorRGBA colour = seat.isValidPlayer() && seat.getNum() < 8 ? graphics->playerColors[seat.getNum()] : ColorRGBA(150, 150, 150, 255);
			const Rect square(panel.x + 6, middle - TurnBarFoldButton::SIZE / 2, TurnBarFoldButton::SIZE, TurnBarFoldButton::SIZE);
			to.drawColor(square, colour);
			to.drawBorder(square, ColorRGBA(45, 28, 8, 255), 1);
			std::string name = seat.toString();
			const auto & infos = GAME->interface()->cb->getStartInfo()->playerInfos;
			if(infos.count(seat) && !infos.at(seat).name.empty())
				name = infos.at(seat).name;
			const int nameWidth = static_cast<int>(ENGINE->renderHandler().loadFont(LABEL_FONT)->getStringWidth(name)) + 2;
			TurnProgressBar::drawOutlined(to, nameTexts[seat], name, Point(square.x + square.w + 6 + nameWidth / 2, middle), LABEL_FONT, Colors::WHITE);
			const std::string time = TurnProgressBar::timeFor(seat);
			const int width = static_cast<int>(ENGINE->renderHandler().loadFont(TIME_FONT)->getStringWidth(time)) + 2;
			TurnProgressBar::drawOutlined(to, timeTexts[seat], time, Point(panel.x + panel.w - 6 - timeWidth + width / 2, middle), TIME_FONT, TurnProgressBar::timeColourFor(seat));
		}
	}
	// the minimize button and the folded strip's squares
	CIntObject::show(to);
}

void TurnProgressBars::showAll(Canvas & to)
{
	show(to);
}

void TurnProgressBars::show(Canvas & to)
{
	// the folded strip's squares are children (TurnBarColourSquare) and draw themselves
	CIntObject::show(to);
}

std::vector<Rect> TurnProgressBars::takeRepaintAreas()
{
	std::vector<Rect> areas = std::move(vacated);
	vacated.clear();
	// S564: the enemy timers box lies over the map like the bars
	if(enemyBox && enemyBox->drawnArea().w > 0)
		areas.push_back(enemyBox->drawnArea());
	if(bars.empty())
		return areas;
	areas.push_back(foldButton->pos);
	for(const auto & square : squares)
		areas.push_back(square->pos);
	// unfolded every bar shows; folded, the picked ones (S162)
	for(const auto & bar : bars)
		if(!folded || picked.count(bar->getPlayer()))
			areas.push_back(bar->drawnRect());
	return areas;
}

void TurnProgressBars::update()
{
	for(const auto & bar : bars)
		bar->update();
}

void TurnProgressBars::endTurn(PlayerColor player)
{
	for(const auto & bar : bars)
		if(bar->getPlayer() == player)
			bar->endTurn();
}
