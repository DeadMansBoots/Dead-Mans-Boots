/*
 * reportprivacy.h, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>

/// What leaves the player's PC in a report, and what is taken out of it first. Only QtCore, so that a test can build a report's texts
/// from a folder of its own.
///
/// Two passes: every source is read with learn() first, then every text goes through clean(). So a name that one file marks is also
/// replaced where another file has it unmarked, and gets the same label all through the report.
class ReportPrivacy
{
public:
	/// collects the names, host names, save names, typed text and chat lines a text holds
	void learn(const QString & text);
	/// the save files of the player's Saves folder, replaced wherever their names turn up
	void learnSaveFolder(const QString & savesFolder);
	/// chat and keys removed, names and saves replaced by "player 1", "host 1", "save 1"
	QString clean(const QString & text);
	/// a play log (one JSON object a line): chat requests, typed names and private settings removed field by field, then clean()
	QString cleanPlayLog(const QString & text);
	/// what has been learned that a crash file is searched for: names and saves of four letters and more, chat lines of eight and more
	QStringList secrets() const;

private:
	enum class Kind { Player, Host, Save, Typed };
	struct Entry
	{
		QString value;
		Kind kind;
		QString label; // given the first time the value is replaced
	};

	void add(const QString & value, Kind kind);
	void addSave(const QString & value);
	QString label(const QString & value, Kind kind);
	QString labelOf(Entry & entry);

	QList<Entry> entries;
	QHash<QString, int> byValue; // lower case value to its place in entries
	QSet<QString> chatLines;
	int counters[4] = {0, 0, 0, 0};
};

namespace ReportTexts
{
	struct Sources
	{
		QString logs;
		QString config;
		QString data;
		QString userName;
		QString homeName;
		QString computerName;
		/// the player's own words in a manual report, or the reason line of an event
		QString description;
		/// more texts to clean with the rest (the log export's): name inside the zip and content
		QList<QPair<QString, QString>> extra;
	};

	struct Result
	{
		/// name inside the zip and content, all cleaned
		QList<QPair<QString, QByteArray>> parts;
		QString description;
		QString crash;
		/// for the crash file
		QStringList secrets;
	};

	/// every text of a report: the logs, the settings, the newest play log, the description, the Mods listing and the crash summary
	Result collect(const Sources & sources);

	/// the Windows user name and computer name, a OneDrive owner and other computers' addresses replaced
	QByteArray redacted(const QByteArray & data, const Sources & sources);
	/// false for a game, server or launcher log written before private text was marked
	bool logCanBeSent(const QString & path);
	/// overwrites each name in a crash file with filler of the same length, in the narrow and wide spellings
	void overwriteInDump(QByteArray & dump, const QStringList & secrets);
}
