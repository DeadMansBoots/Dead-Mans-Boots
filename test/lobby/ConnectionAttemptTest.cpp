/*
 * ConnectionAttemptTest.cpp, part of Dead Man's Boots
 *
 * License: GNU General Public License v2.0 or later
 */
#include "StdInc.h"

#include "../../client/ConnectionAttempt.h"

namespace
{
struct FakeConnection final : INetworkConnection
{
	bool closed = false;
	void sendPacket(const std::vector<std::byte> & message) override {}
	void setAsyncWritesEnabled(bool on) override {}
	void close() override { closed = true; }
};

/// What a client does with its attempts, without a window or a network: it notes what reaches it, and keeps every listener it gave away as the network does
struct Client final : IConnectionAttemptOwner
{
	std::mutex mutex;
	ConnectionAttempts attempts{*this};
	std::shared_ptr<INetworkConnection> connection;
	std::vector<INetworkTimerListener *> timers;
	int triesByTimer = 0;
	int failures = 0;
	int lockedCalls = 0;

	void countLocked()
	{
		// the owner is called with its lock held: nobody can cancel in between
		if(mutex.try_lock())
			mutex.unlock();
		else
			++lockedCalls;
	}

	std::unique_lock<std::mutex> lockForAttempts() override { return std::unique_lock(mutex); }
	void onAttemptFailed(ConnectionAttempt & attempt, const std::string & errorMessage) override
	{
		countLocked();
		++failures;
		timers.push_back(&attempt); // tried again in 5 seconds
	}
	void onAttemptEstablished(ConnectionAttempt & attempt, const std::shared_ptr<INetworkConnection> & established) override
	{
		countLocked();
		connection = established;
	}
	void onAttemptTimer(ConnectionAttempt & attempt) override
	{
		countLocked();
		++triesByTimer;
	}
	void onDisconnected(const std::shared_ptr<INetworkConnection> & which, const std::string & errorMessage) override {}
	void onPacketReceived(const std::shared_ptr<INetworkConnection> & which, const std::vector<std::byte> & message) override {}
};
}

// nothing changes for an attempt that goes on: each failed try is followed by the next one
TEST(ConnectionAttempt, goesOnUntilItIsConnected)
{
	Client client;
	auto & attempt = client.attempts.begin();
	attempt.onConnectionFailed("refused");
	ASSERT_EQ(client.timers.size(), 1);
	client.timers[0]->onTimer();
	EXPECT_EQ(client.triesByTimer, 1);
	const auto connection = std::make_shared<FakeConnection>();
	attempt.onConnectionEstablished(connection);
	EXPECT_EQ(client.connection, connection);
	EXPECT_FALSE(connection->closed);
	EXPECT_EQ(client.lockedCalls, 3);
}

// a reconnect is cancelled while it waits for its next try, and the Join or Host window is opened: the old timer must not try again
TEST(ConnectionAttempt, timerOfACancelledAttemptDoesNothing)
{
	Client client;
	client.attempts.begin().onConnectionFailed("refused");
	client.attempts.end();
	client.timers[0]->onTimer();
	EXPECT_EQ(client.triesByTimer, 0);
	EXPECT_EQ(client.attempts.current(), nullptr);
}

// the same with another host joined meanwhile, before and after that host has answered
TEST(ConnectionAttempt, timerOfAReplacedAttemptDoesNotTouchTheNewOne)
{
	Client client;
	client.attempts.begin().onConnectionFailed("refused");
	auto & other = client.attempts.begin();
	client.timers[0]->onTimer();
	EXPECT_EQ(client.triesByTimer, 0);
	const auto connection = std::make_shared<FakeConnection>();
	other.onConnectionEstablished(connection);
	client.timers[0]->onTimer();
	EXPECT_EQ(client.triesByTimer, 0);
	EXPECT_EQ(client.connection, connection);
	EXPECT_FALSE(connection->closed);
	EXPECT_EQ(client.attempts.current(), &other);
}

// a try was on its way when the player cancelled, and the old host is back: its connection is closed, and the player stays where they are
TEST(ConnectionAttempt, lateConnectionOfAnEndedAttemptIsClosed)
{
	Client client;
	auto & old = client.attempts.begin();
	auto & other = client.attempts.begin();
	const auto mine = std::make_shared<FakeConnection>();
	other.onConnectionEstablished(mine);
	const auto late = std::make_shared<FakeConnection>();
	old.onConnectionEstablished(late);
	EXPECT_TRUE(late->closed);
	EXPECT_FALSE(mine->closed);
	EXPECT_EQ(client.connection, mine);
}

// a try that fails after the cancel says nothing and sets no new timer; a second cancel changes nothing
TEST(ConnectionAttempt, lateFailureOfAnEndedAttemptSetsNoTimer)
{
	Client client;
	auto & old = client.attempts.begin();
	client.attempts.end();
	client.attempts.end();
	old.onConnectionFailed("timed out");
	EXPECT_EQ(client.failures, 0);
	EXPECT_TRUE(client.timers.empty());
}
