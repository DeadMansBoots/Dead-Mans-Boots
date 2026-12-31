/*
 * csettingsview_moc.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

namespace Ui
{
class CSettingsView;
}

class MainWindow;

class CSettingsView : public QWidget
{
	Q_OBJECT

	MainWindow * getMainWindow();

public:
	explicit CSettingsView(QWidget * parent = nullptr);
	~CSettingsView();

	void loadSettings();
	void loadToggleButtonSettings();
	void loadTranslation();
	void setDisplayList();
	void changeEvent(QEvent *event) override;
	void showEvent(QShowEvent * event) override;
	void resizeEvent(QResizeEvent * event) override;

	void setCheckbuttonState(QToolButton * button, bool checked);
	void updateCheckbuttonText(QToolButton * button);

public slots:
	void fillValidResolutions();
	/// DMB: the AI menus again, so AI plugins from mods enabled since show up
	void refreshAIChoices();

private slots:
	void on_comboBoxResolution_currentTextChanged(const QString & arg1);
	void on_comboBoxDisplayMode_currentIndexChanged(int index);
	void on_comboBoxFriendlyAI_currentIndexChanged(int index);
	void on_comboBoxNeutralAI_currentIndexChanged(int index);
	void on_comboBoxEnemyAI_currentIndexChanged(int index);
	void on_comboBoxAlliedPlayerAI_currentIndexChanged(int index);
	void on_comboBoxEnemyPlayerAI_currentIndexChanged(int index);
	void on_spinBoxNetworkPort_valueChanged(int arg1);
	void on_buttonSaveBeforeVisit_toggled(bool value);
	void on_buttonShowIntro_toggled(bool value);
	void on_buttonAllowPortrait_toggled(bool value);
	void on_buttonAutoCheck_toggled(bool value);
	void on_buttonUpdateOnStartup_toggled(bool value);
	void on_buttonFullModExtraction_toggled(bool value);
	void on_comboBoxDisplayIndex_currentIndexChanged(int index);
	void on_buttonAutoSave_toggled(bool value);
	void on_comboBoxLanguage_currentIndexChanged(int index);
	void on_comboBoxLauncherLook_currentIndexChanged(int index);
	void on_buttonCursorType_toggled(bool value);
	void on_pushButtonTranslation_clicked();
	void on_pushButtonResetTutorialTouchscreen_clicked();
	void on_buttonPhysicalKeyboardSettings_clicked();
	void on_buttonRepositoryDefault_toggled(bool value);
	void on_buttonRepositoryExtra_toggled(bool value);
	void on_lineEditRepositoryExtra_textEdited(const QString &arg1);
	void on_lineEditHttpProxy_textEdited(const QString &arg1);
	void on_buttonHttpProxyHelp_clicked();
	void on_spinBoxInterfaceScaling_valueChanged(int arg1);
	void on_refreshRepositoriesButton_clicked();
	void on_buttonConfigEditor_clicked();
	void on_spinBoxFramerateLimit_valueChanged(int arg1);
	void on_buttonVSync_toggled(bool value);
	void on_spinBoxAutoSaveLimit_valueChanged(int arg1);
	void on_sliderReservedArea_valueChanged(int arg1);
	void on_comboBoxRendererType_currentTextChanged(const QString &arg1);

	void on_buttonIgnoreSslErrors_clicked(bool checked);
	void on_comboBoxUpscalingFilter_currentIndexChanged(int index);
	void on_spinBoxUpscalingFilterSharpness_valueChanged(double value);
	void on_comboBoxDownscalingFilter_currentIndexChanged(int index);
	void on_sliderMusicVolume_valueChanged(int value);
	void on_sliderSoundVolume_valueChanged(int value);
	void on_buttonRelativeCursorMode_toggled(bool value);
	void on_sliderRelativeCursorSpeed_valueChanged(int value);
	void on_buttonHapticFeedback_toggled(bool value);
	void on_sliderLongTouchDuration_valueChanged(int value);
	void on_slideToleranceDistanceMouse_valueChanged(int value);
	void on_sliderToleranceDistanceTouch_valueChanged(int value);
	void on_sliderToleranceDistanceController_valueChanged(int value);
	void on_lineEditGameLobbyHost_textChanged(const QString &arg1);
	void on_spinBoxNetworkPortLobby_valueChanged(int arg1);
	void on_sliderControllerSticksAcceleration_valueChanged(int value);
	void on_sliderControllerSticksSensitivity_valueChanged(int value);
	void on_sliderScalingFont_valueChanged(int value);
	void on_buttonFontAuto_clicked(bool checked);
	void on_buttonFontScalable_clicked(bool checked);
	void on_buttonFontOriginal_clicked(bool checked);

	void on_buttonValidationOff_clicked(bool checked);
	void on_buttonValidationBasic_clicked(bool checked);
	void on_buttonValidationFull_clicked(bool checked);
	void on_sliderScalingCursor_valueChanged(int value);
	void on_buttonScalingAuto_toggled(bool checked);
	void on_buttonHandleBackRightMouseButton_toggled(bool checked);
	void on_buttonIgnoreMuteSwitch_toggled(bool checked);
	void on_buttonEnableDiscordRichPresence_toggled(bool checked);

private:
	Ui::CSettingsView * ui;

	/// DMB: the settings in pages, one a category, picked from a narrow bar of categories on the left
	/// (K, September 26th: real submenus, not one long scrolling list). The .ui keeps its one long
	/// grid, and each header label there starts a category.
	void buildCategoryPages();
	/// a category's button shows while any of its settings shows, named as its header; the page shown
	/// is one with a button
	void updateCategoryButtons();
	struct SettingsCategory
	{
		QLabel * header;
		QPushButton * button;
		std::vector<QWidget *> widgets;
	};
	std::vector<SettingsCategory> categories;
	QStackedWidget * categoryPages = nullptr;
	/// DMB: the category bar and the width its widest carved word asks for; on a narrow window the bar gives way (the carved
	/// words are drawn smaller to fit) so the settings beside it keep room (bug hunt, October 3rd: at 800x600 the bar took
	/// 345 of 800 pixels and every value beside it was cut off)
	QWidget * categoryBar = nullptr;
	int categoryBarWidth = 0;
	void fitCategoryBar();

	/// DMB: the look's four colour slots (launcher/theme.h), a dropdown each below Launcher Look
	/// (K, October 1st: "max configurability"), made with the pages
	struct LookSlotRow
	{
		const char * slot;
		QComboBox * combo;
	};
	std::vector<LookSlotRow> lookSlotRows;
	/// the dropdowns showing what each slot holds now, in the current look
	void fillLookSlots();

	/// DMB: the main menu's background (general.mainMenuBackground, K, October 1st): random, as the mods set it, or one
	/// release's own picture from the player's game files; the dropdown below the look's slots
	QComboBox * menuBackgroundCombo = nullptr;
	/// S735: the game's two colors
	QComboBox * menuColourCombo = nullptr;
	QComboBox * metalColourCombo = nullptr;
	void fillGameColours();
	void fillMenuBackgrounds();
	/// DMB: the loading screen (general.loadingScreen): random, the game's own, or one picture of the LoadingScreens folder
	QComboBox * loadingScreenCombo = nullptr;
	void fillLoadingScreens();

	void fillValidRenderers();
	void fillValidResolutionsForScreen(int screenIndex);
	void fillValidScalingRange();
	QSize getPreferredRenderingResolution();

	void fillValidAILibraries();
	void fillValidCombatAILibraries(QComboBox *, QString activeAI);
	void fillValidAdventureAILibraries(QComboBox *, QString activeAI);
	void fillValidAnyAILibraries(QComboBox *, QString activeAI);
};
