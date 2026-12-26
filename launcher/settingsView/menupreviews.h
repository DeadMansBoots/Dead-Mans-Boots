/*
 * menupreviews.h, part of VCMI engine (Dead Man's Boots)
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../StdInc.h"

#include <QDialog>
#include <QImage>
#include <QThread>
#include <QVector>

class QComboBox;
class QLabel;
class QProgressBar;
class QToolButton;

/// DMB (S379, K, November 19th: "a preview of each heroes menu screen affected ... dropdowns on the left side for colors should dynamically manipulate the
/// various elements in the pre-rendered screenshot set"): the screenshot set, as the launcher sees it. The game draws it on the player's own PC from their
/// own files (VCMI_client --menuPreviews, MenuPreviewMaker); the launcher ships no picture of the game. A colour is shown by laying the pixels the game
/// drew in that colour over the base picture, so the launcher has no colour rule of its own that could differ from the game's
class MenuPreviewSet
{
public:
	struct Screen
	{
		QString id;
		QString title;
		bool menu = false; // the menu colour changes something on it
		bool metal = false; // the metal colour does
	};

	/// the player's DMB folder, MenuPreviews
	static QString folder();

	/// reads the set's index; false when there is no complete set
	bool load();
	/// the set was made by this release, with the mods, language and menu picture the player has now
	bool current() const;
	const QVector<Screen> & screens() const { return list; }

	/// a screen in two colours (the settings' own names, "blue" and "gold" being the game's); null when its picture cannot be read
	QImage picture(const Screen & screen, const QString & menuColour, const QString & metalColour) const;

	/// what a set depends on, as one short text; written beside a finished set
	static QString madeFor();

private:
	QVector<Screen> list;
	QString stamp;
};

/// makes the set: runs the game without a window, up to 7 minutes; nothing of the player's settings is written
class MenuPreviewWorker : public QThread
{
	Q_OBJECT

public:
	explicit MenuPreviewWorker(QObject * parent = nullptr);

signals:
	/// rounds of colours drawn, of how many
	void progress(int done, int all);
	/// an empty text: the set is there
	void finishedWith(const QString & problem);

protected:
	void run() override;
};

/// the two colors of the game's menus (settings general.menuColour and general.metalColour), as the lists that choose them show them: the Settings page's
/// "Game Colors" and the preview window have the same ones
namespace MenuColourLists
{
	void fillMenu(QComboBox * list, const QString & chosen);
	void fillMetal(QComboBox * list, const QString & chosen);
	QString menuSetting();
	QString metalSetting();
	void store(const QString & menuColour, const QString & metalColour);
}

class MenuPreviewPicture;

/// DMB (S734, K, December 22nd: "Yes, build it like this", to the picture s379_color_preview_mockup_1222.png): one menu of the game at a time in the chosen
/// colors, with arrows at the top to the others and the two colors at the left. A choice shows at once here, and goes to the game with "Apply". The first
/// time, and when the player asks for it, the game draws the pictures (MenuPreviewWorker); closing the window stops that
class MenuPreviewDialog : public QDialog
{
	Q_OBJECT

	MenuPreviewSet set;
	int page = 0;
	QLabel * title = nullptr;
	QToolButton * previous = nullptr;
	QToolButton * next = nullptr;
	QComboBox * menuList = nullptr;
	QComboBox * metalList = nullptr;
	QLabel * menuUnused = nullptr;
	QLabel * metalUnused = nullptr;
	QLabel * old = nullptr;
	QToolButton * drawAgain = nullptr;
	QToolButton * apply = nullptr;
	MenuPreviewPicture * view = nullptr;
	QLabel * message = nullptr;
	QProgressBar * bar = nullptr;
	MenuPreviewWorker * worker = nullptr;

	void draw();
	void turn(int by);
	void showPage();

public:
	explicit MenuPreviewDialog(QWidget * parent = nullptr);
	~MenuPreviewDialog() override;

signals:
	/// the settings have the new colors
	void applied();
};
