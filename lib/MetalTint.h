/*
 * MetalTint.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "json/JsonNode.h"
#include "filesystem/ResourcePath.h"

#include <array>
#include <cmath>
#include <map>
#include <set>
#include <string>

/// DMB (S382, K, November 19th: "do all the metal buttons in DMB in this grain style, but remember it needs to handle any color the user wants
/// with the same affects"): one colour rule for the metal of every DMB button, the launcher's and the game's. A pixel of art keeps its lightness
/// (so the bevel, the shading and BEGIN's grain stay) and takes the colour: a hero colour through the game's own range for that player
/// (gameConfig.json settings.interface.playerColoredBackground, the numbers the game stretches its brown leather with), softened a tenth of the
/// way back to grey; silver and black as greys. "gold" (and anything unknown) is the art as it is. The launcher's tintPixel was this code.
namespace MetalTint
{
	/// the colour names a metal can take
	inline const std::array<std::string, 11> & names()
	{
		static const std::array<std::string, 11> list = {"gold", "red", "blue", "tan", "green", "orange", "purple", "teal", "pink", "silver", "black"};
		return list;
	}

	using ColourRange = std::array<float, 6>; // min r, g, b, max r, g, b

	/// the game's player colours: from its own config when it can be read, else the numbers it ships with
	inline const std::map<std::string, ColourRange> & heroRanges()
	{
		static const std::map<std::string, ColourRange> ranges = []()
		{
			std::map<std::string, ColourRange> shipped = {
				{"red",    {0.25f, 0.00f, 0.00f, 1.25f, 0.00f, 0.00f}},
				{"blue",   {0.00f, 0.00f, 0.00f, 0.45f, 1.20f, 4.50f}},
				{"tan",    {0.40f, 0.27f, 0.23f, 1.10f, 1.20f, 1.15f}},
				{"green",  {-0.27f, 0.10f, -0.27f, 0.70f, 1.70f, 0.70f}},
				{"orange", {0.47f, 0.17f, -0.27f, 1.60f, 1.20f, 0.70f}},
				{"purple", {0.12f, -0.10f, 0.25f, 1.15f, 1.20f, 2.20f}},
				{"teal",   {-0.13f, 0.23f, 0.23f, 0.90f, 1.20f, 2.20f}},
				{"pink",   {0.44f, 0.15f, 0.25f, 1.00f, 1.00f, 1.75f}},
			};
			try
			{
				const JsonNode config(JsonPath::builtin("config/gameConfig.json"));
				const JsonNode & filters = config["settings"]["interface"]["playerColoredBackground"];
				for(auto & [name, range] : shipped)
				{
					const auto & numbers = filters[name].Vector();
					if(numbers.size() == range.size())
						for(size_t i = 0; i < range.size(); ++i)
							range[i] = static_cast<float>(numbers[i].Float());
				}
			}
			catch(const std::exception &)
			{
				// the numbers above stand
			}
			return shipped;
		}();
		return ranges;
	}

	/// whether `colour` changes the art (gold and unknown names leave it as it is)
	inline bool tints(const std::string & colour)
	{
		return colour == "silver" || colour == "black" || heroRanges().count(colour) != 0;
	}

	/// one pixel of art of `lightness` (0 to 255) as `colour`, r, g, b; `weight` darkens (the launcher's dark look)
	inline std::array<int, 3> pixel(int lightness, const std::string & colour, double weight)
	{
		const double l = std::clamp(lightness, 0, 255) / 255.0;
		if(colour == "silver" || colour == "black")
		{
			// the cool tint is added after the weight, so a lifted silver does not turn blue
			const double scale = colour == "silver" ? 0.86 : 0.30;
			const std::array<double, 3> tint = colour == "silver" ? std::array<double, 3>{0, 3, 8} : std::array<double, 3>{0, 0, 2};
			std::array<int, 3> out;
			for(int c = 0; c < 3; ++c)
				out[c] = std::clamp(static_cast<int>(std::lround((l * scale * weight + tint[c] / 255.0) * 255.0)), 0, 255);
			return out;
		}
		const auto found = heroRanges().find(colour);
		if(found == heroRanges().end())
			return {lightness, lightness, lightness};
		const ColourRange & range = found->second;
		// the lightest art (a button's highlight) a little below the colour's own top, or a pale colour such as tan would turn it white;
		// softened only a tenth of the way back to grey, so the colour reads
		const double lit = l * 0.85;
		std::array<int, 3> out;
		for(int c = 0; c < 3; ++c)
		{
			const double v = (lit * (range[3 + c] - range[c]) + range[c]) * 0.9 + lit * 0.1;
			out[c] = std::clamp(static_cast<int>(std::lround(v * weight * 255.0)), 0, 255);
		}
		return out;
	}
}

/// DMB (S379; S339, K, November 19th: "the color under the gold/the outline should follow whatever background menu color the player is using. this is
/// blue by default"; S509, November 24th: "the player's main ui background color (the blue behind the omni menu and whatnot)"): the original menus' blue
/// leather in another player's colour. The game makes its coloured windows from one brown leather and a range for each player (heroRanges); the menus'
/// blue pictures are that leather in the blue range, so a pixel goes back through the blue range to the leather and out through the colour's own.
/// Gold, lettering and pictures are not blue and stay as they are; a pixel between the two goes over by how blue it is
namespace MenuTint
{
	inline std::array<int, 3> pixel(int r, int g, int b, const std::string & colour)
	{
		const auto & ranges = MetalTint::heroRanges();
		const auto wanted = ranges.find(colour);
		const double other = std::max(r * 1.25, g * 1.12);
		const double blue = std::clamp((b - other - 2.0) / (0.12 * b + 4.0), 0.0, 1.0);
		if(colour == "blue" || wanted == ranges.end() || blue <= 0.0)
			return {r, g, b};
		const auto & from = ranges.at("blue");
		const auto & to = wanted->second;
		const std::array<int, 3> own = {r, g, b};
		// the leather is never lighter than about 0.38; the light lines round the boxes and buttons are. Such a pixel is leather of that lightness with
		// white over it, and the white is put back over the new colour (without this, purple's lines came out hot pink, December 22nd)
		constexpr double LIGHTEST = 0.38;
		std::array<double, 3> leather;
		double over = 1.0;
		for(int c = 0; c < 3; ++c)
		{
			leather[c] = std::max((own[c] / 255.0 - from[c]) / (from[3 + c] - from[c]), 0.0);
			over = std::max(over, leather[c] / LIGHTEST);
		}
		double white = 0.0;
		for(int c = 0; c < 3; ++c)
		{
			leather[c] /= over;
			white += std::max(own[c] / 255.0 - (leather[c] * (from[3 + c] - from[c]) + from[c]), 0.0) / 3.0;
		}
		std::array<int, 3> out;
		for(int c = 0; c < 3; ++c)
		{
			const double tinted = std::clamp(std::clamp(leather[c] * (to[3 + c] - to[c]) + to[c], 0.0, 1.0) + white, 0.0, 1.0) * 255.0;
			out[c] = static_cast<int>(std::lround(own[c] + (tinted - own[c]) * blue));
		}
		return out;
	}

	/// the seat flags of the lobby's list (AOFLGBR.DEF and its seven sisters): each picture has the page's leather painted behind the flag
	inline bool isSeatFlag(const std::string & path)
	{
		const auto slash = path.find_last_of("/:");
		const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
		return name.size() == 7 && name.rfind("AOFLGB", 0) == 0;
	}

	/// whether a color of such a picture is the leather behind the flag, or the flag's shadow on it: the menus' blue is under 0.45 of its blue in red and
	/// under 0.62 in green, which no color of the seven other flags is. The blue flag's cloth is such a blue too: its leather goes by place
	/// (SDLImageShared::tintFlagLeather)
	inline bool isFlagLeather(int r, int g, int b)
	{
		return b >= 8 && b > r && b > g && r < 0.45 * b + 2 && g < 0.62 * b + 2;
	}

	/// the blue seat flag, and the red one, whose picture has the leather in the same places
	inline bool isBlueSeatFlag(const std::string & path)
	{
		return isSeatFlag(path) && path.back() == 'B';
	}

	/// whether a picture or button (its path without the ending, in capitals) is part of the menus' blue: the originals' lobby, random map page, campaign
	/// list and multiplayer windows; everything in a "lobby" folder, VCMI's own and a mod's (drop-down bars, tick boxes, the channel buttons); and the
	/// lobby art of VCMI Extras' Extended Lobby, which takes the place of the originals' pages under names of its own
	inline bool isMenuArt(const std::string & path)
	{
		if(path.find("LOBBY/") != std::string::npos)
			return true;
		const auto slash = path.find_last_of("/:");
		const std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
		static const std::set<std::string> whole = {"SCSELBCK", "GSELPOP1", "ADVOPTBK", "RANMAPBK", "RANMAPBK_NEW", "MUDIALOG", "MUHOTSEA", "MUPOPUP", "CAMCUST", "GSSTRIP", "CHATPLUG",
			"SCNRBSL", "SCNRBLF", "SCNRBRT", "SCNRBUP", "SCNRBDN", "SCNRMPSZ", "SLIDBUH", "SLIDBUV", "SLIDEBUH", "SLIDEBUV", "CAMCUSL", "CAMCUSM",
			"CHKBLUE", "DRDOCOBK", "HWBUT2", "LIST10BK", "LIST10SL", "LIST2BK", "RMGTTBK", "TEAMPLSL", "TIMCHEBK", "TIMERFIELD", "BL3DCVEX"};
		if(whole.count(name))
			return true;
		const auto starts = [&name](const char * with) { return name.rfind(with, 0) == 0; };
		return starts("GSPBUT") || starts("SCBUT") || starts("RANNUM") || starts("RANSIZ") || starts("RANNO") || starts("RANWEAK") || starts("RANSTRG") || starts("RANISLD")
			|| starts("RANUNDR") || starts("SCNR0") || starts("SCNR1") || starts("SCNR2") || starts("SCBT_") || starts("RANRAND") || (name.size() == 7 && starts("SC") && name.substr(4) == "BUT");
	}
}
