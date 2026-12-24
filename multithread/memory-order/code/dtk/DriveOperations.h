#pragma once

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

/* FD-8142: who is working on a drive right now, and how another party asks them to stop.
 *
 * This replaces FlashManager's EnrollGuard map (FD-6683). That one was copied by hand into five places, each
 * registering, signalling and removing its own guard, and its waiters (an eject, the UI's Confirm) held
 * _mUsbProcess for as long as the other operation ran, which stalled every other user of that lock. Here:
 *
 *   - one operation per drive at a time; the holder owns a Scope that releases itself on every exit path;
 *   - another party can ask the holder to stop (RequestCancel) and wait for it to end (WaitReleased); the holder
 *     polls Cancelled() between its steps;
 *   - the registry has its own mutex and knows nothing of FlashManager's locks, and releasing never takes any
 *     other lock, so a waiter that holds one cannot deadlock a holder that is finishing.
 *
 * The registry must outlive every Scope it hands out. */
namespace drive_op {

class Registry {
public:
    struct State {
        std::atomic<bool> cancel{ false };
        bool released = false; // guarded by the registry's mutex
    };
    using Ticket = std::shared_ptr<State>;

    class Scope {
    public:
        Scope() = default;
        Scope(const Scope &) = delete;
        Scope &operator=(const Scope &) = delete;
        Scope(Scope &&other) noexcept : _owner(other._owner), _serial(std::move(other._serial)), _state(std::move(other._state))
        {
            other._owner = nullptr;
        }
        Scope &operator=(Scope &&other) noexcept
        {
            if (this != &other) {
                Release();
                _owner = other._owner;
                _serial = std::move(other._serial);
                _state = std::move(other._state);
                other._owner = nullptr;
            }
            return *this;
        }
        ~Scope() { Release(); }

        explicit operator bool() const { return _state != nullptr; }
        // True once another party has asked this operation to stop. Cheap; poll it between steps.
        bool Cancelled() const { return _state && _state->cancel.load(std::memory_order_relaxed); }
        // For callees that take the flag itself (EnrollDrive's `cancel`).
        const std::atomic<bool> *CancelFlag() const { return _state ? &_state->cancel : nullptr; }

        void Release()
        {
            if (_owner != nullptr) {
                _owner->End(_serial, _state);
                _owner = nullptr;
            }
            _state.reset();
        }

    private:
        friend class Registry;
        Scope(Registry *owner, std::string serial, Ticket state) : _owner(owner), _serial(std::move(serial)), _state(std::move(state)) {}

        Registry *_owner = nullptr;
        std::string _serial;
        Ticket _state;
    };

    // Takes the drive for one operation. Empty when another operation already holds it.
    Scope TryBegin(const std::string &serial)
    {
        std::lock_guard<std::mutex> lock(_m);
        if (_active.find(serial) != _active.end()) {
            return {};
        }
        auto state = std::make_shared<State>();
        _active[serial] = state;
        return Scope(this, serial, state);
    }

    // Asks whatever holds the drive to stop. Returns what to wait on, or null when nothing holds it.
    Ticket RequestCancel(const std::string &serial)
    {
        std::lock_guard<std::mutex> lock(_m);
        const auto it = _active.find(serial);
        if (it == _active.end()) {
            return nullptr;
        }
        it->second->cancel.store(true, std::memory_order_relaxed);
        return it->second;
    }

    // Returns when that operation has ended -- not merely when the drive is free, which another operation may
    // already have taken again.
    void WaitReleased(const Ticket &ticket)
    {
        if (!ticket) {
            return;
        }
        std::unique_lock<std::mutex> lock(_m);
        _cv.wait(lock, [&ticket] { return ticket->released; });
    }

    bool Busy(const std::string &serial) const
    {
        std::lock_guard<std::mutex> lock(_m);
        return _active.find(serial) != _active.end();
    }

private:
    void End(const std::string &serial, const Ticket &state)
    {
        {
            std::lock_guard<std::mutex> lock(_m);
            state->released = true;
            const auto it = _active.find(serial);
            if (it != _active.end() && it->second == state) {
                _active.erase(it);
            }
        }
        _cv.notify_all();
    }

    mutable std::mutex _m;
    std::condition_variable _cv;
    std::unordered_map<std::string, Ticket> _active;
};

} // namespace drive_op
