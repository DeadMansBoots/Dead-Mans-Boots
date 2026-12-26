/*
 * GameInstance.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include <atomic>

#include "GameEngineUser.h"

class CServerHandler;
class GlobalLobbyClient;
class CPlayerInterface;
class CMapHandler;
class CMainMenu;
class MenuPreviewMaker;

VCMI_LIB_NAMESPACE_BEGIN
class INetworkHandler;
VCMI_LIB_NAMESPACE_END

/// set by the network thread when an automatic test game (--testmap) is over and the client has no window to close: the headless main loop ends on it
inline std::atomic<bool> headlessQuitRequested{false};

class GameShutdownException final : public std::exception
{
public:
	const char* what() const noexcept final
	{
		return "Game shutdown has been requested";
	}
};

class GameInstance final : boost::noncopyable, public IGameEngineUser
{
	std::unique_ptr<CServerHandler> serverInstance;
	std::unique_ptr<CMapHandler> mapInstance;
	std::shared_ptr<CMainMenu> mainMenuInstance;
	CPlayerInterface * interfaceInstance;
	std::unique_ptr<MenuPreviewMaker> menuPreviews; // DMB (S379): only in a run the launcher started for its preview pictures

	void pauseAutoSave();

public:
	GameInstance();
	~GameInstance();

	CServerHandler & server();
	CMapHandler & map();

	std::shared_ptr<CMainMenu> mainmenu();
	CPlayerInterface * interface();

	void setServerInstance(std::unique_ptr<CServerHandler> ptr);
	void setMapInstance(std::unique_ptr<CMapHandler> ptr);
	void setInterfaceInstance(CPlayerInterface * ptr);

	/// DMB (S379): draws the launcher's preview pictures into `folder`, then ends the game
	void startMenuPreviews(const boost::filesystem::path & folder);

	void onGlobalLobbyInterfaceActivated() final;
	void onUpdate() final;
	bool capturedAllEvents() final;
	void onShutdownRequested(bool askForConfirmation) final;
	void onAppPaused() final;
};

extern std::unique_ptr<GameInstance> GAME;
