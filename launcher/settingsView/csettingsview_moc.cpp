/*
 * csettingsview_moc.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "../launchertooltips.h"
#include "csettingsview_moc.h"
#include "ui_csettingsview_moc.h"

#include "mainwindow_moc.h"
#include "configeditordialog_moc.h"
#include "legacypictures.h"
#include "menupreviews.h"

#include "../modManager/cmodlistview_moc.h"
#include "../updates/UpdateChecker.h"
#include "../helper.h"
#include "../theme.h"
#include "../../vcmiqt/jsonutils.h"
#include "../languages.h"

#include <QCheckBox>
#include <QFileDialog>
#include <QDesktopServices>
#include <QFileInfo>
#include <QLineEdit>
#include <QGuiApplication>
#include <QStandardItemModel>

#include "../../lib/CConfigHandler.h"
#include "../../lib/DmbHarvest.h"
#include "../../lib/filesystem/MenuBackgrounds.h"

#if !defined(VCMI_MOBILE) || defined(VCMI_SDL3)
#ifdef VCMI_SDL3
#include <SDL3/SDL.h>
#else
#include <SDL2/SDL.h>
#endif
#endif

static QString resolutionToString(const QSize & resolution)
{
	return QString{"%1x%2"}.arg(resolution.width()).arg(resolution.height());
}

static void enableMod(const QString & name)
{
	auto * mainWindow = Helper::getMainWindow();

	assert(mainWindow);
	if (!mainWindow)
		return;

	auto * view = mainWindow->getModView();

	if (view->isModEnabled(name))
		return;

	if (view->isModAvailable(name))
	{
		mainWindow->switchToModsTab();
		view->doInstallMod(name);
	}
	else
	{
		view->enableModByName(name);
	}
}

// DMB: the AI plugins among the enabled mods, listed after VCMI's own AIs. One that cannot load (built
// for another DMB version, its library missing) is shown greyed out, with the reason as its tooltip.
static void addAIPlugins(QComboBox * comboBox, bool battle)
{
	auto * mainWindow = Helper::getMainWindow();
	if (!mainWindow || !mainWindow->getModView())
		return;

	for (const auto & plugin : mainWindow->getModView()->getAIPlugins())
	{
		if (!(battle ? plugin.battle : plugin.adventure))
			continue;
		const QString name = QString::fromStdString(plugin.name);
		if (plugin.problem.empty())
		{
			comboBox->addItem(QObject::tr("%1 (from the mod %2)").arg(name, QString::fromStdString(plugin.modID)), name);
			continue;
		}
		if (plugin.untrusted)
		{
			// DMB's mod catalog does not list this code (a new or modified version): selectable all the same, the game asks before it runs it (rule 38, K, October 18th)
			comboBox->addItem(QObject::tr("%1 (from the mod %2, not in DMB's mod catalog)").arg(name, QString::fromStdString(plugin.modID)), name);
			comboBox->setItemData(comboBox->count() - 1, QObject::tr("DMB's mod catalog does not list this AI's code (%1). It may be a custom or modified version. You can choose it: the game asks before it runs it, and you can run it anyway.")
				.arg(QString::fromStdString(plugin.problem)), Qt::ToolTipRole);
			continue;
		}
		comboBox->addItem(QObject::tr("%1 (unavailable)").arg(name), name);
		const int index = comboBox->count() - 1;
		comboBox->setItemData(index, QString::fromStdString(plugin.problem), Qt::ToolTipRole);
		if (auto * model = qobject_cast<QStandardItemModel *>(comboBox->model()))
			model->item(index)->setEnabled(false);
	}
}

static constexpr std::array cursorTypesList =
{
	"hardware",
	"software"
};

static constexpr std::array upscalingFilterTypes =
{
	"auto",
	"none",
	"xbrz2",
	"xbrz2rcas",
	"xbrz3",
	"xbrz3rcas",
	"xbrz4",
	"xbrz4rcas"
};

static constexpr std::array downscalingFilterTypes =
{
	"nearest",
	"linear",
	"best"
};

void CSettingsView::setDisplayList()
{
	// Rebuilding the list must not be interpreted as a user-selected display change.
	QSignalBlocker guard(ui->comboBoxDisplayIndex);
	QStringList list;

	for(const auto screen : QGuiApplication::screens())
		list << QString{"%1 - %2"}.arg(screen->name(), resolutionToString(screen->size()));

	ui->comboBoxDisplayIndex->clear();
	ui->comboBoxDisplayIndex->addItems(list);

	if(list.isEmpty())
		return;

	int displayIndex = settings["video"]["displayIndex"].Integer();
	if(displayIndex < 0 || displayIndex >= list.count())
	{
		displayIndex = 0;
		Settings node = settings.write["video"]["displayIndex"];
		node->Integer() = displayIndex;
	}

	ui->comboBoxDisplayIndex->setCurrentIndex(displayIndex);
	fillValidResolutionsForScreen(displayIndex);
	fillValidScalingRange();
}

void CSettingsView::setCheckbuttonState(QToolButton * button, bool checked)
{
	button->setChecked(checked);
	updateCheckbuttonText(button);
}

void CSettingsView::updateCheckbuttonText(QToolButton * button)
{
	if (button->isChecked())
		button->setText(tr("On"));
	else
		button->setText(tr("Off"));
}

void CSettingsView::fillValidCombatAILibraries(QComboBox * comboBox, QString activeAI)
{
	comboBox->blockSignals(true);
	comboBox->clear();

#ifdef ENABLE_STUPID_AI
	comboBox->addItem(tr("StupidAI (deprecated)"), "StupidAI");
#endif

#ifdef ENABLE_BATTLE_AI
	comboBox->addItem(tr("BattleAI (default, recommended)"), "BattleAI");
#endif

#ifdef ENABLE_MMAI
	comboBox->addItem(tr("MMAI"), "MMAI");
#endif

	addAIPlugins(comboBox, true);
	fillValidAnyAILibraries(comboBox, activeAI);
	comboBox->blockSignals(false);
}

void CSettingsView::fillValidAdventureAILibraries(QComboBox * comboBox, QString activeAI)
{
	comboBox->blockSignals(true);
	comboBox->clear();

#ifdef ENABLE_NULLKILLER2_AI
	comboBox->addItem(tr("Nullkiller2 (default, recommended)"), "Nullkiller2");
#endif

	addAIPlugins(comboBox, false);
	fillValidAnyAILibraries(comboBox, activeAI);
	comboBox->blockSignals(false);
}

void CSettingsView::fillValidAnyAILibraries(QComboBox * comboBox, QString activeAI)
{
	if (comboBox->count() == 0)
		comboBox->addItem(tr("EmptyAI - No valid AI libraries found!"), "EmptyAI");

	int indexToSelect = comboBox->findData(activeAI);

	if (indexToSelect == -1)
		comboBox->setCurrentIndex(0);
	else
		comboBox->setCurrentIndex(indexToSelect);
}

void CSettingsView::refreshAIChoices()
{
	fillValidAILibraries();
}

void CSettingsView::fillValidAILibraries()
{
	const auto & aiSettings = settings["ai"];

	fillValidAdventureAILibraries(ui->comboBoxAlliedPlayerAI,QString::fromStdString(aiSettings["adventureAlliedAI"].String()));
	fillValidAdventureAILibraries(ui->comboBoxEnemyPlayerAI, QString::fromStdString(aiSettings["adventureEnemyAI"].String()));
	fillValidCombatAILibraries(ui->comboBoxEnemyAI, QString::fromStdString(aiSettings["combatEnemyAI"].String()));
	fillValidCombatAILibraries(ui->comboBoxFriendlyAI, QString::fromStdString(aiSettings["combatAlliedAI"].String()));
	fillValidCombatAILibraries(ui->comboBoxNeutralAI, QString::fromStdString(aiSettings["combatNeutralAI"].String()));
}

void CSettingsView::loadSettings()
{
	ui->labelUpdateOnStartup->setVisible(UpdateChecker::isEnabled());
	ui->buttonUpdateOnStartup->setVisible(UpdateChecker::isEnabled());

#ifdef VCMI_MOBILE
	ui->comboBoxDisplayMode->hide();
	ui->labelDisplayMode->hide();

	if(!persistentStorage["gui"]["tutorialCompleted0"].Bool() && !persistentStorage["gui"]["tutorialCompleted1"].Bool())
	{
		ui->labelResetTutorialTouchscreen->hide();
		ui->pushButtonResetTutorialTouchscreen->hide();		
	}
#else
	ui->labelReservedArea->hide();
	ui->sliderReservedArea->hide();
	ui->labelRelativeCursorMode->hide();
	ui->buttonRelativeCursorMode->hide();
	ui->sliderRelativeCursorSpeed->hide();
	ui->labelRelativeCursorSpeed->hide();
	ui->buttonHapticFeedback->hide();
	ui->labelHapticFeedback->hide();
	ui->labelResetTutorialTouchscreen->hide();
	ui->pushButtonResetTutorialTouchscreen->hide();
	EDisplayMode displayMode = getDisplayMode();
	int displayModeIndex = 0;
	if(displayMode == EDisplayMode::FULLSCREEN)
		displayModeIndex = 1;
	else if(displayMode == EDisplayMode::FULLSCREEN_EXCLUSIVE)
		displayModeIndex = 2;
	ui->comboBoxDisplayMode->setCurrentIndex(displayModeIndex);
#endif
#ifndef VCMI_ANDROID
	ui->buttonHandleBackRightMouseButton->hide();
	ui->labelHandleBackRightMouseButton->hide();
#endif
	const bool hasPhysicalKeyboardSettings = Helper::hasPhysicalKeyboardSettings();
	ui->buttonPhysicalKeyboardSettings->setVisible(hasPhysicalKeyboardSettings);
	ui->labelPhysicalKeyboardSettings->setVisible(hasPhysicalKeyboardSettings);
#ifndef VCMI_IOS
	ui->labelIgnoreMuteSwitch->hide();
	ui->buttonIgnoreMuteSwitch->hide();
#endif

#ifndef ENABLE_DISCORD
	ui->labelDiscordRichPresence->hide();
	ui->buttonEnableDiscordRichPresence->hide();
#endif

	fillValidScalingRange();
	fillValidAILibraries();

	ui->buttonScalingAuto->setChecked(settings["video"]["resolution"]["scaling"].Integer() == 0);
	if (settings["video"]["resolution"]["scaling"].Integer() == 0)
		ui->spinBoxInterfaceScaling->setValue(100);
	else
		ui->spinBoxInterfaceScaling->setValue(settings["video"]["resolution"]["scaling"].Float());

	ui->spinBoxFramerateLimit->setValue(settings["video"]["targetfps"].Float());
	ui->spinBoxFramerateLimit->setDisabled(settings["video"]["vsync"].Bool());
	ui->sliderReservedArea->setValue(std::round(settings["video"]["reservedWidth"].Float() * 100));

	ui->spinBoxNetworkPort->setValue(settings["server"]["localPort"].Integer());

	ui->lineEditRepositoryDefault->setText(QString::fromStdString(settings["launcher"]["defaultRepositoryURL"].String()));
	ui->lineEditRepositoryExtra->setText(QString::fromStdString(settings["launcher"]["extraRepositoryURL"].String()));
	ui->lineEditHttpProxy->setText(QString::fromStdString(settings["launcher"]["httpProxy"].String()));

	ui->lineEditRepositoryDefault->setEnabled(settings["launcher"]["defaultRepositoryEnabled"].Bool());
	ui->lineEditRepositoryExtra->setEnabled(settings["launcher"]["extraRepositoryEnabled"].Bool());

	ui->spinBoxAutoSaveLimit->setValue(settings["general"]["autosaveCountLimit"].Integer());

	Languages::fillLanguages(ui->comboBoxLanguage, false);
	fillValidRenderers();

	// DMB: the launcher's look (theme.h), switched on the spot; its colour slots below it start from the look
	{
		const QSignalBlocker quiet(ui->comboBoxLauncherLook);
		ui->comboBoxLauncherLook->clear();
		ui->comboBoxLauncherLook->addItem(tr("Leather"), QString("leather"));
		ui->comboBoxLauncherLook->addItem(tr("Dark"), QString("dark"));
		ui->comboBoxLauncherLook->addItem(tr("System"), QString("system"));
		const int stored = ui->comboBoxLauncherLook->findData(QString::fromStdString(settings["launcher"]["theme"].String()));
		ui->comboBoxLauncherLook->setCurrentIndex(std::max(0, stored));
	}
	fillLookSlots();
	fillGameColours();

	// DMB: a stored filter this build does not list (hand-edited, or from another build) is shown as itself and kept
	// The stored value is taken by value and the box's signals are blocked: removing the current entry would otherwise select another and
	// store it through the handler, over the value this keeps
	const auto showFilter = [](QComboBox * combo, const auto & types, const std::string stored)
	{
		QSignalBlocker guard(combo);
		while(combo->count() > static_cast<int>(types.size()))
			combo->removeItem(combo->count() - 1);
		int index = vstd::find_pos(types, stored);
		if(index < 0)
		{
			combo->addItem(tr("%1 (not known to this version)").arg(QString::fromStdString(stored)), QString::fromStdString(stored)); // the stored value is the entry's data
			index = combo->count() - 1;
		}
		combo->setCurrentIndex(index);
	};
	showFilter(ui->comboBoxUpscalingFilter, upscalingFilterTypes, settings["video"]["upscalingFilter"].String());
	showFilter(ui->comboBoxDownscalingFilter, downscalingFilterTypes, settings["video"]["downscalingFilter"].String());

	ui->spinBoxUpscalingFilterSharpness->setValue(settings["video"]["upscalingFilterSharpness"].Float());
	ui->spinBoxUpscalingFilterSharpness->setEnabled(settings["video"]["upscalingFilter"].String().find("rcas") != std::string::npos);

	ui->sliderMusicVolume->setValue(settings["general"]["music"].Integer());
	ui->sliderSoundVolume->setValue(settings["general"]["sound"].Integer());
	ui->sliderRelativeCursorSpeed->setValue(settings["general"]["relativePointerSpeedMultiplier"].Integer());
	ui->sliderLongTouchDuration->setValue(settings["general"]["longTouchTimeMilliseconds"].Integer());
	ui->slideToleranceDistanceMouse->setValue(settings["input"]["mouseToleranceDistance"].Integer());
	ui->buttonHandleBackRightMouseButton->setChecked(settings["input"]["handleBackRightMouseButton"].Bool());
	ui->sliderToleranceDistanceTouch->setValue(settings["input"]["touchToleranceDistance"].Integer());
	ui->sliderToleranceDistanceController->setValue(settings["input"]["shortcutToleranceDistance"].Integer());
	ui->sliderControllerSticksSensitivity->setValue(settings["input"]["controllerAxisSpeed"].Integer());
	ui->sliderControllerSticksAcceleration->setValue(static_cast<int>(std::lround(settings["input"]["controllerAxisScale"].Float() * 100))); // rounded: 1.15 * 100 is 114.99 and truncating crept the setting down at every launch
	ui->lineEditGameLobbyHost->setText(QString::fromStdString(settings["lobby"]["hostname"].String()));
	ui->spinBoxNetworkPortLobby->setValue(settings["lobby"]["port"].Integer());
	ui->buttonVSync->setChecked(settings["video"]["vsync"].Bool());

	if (settings["video"]["fontsType"].String() == "auto")
		ui->buttonFontAuto->setChecked(true);
	else if (settings["video"]["fontsType"].String() == "original")
		ui->buttonFontOriginal->setChecked(true);
	else
		ui->buttonFontScalable->setChecked(true);

	if (settings["mods"]["validation"].String() == "off")
		ui->buttonValidationOff->setChecked(true);
	else if (settings["mods"]["validation"].String() == "basic")
		ui->buttonValidationBasic->setChecked(true);
	else
		ui->buttonValidationFull->setChecked(true);

	loadToggleButtonSettings();
	updateCategoryButtons(); // DMB: settings shown or hidden again may add or drop a category
}

void CSettingsView::loadToggleButtonSettings()
{
	setCheckbuttonState(ui->buttonShowIntro, settings["video"]["showIntro"].Bool());
	setCheckbuttonState(ui->buttonAllowPortrait, settings["video"]["allowPortrait"].Bool());
	setCheckbuttonState(ui->buttonAutoCheck, settings["launcher"]["autoCheckRepositories"].Bool());
	setCheckbuttonState(ui->buttonUpdateOnStartup, settings["launcher"]["updateOnStartup"].Bool());
	setCheckbuttonState(ui->buttonFullModExtraction, settings["launcher"]["fullModExtraction"].Bool());

	setCheckbuttonState(ui->buttonRepositoryDefault, settings["launcher"]["defaultRepositoryEnabled"].Bool());
	setCheckbuttonState(ui->buttonRepositoryExtra, settings["launcher"]["extraRepositoryEnabled"].Bool());

	setCheckbuttonState(ui->buttonIgnoreSslErrors, settings["launcher"]["ignoreSslErrors"].Bool());
	const bool autosaveEnabled = settings["general"]["saveFrequency"].Integer() > 0;
	setCheckbuttonState(ui->buttonAutoSave, autosaveEnabled);
	ui->spinBoxAutoSaveLimit->setEnabled(autosaveEnabled);

	setCheckbuttonState(ui->buttonRelativeCursorMode, settings["general"]["userRelativePointer"].Bool());
	setCheckbuttonState(ui->buttonHapticFeedback, settings["general"]["hapticFeedback"].Bool());

	setCheckbuttonState(ui->buttonHandleBackRightMouseButton, settings["input"]["handleBackRightMouseButton"].Bool());

	setCheckbuttonState(ui->buttonIgnoreMuteSwitch, settings["general"]["ignoreMuteSwitch"].Bool());

	setCheckbuttonState(ui->buttonEnableDiscordRichPresence, settings["general"]["enableDiscordRichPresence"].Bool());

	setCheckbuttonState(ui->buttonSaveBeforeVisit, settings["general"]["saveBeforeVisit"].Bool());

	std::string cursorType = settings["video"]["cursor"].String();
	int cursorTypeIndex = vstd::find_pos(cursorTypesList, cursorType);
	setCheckbuttonState(ui->buttonCursorType, cursorTypeIndex);
	ui->sliderScalingCursor->setDisabled(cursorType == "software"); // Not supported
	ui->labelScalingCursorValue->setDisabled(cursorType == "software"); // Not supported

	// DMB: rounded, as the factor the slider writes (1.15) reads back as 114.99...; truncation set 110% and wrote it back on every start
	int fontScalingPercentage = static_cast<int>(std::lround(settings["video"]["fontScalingFactor"].Float() * 100));
	ui->sliderScalingFont->setValue(fontScalingPercentage / 5);

	int cursorScalingPercentage = static_cast<int>(std::lround(settings["video"]["cursorScalingFactor"].Float() * 100));
	ui->sliderScalingCursor->setValue(cursorScalingPercentage / 5);

}

void CSettingsView::fillValidResolutions()
{
	// DMB: the display the settings name; isVisible() read false on any page not shown yet
	fillValidResolutionsForScreen(ui->comboBoxDisplayIndex->isHidden() ? 0 : ui->comboBoxDisplayIndex->currentData().toInt());
}

QSize CSettingsView::getPreferredRenderingResolution()
{
#ifndef VCMI_MOBILE
	EDisplayMode displayMode = getDisplayMode();

	if (displayMode != EDisplayMode::FULLSCREEN)
	{
		int resX = settings["video"]["resolution"]["width"].Integer();
		int resY = settings["video"]["resolution"]["height"].Integer();
		return QSize(resX, resY);
	}

#ifndef VCMI_APPLE
	// DMB: the desktop mode of the display the game opens on, in its own pixels; Qt's rounded logical geometry of the
	// primary screen was off by a pixel at fractional scaling, and was the wrong display on a second monitor.
	// Not on macOS, where SDL 2 gives the desktop mode in points (half the pixels of a Retina screen), so Qt's size times its pixel ratio stays
	const int gameDisplay = settings["video"]["displayIndex"].Integer();
	SDL_Init(SDL_INIT_VIDEO);
	QSize desktop;
#ifdef VCMI_SDL3
	int displayCount = 0;
	SDL_DisplayID * displays = SDL_GetDisplays(&displayCount);
	if(displays && gameDisplay >= 0 && gameDisplay < displayCount)
	{
		if(const SDL_DisplayMode * mode = SDL_GetDesktopDisplayMode(displays[gameDisplay]))
			desktop = QSize(qRound(mode->w * mode->pixel_density), qRound(mode->h * mode->pixel_density));
	}
	SDL_free(displays);
#else
	SDL_DisplayMode mode;
	if(SDL_GetDesktopDisplayMode(gameDisplay, &mode) == 0)
		desktop = QSize(mode.w, mode.h);
#endif
	const QString error = desktop.isValid() ? QString() : QString::fromUtf8(SDL_GetError());
	SDL_Quit();
	if(desktop.isValid())
		return desktop;
	logGlobal->warn("Desktop mode of display %d is not known (%s); the screen's size as Qt sees it is shown", gameDisplay, error.toStdString());
#endif
#endif

	const auto screens = QGuiApplication::screens();
	int displayIndex = settings["video"]["displayIndex"].Integer();

	if(displayIndex >= 0 && displayIndex < screens.size())
		return screens[displayIndex]->geometry().size() * screens[displayIndex]->devicePixelRatio();

	return QApplication::primaryScreen()->geometry().size() * QApplication::primaryScreen()->devicePixelRatio();
}

void CSettingsView::fillValidScalingRange()
{
	//FIXME: this code is copy of ScreenHandler::getSupportedScalingRange

	// H3 resolution, any resolution smaller than that is not correctly supported
	static const QSize minResolution = {800, 600};
	// arbitrary limit on *downscaling*. Allow some downscaling, if requested by user. Should be generally limited to 100+ for all but few devices
	static const double minimalScaling = 50;

	QSize renderResolution = getPreferredRenderingResolution();
	double maximalScalingWidth = 100.0 * renderResolution.width() / minResolution.width();
	double maximalScalingHeight = 100.0 * renderResolution.height() / minResolution.height();
	double maximalScaling = std::min(maximalScalingWidth, maximalScalingHeight);

	ui->spinBoxInterfaceScaling->setRange(minimalScaling, maximalScaling);
}

#if !defined(VCMI_MOBILE) || defined(VCMI_SDL3)

static QStringList getAvailableRenderingDrivers()
{
	// SDL3 lists the compiled-in render drivers without an initialized video subsystem,
	// which matters on mobile where the launcher shares its process with the client
#ifndef VCMI_SDL3
	SDL_InitSubSystem(SDL_INIT_VIDEO);
#endif
	QStringList result;

	result += QString(); // empty value for autoselection

	int driversCount = SDL_GetNumRenderDrivers();

	for(int it = 0; it < driversCount; it++)
	{
#ifdef VCMI_SDL3
		const char * driver = SDL_GetRenderDriver(it);

		// "vulkan" is not stable enough to use, and "gpu" holds on to every rendering operation
		// queued into a render target until a present, which the map cache fills thousands of
		// at a time - https://github.com/libsdl-org/SDL/issues/15799
		const bool usable = driver != nullptr
			&& QLatin1String(driver) != QLatin1String("vulkan")
			&& QLatin1String(driver) != QLatin1String("gpu");

		if (usable)
			result += QString::fromLatin1(driver);
#else
		SDL_RendererInfo info;
		if (SDL_GetRenderDriverInfo(it, &info) == 0)
			result += QString::fromLatin1(info.name);
#endif
	}

#ifndef VCMI_SDL3
	SDL_QuitSubSystem(SDL_INIT_VIDEO);
#endif
	return result;
}

void CSettingsView::fillValidRenderers()
{
	QSignalBlocker guard(ui->comboBoxRendererType); // avoid saving wrong renderer after adding first item from the list

	ui->comboBoxRendererType->clear();

	auto driversList = getAvailableRenderingDrivers();
	ui->comboBoxRendererType->addItems(driversList);

	std::string rendererName = settings["video"]["driver"].String();

	int index = ui->comboBoxRendererType->findText(QString::fromStdString(rendererName));
	ui->comboBoxRendererType->setCurrentIndex(index);
}
#else
void CSettingsView::fillValidRenderers()
{
	// SDL2 renderer selection is untested on mobile platforms
	ui->comboBoxRendererType->hide();
	ui->labelRendererType->hide();
}
#endif

#ifndef VCMI_MOBILE

static QVector<QSize> findAvailableResolutions(int displayIndex)
{
	// Ugly workaround since we don't actually need SDL in Launcher
	// However Qt at the moment provides no way to query list of available resolutions
	QVector<QSize> result;
	SDL_InitSubSystem(SDL_INIT_VIDEO);

#ifdef VCMI_SDL3
	// SDL3 identifies displays by opaque ID's while our settings store a plain index
	int displaysCount = 0;
	SDL_DisplayID * displays = SDL_GetDisplays(&displaysCount);
	SDL_DisplayID displayID = (displays && displayIndex >= 0 && displayIndex < displaysCount) ? displays[displayIndex] : SDL_GetPrimaryDisplay();
	SDL_free(displays);

	int modesCount = 0;
	SDL_DisplayMode ** modes = SDL_GetFullscreenDisplayModes(displayID, &modesCount);

	for (int i = 0; modes && i < modesCount; ++i)
		result.push_back(QSize(modes[i]->w, modes[i]->h));

	SDL_free(modes);
#else
	int modesCount = SDL_GetNumDisplayModes(displayIndex);

	for (int i = 0; i < modesCount; ++i)
	{
		SDL_DisplayMode mode;
		if (SDL_GetDisplayMode(displayIndex, i, &mode) != 0)
			continue;

		QSize resolution(mode.w, mode.h);

		result.push_back(resolution);
	}
#endif

	std::ranges::sort(result, [](const auto & left, const auto & right)
	{
		return left.height() * left.width() < right.height() * right.width();
	});

	result.erase(std::ranges::unique(result).end(), result.end());

	SDL_QuitSubSystem(SDL_INIT_VIDEO);

	return result;
}

void CSettingsView::fillValidResolutionsForScreen(int screenIndex)
{
	QSignalBlocker guard(ui->comboBoxResolution); // avoid saving wrong resolution after adding first item from the list

	ui->comboBoxResolution->clear();

	EDisplayMode displayMode = getDisplayMode();

	int resX = settings["video"]["resolution"]["width"].Integer();
	int resY = settings["video"]["resolution"]["height"].Integer();
	QSize currentRes(resX, resY);

	if (displayMode != EDisplayMode::FULLSCREEN)
	{
		QVector<QSize> resolutions = findAvailableResolutions(screenIndex);

		// Windowed mode allows custom resolutions, but only while they still fit on
		// the selected display. This prevents stale 4K TV resolutions from keeping
		// oversized scaling ranges after switching to a smaller monitor.
		const auto screens = QGuiApplication::screens();
		QSize desktopResolution;
		if(screenIndex >= 0 && screenIndex < screens.size())
			desktopResolution = screens[screenIndex]->availableGeometry().size() * screens[screenIndex]->devicePixelRatio();

		bool currentWindowedResolutionFits = displayMode == EDisplayMode::WINDOWED && desktopResolution.isValid() && currentRes.width() <= desktopResolution.width() && currentRes.height() <= desktopResolution.height();

		if(currentWindowedResolutionFits && !resolutions.contains(currentRes))
			resolutions.append(currentRes);

		for(const auto & entry : resolutions)
			ui->comboBoxResolution->addItem(resolutionToString(entry));
	}
	else
	{
		ui->comboBoxResolution->addItem(resolutionToString(getPreferredRenderingResolution()));
	}
	ui->comboBoxResolution->setEnabled(ui->comboBoxResolution->count() > 1);

	int resIndex = ui->comboBoxResolution->findText(resolutionToString({resX, resY}));
	ui->comboBoxResolution->setCurrentIndex(resIndex);

	// if selected resolution no longer exists, force update value to the largest (last) resolution
	if(resIndex == -1 && ui->comboBoxResolution->count() > 0)
	{
		ui->comboBoxResolution->setCurrentIndex(ui->comboBoxResolution->count() - 1);

		// Fullscreen uses desktop resolution only for display purposes.
		// Persist fallback resolution only for modes where this setting is selectable.
		if(displayMode != EDisplayMode::FULLSCREEN)
		{
			QStringList selectedResolution = ui->comboBoxResolution->currentText().split("x");

			Settings node = settings.write["video"]["resolution"];
			node["width"].Integer() = selectedResolution[0].toInt();
			node["height"].Integer() = selectedResolution[1].toInt();
		}
	}
}
#else
void CSettingsView::fillValidResolutionsForScreen(int screenIndex)
{
	// resolutions are not selectable on mobile platforms
	ui->comboBoxResolution->hide();
	ui->labelResolution->hide();
}
#endif

CSettingsView::CSettingsView(QWidget * parent)
	: QWidget(parent), ui(new Ui::CSettingsView)
{
	ui->setupUi(this);
	LauncherTooltips::apply(this, "csettingsview_moc.ui");
	Helper::enableScrollBySwiping(ui->settingsScrollArea);

	loadSettings();
	buildCategoryPages();
}

void CSettingsView::buildCategoryPages()
{
	QGridLayout * grid = ui->gridLayout;
	const std::vector<QLabel *> headers = { ui->labelGeneral, ui->labelVideo, ui->labelAudio, ui->labelInputMouse,
		ui->labelInputMouse_2, ui->labelInputMouse_3, ui->labelArtificialIntelligence, ui->labelNetwork, ui->labelMiscellaneous };
	std::map<int, QLabel *> starts; // a header's row, in the grid's order
	for(auto * header : headers)
	{
		const int index = grid->indexOf(header);
		if(index < 0)
			continue;
		int row = 0, column = 0, rowSpan = 0, columnSpan = 0;
		grid->getItemPosition(index, &row, &column, &rowSpan, &columnSpan);
		starts[row] = header;
	}
	if(starts.empty())
		return;

	// every cell of the long grid, taken out with where it was
	struct Cell
	{
		QLayoutItem * item;
		int row, column, rowSpan, columnSpan;
	};
	std::vector<Cell> cells;
	while(grid->count() > 0)
	{
		Cell cell{nullptr, 0, 0, 0, 0};
		grid->getItemPosition(0, &cell.row, &cell.column, &cell.rowSpan, &cell.columnSpan);
		cell.item = grid->takeAt(0);
		cells.push_back(cell);
	}

	// DMB: a dropdown for each colour slot of the look, the rows under Launcher Look (row 2): everything below moves down to make room
	{
		const struct { const char * slot; const char * text; } slotRows[] = {
			{"background", QT_TR_NOOP("Background")}, {"partitions", QT_TR_NOOP("Partitions")},
			{"primary", QT_TR_NOOP("Primary buttons")}, {"secondary", QT_TR_NOOP("Secondary buttons")} };
		constexpr int added = 11; // the four slots, the main menu background, the loading screen, the legacy pictures button, the keep-running, building-info, crash-report and seat-colour (S437) toggles
		constexpr int firstFree = 3;
		std::map<int, QLabel *> moved;
		for(auto & [row, header] : starts)
			moved[row >= firstFree ? row + added : row] = header;
		starts = moved;
		for(auto & cell : cells)
			if(cell.row >= firstFree)
				cell.row += added;
		int row = firstFree;
		for(const auto & entry : slotRows)
		{
			auto * label = new QLabel(tr(entry.text), this);
			auto * combo = new QComboBox(this);
			combo->setObjectName(QString("comboBoxLook_") + entry.slot);
			cells.push_back({new QWidgetItem(label), row, 0, 1, 1});
			cells.push_back({new QWidgetItem(combo), row, 1, 1, 5});
			lookSlotRows.push_back({entry.slot, combo});
			connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [combo, slot = std::string(entry.slot)](int index)
			{
				{
					Settings node = settings.write["launcher"]["look"][slot];
					node->String() = combo->itemData(index).toString().toStdString();
				}
				LauncherTheme::apply();
			});
			++row;
		}
		fillLookSlots();

		auto * menuLabel = new QLabel(tr("Main menu background"), this);
		menuBackgroundCombo = new QComboBox(this);
		menuBackgroundCombo->setObjectName("comboBoxMainMenuBackground");
		cells.push_back({new QWidgetItem(menuLabel), row, 0, 1, 1});
		cells.push_back({new QWidgetItem(menuBackgroundCombo), row, 1, 1, 5});
		connect(menuBackgroundCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index)
		{
			Settings node = settings.write["general"]["mainMenuBackground"];
			node->String() = menuBackgroundCombo->itemData(index).toString().toStdString();
		});
		fillMenuBackgrounds();

		auto * loadingLabel = new QLabel(tr("Loading screen"), this);
		loadingScreenCombo = new QComboBox(this);
		loadingScreenCombo->setObjectName("comboBoxLoadingScreen");
		cells.push_back({new QWidgetItem(loadingLabel), row + 1, 0, 1, 1});
		cells.push_back({new QWidgetItem(loadingScreenCombo), row + 1, 1, 1, 5});
		connect(loadingScreenCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int index)
		{
			Settings node = settings.write["general"]["loadingScreen"];
			node->String() = loadingScreenCombo->itemData(index).toString().toStdString();
		});
		fillLoadingScreens();

		// DMB: one button for the original menu pictures and loading screens (LegacyPicturesWorker)
		auto * legacyLabel = new QLabel(tr("Legacy menu themes and load screens"), this);
		auto * legacyButton = new QPushButton(tr("Get legacy menu themes and load screens"), this);
		legacyButton->setObjectName("buttonGetLegacyPictures");
		cells.push_back({new QWidgetItem(legacyLabel), row + 2, 0, 1, 1});
		cells.push_back({new QWidgetItem(legacyButton), row + 2, 1, 1, 5});
		// K, October 6th: "we should add a system for our project to track the state of the users latest image acquisition/sharpening pipeline run,
		// that way if we make any changes, we can mark the button as 'pending updates ready for you - rerun the acquisition' or something more
		// intuitive and concise". The last run's pipeline version and date are in LegacyPictures\index.json (MenuBackgrounds::lastPicturesRun);
		// when that is not the launcher's current version, or a set exists with no record, the button says an update is ready, and the game does
		// not use the old set until it has been made again
		auto showLegacyState = [legacyButton]()
		{
			const auto run = MenuBackgrounds::lastPicturesRun();
			const bool oldSetWithoutRecord = !run.present && QDir(pathToQString(MenuBackgrounds::dropInFolder()) + "/Upscaled").exists();
			const QString plainText = tr("Get legacy menu themes and load screens");
			if((run.present && run.pipeline != MenuBackgrounds::PICTURES_PIPELINE_VERSION) || oldSetWithoutRecord)
			{
				legacyButton->setText(tr("Update ready for your menu themes and load screens"));
				legacyButton->setToolTip(run.present
					? tr("The pictures you made on %1 are from an older version of the pictures step (%2, now %3). The game does not show them until you press this button again.")
						.arg(QString::fromStdString(run.finished).left(10)).arg(run.pipeline).arg(MenuBackgrounds::PICTURES_PIPELINE_VERSION)
					: tr("The pictures you made were made before the launcher kept a record of them. The game does not show them until you press this button again."));
			}
			else
			{
				legacyButton->setText(plainText);
				legacyButton->setToolTip(run.present
					? tr("Up to date: your pictures were made on %1.").arg(QString::fromStdString(run.finished).left(10))
					: QString());
			}
		};
		showLegacyState();
		connect(legacyButton, &QPushButton::clicked, this, [this, showLegacyState]()
		{
			LegacyPicturesDialog dialog(this);
			connect(&dialog, &LegacyPicturesDialog::picturesReady, this, [this](bool)
			{
				fillMenuBackgrounds();
				fillLoadingScreens();
			});
			dialog.exec();
			showLegacyState();
		});

		// K, October 6th: a setting for the launcher's behaviour, an on/off toggle "Keep Dead Man's Boots Launcher running when you launch the
		// game". Off is how it always was: the launcher closes once the game has started
		auto * keepLabel = new QLabel(tr("Keep Dead Man's Boots Launcher running when you launch the game"), this);
		keepLabel->setWordWrap(true);
		auto * keepButton = new QToolButton(this);
		keepButton->setObjectName("buttonKeepLauncherRunning");
		keepButton->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
		keepButton->setCheckable(true);
		setCheckbuttonState(keepButton, settings["launcher"]["keepRunning"].Bool());
		cells.push_back({new QWidgetItem(keepLabel), row + 3, 0, 1, 1});
		cells.push_back({new QWidgetItem(keepButton), row + 3, 1, 1, 5});
		connect(keepButton, &QToolButton::toggled, this, [this, keepButton](bool value)
		{
			Settings node = settings.write["launcher"]["keepRunning"];
			node->Bool() = value;
			updateCheckbuttonText(keepButton);
		});

		// K, October 8th: a building's pop-up on the adventure map says what the building does, who guards it, the prize and the threat to the selected
		// hero; on by default, and this switch gives the pop-up its old wording
		auto * infoLabel = new QLabel(tr("Adventure map buildings: pop-ups say what they do, their guards and prize"), this);
		infoLabel->setWordWrap(true);
		auto * infoButton = new QToolButton(this);
		infoButton->setObjectName("buttonBuildingInfo");
		infoButton->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
		infoButton->setCheckable(true);
		setCheckbuttonState(infoButton, settings["general"]["buildingInfo"].Bool());
		cells.push_back({new QWidgetItem(infoLabel), row + 4, 0, 1, 1});
		cells.push_back({new QWidgetItem(infoButton), row + 4, 1, 1, 5});
		connect(infoButton, &QToolButton::toggled, this, [this, infoButton](bool value)
		{
			Settings node = settings.write["general"]["buildingInfo"];
			node->Bool() = value;
			updateCheckbuttonText(infoButton);
		});

		// K, October 10th: crash reports are sent by the launcher by itself in the early beta (logs, settings, the Mods listing and the crash file, with the
		// Windows user name and computer name removed); this is the one switch that turns it off
		auto * crashLabel = new QLabel(tr("Send crash reports to the developers automatically"), this);
		crashLabel->setWordWrap(true);
		auto * crashButton = new QToolButton(this);
		crashButton->setObjectName("buttonSendCrashReports");
		crashButton->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
		crashButton->setCheckable(true);
		// shows what the game will do: a stored "true" the player never answered (an earlier beta's default) reads Off until the question is answered
		setCheckbuttonState(crashButton, settings["launcher"]["sendCrashReports"].Bool() && settings["launcher"]["crashReportsAsked"].Bool());
		cells.push_back({new QWidgetItem(crashLabel), row + 5, 0, 1, 1});
		cells.push_back({new QWidgetItem(crashButton), row + 5, 1, 1, 5});
		connect(crashButton, &QToolButton::toggled, this, [this, crashButton](bool value)
		{
			Settings node = settings.write["launcher"]["sendCrashReports"];
			node->Bool() = value;
			Settings asked = settings.write["launcher"]["crashReportsAsked"]; // pressing the switch is an answer: the launcher's question is not asked after it
			asked->Bool() = true;
			updateCheckbuttonText(crashButton);
		});

		// S437 (K, November 21st: "YOU GUYS JUST SMASHED THE SEAT WINDOWS IN THE PLAYER'S COLOR IN THERE, AND IT DOESNT EVEN FIT....THAT OPTION
		// NEEDS TO BE IN DMB"): S302's switch lives here, with DMB's own options, not in the game's General settings. It writes lobby.seatColourWindows
		// in the settings file the game shares, and the game reads it each time a seat window opens
		auto * seatLabel = new QLabel(tr("Seat windows in the player's colour"), this);
		seatLabel->setWordWrap(true);
		auto * seatButton = new QToolButton(this);
		seatButton->setObjectName("buttonSeatColourWindows");
		seatButton->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
		seatButton->setCheckable(true);
		setCheckbuttonState(seatButton, settings["lobby"]["seatColourWindows"].Bool());
		cells.push_back({new QWidgetItem(seatLabel), row + 6, 0, 1, 1});
		cells.push_back({new QWidgetItem(seatButton), row + 6, 1, 1, 5});
		connect(seatButton, &QToolButton::toggled, this, [this, seatButton](bool value)
		{
			Settings node = settings.write["lobby"]["seatColourWindows"];
			node->Bool() = value;
			updateCheckbuttonText(seatButton);
		});
	}

	// DMB (S735, K, December 22nd: "should also be a menu before you enter the ui editor itself in the launcher so you can just set the universal colors,
	// similar to how the launcher works, or they can go in and see how each color changes each page"): the game's own two colors, a category right after the
	// launcher's own look (General). A choice is stored at once, as the launcher's are; the button opens the preview window (S734, MenuPreviewDialog)
	{
		const int first = std::next(starts.begin())->first;
		constexpr int added = 5;
		std::map<int, QLabel *> moved;
		for(auto & [row, header] : starts)
			moved[row >= first ? row + added : row] = header;
		starts = moved;
		for(auto & cell : cells)
			if(cell.row >= first)
				cell.row += added;

		auto * header = new QLabel(tr("Game Colors"), this);
		header->setObjectName("labelGameColors");
		header->setFont(ui->labelMiscellaneous->font());
		header->setMargin(ui->labelMiscellaneous->margin());
		cells.push_back({new QWidgetItem(header), first, 0, 1, 1});
		starts[first] = header;

		menuColourCombo = new QComboBox(this);
		menuColourCombo->setObjectName("comboBoxMenuColour");
		metalColourCombo = new QComboBox(this);
		metalColourCombo->setObjectName("comboBoxMetalColour");
		auto * intro = new QLabel(tr("The colors of every menu in the game. The launcher's own colors are on the General page."), this);
		intro->setWordWrap(true);
		cells.push_back({new QWidgetItem(intro), first + 1, 0, 1, 6});
		cells.push_back({new QWidgetItem(new QLabel(tr("Menu color: the menus' background and the buttons on it"), this)), first + 2, 0, 1, 1});
		cells.push_back({new QWidgetItem(menuColourCombo), first + 2, 1, 1, 5});
		cells.push_back({new QWidgetItem(new QLabel(tr("Metal color: the buttons Dead Man's Boots adds (the game's own stay gold)"), this)), first + 3, 0, 1, 1});
		cells.push_back({new QWidgetItem(metalColourCombo), first + 3, 1, 1, 5});
		auto * previewButton = new QPushButton(tr("Preview Each Menu"), this);
		previewButton->setObjectName("buttonPreviewMenus");
		cells.push_back({new QWidgetItem(new QLabel(tr("See what the colors change on each menu"), this)), first + 4, 0, 1, 1});
		cells.push_back({new QWidgetItem(previewButton), first + 4, 1, 1, 5});
		menuColourCombo->setToolTip(tr("The color of the game's menus outside a game. Blue is the game's own."));
		metalColourCombo->setToolTip(tr("The color of the metal buttons Dead Man's Boots adds to the game."));
		previewButton->setToolTip(tr("Look at each menu of the game in the colors you choose."));
		fillGameColours();
		for(auto * combo : {menuColourCombo, metalColourCombo})
			connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int)
			{
				MenuColourLists::store(menuColourCombo->currentData().toString(), metalColourCombo->currentData().toString());
			});
		connect(previewButton, &QPushButton::clicked, this, [this]()
		{
			MenuPreviewDialog dialog(this);
			connect(&dialog, &MenuPreviewDialog::applied, this, [this]() { fillGameColours(); });
			dialog.exec();
		});
	}

	// DMB (S093): the gameplay data framework, a category of its own after the others. K, November 7th: "a switch that gets turned on in DMB for data
	// acquisition for various outputs", "a checkbox for each of the criteria ... maybe a scroll panel that's hidden unless you open it?", "the output path
	// url should be configurable, and you should be able to set it"; November 10th: "switch on whatever you need", "yes, output folder on pc"
	{
		int last = 0;
		for(const auto & cell : cells)
			last = std::max(last, cell.row + cell.rowSpan - 1);
		const int first = last + 1;
		auto * header = new QLabel(tr("Gameplay Data"), this);
		header->setObjectName("labelGameplayData");
		header->setFont(ui->labelMiscellaneous->font());
		header->setMargin(ui->labelMiscellaneous->margin());
		cells.push_back({new QWidgetItem(header), first, 0, 1, 1});
		starts[first] = header;

		auto * switchLabel = new QLabel(tr("Record gameplay data on this PC (every game gets a folder of its own; nothing is sent anywhere)"), this);
		switchLabel->setWordWrap(true);
		auto * switchButton = new QToolButton(this);
		switchButton->setObjectName("buttonHarvestEnabled");
		switchButton->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
		switchButton->setCheckable(true);
		setCheckbuttonState(switchButton, Harvest::switchedOn());
		cells.push_back({new QWidgetItem(switchLabel), first + 1, 0, 1, 1});
		cells.push_back({new QWidgetItem(switchButton), first + 1, 1, 1, 5});
		connect(switchButton, &QToolButton::toggled, this, [this, switchButton](bool value)
		{
			Settings node = settings.write["general"]["harvest"]["enabled"];
			node->Bool() = value;
			updateCheckbuttonText(switchButton);
		});

		auto * folderLabel = new QLabel(tr("Output folder"), this);
		auto * folderField = new QLineEdit(this);
		folderField->setObjectName("lineEditHarvestFolder");
		folderField->setReadOnly(true);
		folderField->setText(QString::fromStdString(Harvest::outputFolder().string()));
		auto * folderButton = new QPushButton(tr("Choose Folder"), this);
		folderButton->setObjectName("buttonHarvestFolder");
		cells.push_back({new QWidgetItem(folderLabel), first + 2, 0, 1, 1});
		cells.push_back({new QWidgetItem(folderField), first + 2, 1, 1, 4});
		cells.push_back({new QWidgetItem(folderButton), first + 2, 5, 1, 1});
		connect(folderButton, &QPushButton::clicked, this, [this, folderField]()
		{
			const QString chosen = QFileDialog::getExistingDirectory(this, tr("Where gameplay data goes"), folderField->text());
			if(chosen.isEmpty())
				return;
			Settings node = settings.write["general"]["harvest"]["folder"];
			node->String() = QDir::toNativeSeparators(chosen).toStdString();
			folderField->setText(QString::fromStdString(Harvest::outputFolder().string()));
		});

		auto * listLabel = new QLabel(tr("What is recorded"), this);
		auto * listButton = new QToolButton(this);
		listButton->setObjectName("buttonHarvestExporters");
		listButton->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
		listButton->setCheckable(true);
		listButton->setText(tr("Show the List"));
		auto * listArea = new QScrollArea(this);
		listArea->setObjectName("scrollHarvestExporters");
		listArea->setWidgetResizable(true);
		listArea->setMaximumHeight(240);
		auto * listPage = new QWidget(listArea);
		auto * listLayout = new QVBoxLayout(listPage);
		for(const auto & exporter : Harvest::get().exporters())
		{
			auto * box = new QCheckBox(QString::fromStdString(exporter->name() + ": " + exporter->description()), listPage);
			box->setObjectName(QString::fromStdString("checkBoxHarvest_" + exporter->id()));
			box->setChecked(Harvest::ticked(*exporter));
			listLayout->addWidget(box);
			connect(box, &QCheckBox::toggled, this, [id = exporter->id()](bool value)
			{
				Settings node = settings.write["general"]["harvest"]["exporters"][id];
				node->Bool() = value;
			});
		}
		listLayout->addStretch(1);
		listArea->setWidget(listPage);
		listArea->setVisible(false);
		cells.push_back({new QWidgetItem(listLabel), first + 3, 0, 1, 1});
		cells.push_back({new QWidgetItem(listButton), first + 3, 1, 1, 5});
		cells.push_back({new QWidgetItem(listArea), first + 4, 0, 1, 6});
		connect(listButton, &QToolButton::toggled, this, [listButton, listArea](bool open)
		{
			listArea->setVisible(open);
			listButton->setText(open ? tr("Hide the List") : tr("Show the List"));
		});
	}

	auto * bar = new QWidget(this);
	bar->setObjectName("dmbSettingsCategories");
	bar->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
	auto * barLayout = new QVBoxLayout(bar);
	barLayout->setContentsMargins(6, 6, 0, 6);
	barLayout->setSpacing(3);

	auto * panel = new QFrame(this);
	panel->setObjectName("dmbSettingsPanel");
	auto * panelLayout = new QVBoxLayout(panel);
	panelLayout->setContentsMargins(4, 4, 4, 4);
	categoryPages = new QStackedWidget(panel);
	panelLayout->addWidget(categoryPages);

	for(auto start = starts.begin(); start != starts.end(); ++start)
	{
		const int first = start->first;
		const int end = std::next(start) == starts.end() ? std::numeric_limits<int>::max() : std::next(start)->first;

		auto * page = new QWidget();
		auto * pageGrid = new QGridLayout(page);
		for(int column = 0; column < grid->columnCount(); ++column)
			pageGrid->setColumnStretch(column, grid->columnStretch(column));
		pageGrid->setHorizontalSpacing(grid->horizontalSpacing());
		pageGrid->setVerticalSpacing(grid->verticalSpacing());

		SettingsCategory category{start->second, nullptr, {}};
		int lastRow = 0;
		for(auto & cell : cells)
		{
			if(!cell.item || cell.row < first || cell.row >= end)
				continue;
			if(QWidget * widget = cell.item->widget())
			{
				// a row's label wraps where its column is short, instead of being cut by the button beside it
				if(auto * label = qobject_cast<QLabel *>(widget); label && cell.column == 0 && widget != start->second)
					label->setWordWrap(true);
				// addWidget, which moves the widget onto the page as well (addItem would leave it where
				// it was); one the code hid stays hidden
				pageGrid->addWidget(widget, cell.row - first, cell.column, cell.rowSpan, cell.columnSpan, cell.item->alignment());
				delete cell.item;
				if(widget != start->second)
					category.widgets.push_back(widget);
			}
			else
				pageGrid->addItem(cell.item, cell.row - first, cell.column, cell.rowSpan, cell.columnSpan);
			lastRow = std::max(lastRow, cell.row - first + cell.rowSpan - 1);
			cell.item = nullptr;
		}
		pageGrid->setRowStretch(lastRow + 1, 1); // the settings at the top, the room below them
		start->second->setProperty("dmbSettingsTitle", true); // the header titles its page

		auto * scroll = new QScrollArea();
		scroll->setWidgetResizable(true);
		scroll->setFrameShape(QFrame::NoFrame);
		// K, October 18th: a page wider than its window (a larger system text size, a narrow window) was cut at the right edge with
		// nothing to show it; it scrolls sideways now, and only then
		scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
		scroll->setWidget(page);
		Helper::enableScrollBySwiping(scroll);
		const int index = categoryPages->addWidget(scroll);

		category.button = new QPushButton(start->second->text(), bar);
		category.button->setCheckable(true);
		connect(category.button, &QPushButton::clicked, this, [this, index]()
		{
			categoryPages->setCurrentIndex(index);
			updateCategoryButtons();
		});
		barLayout->addWidget(category.button);
		categories.push_back(category);
	}
	// Qt sizes the bar to whichever category name is widest in its own, plain font (General fits
	// easily; Artificial Intelligence does not once carved: K, September 28th, live testing, found
	// carving landing on some category buttons and not others in the very same list under the very
	// same look). The carved-gold word is the game's own bitmap font, not Qt's, and wider per letter;
	// reserve room for the widest one now, so every button here is wide enough once carving turns on,
	// whichever look that ends up being and whichever category name turns out longest.
	int widestCarved = 0;
	for(const auto & category : categories)
		widestCarved = std::max(widestCarved, LauncherTheme::minimumCarvedButtonWidth(category.button->text()));
	if(widestCarved > 0)
	{
		const QMargins barMargins = barLayout->contentsMargins();
		categoryBar = bar;
		categoryBarWidth = widestCarved + barMargins.left() + barMargins.right();
		fitCategoryBar();
	}
	barLayout->addStretch(1);
	// the grid held nothing above its first header; a cell there would stay out of sight
	for(auto & cell : cells)
		delete cell.item;

	ui->settingsScrollArea->hide();
	ui->horizontalLayout->insertWidget(0, bar);
	ui->horizontalLayout->insertWidget(1, panel, 1);
	updateCategoryButtons();
}

void CSettingsView::updateCategoryButtons()
{
	if(!categoryPages)
		return;
	int current = categoryPages->currentIndex();
	for(auto & category : categories)
	{
		const bool shown = std::any_of(category.widgets.begin(), category.widgets.end(), [](QWidget * widget) { return !widget->isHidden(); });
		category.button->setVisible(shown);
		LauncherTheme::setButtonText(category.button, category.header->text());
	}
	if(current < 0 || current >= static_cast<int>(categories.size()) || categories[current].button->isHidden())
	{
		const auto found = std::find_if(categories.begin(), categories.end(), [](const SettingsCategory & category) { return !category.button->isHidden(); });
		current = found == categories.end() ? 0 : static_cast<int>(found - categories.begin());
	}
	categoryPages->setCurrentIndex(current);
	for(size_t i = 0; i < categories.size(); ++i)
		categories[i].button->setChecked(static_cast<int>(i) == current);
}

CSettingsView::~CSettingsView()
{
	delete ui;
}

void CSettingsView::on_comboBoxResolution_currentTextChanged(const QString & arg1)
{
	QStringList list = arg1.split("x");

	Settings node = settings.write["video"]["resolution"];
	node["width"].Integer() = list[0].toInt();
	node["height"].Integer() = list[1].toInt();

	fillValidResolutions();
	fillValidScalingRange();
}

void CSettingsView::on_comboBoxDisplayMode_currentIndexChanged(int index)
{
	EDisplayMode displayMode = EDisplayMode::WINDOWED;
	if(index == 1)
		displayMode = EDisplayMode::FULLSCREEN;
	else if(index == 2)
		displayMode = EDisplayMode::FULLSCREEN_EXCLUSIVE;
	setDisplayMode(displayMode);

	fillValidResolutions();
	fillValidScalingRange();
}

void CSettingsView::on_buttonAutoCheck_toggled(bool value)
{
	Settings node = settings.write["launcher"]["autoCheckRepositories"];
	node->Bool() = value;
	updateCheckbuttonText(ui->buttonAutoCheck);
}

void CSettingsView::on_buttonUpdateOnStartup_toggled(bool value)
{
	Settings node = settings.write["launcher"]["updateOnStartup"];
	node->Bool() = value;
	updateCheckbuttonText(ui->buttonUpdateOnStartup);
}

void CSettingsView::on_buttonFullModExtraction_toggled(bool value)
{
	Settings node = settings.write["launcher"]["fullModExtraction"];
	node->Bool() = value;
	updateCheckbuttonText(ui->buttonFullModExtraction);
}

void CSettingsView::on_comboBoxDisplayIndex_currentIndexChanged(int index)
{
	if(index < 0)
		return;
	const int display = ui->comboBoxDisplayIndex->itemData(index).toInt();
	Settings node = settings.write["video"];
	node["displayIndex"].Integer() = index;

	fillValidResolutionsForScreen(index);
	fillValidScalingRange();

	if(auto * mainWindow = Helper::getMainWindow())
		mainWindow->moveToScreen(index);
}

void CSettingsView::on_comboBoxFriendlyAI_currentIndexChanged(int index)
{
	QString aiName = ui->comboBoxFriendlyAI->itemData(index).toString();
	Settings node = settings.write["ai"]["combatAlliedAI"];
	node->String() = aiName.toUtf8().data();

	if (node->String() == "MMAI")
		enableMod("mmai");
}

void CSettingsView::on_comboBoxNeutralAI_currentIndexChanged(int index)
{
	QString aiName = ui->comboBoxNeutralAI->itemData(index).toString();
	Settings node = settings.write["ai"]["combatNeutralAI"];
	node->String() = aiName.toUtf8().data();

	if (node->String() == "MMAI")
		enableMod("mmai");
}

void CSettingsView::on_comboBoxEnemyAI_currentIndexChanged(int index)
{
	QString aiName = ui->comboBoxEnemyAI->itemData(index).toString();
	Settings node = settings.write["ai"]["combatEnemyAI"];
	node->String() = aiName.toUtf8().data();

	if (node->String() == "MMAI")
		enableMod("mmai");
}

void CSettingsView::on_comboBoxEnemyPlayerAI_currentIndexChanged(int index)
{
	QString aiName = ui->comboBoxEnemyPlayerAI->itemData(index).toString();
	Settings node = settings.write["ai"]["adventureEnemyAI"];
	node->String() = aiName.toUtf8().data();
}

void CSettingsView::on_comboBoxAlliedPlayerAI_currentIndexChanged(int index)
{
	QString aiName = ui->comboBoxAlliedPlayerAI->itemData(index).toString();
	Settings node = settings.write["ai"]["adventureAlliedAI"];
	node->String() = aiName.toUtf8().data();
}

void CSettingsView::on_spinBoxNetworkPort_valueChanged(int arg1)
{
	Settings node = settings.write["server"]["localPort"];
	node->Integer() = arg1;
}

void CSettingsView::on_buttonSaveBeforeVisit_toggled(bool value)
{
	Settings node = settings.write["general"]["saveBeforeVisit"];
	node->Bool() = value;
	updateCheckbuttonText(ui->buttonSaveBeforeVisit);
}

void CSettingsView::on_buttonShowIntro_toggled(bool value)
{
	Settings node = settings.write["video"]["showIntro"];
	node->Bool() = value;
	updateCheckbuttonText(ui->buttonShowIntro);
}

void CSettingsView::on_buttonAllowPortrait_toggled(bool value)
{
	Settings node = settings.write["video"]["allowPortrait"];
	node->Bool() = value;
	updateCheckbuttonText(ui->buttonAllowPortrait);
}

void CSettingsView::on_buttonAutoSave_toggled(bool value)
{
	Settings node = settings.write["general"]["saveFrequency"];
	node->Integer() = value ? 1 : 0;
	updateCheckbuttonText(ui->buttonAutoSave);
	ui->spinBoxAutoSaveLimit->setEnabled(value);
}

void CSettingsView::on_comboBoxLauncherLook_currentIndexChanged(int index)
{
	{
		Settings node = settings.write["launcher"]["theme"];
		node->String() = ui->comboBoxLauncherLook->itemData(index).toString().toStdString();
	}
	// a look brings its own colours: what the player changed in the slots, and the older gold-or-silver
	// choice of the dark look (launcher.darkAccent), are replaced by the look's
	{
		Settings accent = settings.write["launcher"]["darkAccent"];
		accent->String() = "silver";
	}
	for(const auto & row : lookSlotRows)
	{
		Settings slot = settings.write["launcher"]["look"][row.slot];
		slot->String() = "";
	}
	LauncherTheme::apply();
	fillLookSlots();
}

void CSettingsView::fillLookSlots()
{
	static const std::map<std::string, const char *> names = {
		{"default", QT_TR_NOOP("Standard")}, {"red", QT_TR_NOOP("Red")}, {"blue", QT_TR_NOOP("Blue")}, {"tan", QT_TR_NOOP("Tan")},
		{"green", QT_TR_NOOP("Green")}, {"orange", QT_TR_NOOP("Orange")}, {"purple", QT_TR_NOOP("Purple")},
		{"teal", QT_TR_NOOP("Teal")}, {"pink", QT_TR_NOOP("Pink")}, {"silver", QT_TR_NOOP("Silver")}, {"black", QT_TR_NOOP("Black")}};
	const bool themed = settings["launcher"]["theme"].String() != "system";
	for(const auto & row : lookSlotRows)
	{
		const QSignalBlocker quiet(row.combo);
		row.combo->clear();
		for(const std::string & colour : LauncherTheme::slotColours())
		{
			QPixmap swatch(28, 14);
			swatch.fill(QColor::fromRgb(LauncherTheme::slotSwatch(row.slot, colour)));
			row.combo->addItem(QIcon(swatch), tr(names.at(colour)), QString::fromStdString(colour));
		}
		row.combo->setCurrentIndex(std::max(0, row.combo->findData(QString::fromStdString(LauncherTheme::slotColour(row.slot)))));
		row.combo->setEnabled(themed); // the platform's own look has no slots
	}
}

void CSettingsView::fillGameColours()
{
	if(menuColourCombo == nullptr)
		return;
	MenuColourLists::fillMenu(menuColourCombo, MenuColourLists::menuSetting());
	MenuColourLists::fillMetal(metalColourCombo, MenuColourLists::metalSetting());
}

void CSettingsView::fillMenuBackgrounds()
{
	if(menuBackgroundCombo == nullptr)
		return;
	const QSignalBlocker quiet(menuBackgroundCombo);
	menuBackgroundCombo->clear();
	menuBackgroundCombo->addItem(tr("Random"), QString("random"));
	// S621 (K, November 29th: "Yeah, probably just default. but the actual default setting for DMB should be random and random")
	menuBackgroundCombo->addItem(tr("Default"), QString("default"));
	for(const auto & era : MenuBackgrounds::eras())
		if(!era.sprites.empty()) // a release is a choice with buttons that go with its picture, as the game's pool has it
			menuBackgroundCombo->addItem(tr(era.title.c_str()), QString::fromStdString(era.id));
	for(const auto & file : MenuBackgrounds::dropIns()) // a picture dropped into the MenuBackgrounds folder
		menuBackgroundCombo->addItem(QString::fromStdString(file.title), QString::fromStdString(file.id));
	for(const auto & mod : MenuBackgrounds::menuMods()) // each installed mod that adds a menu, active or not
		menuBackgroundCombo->addItem(QString::fromStdString(mod.title), QString::fromStdString("mod:" + mod.id));
	// a mod's own entry, or a release whose archive is gone, stays as the setting says until it is changed
	const QString stored = QString::fromStdString(settings["general"]["mainMenuBackground"].String());
	int index = menuBackgroundCombo->findData(stored);
	if(index < 0 && !stored.isEmpty())
	{
		menuBackgroundCombo->addItem(stored, stored);
		index = menuBackgroundCombo->count() - 1;
	}
	menuBackgroundCombo->setCurrentIndex(std::max(0, index));
}

void CSettingsView::fillLoadingScreens()
{
	if(loadingScreenCombo == nullptr)
		return;
	const QSignalBlocker quiet(loadingScreenCombo);
	loadingScreenCombo->clear();
	loadingScreenCombo->addItem(tr("Random"), QString("random"));
	loadingScreenCombo->addItem(tr("Default"), QString("default")); // S621, as the main menu's list
	for(const auto & file : MenuBackgrounds::loadingScreens()) // a picture dropped into the LoadingScreens folder
		loadingScreenCombo->addItem(QString::fromStdString(file.title), QString::fromStdString(file.id));
	// a picture that is no longer in the folder stays as the setting says until it is changed
	const QString stored = QString::fromStdString(settings["general"]["loadingScreen"].String());
	int index = loadingScreenCombo->findData(stored);
	if(index < 0 && !stored.isEmpty())
	{
		loadingScreenCombo->addItem(stored, stored);
		index = loadingScreenCombo->count() - 1;
	}
	loadingScreenCombo->setCurrentIndex(std::max(0, index));
}

void CSettingsView::on_comboBoxLanguage_currentIndexChanged(int index)
{
	Settings node = settings.write["general"]["language"];
	QString selectedLanguage = ui->comboBoxLanguage->itemData(index).toString();
	node->String() = selectedLanguage.toStdString();

	Helper::getMainWindow()->updateTranslation();
}

void CSettingsView::changeEvent(QEvent *event)
{
	if(event->type() == QEvent::LanguageChange)
	{
		ui->retranslateUi(this);
		Languages::fillLanguages(ui->comboBoxLanguage, false);
		loadTranslation();
		loadToggleButtonSettings();
		updateCategoryButtons(); // DMB: the categories named in the new language
	}
	QWidget::changeEvent(event);
}

void CSettingsView::fitCategoryBar()
{
	if(categoryBar == nullptr || categoryBarWidth <= 0)
		return;
	// the whole carved width where the window has room for it (about a third of the window), else a third, never under 215
	categoryBar->setMinimumWidth(std::min(categoryBarWidth, std::max(215, width() * 34 / 100)));
}

void CSettingsView::resizeEvent(QResizeEvent * event)
{
	QWidget::resizeEvent(event);
	fitCategoryBar();
}

void CSettingsView::showEvent(QShowEvent * event)
{
	loadTranslation();
	QWidget::showEvent(event);
}

void CSettingsView::on_buttonCursorType_toggled(bool value)
{
	Settings node = settings.write["video"]["cursor"];
	node->String() = cursorTypesList[value ? 1 : 0];
	updateCheckbuttonText(ui->buttonCursorType);
	ui->sliderScalingCursor->setDisabled(value == 1); // Not supported
	ui->labelScalingCursorValue->setDisabled(value == 1); // Not supported
}

void CSettingsView::loadTranslation()
{
	QString baseLanguage = Languages::getHeroesDataLanguage();

	auto * mainWindow = Helper::getMainWindow();

	if (!mainWindow)
		return;

	auto translationStatus = mainWindow->getTranslationStatus();
	bool showTranslation = translationStatus == ETranslationStatus::DISABLED || translationStatus == ETranslationStatus::NOT_INSTALLLED;

	ui->labelTranslation->setVisible(showTranslation);
	ui->labelTranslationStatus->setVisible(showTranslation);
	ui->pushButtonTranslation->setVisible(showTranslation);

	if (translationStatus == ETranslationStatus::ACTIVE)
	{
		ui->labelTranslationStatus->setText(tr("Active"));
	}

	if (translationStatus == ETranslationStatus::DISABLED)
	{
		ui->labelTranslationStatus->setText(tr("Disabled"));
		LauncherTheme::setButtonText(ui->pushButtonTranslation, tr("Enable"));
	}

	if (translationStatus == ETranslationStatus::NOT_INSTALLLED)
	{
		ui->labelTranslationStatus->setText(tr("Not Installed"));
		LauncherTheme::setButtonText(ui->pushButtonTranslation, tr("Install"));
	}
}

void CSettingsView::on_pushButtonTranslation_clicked()
{
	auto * mainWindow = Helper::getMainWindow();

	assert(mainWindow);
	if (!mainWindow)
		return;

	QString languageName = QString::fromStdString(settings["general"]["language"].String());
	QString modName = mainWindow->getModView()->getTranslationModName(languageName);

	enableMod(modName);
}

void CSettingsView::on_pushButtonResetTutorialTouchscreen_clicked()
{
	Settings node0 = persistentStorage.write["gui"]["tutorialCompleted0"];
	node0->Bool() = false;
	Settings node1 = persistentStorage.write["gui"]["tutorialCompleted1"];
	node1->Bool() = false;

	ui->pushButtonResetTutorialTouchscreen->hide();
}

void CSettingsView::on_buttonPhysicalKeyboardSettings_clicked()
{
	Helper::openPhysicalKeyboardSettings();
}

void CSettingsView::on_buttonRepositoryDefault_toggled(bool value)
{
	Settings node = settings.write["launcher"]["defaultRepositoryEnabled"];
	node->Bool() = value;
	ui->lineEditRepositoryDefault->setEnabled(value);
	updateCheckbuttonText(ui->buttonRepositoryDefault);
}

void CSettingsView::on_buttonRepositoryExtra_toggled(bool value)
{
	Settings node = settings.write["launcher"]["extraRepositoryEnabled"];
	node->Bool() = value;
	ui->lineEditRepositoryExtra->setEnabled(value);
	updateCheckbuttonText(ui->buttonRepositoryExtra);
}

void CSettingsView::on_lineEditRepositoryExtra_textEdited(const QString &arg1)
{
	Settings node = settings.write["launcher"]["extraRepositoryURL"];
	node->String() = arg1.toStdString();
}

void CSettingsView::on_lineEditHttpProxy_textEdited(const QString &arg1)
{
	Settings node = settings.write["launcher"]["httpProxy"];
	node->String() = arg1.trimmed().toStdString();
}

void CSettingsView::on_buttonHttpProxyHelp_clicked()
{
	QDesktopServices::openUrl(QUrl("https://curl.se/libcurl/c/CURLOPT_PROXY.html"));
}

void CSettingsView::on_spinBoxInterfaceScaling_valueChanged(int arg1)
{
	Settings node = settings.write["video"]["resolution"]["scaling"];
	node->Float() = ui->buttonScalingAuto->isChecked() ? 0 : arg1;
}

void CSettingsView::on_refreshRepositoriesButton_clicked()
{
	auto * mainWindow = Helper::getMainWindow();

	assert(mainWindow);
	if (!mainWindow)
		return;

	mainWindow->getModView()->loadRepositories();
}

void CSettingsView::on_buttonConfigEditor_clicked()
{
	ConfigEditorDialog::showConfigEditorDialog();
}

void CSettingsView::on_spinBoxFramerateLimit_valueChanged(int arg1)
{
	Settings node = settings.write["video"]["targetfps"];
	node->Float() = arg1;
}

void CSettingsView::on_buttonVSync_toggled(bool value)
{
	Settings node = settings.write["video"]["vsync"];
	node->Bool() = value;
	ui->spinBoxFramerateLimit->setDisabled(settings["video"]["vsync"].Bool());
}

void CSettingsView::on_spinBoxAutoSaveLimit_valueChanged(int arg1)
{
	Settings node = settings.write["general"]["autosaveCountLimit"];
	node->Float() = arg1;
}

void CSettingsView::on_sliderReservedArea_valueChanged(int arg1)
{
	Settings node = settings.write["video"]["reservedWidth"];
	node->Float() = float(arg1) / 100; // percentage -> ratio
}

void CSettingsView::on_comboBoxRendererType_currentTextChanged(const QString &arg1)
{
	Settings node = settings.write["video"]["driver"];
	node->String() = arg1.toStdString();
}

void CSettingsView::on_buttonIgnoreSslErrors_clicked(bool checked)
{
	Settings node = settings.write["launcher"]["ignoreSslErrors"];
	node->Bool() = checked;
	updateCheckbuttonText(ui->buttonIgnoreSslErrors);
}

void CSettingsView::on_comboBoxUpscalingFilter_currentIndexChanged(int index)
{
	// the entry for a stored filter this build does not list carries the stored value as its data, so choosing it again writes it back
	if(index < 0)
		return;
	Settings node = settings.write["video"]["upscalingFilter"];
	const std::string chosen = index < static_cast<int>(upscalingFilterTypes.size()) ? std::string(upscalingFilterTypes[index]) : ui->comboBoxUpscalingFilter->itemData(index).toString().toStdString();
	node->String() = chosen;

	ui->spinBoxUpscalingFilterSharpness->setEnabled(chosen.find("rcas") != std::string::npos);
}

void CSettingsView::on_spinBoxUpscalingFilterSharpness_valueChanged(double value)
{
	Settings node = settings.write["video"]["upscalingFilterSharpness"];
	node->Float() = value;
}

void CSettingsView::on_comboBoxDownscalingFilter_currentIndexChanged(int index)
{
	if(index < 0)
		return;
	Settings node = settings.write["video"]["downscalingFilter"];
	node->String() = index < static_cast<int>(downscalingFilterTypes.size()) ? downscalingFilterTypes[index] : ui->comboBoxDownscalingFilter->itemData(index).toString().toStdString();
}

void CSettingsView::on_sliderMusicVolume_valueChanged(int value)
{
	Settings node = settings.write["general"]["music"];
	node->Integer() = value;
}

void CSettingsView::on_sliderSoundVolume_valueChanged(int value)
{
	Settings node = settings.write["general"]["sound"];
	node->Integer() = value;
}

void CSettingsView::on_buttonRelativeCursorMode_toggled(bool value)
{
	Settings node = settings.write["general"]["userRelativePointer"];
	node->Bool() = value;
	updateCheckbuttonText(ui->buttonRelativeCursorMode);
}

void CSettingsView::on_sliderRelativeCursorSpeed_valueChanged(int value)
{
	Settings node = settings.write["general"]["relativePointerSpeedMultiplier"];
	node->Float() = value / 100.0;
}

void CSettingsView::on_buttonHapticFeedback_toggled(bool value)
{
	Settings node = settings.write["general"]["hapticFeedback"];
	node->Bool() = value;
	updateCheckbuttonText(ui->buttonHapticFeedback);
}

void CSettingsView::on_sliderLongTouchDuration_valueChanged(int value)
{
	Settings node = settings.write["general"]["longTouchTimeMilliseconds"];
	node->Integer() = value;
}

void CSettingsView::on_slideToleranceDistanceMouse_valueChanged(int value)
{
	Settings node = settings.write["input"]["mouseToleranceDistance"];
	node->Integer() = value;
}

void CSettingsView::on_sliderToleranceDistanceTouch_valueChanged(int value)
{
	Settings node = settings.write["input"]["touchToleranceDistance"];
	node->Integer() = value;
}

void CSettingsView::on_sliderToleranceDistanceController_valueChanged(int value)
{
	Settings node = settings.write["input"]["shortcutToleranceDistance"];
	node->Integer() = value;
}

void CSettingsView::on_lineEditGameLobbyHost_textChanged(const QString & arg1)
{
	Settings node = settings.write["lobby"]["hostname"];
	node->String() = arg1.toStdString();
}

void CSettingsView::on_spinBoxNetworkPortLobby_valueChanged(int arg1)
{
	Settings node = settings.write["lobby"]["port"];
	node->Integer() = arg1;
}

void CSettingsView::on_sliderControllerSticksAcceleration_valueChanged(int value)
{
	Settings node = settings.write["input"]["controllerAxisScale"];
	node->Float() = value / 100.0; // DMB: a ratio, read back as Float() * 100; Integer() kept 1 of 1.5 and 0 of anything below 1
}

void CSettingsView::on_sliderControllerSticksSensitivity_valueChanged(int value)
{
	Settings node = settings.write["input"]["controllerAxisSpeed"];
	node->Integer() = value;
}

void CSettingsView::on_sliderScalingFont_valueChanged(int value)
{
	int actualValuePercentage = value * 5;
	ui->labelScalingFontValue->setText(QString("%1%").arg(actualValuePercentage));
	Settings node = settings.write["video"]["fontScalingFactor"];
	node->Float() = actualValuePercentage / 100.0;
}

void CSettingsView::on_buttonFontAuto_clicked(bool checked)
{
	Settings node = settings.write["video"]["fontsType"];
	node->String() = "auto";
}

void CSettingsView::on_buttonFontScalable_clicked(bool checked)
{
	Settings node = settings.write["video"]["fontsType"];
	node->String() = "scalable";
}

void CSettingsView::on_buttonFontOriginal_clicked(bool checked)
{
	Settings node = settings.write["video"]["fontsType"];
	node->String() = "original";
}

void CSettingsView::on_buttonValidationOff_clicked(bool checked)
{
	Settings node = settings.write["mods"]["validation"];
	node->String() = "off";
}

void CSettingsView::on_buttonValidationBasic_clicked(bool checked)
{
	Settings node = settings.write["mods"]["validation"];
	node->String() = "basic";
}

void CSettingsView::on_buttonValidationFull_clicked(bool checked)
{
	Settings node = settings.write["mods"]["validation"];
	node->String() = "full";
}

void CSettingsView::on_sliderScalingCursor_valueChanged(int value)
{
	int actualValuePercentage = value * 5;
	ui->labelScalingCursorValue->setText(QString("%1%").arg(actualValuePercentage));
	Settings node = settings.write["video"]["cursorScalingFactor"];
	node->Float() = actualValuePercentage / 100.0;
}

void CSettingsView::on_buttonScalingAuto_toggled(bool checked)
{
	if (checked)
	{
		ui->spinBoxInterfaceScaling->hide();
	}
	else
	{
		ui->spinBoxInterfaceScaling->show();
		ui->spinBoxInterfaceScaling->setValue(100);
	}
	
	Settings node = settings.write["video"]["resolution"]["scaling"];
	node->Integer() = checked ? 0 : 100;
}

void CSettingsView::on_buttonHandleBackRightMouseButton_toggled(bool checked)
{
	Settings node = settings.write["input"]["handleBackRightMouseButton"];
	node->Bool() = checked;
	updateCheckbuttonText(ui->buttonHandleBackRightMouseButton);
}

void CSettingsView::on_buttonIgnoreMuteSwitch_toggled(bool checked)
{
	Settings node = settings.write["general"]["ignoreMuteSwitch"];
	node->Bool() = checked;
	updateCheckbuttonText(ui->buttonIgnoreMuteSwitch);
}

void CSettingsView::on_buttonEnableDiscordRichPresence_toggled(bool checked)
{
	Settings node = settings.write["general"]["enableDiscordRichPresence"];
	node->Bool() = checked;
	updateCheckbuttonText(ui->buttonEnableDiscordRichPresence);
}
