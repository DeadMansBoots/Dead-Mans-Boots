/*
 * AssetGenerator.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

class ColorFilter;

#include "ImageLocator.h"

class PlayerColor;
struct MenuEra;  // lib/filesystem/MenuBackgrounds.h
struct MenuFile;

class ISharedImage;
class CanvasImage;

class AssetGenerator
{
public:
	using AnimationLayoutMap = std::map<size_t, std::vector<ImageLocator>>;
	using CanvasPtr = std::shared_ptr<CanvasImage>;
	using ImageGenerationFunctor = std::function<CanvasPtr()>;

	void initialize();

	/// DMB (S501): the filter that turns the brown dialog art into a player colour's (interface.playerColoredBackground), the one the
	/// player-coloured window backgrounds use, so other brown art drawn on such a window can follow it
	static ColorFilter playerColorFilter(PlayerColor color);

	std::shared_ptr<ISharedImage> generateImage(const ImagePath & image);

	std::map<ImagePath, std::shared_ptr<ISharedImage>> generateAllImages();
	std::map<AnimationPath, AnimationLayoutMap> generateAllAnimations();

	/// Frames of all palette-animated terrains and rivers. Every entry holds frames made from one source tile
	const std::vector<std::vector<ImageLocator>> & getPaletteShiftedFrames() const;

	bool hasAnimationFile(const AnimationPath & path) const;
	void addImageFile(const ImagePath & path, ImageGenerationFunctor & img);
	void addAnimationFile(const AnimationPath & path, AnimationLayoutMap & anim);
	void addBackpackBackground(const std::string & fileName, const Point & size);
	void addDialogBackground(const std::string & fileName, const Point & size);
	void addSpellResearchBackground(const std::string & fileName, const Point & size);
	void addRecruitmentBackground(const std::string & fileName, const Point & size);
	void addQuickRecruitmentBackground(const std::string & fileName, const Point & size, int creatureCount);
	void addUniversityBackground(const std::string & fileName, const Point & size, int skillColumns);
	void addUniversityConfirmBackground(const std::string & fileName, const Point & size, int costElements);

	AnimationLayoutMap createAdventureMapButton(const ImagePath & overlay, bool small);
	AnimationLayoutMap createSliderBar(bool brown, bool horizontal, int length, int colour = -1);
	AnimationLayoutMap createAdventureOptionsButton(const ImagePath & overlay);

private:
	struct PaletteAnimation
	{
		/// index of first color to cycle
		int32_t start;
		/// total numbers of colors to cycle
		int32_t length;
	};

	std::map<ImagePath, ImageGenerationFunctor> imageFiles;
	std::map<AnimationPath, AnimationLayoutMap> animationFiles;
	std::vector<std::vector<ImageLocator>> paletteShiftedFrames;

	CanvasPtr createAdventureOptionsCleanBackground() const;
	CanvasPtr createMapGenBackground() const;
	CanvasPtr createBigSpellBook() const;
	CanvasPtr createPlayerColoredBackground(const PlayerColor & player) const;
	CanvasPtr createCombatUnitNumberWindow(float multR, float multG, float multB) const;
	CanvasPtr createCampaignBackground(int selection) const;
	CanvasPtr createSpellTabNone() const;
	CanvasPtr createResBarElement(const PlayerColor & player) const;
	CanvasPtr createChroniclesCampaignImages(int chronicle) const;
	CanvasPtr createPaletteShiftedImage(const AnimationPath & source, const std::vector<PaletteAnimation> & animation, int frameIndex, int paletteShiftCounter) const;
	CanvasPtr createAdventureMapButtonClear(const PlayerColor & player, bool small) const;
	CanvasPtr createCreatureInfoPanel(int boxesAmount) const;
	CanvasPtr createBackpackDialogBackground(const Point & size) const;
	CanvasPtr createDialogBackground(const Point & size, bool withStatusBar = false) const;
	CanvasPtr createStackExperienceDialogBackground(const Point & size, int rowCount) const;
	CanvasPtr createRecruitmentDialogBackground(const Point & size) const;
	CanvasPtr createQuickRecruitmentDialogBackground(const Point & size, int creatureCount) const;
	CanvasPtr createUniversityDialogBackground(const Point & size, int skillColumns) const;
	CanvasPtr createUniversityConfirmDialogBackground(const Point & size, int costElements) const;
	enum CreateResourceWindowType{ ARTIFACTS_BUYING, ARTIFACTS_SELLING, MARKET_RESOURCES, FREELANCERS_GUILD, TRANSFER_RESOURCES };
	CanvasPtr createResourceWindow(CreateResourceWindowType type, int count, PlayerColor color) const;
	enum CreatureInfoPanelElement{ BONUS_EFFECTS, SPELL_EFFECTS, BUTTON_PANEL, COMMANDER_BACKGROUND, COMMANDER_ABILITIES };
	CanvasPtr createCreatureInfoPanelElement(CreatureInfoPanelElement element) const;
	CanvasPtr createQuestWindow() const;
	AnimationLayoutMap createGSPButtonClear();
	AnimationLayoutMap createGSPButton2Arrow();
	AnimationLayoutMap createMapGenButton(int width);
	AnimationLayoutMap createMapGenTemplateRow();
	AnimationLayoutMap createMapGenCancelButton();
	/// DMB: a stock button without its baked-in word, at any width: `source`'s end caps as they are, and
	/// between them two word-free column ranges of its middle, repeated in turn. A layout draws its own
	/// text over it. `name` is the generated animation's name.
	/// S319: `height` above 0 builds the bar at the width that keeps `source`'s proportions and scales it down to width x height
	AnimationLayoutMap createBlankButton(const std::string & name, const std::string & source, int width, int cap,
		std::pair<int, int> tileA, std::pair<int, int> tileB, int height = 0);
	/// S329: a stock gold button without its word at any width: `source`'s end caps, and between them each row made of that row's own plate
	/// pixels (the letters, their light and their shadow left out), in their order, repeated; so the plate keeps the original's tone and grain
	AnimationLayoutMap createPlateButton(const std::string & name, const std::string & source, int width, int cap, int height = 0);
	/// DMB: a map size button in the Random Map Setup's own style (RANSIZS..RANSIZX): `source`'s frames as
	/// they are when `text` is empty, else the XL button with `text` lettered in place of its letters;
	/// `width` other than 0 narrows the button to it, columns taken out of the middle of its gold face.
	/// `enhanceOnly`: `source` already carries `text` as its own real letter; add the same shadow and
	/// highlight passes without erasing and redrawing the face (nothing asks for it now).
	AnimationLayoutMap createSizeButton(const std::string & name, const std::string & source, const std::string & text, int width = 0, bool enhanceOnly = false, int iconFrame = -1);
	AnimationLayoutMap createQuickRecruitmentMinButton();
	CanvasPtr createGateListColored(PlayerColor color, PlayerColor backColor) const;
	CanvasPtr createHeroSlotsColored(PlayerColor backColor) const;
	CanvasPtr createStackArtifactIndicator(const Point & size) const;
	CanvasPtr createMuPopUpCustom() const;
	CanvasPtr createMenuEra(const MenuEra & era) const;
	CanvasPtr createMenuFile(const MenuFile & file) const;
	CanvasPtr createStackExperienceIcon(const std::string & iconId) const;
	CanvasPtr createStackExperienceInactiveOverlay() const;
	CanvasPtr createAdventureOptionsBackground() const;
	CanvasPtr createDeadCommanderOverlay() const;

	void createPaletteShiftedSprites();
	void generatePaletteShiftedAnimation(const AnimationPath & source, const std::vector<PaletteAnimation> & animation);
};
