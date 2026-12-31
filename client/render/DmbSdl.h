/*
 * DmbSdl.h, part of Dead Man's Boots
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

// DMB: the few SDL calls our own drawing code makes itself (the menu's own picture files, the carved letters), under one name for both of VCMI's media backends
#ifdef VCMI_SDL3
#include <SDL3/SDL_iostream.h>
#include <SDL3/SDL_pixels.h>
#include <SDL3/SDL_surface.h>
#include <SDL3_image/SDL_image.h>
#else
#include <SDL_image.h>
#include <SDL_rwops.h>
#include <SDL_surface.h>
#endif

namespace DmbSdl
{
struct SurfaceDeleter
{
	void operator()(SDL_Surface * surface) const
	{
#ifdef VCMI_SDL3
		SDL_DestroySurface(surface);
#else
		SDL_FreeSurface(surface);
#endif
	}
};
using Surface = std::unique_ptr<SDL_Surface, SurfaceDeleter>;

inline Surface converted(SDL_Surface * source, uint32_t format)
{
	if(!source)
		return {};
#ifdef VCMI_SDL3
	return Surface(SDL_ConvertSurface(source, static_cast<SDL_PixelFormat>(format)));
#else
	return Surface(SDL_ConvertSurfaceFormat(source, format, 0));
#endif
}

/// an empty 8-bit picture with these colours, of which the first is transparent
inline Surface indexed(int width, int height, const std::array<SDL_Color, 256> & colours)
{
#ifdef VCMI_SDL3
	Surface result(SDL_CreateSurface(width, height, SDL_PIXELFORMAT_INDEX8));
	if(!result)
		return {};
	SDL_SetPaletteColors(SDL_CreateSurfacePalette(result.get()), colours.data(), 0, static_cast<int>(colours.size()));
	SDL_FillSurfaceRect(result.get(), nullptr, 0);
	SDL_SetSurfaceColorKey(result.get(), true, 0);
#else
	Surface result(SDL_CreateRGBSurface(0, width, height, 8, 0, 0, 0, 0));
	if(!result)
		return {};
	SDL_SetPaletteColors(result->format->palette, colours.data(), 0, static_cast<int>(colours.size()));
	SDL_FillRect(result.get(), nullptr, 0);
	SDL_SetColorKey(result.get(), SDL_TRUE, 0);
#endif
	return result;
}

/// a picture file's pixels in the given format; empty when it cannot be read
inline Surface loadPicture(const boost::filesystem::path & path, uint32_t format)
{
	// read here and not by SDL: a path with letters outside this PC's code page does not open there
	std::ifstream stream(path.c_str(), std::ios::binary);
	const std::vector<char> bytes((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
	if(bytes.empty())
		return {};
#ifdef VCMI_SDL3
	const Surface loaded(IMG_Load_IO(SDL_IOFromConstMem(bytes.data(), bytes.size()), true));
#else
	const Surface loaded(IMG_Load_RW(SDL_RWFromConstMem(bytes.data(), static_cast<int>(bytes.size())), 1));
#endif
	return converted(loaded.get(), format);
}
}
