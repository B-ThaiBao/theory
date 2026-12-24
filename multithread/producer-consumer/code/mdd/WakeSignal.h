#pragma once

/* Lets one thread sleep until another has changed something it looks at.
 *
 * The waiter notes how many signals there have been (Seen), looks at whatever it wants to look at,
 * and waits for a signal it has not seen (WaitForChange). A change made after Seen() is therefore
 * never slept through: either it is visible in what the waiter looks at next, or it is the signal
 * that ends the wait at once. The waiter decides what "something to do" means; this only wakes it. */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>

class WakeSignal {
public:
    using Clock = std::chrono::steady_clock;

    std::uint64_t Seen() const {
        std::lock_guard<std::mutex> lock(_mutex);
        return _signals;
    }

    /* Call after the change is made. Safe under the caller's own locks: the waiter holds nothing
     * else while it waits. */
    void Signal() {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            ++_signals;
        }
        _changed.notify_all();
    }

    /* True as soon as there has been a signal since `seen`; false when `until` passes without one. */
    bool WaitForChange(std::uint64_t seen, Clock::time_point until) {
        std::unique_lock<std::mutex> lock(_mutex);
        return _changed.wait_until(lock, until, [this, seen] { return _signals != seen; });
    }

private:
    mutable std::mutex _mutex;
    std::condition_variable _changed;
    std::uint64_t _signals{ 0 };
};

/* Sleeps until `ready()` is true and returns true, or returns false once `stop` is set. `ready` is looked at after
 * every signal, and every `recheck` besides: that is how a `stop` that nobody signals is noticed. */
template <typename Ready>
bool WaitUntilReady(WakeSignal &signal, const std::atomic<bool> &stop, Ready ready, WakeSignal::Clock::duration recheck) {
    while (true) {
        const auto seen = signal.Seen();
        if (stop)
            return false;
        if (ready())
            return true;
        signal.WaitForChange(seen, WakeSignal::Clock::now() + recheck);
    }
}
