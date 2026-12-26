/*
 * HostControlsButton.cpp, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#include "StdInc.h"
#include "HostControlsButton.h"

#include "../CPlayerInterface.h"
#include "../CServerHandler.h"
#include "../Client.h"
#include "../GameEngine.h"
#include "../GameInstance.h"
#include "../render/AssetGenerator.h"
#include "../render/Canvas.h"
#include "../render/CanvasImage.h"
#include "../render/IImage.h"
#include "../render/IRenderHandler.h"

#include "../../lib/CPlayerState.h"
#include "../../lib/DmbSeatColours.h"
#include "../../lib/StartInfo.h"
#include "../../lib/gameState/CGameState.h"

namespace
{
constexpr int CELL = 32;
// dmbHostControlsCast.png: a column for each player color, a row for each place on the button
enum Row { ALONE, BEFORE_ONE, BEFORE_TWO, BEHIND_ONE, BEHIND_LEFT, BEHIND_RIGHT };
}

HostControlsButton::HostControlsButton(const Point & position, bool small, const std::pair<std::string, std::string> & help)
	: CButton(position, picture({0}, small), help)
	, small(small)
	, seat(GAME->interface()->playerID)
{
	addUsedEvents(TIME);
	tick(0);
}

std::vector<int> HostControlsButton::cast() const
{
	std::vector<int> result;
	const auto add = [&result](const PlayerColor & player)
	{
		const PlayerColor colour = DmbSeatColours::shown(player);
		if(colour.isValidPlayer())
			result.push_back(colour.getNum());
	};
	add(seat);
	if(!GAME->server().client)
		return result.empty() ? std::vector<int>{0} : result;

	const auto & game = GAME->server().client->gameState();
	// people first, then computers, then seats nobody plays; the seats' own order in each. Who is beaten is not in the game any more
	for(int kind = 0; kind < 3; ++kind)
		for(const auto & [player, info] : game.getStartInfo()->playerInfos)
		{
			const auto * state = game.getPlayerState(player, false);
			const int theirs = info.inactive ? 2 : info.isControlledByHuman() ? 0 : 1;
			if(player != seat && theirs == kind && state && state->status == EPlayerStatus::INGAME && result.size() < 3)
				add(player);
		}
	return result.empty() ? std::vector<int>{0} : result;
}

AnimationPath HostControlsButton::picture(const std::vector<int> & cast, bool small)
{
	std::string name = "dmbHostControls";
	for(int colour : cast)
		name += "-" + std::to_string(colour);

	const auto drawing = ImagePath::builtin(name + ".png");
	AssetGenerator::ImageGenerationFunctor draw = [cast]()
	{
		const auto sheet = ENGINE->renderHandler().loadImage(ImagePath::builtin("dmbHostControlsCast.png"), EImageBlitMode::SIMPLE);
		auto result = ENGINE->renderHandler().createImage(Point(CELL, CELL), CanvasScalingPolicy::IGNORE);
		auto canvas = result->getCanvas();
		const auto place = [&](int colour, Row row) { canvas.draw(sheet, Point(0, 0), Rect(colour * CELL, row * CELL, CELL, CELL)); };
		if(cast.size() == 2)
			place(cast[1], BEHIND_ONE);
		if(cast.size() > 2)
		{
			place(cast[1], BEHIND_LEFT);
			place(cast[2], BEHIND_RIGHT);
		}
		place(cast[0], cast.size() == 1 ? ALONE : cast.size() == 2 ? BEFORE_ONE : BEFORE_TWO);
		return result;
	};

	const auto button = AnimationPath::builtin("buttons/" + name + (small ? "" : "L") + ".def");
	const auto assets = ENGINE->renderHandler().getAssetGenerator();
	assets->addImageFile(drawing, draw);
	auto frames = assets->createAdventureMapButton(drawing, small);
	assets->addAnimationFile(AnimationPath::builtin("SPRITES/" + button.getOriginalName()), frames);
	ENGINE->renderHandler().updateGeneratedAssets();
	return button;
}

void HostControlsButton::setSeat(const PlayerColor & player)
{
	seat = player;
	tick(0);
}

void HostControlsButton::tick(uint32_t msPassed)
{
	const auto wanted = cast();
	if(wanted == shown)
		return;
	shown = wanted;
	setImage(picture(shown, small), true); // true: the button behind the characters takes a player's color, as its neighbors do
	setPlayerColor(seat);
	redraw();
}
