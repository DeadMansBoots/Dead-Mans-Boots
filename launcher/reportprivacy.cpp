/*
 * reportprivacy.cpp, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#include "reportprivacy.h"

#include "../lib/DmbPrivacyMarks.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTextStream>

#include <algorithm>
#include <cstring>
#include <vector>

namespace
{
constexpr qint64 LOG_TAIL_BYTES = 4 * 1024 * 1024;
constexpr qint64 PLAY_LOG_TAIL_BYTES = 6 * 1024 * 1024;
constexpr qint64 SETTINGS_TAIL_BYTES = 2 * 1024 * 1024;

const QString OPEN = QString::fromUtf8(DmbPrivacy::OPEN);
const QString CLOSE = QString::fromUtf8(DmbPrivacy::CLOSE);

const QRegularExpression & marked()
{
	static const QRegularExpression expression(OPEN + "([a-z]):([^" + OPEN + CLOSE + "]*)" + CLOSE);
	return expression;
}

/// a JSON string to its real end, past escaped quotes
const QString JSON_STRING = "\"(?:[^\"\\\\]|\\\\.)*\"";

/// settings whose value a player typed
const QStringList & privateSettings()
{
	static const QStringList keys = {"playerName", "multiPlayerNames", "remoteHostname", "localHostname", "hostname", "savePrefix", "lastSave", "extraRepositoryURL"};
	return keys;
}

/// a path into the Saves folder, in any spelling of the separator; group 2 is what follows, up to the end of the file name
const QRegularExpression & savePath()
{
	static const QRegularExpression expression("(?<![\\p{L}\\p{N}])(saves(?:\\\\\\\\|\\\\|/))((?!\\s)(?:(?!\\.v[sc]gm1|\\.chat)[^\"<>|?*:\\r\\n" + OPEN + CLOSE + "])*)",
		QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
	return expression;
}

/// words the game writes itself: a player, host or save called one of these is replaced only where it is marked
bool isOrdinaryWord(const QString & value)
{
	static const QSet<QString> words = {"player", "computer", "system", "spectator", "observer", "neutral", "human", "host", "guest", "save", "saves", "typed",
		"red", "blue", "tan", "green", "orange", "purple", "teal", "pink", "localhost", "127.0.0.1", "0.0.0.0", "newgame", "new game", "quicksave", "autosave",
		"lobby.vcmi.eu"}; // the online lobby the game comes with
	bool number = false;
	value.toLongLong(&number);
	return number || words.contains(value.toLower());
}

bool replaceable(const QString & value)
{
	const bool nonAscii = std::any_of(value.begin(), value.end(), [](QChar c) { return c.unicode() > 127; });
	return value.size() >= (nonAscii ? 2 : 3) && !isOrdinaryWord(value);
}

QString fromJsonString(const QString & quoted)
{
	const QJsonArray array = QJsonDocument::fromJson(("[" + quoted + "]").toUtf8()).array();
	return array.isEmpty() ? QString() : array.first().toString();
}

/// the file name of a save without its folders and extension; empty for the saves the game names itself
QString saveStem(QString value)
{
	value.replace('\\', '/');
	value.replace(QRegularExpression("/+"), "/");
	value.remove(QRegularExpression("\\.(v[sc]gm1|chat)$", QRegularExpression::CaseInsensitiveOption));
	value.remove(QRegularExpression("^.*?(?<![^/])saves/", QRegularExpression::CaseInsensitiveOption));
	while(value.endsWith('/') || value.endsWith(' ') || value.endsWith('.'))
		value.chop(1);
	if(value.startsWith("autosave", Qt::CaseInsensitive) || value.startsWith("quicksave", Qt::CaseInsensitive))
		return {};
	return value;
}
}

void ReportPrivacy::add(const QString & value, Kind kind)
{
	const QString trimmed = value.trimmed();
	if(trimmed.isEmpty() || byValue.contains(trimmed.toLower()))
		return;
	byValue.insert(trimmed.toLower(), entries.size());
	entries.append({trimmed, kind, QString()});
}

void ReportPrivacy::addSave(const QString & value)
{
	const QString stem = saveStem(value);
	if(stem.isEmpty())
		return;
	add(stem, Kind::Save);
	if(stem.contains('/'))
		add(stem.section('/', -1), Kind::Save);
}

QString ReportPrivacy::labelOf(Entry & entry)
{
	static const char * names[] = {"player", "host", "save", "typed name"};
	if(entry.label.isEmpty())
	{
		const int kind = static_cast<int>(entry.kind);
		entry.label = QString("%1 %2").arg(names[kind]).arg(++counters[kind]);
	}
	return entry.label;
}

QString ReportPrivacy::label(const QString & value, Kind kind)
{
	add(value, kind);
	const auto found = byValue.constFind(value.trimmed().toLower());
	return found == byValue.constEnd() ? QString() : labelOf(entries[found.value()]);
}

void ReportPrivacy::learn(const QString & text)
{
	for(auto matches = marked().globalMatch(text); matches.hasNext();)
	{
		const auto match = matches.next();
		const QString kind = match.captured(1);
		const QString value = match.captured(2);
		if(kind == "c")
			chatLines.insert(value.trimmed());
		else if(kind == "n")
			add(value, Kind::Player);
		else if(kind == "h")
			add(value, Kind::Host);
		else if(kind == "s")
			addSave(value);
		else if(kind == "y")
			add(value, Kind::Typed);
	}

	// the settings, as the file holds them and as the client logs them
	for(const QString & key : privateSettings())
	{
		if(!text.contains(key))
			continue;
		const QRegularExpression one("\"" + key + "\"\\s*:\\s*(" + JSON_STRING + ")");
		for(auto matches = one.globalMatch(text); matches.hasNext();)
		{
			const QString value = fromJsonString(matches.next().captured(1));
			if(key == "savePrefix")
				add(value, Kind::Save);
			else if(key == "lastSave")
				addSave(value);
			else
				add(value, key.endsWith("hostname", Qt::CaseInsensitive) ? Kind::Host : key == "extraRepositoryURL" ? Kind::Typed : Kind::Player);
		}
	}
	if(text.contains("multiPlayerNames"))
	{
		static const QRegularExpression list("\"multiPlayerNames\"\\s*:\\s*(\\[\\s*(?:" + JSON_STRING + "\\s*,?\\s*)*\\])");
		for(auto matches = list.globalMatch(text); matches.hasNext();)
			for(const QJsonValue & value : QJsonDocument::fromJson(matches.next().captured(1).toUtf8()).array())
				add(value.toString(), Kind::Player);
	}

	for(auto matches = savePath().globalMatch(text); matches.hasNext();)
		addSave(matches.next().captured(2));
}

void ReportPrivacy::learnSaveFolder(const QString & savesFolder)
{
	QDirIterator files(savesFolder, {"*.vsgm1", "*.vcgm1"}, QDir::Files, QDirIterator::Subdirectories);
	const QDir root(savesFolder);
	while(files.hasNext())
		addSave(root.relativeFilePath(files.next()));
}

QString ReportPrivacy::clean(const QString & source)
{
	QString text;

	// 1. the marked text
	int done = 0;
	for(auto matches = marked().globalMatch(source); matches.hasNext();)
	{
		const auto match = matches.next();
		const QString kind = match.captured(1);
		const QString value = match.captured(2);
		QString with;
		if(kind == "c")
			with = "<chat>";
		else if(kind == "k")
			with = "<key>";
		else if(kind == "n")
			with = label(value, Kind::Player);
		else if(kind == "h")
			with = label(value, Kind::Host);
		else if(kind == "y")
			with = label(value, Kind::Typed);
		else if(kind == "s")
		{
			const QString stem = saveStem(value);
			with = stem.isEmpty() ? value : label(stem, Kind::Save);
		}
		else
		{
			const auto found = byValue.constFind(value.trimmed().toLower());
			with = found == byValue.constEnd() ? QString("<text>") : labelOf(entries[found.value()]);
		}
		text += source.mid(done, match.capturedStart() - done);
		text += with;
		done = match.capturedEnd();
	}
	text += source.mid(done);

	// 2. a mark cut in two (a tail of a file, a line a crash stopped): the rest of its line goes
	if(text.contains(OPEN))
		text.replace(QRegularExpression(OPEN + "[^\\r\\n]*"), "<removed>");
	if(text.contains(CLOSE))
		text.replace(QRegularExpression("[^\\r\\n]*" + CLOSE), "<removed>");

	// 3. the settings
	text.replace(QRegularExpression("(\"multiPlayerNames\"\\s*:\\s*)\\[\\s*(?:" + JSON_STRING + "\\s*,?\\s*)*\\]"), "\\1[]");
	for(const QString & key : privateSettings())
		if(key != "multiPlayerNames" && text.contains(key))
			text.replace(QRegularExpression("(\"" + key + "\"\\s*:\\s*)" + JSON_STRING), "\\1\"<removed>\"");

	// 4. paths of saves
	if(text.contains("saves", Qt::CaseInsensitive))
	{
		QString replaced;
		int copied = 0;
		for(auto matches = savePath().globalMatch(text); matches.hasNext();)
		{
			const auto match = matches.next();
			const QString stem = saveStem(match.captured(2));
			if(stem.isEmpty() || isOrdinaryWord(stem))
				continue;
			replaced += text.mid(copied, match.capturedStart(2) - copied);
			replaced += label(stem, Kind::Save);
			copied = match.capturedEnd(2);
		}
		text = replaced + text.mid(copied);
	}

	// 5. the same names where nothing marks them; longest first, so that a name inside a longer one does not cut it
	QList<int> order;
	for(int i = 0; i < entries.size(); ++i)
		order.append(i);
	std::stable_sort(order.begin(), order.end(), [this](int a, int b) { return entries[a].value.size() > entries[b].value.size(); });

	// most names are not in a given text, and the Saves folder can name hundreds: they are looked for in a folded copy first, which is far
	// quicker than a search that ignores case
	QString folded = text.toCaseFolded();
	const auto replaceWhole = [&text, &folded](const QString & value, const std::function<QString()> & with)
	{
		QString inJson = value;
		inJson.replace('\\', "\\\\").replace('"', "\\\"");
		QString inReason = value; // an event's reason line has no double quotes
		inReason.replace('"', '\'');
		QStringList variants = {value, inJson, inReason};
		variants.removeDuplicates();
		for(const QString & variant : variants)
		{
			if(!folded.contains(variant.toCaseFolded()))
				continue;
			const QRegularExpression whole("(?<![\\p{L}\\p{N}])" + QRegularExpression::escape(variant) + "(?![\\p{L}\\p{N}])",
				QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
			if(text.contains(whole))
			{
				text.replace(whole, with());
				folded = text.toCaseFolded();
			}
		}
	};

	for(const int i : order)
		if(replaceable(entries[i].value))
			replaceWhole(entries[i].value, [this, i]() { return labelOf(entries[i]); });
	for(const QString & line : chatLines)
		if(line.size() >= 8)
			replaceWhole(line, []() { return QString("<chat>"); });

	return text;
}

QString ReportPrivacy::cleanPlayLog(const QString & text)
{
	// one walk both learns and removes: a play log holds what was asked and every setting field by field
	const auto privateKey = [](QString key)
	{
		key.remove(QRegularExpression("\\[\\d+\\]"));
		key = key.section('.', -1);
		return privateSettings().contains(key) ? key : QString();
	};
	const auto learnSetting = [this](const QString & key, const QString & stored)
	{
		const QString value = stored.startsWith('"') ? fromJsonString(stored) : stored;
		if(key == "lastSave")
			addSave(value);
		else if(key == "savePrefix")
			add(value, Kind::Save);
		else if(key.endsWith("hostname", Qt::CaseInsensitive))
			add(value, Kind::Host);
		else if(key == "playerName" || key == "multiPlayerNames")
			add(value, Kind::Player);
		else
			add(value, Kind::Typed);
	};
	std::function<bool(QJsonObject &)> scrub = [&](QJsonObject & object)
	{
		bool changed = false;
		const auto take = [&](const QString & field, const QString & with)
		{
			object[field] = with;
			changed = true;
		};
		const QString type = object["type"].toString();
		if(type == "PlayerMessage" && object.contains("text"))
		{
			const QString line = object["text"].toString();
			if(line != "<chat>")
				chatLines.insert(line.trimmed());
			take("text", "<chat>");
		}
		if(type == "SetTownName" && object.contains("name"))
			take("name", label(object["name"].toString(), Kind::Typed));
		if(type == "SaveGame" && object.contains("file"))
		{
			const QString stem = saveStem(object["file"].toString());
			if(!stem.isEmpty())
				take("file", label(stem, Kind::Save));
		}
		const QString setting = privateKey(object["name"].toString());
		if(!setting.isEmpty())
			for(const QString & field : {QString("old"), QString("new")})
				if(object.contains(field))
				{
					learnSetting(setting, object[field].toString());
					take(field, "<removed>");
				}
		for(const QString & field : object.keys())
		{
			const QString own = privateKey(field);
			if(!own.isEmpty() && object[field].isString())
			{
				learnSetting(own, object[field].toString());
				take(field, "<removed>");
			}
			else if(object[field].isObject())
			{
				QJsonObject inner = object[field].toObject();
				if(scrub(inner))
				{
					object[field] = inner;
					changed = true;
				}
			}
		}
		return changed;
	};

	QStringList lines;
	for(const QString & line : text.split('\n'))
	{
		if(line.trimmed().isEmpty())
			continue;
		const QJsonDocument document = QJsonDocument::fromJson(line.toUtf8());
		if(!document.isObject())
			continue; // a line cut in two cannot be read field by field, so it is left out
		QJsonObject object = document.object();
		lines.append(scrub(object) ? QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)) : line);
	}
	return clean(lines.join('\n'));
}

QStringList ReportPrivacy::secrets() const
{
	QStringList found;
	for(const Entry & entry : entries)
		// only what a report named: the Saves folder can hold hundreds that no log mentions
		if(!entry.label.isEmpty() && replaceable(entry.value) && (entry.value.size() >= 4 || entry.value.at(0).unicode() > 127))
			found.append(entry.value);
	for(const QString & line : chatLines)
		if(line.size() >= 8)
			found.append(line);
	return found;
}

namespace
{
/// the last `limit` bytes of a file (a log can run to many megabytes; its end is what matters), from the start of a line
QByteArray tailOf(const QString & path, qint64 limit)
{
	QFile file(path);
	if(!file.open(QIODevice::ReadOnly))
		return {};
	const bool cut = file.size() > limit;
	if(cut)
		file.seek(file.size() - limit);
	QByteArray data = file.readAll();
	// a line cut in two can have lost the mark that says it is private
	if(cut)
		data.remove(0, data.indexOf('\n') < 0 ? data.size() : data.indexOf('\n') + 1);
	return data;
}

/// A log's text. The game logs most text as UTF-8 and file paths in the Windows code page, in one file and even in one line: bytes that are not
/// UTF-8 are read in the code page, or a name with an accent in a path would not be found
QString fromLog(QByteArray data, const ReportTexts::Sources & sources)
{
	// this PC's names as the code page writes them, first: in a two-byte code page they can pass for UTF-8
	for(const QString & name : {sources.userName, sources.homeName, sources.computerName})
		for(const QString & variant : {name, name.toLower(), name.toUpper()})
		{
			const QByteArray local = variant.toLocal8Bit();
			if(!local.isEmpty() && !local.contains('?') && local != variant.toUtf8())
				data.replace(local, variant.toUtf8());
		}

	QString text;
	text.reserve(data.size());
	const int size = data.size();
	const auto byte = [&data](int at) { return static_cast<unsigned char>(data.at(at)); };
	int plain = 0; // start of the bytes not yet taken that are UTF-8
	for(int at = 0; at < size;)
	{
		const unsigned char first = byte(at);
		if(first < 0x80)
		{
			++at;
			continue;
		}
		const int length = first >= 0xC2 && first <= 0xDF ? 2 : first >= 0xE0 && first <= 0xEF ? 3 : first >= 0xF0 && first <= 0xF4 ? 4 : 0;
		bool utf8 = length > 0 && at + length <= size;
		for(int i = 1; utf8 && i < length; ++i)
			utf8 = (byte(at + i) & 0xC0) == 0x80;
		if(utf8)
		{
			at += length;
			continue;
		}
		text += QString::fromUtf8(data.constData() + plain, at - plain);
		int taken = 1;
		QString local = QString::fromLocal8Bit(data.constData() + at, 1);
		if((local.isEmpty() || local.contains(QChar::ReplacementCharacter)) && at + 1 < size)
		{
			taken = 2;
			local = QString::fromLocal8Bit(data.constData() + at, 2);
		}
		text += local;
		at += taken;
		plain = at;
	}
	text += QString::fromUtf8(data.constData() + plain, size - plain);
	return text;
}
}

namespace ReportTexts
{
QByteArray redacted(const QByteArray & data, const Sources & sources)
{
	QString text = QString::fromUtf8(data);
	const auto replaceName = [&text](const QString & name, const QString & with)
	{
		if(name.size() >= 3)
			text.replace(name, with, Qt::CaseInsensitive);
		else if(!name.isEmpty())
			// a name of one or two letters is replaced only as a folder under the Users folder, since anywhere else it is an ordinary word
			text.replace(QRegularExpression("(Users[\\\\/])" + QRegularExpression::escape(name) + "(?=[\\\\/\"\\s]|$)", QRegularExpression::CaseInsensitiveOption), "\\1" + with);
	};
	replaceName(sources.userName, "<user>");
	replaceName(sources.homeName, "<user>");
	replaceName(sources.computerName, "<computer>");
	// a folder named after an employer or a person that OneDrive adds ("OneDrive - Contoso"), and addresses of other computers (not this one's loopback)
	text.replace(QRegularExpression("OneDrive - [^\\\\/\"\r\n]+"), "OneDrive - <name>");
	text.replace(QRegularExpression("\\b(?!127\\.|0\\.0\\.0\\.0)(?:(?:25[0-5]|2[0-4]\\d|1?\\d?\\d)\\.){3}(?:25[0-5]|2[0-4]\\d|1?\\d?\\d)\\b(?![\\w.])"), "<ip>");
	// IPv6 addresses (written in full or with ::)
	text.replace(QRegularExpression("\\b(?:[0-9a-fA-F]{1,4}:){7}[0-9a-fA-F]{1,4}\\b|\\b(?:[0-9a-fA-F]{1,4}:){1,6}:(?:[0-9a-fA-F]{1,4}(?::[0-9a-fA-F]{1,4}){0,5})?(?![\\w:])"), "<ip>");
	return text.toUtf8();
}

bool logCanBeSent(const QString & path)
{
	const QString name = QFileInfo(path).fileName();
	// the logs the game, its server and its launcher write can hold chat and names; the others (map generator, setup) do not
	if(!name.startsWith("VCMI_", Qt::CaseInsensitive) && !name.startsWith("server_log", Qt::CaseInsensitive))
		return true;
	QFile file(path);
	return file.open(QIODevice::ReadOnly) && file.read(64 * 1024).contains(DmbPrivacy::LOG_HEADER);
}

Result collect(const Sources & sources)
{
	ReportPrivacy privacy;
	Result result;

	QList<QPair<QString, QString>> texts; // name in the zip, content
	for(const QFileInfo & file : QDir(sources.logs).entryInfoList({"*.txt"}, QDir::Files, QDir::Name))
		if(logCanBeSent(file.absoluteFilePath()))
			texts.append({"logs/" + file.fileName(), fromLog(tailOf(file.absoluteFilePath(), LOG_TAIL_BYTES), sources)});
	for(const QString & name : {QString("settings.json"), QString("modSettings.json")})
	{
		const QByteArray text = tailOf(sources.config + "/" + name, SETTINGS_TAIL_BYTES);
		if(!text.isEmpty())
			texts.append({"config/" + name, fromLog(text, sources)});
	}

	texts.append(sources.extra);

	// the newest play log (what was clicked and what the game answered), its end
	const QFileInfoList playLogs = QDir(sources.data + "/PlayLogs").entryInfoList({"*.jsonl"}, QDir::Files, QDir::Time);
	const QString playLog = playLogs.isEmpty() ? QString() : fromLog(tailOf(playLogs.first().absoluteFilePath(), PLAY_LOG_TAIL_BYTES), sources);

	// every file of the user's Mods folder with its size: a mod that is incomplete or different on one PC shows up against another player's
	// listing; paths are relative to the user folder, so no Windows user name is in them
	QString listing;
	{
		QTextStream out(&listing);
		int count = 0;
		QDirIterator files(sources.data + "/Mods", QDir::Files, QDirIterator::Subdirectories);
		while(files.hasNext() && count < 400000)
		{
			files.next();
			out << files.filePath().mid(sources.data.size() + 1) << '\t' << files.fileInfo().size() << '\n';
			++count;
		}
	}

	for(const auto & text : texts)
		privacy.learn(text.second);
	privacy.learn(sources.description);
	privacy.learnSaveFolder(sources.data + "/Saves");
	// its own fields first, so that a name only the play log gives is known for the other files too
	const QString playText = playLog.isEmpty() ? QString() : privacy.cleanPlayLog(playLog);

	const auto add = [&](const QString & name, const QString & cleaned)
	{
		result.parts.append({name, redacted(cleaned.toUtf8(), sources)});
	};
	QString clientLog;
	for(const auto & text : texts)
	{
		const QString cleaned = privacy.clean(text.second);
		if(text.first == "logs/VCMI_Client_log.txt")
			clientLog = cleaned;
		add(text.first, cleaned);
	}
	if(!playLog.isEmpty())
		add("playlog/" + privacy.clean(playLogs.first().fileName()), playText);

	const QString description = privacy.clean(sources.description);
	if(!description.trimmed().isEmpty())
		add("description.txt", description);
	if(!listing.isEmpty())
		add("mods-listing.txt", privacy.clean(listing));

	// the last crash in the client's log: from "Disaster happened" on, at most 60 lines
	const QStringList lines = clientLog.split('\n');
	for(int i = lines.size() - 1; i >= 0; --i)
		if(lines[i].contains("Disaster happened"))
		{
			const QString crash = lines.mid(i, 60).join('\n');
			add("crash-summary.txt", crash);
			result.crash = QString::fromUtf8(redacted(crash.toUtf8(), sources));
			break;
		}

	result.description = QString::fromUtf8(redacted(description.toUtf8(), sources));
	result.secrets = privacy.secrets();
	return result;
}

void overwriteInDump(QByteArray & dump, const QStringList & secrets)
{
	// every spelling to look for and what goes over it, each once
	QList<QPair<QByteArray, QByteArray>> needles;
	QSet<QByteArray> seen;
	const auto want = [&](const QByteArray & needle, const QByteArray & filler)
	{
		if(needle.size() >= 3 && !seen.contains(needle))
		{
			seen.insert(needle);
			needles.append({needle, filler});
		}
	};
	const auto wideOf = [](const QString & text) { return QByteArray(reinterpret_cast<const char *>(text.utf16()), text.size() * 2); };

	for(const QString & name : secrets)
	{
		if(name.isEmpty())
			continue;
		if(name.size() < 3 && name.at(0).unicode() < 128)
		{
			// a short name is overwritten only where it is a user path's folder ("Users\Al\"), in the plain and the wide spelling, as written, lower and upper case
			for(const QString & variant : {name, name.toLower(), name.toUpper()})
				for(const QString & users : {QString("Users"), QString("users"), QString("USERS")})
					for(const QString & separator : {QString("\\"), QString("/")})
					{
						const QString whole = users + separator + variant + separator;
						const QString over = users + separator + QString(variant.size(), 'x') + separator;
						want(whole.toUtf8(), over.toUtf8());
						want(wideOf(whole), wideOf(over));
					}
			continue;
		}
		for(const QString & variant : {name, name.toLower(), name.toUpper()})
		{
			// as written in UTF-8 and in the PC's local code page (for a name with letters outside ASCII the two differ)
			for(const QByteArray & narrow : {variant.toUtf8(), variant.toLocal8Bit()})
				if(narrow.count('?') != narrow.size())
					want(narrow, QByteArray(narrow.size(), 'x'));
			want(wideOf(variant), wideOf(QString(variant.size(), 'x')));
		}
	}
	if(needles.isEmpty())
		return;

	// one pass: at each place only the needles that begin with these three bytes are compared
	const auto startOf = [](const char * at)
	{
		const auto * bytes = reinterpret_cast<const unsigned char *>(at);
		return static_cast<quint32>(bytes[0]) << 16 | static_cast<quint32>(bytes[1]) << 8 | bytes[2];
	};
	std::vector<bool> begins(1 << 24);
	QHash<quint32, QList<int>> byStart;
	for(int i = 0; i < needles.size(); ++i)
	{
		const quint32 start = startOf(needles[i].first.constData());
		begins[start] = true;
		byStart[start].append(i);
	}

	const QByteArray original = dump;
	char * out = dump.data();
	const char * in = original.constData();
	for(qsizetype at = 0; at + 3 <= original.size(); ++at)
	{
		const quint32 start = startOf(in + at);
		if(!begins[start])
			continue;
		for(const int i : byStart[start])
		{
			const QByteArray & needle = needles[i].first;
			if(at + needle.size() <= original.size() && std::memcmp(in + at, needle.constData(), needle.size()) == 0)
				std::memcpy(out + at, needles[i].second.constData(), needle.size());
		}
	}
}
}
