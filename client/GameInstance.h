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

#include "../lib/texts/CompositeTranslator.h"

class CServerHandler;
class GlobalLobbyClient;
class CPlayerInterface;
class CMapHandler;
class CMainMenu;
class MenuPreviewMaker;
class CMainMenuConfig;
class ClientLibraries;
class ModManager;

class INetworkHandler;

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
	/// Only the overlay may compose the translator, so the concrete type stays out of reach
	friend class TranslatorOverlay;

	std::unique_ptr<ClientLibraries> librariesInstance;
	std::unique_ptr<CompositeTranslator> translatorInstance;
	std::unique_ptr<CServerHandler> serverInstance;
	std::unique_ptr<CMapHandler> mapInstance;
	std::shared_ptr<CMainMenu> mainMenuInstance;
	std::unique_ptr<CMainMenuConfig> mainMenuConfigInstance;
	CPlayerInterface * interfaceInstance;
	std::unique_ptr<MenuPreviewMaker> menuPreviews; // DMB (S379): only in a run the launcher started for its preview pictures

	void pauseAutoSave();
	/// Reloads library of the active preset if current library has other mods, keeping the active tab of the main menu
	void returnToHomeLibrary();

public:
	explicit GameInstance(std::unique_ptr<ModManager> modManager);
	~GameInstance();

	ClientLibraries & libraries();
	CServerHandler & server();
	CMapHandler & map();
	ITranslator & translator();

	/// Creates client data of current LIBRARY: audio, graphics, render handler data, dialog borders, cursor
	void createLibraryClientState();
	/// Destroys windows, main menu and client data of current LIBRARY, so another library can become current. Requires no running game
	void releaseLibraryClientState();
	/// Shows mods of current LIBRARY that failed to load
	void checkForModLoadingFailure();

	std::shared_ptr<CMainMenu> mainmenu();
	const CMainMenuConfig & mainMenuConfig();
	CPlayerInterface * interface();

	void setServerInstance(std::unique_ptr<CServerHandler> ptr);
	void setMapInstance(std::unique_ptr<CMapHandler> ptr);

	/// installs a new map handler and hands the previous one back to the caller
	std::unique_ptr<CMapHandler> swapMapInstance(std::unique_ptr<CMapHandler> ptr);

	void setInterfaceInstance(CPlayerInterface * ptr);

	/// DMB (S379): draws the launcher's preview pictures into `folder`, then ends the game
	void startMenuPreviews(const boost::filesystem::path & folder);

	void onGlobalLobbyInterfaceActivated() final;
	void onUpdate() final;
	bool capturedAllEvents() final;
	bool wantsFrameRendered() final;
	void onShutdownRequested(bool askForConfirmation) final;
	void onAppPaused() final;
};

extern std::unique_ptr<GameInstance> GAME;
