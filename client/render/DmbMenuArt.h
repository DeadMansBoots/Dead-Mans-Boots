/*
 * DmbMenuArt.h, part of Dead Man's Boots
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../../lib/filesystem/ResourcePath.h"

class CDefFile;
class ISharedImage;
struct ImageLocator;

/// DMB: the pictures our menus make out of the player's own Heroes III art, for the render handler of either media backend
namespace DmbMenuArt
{
using DefSource = std::function<std::shared_ptr<CDefFile>(const AnimationPath &)>;
using ImageSource = std::function<std::shared_ptr<ISharedImage>(const ImageLocator &)>;

/// "SPRITES/DMBM-<release>-<name>", a main menu button out of that release's own sprite archive (MenuBackgrounds), so a release's picture is drawn with
/// the buttons made for it; "SPRITES/DMBN-<release>-<name>" is the same button with its baked-in glow turned to a soft shadow, for a picture it was not
/// made for
bool isReleaseSprite(const AnimationPath & path);
std::shared_ptr<CDefFile> releaseSprite(const AnimationPath & path);

/// S505: "DmbChessButton<tier>_<colour>.png", a whole difficulty button in a seat's colour; S498: "DmbChessPiece<tier>.png", the piece cut from its tile;
/// nothing for any other name
std::shared_ptr<ISharedImage> chessPicture(const ImagePath & path, const DefSource & defFile);

/// S379: the original menus' blue pictures and buttons in the player's menu colour; blue, the default, leaves every one as it is
void tint(const std::shared_ptr<ISharedImage> & image, const std::string & path, bool ofDef);
/// the same for a picture just loaded for this locator; plain gives another picture as its file has it
void tint(const std::shared_ptr<ISharedImage> & image, const ImageLocator & locator, const ImageSource & plain);
}
