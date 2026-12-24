#pragma once

/* FD-8541: lets the scan's owner hold back new files from MD Core for a while.
 *
 * MDD's engine guard restarts an engine that exhausts memory. While it does, every file sent to MD
 * Core would come back without that engine's verdict, so MDD pauses this job's submissions for the
 * restart and resumes them once the engine is ready. Files already in flight carry on; only the
 * next ones wait.
 *
 * A pause is a lease, not a flag: it ends by itself at its deadline. A resume that never arrives --
 * a lost reply, a crashed caller -- therefore costs at most the lease, never the rest of the scan.
 * Stopping the job (Release) opens the gate at once, so a cancel is never held up by a pause. */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>

class SubmissionGate {
public:
    using Clock = std::chrono::steady_clock;

    /* Holds new submissions back until Resume() or `lease` from now, whichever is first. A second
     * Pause() replaces the deadline. */
    void Pause(std::chrono::milliseconds lease) {
        std::lock_guard<std::mutex> lock(_mutex);
        _paused = true;
        _until = Clock::now() + lease;
    }

    void Resume() {
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _paused = false;
        }
        _open.notify_all();
    }

    bool Paused() const {
        std::lock_guard<std::mutex> lock(_mutex);
        return Holding();
    }

    /* Wakes every waiter so it can see `stop` (the processor's own stop flag, set before this). */
    void Release() {
        std::lock_guard<std::mutex> lock(_mutex);
        _open.notify_all();
    }

    /* Blocks a submitter while the gate is held. Returns once it opens -- resumed, or the lease
     * ran out -- or as soon as `stop` is set, in which case it returns false. */
    bool WaitOpen(const std::atomic_bool &stop) {
        std::unique_lock<std::mutex> lock(_mutex);
        while (!stop && Holding())
            _open.wait_until(lock, _until);
        if (!Holding())
            _paused = false; // a lease that ran out ends the pause for everyone
        return !stop;
    }

private:
    bool Holding() const { return _paused && Clock::now() < _until; }

    mutable std::mutex _mutex;
    std::condition_variable _open;
    bool _paused = false;
    Clock::time_point _until{};
};
