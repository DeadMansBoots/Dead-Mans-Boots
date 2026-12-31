/*
 * dmbpackage.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"

#include "dmbpackage.h"

#include "../../lib/filesystem/MinizipExtensions.h"
#include "../../lib/filesystem/CZipSaver.h"
#include "../../vcmiqt/convpathqstring.h"

#include <QCryptographicHash>
#include <QDirIterator>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QStorageInfo>

#ifdef VCMI_WINDOWS
#include <windows.h>
#endif

namespace DmbPackage
{
namespace
{
const QString MANIFEST = "dmb-manifest.json";
const QString ONE_MOD = "mod/"; // format 1
const QString MODS = "mods/";
const QString MAPS = "maps/";

// Unusual, and asked about: a package may be all of these and be what its maker meant
constexpr int MANY_FILES = 20000;
constexpr qint64 BIG_FILE = 512LL * 1024 * 1024;
constexpr qint64 BIG_PACKAGE = 2LL * 1024 * 1024 * 1024;
// A zip made to fill a disk expands far beyond its packed size. Small files do that honestly (an all-black picture packs 700 to 1), so only
// files and packages too large to be that are judged
constexpr qint64 MAX_RATIO = 200;
constexpr qint64 RATIO_FILE = 32LL * 1024 * 1024;
constexpr qint64 RATIO_PACKAGE = 256LL * 1024 * 1024;
// what an install should leave free on the disk
constexpr qint64 LEFT_FREE = 2LL * 1024 * 1024 * 1024;
// bounds on what is read into memory before anything is known about the file
constexpr int MAX_ENTRIES = 200000;
constexpr qint64 MAX_MANIFEST_SIZE = 64LL * 1024 * 1024;
constexpr qint64 MAX_DECLARED = 1LL << 40; // one terabyte: a larger number is a damaged or forged record

/// one entry of the zip as its central directory describes it
struct ZipEntry
{
	QString name;
	qint64 size = 0;
	qint64 packed = 0;
	bool directory = false;
	bool link = false;
};

/// the zip, opened through the game's own minizip I/O, closed when it goes out of scope
class Zip
{
	unzFile handle = nullptr;

public:
	explicit Zip(const QString & path)
	{
		CDefaultIOApi api;
#if MINIZIP_NEEDS_32BIT_FUNCS
		auto functions = api.getApiStructure32();
		handle = unzOpen2(qstringToPath(path).c_str(), &functions);
#else
		auto functions = api.getApiStructure();
		handle = unzOpen2_64(qstringToPath(path).c_str(), &functions);
#endif
	}
	~Zip()
	{
		if(handle)
			unzClose(handle);
	}
	Zip(const Zip &) = delete;
	Zip & operator=(const Zip &) = delete;
	unzFile get() const { return handle; }
};

/// the entries, or false with a reason when a name cannot be read
bool listEntries(unzFile zip, QList<ZipEntry> & out, QString & reason)
{
	int result = unzGoToFirstFile(zip);
	while(result == UNZ_OK)
	{
		unz_file_info64 info;
		if(unzGetCurrentFileInfo64(zip, &info, nullptr, 0, nullptr, 0, nullptr, 0) != UNZ_OK || info.size_filename == 0 || info.size_filename > 1024)
		{
			reason = QObject::tr("A file name inside the package cannot be read.");
			return false;
		}
		std::vector<char> name(info.size_filename);
		unzGetCurrentFileInfo64(zip, &info, name.data(), name.size(), nullptr, 0, nullptr, 0);
		const QByteArray bytes(name.data(), static_cast<int>(name.size()));
		bool ascii = std::all_of(bytes.begin(), bytes.end(), [](char c) { return static_cast<unsigned char>(c) < 0x80; });
		if(!ascii && !(info.flag & 0x800)) // bit 11: the name is UTF-8; any other encoding is refused rather than guessed
		{
			reason = QObject::tr("A file name inside the package is not in UTF-8.");
			return false;
		}
		ZipEntry entry;
		entry.name = QString::fromUtf8(bytes);
		entry.size = static_cast<qint64>(info.uncompressed_size);
		entry.packed = static_cast<qint64>(info.compressed_size);
		entry.directory = entry.name.endsWith('/');
		// a link made on a Unix system keeps its file type in the high half of the external attributes
		entry.link = ((info.external_fa >> 16) & 0170000) == 0120000;
		out.push_back(entry);
		if(out.size() > MAX_ENTRIES)
		{
			reason = QObject::tr("The package has more than %1 files.").arg(MAX_ENTRIES);
			return false;
		}
		result = unzGoToNextFile(zip);
	}
	if(result != UNZ_END_OF_LIST_OF_FILE)
	{
		reason = QObject::tr("The package is damaged.");
		return false;
	}
	return true;
}

/// the bytes of one entry, at most `limit` of them; empty with a reason when it cannot be read or is longer
bool readEntry(unzFile zip, const QString & name, qint64 limit, QByteArray & out, QString & reason)
{
	if(unzLocateFile(zip, name.toUtf8().constData(), 1) != UNZ_OK || unzOpenCurrentFile(zip) != UNZ_OK)
	{
		reason = QObject::tr("%1 cannot be read from the package.").arg(name);
		return false;
	}
	std::array<char, 65536> buffer;
	for(;;)
	{
		const int got = unzReadCurrentFile(zip, buffer.data(), static_cast<unsigned>(buffer.size()));
		if(got < 0)
		{
			unzCloseCurrentFile(zip);
			reason = QObject::tr("%1 is damaged in the package.").arg(name);
			return false;
		}
		if(got == 0)
			break;
		out.append(buffer.data(), got);
		if(out.size() > limit)
		{
			unzCloseCurrentFile(zip);
			reason = QObject::tr("%1 is larger than its declared size.").arg(name);
			return false;
		}
	}
	if(unzCloseCurrentFile(zip) != UNZ_OK)
	{
		reason = QObject::tr("%1 is damaged in the package.").arg(name);
		return false;
	}
	return true;
}

QList<int> versionParts(const QString & text)
{
	QList<int> parts;
	for(const auto & part : text.split('.'))
		parts.push_back(part.toInt());
	while(parts.size() < 4)
		parts.push_back(0);
	return parts;
}

bool validVersion(const QString & text)
{
	static const QRegularExpression pattern("^[0-9]{1,6}(\\.[0-9]{1,6}){0,3}$");
	return pattern.match(text).hasMatch();
}

int compareVersions(const QString & left, const QString & right)
{
	const auto a = versionParts(left);
	const auto b = versionParts(right);
	for(int i = 0; i < 4; ++i)
		if(a[i] != b[i])
			return a[i] < b[i] ? -1 : 1;
	return 0;
}

QString caseKey(const QString & name)
{
	return name.normalized(QString::NormalizationForm_C).toCaseFolded();
}

bool validId(const QString & id)
{
	static const QRegularExpression idPattern("^[a-z0-9][a-z0-9_-]{0,63}$");
	return idPattern.match(id).hasMatch();
}

bool isMapName(const QString & name)
{
	for(const char * ending : {".h3m", ".h3c", ".vmap", ".vcmp"})
		if(name.endsWith(QLatin1String(ending), Qt::CaseInsensitive))
			return true;
	return false;
}

/// one line of text: no line break, no control character and nothing that turns the reading direction, so a name can't write lines of its own into the
/// box that asks whether to install
bool oneLine(const QString & text)
{
	return std::none_of(text.cbegin(), text.cend(), [](const QChar c)
	{
		const ushort code = c.unicode();
		return c.category() == QChar::Other_Control || c.category() == QChar::Separator_Line || c.category() == QChar::Separator_Paragraph
			|| code == 0x200E || code == 0x200F || (code >= 0x202A && code <= 0x202E) || (code >= 0x2066 && code <= 0x2069);
	});
}

bool checkMod(const ModEntry & mod, QString & reason)
{
	if(!validId(mod.id))
	{
		reason = QObject::tr("The package's mod id \"%1\" is not allowed: lowercase letters, digits, - and _ only.").arg(mod.id);
		return false;
	}
	if(mod.id == "vcmi" || mod.id == "core")
	{
		reason = QObject::tr("The package would replace the game's own core mod \"%1\".").arg(mod.id);
		return false;
	}
	if(mod.name.trimmed().isEmpty() || mod.name.size() > 100 || !oneLine(mod.name))
	{
		reason = QObject::tr("The package has no usable mod name.");
		return false;
	}
	if(!validVersion(mod.version))
	{
		reason = QObject::tr("The package's version numbers are not valid.");
		return false;
	}
	return true;
}

bool readManifest(const QByteArray & bytes, Manifest & manifest, Header & header, QString & reason)
{
	// what has to be there before anything else in the header can be believed
	auto wrong = [&header, &reason](const QString & part) { header = Header::WRONG; reason = QObject::tr("This file has a header, but the header is wrong: %1.").arg(part); return false; };
	QJsonParseError error;
	const auto document = QJsonDocument::fromJson(bytes, &error);
	if(error.error != QJsonParseError::NoError || !document.isObject())
		return wrong(QObject::tr("%1 cannot be read").arg(MANIFEST));
	const auto root = document.object();
	manifest.format = root.value("format").toInt();
	if(manifest.format < 1)
		return wrong(QObject::tr("it gives no format number"));
	if(manifest.format != 1 && manifest.format != 2)
	{
		reason = QObject::tr("The package was made for a newer Dead Man's Boots (manifest format %1).").arg(root.value("format").toVariant().toString());
		return false;
	}
	const QString kind = root.value("kind").toString();
	if(kind.isEmpty() || kind.size() > 40 || !oneLine(kind))
		return wrong(QObject::tr("it does not say what the package contains"));
	if(kind != (manifest.format == 1 ? "mod" : "pack"))
	{
		reason = QObject::tr("This package contains a %1, which this version of Dead Man's Boots does not install.").arg(kind);
		return false;
	}
	manifest.name = root.value("name").toString();
	manifest.version = root.value("version").toString();
	const auto range = root.value("dmbVersion").toObject();
	manifest.dmbMin = range.value("min").toString();
	manifest.dmbMax = range.value("max").toString();
	manifest.signature = root.contains("signature") && !root.value("signature").isNull();
	if(manifest.name.trimmed().isEmpty() || manifest.name.size() > 100 || !oneLine(manifest.name))
		return wrong(QObject::tr("it has no usable name"));
	if(!validVersion(manifest.version) || !validVersion(manifest.dmbMin) || (!manifest.dmbMax.isEmpty() && !validVersion(manifest.dmbMax)))
		return wrong(QObject::tr("its version numbers are not valid"));
	if(manifest.format == 1)
		manifest.mods.push_back({root.value("id").toString(), manifest.name, manifest.version});
	else
		for(const auto & value : root.value("mods").toArray())
		{
			const auto mod = value.toObject();
			manifest.mods.push_back({mod.value("id").toString(), mod.value("name").toString(), mod.value("version").toString()});
		}
	QSet<QString> ids;
	for(const auto & mod : manifest.mods)
	{
		if(!checkMod(mod, reason))
			return false;
		if(ids.contains(mod.id))
		{
			reason = QObject::tr("The package names the mod \"%1\" twice.").arg(mod.id);
			return false;
		}
		ids.insert(mod.id);
	}

	QSet<QString> seen;
	for(const auto & value : root.value("files").toArray())
	{
		const auto file = value.toObject();
		FileEntry entry;
		const QString listed = file.value("path").toString();
		entry.size = static_cast<qint64>(file.value("size").toDouble(-1));
		entry.sha256 = file.value("sha256").toString().toLatin1();
		static const QRegularExpression hashPattern("^[0-9a-f]{64}$");
		const QString problem = nameProblem(listed);
		if(!problem.isEmpty())
		{
			reason = QObject::tr("The manifest lists \"%1\": %2").arg(listed, problem);
			return false;
		}
		if(entry.size < 0 || entry.size > MAX_DECLARED || !hashPattern.match(QString::fromLatin1(entry.sha256)).hasMatch())
		{
			reason = QObject::tr("The manifest's entry for \"%1\" is not valid.").arg(listed);
			return false;
		}
		if(manifest.format == 1)
		{
			entry.stored = ONE_MOD + listed;
			entry.path = MODS + manifest.mods.front().id + "/" + listed;
		}
		else
		{
			entry.stored = entry.path = listed;
			const bool inMod = listed.startsWith(MODS) && ids.contains(listed.section('/', 1, 1)) && listed.section('/', 2) != "";
			const bool isMap = listed.startsWith(MAPS) && isMapName(listed);
			if(!inMod && !isMap)
			{
				reason = QObject::tr("The package lists \"%1\", which is neither a file of a mod it names nor a map.").arg(listed);
				return false;
			}
		}
		if(seen.contains(caseKey(entry.path)))
		{
			reason = QObject::tr("The manifest lists \"%1\" twice (letter case aside).").arg(listed);
			return false;
		}
		seen.insert(caseKey(entry.path));
		manifest.files.push_back(entry);
	}
	if(manifest.files.isEmpty())
	{
		reason = QObject::tr("The package's manifest lists no files.");
		return false;
	}
	for(const auto & mod : manifest.mods)
		if(!seen.contains(caseKey(MODS + mod.id + "/mod.json")))
		{
			reason = QObject::tr("The mod \"%1\" in the package has no mod.json.").arg(mod.id);
			return false;
		}
	return true;
}

QByteArray hashOfFile(const QString & path)
{
	QFile file(path);
	QCryptographicHash hash(QCryptographicHash::Sha256);
	if(!file.open(QIODevice::ReadOnly) || !hash.addData(&file))
		return {};
	return hash.result().toHex();
}

/// the folder a path leads to in the end, every link on the way followed; empty when there is none. Windows is asked itself: Qt 5's canonicalPath()
/// leaves a junction as it stands, so a folder behind one passed for a folder inside (December 31st)
QString resolvedPath(const QString & path)
{
#ifdef VCMI_WINDOWS
	const HANDLE handle = CreateFileW(QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath()).toStdWString().c_str(), 0,
		FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
	if(handle == INVALID_HANDLE_VALUE)
		return {};
	std::vector<wchar_t> buffer(32768);
	const DWORD length = GetFinalPathNameByHandleW(handle, buffer.data(), static_cast<DWORD>(buffer.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
	CloseHandle(handle);
	if(length == 0 || length >= buffer.size())
		return {};
	QString resolved = QString::fromWCharArray(buffer.data(), static_cast<int>(length));
	if(resolved.startsWith("\\\\?\\UNC\\"))
		resolved = "\\\\" + resolved.mid(8);
	else if(resolved.startsWith("\\\\?\\"))
		resolved = resolved.mid(4);
	return QDir::fromNativeSeparators(resolved);
#else
	return QFileInfo(path).canonicalFilePath();
#endif
}

/// true when `folder`, as Windows resolves it, is `root` or inside it
bool inside(const QString & folder, const QString & root)
{
	const QString resolved = resolvedPath(folder);
	const QString base = resolvedPath(root);
	return !resolved.isEmpty() && !base.isEmpty()
		&& (resolved.compare(base, Qt::CaseInsensitive) == 0 || resolved.startsWith(base + "/", Qt::CaseInsensitive));
}

QString gigabytes(qint64 bytes)
{
	return QString::number(bytes / 1073741824.0, 'f', 1);
}

bool isLink(const QFileInfo & info)
{
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
	if(info.isJunction())
		return true;
#endif
	return info.isSymLink();
}

QString linkTarget(const QFileInfo & info)
{
	const QString target = resolvedPath(info.filePath());
	return target.isEmpty() ? QObject::tr("a folder that is not there") : QDir::toNativeSeparators(target);
}
}

bool removeTree(const QString & path)
{
	const QFileInfo info(path);
	if(isLink(info))
		return QFile::remove(path) || QDir().rmdir(path); // the link itself; what it points to is not ours
	if(!info.isDir())
	{
		if(!info.exists() || QFile::remove(path))
			return true;
		QFile::setPermissions(path, QFile::permissions(path) | QFile::WriteUser);
		return QFile::remove(path);
	}
	bool removed = true;
	for(const auto & entry : QDir(path).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot))
		removed = removeTree(QDir::toNativeSeparators(path + "/" + entry)) && removed;
	return QDir().rmdir(path) && removed;
}

QStringList Manifest::maps() const
{
	QStringList found;
	for(const auto & file : files)
		if(file.path.startsWith(MAPS))
			found.push_back(file.path.mid(MAPS.size()));
	return found;
}

QString nameProblem(const QString & name)
{
	if(name.isEmpty() || name.size() > 400)
		return QObject::tr("an empty or overlong name");
	for(const QChar c : name)
		if(c.unicode() < 0x20 || c.unicode() == 0x7f)
			return QObject::tr("a control character in the name");
	if(name.contains('\\'))
		return QObject::tr("a backslash in the name");
	if(name.contains(':'))
		return QObject::tr("a drive letter or a stream (\":\") in the name");
	if(name.startsWith('/'))
		return QObject::tr("an absolute path");
	if(name.contains(".dmb-old-", Qt::CaseInsensitive) || name.contains(".dmb-staging-", Qt::CaseInsensitive))
		return QObject::tr("a mark that Dead Man's Boots uses for its own leftovers"); // the next sweep would take the file for one
	QString trimmed = name;
	if(trimmed.endsWith('/'))
		trimmed.chop(1);
	static const QRegularExpression reserved(QString::fromUtf8("^(con|prn|aux|nul|com[0-9\u00b9\u00b2\u00b3]|lpt[0-9\u00b9\u00b2\u00b3]|conin\\$|conout\\$)$"),
		QRegularExpression::CaseInsensitiveOption);
	for(const auto & part : trimmed.split('/'))
	{
		if(part.isEmpty())
			return QObject::tr("an empty folder name (\"//\")");
		if(part == "." || part == "..")
			return QObject::tr("a \".\" or \"..\" folder");
		if(part.endsWith('.') || part.endsWith(' '))
			return QObject::tr("a name ending in a dot or a space");
		if(part.size() > 255)
			return QObject::tr("a name longer than 255 characters");
		if(reserved.match(part.section('.', 0, 0)).hasMatch())
			return QObject::tr("a name Windows reserves (%1)").arg(part);
		if(part.contains(QRegularExpression("[<>\"|?*]")))
			return QObject::tr("a character Windows does not allow in a name");
	}
	return {};
}

Inspection inspect(const QString & packagePath, const QString & runningDmbVersion, const QString & roomFolder)
{
	Inspection result;
	auto refuse = [&result](const QString & reason) { result.ok = false; result.reason = reason; return result; };
	auto foreign = [&result, &refuse](const QString & reason) { result.header = Header::NONE; return refuse(reason); };
	const QString noHeader = QObject::tr("This file has no Dead Man's Boots header, so it is not a mod or map package.");
	const QString damaged = QObject::tr("This is a Dead Man's Boots package, but it is damaged: part of it is missing or changed. Download it or copy it again.");

	QFile raw(packagePath);
	if(!raw.open(QIODevice::ReadOnly))
		return refuse(QObject::tr("The file cannot be opened."));
	const QByteArray head = raw.read(64 * 1024);
	raw.close();
	if(head.isEmpty())
		return foreign(QObject::tr("This file is empty."));
	if(!head.startsWith(QByteArray("PK\x03\x04", 4)))
		return foreign(noHeader);
	// our own maker writes the header first: its name stands in the first bytes of a package even when the rest was cut off
	const bool named = head.contains(MANIFEST.toUtf8());

	Zip zip(packagePath);
	if(!zip.get())
		return named ? refuse(damaged) : foreign(noHeader);

	QList<ZipEntry> entries;
	QString reason;
	const bool listable = listEntries(zip.get(), entries, reason);
	if(std::none_of(entries.cbegin(), entries.cend(), [](const ZipEntry & entry) { return entry.name == MANIFEST; }))
		return named ? refuse(damaged) : foreign(noHeader);
	if(!listable)
		return refuse(reason);

	// every name, before anything else: one bad name refuses the whole package
	QSet<QString> keys;
	QMap<QString, ZipEntry> files; // by the name in the zip
	qint64 packedTotal = 0;
	bool expandsFar = false;
	bool bigFile = false;
	for(const auto & entry : entries)
	{
		const QString problem = nameProblem(entry.name);
		if(!problem.isEmpty())
			return refuse(QObject::tr("The package contains \"%1\": %2.").arg(entry.name, problem));
		if(entry.link)
			return refuse(QObject::tr("The package contains a link (\"%1\"); links are not allowed.").arg(entry.name));
		const QString key = caseKey(entry.directory ? entry.name.chopped(1) : entry.name);
		if(keys.contains(key))
			return refuse(QObject::tr("The package contains \"%1\" twice (letter case aside).").arg(entry.name));
		keys.insert(key);
		if(entry.size < 0 || entry.size > MAX_DECLARED || (entry.packed == 0 && entry.size > 0))
			return refuse(QObject::tr("The package is damaged (\"%1\" has no believable size).").arg(entry.name));
		bigFile = bigFile || entry.size > BIG_FILE;
		expandsFar = expandsFar || (entry.size > RATIO_FILE && entry.size / entry.packed > MAX_RATIO);
		result.totalSize += entry.size;
		packedTotal += entry.packed;
		if(result.totalSize > MAX_DECLARED)
			return refuse(QObject::tr("The package is damaged (its sizes add up to more than any disk)."));
		if(entry.name != MANIFEST && !entry.directory)
			files.insert(entry.name, entry);
	}

	QByteArray manifestBytes;
	if(!readEntry(zip.get(), MANIFEST, MAX_MANIFEST_SIZE, manifestBytes, reason))
		return refuse(damaged);
	if(!readManifest(manifestBytes, result.manifest, result.header, reason))
		return refuse(reason);

	// the manifest is the authority: every file in it, nothing more, at the size it says
	QSet<QString> listed;
	for(const auto & file : result.manifest.files)
	{
		listed.insert(file.stored);
		if(!files.contains(file.stored))
			return refuse(QObject::tr("The manifest lists \"%1\", which is not in the package.").arg(file.stored));
		if(files.value(file.stored).size != file.size)
			return refuse(QObject::tr("\"%1\" is not the size the manifest says.").arg(file.stored));
	}
	for(const auto & name : files.keys())
		if(!listed.contains(name))
			return refuse(QObject::tr("The package contains \"%1\", which its manifest does not list.").arg(name));

	if(compareVersions(runningDmbVersion, result.manifest.dmbMin) < 0)
		return refuse(QObject::tr("This package needs Dead Man's Boots %1 or newer; this is %2.").arg(result.manifest.dmbMin, runningDmbVersion));
	if(!result.manifest.dmbMax.isEmpty() && compareVersions(runningDmbVersion, result.manifest.dmbMax) > 0)
		return refuse(QObject::tr("This package works with Dead Man's Boots up to %1; this is %2.").arg(result.manifest.dmbMax, runningDmbVersion));

	// nothing can fill the disk: a file is never written past its declared size (install), and the declared total is held against the free room
	if(!roomFolder.isEmpty())
	{
		const qint64 free = QStorageInfo(roomFolder).bytesAvailable();
		if(free >= 0 && result.totalSize >= free)
			return refuse(QObject::tr("The package unpacks to %1 GB and this disk has %2 GB free. Free some space and open the package again.")
				.arg(gigabytes(result.totalSize), gigabytes(free)));
		if(free >= 0 && result.totalSize > free - LEFT_FREE)
			result.warnings.push_back(QObject::tr("It unpacks to %1 GB and this disk has %2 GB free: less than %3 GB would be left.")
				.arg(gigabytes(result.totalSize), gigabytes(free), gigabytes(LEFT_FREE)));
	}
	if(expandsFar || (result.totalSize > RATIO_PACKAGE && result.totalSize / std::max<qint64>(packedTotal, 1) > MAX_RATIO))
		result.warnings.push_back(QObject::tr("It unpacks to far more than its own size, as a file made to fill a disk would."));
	if(bigFile)
		result.warnings.push_back(QObject::tr("It contains a file larger than %1 MB.").arg(BIG_FILE / 1024 / 1024));
	if(result.totalSize > BIG_PACKAGE)
		result.warnings.push_back(QObject::tr("It unpacks to more than %1 GB.").arg(BIG_PACKAGE / 1024 / 1024 / 1024));
	if(result.manifest.files.size() > MANY_FILES)
		result.warnings.push_back(QObject::tr("It contains more than %1 files.").arg(MANY_FILES));

	result.ok = true;
	return result;
}

MapState compareMaps(const Manifest & manifest, const QString & mapsDir)
{
	MapState state;
	for(const auto & file : manifest.files)
	{
		if(!file.path.startsWith(MAPS))
			continue;
		const QString name = file.path.mid(MAPS.size());
		const QString there = mapsDir + "/" + name;
		if(!QFileInfo::exists(there))
			state.fresh.push_back(name);
		else if(hashOfFile(there) == file.sha256)
			state.same.push_back(name);
		else
			state.different.push_back(name);
	}
	return state;
}

bool install(const QString & packagePath, const QString & modsDir, const QString & mapsDir, const QString & runningDmbVersion, bool replaceMaps, QString & reason)
{
	const Inspection inspection = inspect(packagePath, runningDmbVersion, modsDir);
	if(!inspection.ok)
	{
		reason = inspection.reason;
		return false;
	}
	const Manifest & manifest = inspection.manifest;
	QDir mods(modsDir);
	if(!mods.exists())
	{
		reason = QObject::tr("The mods folder does not exist.");
		return false;
	}
	// a folder that differs from the id only by letter case would be a second copy Windows cannot tell apart
	for(const auto & mod : manifest.mods)
		for(const auto & existing : mods.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
			if(existing != mod.id && existing.compare(mod.id, Qt::CaseInsensitive) == 0)
			{
				reason = QObject::tr("A mod folder \"%1\" is already installed; it differs from \"%2\" only by letter case.").arg(existing, mod.id);
				return false;
			}
	// a link in the mods folder is somebody's own working folder: replacing it would take that folder's place, and its files are not ours to touch
	for(const auto & mod : manifest.mods)
	{
		const QFileInfo installed(mods.filePath(mod.id));
		if(!isLink(installed))
			continue;
		reason = QObject::tr("The mod folder \"%1\" is a link to %2, so this package does not replace it. To install the package, remove the link from the mods folder and open the package again.")
			.arg(mod.id, linkTarget(installed));
		return false;
	}
	const MapState maps = compareMaps(manifest, mapsDir);
	QStringList mapsToWrite = maps.fresh;
	if(replaceMaps)
		mapsToWrite += maps.different;
	if(!manifest.maps().isEmpty() && !QDir().mkpath(mapsDir))
	{
		reason = QObject::tr("The maps folder cannot be made.");
		return false;
	}

	// mods are staged as <staging>/<id>/..., maps as <staging>/.maps/... (no mod id begins with a dot)
	const QString tag = QString::number(QRandomGenerator::global()->generate64(), 16);
	const QString staging = mods.filePath(".dmb-staging-" + tag);
	auto stagedPath = [&staging](const QString & path)
	{
		return path.startsWith(MODS) ? staging + "/" + path.mid(MODS.size()) : staging + "/.maps/" + path.mid(MAPS.size());
	};
	auto cleanStaging = [&staging]() { removeTree(staging); };
	auto fail = [&cleanStaging, &reason](const QString & why) { cleanStaging(); reason = why; return false; };

	// every target must fit Windows' path limit before anything is written (a deep path refused half way left its staging folders behind, the Reviewer's R4)
	const QString longestStaging = mods.filePath(".dmb-staging-" + QString(16, 'f'));
	for(const auto & file : manifest.files)
	{
		const QString staged = longestStaging + (file.path.startsWith(MODS) ? "/" + file.path.mid(MODS.size()) : "/.maps/" + file.path.mid(MAPS.size()));
		const QString final = file.path.startsWith(MODS) ? mods.filePath(file.path.mid(MODS.size())) : mapsDir + "/" + file.path.mid(MAPS.size());
		if(QDir::toNativeSeparators(staged).size() >= 250 || QDir::toNativeSeparators(final).size() >= 228) // 228: room for the name a replaced map waits under
			return fail(QObject::tr("\"%1\" would be too long a path for Windows in this folder.").arg(file.path));
	}
	if(!QDir().mkpath(staging))
		return fail(QObject::tr("A staging folder cannot be made in the mods folder."));

	Zip zip(packagePath);
	if(!zip.get())
		return fail(QObject::tr("The package cannot be opened."));
	std::array<char, 65536> buffer;
	for(const auto & file : manifest.files)
	{
		const QString target = stagedPath(file.path);
		const QString folder = QFileInfo(target).absolutePath();
		if(!QDir().mkpath(folder))
			return fail(QObject::tr("\"%1\" cannot be written.").arg(file.path));
		// the folder it lands in must be inside the staging folder, resolved as Windows resolves it
		if(!inside(folder, staging))
			return fail(QObject::tr("\"%1\" would land outside its folder.").arg(file.path));
		QFile out(target);
		if(QFileInfo::exists(target) || !out.open(QIODevice::WriteOnly | QIODevice::NewOnly))
			return fail(QObject::tr("\"%1\" cannot be written.").arg(file.path));
		if(unzLocateFile(zip.get(), file.stored.toUtf8().constData(), 1) != UNZ_OK || unzOpenCurrentFile(zip.get()) != UNZ_OK)
			return fail(QObject::tr("\"%1\" cannot be read from the package.").arg(file.path));
		QCryptographicHash hash(QCryptographicHash::Sha256);
		qint64 written = 0;
		bool failed = false;
		for(;;)
		{
			const int got = unzReadCurrentFile(zip.get(), buffer.data(), static_cast<unsigned>(buffer.size()));
			if(got < 0)
			{
				failed = true;
				break;
			}
			if(got == 0)
				break;
			written += got;
			if(written > file.size || out.write(buffer.data(), got) != got)
			{
				failed = true;
				break;
			}
			hash.addData(buffer.data(), got);
		}
		const bool closedClean = unzCloseCurrentFile(zip.get()) == UNZ_OK;
		out.close();
		if(failed || !closedClean || written != file.size || hash.result().toHex() != file.sha256)
			return fail(QObject::tr("\"%1\" does not match its manifest (size or SHA-256), or the disk is full; nothing was installed.").arg(file.path));
	}

	// The swap. Everything is unpacked and checked; now each mod and map moves into place, what was there moving aside first. `moves` is what was
	// done, so that one failure puts all of it back.
	QList<QPair<QString, QString>> moves; // from, to
	QStringList asideFolders;
	QStringList asideFiles;
	auto moveTo = [&moves](const QString & from, const QString & to, bool folder)
	{
		const bool moved = folder ? QDir().rename(from, to) : QFile::rename(from, to);
		if(moved)
			moves.push_back({from, to});
		return moved;
	};
	auto undo = [&](const QString & why)
	{
		QStringList stuck;
		for(int i = moves.size() - 1; i >= 0; --i)
		{
			const bool folder = QFileInfo(moves[i].second).isDir();
			if(!(folder ? QDir().rename(moves[i].second, moves[i].first) : QFile::rename(moves[i].second, moves[i].first)))
				stuck.push_back(QDir::toNativeSeparators(moves[i].second));
		}
		if(!stuck.isEmpty())
		{
			// the staging folder stays: it may hold the only copy of something
			reason = why + " " + QObject::tr("These could not be put back; close Dead Man's Boots and look at them: %1").arg(stuck.join(", "));
			return false;
		}
		return fail(why + " " + QObject::tr("Nothing was changed."));
	};

	for(const auto & mod : manifest.mods)
	{
		const QString destination = mods.filePath(mod.id);
		if(QFileInfo::exists(destination))
		{
			const QString aside = mods.filePath(".dmb-old-" + mod.id + "-" + tag);
			if(!moveTo(destination, aside, true))
				return undo(QObject::tr("The installed copy of \"%1\" is in use; close Dead Man's Boots and try again.").arg(mod.id));
			asideFolders.push_back(aside);
		}
		if(!moveTo(staging + "/" + mod.id, destination, true))
			return undo(QObject::tr("The mod \"%1\" could not be moved into place.").arg(mod.id));
	}
	for(const auto & name : mapsToWrite)
	{
		const QString destination = mapsDir + "/" + name;
		const QString folder = QFileInfo(destination).absolutePath();
		if(!QDir().mkpath(folder) || !inside(folder, mapsDir))
			return undo(QObject::tr("\"%1\" would land outside the maps folder (a link in it?).").arg(name));
		if(QFileInfo::exists(destination))
		{
			const QString aside = destination + ".dmb-old-" + tag;
			if(!moveTo(destination, aside, false))
				return undo(QObject::tr("The map \"%1\" is in use; close Dead Man's Boots and try again.").arg(name));
			asideFiles.push_back(aside);
		}
		if(!moveTo(staging + "/.maps/" + name, destination, false))
			return undo(QObject::tr("The map \"%1\" could not be moved into place.").arg(name));
	}

	cleanStaging();
	for(const auto & aside : asideFolders)
		if(!removeTree(aside))
			logGlobal->warn("DMB package: the old copy in %s stays until the next install sweeps it", aside.toStdString());
	for(const auto & aside : asideFiles)
		if(!QFile::remove(aside))
			logGlobal->warn("DMB package: the old map %s stays until the next install sweeps it", aside.toStdString());
	return true;
}

int sweep(const QString & modsDir, const QString & mapsDir)
{
	int removed = 0;
	QDir mods(modsDir);
	for(const auto & name : mods.entryList({".dmb-staging-*", ".dmb-old-*"}, QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot))
	{
		const QString path = QDir::toNativeSeparators(mods.absoluteFilePath(name));
		if(name.startsWith(".dmb-old-"))
		{
			// .dmb-old-<id>-<tag>: an installed copy moved aside; when its mod's own folder is missing (the move into place and the move back both
			// failed), it is the only copy and goes back to <id> instead of being deleted (the Reviewer's read of 3f940af79)
			const QString id = name.mid(9).section('-', 0, -2);
			if(!id.isEmpty() && !QFileInfo::exists(mods.filePath(id)))
			{
				if(QDir().rename(mods.absoluteFilePath(name), mods.filePath(id)))
					removed++;
				continue;
			}
		}
		// the long-path form reaches folders deeper than Windows' usual limit
		if(removeTree(path) || removeTree("\\\\?\\" + path))
			removed++;
	}
	QStringList asides;
	QDirIterator walk(mapsDir, {"*.dmb-old-*"}, QDir::Files | QDir::Hidden, QDirIterator::Subdirectories);
	while(walk.hasNext())
	{
		const QString aside = walk.next();
		if(inside(QFileInfo(aside).absolutePath(), mapsDir)) // not through a link in the maps folder
			asides.push_back(aside);
	}
	for(const auto & aside : asides)
	{
		const QString original = aside.left(aside.lastIndexOf(".dmb-old-"));
		if(QFileInfo::exists(original) ? QFile::remove(aside) : QFile::rename(aside, original))
			removed++;
	}
	return removed;
}

namespace
{
/// the personal information a file must not carry: the user name, the computer name, a path into a user's folder (not Public or Default)
QString personalInformation(const QByteArray & bytes)
{
	QStringList names;
	for(const char * variable : {"USERNAME", "COMPUTERNAME"})
	{
		const QString value = qEnvironmentVariable(variable);
		if(value.size() >= 3)
			names.push_back(value);
	}
	for(const auto & name : names)
	{
		const QByteArray utf8 = name.toUtf8().toLower();
		QByteArray utf16;
		for(const QChar c : name.toLower())
		{
			utf16.append(static_cast<char>(c.unicode() & 0xff));
			utf16.append(static_cast<char>(c.unicode() >> 8));
		}
		const QByteArray lowered = bytes.toLower();
		if(lowered.contains(utf8) || lowered.contains(utf16))
			return QObject::tr("the Windows user or computer name");
	}
	static const QRegularExpression userPath("[A-Za-z]:[\\\\/]+Users[\\\\/]+(?!Public|Default|All Users)[^\\\\/\\s\"<>|*?]{1,40}", QRegularExpression::CaseInsensitiveOption);
	if(userPath.match(QString::fromLatin1(bytes)).hasMatch())
		return QObject::tr("a path into a Windows user's folder");
	return {};
}

/// what goes into a package: the name each file is stored under, and its bytes
struct Content
{
	QStringList names;
	QList<QByteArray> bytes;
	QJsonArray listed;

	/// reads one file in as `stored`, listed in the manifest as `listedAs`
	bool add(const QString & source, const QString & stored, const QString & listedAs, QString & reason)
	{
		const QString problem = nameProblem(stored);
		if(!problem.isEmpty())
		{
			reason = QObject::tr("\"%1\": %2.").arg(stored, problem);
			return false;
		}
		QFile file(source);
		if(!file.open(QIODevice::ReadOnly) || file.size() > BIG_PACKAGE)
		{
			reason = QObject::tr("\"%1\" cannot be read, or is larger than %2 GB.").arg(listedAs).arg(BIG_PACKAGE / 1024 / 1024 / 1024);
			return false;
		}
		const QByteArray data = file.readAll();
		const QString personal = personalInformation(data);
		if(!personal.isEmpty())
		{
			reason = QObject::tr("\"%1\" carries %2; nothing was written.").arg(listedAs, personal);
			return false;
		}
		QJsonObject entry;
		entry["path"] = listedAs;
		entry["size"] = static_cast<double>(data.size());
		entry["sha256"] = QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
		listed.append(entry);
		names.push_back(stored);
		bytes.push_back(data);
		return true;
	}
};

/// a mod's folder into the content under `prefix`; format 1 lists paths inside the mod, format 2 the stored names
bool addMod(const QString & modFolder, const QString & prefix, bool listStored, Content & content, ModEntry & mod, QString & reason)
{
	const QFileInfo folder(modFolder);
	if(!folder.isDir() || isLink(folder))
	{
		reason = QObject::tr("The mod's folder cannot be read, or it is a link.");
		return false;
	}
	mod.id = folder.fileName().toLower();
	if(!validId(mod.id) || mod.id == "vcmi" || mod.id == "core")
	{
		reason = QObject::tr("The folder's name \"%1\" is not a mod id a package can carry.").arg(folder.fileName());
		return false;
	}
	QFile modJson(folder.absoluteFilePath() + "/mod.json");
	if(!modJson.open(QIODevice::ReadOnly))
	{
		reason = QObject::tr("The mod's folder has no mod.json.");
		return false;
	}
	QString jsonText = QString::fromUtf8(modJson.readAll());
	jsonText.remove(QRegularExpression("^\\s*//[^\\n]*$", QRegularExpression::MultilineOption));
	const auto meta = QJsonDocument::fromJson(jsonText.toUtf8()).object();
	modJson.close();
	mod.name = meta.value("name").toString(mod.id);
	mod.version = meta.value("version").toString("1.0");

	static const QSet<QString> junkFolders = {".git", ".svn", "__pycache__"};
	static const QSet<QString> junkFiles = {"thumbs.db", "desktop.ini", ".ds_store"};
	QStringList files;
	QStringList pending = {folder.absoluteFilePath()};
	while(!pending.isEmpty())
	{
		const QString current = pending.takeFirst();
		for(const auto & info : QDir(current).entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDir::Name))
		{
			if(isLink(info))
			{
				reason = QObject::tr("The mod's folder holds a link (%1); a package cannot carry one.").arg(info.fileName());
				return false;
			}
			if(info.isDir())
			{
				if(!junkFolders.contains(info.fileName()))
					pending.push_back(info.absoluteFilePath());
			}
			else if(!junkFiles.contains(info.fileName().toLower()))
				files.push_back(QDir(folder.absoluteFilePath()).relativeFilePath(info.absoluteFilePath()));
		}
	}
	files.sort();
	for(const auto & path : files)
		if(!content.add(folder.absoluteFilePath() + "/" + path, prefix + path, listStored ? prefix + path : path, reason))
			return false;
	return true;
}

bool write(const QJsonObject & manifest, const Content & content, const QString & outPath, QString & reason)
{
	const QString partial = outPath + ".part";
	QFile::remove(partial);
	try
	{
		CZipSaver saver(std::make_shared<CDefaultIOApi>(), qstringToPath(partial));
		{
			const QByteArray bytes = QJsonDocument(manifest).toJson(QJsonDocument::Indented);
			auto stream = saver.addFile(MANIFEST.toStdString());
			stream->write(reinterpret_cast<const ui8 *>(bytes.constData()), bytes.size());
		}
		for(int i = 0; i < content.names.size(); ++i)
		{
			auto stream = saver.addFile(content.names[i].toUtf8().toStdString());
			stream->write(reinterpret_cast<const ui8 *>(content.bytes[i].constData()), content.bytes[i].size());
		}
	}
	catch(const std::exception & e)
	{
		QFile::remove(partial);
		reason = QObject::tr("The package could not be written: %1").arg(QString::fromUtf8(e.what()));
		return false;
	}
	QFile::remove(outPath);
	if(!QFile::rename(partial, outPath))
	{
		QFile::remove(partial);
		reason = QObject::tr("The package could not be written to %1.").arg(outPath);
		return false;
	}
	return true;
}
}

bool make(const QString & modFolder, const QString & outPath, const QString & dmbMin, QString & reason)
{
	Content content;
	ModEntry mod;
	if(!addMod(modFolder, ONE_MOD, false, content, mod, reason))
		return false;
	QJsonObject manifest;
	manifest["format"] = 1;
	manifest["kind"] = "mod";
	manifest["id"] = mod.id;
	manifest["name"] = mod.name;
	manifest["version"] = mod.version;
	manifest["dmbVersion"] = QJsonObject{{"min", dmbMin}};
	manifest["files"] = content.listed;
	return write(manifest, content, outPath, reason);
}

bool makePack(const QStringList & sources, const QString & outPath, const QString & dmbMin, QString & reason)
{
	Content content;
	QJsonArray mods;
	for(const auto & source : sources)
	{
		const QFileInfo info(source);
		if(info.isDir())
		{
			ModEntry mod;
			if(!addMod(source, MODS + info.fileName().toLower() + "/", true, content, mod, reason))
				return false;
			mods.append(QJsonObject{{"id", mod.id}, {"name", mod.name}, {"version", mod.version}});
		}
		else if(isMapName(info.fileName()) && !isLink(info))
		{
			if(!content.add(info.absoluteFilePath(), MAPS + info.fileName(), MAPS + info.fileName(), reason))
				return false;
		}
		else
		{
			reason = QObject::tr("\"%1\" is neither a mod's folder nor a map or campaign.").arg(info.fileName());
			return false;
		}
	}
	QJsonObject manifest;
	manifest["format"] = 2;
	manifest["kind"] = "pack";
	manifest["name"] = QFileInfo(outPath).completeBaseName().left(100);
	manifest["version"] = "1.0";
	manifest["dmbVersion"] = QJsonObject{{"min", dmbMin}};
	manifest["mods"] = mods;
	manifest["files"] = content.listed;
	return write(manifest, content, outPath, reason);
}
}
