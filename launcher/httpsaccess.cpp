/*
 * httpsaccess.cpp, part of VCMI engine
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#include "StdInc.h"
#include "httpsaccess.h"

#include <QCoreApplication>
#include <QNetworkReply>

#if defined(VCMI_WINDOWS) && defined(ENABLE_LIBCURL)
#define DMB_HTTPS_BY_CURL
#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <curl/curl.h>
#endif

bool HttpsAccess::plainToo = false;

HttpsAccess::HttpsAccess(QObject * parent, const QString & proxy)
	: QNetworkAccessManager(parent)
	, proxy(proxy)
{
}

#ifdef DMB_HTTPS_BY_CURL
namespace
{
/// one request, made by libcurl on a thread of its own. The thread touches only what is marked so; it reports to the reply through the event loop of the
/// reply's thread, as Qt's own replies do, and is ended and waited for before the reply goes.
class CurlReply : public QNetworkReply
{
	const QByteArray address;
	const QByteArray proxy;
	const QByteArray body;
	const bool post;
	const bool head;
	QList<QPair<QByteArray, QByteArray>> headers;

	std::atomic<bool> stop{false}; // both threads
	QByteArray received; // the thread's until it has ended, then the reply's
	curl_off_t lastReported = -1; // the thread's
	std::chrono::steady_clock::time_point lastReport; // the thread's
	std::thread worker;

	qint64 position = 0;

	static size_t onData(char * data, size_t size, size_t count, void * self)
	{
		static_cast<CurlReply *>(self)->received.append(data, static_cast<int>(size * count));
		return size * count;
	}

	static int onProgress(void * userdata, curl_off_t total, curl_off_t got, curl_off_t, curl_off_t)
	{
		auto * self = static_cast<CurlReply *>(userdata);
		const auto now = std::chrono::steady_clock::now();
		// ten times a second is enough for a number on a button
		if(got > 0 && got != self->lastReported && (now - self->lastReport > std::chrono::milliseconds(100) || got == total))
		{
			self->lastReported = got;
			self->lastReport = now;
			QMetaObject::invokeMethod(self, [self, got, total]()
			{
				if(!self->isFinished())
					emit self->downloadProgress(got, total > 0 ? static_cast<qint64>(total) : -1);
			}, Qt::QueuedConnection);
		}
		return self->stop ? 1 : 0;
	}

	void work()
	{
		long status = 0;
		std::array<char, CURL_ERROR_SIZE> details = {};
		CURLcode result = CURLE_FAILED_INIT;
		if(CURL * handle = curl_easy_init())
		{
			curl_slist * list = nullptr;
			for(const auto & header : headers)
				list = curl_slist_append(list, (header.first + ": " + header.second).constData());
			list = curl_slist_append(list, "Expect:"); // no pause before a body is sent

			// the same way as lib/network/HttpDownloader.cpp, which loads the mods: see there for the reasons
			curl_easy_setopt(handle, CURLOPT_URL, address.constData());
			curl_easy_setopt(handle, CURLOPT_HTTPHEADER, list);
			curl_easy_setopt(handle, CURLOPT_ERRORBUFFER, details.data());
			curl_easy_setopt(handle, CURLOPT_NOSIGNAL, 1L);
			curl_easy_setopt(handle, CURLOPT_FOLLOWLOCATION, 1L);
			curl_easy_setopt(handle, CURLOPT_MAXREDIRS, 10L);
			curl_easy_setopt(handle, CURLOPT_CONNECTTIMEOUT, 30L);
			curl_easy_setopt(handle, CURLOPT_LOW_SPEED_LIMIT, 1L);
			curl_easy_setopt(handle, CURLOPT_LOW_SPEED_TIME, 60L);
			curl_easy_setopt(handle, CURLOPT_PROTOCOLS_STR, HttpsAccess::plainToo ? "http,https" : "https");
			curl_easy_setopt(handle, CURLOPT_REDIR_PROTOCOLS_STR, HttpsAccess::plainToo ? "http,https" : "https");
			curl_easy_setopt(handle, CURLOPT_SSLVERSION, static_cast<long>(CURL_SSLVERSION_TLSv1_2));
			curl_easy_setopt(handle, CURLOPT_SSL_OPTIONS, static_cast<long>(CURLSSLOPT_REVOKE_BEST_EFFORT));
			curl_easy_setopt(handle, CURLOPT_WRITEFUNCTION, &CurlReply::onData);
			curl_easy_setopt(handle, CURLOPT_WRITEDATA, this);
			curl_easy_setopt(handle, CURLOPT_XFERINFOFUNCTION, &CurlReply::onProgress);
			curl_easy_setopt(handle, CURLOPT_XFERINFODATA, this);
			curl_easy_setopt(handle, CURLOPT_NOPROGRESS, 0L);
			if(!proxy.isEmpty())
				curl_easy_setopt(handle, CURLOPT_PROXY, proxy.constData());
			if(head)
				curl_easy_setopt(handle, CURLOPT_NOBODY, 1L);
			if(post)
			{
				curl_easy_setopt(handle, CURLOPT_POST, 1L);
				curl_easy_setopt(handle, CURLOPT_POSTFIELDS, body.constData());
				curl_easy_setopt(handle, CURLOPT_POSTFIELDSIZE_LARGE, static_cast<curl_off_t>(body.size()));
			}
			result = curl_easy_perform(handle);
			curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &status);
			curl_slist_free_all(list);
			curl_easy_cleanup(handle);
		}
		const QString reason = QString::fromUtf8(details[0] ? details.data() : curl_easy_strerror(result));
		QMetaObject::invokeMethod(this, [this, result, status, reason]() { done(result, static_cast<int>(status), reason); }, Qt::QueuedConnection);
	}

	void done(CURLcode result, int status, const QString & reason)
	{
		if(isFinished())
			return;
		if(status > 0)
			setAttribute(QNetworkRequest::HttpStatusCodeAttribute, status);
		if(result != CURLE_OK)
			setError(result == CURLE_PEER_FAILED_VERIFICATION || result == CURLE_SSL_CONNECT_ERROR ? SslHandshakeFailedError
				: result == CURLE_COULDNT_RESOLVE_HOST ? HostNotFoundError
				: result == CURLE_COULDNT_CONNECT ? ConnectionRefusedError
				: result == CURLE_OPERATION_TIMEDOUT ? TimeoutError : UnknownNetworkError, reason);
		else if(status >= 400)
			setError(status == 404 ? ContentNotFoundError : status == 401 ? AuthenticationRequiredError : status == 403 ? ContentAccessDenied
				: status >= 500 ? UnknownServerError : UnknownContentError, QCoreApplication::translate("HttpsAccess", "%1 answered with error %2").arg(url().host()).arg(status));
		setFinished(true);
		if(!received.isEmpty())
			emit readyRead();
		emit finished();
	}

public:
	CurlReply(QObject * parent, QNetworkAccessManager::Operation operation, const QNetworkRequest & request, const QByteArray & body, const QString & proxy)
		: QNetworkReply(parent)
		, address(request.url().toEncoded())
		, proxy(proxy.toUtf8())
		, body(body)
		, post(operation == QNetworkAccessManager::PostOperation)
		, head(operation == QNetworkAccessManager::HeadOperation)
	{
		setRequest(request);
		setUrl(request.url());
		setOperation(operation);
		for(const auto & name : request.rawHeaderList())
			headers.push_back({name, request.rawHeader(name)});
		if(!request.hasRawHeader("User-Agent"))
			headers.push_back({"User-Agent", "DeadMansBoots-Launcher"});
		open(QIODevice::ReadOnly | QIODevice::Unbuffered);
		static std::once_flag once;
		std::call_once(once, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });
		worker = std::thread([this]() { work(); });
	}

	~CurlReply() override
	{
		stop = true;
		if(worker.joinable())
			worker.join();
	}

	void abort() override
	{
		stop = true;
		if(isFinished())
			return;
		setError(OperationCanceledError, QCoreApplication::translate("HttpsAccess", "Stopped"));
		setFinished(true);
		emit finished();
	}

	bool isSequential() const override { return true; }

	/// nothing is handed out before the end: the thread is still writing
	qint64 bytesAvailable() const override
	{
		return (isFinished() && error() != OperationCanceledError ? received.size() - position : 0) + QNetworkReply::bytesAvailable();
	}

protected:
	qint64 readData(char * data, qint64 size) override
	{
		if(!isFinished() || error() == OperationCanceledError)
			return 0;
		const qint64 part = std::min<qint64>(size, received.size() - position);
		if(part <= 0)
			return -1;
		std::copy_n(received.constData() + position, part, data);
		position += part;
		return part;
	}
};
}
#endif

QNetworkReply * HttpsAccess::createRequest(Operation operation, const QNetworkRequest & request, QIODevice * outgoingData)
{
#ifdef DMB_HTTPS_BY_CURL
	const QString scheme = request.url().scheme().toLower();
	if((scheme == "https" || (plainToo && scheme == "http")) && (operation == GetOperation || operation == HeadOperation || operation == PostOperation))
	{
		QByteArray body;
		if(outgoingData)
		{
			if(!outgoingData->isOpen())
				outgoingData->open(QIODevice::ReadOnly);
			body.reserve(static_cast<int>(std::max<qint64>(0, outgoingData->size()))); // and size() first: a QHttpMultiPart lays out its parts there, read() before it ends in an access violation
			std::array<char, 65536> part;
			for(qint64 got = outgoingData->read(part.data(), part.size()); got > 0; got = outgoingData->read(part.data(), part.size()))
				body.append(part.data(), static_cast<int>(got));
		}
		return new CurlReply(this, operation, request, body, proxy); // get() and post() pass its finished() on to the manager's own
	}
#endif
	return QNetworkAccessManager::createRequest(operation, request, outgoingData);
}
