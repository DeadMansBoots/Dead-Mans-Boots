/*
 * DmbMenuArt.cpp, part of Dead Man's Boots
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "DmbMenuArt.h"

#include "AssetGenerator.h"
#include "CDefFile.h"
#include "ColorFilter.h"
#include "DmbSdl.h"
#include "IImageLoader.h"
#include "ImageLocator.h"
#include "render/SDLImage.h"

#include "../../lib/CConfigHandler.h"
#include "../../lib/Color.h"
#include "../../lib/MetalTint.h"
#include "../../lib/filesystem/MenuBackgrounds.h"

namespace
{
/// S377, S461, S498: a DEF frame read as its palette indices (the cut needs the indices, not colours)
class DmbIndexLoader final : public IImageLoader
{
public:
	Point size;
	Point margins;
	Point fullSize;
	std::vector<ui8> pixels;
	std::array<SDL_Color, 256> palette{};
	size_t position = 0;
	size_t lineStart = 0;

	void init(Point SpriteSize, Point Margins, Point FullSize, SDL_Color * pal) override
	{
		size = SpriteSize;
		margins = Margins;
		fullSize = FullSize;
		pixels.assign(static_cast<size_t>(size.x) * size.y, 0);
		if(pal)
			std::copy(pal, pal + palette.size(), palette.begin());
	}
	void load(size_t n, const ui8 * data) override
	{
		for(size_t i = 0; i < n && position < pixels.size(); ++i)
			pixels[position++] = data[i];
	}
	void load(size_t n, ui8 color) override
	{
		for(size_t i = 0; i < n && position < pixels.size(); ++i)
			pixels[position++] = color;
	}
	void endLine() override
	{
		lineStart += size.x;
		position = lineStart;
	}
};

/// S377 (K, November 19th: "for these, the buttons backgrounds should match the main background"), S461 and S498 (K, November 24th, on the
/// cut: "No, nothing is wrongly cut now"): the five difficulty chess pieces (GSPBUT3 to GSPBUT7, frame 0) cut from their blue tile, made here
/// from the player's own art each time (Heroes III art is never shipped). The rule is the accepted one (skill heroes3-art-extraction, tool
/// ! LLM Files\Tools\art_extract\s461_pieces.py): the tile is the palette indices read where only the tile is (inside the 2-pixel frame
/// band, outside each piece's box, the five frames pooled) plus the tile's darker shades (blue, no lighter in red, green or blue than that
/// texture); the frame band goes and a flood from it takes only tile indices. Every other pixel keeps its index, the player-colour range
/// (224 to 255) included, so a player's colour can be cast over the piece later
std::array<std::shared_ptr<ISharedImage>, 5> cutChessPieces(const DmbMenuArt::DefSource & defFile, std::set<int> * tileOut = nullptr, std::array<DmbIndexLoader, 5> * framesOut = nullptr)
{
	constexpr int BAND = 2;
	constexpr int PLAYER_FIRST = 224;
	std::array<DmbIndexLoader, 5> frames;
	for(int tier = 0; tier < 5; ++tier)
	{
		const auto def = defFile(AnimationPath::builtin("GSPBUT" + std::to_string(3 + tier) + ".DEF"));
		if(!def || !def->hasFrame(0, 0))
			return {};
		def->loadFrame(0, 0, frames[tier]);
	}
	const auto & palette = frames[0].palette;
	const auto tileBlue = [&palette](int index)
	{
		const SDL_Color & c = palette[index];
		return index < PLAYER_FIRST && c.b > c.r + 10 && c.b >= c.g;
	};
	const auto flood = [](const DmbIndexLoader & frame, const std::function<bool(int)> & through)
	{
		const int w = frame.size.x;
		const int h = frame.size.y;
		std::vector<char> tile(static_cast<size_t>(w) * h, 0);
		std::vector<Point> todo;
		for(int y = 0; y < h; ++y)
			for(int x = 0; x < w; ++x)
				if(x < BAND || y < BAND || x >= w - BAND || y >= h - BAND)
				{
					tile[y * w + x] = 1;
					todo.emplace_back(x, y);
				}
		while(!todo.empty())
		{
			const Point p = todo.back();
			todo.pop_back();
			for(const Point & d : {Point(1, 0), Point(-1, 0), Point(0, 1), Point(0, -1)})
			{
				const Point n = p + d;
				if(n.x < 0 || n.y < 0 || n.x >= w || n.y >= h || tile[n.y * w + n.x] || !through(frame.pixels[n.y * w + n.x]))
					continue;
				tile[n.y * w + n.x] = 1;
				todo.push_back(n);
			}
		}
		return tile;
	};

	// the tile's own indices, read outside each piece's rough box (the first pass floods by colour only to find the box)
	std::set<int> tileIndices;
	for(const auto & frame : frames)
	{
		const int w = frame.size.x;
		const int h = frame.size.y;
		const auto rough = flood(frame, tileBlue);
		int x0 = w;
		int y0 = h;
		int x1 = -1;
		int y1 = -1;
		for(int y = 0; y < h; ++y)
			for(int x = 0; x < w; ++x)
				if(!rough[y * w + x])
				{
					x0 = std::min(x0, x);
					y0 = std::min(y0, y);
					x1 = std::max(x1, x);
					y1 = std::max(y1, y);
				}
		for(int y = BAND; y < h - BAND; ++y)
			for(int x = BAND; x < w - BAND; ++x)
				if(!(x >= x0 - 1 && x <= x1 + 1 && y >= y0 - 1 && y <= y1 + 1))
					tileIndices.insert(frame.pixels[y * w + x]);
	}
	// and its darker shades: blue, no lighter than the texture in any channel
	int ceilR = 0;
	int ceilG = 0;
	int ceilB = 0;
	for(int index : tileIndices)
	{
		ceilR = std::max<int>(ceilR, palette[index].r);
		ceilG = std::max<int>(ceilG, palette[index].g);
		ceilB = std::max<int>(ceilB, palette[index].b);
	}
	for(int index = 0; index < PLAYER_FIRST; ++index)
		if(tileBlue(index) && palette[index].r <= ceilR && palette[index].g <= ceilG && palette[index].b <= ceilB)
			tileIndices.insert(index);

	if(tileOut)
		*tileOut = tileIndices;
	if(framesOut)
		*framesOut = frames;
	std::array<std::shared_ptr<ISharedImage>, 5> pieces;
	for(int tier = 0; tier < 5; ++tier)
	{
		const auto & frame = frames[tier];
		const auto tile = flood(frame, [&tileIndices](int index) { return tileIndices.count(index) != 0; });
		const auto surface = DmbSdl::indexed(frame.fullSize.x, frame.fullSize.y, frame.palette);
		if(!surface)
			return {};
		int kept = 0;
		for(int y = 0; y < frame.size.y; ++y)
			for(int x = 0; x < frame.size.x; ++x)
				if(!tile[y * frame.size.x + x])
				{
					static_cast<ui8 *>(surface->pixels)[(y + frame.margins.y) * surface->pitch + x + frame.margins.x] = frame.pixels[y * frame.size.x + x];
					++kept;
				}
		pieces[tier] = std::make_shared<SDLImageShared>(surface.get()); // the image keeps its own reference
		logGlobal->debug("S498: chess piece %d cut at run time: %d pixels kept of %dx%d", tier, kept, frame.size.x, frame.size.y);
	}
	return pieces;
}

/// S505 (K, November 24th: "where's the button part? the edged outline is missing from the chest pieces, keep in mind, these need to look
/// identical to the blue versions (original) and seamlessly adapt to whatever seat color is being displayed"): the whole button (tile, bevelled
/// frame and piece, every original pixel) in a window colour. Blue is the original frame, unchanged. For another colour only the button's own
/// pixels change, the tile and the frame: the pixels cutChessPieces' rule finds as the tile (the 2-pixel bevelled band and the flood from it).
/// Each keeps its brightness, given the brown dialog art's hue, and goes through the colour's filter, the one the player-coloured window
/// backgrounds are drawn with, so the bevel's highlights and shadows still read on every colour. A palette entry the piece also uses is copied
/// to a free entry for the tile's pixels, so no pixel of the piece changes
std::shared_ptr<ISharedImage> chessButton(const DmbMenuArt::DefSource & defFile, int tier, PlayerColor colour)
{
	constexpr int BAND = 2;
	std::set<int> tileIndices;
	std::array<DmbIndexLoader, 5> frames;
	if(!cutChessPieces(defFile, &tileIndices, &frames)[tier])
		return nullptr;
	const auto & frame = frames[tier];
	const int w = frame.size.x;
	const int h = frame.size.y;
	std::array<SDL_Color, 256> palette = frame.palette;
	std::vector<ui8> pixels = frame.pixels;
	if(colour != PlayerColor(1))
	{
		// the tile and frame pixels, as the cut finds them
		std::vector<char> tile(static_cast<size_t>(w) * h, 0);
		std::vector<Point> todo;
		for(int y = 0; y < h; ++y)
			for(int x = 0; x < w; ++x)
				if(x < BAND || y < BAND || x >= w - BAND || y >= h - BAND)
				{
					tile[y * w + x] = 1;
					todo.emplace_back(x, y);
				}
		while(!todo.empty())
		{
			const Point p = todo.back();
			todo.pop_back();
			for(const Point & d : {Point(1, 0), Point(-1, 0), Point(0, 1), Point(0, -1)})
			{
				const Point n = p + d;
				if(n.x < 0 || n.y < 0 || n.x >= w || n.y >= h || tile[n.y * w + n.x] || !tileIndices.count(pixels[n.y * w + n.x]))
					continue;
				tile[n.y * w + n.x] = 1;
				todo.push_back(n);
			}
		}
		std::set<int> used(pixels.begin(), pixels.end());
		std::set<int> pieceIndices;
		for(size_t i = 0; i < pixels.size(); ++i)
			if(!tile[i])
				pieceIndices.insert(pixels[i]);
		const ColorFilter filter = AssetGenerator::playerColorFilter(colour);
		const auto recolour = [&filter](const SDL_Color & c)
		{
			const float light = 0.30f * c.r + 0.59f * c.g + 0.11f * c.b;
			// the dialog art's brown at that brightness (its ratios about 1.3, 0.95, 0.55 of the brightness)
			const auto channel = [light](float k) { return static_cast<uint8_t>(std::clamp(light * k / 1.01f, 0.f, 255.f)); };
			const ColorRGBA shifted = filter.shiftColor(ColorRGBA(channel(1.3f), channel(0.95f), channel(0.55f), 255));
			return SDL_Color{shifted.r, shifted.g, shifted.b, 255};
		};
		std::map<int, int> moved; // a tile index the piece also uses -> its free copy
		int nextFree = 1;
		const auto freeIndex = [&used, &nextFree]()
		{
			while(nextFree < 256 && used.count(nextFree))
				++nextFree;
			if(nextFree >= 256)
				return -1;
			used.insert(nextFree);
			return nextFree;
		};
		std::set<int> recoloured;
		for(size_t i = 0; i < pixels.size(); ++i)
		{
			if(!tile[i])
				continue;
			const int index = pixels[i];
			if(pieceIndices.count(index))
			{
				if(!moved.count(index))
				{
					const int copy = freeIndex();
					if(copy < 0)
						continue; // no free entry: the pixel keeps the original colour
					palette[copy] = recolour(frame.palette[index]);
					moved[index] = copy;
				}
				pixels[i] = moved[index];
			}
			else if(recoloured.insert(index).second)
				palette[index] = recolour(frame.palette[index]);
		}
	}
	const auto surface = DmbSdl::indexed(frame.fullSize.x, frame.fullSize.y, palette);
	if(!surface)
		return nullptr;
	for(int y = 0; y < h; ++y)
		for(int x = 0; x < w; ++x)
			static_cast<ui8 *>(surface->pixels)[(y + frame.margins.y) * surface->pitch + x + frame.margins.x] = pixels[y * w + x];
	return std::make_shared<SDLImageShared>(surface.get());
}

const std::string & shownMenuColour()
{
	const std::string & preview = settings["session"]["menuColour"].String();
	return preview.empty() ? settings["general"]["menuColour"].String() : preview;
}
}

bool DmbMenuArt::isReleaseSprite(const AnimationPath & path)
{
	return boost::istarts_with(path.getName(), "SPRITES/DMBM-") || boost::istarts_with(path.getName(), "SPRITES/DMBN-");
}

std::shared_ptr<CDefFile> DmbMenuArt::releaseSprite(const AnimationPath & path)
{
	const bool neutral = boost::istarts_with(path.getName(), "SPRITES/DMBN-");
	const std::string rest = path.getName().substr(std::string("SPRITES/DMBM-").size());
	const auto dash = rest.find('-');
	if(dash == std::string::npos)
		return nullptr;
	const std::string releaseId = boost::to_lower_copy(rest.substr(0, dash));
	const std::string button = rest.substr(dash + 1);
	for(const auto & era : MenuBackgrounds::eras())
	{
		if(era.id != releaseId)
			continue;
		const auto bytes = neutral ? MenuBackgrounds::neutralSprite(era, button) : MenuBackgrounds::sprite(era, button);
		if(bytes.empty())
			return nullptr;
		auto copy = std::make_unique<ui8[]>(bytes.size());
		std::copy(bytes.begin(), bytes.end(), copy.get());
		return std::make_shared<CDefFile>(path, std::make_pair(std::move(copy), static_cast<si64>(bytes.size())));
	}
	return nullptr;
}

std::shared_ptr<ISharedImage> DmbMenuArt::chessPicture(const ImagePath & path, const DefSource & defFile)
{
	for(int tier = 0; tier < 5; ++tier)
	{
		if(path == ImagePath::builtin("DmbChessPiece" + std::to_string(tier) + ".png"))
			return cutChessPieces(defFile)[tier];
		for(int colour = 0; colour < PlayerColor::PLAYER_LIMIT_I; ++colour)
			if(path == ImagePath::builtin("DmbChessButton" + std::to_string(tier) + "_" + std::to_string(colour) + ".png"))
				return chessButton(defFile, tier, PlayerColor(colour));
	}
	return nullptr;
}

void DmbMenuArt::tint(const std::shared_ptr<ISharedImage> & image, const std::string & path, bool ofDef)
{
	const std::string & colour = shownMenuColour();
	if(colour.empty() || colour == "blue")
		return;
	const bool seatFlag = MenuTint::isSeatFlag(path);
	if(seatFlag || MenuTint::isMenuArt(path))
		if(const auto own = std::dynamic_pointer_cast<SDLImageShared>(image))
			own->tintMenuBlue(colour, ofDef ? 8 : 0, seatFlag);
}

void DmbMenuArt::tint(const std::shared_ptr<ISharedImage> & image, const ImageLocator & locator, const ImageSource & plain)
{
	if(locator.image)
	{
		tint(image, locator.image->getName(), false);
		return;
	}
	if(!locator.defFile)
		return;
	const std::string name = locator.defFile->getName();
	if(!MenuTint::isBlueSeatFlag(name))
	{
		tint(image, name, true);
		return;
	}
	// the blue flag is as blue as the leather behind it: the red flag's picture says where the leather is
	const std::string & colour = shownMenuColour();
	const auto own = std::dynamic_pointer_cast<SDLImageShared>(image);
	if(!own || colour.empty() || colour == "blue")
		return;
	ImageLocator red = locator;
	red.defFile = AnimationPath::builtin(name.substr(0, name.size() - 1) + "R");
	own->tintFlagLeather(colour, std::dynamic_pointer_cast<SDLImageShared>(plain(red)));
}
