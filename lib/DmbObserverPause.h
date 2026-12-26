/*
 * DmbObserverPause.h, part of VCMI engine (DMB addition)
 *
 * License: GNU General Public License v2.0 or later
 * Full text of license available in license.txt file, in main folder
 *
 */
#pragma once

#include <atomic>

/// DMB watched games (K, October 23rd: "would like the ability to pause"): the host's observer bar holds the whole game, every AI and the turn timers. The bar sets
/// these; the server that runs inside the same client (a watched game's host) reads them, holds each request from a player while paused and stops its timers,
/// and lets one request through for each step. A server in another process never sees them, so the bar is offered on the host only.
namespace DmbObserverPause
{
inline std::atomic<bool> paused{false};
inline std::atomic<int> steps{0};
/// S704 (K, December 10th: "games are getting desynced with two players in spectator mode, the host can change the speed, but the other can't. theres no sync of
/// speed or pause state for observers"): every observer asks the server (ObserverControl) and the server tells every connection the state (ObserverState), so the
/// pause, the steps and the speed are one game state. The server keeps stepsTotal (every step asked since the game began) and speedMs (the enemy heroes' ms a tile,
/// -1 until anyone sets one); a client keeps what the server last told it in seen*, which the observer bar follows (the host's client writes OmniAI's PAUSE and STEP
/// files from it). Separate variables, because the server and the host's client share this process and the server reads paused and steps to hold requests.
inline std::atomic<int> stepsTotal{0};
inline std::atomic<int> speedMs{-1};
inline std::atomic<bool> seenPaused{false};
inline std::atomic<int> seenStepsTotal{0};
inline std::atomic<int> seenSpeedMs{-1};
/// whether a person has a seat in the watched game, as the server last said (ObserverState)
inline std::atomic<bool> seenHumanSeated{false};

/// Who may pause, step and set the speed of a watched game. The one place this is decided: the server refuses a change from anyone else and the bar greys the
/// buttons. While a person has a seat: the host only (K, November 5th: "time controls only belong to the host always"), so a watcher cannot stop a game
/// someone is playing. With computers only (S720, K, December 22nd: "anyone can pause, but only the host can change the speed"): every observer pauses,
/// resumes and steps, and the speed is the host's.
inline bool mayPause(bool isHost, bool humanSeated)
{
	return isHost || !humanSeated;
}
inline bool maySetSpeed(bool isHost)
{
	return isHost;
}
}
