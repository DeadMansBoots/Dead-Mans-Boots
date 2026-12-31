/*
 * aboutproject_moc.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "../launchertooltips.h"
#include "aboutproject_moc.h"
#include "../../lib/DmbRelease.h"
#include "ui_aboutproject_moc.h"

#include "../mainwindow_moc.h"
#include "../updates/UpdateChecker.h"
#include "../updatedialog_moc.h"
#include "../helper.h"
#include "../bugreport.h"

#include "../../lib/CConfigHandler.h"
#include "../../lib/GameConstants.h"
#include "../../lib/VCMIDirs.h"

void AboutProjectView::hideAndStretchWidget(QGridLayout * layout, QWidget * toHide, QWidget * toStretch)
{
	toHide->hide();

	int index = layout->indexOf(toStretch);
	int row;
	int col;
	int unused;
	layout->getItemPosition(index, &row, &col, &unused, &unused);
	layout->removeWidget(toHide);
	layout->removeWidget(toStretch);
	layout->addWidget(toStretch, row, col, 1, -1);
}

AboutProjectView::AboutProjectView(QWidget * parent)
	: QWidget(parent)
	, ui(std::make_unique<Ui::AboutProjectView>())
{
	auto * content = new QWidget;
	ui->setupUi(content);

	auto * scrollArea = new QScrollArea;
	scrollArea->setWidgetResizable(true);
	scrollArea->setFrameShape(QFrame::NoFrame);
	scrollArea->setWidget(content);
	Helper::enableScrollBySwiping(scrollArea);

	auto * mainLayout = new QVBoxLayout(this);
	mainLayout->setContentsMargins({});
	mainLayout->addWidget(scrollArea);
	LauncherTooltips::apply(this, "aboutproject_moc.ui");

	ui->lineEditUserDataDir->setText(pathToQString(VCMIDirs::get().userDataPath()));
	ui->lineEditGameDir->setText(pathToQString(VCMIDirs::get().binaryPath()));
	ui->lineEditTempDir->setText(pathToQString(VCMIDirs::get().userLogsPath()));
	ui->lineEditConfigDir->setText(pathToQString(VCMIDirs::get().userConfigPath()));
	ui->lineEditBuildVersion->setText("Dead Man's Boots " DMB_RELEASE_TEXT " (" + QString::fromStdString(GameConstants::VCMI_VERSION) + ")");
	ui->lineEditOperatingSystem->setText(QSysInfo::prettyProductName());
	ui->updatesButton->setVisible(UpdateChecker::isEnabled());

	// DMB: its own repository for questions and bug reports, never VCMI's, which would get DMB's
	// reports; hidden until the repository exists. No DMB Discord yet, so that button is hidden.
	const bool hasHomepage = !Helper::dmbHomepage().isEmpty();
	ui->pushButtonDiscord->hide();
	ui->labelCommunity->setVisible(hasHomepage);
	ui->labelLanguageSocial->setVisible(hasHomepage);
	ui->pushButtonGithub->setVisible(hasHomepage);
	ui->pushButtonHomepage->setVisible(hasHomepage);
	ui->pushButtonBugreport->setVisible(hasHomepage);
	// no update feed until DMB's is published: nothing to check against, as on the start page
	ui->updatesButton->setVisible(!settings["launcher"]["updateConfigUrl"].String().empty());

#ifdef VCMI_MOBILE
	// On mobile platforms these directories are generally not accessible from phone itself, only via USB connection from PC
	// Remove "Open" buttons and stretch line with text into now-empty space
	hideAndStretchWidget(ui->gridLayout, ui->openGameDataDir, ui->lineEditGameDir);
	ui->lineEditGameDir->setReadOnly(true);
#ifdef VCMI_ANDROID
	hideAndStretchWidget(ui->gridLayout, ui->openUserDataDir, ui->lineEditUserDataDir);
	hideAndStretchWidget(ui->gridLayout, ui->openTempDir, ui->lineEditTempDir);
	hideAndStretchWidget(ui->gridLayout, ui->openConfigDir, ui->lineEditConfigDir);
#endif
#endif
}

AboutProjectView::~AboutProjectView() = default;

void AboutProjectView::changeEvent(QEvent *event)
{
	if(event->type() == QEvent::LanguageChange)
		ui->retranslateUi(this);

	QWidget::changeEvent(event);
}

void AboutProjectView::on_updatesButton_clicked()
{
	// result of the check is shown in the start tab
	UpdateDialog::showUpdateDialog(true); // DMB (S917): our own notice; 1.8.0's checker is off
}

void AboutProjectView::on_openGameDataDir_clicked()
{
	Helper::revealDirectoryInFileBrowser(ui->lineEditGameDir->text());
}

void AboutProjectView::on_openUserDataDir_clicked()
{
	Helper::revealDirectoryInFileBrowser(ui->lineEditUserDataDir->text());
}

void AboutProjectView::on_openTempDir_clicked()
{
	Helper::revealDirectoryInFileBrowser(ui->lineEditTempDir->text());
}

void AboutProjectView::on_openConfigDir_clicked()
{
	Helper::revealDirectoryInFileBrowser(ui->lineEditConfigDir->text());
}

void AboutProjectView::on_pushButtonDiscord_clicked()
{
	QDesktopServices::openUrl(QUrl("https://discord.gg/chBT42V"));
}

void AboutProjectView::on_pushButtonGithub_clicked()
{
	QDesktopServices::openUrl(QUrl(Helper::dmbHomepage()));
}

void AboutProjectView::on_pushButtonHomepage_clicked()
{
	QDesktopServices::openUrl(QUrl(Helper::dmbHomepage()));
}

void AboutProjectView::on_pushButtonBugreport_clicked()
{
	// DMB (K, October 10th: "prefer automated one-click bug submission"): builds the report and sends it
	BugReport::run(this, "Help page, Report a bug");
}
