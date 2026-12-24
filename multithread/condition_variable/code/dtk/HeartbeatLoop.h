#pragma once

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>

/* FD-8142: the parts of the CM heartbeat that decide WHEN to beat and HOW to stop, kept free of curl, the
 * drive and the rest of the toolkit so they can be tested alone. ProcessReport::StartHeartbeat owns the
 * work of a beat; this file owns the timing.
 *
 * Two things were wrong with the loop it replaces:
 *  - Stopping it could hang for good. The thread set its own "running" flag as its first statement, so a
 *    Stop that landed between the thread being created and that statement was undone, the loop never
 *    ended, and join() never returned while the start/stop mutex was held.
 *  - One beat that could not reach CM ended the thread for good, and nothing started it again, so a
 *    drive that lost the network for a minute stayed out of Central Management until it was replugged.
 *
 * StopSignal is a request that only Reset() takes back. The heartbeat's waits are on it, so a stop wakes
 * the sleeping thread at once instead of after the next one-second step. */
namespace heartbeat {

constexpr std::chrono::seconds kInterval{15};
constexpr std::chrono::seconds kMaxRetryDelay{300};

/* How long to wait before the next try once `consecutiveFailures` beats in a row could not reach CM
 * (1 = the first one): the usual interval, doubled for each further failure, never more than `max`. A
 * long outage then costs a few calls an hour instead of four a minute, and the beat that finally gets
 * through is at most `max` away. Fewer than one failure is the usual interval. */
constexpr std::chrono::seconds RetryDelay(int consecutiveFailures, std::chrono::seconds interval = kInterval,
                                          std::chrono::seconds max = kMaxRetryDelay)
{
    if (consecutiveFailures <= 1)
        return interval < max ? interval : max;
    const int doublings = consecutiveFailures - 1 > 20 ? 20 : consecutiveFailures - 1; // no overflow, whatever the count
    const auto delay = interval * (1LL << doublings);
    return delay < max ? delay : max;
}

class StopSignal {
public:
    /* Asks the loop to end. Safe from any thread, and wakes every WaitFor now. */
    void Request()
    {
        {
            std::lock_guard<std::mutex> lock(_m);
            _requested = true;
        }
        _cv.notify_all();
    }

    /* Takes the request back. Only the owner does this, before it starts a new loop, never from the loop
     * itself -- a loop that cleared its own stop request is the bug this class exists to prevent. */
    void Reset()
    {
        std::lock_guard<std::mutex> lock(_m);
        _requested = false;
    }

    bool Requested() const
    {
        std::lock_guard<std::mutex> lock(_m);
        return _requested;
    }

    /* Sleeps up to `duration`. True when a stop was requested (before or during the wait), false when
     * the full time passed. */
    template <class Rep, class Period>
    bool WaitFor(std::chrono::duration<Rep, Period> duration)
    {
        std::unique_lock<std::mutex> lock(_m);
        return _cv.wait_for(lock, duration, [this] { return _requested; });
    }

private:
    mutable std::mutex _m;
    std::condition_variable _cv;
    bool _requested = false;
};

} // namespace heartbeat
