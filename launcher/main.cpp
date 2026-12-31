/*
 * main.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "main.h"
#include "mainwindow_moc.h"
#include "prepare.h"
#include "bugreport.h"
#include "helper.h"
#include "theme.h"
#include "httpsaccess.h"
#include "modManager/dmbhandover.h"
#include "modManager/dmbpackage.h"

#include "../lib/VCMIDirs.h"
#include "../vcmiqt/InputEventHelper.h"

#include <QApplication>
#include "../lib/CConfigHandler.h"
#include "../lib/filesystem/Filesystem.h"

#include <QApplication>
#include <QDir>
#include <chrono>
#include <future>
#include <memory>
#include <thread>
#include <QFile>
#include <QTimer>
#include <QEventLoop>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QNetworkProxyFactory>

// Conan workaround https://github.com/conan-io/conan-center-index/issues/13332
#ifdef VCMI_IOS
# if __has_include("QIOSIntegrationPlugin.h")
#  include "QIOSIntegrationPlugin.h"
# endif
# ifdef ENABLE_EDITOR
#  include "../mapeditor/editorbridge.h"
# endif
int argcForClient;
char ** argvForClient;
#elif defined(VCMI_ANDROID)
# include "android/androidutils.h"
# ifdef ENABLE_EDITOR
#  include "../mapeditor/editorbridge.h"
# endif
#else
# include <QMessageBox>
# include <QProcess>
#endif // VCMI_IOS

// android must export main explicitly to make it visible in the shared library
#ifdef VCMI_ANDROID
# define MAIN_EXPORT ELF_VISIBILITY
#else
# define MAIN_EXPORT
#endif // VCMI_ANDROID

namespace
{
bool loadLauncherFilesPlain()
{
	try
	{
		CResourceHandler::initialize();
		CResourceHandler::load("config/filesystem.json");
		Helper::loadSettings();
		return true;
	}
	catch(const std::exception &)
	{
		return false;
	}
}

/// the player's game files read for the crash window's look; false when anything goes wrong, an access violation included (DMB, Reviewer pass 96)
bool loadLauncherFilesGuarded()
{
#ifdef _MSC_VER
	__try
	{
		return loadLauncherFilesPlain();
	}
	__except(EXCEPTION_EXECUTE_HANDLER)
	{
		return false;
	}
#else
	return loadLauncherFilesPlain();
#endif
}
}

int MAIN_EXPORT main(int argc, char * argv[])
{
	int result;
#ifdef VCMI_IOS
	{
#endif
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
	QApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
	// DMB (S817): without this Qt 5 draws every picture at its 100 percent size and enlarges it at 150 and 200 percent; with it, the side
	// bar's "@2x" pictures (and every other picture with more pixels than it needs) are drawn at the screen's own size
	QApplication::setAttribute(Qt::AA_UseHighDpiPixmaps);
#endif
#ifdef VCMI_ANDROID
	// Initialize JNI classloader before QApplication - Qt's platform plugin
	// may trigger VCMIDirs::get() which needs CAndroidVMHelper
	android::initClassloader();
#endif
	QApplication app(argc, argv);
	installInputEventHelper(&app);

#if defined(Q_OS_MACOS) && QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
	// Qt 5 native macOS style fails to paint QProgressBar on macOS 26 (Tahoe).
	// Styling only progress bars makes Qt use its own painting, leaving the rest of the UI native.
	app.setStyleSheet(
		"QProgressBar { border: 1px solid palette(mid); border-radius: 4px; background-color: palette(base); text-align: center; color: palette(text); }"
		"QProgressBar::chunk { background-color: palette(highlight); border-radius: 3px; }");
#endif

	launcher::prepare();

	// DMB: only for the tests with a server on this computer (httpsaccess.h)
	HttpsAccess::plainToo = qEnvironmentVariable("DMB_TEST_PACKAGES") == "1" && qEnvironmentVariable("DMB_TEST_PLAIN_BY_CURL") == "1";

	// DMB: "VCMI_launcher.exe --report" (started by the crash dialog) makes and sends a bug report and nothing else
	// "VCMI_launcher.exe --report-crash" is started by the game's crash handler, with no window: it builds the report and sends it (October 10th: "you can't
	// see crashes you should")
	if(app.arguments().contains("--report-crash"))
	{
		// Settings, General, "Send crash reports to the developers automatically" (launcher.sendCrashReports, off until the player says yes)
		if(!BugReport::crashReportsEnabled())
			return 0;
		const BugReport::Report report = BugReport::build("the game crashed (sent by itself)");
		QString problem;
		if(report.error.isEmpty())
			BugReport::send(report, problem);
		return 0;
	}

	// "VCMI_launcher.exe --report-event KIND REASON" is started by the game (lib/DmbIssueReport.h) when it detects an anomaly that is no crash: a lost connection, a
	// request the server refused. The same report as for a crash (without a dump), under the same consent (October 19th: "VERBOSE, AND COMPLETE ISSUE REPORTING. AUTOMATICALLY")
	const int eventAt = app.arguments().indexOf("--report-event");
	if(eventAt >= 0 && eventAt + 2 < app.arguments().size())
	{
		if(!BugReport::crashReportsEnabled())
			return 0;
		const BugReport::Report report = BugReport::build("event: " + app.arguments().at(eventAt + 1), app.arguments().at(eventAt + 2), false);
		QString problem;
		if(report.error.isEmpty())
			BugReport::send(report, problem);
		return 0;
	}
	// "--report-dry FILE [--send]" is for tests: builds the report, writes where it is, the upload result and the crash summary to FILE, and shows and sends nothing
	const int dry = app.arguments().indexOf("--report-dry");
	if(dry >= 0 && dry + 1 < app.arguments().size())
	{
		const BugReport::Report report = BugReport::build("test", "test description from " + qEnvironmentVariable("USERNAME"));
		QFile out(app.arguments().at(dry + 1));
		// with "--send" too, the upload is made and its result written after the error line
		QString sent;
		if(app.arguments().contains("--send"))
		{
			QString problem;
			sent = BugReport::send(report, problem) ? "SENT" : "NOT SENT: " + problem;
		}
		if(out.open(QIODevice::WriteOnly))
			out.write((report.zipPath + "\n" + report.error + "\n" + sent + "\n" + report.crash).toUtf8());
		return 0;
	}
	// "--crash-window <dump>" is started by the game's crash handler, in the player's view (October 13th): one window with Send report and Don't send
	const int crashWindow = app.arguments().indexOf("--crash-window");
	if(crashWindow >= 0 && crashWindow + 1 < app.arguments().size())
	{
		// DMB (October 15th): the window wears the launcher's look (frame, gold buttons, lettering), which is read from the player's game files. A crash that came
		// from a broken mod or file must not take this window down too (Reviewer pass 96: a C++ catch does not stop an access violation), so the files are read on a
		// worker thread that is guarded against access violations, and waited for for a few seconds: a hang or a fault there leaves the window in the platform's own look
		QDir::setCurrent(QApplication::applicationDirPath());
		auto loaded = std::make_shared<std::promise<bool>>();
		std::future<bool> loadedResult = loaded->get_future();
		std::thread([loaded]() { loaded->set_value(loadLauncherFilesGuarded()); }).detach();
		if(loadedResult.wait_for(std::chrono::seconds(6)) == std::future_status::ready && loadedResult.get())
		{
			try
			{
				LauncherTheme::apply();
			}
			catch(const std::exception &)
			{
			}
		}
		BugReport::runCrashWindow(app.arguments().at(crashWindow + 1));
		return 0;
	}
	if(app.arguments().contains("--report"))
	{
		BugReport::run(nullptr, "after a crash");
		return 0;
	}
	// DMB: "--check-package <file> <verdict file> [--into <mods folder> --maps <maps folder> [--replace-maps]]" checks a .dmb with no window (and installs
	// it into the folders given), and writes "ok" or "refused" and the reason: the crafted-package tests run against this, never against a player's folders
	// test switches: only with DMB_TEST_PACKAGES=1 in the environment, so a player's launcher never installs or writes a package without its window
	const bool packageTests = qEnvironmentVariable("DMB_TEST_PACKAGES") == "1";
	// DMB: "--fetch <address> <verdict file> <body file> [--post <file> <type>]" asks one address with the network access that the update check, the
	// installer's download, the bug reports and the picture download use, with no window: the release check fetches the update notice with it (S972)
	const int fetchAt = app.arguments().indexOf("--fetch");
	if(packageTests && fetchAt >= 0 && fetchAt + 3 < app.arguments().size())
	{
		const QStringList args = app.arguments();
		HttpsAccess network;
		QNetworkRequest request{QUrl(args.at(fetchAt + 1))};
		request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
		const int postAt = args.indexOf("--post");
		QFile sent(postAt >= 0 && postAt + 2 < args.size() ? args.at(postAt + 1) : QString());
		QNetworkReply * reply = nullptr;
		if(sent.fileName().isEmpty())
			reply = network.get(request);
		else
		{
			sent.open(QIODevice::ReadOnly);
			request.setHeader(QNetworkRequest::ContentTypeHeader, args.at(postAt + 2));
			reply = network.post(request, &sent);
		}
		QEventLoop loop;
		int steps = 0;
		QObject::connect(reply, &QNetworkReply::downloadProgress, &loop, [&steps]() { ++steps; });
		QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
		QTimer::singleShot(args.contains("--stop-early") ? 300 : 100 * 1000, &loop, &QEventLoop::quit);
		loop.exec();
		if(!reply->isFinished())
			reply->abort();
		const QByteArray body = reply->readAll();
		QFile bodyFile(args.at(fetchAt + 3));
		if(bodyFile.open(QIODevice::WriteOnly))
			bodyFile.write(body);
		QFile out(args.at(fetchAt + 2));
		if(out.open(QIODevice::WriteOnly))
			out.write(QString("%1 status %2, %3 bytes, %4 steps: %5").arg(reply->error() == QNetworkReply::NoError ? "ok" : "failed")
				.arg(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt()).arg(body.size()).arg(steps).arg(reply->errorString()).toUtf8());
		return 0;
	}
	const int checkAt = app.arguments().indexOf("--check-package");
	if(packageTests && checkAt >= 0 && checkAt + 2 < app.arguments().size())
	{
		const QStringList args = app.arguments();
		const int intoAt = args.indexOf("--into");
		const int mapsAt = args.indexOf("--maps");
		QString verdict;
		if(intoAt >= 0 && intoAt + 1 < args.size() && mapsAt >= 0 && mapsAt + 1 < args.size())
		{
			QString reason;
			if(args.contains("--sweep")) // as the window does before it reads a package
				DmbPackage::sweep(args.at(intoAt + 1), args.at(mapsAt + 1));
			verdict = DmbPackage::install(args.at(checkAt + 1), args.at(intoAt + 1), args.at(mapsAt + 1), QString(DMB_VERSION_STRING), args.contains("--replace-maps"), reason)
				? QString("ok installed") : "refused " + reason;
		}
		else
		{
			const auto inspection = DmbPackage::inspect(args.at(checkAt + 1), QString(DMB_VERSION_STRING));
			QStringList ids;
			for(const auto & mod : inspection.manifest.mods)
				ids << mod.id + " " + mod.version;
			verdict = inspection.ok ? QString("ok mods: %1; maps: %2; warnings: %3").arg(ids.join(", "), inspection.manifest.maps().join(", "), inspection.warnings.join(" "))
				: "refused " + inspection.reason + (inspection.header == DmbPackage::Header::NONE ? " [no header]" : inspection.header == DmbPackage::Header::WRONG ? " [wrong header]" : " [ours]");
		}
		QFile out(args.at(checkAt + 2));
		if(out.open(QIODevice::WriteOnly))
			out.write(verdict.toUtf8());
		return 0;
	}
	// DMB: "--other-program <file> <verdict file> [--start]" says which other program would be offered for a .dmb (from the scratch key DMB_TEST_CLASSES names),
	// with the command line it would get, and starts it with --start: no window
	const int otherAt = app.arguments().indexOf("--other-program");
	if(packageTests && otherAt >= 0 && otherAt + 2 < app.arguments().size())
	{
		const QStringList args = app.arguments();
		const auto program = DmbHandover::otherProgram();
		QString verdict = !program.known() ? QString("none") : program.name + "|" + DmbHandover::commandLine(program.command, args.at(otherAt + 1)).join("|");
		if(program.known() && args.contains("--start"))
			verdict += DmbHandover::open(program, args.at(otherAt + 1)) ? "|started" : "|not started";
		if(DmbHandover::cameBack(args.at(otherAt + 1)))
			verdict += "|came back";
		QFile out(args.at(otherAt + 2));
		if(out.open(QIODevice::WriteOnly))
			out.write(verdict.toUtf8());
		return 0;
	}
	// DMB: "--make-pack <out.dmb> <verdict file> <mod folder or map>..." makes a package of several mods and maps with no window (format 2)
	const int packAt = app.arguments().indexOf("--make-pack");
	if(packageTests && packAt >= 0 && packAt + 3 < app.arguments().size())
	{
		const QStringList args = app.arguments();
		QString reason;
		const bool made = DmbPackage::makePack(args.mid(packAt + 3), args.at(packAt + 1), QString(DMB_VERSION_STRING), reason);
		QFile out(args.at(packAt + 2));
		if(out.open(QIODevice::WriteOnly))
			out.write((made ? QString("ok made") : "refused " + reason).toUtf8());
		return 0;
	}
	// DMB: "--make-package <mod folder> <out.dmb> <verdict file>" makes a package with no window (the launcher's Export as .dmb), for tests
	const int makeAt = app.arguments().indexOf("--make-package");
	if(packageTests && makeAt >= 0 && makeAt + 3 < app.arguments().size())
	{
		const QStringList args = app.arguments();
		QString reason;
		const bool made = DmbPackage::make(args.at(makeAt + 1), args.at(makeAt + 2), QString(DMB_VERSION_STRING), reason);
		QFile out(args.at(makeAt + 3));
		if(out.open(QIODevice::WriteOnly))
			out.write((made ? QString("ok made") : "refused " + reason).toUtf8());
		return 0;
	}
#ifdef VCMI_ANDROID
	if (qgetenv("VCMI_LAUNCH_MAP_EDITOR") == "1")
	{
		openMapEditor();
		result = app.exec();
		// Qt event loop has ended but the Android Activity stays alive,
		// leaving a black screen. Terminate the editor process.
		exit(0);
		return result;
	}
#endif

	MainWindow mainWindow;
#ifdef VCMI_ANDROID
	// Qt 6 adds the display cutout to the window margins, which shifts the layout away from the camera
	mainWindow.setAttribute(Qt::WA_ContentsMarginsRespectsSafeArea, false);
#endif
	mainWindow.show();
	// DMB: "--install-package <file>" (a double-click on a .dmb): the launcher opens on the Mods page and shows the package; the file is taken as a
	// path only, never as further options
	const int installAt = app.arguments().indexOf("--install-package");
	if(installAt >= 0 && installAt + 1 < app.arguments().size())
	{
		const QString package = app.arguments().at(installAt + 1);
		QTimer::singleShot(0, &mainWindow, [&mainWindow, package]() { mainWindow.manualInstallFile(package); });
	}

#ifdef VCMI_ANDROID
	mainWindow.windowHandle()->setWindowState(Qt::WindowFullScreen);

	// force window back to proper size when it increases over the bounds
	// Qt 5: changing language
	// Qt 6: after passing the initial setup
	auto appWindow = app.focusWindow();
	auto resizeWindowToScreen = [appWindow]{
		appWindow->resize(appWindow->screen()->availableSize());
	};
	QObject::connect(appWindow, &QWindow::widthChanged, resizeWindowToScreen);
	QObject::connect(appWindow, &QWindow::heightChanged, resizeWindowToScreen);
#endif

	result = app.exec();
#ifdef VCMI_IOS
	}
	if (result == 0)
		launchGame(argcForClient, argvForClient);
#endif
	return result;
}

void startGame(const QStringList & args)
{
	logGlobal->warn("Starting game with the arguments: %s", args.join(" ").toStdString());

#ifdef VCMI_IOS
	static const char clientName[] = "vcmiclient";
	argcForClient = args.size() + 1; //first argument is omitted
	argvForClient = new char*[argcForClient];
	argvForClient[0] = new char[strlen(clientName)+1];
	strcpy(argvForClient[0], clientName);
	for(int i = 1; i < argcForClient; ++i)
	{
		std::string s = args.at(i - 1).toStdString();
		argvForClient[i] = new char[s.size() + 1];
		strcpy(argvForClient[i], s.c_str());
	}
	qApp->quit();
#elif defined(VCMI_ANDROID)
	QT_ACTIVITY.callMethod<void>("onLaunchGameBtnPressed");
#else
	startExecutable(pathToQString(VCMIDirs::get().clientPath()), args);
#endif
}

void startEditor(const QStringList & args, QWidget * parent)
{
#ifdef ENABLE_EDITOR
# ifdef VCMI_ANDROID
	QT_ACTIVITY.callMethod<void>("openMapEditor");
# elif defined(VCMI_IOS)
	openMapEditor(parent);
# else
	startExecutable(pathToQString(VCMIDirs::get().mapEditorPath()), args);
# endif
#endif
}

#ifndef VCMI_MOBILE
void startExecutable(QString name, const QStringList & args)
{
	QProcess process;
	auto showError = [&] {
		QMessageBox::critical(qApp->activeWindow(),
			QObject::tr("Error starting executable"),
			QObject::tr("Failed to start %1\nReason: %2").arg(name, process.errorString()));
	};

#if defined(VCMI_MAC) || defined(VCMI_WINDOWS)
	if(process.startDetached(name, args))
	{
		// DMB: Settings, General, "Keep Dead Man's Boots Launcher running when you launch the game"; off closes it, as it always did
		if(!settings["launcher"]["keepRunning"].Bool())
			qApp->quit();
	}
	else
	{
		showError();
	}
#else // Linux
	// Start vcmiclient and vcmieditor with QProcess::start() instead of QProcess::startDetached()
	// since startDetached() results in a missing terminal prompt after quitting vcmiclient.
	// QProcess::start() causes the launcher window to freeze while the child process is running, so we hide it in
	// MainWindow::on_startGameButton_clicked() and MainWindow::on_startEditorButton_clicked()
	process.setProcessChannelMode(QProcess::ForwardedChannels);
	process.start(name, args);
	process.waitForFinished(-1);

	if (process.exitStatus() != QProcess::NormalExit || process.exitCode() != 0) {
		showError();
	}

	qApp->quit();
#endif
}
#endif
