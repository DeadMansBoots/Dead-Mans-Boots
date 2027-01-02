/*
 * cmodlistview_moc.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "../launchertooltips.h"
#include "cmodlistview_moc.h"
#include "ui_cmodlistview_moc.h"
#include "imageviewer_moc.h"
#include "../mainwindow_moc.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QCryptographicHash>
#include <QRegularExpression>
#include <QHBoxLayout>
#include <QLabel>
#include <QTabBar>
#include <QTemporaryDir>

#include "modstatemodel.h"
#include "modstateitemmodel_moc.h"
#include "modstatecontroller.h"
#include "cdownloadmanager_moc.h"
#include "chroniclesextractor.h"
#include "dmbhandover.h"
#include "dmbpackage.h"
#include "../settingsView/csettingsview_moc.h"
#include "../../vcmiqt/launcherdirs.h"
#include "../../vcmiqt/jsonutils.h"
#include "../helper.h"

#include "../../lib/CConfigHandler.h"
#include "../../lib/DmbRelease.h"
#include "../../lib/VCMIDirs.h"
#include "../../lib/filesystem/Filesystem.h"
#include "../../lib/filesystem/CZipLoader.h"
#include "../../lib/json/JsonUtils.h"
#include "../../lib/modding/AddonCode.h"
#include "../../lib/modding/CModVersion.h"
#include "../../lib/modding/ModDescription.h"
#include "../../lib/texts/Languages.h"

#include "../../vcmiqt/convpathqstring.h"

#ifdef VCMI_WINDOWS
#include <windows.h>
#include <tlhelp32.h>
#endif
#include "../../vcmiqt/launcherdirs.h"

#include <future>

// DMB: where the mod list's column layout is kept; VCMI's key held a layout without the origin column
static const QString MODS_VIEW_STATE = "AllModsView/StateWithOrigin";

/// DMB (S084): why this Dead Man's Boots cannot run a mod, in the direction that is true: the mod needs a newer game version, or was made for an older one
static QString engineProblem(const QString & minText, const QString & maxText)
{
	const CModVersion game = CModVersion::GameVersion();
	const QString engine = QString::fromStdString(game.toString());
	const CModVersion low = CModVersion::fromString(minText.toStdString());
	const CModVersion high = CModVersion::fromString(maxText.toStdString());
	if(!low.isNull() && !game.compatible(low, true, true))
		return QObject::tr("it needs game version %1 or newer, and this Dead Man's Boots runs on %2").arg(minText, engine);
	if(!high.isNull() && !high.compatible(game, true, true))
		return QObject::tr("it was made for an older game version (up to %1), and this Dead Man's Boots runs on %2").arg(maxText, engine);
	return QObject::tr("it needs a newer add-on interface than this Dead Man's Boots has");
}

/// DMB (S084): the mod.json inside a downloaded mod archive (at the top or in its one folder), read before anything of the installed mod is touched
static bool readArchiveModJson(const QString & archivePath, JsonNode & result)
{
	try
	{
		ZipArchive archive(qstringToPath(archivePath));
		std::string entry;
		for(const auto & file : archive.listFiles())
		{
			const QString name = QString::fromStdString(file);
			if(name.count('/') <= 1 && name.section('/', -1, -1).compare("mod.json", Qt::CaseInsensitive) == 0)
			{
				entry = file;
				break;
			}
		}
		if(entry.empty())
			return false;
		QTemporaryDir temp(CLauncherDirs::downloadsPath() + "/check-XXXXXX");
		if(!temp.isValid() || !archive.extract(qstringToPath(temp.path()), entry))
			return false;
		result = JsonUtils::jsonFromFile(temp.filePath(QString::fromStdString(entry)));
		return !result.isNull();
	}
	catch(const std::exception & e)
	{
		logGlobal->warn("Could not read mod.json inside %s: %s", qUtf8Printable(archivePath), e.what());
		return false;
	}
}

// DMB: whether a downloaded index is the default repository's, DMB's own catalog. loadRepositories
// names each index file after the MD5 of its address.
static bool isDefaultCatalog(const QString & filename)
{
	if(!settings["launcher"]["defaultRepositoryEnabled"].Bool())
		return false;
	const QString url = QString::fromStdString(settings["launcher"]["defaultRepositoryURL"].String());
	const QString hashed = QString::fromUtf8(QCryptographicHash::hash(url.toUtf8(), QCryptographicHash::Md5).toHex());
	return QFileInfo(filename).fileName() == hashed + ".json";
}

// DMB: every "codeSha256" the catalog gives, by mod, for the game to check addon code against
// (lib/modding/AddonCode.h)
static void saveCodePins(const JsonNode & availableMods)
{
	JsonNode pins;
	pins.Struct();
	for(const auto & [modName, modJson] : availableMods.Struct())
		if(modJson["codeSha256"].isString() || modJson["codeSha256"].isVector())
			pins[boost::algorithm::to_lower_copy(modName)] = modJson["codeSha256"];
	const auto path = AddonCode::pinsFile();
	boost::system::error_code ec;
	boost::filesystem::create_directories(path.parent_path(), ec);
	JsonUtils::jsonToFile(pathToQString(path), pins);
	logGlobal->info("DMB's mod catalog pins the code of %d mods", static_cast<int>(pins.Struct().size()));
}

void CModListView::setupModModel()
{
	static const QString repositoryCachePath = CLauncherDirs::downloadsPath() + "/repositoryCache.json";
	const auto &cachedRepositoryData = JsonUtils::jsonFromFile(repositoryCachePath);

	modStateModel = std::make_shared<ModStateModel>();
	if (!cachedRepositoryData.isNull())
		modStateModel->setRepositoryData(cachedRepositoryData);

	modModel = new ModStateItemModel(modStateModel, this);
	manager = std::make_unique<ModStateController>(modStateModel);

	connect(manager.get(), SIGNAL(extractionProgress(qint64,qint64)),
		this, SLOT(extractionProgress(qint64,qint64)));

	connect(manager.get(), SIGNAL(contentExtractionProgress(QString,qint64,qint64)),
		this, SLOT(contentExtractionProgress(QString,qint64,qint64)));
}

void CModListView::changeEvent(QEvent *event)
{
	if(event->type() == QEvent::LanguageChange)
	{
		ui->retranslateUi(this);
		modModel->reloadViewModel();
	}
	QWidget::changeEvent(event);
}

void CModListView::setupFilterModel()
{
	filterModel = new CModFilterModel(modModel, this);

	filterModel->setFilterKeyColumn(-1); // filter across all columns
	filterModel->setSortCaseSensitivity(Qt::CaseInsensitive); // to make it more user-friendly
	filterModel->setDynamicSortFilter(true);
}

void CModListView::setupModsView()
{
	ui->allModsView->setModel(filterModel);
	// input data is not sorted - sort it before display
	ui->allModsView->sortByColumn(ModFields::STARS, Qt::AscendingOrder);

	ui->allModsView->header()->setSectionResizeMode(ModFields::STATUS_ENABLED, QHeaderView::Fixed);
	ui->allModsView->header()->setSectionResizeMode(ModFields::STATUS_UPDATE, QHeaderView::Fixed);
	ui->allModsView->header()->setSectionResizeMode(ModFields::ORIGIN, QHeaderView::Fixed);
	ui->allModsView->header()->setSectionResizeMode(ModFields::STARS, QHeaderView::Fixed);

	// DMB: its own key, since the origin column makes a column more than VCMI's saved layout has
	QSettings s = CLauncherDirs::getSettings(Ui::appName);
	auto state = s.value(MODS_VIEW_STATE).toByteArray();
	if(!state.isNull()) //read last saved settings
	{
		ui->allModsView->header()->restoreState(state);
	}
	else //default //TODO: default high-DPI scaling
	{
		// DMB: room for the game's font, which is wider than the platform's (theme.cpp)
		ui->allModsView->setColumnWidth(ModFields::NAME, 200);
		ui->allModsView->setColumnWidth(ModFields::TYPE, 110);
	}

	ui->allModsView->resizeColumnToContents(ModFields::STATUS_ENABLED);
	ui->allModsView->resizeColumnToContents(ModFields::STATUS_UPDATE);
	ui->allModsView->resizeColumnToContents(ModFields::ORIGIN);
	ui->allModsView->resizeColumnToContents(ModFields::STARS);

	ui->allModsView->setUniformRowHeights(true);

	ui->allModsView->setContextMenuPolicy(Qt::CustomContextMenu);

	connect(ui->allModsView, SIGNAL(customContextMenuRequested(const QPoint &)),
		this, SLOT(onCustomContextMenu(const QPoint &)));

	connect(ui->allModsView->selectionModel(), SIGNAL(currentRowChanged(const QModelIndex&,const QModelIndex&)),
		this, SLOT(modSelected(const QModelIndex&,const QModelIndex&)));

	connect(filterModel, SIGNAL(modelReset()),
		this, SLOT(modelReset()));

	connect(modModel, SIGNAL(dataChanged(QModelIndex,QModelIndex)),
		this, SLOT(dataChanged(QModelIndex,QModelIndex)));
}

CModListView::CModListView(QWidget * parent)
	: QWidget(parent)
	, ui(new Ui::CModListView)
{
	ui->setupUi(this);
	LauncherTooltips::apply(this, "cmodlistview_moc.ui");

	ui->uninstallButton->setIcon(QIcon{":/icons/mod-delete.png"});
	ui->enableButton->setIcon(QIcon{":/icons/mod-enabled.png"});
	ui->disableButton->setIcon(QIcon{":/icons/mod-disabled.png"});
	ui->updateButton->setIcon(QIcon{":/icons/mod-update.png"});
	ui->installButton->setIcon(QIcon{":/icons/mod-download.png"});

	// September 29th: "On the mod settings pages, the disable and uninstall button need to be the same
	// standard vertical size". A button that carves its word (DMB's look) is shorter than one that shows its
	// plain word beside its icon (Uninstall's does not fit carved), so each stood as high as its own content.
	// All five stand as high as the tallest, taken now, before any look has carved a word.
	const QList<QPushButton *> actionButtons = {ui->updateButton, ui->uninstallButton, ui->enableButton, ui->disableButton, ui->installButton};
	int actionHeight = 0;
	for(QPushButton * button : actionButtons)
		actionHeight = std::max(actionHeight, button->sizeHint().height());
	for(QPushButton * button : actionButtons)
		button->setFixedHeight(actionHeight);

	ui->splitter->setStyleSheet("QSplitter::handle {background: palette('window');}");

	disableModInfo();
	setupModModel();
	setupFilterModel();
	setupModsView();

	// DMB: tabs over the same list (September 26th and 27th): every mod on one page, VCMI's, or
	// DMB's (its catalog's own and any mod made for DMB); the list's origin column tells them apart
	auto * origins = new QTabBar(this);
	origins->addTab(tr("All Mods"));
	origins->addTab(tr("VCMI Mods"));
	origins->addTab(tr("DMB Mods"));
	origins->setExpanding(false);
	// DMB (S1002): the counter beside the tabs, always in sight, for the tab that is shown
	auto * top = new QHBoxLayout();
	top->addWidget(origins);
	top->addStretch();
	modCounts = new QLabel(this);
	top->addWidget(modCounts);
	ui->verticalLayout->insertLayout(0, top);
	connect(origins, &QTabBar::currentChanged, this, [this](int index)
	{
		filterModel->setOrigins(index);
		updateModCounts();
	});
	updateModCounts();

	ui->progressWidget->setVisible(false);
	dlManager = nullptr;

	modModel->reloadViewModel();
	if(settings["launcher"]["autoCheckRepositories"].Bool())
		loadRepositories();

#ifdef VCMI_MOBILE
	for(auto * scrollWidget : {
		(QAbstractItemView*)ui->allModsView,
		(QAbstractItemView*)ui->screenshotsList})
	{
		Helper::enableScrollBySwiping(scrollWidget);

		scrollWidget->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
		scrollWidget->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	}
#endif
}

bool CModListView::isDemoDataPresent()
{
	// Use CResourceHandler so LOD archives are also checked (same as firstlaunch_moc.cpp and EntryPoint.cpp)
	bool hasFullData = CResourceHandler::get()->existsResource(ResourcePath("DATA/TENTCOLR.TXT"));
	if (hasFullData)
		return false;

	return CResourceHandler::get()->existsResource(ResourcePath("MAPS/H3DEMO.H3M"));
}

bool CModListView::isMergedDemoDataPresent()
{
	const QDir userRoot(pathToQString(VCMIDirs::get().userDataPath()));
	const QDir mapsDir(userRoot.filePath(QStringLiteral("Maps")));
	const QDir dataDir(userRoot.filePath(QStringLiteral("Data")));

	const bool hasDemoMap = std::ranges::any_of(mapsDir.entryList(QDir::Files | QDir::Readable), [](const QString & name)
		{
			return name.compare(QStringLiteral("h3demo.h3m"), Qt::CaseInsensitive) == 0;
		});

	if(!hasDemoMap)
		return false;

	for(const QString & name : dataDir.entryList(QDir::Files | QDir::Readable))
	{
		if(name.compare(QStringLiteral("H3ab_spr.lod"), Qt::CaseInsensitive) != 0)
			continue;

		const auto fileSize = QFileInfo(dataDir.filePath(name)).size();
		// The merged Windows/macOS demo uses a much smaller sprite archive than
		// the retail game. The map check above keeps unrelated partial installs out.
		const bool mergedDemoDetected = fileSize < 8'000'000;
		if(mergedDemoDetected)
		{
			logGlobal->trace("H3ab_spr.lod size: %lld", static_cast<long long>(fileSize));
			logGlobal->info("Merged Heroes III demo detected");
		}
		return mergedDemoDetected;
	}

	return false;
}

void CModListView::showEvent(QShowEvent * event)
{
	QWidget::showEvent(event);
	filterModel->reloadFilter();
}

void CModListView::reload(const QString & modToSelect, const QStringList & newMods)
{
	modStateModel->reloadLocalState(newMods);
	modModel->reloadViewModel();

	filterModel->reloadFilter();

	if (!modToSelect.isEmpty())
	{
		QModelIndexList matches = modModel->match(modModel->index(0, 0, QModelIndex()), ModRoles::ModNameRole, modToSelect, 1, Qt::MatchExactly | Qt::MatchRecursive);

		if (!matches.isEmpty())
			ui->allModsView->setCurrentIndex(filterModel->mapFromSource(matches.first()));
	}

	// DMB: resetting the model clears the current row without a signal. When the mod just uninstalled had
	// left the list (one no catalog lists), the panel kept showing it with its buttons live, and a click
	// on them looked up a mod that no longer exists and crashed the launcher.
	if (!ui->allModsView->currentIndex().isValid())
	{
		selectMod(QModelIndex());
		ui->modInfoBrowser->clear();
		ui->changelogBrowser->clear();
	}
}

void CModListView::loadRepositories()
{
	accumulatedRepositoryData.clear();
	lastRepositoryData.clear();

	QStringList repositories;

	if (settings["launcher"]["defaultRepositoryEnabled"].Bool())
		repositories.push_back(QString::fromStdString(settings["launcher"]["defaultRepositoryURL"].String()));

	if (settings["launcher"]["extraRepositoryEnabled"].Bool())
		repositories.push_back(QString::fromStdString(settings["launcher"]["extraRepositoryURL"].String()));

	for(const auto & entry : repositories)
	{
		if (entry.isEmpty())
			continue;

		// URL must be encoded to something else to get rid of symbols illegal in file names
		auto hashed = QCryptographicHash::hash(entry.toUtf8(), QCryptographicHash::Md5);
		auto hashedStr = QString::fromUtf8(hashed.toHex());

		downloadFile(hashedStr + ".json", entry, tr("mods repository index"));
	}
}

CModListView::~CModListView()
{
	QSettings s = CLauncherDirs::getSettings(Ui::appName);
	s.setValue(MODS_VIEW_STATE, ui->allModsView->header()->saveState());

	delete ui;
}

static QString replaceIfNotEmpty(QVariant value, QString pattern)
{
	if(value.canConvert<QString>())
	{
		if (value.toString().isEmpty())
			return "";
		else
			return pattern.arg(value.toString());
	}

	if(value.canConvert<QStringList>())
	{
		if (value.toStringList().isEmpty())
			return "";
		else
			return pattern.arg(value.toStringList().join(", "));
	}

	// all valid types of data should have been filtered by code above
	assert(!value.isValid());

	return "";
}

static QString replaceIfNotEmpty(QStringList value, QString pattern)
{
	if(!value.empty())
		return pattern.arg(value.join(", "));
	return "";
}

QString CModListView::genChangelogText(const ModState & mod)
{
	QString headerTemplate = "### %1:";
	QString entryBegin = "\n\n";
	QString entryEnd = "\n";
	QString entryLine = "- %1\n";

	QString result;

	QMap<QString, QStringList> changelog = mod.getChangelog();
	QList<QString> versions = changelog.keys();

	std::sort(versions.begin(), versions.end(), [](QString lesser, QString greater)
	{
		return CModVersion::fromString(lesser.toStdString()) < CModVersion::fromString(greater.toStdString());
	});
	std::reverse(versions.begin(), versions.end());

	for(const auto & version : versions)
	{
		result += headerTemplate.arg(version);
		result += entryBegin;
		for(const auto & line : changelog.value(version))
			result += entryLine.arg(line);
		result += entryEnd;
	}
	return result;
}

QStringList CModListView::getModNames(QString queryingModID, QStringList input)
{
	QStringList result;

	auto queryingMod = modStateModel->getMod(queryingModID);

	for(const auto & modID : input)
	{
		if (modStateModel->isModExists(modID) && modStateModel->getMod(modID).isHidden())
			continue;

		QString parentModID = modStateModel->getTopParent(modID);
		QString displayName;

		if (modStateModel->isSubmod(modID) && queryingMod.getParentID() != parentModID )
		{
			// show in form "parent mod (submod)"

			QString parentDisplayName = parentModID;
			QString submodDisplayName = modID;

			if (modStateModel->isModExists(parentModID))
				parentDisplayName = modStateModel->getMod(parentModID).getName();

			if (modStateModel->isModExists(modID))
				submodDisplayName = modStateModel->getMod(modID).getName();

			displayName = QString("%1 (%2)").arg(submodDisplayName, parentDisplayName);
		}
		else
		{
			// show simply as mod name
			displayName = modID;
			if (modStateModel->isModExists(modID))
				displayName = modStateModel->getMod(modID).getName();
		}
		result += displayName;
	}
	return result;
}

QString CModListView::genModInfoText(const ModState & mod)
{
	QString modNameTemplate = "# %1\n\n";
	QString lineTemplate = "**%1**: %2\n\n";
	QString urlTemplate =  "**%1**: [%3](%2)\n\n";
	QString textTemplate = "**%1**: \n\n%2\n\n";
	QString listTemplate = "**%1**: %2\n\n";
	QString noteTemplate = "**%1**\n\n";

	QString result;

	QTextDocument description;
	description.setMarkdown(mod.getDescription());
	QString cleanDescription = description.toMarkdown();
	if (cleanDescription.isEmpty())
		cleanDescription = description.toPlainText();

	result += replaceIfNotEmpty(mod.getName(), modNameTemplate);
	result += cleanDescription;
	result += "\n\n"; // to get some empty space

	if(modStateModel->isModWaiting(mod.getID())) // DMB (S999)
		result += noteTemplate.arg(genWaitingNote(mod));

	if (mod.isUpdateAvailable())
	{
		result += replaceIfNotEmpty(mod.getInstalledVersion(), lineTemplate.arg(tr("Installed version")));
		result += replaceIfNotEmpty(mod.getRepositoryVersion(), lineTemplate.arg(tr("Latest version")));
	}
	else
	{
		if (mod.isInstalled())
			result += replaceIfNotEmpty(mod.getInstalledVersion(), lineTemplate.arg(tr("Installed version")));
		else
			result += replaceIfNotEmpty(mod.getRepositoryVersion(), lineTemplate.arg(tr("Latest version")));
	}

	// DMB (S764M): an update with the same version number says why
	if(mod.isUpdateAvailable() && mod.hasOtherFiles())
		result += "**" + tr("Update") + "**: " + tr("the mod's authors changed its files but not its version number. Press \"Update\" to get the newer files.") + "\n\n";

	// DMB (S084): a newer version is out but needs a newer game engine than this DMB has: not offered, and the installed copy stays
	if(mod.isUpdateBlocked() || (!mod.isInstalled() && !mod.isRepositoryCompatible()))
	{
		const auto range = mod.getRepositoryCompatibleVersionRange();
		const QString problem = engineProblem(range.first, range.second);
		result += mod.isInstalled()
			? "**" + tr("Update not offered") + "**: " + tr("version %1 is out, but %2. Your installed version %3 stays.").arg(mod.getRepositoryVersion(), problem, mod.getInstalledVersion()) + "\n\n"
			: "**" + tr("Not offered") + "**: " + tr("version %1 cannot be installed: %2.").arg(mod.getRepositoryVersion(), problem) + "\n\n";
	}

	// DMB (rule 38, installed anyway): an installed version this game cannot run says so
	if(mod.isInstalled() && !mod.isCompatible())
	{
		const auto range = mod.getCompatibleVersionRange();
		// DMB (S999): a mod that is on and waiting is not "Switched off"; the line gives the reason it does not run
		const QString heading = modStateModel->isModWaiting(mod.getID()) ? tr("Does not run yet") : tr("Switched off");
		result += "**" + heading + "**: " + tr("version %1 is installed, but %2.").arg(mod.getInstalledVersion(), engineProblem(range.first, range.second)) + "\n\n";
	}
	result += replaceIfNotEmpty(mod.getUpdateDate(), lineTemplate.arg(tr("Last updated")));

	if (mod.isInstalled())
		result += replaceIfNotEmpty(modStateModel->getInstalledModSizeFormatted(mod.getID()), lineTemplate.arg(tr("Installed size")));

	if((!mod.isInstalled() || mod.isUpdateAvailable()) && !mod.getDownloadSizeFormatted().isEmpty())
		result += replaceIfNotEmpty(mod.getDownloadSizeFormatted(), lineTemplate.arg(tr("Download size")));

	result += replaceIfNotEmpty(mod.getAuthors(), lineTemplate.arg(tr("Authors")));

	if(!mod.getLicenseName().isEmpty())
		result += urlTemplate.arg(tr("License"), mod.getLicenseUrl(), mod.getLicenseName());

	if(!mod.getContact().isEmpty())
		result += lineTemplate.arg(tr("Contact"), mod.getContact());

	QString repoUrl = getRepoUrl(mod);
	if(!repoUrl.isEmpty())
		result += urlTemplate.arg(tr("GitHub repository"), repoUrl, repoUrl);

	if(mod.getGithubStars() != -1)
		result += replaceIfNotEmpty(mod.getGithubStars(), lineTemplate.arg(tr("GitHub stars")));

	//compatibility info
	if(!mod.isCompatible())
	{
		auto [minStr, maxStr] = mod.getCompatibleVersionRange();

		result += lineTemplate.arg(tr("Compatibility"), tr("Not compatible with this VCMI version"));
		if(minStr == maxStr)
			result += lineTemplate.arg(tr("Required VCMI version"), minStr);
		else if(maxStr.isEmpty())
			result += lineTemplate.arg(tr("Required VCMI version"), tr("%1 or newer").arg(minStr));
		else if(minStr.isEmpty())
			result += lineTemplate.arg(tr("Supported VCMI versions"), tr("up to %1").arg(maxStr));
		else
			result += lineTemplate.arg(tr("Supported VCMI versions"), tr("%1 - %2").arg(minStr, maxStr));
	}

	QString preferredLanguage = QString::fromStdString(Languages::getPreferredLanguage());

	if(!mod.isTranslation() && mod.getBaseLanguage() != preferredLanguage && mod.hasTranslation(preferredLanguage))
	{
		QString languageName = QString::fromStdString(Languages::getLanguageOptions(preferredLanguage.toStdString()).nameNative);
		int progress = mod.getTranslationProgress(preferredLanguage);
		QString status;

		if(progress == 100)
			status = tr("%1, complete").arg(languageName);
		else if(progress > 0)
			status = tr("%1, %2% translated").arg(languageName, QString::number(progress));
		else
			status = tr("%1, available").arg(languageName);

		result += lineTemplate.arg(tr("Translation"), status);
	}

	QStringList conflicts = mod.getConflicts();
	for (const auto & otherMod : modStateModel->getAllMods())
	{
		QStringList otherConflicts = modStateModel->getMod(otherMod).getConflicts();

		if (otherConflicts.contains(mod.getID()) && !conflicts.contains(otherMod))
			conflicts.push_back(otherMod);
	}

	result += replaceIfNotEmpty(getModNames(mod.getID(), mod.getDependencies()), lineTemplate.arg(tr("Required mods")));
	result += replaceIfNotEmpty(getModNames(mod.getID(), conflicts), lineTemplate.arg(tr("Conflicting mods")));

	QString translationMismatch = tr("This translation cannot be enabled because it is for a different language than the one selected in settings.");
	QString notInstalledDeps = tr("This mod cannot be enabled because these required mods are missing");
	QString unavailableDeps = tr("This mod cannot be installed because these required mods are missing");
	QString thisIsSubmod = tr("This is a submod. It cannot be installed or uninstalled separately from its parent mod.");

	QString notes;

	QStringList notInstalledDependencies = this->getModsToInstall(mod.getID());
	QStringList unavailableDependencies = this->findUnavailableMods(notInstalledDependencies);

	if (mod.isInstalled())
	{
		// DMB (S999): a mod that is on and waiting says so at the top of its page; "cannot be enabled" under it would speak against that
		if(!modStateModel->isModWaiting(mod.getID()))
			notes += replaceIfNotEmpty(getModNames(mod.getID(), notInstalledDependencies), listTemplate.arg(notInstalledDeps));
	}
	else
		notes += replaceIfNotEmpty(getModNames(mod.getID(), unavailableDependencies), listTemplate.arg(unavailableDeps));

	if(mod.isSubmod())
		notes += noteTemplate.arg(thisIsSubmod);

	if(mod.isValidationFailed())
		notes += noteTemplate.arg(tr("This mod failed automatic validation and may not work correctly."));

	if (mod.isTranslation() && Languages::getPreferredLanguage() != mod.getBaseLanguage().toStdString())
		notes += noteTemplate.arg(translationMismatch);

	if(notes.size())
		result += textTemplate.arg(tr("Notes"), notes);

	return result;
}

// DMB (S999): why a mod that is on does not run, in the player's words
QString CModListView::genWaitingNote(const ModState & mod)
{
	if(!mod.isInstalled())
		return tr("This mod is on in your mod set but is not installed. Press \"Install\" and it runs again.");
	if(!mod.isCompatible())
		return mod.isUpdateAvailable()
			? tr("On, waiting for an update. Press \"Update\".")
			: tr("On, waiting for an update: this version of the mod does not fit this game. It runs again by itself once it is updated.");
	if(mod.isTranslation() && Languages::getPreferredLanguage() != mod.getBaseLanguage().toStdString())
		return tr("On, waiting: this translation is for a language other than the one set.");

	QStringList needed;
	for(const auto & other : mod.getDependencies())
		if(!modStateModel->isModExists(other) || !modStateModel->isModEnabled(other))
			needed.push_back(other);
	if(!needed.empty())
		return tr("On, waiting for: %1").arg(getModNames(mod.getID(), needed).join(", "));

	return tr("On, waiting: another mod that is on keeps it from running.");
}

QString CModListView::getRepoUrl(const ModState & mod)
{
	QUrl url(mod.getDownloadUrl());
	QStringList path = url.path().split('/', Qt::SkipEmptyParts);

	// expected format is https://github.com/<owner>/<repository>/...
	if(path.size() < 2)
		return {};

	return QString("%1://%2/%3/%4").arg(url.scheme(), url.host(), path[0], path[1]);
}

void CModListView::disableModInfo()
{
	ui->disableButton->setVisible(false);
	ui->enableButton->setVisible(false);
	ui->installButton->setVisible(false);
	ui->uninstallButton->setVisible(false);
	ui->updateButton->setVisible(false);
}

auto CModListView::buttonEnabledState(QString modName, ModState & mod)
{
	struct result {
		bool disableVisible;
		bool enableVisible;
		bool installVisible;
		bool uninstallVisible;
		bool updateVisible;
		bool directoryVisible;
		bool repositoryVisible;
		bool disableEnabled;
		bool enableEnabled;
		bool installEnabled;
		bool uninstallEnabled;
		bool updateEnabled;
		bool directoryEnabled;
		bool repositoryEnabled;
	} res;

	QStringList notInstalledDependencies = getModsToInstall(modName);
	QStringList unavailableDependencies = findUnavailableMods(notInstalledDependencies);
	bool translationMismatch = mod.isTranslation() && Languages::getPreferredLanguage() != mod.getBaseLanguage().toStdString();
	bool modIsBeingDownloaded = enqueuedModDownloads.contains(mod.getID());

	const bool waiting = modStateModel->isModWaiting(mod.getID()); // DMB (S999): on, so the button is "Disable"
	res.disableVisible = waiting || (modStateModel->isModInstalled(mod.getID()) && modStateModel->isModEnabled(mod.getID()));
	res.enableVisible = !waiting && modStateModel->isModInstalled(mod.getID()) && !modStateModel->isModEnabled(mod.getID());
	res.installVisible = mod.isAvailable() && !mod.isSubmod();
	res.uninstallVisible = mod.isInstalled() && !mod.isSubmod();
	res.updateVisible = mod.isUpdateAvailable();
#ifndef VCMI_MOBILE
	res.directoryVisible = mod.isInstalled();
#else
	res.directoryVisible = false;
#endif
	res.repositoryVisible = !getRepoUrl(mod).isEmpty();

	// Block buttons if action is not allowed at this time
	res.disableEnabled = true;
	res.enableEnabled = notInstalledDependencies.empty() && !translationMismatch;
	res.installEnabled = unavailableDependencies.empty() && !modIsBeingDownloaded;
	res.uninstallEnabled = manager->isModManageable(mod.getID());
	res.updateEnabled = unavailableDependencies.empty() && !modIsBeingDownloaded && manager->isModManageable(mod.getID());
	res.directoryEnabled = true;
	res.repositoryEnabled = true;

	return res;
}

void CModListView::onCustomContextMenu(const QPoint &point)
{
	QModelIndex index = ui->allModsView->indexAt(point);
	if(!index.isValid())
		return;

	const auto modName = index.data(ModRoles::ModNameRole).toString();
	auto mod = modStateModel->getMod(modName);

	auto contextMenu = new QMenu(tr("Context menu"), this);
	QList<QAction*> actions;

	auto addContextEntry = [this, &contextMenu, &actions, mod](bool visible, bool enabled, QIcon icon, QString name, std::function<void(ModState)> function){
		if(!visible)
			return;

		actions.append(new QAction(name, this));
		connect(actions.back(), &QAction::triggered, this, [mod, function](){ function(mod); });
		contextMenu->addAction(actions.back());
		actions.back()->setEnabled(enabled);
		actions.back()->setIcon(icon);
	};

	auto state = buttonEnabledState(modName, mod);

	addContextEntry(
		state.disableVisible, state.disableEnabled, QIcon{":/icons/mod-disabled.png"},
		tr("Disable"),
		[this](ModState mod){ disableModByName(mod.getID()); }
	);
	addContextEntry(
		state.enableVisible, state.enableEnabled, QIcon{":/icons/mod-enabled.png"},
		tr("Enable"),
		[this](ModState mod){ enableModByName(mod.getID());
	});
	addContextEntry(
		state.installVisible, state.installEnabled, QIcon{":/icons/mod-download.png"},
		tr("Install"),
		[this](ModState mod){ doInstallMod(mod.getID()); }
	);
	addContextEntry(
		state.uninstallVisible, state.uninstallEnabled, QIcon{":/icons/mod-delete.png"},
		tr("Uninstall"),
		[this](ModState mod){ doUninstallMod(mod.getID()); }
	);
	addContextEntry(
		state.updateVisible, state.updateEnabled, QIcon{":/icons/mod-update.png"},
		tr("Update"),
		[this](ModState mod){ doUpdateMod(mod.getID()); }
	);
	addContextEntry(
		state.directoryVisible, state.directoryEnabled, QIcon{":/icons/menu-mods.png"},
		tr("Open directory"),
		[this](ModState mod){ openModDictionary(mod.getID()); }
	);
	// DMB: the mod as a .dmb package another player can double-click to install (modManager/dmbpackage.h)
	addContextEntry(
		mod.isInstalled() && !mod.isSubmod(), true, QIcon{":/icons/menu-mods.png"},
		tr("Export as .dmb"),
		[this](ModState mod){ exportDmbPackage(mod.getID()); }
	);
	addContextEntry(
		state.repositoryVisible, state.repositoryEnabled, QIcon{":/icons/about-project.png"},
		tr("Open repository"),
		[this](ModState mod){
			QString repoUrl = getRepoUrl(mod);
			QDesktopServices::openUrl(repoUrl);
		}
	);

	contextMenu->exec(ui->allModsView->viewport()->mapToGlobal(point));
}

void CModListView::dataChanged(const QModelIndex & topleft, const QModelIndex & bottomRight)
{
	selectMod(ui->allModsView->currentIndex());
	updateModCounts(); // DMB (S1002): a mod switched on or off
}

static void scrollTextBrowserToTop(QTextBrowser* browser)
{
	QTimer::singleShot(0, browser, [browser]()
	{
		browser->moveCursor(QTextCursor::Start);
		browser->verticalScrollBar()->setValue(0);
	});
}

void CModListView::selectMod(const QModelIndex & index)
{
	ui->tabWidget->setCurrentIndex(0);

	if(!index.isValid())
	{
		disableModInfo();
	}
	else
	{
		const auto modName = index.data(ModRoles::ModNameRole).toString();
		auto mod = modStateModel->getMod(modName);

		ui->tabWidget->setTabEnabled(1, !mod.getChangelog().isEmpty());
		ui->tabWidget->setTabEnabled(2, !mod.getScreenshots().isEmpty());

		ui->modInfoBrowser->document()->setMarkdown(genModInfoText(mod), QTextDocument::MarkdownFeature::MarkdownNoHTML);
		ui->changelogBrowser->document()->setMarkdown(genChangelogText(mod), QTextDocument::MarkdownFeature::MarkdownNoHTML);

		Helper::enableScrollBySwiping(ui->modInfoBrowser);
		Helper::enableScrollBySwiping(ui->changelogBrowser);

		scrollTextBrowserToTop(ui->modInfoBrowser);
		scrollTextBrowserToTop(ui->changelogBrowser);

		auto state = buttonEnabledState(modName, mod);

		ui->disableButton->setVisible(state.disableVisible);
		ui->enableButton->setVisible(state.enableVisible);
		ui->installButton->setVisible(state.installVisible);
		ui->uninstallButton->setVisible(state.uninstallVisible);
		ui->updateButton->setVisible(state.updateVisible);

		// Block buttons if action is not allowed at this time
		ui->disableButton->setEnabled(state.disableEnabled);
		ui->enableButton->setEnabled(state.enableEnabled);
		ui->installButton->setEnabled(state.installEnabled);
		ui->uninstallButton->setEnabled(state.uninstallEnabled);
		ui->updateButton->setEnabled(state.updateEnabled);

		loadScreenshots();
	}
}

void CModListView::modSelected(const QModelIndex & current, const QModelIndex &)
{
	selectMod(current);
}

void CModListView::on_allModsView_activated(const QModelIndex & index)
{
	selectMod(index);
	loadScreenshots();
}

void CModListView::on_lineEdit_textChanged(const QString & arg1)
{
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
	auto baseStr = QRegularExpression::wildcardToRegularExpression(arg1, QRegularExpression::UnanchoredWildcardConversion);
#else
	auto baseStr = QRegularExpression::wildcardToRegularExpression(arg1);
	//Hack due to lack QRegularExpression::UnanchoredWildcardConversion in Qt5
	baseStr.chop(3);
	baseStr.remove(0,5);
#endif
	QRegularExpression regExp{baseStr, QRegularExpression::CaseInsensitiveOption};
	filterModel->setFilterRegularExpression(regExp);
}

void CModListView::on_comboBox_currentIndexChanged(int index)
{
	auto enumIndex = static_cast<ModFilterMask>(index);
	filterModel->setTypeFilter(enumIndex);
}

QStringList CModListView::findUnavailableMods(QStringList candidates)
{
	QStringList invalidMods;

	for(QString modName : candidates)
	{
		if(!modStateModel->isModExists(modName))
			invalidMods.push_back(modName);
	}
	return invalidMods;
}

void CModListView::on_enableButton_clicked()
{
	QString modName = ui->allModsView->currentIndex().data(ModRoles::ModNameRole).toString();
	if(!modStateModel->isModExists(modName))
		return; // DMB: no mod selected, see reload()
	enableModByName(modName);
	checkManagerErrors();
}

void CModListView::enableModByName(QString modName)
{
	manager->enableMods({modName});
	modModel->modChanged(modName);
}

void CModListView::on_disableButton_clicked()
{
	QString modName = ui->allModsView->currentIndex().data(ModRoles::ModNameRole).toString();
	if(!modStateModel->isModExists(modName))
		return; // DMB: no mod selected, see reload()
	disableModByName(modName);
	checkManagerErrors();
}

void CModListView::disableModByName(QString modName)
{
	manager->disableMod(modName);
	modModel->modChanged(modName);
}

QStringList CModListView::getModsToInstall(QString mod)
{
	QStringList result;
	QStringList candidates;
	QStringList processed;

	candidates.push_back(mod);
	while (!candidates.empty())
	{
		QString potentialToInstall = candidates.back();
		candidates.pop_back();
		processed.push_back(potentialToInstall);

		if (modStateModel->isSubmod(potentialToInstall))
		{
			QString topParent = modStateModel->getTopParent(potentialToInstall);
			if (modStateModel->isModInstalled(topParent))
			{
				if (modStateModel->isModUpdateAvailable(topParent))
					potentialToInstall = modStateModel->getTopParent(potentialToInstall);
				// else - potentially broken mod that depends on non-existing submod
			}
			else
				potentialToInstall = modStateModel->getTopParent(potentialToInstall);
		}

		if (!modStateModel->isModInstalled(potentialToInstall))
			result.push_back(potentialToInstall);

		if (modStateModel->isModExists(potentialToInstall))
		{
			QStringList dependencies = modStateModel->getMod(potentialToInstall).getDependencies();
			for (const auto & dependency : dependencies)
			{
				if (!processed.contains(dependency) && !candidates.contains(dependency))
					candidates.push_back(dependency);
			}
		}
	}
	result.removeDuplicates();
	return result;
}

void CModListView::on_updateButton_clicked()
{
	QModelIndex selectedMod = ui->allModsView->currentIndex();
	if (!selectedMod.isValid())
	{
		logGlobal->error("Update failed! Invalid index selected but update button is not locked!");
		return;
	}

	QString modName = selectedMod.data(ModRoles::ModNameRole).toString();
	if (modName.isEmpty())
	{
		logGlobal->error("Update failed! Model index is valid but mod name is empty!");
		return;
	}

	doUpdateMod(modName);

	ui->updateButton->setEnabled(false);
}

void CModListView::doUpdateMod(const QString & modName)
{
	auto targetMod = modStateModel->getMod(modName);

	if(targetMod.isUpdateAvailable())
		downloadMod(targetMod);

	for(const auto & name : getModsToInstall(modName))
	{
		auto mod = modStateModel->getMod(name);
		// update required mod, install missing (can be new dependency)
		if((mod.isUpdateAvailable() && manager->isModManageable(name)) || !mod.isInstalled())
			downloadMod(mod);
	}
}

void CModListView::openModDictionary(const QString & modName)
{
	QString tmp = modName;
	tmp.replace(".", "/Mods/");

	ResourcePath resID(std::string("Mods/") + tmp.toStdString(), EResType::DIRECTORY);
	// Get location of the mod, in case-insensitive way
	const auto location = CResourceHandler::get()->getResourceName(resID);
	if(!location)
		return;

	Helper::revealDirectoryInFileBrowser(pathToQString(*location));
}

void CModListView::on_uninstallButton_clicked()
{
	QString modName = ui->allModsView->currentIndex().data(ModRoles::ModNameRole).toString();

	doUninstallMod(modName);

	checkManagerErrors();
}

void CModListView::on_installButton_clicked()
{
	QString modName = ui->allModsView->currentIndex().data(ModRoles::ModNameRole).toString();

	doInstallMod(modName);

	ui->installButton->setEnabled(false);
}

void CModListView::downloadMod(const ModState & mod)
{
	if (enqueuedModDownloads.contains(mod.getID()))
		return;

	enqueuedModDownloads.push_back(mod.getID());
	downloadFile(mod.getID() + ".zip", mod.getDownloadUrl(), mod.getName(), mod.getDownloadSizeBytes());
}

void CModListView::downloadFile(QString file, QUrl url, QString description, qint64 sizeBytes)
{
	if(!dlManager)
	{
		dlManager = new CDownloadManager();
		ui->progressWidget->setVisible(true);
		connect(dlManager, SIGNAL(downloadProgress(QString,qint64,qint64)),
			this, SLOT(downloadProgress(QString,qint64,qint64)));
		connect(dlManager, SIGNAL(downloadFileFinished(QString)),
			this, SLOT(onDownloadFileFinished(QString)));

		connect(dlManager, SIGNAL(finished(QStringList,QStringList,QStringList)),
			this, SLOT(downloadFinished(QStringList,QStringList,QStringList)));

		connect(modModel, &ModStateItemModel::dataChanged, filterModel, &QAbstractItemModel::dataChanged);
	}

	requestedDownloads[file] = DownloadRequest{file, url, description, sizeBytes, QString()};
	enqueuedDownloadDescriptions[file] = description;
	enqueuedDownloadFiles.push_back(file);
	if(activeDownloadFile.isEmpty())
		activeDownloadFile = file;

	Helper::keepScreenOn(true);
	dlManager->downloadFile(url, file, sizeBytes);
}

void CModListView::downloadProgress(QString currentFile, qint64 current, qint64 max)
{
	Q_UNUSED(currentFile);

	const auto toMegabytes = [](qint64 bytes){ return QString::number(bytes / (1024.0 * 1024.0), 'f', 1); };

	// progress is summed over all downloads in the batch, which run concurrently
	const auto batchFiles = enqueuedDownloadDescriptions.keys();
	const bool batchHasOnlyMods = std::all_of(batchFiles.begin(), batchFiles.end(), [this](const QString & file)
	{
		return file.endsWith(".zip") && enqueuedModDownloads.contains(file.chopped(4));
	});

	QString progressBarFormat;
	if(batchHasOnlyMods && enqueuedModDownloads.size() > 1)
		progressBarFormat = tr("Downloading %n mods. %p% (%v MB out of %m MB) finished", "", static_cast<int>(enqueuedModDownloads.size()));
	else
		progressBarFormat = tr("Downloading %1. %p% (%v MB out of %m MB) finished").arg(enqueuedDownloadDescriptions.value(activeDownloadFile, activeDownloadFile));

	// text shows megabytes, but %v and %m of progress bar would show its range, which is in kilobytes
	progressBarFormat
		.replace("%v", toMegabytes(current))
		.replace("%m", toMegabytes(max));
	ui->progressBar->setFormat(progressBarFormat);

	// maximum of 0 switches progress bar to busy indicator that hides text
	ui->progressBar->setVisible(true);
	ui->progressBar->setMaximum(std::max<qint64>(1, max / 1024));
	ui->progressBar->setValue(current / 1024);
}

void CModListView::onDownloadFileFinished(QString fileName)
{
	enqueuedDownloadFiles.removeAll(fileName);

	if(activeDownloadFile == fileName)
		activeDownloadFile = enqueuedDownloadFiles.empty() ? QString() : enqueuedDownloadFiles.front();
}

void CModListView::extractionProgress(qint64 current, qint64 max)
{
	// display progress, in extracted files
	ui->progressBar->setVisible(true);
	ui->progressBar->setMaximum(max);
	ui->progressBar->setValue(current);
}

void CModListView::contentExtractionProgress(QString modName, qint64 current, qint64 max)
{
	const QString modDisplayName = modStateModel->isModExists(modName) ? modStateModel->getMod(modName).getName() : modName;

	ui->progressBar->setVisible(true);
	ui->progressBar->setFormat(tr("Extracting content.zip (%1/%2) for %3").arg(current).arg(max).arg(modDisplayName));
	ui->progressBar->setMaximum(max);
	ui->progressBar->setValue(current);
}

void CModListView::downloadFinished(QStringList savedFiles, QStringList failedFiles, QStringList errors)
{
	bool doInstallFiles = false;

	// if all files were d/loaded there should be no errors. And on failure there must be an error
	assert(failedFiles.empty() == errors.empty());

	bool retryRepositories = false;
	QStringList modsToRetry;
	const bool firstLaunch = !settings["launcher"]["setupCompleted"].Bool();

	if(firstLaunch && !failedFiles.empty())
	{
		logGlobal->warn("Failed to update mod repositories during first launch: %s", errors.join("; ").toStdString());
		doInstallFiles = !savedFiles.empty();
	}
	else if(dlManager->hasCertificateErrors() && !settings["launcher"]["ignoreSslErrors"].Bool() && askToIgnoreSslErrors())
	{
		for(const auto & file : failedFiles)
		{
			const QString modName = QFileInfo(file).completeBaseName();
			if(file.endsWith(".zip", Qt::CaseInsensitive) && enqueuedModDownloads.contains(modName))
				modsToRetry.push_back(modName);
			else
				retryRepositories = true;
		}
		// repository refresh downloads all repository files again, so files that it would download must not be installed now
		doInstallFiles = !retryRepositories;
	}
	else if(!failedFiles.empty())
	{
		// DMB (S722, December 22nd: "Install the ones that worked and offer a "Retry" button for the rest"; stock VCMI asks whether to install the
		// ones that worked, with No as the default, and never tries the others again). The errors come in the order the downloads ended, not the files'
		QStringList reasons = errors;
		reasons.removeDuplicates();
		for(const auto & file : failedFiles)
		{
			DownloadRequest request = requestedDownloads.value(QFileInfo(file).fileName());
			if(request.file.isEmpty())
				continue;
			request.error = reasons.join("; ");
			logGlobal->warn("Download failed: %s: %s", qUtf8Printable(request.file), qUtf8Printable(request.error));
			failedDownloads.push_back(request);
		}
		doInstallFiles = !savedFiles.empty();
	}
	else
	{
		// everything OK
		doInstallFiles = true;
	}

	enqueuedModDownloads.clear();
	enqueuedDownloadFiles.clear();
	enqueuedDownloadDescriptions.clear();
	activeDownloadFile.clear();
	requestedDownloads.clear();
	dlManager->deleteLater();
	dlManager = nullptr;

	ui->progressBar->setMaximum(0);
	ui->progressBar->setValue(0);

	if(doInstallFiles)
	{
		// a page of the mod list or a screenshot is not something the player installed
		for(const auto & file : savedFiles)
			if(!file.endsWith(".json", Qt::CaseInsensitive) && !file.endsWith(".md", Qt::CaseInsensitive) && !file.endsWith(".png", Qt::CaseInsensitive))
				othersInstalled = true;
		installFiles(savedFiles);
		for(const auto & file : savedFiles)
		{
			if(file.endsWith(".zip", Qt::CaseInsensitive))
			{
				logGlobal->info("Erasing archive '%s'", file.toStdString());
				QFile::remove(file);
			}
		}
	}

	Helper::keepScreenOn(false);
	hideProgressBar();

	if(retryRepositories)
		loadRepositories();

	for(const auto & modName : modsToRetry)
		if(modStateModel->isModExists(modName))
			downloadMod(modStateModel->getMod(modName));

	offerRetry();
}

void CModListView::offerModUpdates()
{
	// DMB (S918): a mod made for the game's earlier version can fail to load in this one. Once for each release, after the list of mods has been
	// downloaded, the updates of all installed mods are offered in one press
	if(dlManager || !settings["launcher"]["setupCompleted"].Bool() || settings["launcher"]["modUpdatesOffered"].String() == DMB_RELEASE_TEXT)
		return;
	{
		Settings node = settings.write["launcher"]["modUpdatesOffered"];
		node->String() = DMB_RELEASE_TEXT;
	}
	const QStringList updates = getUpdateableMods();
	if(updates.isEmpty())
		return;

	QMessageBox box(QMessageBox::Question, tr("Update your mods"),
		tr("Mods with a newer version: %n.", "", static_cast<int>(updates.size())) + "\n\n"
			+ tr("Mods made for the game's earlier version may not load in this one. Update them all now?"),
		QMessageBox::NoButton, this);
	QPushButton * all = box.addButton(tr("Update All"), QMessageBox::AcceptRole);
	box.addButton(tr("Later"), QMessageBox::RejectRole);
	box.setDefaultButton(all);
	box.exec();
	if(box.clickedButton() != all)
		return;
	// the download shows on the Mods page alone; on the Game page a player would press Play in the middle of it
	Helper::getMainWindow()->switchToModsTab();
	for(const auto & mod : updates)
		doUpdateMod(mod);
}

void CModListView::offerRetry()
{
	// the catalog comes in two rounds, its list and then each mod's page: the player is asked once, when both are over
	if(dlManager)
		return;
	if(failedDownloads.isEmpty())
	{
		unfinishedImport.clear();
		return;
	}

	const QList<DownloadRequest> missing = failedDownloads;
	failedDownloads.clear();

	const int shownAtMost = 10; // a server that is down can fail hundreds of files
	QStringList lines;
	for(int i = 0; i < missing.size() && i < shownAtMost; ++i)
		lines.push_back(QString("%1: %2").arg(missing[i].description.left(1).toUpper() + missing[i].description.mid(1), missing[i].error));
	lines.removeDuplicates();
	if(missing.size() > shownAtMost)
		lines.push_back(tr("and %n more", "", missing.size() - shownAtMost));

	QString text = tr("These downloads failed:") + "\n\n" + lines.join("\n") + "\n\n";
	if(othersInstalled)
		text += tr("Everything else is installed.") + " ";
	if(!enableAfterRetry.isEmpty())
	{
		QStringList names;
		for(const auto & mod : enableAfterRetry)
			names.push_back(modStateModel->isModExists(mod) ? modStateModel->getMod(mod).getName() : mod);
		text += tr("Still switched off, because they need a missing mod: %1.").arg(names.join(", ")) + " ";
	}
	text += tr("Press \"Retry\" to download only what is missing.");
	othersInstalled = false;

	QMessageBox box(QMessageBox::Warning, tr("Download failed"), text, QMessageBox::NoButton, this);
	box.setTextFormat(Qt::PlainText);
	QPushButton * retry = box.addButton(tr("Retry"), QMessageBox::AcceptRole);
	QPushButton * close = box.addButton(tr("Close"), QMessageBox::RejectRole);
	box.setDefaultButton(retry);
	box.setEscapeButton(close);
	box.exec();
	if(box.clickedButton() != retry)
	{
		enableAfterRetry.clear();
		if(!unfinishedImport.isNull())
			activatingPreset.clear(); // the imported list is not switched on by the next mod somebody installs
		unfinishedImport.clear();
		return;
	}

	if(!unfinishedImport.isNull())
		activatingPreset = QString::fromStdString(unfinishedImport["name"].String());

	logGlobal->info("Download again: %d file(s)", static_cast<int>(missing.size()));
	for(const auto & request : missing)
	{
		// a part of the catalog is added to the mod list that is there; alone, it would replace the whole list
		if(request.file.endsWith(".json", Qt::CaseInsensitive) || request.file.endsWith(".md", Qt::CaseInsensitive))
			accumulatedRepositoryData = lastRepositoryData;
	}
	for(const auto & request : missing)
	{
		if(request.file.endsWith(".zip", Qt::CaseInsensitive))
			enqueuedModDownloads.push_back(request.file.left(request.file.size() - 4));
		downloadFile(request.file, request.url, request.description, request.sizeBytes);
	}
}

bool CModListView::askToIgnoreSslErrors()
{
	const QString message = tr(
		"VCMI could not confirm that it is connected to the real download server.\n\n"
		"This usually happens on older systems, such as Windows 7, that are missing recent security updates.\n\n"
		"However, it may also mean that someone is tampering with your internet connection, for example on a public Wi-Fi network. "
		"In that case, downloaded files could be replaced with harmful ones.\n\n"
		"Do you want to turn off this check and try again? You can turn it back on at any time in launcher settings, using the \"Ignore SSL errors\" option.");

	auto answer = QMessageBox::warning(this, tr("Unable to verify download server"), message, QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
	if(answer != QMessageBox::Yes)
		return false;

	Settings node = settings.write["launcher"]["ignoreSslErrors"];
	node->Bool() = true;
	Helper::getMainWindow()->getSettingsView()->loadSettings();
	return true;
}

void CModListView::showExternalProgress(const QString & format, int current, int max)
{
	ui->progressWidget->setVisible(true);
	ui->progressBar->setFormat(format);
	ui->progressBar->setMaximum(max);
	ui->progressBar->setValue(current);
}

void CModListView::hideExternalProgress()
{
	if(dlManager == nullptr)
	{
		ui->progressWidget->setVisible(false);
		ui->progressBar->setMaximum(0);
		ui->progressBar->setValue(0);
	}
}

void CModListView::hideProgressBar()
{
	if(dlManager == nullptr) // it was not recreated meanwhile
	{
		ui->progressWidget->setVisible(false);
		ui->progressBar->setMaximum(0);
		ui->progressBar->setValue(0);
	}
}

namespace
{
/// the game or its server is running from this install: a mod must not change under it
/// a message box whose text is shown as written: a package's own name or file names never turn into rich text (the Reviewer's finding 4)
QMessageBox::StandardButton plainBox(QWidget * parent, QMessageBox::Icon icon, const QString & title, const QString & text,
	QMessageBox::StandardButtons buttons = QMessageBox::Ok, QMessageBox::StandardButton defaultButton = QMessageBox::NoButton)
{
	QMessageBox box(icon, title, text, buttons, parent);
	box.setTextFormat(Qt::PlainText);
	if(defaultButton != QMessageBox::NoButton)
		box.setDefaultButton(defaultButton);
	return static_cast<QMessageBox::StandardButton>(box.exec());
}

/// a .dmb with no header of ours, or a wrong one (December 31st, S971): what is wrong, and the offer to open it in another program that is registered
/// for .dmb, by its name where Windows knows one, else in Windows' own "Open with". Never without the player's click, and not again for a file that came back
void offerOtherProgram(QWidget * parent, const QString & path, const QString & reason)
{
	const QString title = QObject::tr("This file cannot be installed");
	const QString name = QFileInfo(path).fileName();
	if(DmbHandover::cameBack(path))
	{
		plainBox(parent, QMessageBox::Warning, title, name + "\n\n" + reason + "\n\n"
			+ QObject::tr("The program you chose for it was Dead Man's Boots again, so the file came back here. Nothing was installed."));
		return;
	}
	const DmbHandover::Program program = DmbHandover::otherProgram();
	QMessageBox box(QMessageBox::Question, title, name + "\n\n" + reason + "\n\n"
		+ (program.known() ? QObject::tr("%1 opens .dmb files too. Open it there?").arg(program.name) : QObject::tr("Other programs use .dmb files too. Open it in another program?")),
		QMessageBox::Cancel, parent);
	box.setTextFormat(Qt::PlainText);
	const QAbstractButton * open = box.addButton(QObject::tr("Open"), QMessageBox::AcceptRole); // one word: the launcher's buttons break two into two lines
	box.setDefaultButton(QMessageBox::Cancel);
	box.exec();
	if(box.clickedButton() != open)
		return;
	logGlobal->info("DMB package: %s has no header of ours and goes to another program", name.toStdString());
	if(!program.known())
		DmbHandover::openWith(parent, path); // closed without a choice is the player's Cancel
	else if(!DmbHandover::open(program, path))
		plainBox(parent, QMessageBox::Warning, title, QObject::tr("%1 could not be started.").arg(program.name));
}

bool gameRunning()
{
#ifdef VCMI_WINDOWS
	// by the full path of each process's program: stock VCMI and other installs run programs with the same names (the Reviewer's finding 1)
	const QString client = QFileInfo(pathToQString(VCMIDirs::get().clientPath())).canonicalFilePath();
	const QString server = QFileInfo(pathToQString(VCMIDirs::get().serverPath())).canonicalFilePath();
	HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
	if(snapshot == INVALID_HANDLE_VALUE)
		return false;
	PROCESSENTRY32W entry;
	entry.dwSize = sizeof(entry);
	bool found = false;
	for(bool more = Process32FirstW(snapshot, &entry); more && !found; more = Process32NextW(snapshot, &entry))
	{
		HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
		if(!process)
			continue;
		wchar_t image[MAX_PATH * 4];
		DWORD size = static_cast<DWORD>(std::size(image));
		if(QueryFullProcessImageNameW(process, 0, image, &size))
		{
			const QString path = QFileInfo(QString::fromWCharArray(image, static_cast<int>(size))).canonicalFilePath();
			found = (!client.isEmpty() && path.compare(client, Qt::CaseInsensitive) == 0) || (!server.isEmpty() && path.compare(server, Qt::CaseInsensitive) == 0);
		}
		CloseHandle(process);
	}
	CloseHandle(snapshot);
	return found;
#else
	return false;
#endif
}
}

void CModListView::exportDmbPackage(const QString & modName)
{
	ResourcePath resID(std::string("Mods/") + modName.toStdString(), EResType::DIRECTORY);
	const auto location = CResourceHandler::get()->getResourceName(resID);
	if(!location)
		return;
	const auto mod = modStateModel->getMod(modName);
	const QString suggested = QDir::homePath() + "/" + modName + "-" + mod.getVersion() + ".dmb";
	const QString out = QFileDialog::getSaveFileName(this, tr("Export as .dmb"), suggested, tr("Dead Man's Boots packages (*.dmb)"));
	if(out.isEmpty())
		return;
	QString reason;
	if(DmbPackage::make(pathToQString(*location), out, QString(DMB_VERSION_STRING), reason))
		plainBox(this, QMessageBox::Information, tr("Exported"), tr("%1 is written.").arg(QDir::toNativeSeparators(out)));
	else
		plainBox(this, QMessageBox::Warning, tr("The package was not made"), reason);
}

void CModListView::installDmbPackage(const QString & path)
{
	const QString version = QString(DMB_VERSION_STRING);
	const QString modsDir = CLauncherDirs::modsPath();
	const QString mapsDir = CLauncherDirs::mapsPath();
	const int swept = DmbPackage::sweep(modsDir, mapsDir);
	if(swept > 0)
		logGlobal->info("DMB package: %d leftovers of an earlier install were dealt with", swept);
	const DmbPackage::Inspection inspection = DmbPackage::inspect(path, version, modsDir);
	if(!inspection.ok && inspection.header != DmbPackage::Header::GOOD)
	{
		offerOtherProgram(this, path, inspection.reason);
		return;
	}
	if(!inspection.ok)
	{
		plainBox(this, QMessageBox::Warning, tr("This package cannot be installed"), inspection.reason);
		return;
	}
	const auto & manifest = inspection.manifest;
	const QStringList maps = manifest.maps();
	auto installedVersion = [this](const QString & id)
	{
		return modStateModel->isModExists(id) && modStateModel->getMod(id).isInstalled() ? modStateModel->getMod(id).getVersion() : QString();
	};
	auto older = [](const QString & package, const QString & installed)
	{
		return CModVersion::fromString(package.toStdString()) < CModVersion::fromString(installed.toStdString());
	};
	// a long list is cut off: the box has to fit a small screen
	auto listOf = [](QStringList lines)
	{
		constexpr int SHOWN = 8;
		if(lines.size() > SHOWN + 1)
		{
			const int more = lines.size() - SHOWN;
			lines = lines.mid(0, SHOWN);
			lines.push_back(tr("and %1 more").arg(more));
		}
		return "    " + lines.join("\n    ");
	};

	QStringList text;
	if(manifest.format == 1)
	{
		const auto & mod = manifest.mods.front();
		text << tr("%1, version %2 (mod id %3)").arg(mod.name, mod.version, mod.id);
		const QString installed = installedVersion(mod.id);
		if(!installed.isEmpty())
			text << tr("Installed now: version %1. It will be replaced.").arg(installed) + (older(mod.version, installed) ? " " + tr("This package is an older version.") : QString());
	}
	else
	{
		text << manifest.name;
		QStringList mods;
		for(const auto & mod : manifest.mods)
		{
			const QString installed = installedVersion(mod.id);
			QString line = tr("%1, version %2").arg(mod.name, mod.version);
			if(!installed.isEmpty())
				line += " " + (older(mod.version, installed) ? tr("(replaces the newer version %1)").arg(installed) : tr("(replaces version %1)").arg(installed));
			mods << line;
		}
		if(!mods.isEmpty())
			text << tr("Mods (%1):").arg(mods.size()) << listOf(mods);
		if(!maps.isEmpty())
			text << tr("Maps (%1):").arg(maps.size()) << listOf(maps);
	}
	text << tr("%1 files, %2 MB").arg(manifest.files.size()).arg(QString::number(inspection.totalSize / 1048576.0, 'f', 1));
	text << (manifest.signature ? tr("Signature: not verified") : tr("Not signed"));
	if(!inspection.warnings.isEmpty())
		text << QString() << tr("Unusual:") << listOf(inspection.warnings);
	text << QString() << (inspection.warnings.isEmpty() ? tr("Install it?") : tr("Install it anyway?"));
	if(plainBox(this, QMessageBox::Question, tr("Install a Dead Man's Boots package"), text.join("\n"), QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
		return;
	if(gameRunning())
	{
		plainBox(this, QMessageBox::Warning, tr("This package cannot be installed"), tr("Close Dead Man's Boots first: the game reads its mods while it runs."));
		return;
	}

	// a map that is there with other contents is the player's own until they say otherwise
	const DmbPackage::MapState mapState = DmbPackage::compareMaps(manifest, mapsDir);
	bool replaceMaps = false;
	if(!mapState.different.isEmpty())
	{
		QMessageBox box(QMessageBox::Question, tr("Maps already there"),
			tr("These maps are already there, with other contents than the package's:") + "\n" + listOf(mapState.different), QMessageBox::Cancel, this);
		box.setTextFormat(Qt::PlainText);
		const QAbstractButton * replace = box.addButton(tr("Replace Them"), QMessageBox::AcceptRole);
		QPushButton * keep = box.addButton(tr("Keep Mine"), QMessageBox::AcceptRole);
		box.setDefaultButton(keep);
		box.exec();
		if(box.clickedButton() != replace && box.clickedButton() != keep)
			return;
		replaceMaps = box.clickedButton() == replace;
	}

	QStringList newMods;
	for(const auto & mod : manifest.mods)
		if(installedVersion(mod.id).isEmpty())
			newMods << mod.id;
	QString reason;
	if(!DmbPackage::install(path, modsDir, mapsDir, version, replaceMaps, reason))
	{
		plainBox(this, QMessageBox::Warning, tr("The package was not installed"), reason);
		return;
	}
	reload(manifest.mods.isEmpty() ? QString() : manifest.mods.front().id);
	newMods.erase(std::remove_if(newMods.begin(), newMods.end(), [this](const QString & id) { return !modStateModel->isModExists(id); }), newMods.end());
	if(!newMods.isEmpty())
	{
		try
		{
			manager->enableMods(newMods);
		}
		catch(const std::exception & e)
		{
			plainBox(this, QMessageBox::Warning, tr("Failed to enable mod"), QString::fromUtf8(e.what()));
		}
		// the list is told, so the buttons under it follow (they stayed at "Enable" for a mod just enabled)
		for(const auto & id : newMods)
			modModel->modChanged(id);
		checkManagerErrors();
	}

	QStringList done;
	if(manifest.format == 1)
		done << tr("%1 %2 is installed.").arg(manifest.mods.front().name, manifest.mods.front().version);
	else
	{
		const int kept = replaceMaps ? 0 : mapState.different.size();
		done << tr("Installed. Mods: %1. Maps: %2.").arg(manifest.mods.size()).arg(maps.size() - kept);
		if(kept > 0)
			done << tr("Maps of yours that were kept: %1.").arg(kept);
	}
	plainBox(this, QMessageBox::Information, tr("Installed"), done.join("\n"));
}

bool CModListView::askOverwriteDialog(const QString & windowTitle, const QString & message, int conflictCount, bool & applyToAll, bool & overwriteAll)
{
	if(applyToAll)
		return overwriteAll;

	QMessageBox msgBox(this);
	msgBox.setIcon(QMessageBox::Question);
	msgBox.setWindowTitle(windowTitle);
	msgBox.setText(message);

	QPushButton * yes = msgBox.addButton(QMessageBox::Yes);
	msgBox.addButton(QMessageBox::No);

	QPushButton * yesAll = nullptr;
	QPushButton * noAll = nullptr;
	if(conflictCount > 1)
	{
		yesAll = msgBox.addButton(tr("Yes to All"), QMessageBox::YesRole);
		noAll = msgBox.addButton(tr("No to All"), QMessageBox::NoRole);
	}

	msgBox.exec();
	QAbstractButton * clicked = msgBox.clickedButton();

	if(clicked == yes)
		return true;
	if(clicked == yesAll)
	{
		applyToAll = true;
		overwriteAll = true;
		return true;
	}
	if(clicked == noAll)
	{
		applyToAll = true;
		overwriteAll = false;
		return false;
	}
	return false;
}

namespace
{
enum class EZipType
{
	MODS,
	MAPS,
	SAVES
};

EZipType classifyZipArchive(const std::vector<std::string> & fileList)
{
	bool hasModJson = false;
	bool hasMaps = false;
	bool hasSaves = false;

	for(const auto & file : fileList)
	{
		QString lower = QString::fromStdString(file).toLower();
		// Check for mod.json anywhere in archive
		if(lower.endsWith("mod.json"))
			hasModJson = true;
		// Check for map files anywhere
		if(lower.endsWith(".h3m") || lower.endsWith(".h3c") || lower.endsWith(".vmap") || lower.endsWith(".vcmp"))
			hasMaps = true;

		// Check for save files
		if(lower.endsWith(".vsgm1"))
			hasSaves = true;
	}

	if(hasModJson)
		return EZipType::MODS;
	if(hasMaps)
		return EZipType::MAPS;
	if(hasSaves)
		return EZipType::SAVES;
	return EZipType::MODS;
}
}

void CModListView::installFiles(QStringList files, bool removeGithubSuffix)
{
	QStringList mods;
	QStringList maps;
	QStringList saves;
	QStringList images;
	QStringList exe;
	bool repositoryFilesEnqueued = false;

	for(QString filename : files)
	{
		QString realFilename = Helper::getRealPath(filename);
	
		if(realFilename.endsWith(".zip", Qt::CaseInsensitive))
		{
			try
			{
				ZipArchive archive(qstringToPath(realFilename));
				auto zipType = classifyZipArchive(archive.listFiles());

				if(zipType == EZipType::MAPS)
					maps.push_back(filename);
				else if(zipType == EZipType::SAVES)
					saves.push_back(filename);
				else
					mods.push_back(filename);
			}
			catch(const std::runtime_error & e)
			{
				logGlobal->warn("Install file failed for %s. Reason: %s", filename.toStdString(), e.what());
				QMessageBox::warning(this, tr("Import failed"), tr("Failed to install file %1.\nReason: %2.\nPlease report this issue to developers").arg(filename, QString::fromStdString(e.what())));
			}

		}
		else if(realFilename.endsWith(".h3m", Qt::CaseInsensitive) || realFilename.endsWith(".h3c", Qt::CaseInsensitive) || realFilename.endsWith(".vmap", Qt::CaseInsensitive) || realFilename.endsWith(".vcmp", Qt::CaseInsensitive))
			maps.push_back(filename);
		else if(realFilename.endsWith(".vsgm1", Qt::CaseInsensitive))
			saves.push_back(filename);
		if(realFilename.endsWith(".exe", Qt::CaseInsensitive))
			exe.push_back(filename);
		else if(realFilename.endsWith(".json", Qt::CaseInsensitive))
		{
			//download and merge additional files
			JsonNode repoData = JsonUtils::jsonFromFile(filename);
			if(repoData["name"].isNull())
			{
				// MODS COMPATIBILITY: in 1.6, repository list contains mod list directly, in 1.7 it is located in 'availableMods' node
				const auto & availableRepositoryMods = repoData["availableMods"].isNull() ? repoData : repoData["availableMods"];

				// This is main repository index. Download all referenced mods
				for(const auto & [modName, modJson] : availableRepositoryMods.Struct())
				{
					auto modNameLower = boost::algorithm::to_lower_copy(modName);

					// plain string is URL to mod.json, which is expected to provide all other fields
					JsonNode modEntry;
					if(modJson.isString())
						modEntry["mod"] = modJson;
					else
						modEntry = modJson;

					auto modJsonUrl = std::as_const(modEntry)["mod"];
					auto modDescriptionUrl = std::as_const(modEntry)["descriptionURL"];
					if(!modJsonUrl.isNull())
					{
						downloadFile(QString::fromStdString(modName + ".json"), QString::fromStdString(modJsonUrl.String()), tr("mods repository index"));
						repositoryFilesEnqueued = true;
					}
					if(!modDescriptionUrl.isNull())
					{
						downloadFile(QString::fromStdString(modName + ".md"), QString::fromStdString(modDescriptionUrl.String()), tr("mods repository index"));
						repositoryFilesEnqueued = true;
					}

					accumulatedRepositoryData[modNameLower] = modEntry;
				}

				// DMB: the pins come from the default catalog's index alone and are kept apart: each
				// mod's own mod.json, merged over its entry below, comes from the mod's author, who
				// must not be able to vouch for their own code
				if(isDefaultCatalog(filename))
					saveCodePins(availableRepositoryMods);
			}
			else
			{
				// This is json of a single mod. Extract name of mod and add it to repo
				auto modName = QFileInfo(filename).completeBaseName().toStdString();
				auto modNameLower = boost::algorithm::to_lower_copy(modName);
				repoData.Struct().erase("rulesNumber"); // DMB (S764M): the catalog's alone, which gives it with an address of a fixed commit
				JsonUtils::merge(accumulatedRepositoryData[modNameLower], repoData);
			}
		}
		else if(realFilename.endsWith(".png", Qt::CaseInsensitive))
			images.push_back(filename);
		else if(realFilename.endsWith(".md", Qt::CaseInsensitive))
		{
			// This is description of a single mod. Extract name of mod and add it to index
			auto modName = QFileInfo(filename).completeBaseName().toStdString();
			auto modNameLower = boost::algorithm::to_lower_copy(modName);
			QFile file(realFilename);
			if(file.open(QFile::ReadOnly))
			{
				const auto data = file.readAll();
				std::string modDescriptions(data.data(), data.size());
				ModDescription::mergeModDescriptions(accumulatedRepositoryData[modNameLower], modDescriptions);
			}
			else
				logGlobal->error("Failed to open file %s. Reason: %s", qUtf8Printable(filename), qUtf8Printable(file.errorString()));
		}

	}

	if (!accumulatedRepositoryData.isNull() && !repositoryFilesEnqueued)
	{
		logGlobal->info("Installing repository: started");
		manager->setRepositoryData(accumulatedRepositoryData);
		modModel->reloadViewModel();
		lastRepositoryData = accumulatedRepositoryData;
		accumulatedRepositoryData.clear();

		static const QString repositoryCachePath = CLauncherDirs::downloadsPath() + "/repositoryCache.json";
		JsonUtils::jsonToFile(repositoryCachePath, modStateModel->getRepositoryData());
		logGlobal->info("Installing repository: ended");
		QTimer::singleShot(0, this, &CModListView::offerModUpdates);
	}

	if(!mods.empty())
	{
		logGlobal->info("Installing mods: started");
		ui->progressWidget->setVisible(true);
		ui->progressBar->setRange(0, 0);
		ui->abortButton->setEnabled(false);
		Helper::keepScreenOn(true);
		installMods(mods, removeGithubSuffix);
		Helper::keepScreenOn(dlManager != nullptr);
		hideProgressBar();
		ui->abortButton->setEnabled(true);
		logGlobal->info("Installing mods: ended");
	}

	if(!maps.empty())
	{
		logGlobal->info("Installing maps: started");
		installMaps(maps);
		logGlobal->info("Installing maps: ended");
	}

	if(!saves.empty())
	{
		logGlobal->info("Installing saves: started");
		installSaves(saves);
		logGlobal->info("Installing saves: ended");
	}

	if(!exe.empty())
	{
		logGlobal->info("Installing chronicles: started");
		ui->progressBar->setFormat(tr("Installing Heroes Chronicles"));
		ui->progressWidget->setVisible(true);
		ui->abortButton->setEnabled(false);

		float prog = 0.0;

		Helper::keepScreenOn(true);

		auto futureExtract = std::async(std::launch::async, [this, exe, &prog]()
		{
			ChroniclesExtractor ce(this, [&prog](float progress) { prog = progress; });
			return ce.installChronicles(exe);
		});

		while(futureExtract.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready)
		{
			extractionProgress(static_cast<int>(prog * 1000.f), 1000);
			qApp->processEvents();
		}
		const auto extractResult = futureExtract.get();

		Helper::keepScreenOn(false);
		hideProgressBar();
		ui->abortButton->setEnabled(true);
		ui->progressWidget->setVisible(false);
		//update
		reload("chronicles");
		if(modStateModel->isModExists("chronicles"))
			enableModByName("chronicles");
		logGlobal->info("Installing chronicles: ended");

		if(extractResult & ChroniclesExtractor::ChroniclesInstallResultMask::ExtractError)
			QMessageBox::critical(this, {}, tr("Extracting error!"));
		if(extractResult & ChroniclesExtractor::ChroniclesInstallResultMask::InvalidFile)
			QMessageBox::critical(this, tr("Invalid file selected"), tr("You have to select a Heroes Chronicles installer file!"));
	}

	if(!images.empty())
		loadScreenshots();
}

namespace
{
QString resolveSaveFileName(const QString & originalPath, const QString & realPath)
{
	QString fileName = QFileInfo(realPath).fileName();
	if(fileName.isEmpty())
		fileName = QFileInfo(originalPath).fileName();
	if(fileName.isEmpty())
		fileName = QUrl(originalPath).fileName();
	return fileName;
}

bool isSameFile(const QString & first, const QString & second)
{
	const QString canonical = QFileInfo(first).canonicalFilePath();
	return !canonical.isEmpty() && canonical == QFileInfo(second).canonicalFilePath();
}

int countSaveConflicts(const QStringList & saves, const QString & saveDestDir)
{
	int conflictCount = 0;

	for(const auto & save : saves)
	{
		QString realSavePath = Helper::getRealPath(save);
		if(realSavePath.endsWith(".zip", Qt::CaseInsensitive))
		{
			ZipArchive archive(qstringToPath(realSavePath));
			auto fileList = archive.listFiles();

			for(const auto & file : fileList)
			{
				QString relativePath = QString::fromUtf8(file.data(), static_cast<int>(file.size()));
				if(!relativePath.endsWith(".vsgm1", Qt::CaseInsensitive))
					continue;

				if(QFile::exists(saveDestDir + relativePath))
					conflictCount++;
			}
			continue;
		}

		QString fileName = resolveSaveFileName(save, realSavePath);
		if(fileName.isEmpty())
			continue;
		if(QFile::exists(saveDestDir + fileName) && !isSameFile(realSavePath, saveDestDir + fileName))
			conflictCount++;
	}

	return conflictCount;
}

/// Moves a freshly imported file over the old save, so a failed import never costs the old one
bool replaceSave(const QString & importedPath, const QString & destinationPath)
{
	boost::system::error_code error;
	boost::filesystem::create_directories(qstringToPath(destinationPath).parent_path(), error);
	boost::filesystem::rename(qstringToPath(importedPath), qstringToPath(destinationPath), error);
	if(!error)
		return true;

	logGlobal->warn("Failed to move imported save to %s. Reason: %s", destinationPath.toStdString(), error.message());
	QFile::remove(importedPath);
	return false;
}

template<typename AskOverwriteFn>
bool shouldOverwriteSave(const AskOverwriteFn & askOverwrite, const QString & destinationPath, const QString & entryName)
{
	if(!QFile::exists(destinationPath))
		return true;

	return askOverwrite(entryName);
}

template<typename AskOverwriteFn>
void importSaveFromArchive(CModListView * view, ZipArchive & archive, const QString & realSavePath, const boost::filesystem::path & savesPath, const QString & saveDestDir, const AskOverwriteFn & askOverwrite, int & importedCount)
{
	const auto importPath = savesPath / ".import";
	boost::system::error_code error;
	boost::filesystem::remove_all(importPath, error); // left over from an interrupted import
	const auto fileList = archive.listFiles();
	for(const auto & file : fileList)
	{
		QString relativePath = QString::fromUtf8(file.data(), static_cast<int>(file.size()));
		if(!relativePath.endsWith(".vsgm1", Qt::CaseInsensitive))
			continue;

		const QString destinationPath = saveDestDir + relativePath;
		if(!shouldOverwriteSave(askOverwrite, destinationPath, relativePath))
			continue;

		if(archive.extract(importPath, file) && replaceSave(pathToQString(importPath / qstringToPath(relativePath)), destinationPath))
			importedCount++;
		else
		{
			logGlobal->warn("Failed to import save %s from archive %s", relativePath.toStdString(), realSavePath.toStdString());
			QMessageBox::warning(view, QObject::tr("Import failed"), QObject::tr("Failed to import save %1 from %2").arg(relativePath, realSavePath));
		}
	}
	boost::filesystem::remove_all(importPath, error);
}

template<typename AskOverwriteFn>
void importSingleSaveFile(CModListView * view, const QString & sourcePath, const QString & fileName, const QString & saveDestDir, const AskOverwriteFn & askOverwrite, int & importedCount)
{
	const QString destinationPath = saveDestDir + fileName;
	// e.g. a save picked straight from the Saves folder - copying it over itself would destroy it
	if(isSameFile(sourcePath, destinationPath))
	{
		importedCount++;
		return;
	}

	if(!shouldOverwriteSave(askOverwrite, destinationPath, fileName))
		return;

	const QString importedPath = destinationPath + ".import";
	QFile::remove(importedPath);
	if(Helper::performNativeCopy(sourcePath, importedPath) && replaceSave(importedPath, destinationPath))
	{
		importedCount++;
		return;
	}

	logGlobal->warn("Failed to import save file %s to %s", sourcePath.toStdString(), destinationPath.toStdString());
	QMessageBox::warning(view, QObject::tr("Import failed"), QObject::tr("Failed to import save file %1").arg(sourcePath));
}
}

void CModListView::installSaves(QStringList saves)
{
	const auto savesPath = VCMIDirs::get().userSavePath();
	boost::filesystem::create_directories(savesPath);

	QDir savesDir(pathToQString(savesPath));
	const auto saveDestDir = savesDir.absolutePath() + QChar{'/'};

	int importedCount = 0;
	int conflictCount = 0;
	try
	{
		conflictCount = countSaveConflicts(saves, saveDestDir);
	}
	catch(const std::runtime_error & e)
	{
		logGlobal->warn("Failed to inspect selected saves for conflicts. Reason: %s", e.what());
	}

	bool applyToAll = false;
	bool overwriteAll = false;
	const auto askOverwrite = [this, conflictCount, &applyToAll, &overwriteAll](const QString & entryName)
	{
		return askOverwriteDialog(
			tr("Save exists"),
			tr("Save '%1' already exists. Do you want to overwrite it?").arg(entryName),
			conflictCount,
			applyToAll,
			overwriteAll);
	};

	for(const auto & save : saves)
	{
		QString realSavePath = Helper::getRealPath(save);

		if(realSavePath.endsWith(".zip", Qt::CaseInsensitive))
		{
			try
			{
				ZipArchive archive(qstringToPath(realSavePath));
				importSaveFromArchive(this, archive, realSavePath, savesPath, saveDestDir, askOverwrite, importedCount);
			}
			catch(const std::runtime_error & e)
			{
				logGlobal->warn("Failed to import saves from %s. Reason: %s", realSavePath.toStdString(), e.what());
				QMessageBox::warning(this, tr("Import failed"), tr("Failed to import saves from %1.\nReason: %2").arg(realSavePath, QString::fromUtf8(e.what())));
			}
			continue;
		}

		QString fileName = resolveSaveFileName(save, realSavePath);
		if(fileName.isEmpty())
			continue;

		// on Android the real path is only a file name, the content address is needed to read the file
		importSingleSaveFile(this, save, fileName, saveDestDir, askOverwrite, importedCount);
	}

	if(importedCount > 0)
		QMessageBox::information(this, tr("Success"), tr("Imported %1 save files").arg(importedCount));
}

void CModListView::installMods(QStringList archives, bool removeGithubSuffix)
{
	// DMB (S084, Tides of War 1.0.50, November 7th): the mod.json inside each downloaded archive is read first. An archive whose mod needs a newer game engine than this DMB
	// has is not installed unless the player says so, and the installed copy of that mod is never uninstalled, so a working mod is never replaced by one that cannot run.
	// Rule 38 (October 18th: "We should never lock the user out and throw away the keys"): each refusal asks, "Keep My Version" (the default) or "Install Anyway";
	// installed anyway, the mod goes through the normal update path and is left switched off, as stock VCMI leaves an incompatible mod
	QStringList stayOff;
	for(int i = archives.size() - 1; i >= 0; --i)
	{
		JsonNode incoming;
		if(!readArchiveModJson(archives[i], incoming) || ModDescription::engineAllows(incoming))
			continue;

		const QString modName = archives[i].section('/', -1, -1).section('.', 0, 0);
		const QString title = incoming["name"].isString() ? QString::fromStdString(incoming["name"].String()) : modName;
		const QString version = QString::fromStdString(incoming["version"].String());
		const QString needs = QString::fromStdString(incoming["compatibility"]["min"].String());
		const QString engine = QString::fromStdString(CModVersion::GameVersion().toString());
		const QString problem = engineProblem(needs, QString::fromStdString(incoming["compatibility"]["max"].String()));
		QString kept = tr("Nothing was changed.");
		if(modStateModel->isModExists(modName) && modStateModel->getMod(modName).isInstalled())
			kept = tr("Your installed version %1 was kept.").arg(modStateModel->getMod(modName).getInstalledVersion());
		QMessageBox box(QMessageBox::Warning, tr("Mod not installed"),
			tr("%1 %2 was not installed: %3. %4").arg(title, version, problem, kept) + "\n\n"
				+ tr("If you install it anyway, it stays switched off until Dead Man's Boots runs a game version it supports."),
			QMessageBox::NoButton, this);
		QPushButton * keep = box.addButton(tr("Keep My Version"), QMessageBox::RejectRole);
		QPushButton * anyway = box.addButton(tr("Install Anyway"), QMessageBox::AcceptRole);
		box.setDefaultButton(keep);
		box.setEscapeButton(keep);
		box.exec();
		if(box.clickedButton() == anyway)
		{
			logGlobal->warn("Mod archive %s installed anyway, left switched off: %s %s needs VCMI %s, this is %s", qUtf8Printable(archives[i]), qUtf8Printable(modName), qUtf8Printable(version), qUtf8Printable(needs), qUtf8Printable(engine));
			stayOff.push_back(modName);
			continue;
		}
		logGlobal->warn("Mod archive %s not installed: %s %s needs VCMI %s, this is %s", qUtf8Printable(archives[i]), qUtf8Printable(modName), qUtf8Printable(version), qUtf8Printable(needs), qUtf8Printable(engine));
		QFile::remove(archives[i]);
		archives.removeAt(i);
	}
	if(archives.isEmpty())
	{
		reload();
		return;
	}

	QStringList modNames;
	QStringList modsToEnable;

	for(QString archive : archives)
	{
		const QString modName = ModStateController::modIdFromArchivePath(Helper::getRealPath(archive), removeGithubSuffix);

		modNames.push_back(modName);
	}

	if (!activatingPreset.isEmpty())
	{
		// DMB (S764): the settings of a mod that is not installed are dropped from the preset when the mods are read again, so a mod that came with "Retry"
		// had its default parts switched on in place of the parts of the imported list, and could not meet the other players' mods
		if(!unfinishedImport.isNull())
			modStateModel->importPreset(unfinishedImport);
		modStateModel->activatePreset(activatingPreset);
		activatingPreset.clear();
	}

	// Updated mods are replaced on disk without changes to the preset, so they keep their state and state of their submods
	for(const auto & mod : modNames)
		if(!modStateModel->isModInstalled(mod))
			modsToEnable.push_back(mod);

	// installed anyway (rule 38): left switched off, it cannot run on this game version
	for(const QString & mod : stayOff)
		modsToEnable.removeAll(mod);

	QString lastInstalled;
	QStringList enabledRootModsBefore;
	for(const auto & mod : modStateModel->getAllMods())
		if(!modStateModel->isSubmod(mod) && modStateModel->isModEnabled(mod))
			enabledRootModsBefore.push_back(mod);

	for(int i = 0; i < modNames.size(); i++)
	{
		logGlobal->info("Installing mod '%s'", modNames[i].toStdString());
		QString modDisplayName = modNames[i];
		if(modStateModel->isModExists(modNames[i]))
			modDisplayName = modStateModel->getMod(modNames[i]).getName();

		ui->progressBar->setFormat(tr("Installing mod %1").arg(modDisplayName));

		manager->installMod(modNames[i], archives[i]);
	}

	reload(modNames.back(), modsToEnable);

	// mods that were not activated on reload, e.g. due to dependencies that are installed but disabled
	vstd::erase_if(modsToEnable, [this](const QString & mod){ return !modStateModel->isModExists(mod) || modStateModel->isModEnabled(mod); });

	// installed anyway (rule 38): a mod this game cannot run is switched off in the preset as well, even when the copy it replaced was on
	for(const QString & mod : stayOff)
		if(modStateModel->isModExists(mod) && modStateModel->isModEnabled(mod))
			manager->disableMod(mod);

	// DMB (S722): a mod that needs one whose download failed is switched on when a retry brings that one, not refused now
	for(const QString & mod : enableAfterRetry)
		if(!modsToEnable.contains(mod) && isModInstalled(mod))
			modsToEnable.push_back(mod);
	enableAfterRetry.clear();
	QStringList missingMods;
	for(const auto & request : failedDownloads)
		if(request.file.endsWith(".zip", Qt::CaseInsensitive))
			missingMods.push_back(request.file.left(request.file.size() - 4));
	for(const QString & mod : QStringList(modsToEnable))
	{
		for(const QString & needed : getModsToInstall(mod))
			if(missingMods.contains(needed, Qt::CaseInsensitive) && !enableAfterRetry.contains(mod))
				enableAfterRetry.push_back(mod);
		if(enableAfterRetry.contains(mod))
			modsToEnable.removeAll(mod);
	}

	if(!modsToEnable.empty())
	{
		try
		{
			manager->enableMods(modsToEnable);
		}
		catch (const std::exception & e)
		{
			// Mods are installed but the dep tree can't be satisfied (a required
			// dependency wasn't included in the install set). Mod files stay on
			// disk and disabled; canEnableMod blocks further enable attempts.
			// Surface still-missing deps via getModsToInstall — works even if the
			// dep isn't in the repository cache (it just doesn't recurse further).
			QStringList lines;
			for(const auto & modID : modsToEnable)
			{
				QStringList missing;
				for(const auto & dep : getModsToInstall(modID))
					if(dep != modID)
						missing.push_back(dep);
				if(!missing.isEmpty())
					lines.push_back(tr("%1 requires: %2").arg(modID, missing.join(", ")));
			}
			QString details = lines.isEmpty() ? QString::fromUtf8(e.what()) : lines.join("\n");
			QMessageBox::warning(this, tr("Failed to enable mod"),
				tr("One or more installed mods could not be enabled:\n\n%1").arg(details));
		}
	}

	QStringList disabledRootMods;
	for(const auto & mod : enabledRootModsBefore)
	{
		if(!modStateModel->isModExists(mod))
			disabledRootMods.push_back(mod);
		else if(!modStateModel->isModEnabled(mod))
			disabledRootMods.push_back(modStateModel->getMod(mod).getName());
	}

	// DMB (BUG1225E): reload() above drew the list and the buttons while the mods were installed but not switched on again yet, and nothing drew them
	// after that: the button read "Enable" for a mod that is on (stock does the same)
	for(const auto & mod : modNames)
		if(modStateModel->isModExists(mod))
			modModel->modChanged(mod);
	if(!disabledRootMods.isEmpty())
		QMessageBox::warning(this, tr("Mods disabled"),
			tr("Following mods were disabled due to changes in installed mods:\n\n%1").arg(disabledRootMods.join("\n")));

	checkManagerErrors();
}

void CModListView::installMaps(QStringList maps)
{
	const auto destDir = CLauncherDirs::mapsPath() + QChar{'/'};
	int successCount = 0;
	QStringList failedMaps;

	// Pre-scan maps to count total conflicts (used for Yes to All/No to All)
	int conflictCount = 0;
	for (const QString& map : maps)
	{
		if (map.endsWith(".zip", Qt::CaseInsensitive))
		{
			ZipArchive archive(qstringToPath(map));
			for (const auto& file : archive.listFiles())
			{
				QString name = QString::fromStdString(file);
				if (name.endsWith(".h3m", Qt::CaseInsensitive) || name.endsWith(".h3c", Qt::CaseInsensitive) ||
					name.endsWith(".vmap", Qt::CaseInsensitive) || name.endsWith(".vcmp", Qt::CaseInsensitive))
				{
					if (QFile::exists(destDir + name))
						conflictCount++;
				}
			}
		}
		else
		{
		    QString srcPath = Helper::getRealPath(map);
		    QString fileName = QFileInfo(srcPath).fileName();
		    QString destFile = destDir + fileName;
			if (QFile::exists(destFile))
				conflictCount++;
		}
	}

	bool applyToAll = false;
	bool overwriteAll = false;

	// Process each map file and archive
	for (const QString& map : maps)
	{
		if (map.endsWith(".zip", Qt::CaseInsensitive))
		{
			// ZIP archive
			ZipArchive archive(qstringToPath(map));
			for (const auto& file : archive.listFiles())
			{
				QString name = QString::fromStdString(file);
				if (!(name.endsWith(".h3m", Qt::CaseInsensitive) || name.endsWith(".h3c", Qt::CaseInsensitive) ||
					name.endsWith(".vmap", Qt::CaseInsensitive) || name.endsWith(".vcmp", Qt::CaseInsensitive)))
					continue;

				QString destFile = destDir + name;
				logGlobal->info("Importing map '%s' from ZIP '%s'", name.toStdString(), map.toStdString());

				if (QFile::exists(destFile))
				{
					if (!askOverwriteDialog(tr("Map exists"), tr("Map '%1' already exists. Do you want to overwrite it?").arg(name), conflictCount, applyToAll, overwriteAll))
					{
						logGlobal->info("Skipped map '%s'", name.toStdString());
						continue;
					}
					QFile::remove(destFile);
				}

				if (archive.extract(qstringToPath(destDir), file))
					successCount++;
				else
				{
					logGlobal->warn("Failed to extract map '%s'", name.toStdString());
					failedMaps.push_back(name);
				}
			}
		}
		else
		{
			// Single map file
			QString srcPath = Helper::getRealPath(map);
			QString fileName = QFileInfo(srcPath).fileName();
			QString destFile = destDir + fileName;

			logGlobal->info("Importing map '%s'", srcPath.toStdString());

			if (QFile::exists(destFile))
			{
				if (!askOverwriteDialog(tr("Map exists"), tr("Map '%1' already exists. Do you want to overwrite it?").arg(fileName), conflictCount, applyToAll, overwriteAll))
				{
					logGlobal->info("Skipped map '%s'", fileName.toStdString());
					continue;
				}
				QFile::remove(destFile);
			}

			if (Helper::performNativeCopy(map, destFile))
				successCount++;
			else
			{
				logGlobal->warn("Failed to copy map '%s'", fileName.toStdString());
				failedMaps.push_back(fileName);
			}
		}
	}

	if (successCount > 0)
		QMessageBox::information(this, tr("Import complete"), tr("%n map(s) successfully imported.", "", successCount));

	if (!failedMaps.isEmpty())
		QMessageBox::warning(this, tr("Import failed"), tr("Failed to import the following maps:\n%1").arg(failedMaps.join("\n")));
}

void CModListView::on_refreshButton_clicked()
{
	loadRepositories();
}

void CModListView::on_abortButton_clicked()
{
	delete dlManager;
	dlManager = nullptr;
	enqueuedModDownloads.clear();
	enqueuedDownloadFiles.clear();
	enqueuedDownloadDescriptions.clear();
	activeDownloadFile.clear();
	requestedDownloads.clear();
	failedDownloads.clear();
	enableAfterRetry.clear();
	if(!unfinishedImport.isNull())
		activatingPreset.clear();
	unfinishedImport.clear();
	Helper::keepScreenOn(false);
	hideProgressBar();
}

void CModListView::modelReset()
{
	ui->allModsView->setCurrentIndex(filterModel->rowCount() > 0 ? filterModel->index(0, 0) : QModelIndex());
	updateModCounts();
}

void CModListView::updateModCounts()
{
	if(!modCounts) // the list is set up before the counter
		return;
	int on = 0;
	int installed = 0;
	int available = 0;
	filterModel->countMods(on, installed, available);
	modCounts->setText(tr("Enabled: %1    Installed: %2    Available: %3").arg(on).arg(installed).arg(available));
}

void CModListView::checkManagerErrors()
{
	QString errors = manager->getErrors().join('\n');
	if(errors.size() != 0)
	{
		QString title = tr("Operation failed");
		QString description = tr("Encountered errors:\n") + errors;
		QMessageBox::warning(this, title, description, QMessageBox::Ok, QMessageBox::Ok);
	}
}

void CModListView::on_tabWidget_currentChanged(int index)
{
	loadScreenshots();
}

void CModListView::loadScreenshots()
{
	if(ui->tabWidget->currentIndex() != 2)
		return;

	assert(ui->allModsView->currentIndex().isValid());

	if (!ui->allModsView->currentIndex().isValid())
		return;

	ui->screenshotsList->clear();
	QString modName = ui->allModsView->currentIndex().data(ModRoles::ModNameRole).toString();
	assert(modStateModel->isModExists(modName)); //should be filtered out by check above
	const auto localScreenshotsPath = QString{QLatin1String{"%1/%2/screenshots"}}.arg(CLauncherDirs::modsPath(), modName);

	for(QString url : modStateModel->getMod(modName).getScreenshots())
	{
		// URL must be encoded to something else to get rid of symbols illegal in file names
		const auto hashed = QCryptographicHash::hash(url.toUtf8(), QCryptographicHash::Md5);
		const auto fileName = QString{QLatin1String{"%1.png"}}.arg(QLatin1String{hashed.toHex()});
		const auto originalFileName = QUrl{url}.fileName(QUrl::FullyDecoded);

		const QStringList fullPaths = {
			QString{QLatin1String{"%1/%2"}}.arg(localScreenshotsPath, originalFileName),
			QString{QLatin1String{"%1/%2"}}.arg(localScreenshotsPath, fileName),
			QString{QLatin1String{"%1/%2"}}.arg(CLauncherDirs::downloadsPath(), fileName)
		};

		QPixmap pixmap;
		QString loadedPath;
		for(const auto & fullPath : fullPaths)
		{
			pixmap.load(fullPath);
			if(!pixmap.isNull())
			{
				loadedPath = fullPath;
				break;
			}
		}
		if(pixmap.isNull())
		{
			// image file not exists or corrupted - try to redownload
			downloadFile(fileName, url, tr("screenshots"));
		}
		else
		{
			// managed to load cached image
			QIcon icon(pixmap);
			auto * item = new QListWidgetItem(icon, QString(tr("Screenshot %1")).arg(ui->screenshotsList->count() + 1));
			item->setData(Qt::UserRole, loadedPath);
			ui->screenshotsList->addItem(item);
		}
	}
}

void CModListView::on_screenshotsList_clicked(const QModelIndex & index)
{
	if(index.isValid())
	{
		QStringList imagePaths;
		for(int i = 0; i < ui->screenshotsList->count(); ++i)
		{
			auto * item = ui->screenshotsList->item(i);
			const auto path = item->data(Qt::UserRole).toString();
			if(!path.isEmpty())
				imagePaths.push_back(path);
		}

		if(!imagePaths.empty())
			ImageViewer::showImages(imagePaths, index.row(), this);
	}
}

void CModListView::doInstallMod(const QString & modName)
{
	for(const auto & name : getModsToInstall(modName))
	{
		auto mod = modStateModel->getMod(name);
		if(mod.isAvailable())
			downloadMod(mod);
		else if(!modStateModel->isModEnabled(name))
			enableModByName(name);
	}
}

void CModListView::doUninstallMod(const QString & modName, bool silent)
{
	if(!modStateModel->isModExists(modName) || !modStateModel->getMod(modName).isInstalled())
		return;

	if(!silent)
	{
		int result = QMessageBox::question(this, tr("Uninstall mod"), tr("Are you sure you want to uninstall %1?").arg(modStateModel->getMod(modName).getName()), QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
		if(result != QMessageBox::Yes)
			return;
	}

	const bool wasEnabled = modStateModel->isModEnabled(modName);
	if(wasEnabled)
		manager->disableMod(modName);
	// DMB: a refused uninstall leaves the mod as it was. It used to leave it disabled, which looks like a
	// half-done uninstall (rc.1: the mod "should have already been gone")
	const bool wasWaiting = modStateModel->isModWaiting(modName);
	const bool gone = manager->uninstallMod(modName);
	if(!gone && wasEnabled)
		manager->enableMods({modName});
	// DMB (S999): a mod the player uninstalls leaves the mod set, also one that was only waiting
	if(gone && wasWaiting)
		manager->disableMod(modName);
	reload(modName);
}

bool CModListView::isModAvailable(const QString & modName)
{
	return modStateModel->isModExists(modName) && !modStateModel->isModInstalled(modName);
}

bool CModListView::isModEnabled(const QString & modName)
{
	return modStateModel->isModEnabled(modName);
}

std::vector<AIPluginInfo> CModListView::getAIPlugins() const
{
	std::vector<AIPluginInfo> result;
	for(const auto & modName : modStateModel->getAllMods())
	{
		if(!modStateModel->isModInstalled(modName) || !modStateModel->isModEnabled(modName))
			continue;
		auto plugin = modStateModel->getMod(modName).getAIPlugin();
		if(plugin)
			result.push_back(*plugin);
	}
	return result;
}

bool CModListView::isModInstalled(const QString & modName)
{
	if(!modStateModel->isModExists(modName))
		return false;
	auto mod = modStateModel->getMod(modName);
	return mod.isInstalled();
}

QStringList CModListView::getInstalledChronicles()
{
	QStringList result;

	for(const auto & modName : modStateModel->getAllMods())
	{
		auto mod = modStateModel->getMod(modName);
		if (!mod.isInstalled())
			continue;

		if (mod.getTopParentID() != "chronicles")
			continue;

		result += modName;
	}

	return result;
}

bool CModListView::isInstalledHd()
{
	for(const auto & modName : modStateModel->getAllMods())
	{
		auto mod = modStateModel->getMod(modName);
		if (!mod.isInstalled())
			continue;

		if (mod.getID() == "hd-edition")
			return true;
	}

	return false;
}

QStringList CModListView::getUpdateableMods()
{
	QStringList result;

	for(const auto & modName : modStateModel->getAllMods())
	{
		auto mod = modStateModel->getMod(modName);
		if (!mod.isUpdateAvailable() || !manager->isModManageable(modName))
			continue;

		QStringList notInstalledDependencies = getModsToInstall(mod.getID());
		QStringList unavailableDependencies = findUnavailableMods(notInstalledDependencies);

		if (unavailableDependencies.empty())
			result.push_back(modName);
	}

	return result;
}

QString CModListView::getTranslationModName(const QString & language)
{
	for(const auto & modName : modStateModel->getAllMods())
	{
		auto mod = modStateModel->getMod(modName);

		if (!mod.isTranslation())
			continue;

		if (mod.getBaseLanguage() != language)
			continue;

		return modName;
	}

	return QString();
}

void CModListView::on_allModsView_doubleClicked(const QModelIndex &index)
{
	if(!index.isValid())
		return;

	auto modName = index.data(ModRoles::ModNameRole).toString();
	auto mod = modStateModel->getMod(modName);

	QStringList notInstalledDependencies = this->getModsToInstall(mod.getID());
	QStringList unavailableDependencies = this->findUnavailableMods(notInstalledDependencies);

	if(unavailableDependencies.empty() && mod.isAvailable() && !mod.isSubmod())
	{
		on_installButton_clicked();
		return;
	}

	if(unavailableDependencies.empty() && mod.isUpdateAvailable() && manager->isModManageable(modName) && index.column() == ModFields::STATUS_UPDATE)
	{
		on_updateButton_clicked();
		return;
	}

	if(index.column() == ModFields::NAME)
	{
		if(ui->allModsView->isExpanded(index))
			ui->allModsView->collapse(index);
		else
			ui->allModsView->expand(index);

		return;
	}

	if(notInstalledDependencies.empty() && !modStateModel->isModChosen(modName))
	{
		on_enableButton_clicked();
		return;
	}

	if(modStateModel->isModEnabled(modName) || modStateModel->isModWaiting(modName))
	{
		on_disableButton_clicked();
		return;
	}
}

void CModListView::createNewPreset(const QString & presetName)
{
	modStateModel->createNewPreset(presetName);
}

void CModListView::deletePreset(const QString & presetName)
{
	modStateModel->deletePreset(presetName);
}

void CModListView::activatePreset(const QString & presetName)
{
	modStateModel->activatePreset(presetName);
	modModel->reloadViewModel();
}

void CModListView::renamePreset(const QString & oldPresetName, const QString & newPresetName)
{
	modStateModel->renamePreset(oldPresetName, newPresetName);
}

QStringList CModListView::getAllPresets() const
{
	return modStateModel->getAllPresets();
}

QString CModListView::getActivePreset() const
{
	return modStateModel->getActivePreset();
}

JsonNode CModListView::exportCurrentPreset() const
{
	return modStateModel->exportCurrentPreset();
}

void CModListView::importPreset(const JsonNode & data)
{
	const auto & [presetName, modList] = modStateModel->importPreset(data);

	if (modList.empty())
	{
		modStateModel->activatePreset(presetName);
		modStateModel->reloadLocalState({});
	}
	else
	{
		activatingPreset = presetName;
		unfinishedImport = data;
		for (const auto & modID : modList)
		{
			if (modStateModel->isModExists(modID))
				doInstallMod(modID);
		}
	}
}
