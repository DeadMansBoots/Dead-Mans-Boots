/*
 * dmbpackage.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../StdInc.h"

/// DMB (October 23rd: "the addition of DMB mods and .DMB files and an installer that registers it with the system"; December 30th, S934: "one-click
/// mod and map installs"): a .dmb file is a zip with dmb-manifest.json at its top. Format 1 carries one mod, its folder under mod/. Format 2 carries any
/// number of mods (mods/<id>/...) and maps and campaigns (maps/...). The manifest names what is inside, the DMB versions it works with, and every file
/// with its size and SHA-256. Everything is checked before anything is written (the Reviewer's list, .tmp\review-1021\DMB-FILE-SAFETY-CHECKS-1023.md),
/// and the install goes through a staging folder so a failure leaves what was installed as it was.
namespace DmbPackage
{
struct FileEntry
{
	QString path; // "mods/<id>/..." or "maps/...", whatever the format; '/' separated
	QString stored; // its name in the zip
	qint64 size = 0;
	QByteArray sha256; // lowercase hex
};

struct ModEntry
{
	QString id;
	QString name;
	QString version;
};

struct Manifest
{
	int format = 1;
	QString name;
	QString version;
	QString dmbMin;
	QString dmbMax;
	bool signature = false; // present, and not checked: the window says "not verified"
	QList<ModEntry> mods;
	QList<FileEntry> files;

	/// the maps and campaigns, as paths inside the Maps folder
	QStringList maps() const;
};

/// the header is dmb-manifest.json at the top of the zip. NONE: the file has none, it is another program's or not a package at all. WRONG: there is one,
/// and it does not say what a header has to say. Both are offered to another program that opens .dmb (S971). GOOD: a package of ours, whatever else is
/// wrong with it (damaged, unsafe, made for a newer version): no other program can help there.
enum class Header
{
	GOOD,
	WRONG,
	NONE
};

struct Inspection
{
	bool ok = false;
	Header header = Header::GOOD;
	QString reason; // why it is refused, in plain words
	QStringList warnings; // unusual and not unsafe: the player may install it anyway
	Manifest manifest;
	qint64 totalSize = 0;
};

/// the maps of a package against the Maps folder: not there, there with the same bytes, there with others
struct MapState
{
	QStringList fresh;
	QStringList same;
	QStringList different;
};

/// what is wrong with one name inside the package, or an empty string when nothing is
QString nameProblem(const QString & name);

/// reads the package and checks all of it; writes nothing. With a folder to install into, its disk's free room is checked too.
Inspection inspect(const QString & packagePath, const QString & runningDmbVersion, const QString & roomFolder = {});

MapState compareMaps(const Manifest & manifest, const QString & mapsDir);

/// installs the package: mods into modsDir/<id>, maps into mapsDir. Unpacked into a staging folder, every file's size and hash checked, then moved into
/// place; a map that is there with other contents is replaced only with replaceMaps. False with a plain reason when anything fails, what was installed
/// kept as it was.
bool install(const QString & packagePath, const QString & modsDir, const QString & mapsDir, const QString & runningDmbVersion, bool replaceMaps, QString & reason);

/// a .dmb made from a mod's folder (the folder's name is the id), in format 1, which every version since beta 16 opens; false with a plain reason when
/// the folder holds a link, has no mod.json, or a file carries the Windows user name, the computer name or a user folder path (October 11th: no
/// personal information in what leaves the PC)
bool make(const QString & modFolder, const QString & outPath, const QString & dmbMin, QString & reason);

/// a .dmb of format 2 from several sources: a folder is a mod, a file is a map or campaign; the same refusals as make()
bool makePack(const QStringList & sources, const QString & outPath, const QString & dmbMin, QString & reason);

/// deletes a folder and what is in it. A link or junction in it, or the folder itself being one, is taken away as a link: what it points to stays
/// (QDir::removeRecursively walks through a junction and empties the folder behind it; the Reviewer's D2, December 31st)
bool removeTree(const QString & path);

/// removes what an interrupted or failed install left in the mods folder (.dmb-staging-* and .dmb-old-* folders) and beside the maps (*.dmb-old-*),
/// putting back anything that was moved aside and not replaced; the number of leftovers dealt with
int sweep(const QString & modsDir, const QString & mapsDir);
}
