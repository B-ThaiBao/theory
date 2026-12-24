// Verbatim copy of mdd-drive-backend/spin_lock.h (MDD v4.4.11), kept unchanged on purpose:
// the programs in this folder measure this exact code.

#pragma once

#include <atomic>
#include <mutex>

class SpinLock {
    std::atomic_bool _lock;
public:
    SpinLock() :
        _lock{false} {}

    bool try_lock() {
        return  !_lock.load(std::memory_order_relaxed) &&
                !_lock.exchange(true, std::memory_order_acquire);
    }

    void lock() {
        for(;;) {
            if(!_lock.exchange(true, std::memory_order_acquire)) {
                return;
            }
        }

        while(_lock.load(std::memory_order_relaxed)) {
            __builtin_ia32_pause();
        }
    }

    void unlock() {
        _lock.store(false, std::memory_order_release);
    }
};
