/*
 * menupreviews.cpp, part of VCMI engine (Dead Man's Boots)
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "menupreviews.h"

#include <QComboBox>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPainter>
#include <QProcess>
#include <QProgressBar>
#include <QScreen>
#include <QShortcut>
#include <QToolButton>

#include "../helper.h"
#include "../theme.h"
#include "../../vcmiqt/jsonutils.h"
#include "../../lib/CConfigHandler.h"
#include "../../lib/DmbRelease.h"
#include "../../lib/MetalTint.h"
#include "../../lib/VCMIDirs.h"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace
{
constexpr int LONGEST_RUN_MS = 7 * 60 * 1000; // the game ends its own run after 6 minutes

QString text(const QString & path)
{
	QFile file(path);
	return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString();
}
}

QString MenuPreviewSet::folder()
{
	return pathToQString(VCMIDirs::get().userDataPath() / "MenuPreviews");
}

QString MenuPreviewSet::madeFor()
{
	// the preset in use, which mods are on and their switches; the rest of the file (the checksums of the mods) the game writes anew at a start
	const JsonNode all = JsonUtils::jsonFromFile(pathToQString(VCMIDirs::get().userConfigPath() / "modSettings.json"));
	const JsonNode & preset = all["presets"][all["activePreset"].String()];
	const QByteArray mods = QByteArray::fromStdString(preset.toCompactString());
	const QString menu = QString::fromStdString(settings["general"]["mainMenuBackground"].String());
	const QString language = QString::fromStdString(settings["general"]["language"].String());
	const QString seats = settings["lobby"]["seatColourWindows"].Bool() ? "seats" : "menus"; // whose colour the Seat Settings page has
	return QString("%1 | %2 | %3 | %4 | %5").arg(DMB_RELEASE_TEXT, language, menu, seats, QString::fromLatin1(QCryptographicHash::hash(mods, QCryptographicHash::Sha256).toHex().left(16)));
}

bool MenuPreviewSet::load()
{
	list.clear();
	const QJsonObject index = QJsonDocument::fromJson(text(folder() + "/index.json").toUtf8()).object();
	for(const auto & entry : index["screens"].toArray())
	{
		const QJsonObject screen = entry.toObject();
		list.push_back({screen["id"].toString(), screen["title"].toString(), screen["menu"].toBool(), screen["metal"].toBool()});
	}
	stamp = text(folder() + "/made-for.txt");
	return !list.isEmpty();
}

bool MenuPreviewSet::current() const
{
	return !list.isEmpty() && stamp == madeFor();
}

QImage MenuPreviewSet::picture(const Screen & screen, const QString & menuColour, const QString & metalColour) const
{
	QImage shown(folder() + "/" + screen.id + ".png");
	if(shown.isNull())
		return shown;
	shown = shown.convertToFormat(QImage::Format_ARGB32_Premultiplied);
	QPainter painter(&shown);
	for(const QString & part : {QString("menu-") + menuColour, QString("metal-") + metalColour})
	{
		const QImage pixels(folder() + "/" + screen.id + "-" + part + ".png"); // none: the colour is the game's own, or changes nothing on this screen
		if(!pixels.isNull())
			painter.drawImage(0, 0, pixels);
	}
	return shown;
}

MenuPreviewWorker::MenuPreviewWorker(QObject * parent)
	: QThread(parent)
{
}

void MenuPreviewWorker::run()
{
	const QString folder = MenuPreviewSet::folder();
	const QString madeFor = MenuPreviewSet::madeFor();
	QDir(folder).removeRecursively(); // only this step's own pictures are ever in it
	QDir().mkpath(folder + "/log");

	QProcess game;
	QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
	environment.insert("SDL_AUDIODRIVER", "dummy"); // no sound device is opened
	game.setProcessEnvironment(environment);
	game.setStandardOutputFile(QProcess::nullDevice());
	game.setStandardErrorFile(QProcess::nullDevice());
#ifdef Q_OS_WIN
	game.setCreateProcessArgumentsModifier([](QProcess::CreateProcessArguments * args) { args->flags |= CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS; });
#endif
	game.start(pathToQString(VCMIDirs::get().clientPath()), {"--nointro", "--menuPreviews", folder, "--logLocation", folder + "/log"});
	if(!game.waitForStarted(30000))
	{
		emit finishedWith(tr("The game could not be started: %1").arg(game.errorString()));
		return;
	}
	QElapsedTimer clock;
	clock.start();
	while(!game.waitForFinished(500))
	{
		if(isInterruptionRequested() || clock.elapsed() > LONGEST_RUN_MS)
		{
			game.kill();
			game.waitForFinished(5000);
			emit finishedWith(isInterruptionRequested() ? tr("Stopped.") : tr("The game took too long to draw its menus."));
			return;
		}
		const QStringList counted = text(folder + "/progress.txt").split('/');
		if(counted.size() == 2)
			emit progress(counted[0].toInt(), counted[1].toInt());
	}
	if(!QFile::exists(folder + "/index.json"))
	{
		emit finishedWith(tr("The game could not draw all of its menus. What went wrong is in %1.").arg(folder + "/log"));
		return;
	}
	QFile stamp(folder + "/made-for.txt");
	if(stamp.open(QIODevice::WriteOnly))
		stamp.write(madeFor.toUtf8());
	emit finishedWith(QString());
}

namespace
{
QString colourName(const QString & id)
{
	static const std::map<QString, const char *> names = {{"red", QT_TRANSLATE_NOOP("MenuPreviewDialog", "Red")}, {"blue", QT_TRANSLATE_NOOP("MenuPreviewDialog", "Blue")},
		{"tan", QT_TRANSLATE_NOOP("MenuPreviewDialog", "Tan")}, {"green", QT_TRANSLATE_NOOP("MenuPreviewDialog", "Green")}, {"orange", QT_TRANSLATE_NOOP("MenuPreviewDialog", "Orange")},
		{"purple", QT_TRANSLATE_NOOP("MenuPreviewDialog", "Purple")}, {"teal", QT_TRANSLATE_NOOP("MenuPreviewDialog", "Teal")}, {"pink", QT_TRANSLATE_NOOP("MenuPreviewDialog", "Pink")},
		{"silver", QT_TRANSLATE_NOOP("MenuPreviewDialog", "Silver")}, {"black", QT_TRANSLATE_NOOP("MenuPreviewDialog", "Black")}, {"gold", QT_TRANSLATE_NOOP("MenuPreviewDialog", "Gold")}};
	const auto found = names.find(id);
	return found == names.end() ? id : MenuPreviewDialog::tr(found->second);
}

/// the game's own colour first, named as the default, then the others; `slot` is the launcher's slot whose swatches they take, empty for the menu colours
void fill(QComboBox * list, const QString & own, const QStringList & others, const std::string & slot, const QString & chosen)
{
	const QSignalBlocker quiet(list);
	list->clear();
	list->setIconSize(QSize(20, 12));
	for(const QString & id : QStringList(own) + others)
	{
		QPixmap swatch(20, 12);
		if(slot.empty())
		{
			// the menus' leather as the game shows it in that colour
			const auto shown = MenuTint::pixel(41, 66, 148, id.toStdString());
			swatch.fill(QColor(shown[0], shown[1], shown[2]));
		}
		else
			swatch.fill(QColor::fromRgb(LauncherTheme::slotSwatch(slot, id == "gold" ? "default" : id.toStdString())));
		list->addItem(QIcon(swatch), id == own ? MenuPreviewDialog::tr("%1 (default)").arg(colourName(id)) : colourName(id), id);
	}
	list->setCurrentIndex(std::max(0, list->findData(chosen)));
}

/// the gold triangle of the lists: a style sheet takes a picture from a file only
QString listArrow()
{
	const QString path = pathToQString(VCMIDirs::get().userCachePath() / "launcher-list-arrow.png");
	QPixmap picture(24, 16);
	picture.fill(Qt::transparent);
	QPainter painter(&picture);
	painter.setRenderHint(QPainter::Antialiasing);
	painter.setPen(Qt::NoPen);
	painter.setBrush(QColor("#ecd27a"));
	painter.drawPolygon(QPolygonF(QVector<QPointF>{{0, 0}, {24, 0}, {12, 16}}));
	painter.end();
	picture.save(path);
	return QDir::fromNativeSeparators(path);
}

QIcon arrow(bool left)
{
	QPixmap picture(40, 40);
	picture.fill(Qt::transparent);
	QPainter painter(&picture);
	painter.setRenderHint(QPainter::Antialiasing);
	painter.setPen(Qt::NoPen);
	painter.setBrush(QColor("#ecd27a"));
	painter.drawPolygon(QPolygonF(left ? QVector<QPointF>{{34, 2}, {34, 38}, {4, 20}} : QVector<QPointF>{{6, 2}, {6, 38}, {36, 20}}));
	painter.end();
	return QIcon(picture);
}
}

void MenuColourLists::fillMenu(QComboBox * list, const QString & chosen)
{
	fill(list, "blue", {"red", "tan", "green", "orange", "purple", "teal", "pink"}, "", chosen);
}

void MenuColourLists::fillMetal(QComboBox * list, const QString & chosen)
{
	fill(list, "gold", {"red", "blue", "tan", "green", "orange", "purple", "teal", "pink", "silver", "black"}, "primary", chosen);
}

QString MenuColourLists::menuSetting()
{
	return QString::fromStdString(settings["general"]["menuColour"].String());
}

QString MenuColourLists::metalSetting()
{
	return QString::fromStdString(settings["general"]["metalColour"].String());
}

void MenuColourLists::store(const QString & menuColour, const QString & metalColour)
{
	Settings menu = settings.write["general"]["menuColour"];
	menu->String() = menuColour.toStdString();
	Settings metal = settings.write["general"]["metalColour"];
	metal->String() = metalColour.toStdString();
}

/// the picture as large as the window leaves room for, in its own proportions
class MenuPreviewPicture : public QWidget
{
	QImage picture;

public:
	using QWidget::QWidget;

	void setPicture(const QImage & image)
	{
		picture = image;
		update();
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		if(picture.isNull())
			return;
		QPainter painter(this);
		painter.setRenderHint(QPainter::SmoothPixmapTransform);
		const QSize size = picture.size().scaled(this->size(), Qt::KeepAspectRatio);
		painter.drawImage(QRect(QPoint((width() - size.width()) / 2, (height() - size.height()) / 2), size), picture);
	}
};

MenuPreviewDialog::MenuPreviewDialog(QWidget * parent)
	: QDialog(parent)
{
	setObjectName("menuPreviewDialog");
	setWindowTitle(tr("Game Colors"));
	setWindowFlag(Qt::WindowContextHelpButtonHint, false);
	setWindowFlag(Qt::WindowMaximizeButtonHint, true);
	setStyleSheet(QString(R"(
#menuPreviewDialog { background: #140f0b; }
#menuPreviewDialog QLabel { background: transparent; color: #b8a888; }
#menuPreviewHeader { background: #271d17; border: none; border-bottom: 1px solid #3c2d20; }
#menuPreviewDialog #menuPreviewTitle, #menuPreviewDialog #menuPreviewHeading { color: #ecd27a; font-weight: bold; }
#menuPreviewDialog QToolButton { background: transparent; border-image: none; border: none; color: #ecd27a; }
#menuPreviewDialog QToolButton:disabled { color: #6e5f43; }
#menuPreviewDialog #menuPreviewApply, #menuPreviewDialog #menuPreviewDrawAgain { background: #1a130e; border-image: none; border: 1px solid #a07c38; padding: 6px; font-weight: bold; }
#menuPreviewDialog #menuPreviewApply:hover, #menuPreviewDialog #menuPreviewDrawAgain:hover { background: #33261a; }
#menuPreviewDialog #menuPreviewApply:disabled { border-color: #4a3c26; }
#menuPreviewDialog QComboBox { background: #1a130e; border: 1px solid #a07c38; color: #f2e8d0; padding: 4px 6px; }
#menuPreviewDialog QComboBox::drop-down { border: none; width: 26px; }
#menuPreviewDialog QComboBox::down-arrow { image: url("%1"); width: 12px; height: 8px; }
)").arg(listArrow()));

	auto * layout = new QVBoxLayout(this);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing(0);

	auto * header = new QFrame(this);
	header->setObjectName("menuPreviewHeader");
	auto * headerRow = new QHBoxLayout(header);
	headerRow->setContentsMargins(210, 10, 10, 10); // over the picture, as it is under
	previous = new QToolButton(header);
	next = new QToolButton(header);
	previous->setObjectName("menuPreviewPrevious");
	next->setObjectName("menuPreviewNext");
	previous->setIcon(arrow(true));
	next->setIcon(arrow(false));
	previous->setToolTip(tr("The menu before (Left)"));
	next->setToolTip(tr("The next menu (Right)"));
	title = new QLabel(header);
	title->setObjectName("menuPreviewTitle");
	title->setAlignment(Qt::AlignCenter);
	title->setMinimumWidth(320); // the arrows stand still when the name changes
	QFont titleFont = title->font();
	titleFont.setPointSizeF(titleFont.pointSizeF() * 1.4);
	title->setFont(titleFont);
	for(auto * button : {previous, next})
	{
		button->setIconSize(QSize(20, 20));
		button->setFixedSize(34, 34);
		button->setCursor(Qt::PointingHandCursor);
		button->setAutoRepeat(true);
	}
	headerRow->addStretch(1);
	headerRow->addWidget(previous);
	headerRow->addWidget(title);
	headerRow->addWidget(next);
	headerRow->addStretch(1);
	layout->addWidget(header);

	auto * body = new QHBoxLayout();
	body->setContentsMargins(16, 18, 12, 14);
	body->setSpacing(24);
	layout->addLayout(body, 1);

	auto * side = new QVBoxLayout();
	side->setSpacing(6);
	const auto label = [this, side](const QString & text, const char * name)
	{
		auto * made = new QLabel(text, this);
		made->setObjectName(name);
		made->setWordWrap(true);
		made->setFixedWidth(186);
		side->addWidget(made);
		return made;
	};
	const auto list = [this, side](const char * name)
	{
		auto * made = new QComboBox(this);
		made->setObjectName(name);
		made->setFixedWidth(186);
		side->addWidget(made);
		connect(made, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { showPage(); });
		return made;
	};
	label(tr("Menu Color"), "menuPreviewHeading");
	menuList = list("menuPreviewMenuColor");
	label(tr("The menus' background and the buttons on it."), "menuPreviewNote");
	menuUnused = label(tr("Not used on this menu."), "menuPreviewMenuUnused");
	side->addSpacing(34);
	label(tr("Metal Color"), "menuPreviewHeading");
	metalList = list("menuPreviewMetalColor");
	label(tr("The buttons Dead Man's Boots adds. The game's own stay gold."), "menuPreviewNote");
	metalUnused = label(tr("Not used on this menu."), "menuPreviewMetalUnused");
	side->addStretch(1);
	old = label(tr("Your mods, your settings or Dead Man's Boots changed since the game drew these pictures."), "menuPreviewOld");
	drawAgain = new QToolButton(this);
	drawAgain->setObjectName("menuPreviewDrawAgain");
	drawAgain->setText(tr("Draw Them Again"));
	drawAgain->setFixedWidth(186);
	side->addWidget(drawAgain);
	side->addSpacing(16);
	label(tr("Changes show at once here, and in the game after Apply."), "menuPreviewNote");
	apply = new QToolButton(this);
	apply->setObjectName("menuPreviewApply");
	apply->setText(tr("Apply"));
	apply->setFixedWidth(186);
	side->addWidget(apply);
	body->addLayout(side);

	auto * right = new QVBoxLayout();
	view = new MenuPreviewPicture(this);
	view->setObjectName("menuPreviewPicture");
	view->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	view->setMinimumSize(400, 300);
	message = new QLabel(this);
	message->setObjectName("menuPreviewMessage");
	message->setWordWrap(true);
	message->setAlignment(Qt::AlignCenter);
	bar = new QProgressBar(this);
	bar->setObjectName("menuPreviewBar");
	bar->setMinimumHeight(26);
	right->addWidget(view, 1);
	right->addStretch(0);
	right->addWidget(message);
	right->addWidget(bar);
	body->addLayout(right, 1);

	MenuColourLists::fillMenu(menuList, MenuColourLists::menuSetting());
	MenuColourLists::fillMetal(metalList, MenuColourLists::metalSetting());

	connect(previous, &QToolButton::clicked, this, [this]() { turn(-1); });
	connect(next, &QToolButton::clicked, this, [this]() { turn(1); });
	// a button with the focus takes the arrow keys for itself, so they are shortcuts of the window
	connect(new QShortcut(QKeySequence(Qt::Key_Left), this), &QShortcut::activated, this, [this]() { turn(-1); });
	connect(new QShortcut(QKeySequence(Qt::Key_Right), this), &QShortcut::activated, this, [this]() { turn(1); });
	connect(drawAgain, &QToolButton::clicked, this, [this]() { draw(); });
	connect(apply, &QToolButton::clicked, this, [this]()
	{
		MenuColourLists::store(menuList->currentData().toString(), metalList->currentData().toString());
		emit applied();
		showPage();
	});

	// the game's 800x600 at its own size where the screen has the room
	QSize wanted(800 + 186 + 52, 600 + 92);
	if(const auto * screen = parent ? parent->window()->screen() : nullptr)
		wanted = wanted.boundedTo(screen->availableSize() - QSize(40, 60));
	resize(wanted);

	if(set.load())
	{
		bar->hide();
		message->hide();
		showPage();
	}
	else
		draw();
}

MenuPreviewDialog::~MenuPreviewDialog()
{
	if(worker)
	{
		worker->disconnect(this);
		worker->requestInterruption(); // it ends the game within half a second
		worker->wait();
	}
}

void MenuPreviewDialog::draw()
{
	if(worker)
		return;
	set = MenuPreviewSet();
	page = 0;
	message->setText(tr("The game is drawing its menus in every color, on this PC and from your own files. This is done once, and no window opens. Closing this window stops it."));
	message->show();
	bar->setRange(0, 0);
	bar->show();
	worker = new MenuPreviewWorker(this);
	connect(worker, &MenuPreviewWorker::progress, this, [this](int done, int all)
	{
		bar->setRange(0, all);
		bar->setValue(done);
	});
	connect(worker, &MenuPreviewWorker::finishedWith, this, [this](const QString & problem)
	{
		worker->wait();
		worker->deleteLater();
		worker = nullptr;
		bar->hide();
		if(problem.isEmpty() && set.load())
			message->hide();
		else
			message->setText(problem.isEmpty() ? tr("The pictures could not be read.") : problem);
		showPage();
	});
	showPage();
	worker->start();
}

void MenuPreviewDialog::turn(int by)
{
	const int count = set.screens().size();
	if(count == 0)
		return;
	page = (page + by + count) % count;
	showPage();
}

void MenuPreviewDialog::showPage()
{
	const QString menuColour = menuList->currentData().toString();
	const QString metalColour = metalList->currentData().toString();
	apply->setEnabled(menuColour != MenuColourLists::menuSetting() || metalColour != MenuColourLists::metalSetting());

	const int count = set.screens().size();
	previous->setEnabled(count > 1);
	next->setEnabled(count > 1);
	view->setVisible(count > 0);
	old->setVisible(count > 0 && !set.current());
	drawAgain->setVisible(!worker && !set.current()); // also the way on after a try that did not work
	drawAgain->setText(count > 0 ? tr("Draw Them Again") : tr("Try Again"));
	if(count == 0)
	{
		title->setText(tr("Game Colors"));
		menuUnused->hide();
		metalUnused->hide();
		return;
	}
	const auto & screen = set.screens()[page];
	title->setText(tr("%1  (%2 of %3)", "a menu's name, its number, how many").arg(screen.title).arg(page + 1).arg(count));
	menuUnused->setVisible(!screen.menu);
	metalUnused->setVisible(!screen.metal);
	view->setPicture(set.picture(screen, menuColour, metalColour));
}

