/*
 * CursorHardware.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */

#include "StdInc.h"
#include "CursorHardware.h"

#include "SDL_Extensions.h"
#include "SDLImageScaler.h"

#include "GameEngine.h"
#include "IScreenHandler.h"
#include "render/Colors.h"
#include "render/IRenderHandler.h"
#include "IImage.h"

#include "lib/CConfigHandler.h"

#include <SDL3/SDL_render.h>
#include <SDL3/SDL_events.h>

CursorHardware::CursorHardware():
	cursor(nullptr)
{
	SDL_HideCursor();
}

CursorHardware::~CursorHardware()
{
	for(const auto & entry : cached)
		SDL_DestroyCursor(entry.cursor);
}

void CursorHardware::setVisible(bool on)
{
	ENGINE->dispatchMainThread([on]()
	{
		if (on)
			SDL_ShowCursor();
		else
			SDL_HideCursor();
	});
}

void CursorHardware::setImage(std::shared_ptr<IImage> image, const Point & pivotOffset)
{
	ENGINE->dispatchMainThread([this, image, pivotOffset, weak = std::weak_ptr<bool>(alive)]()
	{
		if(!weak.expired())
			apply(image, pivotOffset);
	});
}

void CursorHardware::apply(const std::shared_ptr<IImage> & image, const Point & pivotOffset)
{
	const int scalingPercent = static_cast<int>(ENGINE->screenHandler().getInterfaceScalingPercentage() * settings["video"]["cursorScalingFactor"].Float());
	const int scalingFactor = ENGINE->screenHandler().getScalingFactor();
	auto found = std::find_if(cached.begin(), cached.end(), [&](const CachedCursor & entry)
	{
		return entry.image == image && entry.pivot == pivotOffset && entry.scalingPercent == scalingPercent && entry.scalingFactor == scalingFactor;
	});
	SDL_Cursor * old = nullptr;
	if(found != cached.end() && found->standIn)
	{
		old = found->cursor;
		cached.erase(found);
		found = cached.end();
	}
	if(found == cached.end())
	{
		const auto standIns = ENGINE->renderHandler().getPlaceholderDrawCount();
		SDL_Cursor * made = create(image, pivotOffset, scalingPercent);
		if(!made)
			made = std::exchange(old, nullptr);
		if(!made)
			return;
		cached.push_back({image, pivotOffset, scalingPercent, scalingFactor, made, standIns != ENGINE->renderHandler().getPlaceholderDrawCount()});
		logGlobal->debug("Hardware cursor: a new OS cursor, %d kept", static_cast<int>(cached.size()));
	}
	else
		std::rotate(found, std::next(found), cached.end());
	if(cached.back().cursor != cursor)
	{
		cursor = cached.back().cursor;
		SDL_SetCursor(cursor);
	}
	if(old)
		SDL_DestroyCursor(old);
	// the pictures not shown for longest go when more are kept than the game has cursors (an artifact being dragged brings its own); the one shown is last
	constexpr size_t keep = 64;
	while(cached.size() > keep)
	{
		SDL_DestroyCursor(cached.front().cursor);
		cached.erase(cached.begin());
	}
}

SDL_Cursor * CursorHardware::create(const std::shared_ptr<IImage> & image, const Point & pivotOffset, int cursorScalingPercent) const
{
	Point cursorDimensions = image->dimensions() * ENGINE->screenHandler().getScalingFactor();
	Point cursorDimensionsScaled = image->dimensions() * cursorScalingPercent / 100;
	Point pivotOffsetScaled = pivotOffset * cursorScalingPercent / 100;

	auto cursorSurface = CSDL_Ext::newSurface(cursorDimensions);

	CSDL_Ext::fillSurface(cursorSurface, CSDL_Ext::toSDL(Colors::TRANSPARENCY));

	image->draw(cursorSurface, Point(0,0), nullptr, ENGINE->screenHandler().getScalingFactor());

	SDLImageScaler scaler(cursorSurface);
	scaler.scaleSurface(cursorDimensionsScaled, EScalingAlgorithm::BILINEAR);
	SDL_Surface	* cursorSurfaceScaled = scaler.acquireResultSurface();

	SDL_Cursor * made = SDL_CreateColorCursor(cursorSurfaceScaled, pivotOffsetScaled.x, pivotOffsetScaled.y);

	if (!made)
		logGlobal->error("Failed to set cursor! SDL says %s", SDL_GetError());

	SDL_DestroySurface(cursorSurface);
	SDL_DestroySurface(cursorSurfaceScaled);
	return made;
}

void CursorHardware::setCursorPosition( const Point & newPos )
{
	//no-op
}

void CursorHardware::render()
{
	//no-op
}

void CursorHardware::update()
{
	//no-op
}
