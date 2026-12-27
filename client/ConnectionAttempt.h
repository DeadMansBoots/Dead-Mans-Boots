/*
 * ConnectionAttempt.h, part of VCMI client (Dead Man's Boots)
 *
 * Authors: listed in file AUTHORS in main folder
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include "../lib/network/NetworkInterface.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

class ConnectionAttempt;

/// Whoever makes connection attempts. The three calls about an attempt come with lockForAttempts() held, and only while that attempt goes on
class IConnectionAttemptOwner : public INetworkConnectionListener
{
public:
	/// The lock under which attempts are begun and ended. Empty when there is nothing to lock
	virtual std::unique_lock<std::mutex> lockForAttempts() = 0;

	virtual void onAttemptFailed(ConnectionAttempt & attempt, const std::string & errorMessage) = 0;
	virtual void onAttemptEstablished(ConnectionAttempt & attempt, const std::shared_ptr<INetworkConnection> & connection) = 0;
	virtual void onAttemptTimer(ConnectionAttempt & attempt) = 0;
};

/// One attempt to reach a server, with all its tries. The network is given the attempt itself as the listener of everything that is started for it (a connection,
/// the timer until the next try), so whatever still comes for an attempt that was cancelled or replaced finds that attempt, ended, and not the one of now
class ConnectionAttempt final : public INetworkClientListener, public INetworkTimerListener
{
	friend class ConnectionAttempts;

	IConnectionAttemptOwner & owner;
	std::atomic<bool> ended = false;

public:
	/// set for an automatic reconnect: a server that cannot be reached is tried again until then
	std::optional<std::chrono::steady_clock::time_point> comeBackUntil;

	explicit ConnectionAttempt(IConnectionAttemptOwner & owner)
		: owner(owner)
	{
	}

	void onConnectionFailed(const std::string & errorMessage) override
	{
		const auto lock = owner.lockForAttempts();
		if(!ended)
			owner.onAttemptFailed(*this, errorMessage);
	}

	void onConnectionEstablished(const std::shared_ptr<INetworkConnection> & connection) override
	{
		const auto lock = owner.lockForAttempts();
		if(ended)
			connection->close(); // the player does not want to go there any more
		else
			owner.onAttemptEstablished(*this, connection);
	}

	void onTimer() override
	{
		const auto lock = owner.lockForAttempts();
		if(!ended)
			owner.onAttemptTimer(*this);
	}

	// the connection knows which one it is, and the owner compares it with the one in use
	void onDisconnected(const std::shared_ptr<INetworkConnection> & connection, const std::string & errorMessage) override
	{
		owner.onDisconnected(connection, errorMessage);
	}

	void onPacketReceived(const std::shared_ptr<INetworkConnection> & connection, const std::vector<std::byte> & message) override
	{
		owner.onPacketReceived(connection, message);
	}
};

/// At most one attempt goes on at a time. The network keeps plain references to its listeners, so an ended attempt (a few bytes) stays until its owner goes
class ConnectionAttempts
{
	IConnectionAttemptOwner & owner;
	std::vector<std::unique_ptr<ConnectionAttempt>> attempts;

public:
	explicit ConnectionAttempts(IConnectionAttemptOwner & owner)
		: owner(owner)
	{
	}

	/// The attempt that goes on (or whose connection is the last one made), nullptr when it was ended
	ConnectionAttempt * current() const
	{
		return attempts.empty() || attempts.back()->ended ? nullptr : attempts.back().get();
	}

	void end()
	{
		if(auto * attempt = current())
			attempt->ended = true;
	}

	ConnectionAttempt & begin()
	{
		end();
		attempts.push_back(std::make_unique<ConnectionAttempt>(owner));
		return *attempts.back();
	}
};
