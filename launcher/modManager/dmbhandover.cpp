/*
 * dmbhandover.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"

#include "dmbhandover.h"

#include <QCoreApplication>
#include <QFileInfo>
#include <QProcess>
#include <QSettings>

#ifdef VCMI_WINDOWS
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#endif

namespace DmbHandover
{
namespace
{
/// set for the programs started from here, so a launcher that Windows starts on the same file knows where it came from
const char * const HANDED_OVER = "DMB_HANDED_OVER";

QString samePath(const QString & path)
{
	const QFileInfo info(path);
	const QString canonical = info.canonicalFilePath();
	return (canonical.isEmpty() ? info.absoluteFilePath() : canonical).toLower();
}

#ifdef VCMI_WINDOWS
/// where the file types are read: Windows' own list, or the scratch key the tests fill (only with DMB_TEST_PACKAGES=1, as the test switches)
QString classesRoot()
{
	const QString scratch = qEnvironmentVariable("DMB_TEST_CLASSES");
	if(qEnvironmentVariable("DMB_TEST_PACKAGES") == "1" && scratch.startsWith("HKEY_CURRENT_USER\\Software\\DMBSelfTest\\"))
		return scratch;
	return "HKEY_CLASSES_ROOT";
}

QString defaultValue(const QString & key)
{
	return QSettings(classesRoot() + "\\" + key, QSettings::NativeFormat).value(".").toString();
}

/// what a program calls itself in its file (FileDescription), or its file name
QString programName(const QString & path)
{
	const std::wstring file = QDir::toNativeSeparators(path).toStdWString();
	DWORD handle = 0;
	const DWORD size = GetFileVersionInfoSizeW(file.c_str(), &handle);
	if(size > 0)
	{
		std::vector<BYTE> data(size);
		struct Translation { WORD language; WORD codePage; } * translation = nullptr;
		UINT length = 0;
		if(GetFileVersionInfoW(file.c_str(), 0, size, data.data())
			&& VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void **>(&translation), &length) && length >= sizeof(Translation))
		{
			const std::wstring field = QString("\\StringFileInfo\\%1%2\\FileDescription")
				.arg(translation->language, 4, 16, QChar('0')).arg(translation->codePage, 4, 16, QChar('0')).toStdWString();
			wchar_t * text = nullptr;
			if(VerQueryValueW(data.data(), field.c_str(), reinterpret_cast<void **>(&text), &length) && length > 1)
			{
				const QString name = QString::fromWCharArray(text).simplified();
				if(!name.isEmpty() && name.size() <= 60)
					return name;
			}
		}
	}
	return QFileInfo(path).completeBaseName();
}
#endif
}

QStringList commandLine(const QString & command, const QString & filePath)
{
#ifdef VCMI_WINDOWS
	wchar_t expanded[4096];
	const DWORD length = ExpandEnvironmentStringsW(command.toStdWString().c_str(), expanded, static_cast<DWORD>(std::size(expanded)));
	if(length == 0 || length > std::size(expanded))
		return {};
	int count = 0;
	wchar_t ** parts = CommandLineToArgvW(expanded, &count);
	if(!parts)
		return {};
	QStringList line;
	for(int i = 0; i < count; ++i)
		line << QString::fromWCharArray(parts[i]);
	LocalFree(parts);
	// a program in a folder with spaces, registered without quotes: the shortest run of words that is a file, as Windows reads it
	for(int words = 1; words <= line.size(); ++words)
	{
		const QString program = line.mid(0, words).join(' ');
		if(!QFileInfo(program).isFile() || !QFileInfo(program).isAbsolute())
			continue;
		QStringList arguments = line.mid(words);
		bool named = false;
		for(auto & argument : arguments)
		{
			for(const QString & place : {QString("%1"), QString("%L"), QString("%l"), QString("%V"), QString("%v")})
			{
				if(!argument.contains(place))
					continue;
				argument.replace(place, QDir::toNativeSeparators(filePath));
				named = true;
				break;
			}
		}
		arguments.removeAll("%*");
		if(!named)
			arguments << QDir::toNativeSeparators(filePath);
		return QStringList{program} + arguments;
	}
#endif
	return {};
}

Program otherProgram()
{
#ifdef VCMI_WINDOWS
	QStringList types;
	types << defaultValue(".dmb"); // the double-click's
	types << QSettings(classesRoot() + "\\.dmb\\OpenWithProgids", QSettings::NativeFormat).childKeys();
	const QString own = samePath(QCoreApplication::applicationFilePath());
	for(const QString & type : types)
	{
		if(type.isEmpty() || type == "." || type.contains('\\') || type.compare("DMB.package", Qt::CaseInsensitive) == 0)
			continue;
		const QString command = defaultValue(type + "\\shell\\open\\command");
		const QStringList line = commandLine(command, "x.dmb");
		// not this program under another name, and not another copy of it: that would only ask the same again
		if(line.isEmpty() || samePath(line.front()) == own || line.contains("--install-package"))
			continue;
		return {programName(line.front()), command};
	}
#endif
	return {};
}

bool open(const Program & program, const QString & filePath)
{
	const QStringList line = commandLine(program.command, filePath);
	if(line.isEmpty())
		return false;
	QProcess process;
	auto environment = QProcessEnvironment::systemEnvironment();
	environment.insert(HANDED_OVER, samePath(filePath));
	process.setProcessEnvironment(environment);
	process.setProgram(line.front());
	process.setArguments(line.mid(1));
	process.setWorkingDirectory(QFileInfo(line.front()).absolutePath());
	return process.startDetached();
}

bool openWith(QWidget * parent, const QString & filePath)
{
#ifdef VCMI_WINDOWS
	const std::wstring file = QDir::toNativeSeparators(QFileInfo(filePath).absoluteFilePath()).toStdWString();
	OPENASINFO info = {};
	info.pcszFile = file.c_str();
	info.oaifInFlags = OAIF_EXEC; // opens this one file; Windows' "always" box stays away (no OAIF_ALLOW_REGISTRATION)
	qputenv(HANDED_OVER, samePath(filePath).toUtf8());
	const HRESULT result = SHOpenWithDialog(parent ? reinterpret_cast<HWND>(parent->window()->winId()) : nullptr, &info);
	qunsetenv(HANDED_OVER);
	return SUCCEEDED(result);
#else
	return false;
#endif
}

bool cameBack(const QString & filePath)
{
	const QString handed = qEnvironmentVariable(HANDED_OVER);
	return !handed.isEmpty() && handed == samePath(filePath);
}
}
