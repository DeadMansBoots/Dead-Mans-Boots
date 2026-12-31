/*
 * httpsaccess.h, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include <QNetworkAccessManager>

/// DMB (December 31st, S972): Qt's network access with encrypted addresses on Windows. VCMI's prebuilt Qt has no SSL since 1.8.0 (openssl=False: VCMI
/// itself downloads with libcurl), so every "https://" ended in 'Protocol "https" is unknown': the update check, the installer's download, the bug
/// reports and the picture download. This manager sends https through libcurl, which uses Windows' own encryption and certificates, and gives back an
/// ordinary QNetworkReply. Everything else, and every other system, goes the way of the base class.
class HttpsAccess : public QNetworkAccessManager
{
public:
	/// proxy: as in settings, launcher/httpProxy, in libcurl's format; empty: the system's proxy variables
	explicit HttpsAccess(QObject * parent = nullptr, const QString & proxy = {});

	/// for the tests of this program alone: plain http goes through libcurl too, so that a server on this computer can check what is sent
	static bool plainToo;

protected:
	QNetworkReply * createRequest(Operation operation, const QNetworkRequest & request, QIODevice * outgoingData) override;

private:
	QString proxy;
};
