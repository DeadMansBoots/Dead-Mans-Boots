/*
 * modstate.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../../lib/modding/AIPlugins.h"

class ModDescription;

/// Class that represent current state of mod in Launcher
/// Provides Qt-based interface to library class ModDescription
class ModState
{
	const ModDescription & impl;

public:
	explicit ModState(const ModDescription & impl);

	QString getName() const;
	QString getNameEnglish() const;
	QString getType() const;
	QString getDescription() const;

	QString getID() const;
	QString getParentID() const;
	QString getTopParentID() const;

	QStringList getDependencies() const;
	QStringList getConflicts() const;
	QStringList getScreenshots() const;

	QString getBaseLanguage() const;
	/// Returns translation progress into specified language in percents, or -1 if unknown
	int getTranslationProgress(const QString & language) const;
	bool hasTranslation(const QString & language) const;

	QMap<QString, QStringList> getChangelog() const;

	/// DMB: the AI plugin this mod carries, from its installed mod.json; nothing if none
	std::optional<AIPluginInfo> getAIPlugin() const;

	QString getInstalledVersion() const;
	QString getRepositoryVersion() const;
	QString getVersion() const;
	QString getUpdateDate() const;
	int getGithubStars() const;

	double getDownloadSizeMegabytes() const;
	size_t getDownloadSizeBytes() const;
	QString getDownloadSizeFormatted() const;
	QStringList getAuthors() const;
	QString getContact() const;
	QString getLicenseUrl() const;
	QString getLicenseName() const;

	QString getDownloadUrl() const;

	QPair<QString, QString> getCompatibleVersionRange() const;

	/// Returns true if mod repository reported that this mod failed automatic validation
	bool isValidationFailed() const;
	bool isSubmod() const;
	bool isCompatibility() const;
	bool isTranslation() const;
	bool isDemoSupport() const;

	bool isVisible() const;
	bool isHidden() const;
	bool isAvailable() const;
	bool isInstalled() const;
	bool isUpdateAvailable() const;
	bool hasOtherFiles() const; // DMB (S764M)
	bool isCompatible() const;
	bool isRepositoryCompatible() const;
	bool isUpdateBlocked() const;
	QPair<QString, QString> getRepositoryCompatibleVersionRange() const;
	bool isKeptDisabled() const;
	/// DMB: one of DMB's own catalog additions, not an entry from VCMI's index (its catalog entry
	/// carries "dmbEntry", which only DMB-Mods-Repository's builder sets)
	bool isDmbCatalogEntry() const;
	/// DMB: a mod of DMB's: one of its catalog's own entries, or a mod made for DMB, whose mod.json names
	/// the addon API it needs ("dmb"), however it was installed. The rest are VCMI's.
	bool isDmbMod() const;
};
