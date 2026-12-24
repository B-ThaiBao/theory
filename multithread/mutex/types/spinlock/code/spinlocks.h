// Hand-written spinlocks used by the programs in this folder: TAS, TTAS,
// ticket lock, and a thin wrapper over pthread_spinlock_t. Each one has
// lock() and unlock(), so std::lock_guard works with all of them.

#pragma once

#include <pthread.h>

#include <atomic>
#include <cstdint>

// Test-and-set: every attempt is an atomic exchange, even while the lock is held.
class TasLock {
public:
    void lock() noexcept {
        while (locked_.exchange(true, std::memory_order_acquire)) {
        }
    }

    bool try_lock() noexcept { return !locked_.exchange(true, std::memory_order_acquire); }

    void unlock() noexcept { locked_.store(false, std::memory_order_release); }

private:
    std::atomic<bool> locked_{false};
};

// Test-and-test-and-set: wait with plain loads and PAUSE, exchange only when the lock looks free.
class TtasLock {
public:
    void lock() noexcept {
        for (;;) {
            if (!locked_.exchange(true, std::memory_order_acquire)) {
                return;
            }
            while (locked_.load(std::memory_order_relaxed)) {
                __builtin_ia32_pause();
            }
        }
    }

    bool try_lock() noexcept {
        return !locked_.load(std::memory_order_relaxed) &&
               !locked_.exchange(true, std::memory_order_acquire);
    }

    void unlock() noexcept { locked_.store(false, std::memory_order_release); }

private:
    std::atomic<bool> locked_{false};
};

// Ticket lock: take a number, wait until it is served. Strict FIFO order.
class TicketLock {
public:
    void lock() noexcept {
        const std::uint32_t ticket = next_.fetch_add(1, std::memory_order_relaxed);
        while (serving_.load(std::memory_order_acquire) != ticket) {
            __builtin_ia32_pause();
        }
    }

    void unlock() noexcept {
        const std::uint32_t current = serving_.load(std::memory_order_relaxed);
        serving_.store(current + 1, std::memory_order_release);
    }

private:
    std::atomic<std::uint32_t> next_{0};
    std::atomic<std::uint32_t> serving_{0};
};

class PthreadSpinLock {
public:
    PthreadSpinLock() noexcept { pthread_spin_init(&lock_, PTHREAD_PROCESS_PRIVATE); }
    ~PthreadSpinLock() { pthread_spin_destroy(&lock_); }

    PthreadSpinLock(const PthreadSpinLock&) = delete;
    PthreadSpinLock& operator=(const PthreadSpinLock&) = delete;

    void lock() noexcept { pthread_spin_lock(&lock_); }
    bool try_lock() noexcept { return pthread_spin_trylock(&lock_) == 0; }
    void unlock() noexcept { pthread_spin_unlock(&lock_); }

private:
    pthread_spinlock_t lock_;
};
