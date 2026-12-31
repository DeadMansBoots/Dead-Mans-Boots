/*
 * dmbhandover.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../StdInc.h"

/// DMB (December 31st, S971: "if there is no header or the header is incorrect, DMB should offer to pass it off to another program that's registered
/// with the system to open .dmb files"): which other program Windows knows for .dmb, and the handing over. Nothing here asks or decides: the window in
/// cmodlistview_moc.cpp does, and always with a Cancel. This program never offers itself.
namespace DmbHandover
{
struct Program
{
	QString name; // as the program calls itself
	QString command; // its registered open command, with %1 where the file goes

	bool known() const { return !command.isEmpty(); }
};

/// the program registered for .dmb that is not this one: the double-click's own first, then those in "Open with". Not known() when there is none.
Program otherProgram();

/// starts that program on the file; false when Windows would not start it
bool open(const Program & program, const QString & filePath);

/// Windows' own "Open with" window for the file; false when it could not be shown or was closed without a choice
bool openWith(QWidget * parent, const QString & filePath);

/// true when this launcher was itself started on this file by a hand-over from here: the file has come back, and is not offered a second time
bool cameBack(const QString & filePath);

/// the program file and the arguments of a registered command for this file; empty when the command names no program that is there (for the tests)
QStringList commandLine(const QString & command, const QString & filePath);
}
