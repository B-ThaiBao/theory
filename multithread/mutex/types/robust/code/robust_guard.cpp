// RAII lock guard for a robust mutex, run on its paths: nobody died,
// repair succeeds, repair gives up, repair throws.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread code/robust_guard.cpp -o /tmp/robust_guard
//   /tmp/robust_guard

#include <pthread.h>

#include <cerrno>
#include <cstdio>
#include <stdexcept>
#include <system_error>

// RAII lock for a robust mutex. repair() runs only after EOWNERDEAD; it
// must make the protected data consistent and return true, or return
// false to give the mutex up for good (ENOTRECOVERABLE for everyone).
class RobustLockGuard {
public:
    template <typename Repair>
    RobustLockGuard(pthread_mutex_t& target, Repair repair) : mutex(target) {
        int rc = pthread_mutex_lock(&mutex);
        if (rc == EOWNERDEAD) {
            bool repaired = false;
            try {
                repaired = repair();
            } catch (...) {
                pthread_mutex_unlock(&mutex);
                throw;
            }
            if (repaired)
                rc = pthread_mutex_consistent(&mutex);
            else
                rc = ENOTRECOVERABLE;
            if (rc != 0)
                pthread_mutex_unlock(&mutex);
        }
        if (rc != 0)
            throw std::system_error(rc, std::generic_category(), "robust mutex");
    }

    ~RobustLockGuard() { pthread_mutex_unlock(&mutex); }

    RobustLockGuard(const RobustLockGuard&) = delete;
    RobustLockGuard& operator=(const RobustLockGuard&) = delete;

private:
    pthread_mutex_t& mutex;
};

static pthread_mutex_t shared;

static void InitRobust() {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
    pthread_mutex_init(&shared, &attr);
    pthread_mutexattr_destroy(&attr);
}

static void* DieHoldingLock(void*) {
    pthread_mutex_lock(&shared);
    return nullptr;
}

static void KillOwner() {
    pthread_t thread;
    pthread_create(&thread, nullptr, DieHoldingLock, nullptr);
    pthread_join(thread, nullptr);
}

template <typename Repair>
static void Run(const char* name, Repair repair) {
    try {
        RobustLockGuard guard(shared, repair);
        std::printf("%-26s: locked, data consistent\n", name);
    } catch (const std::exception& e) {
        std::printf("%-26s: exception \"%s\"\n", name, e.what());
    }
}

int main() {
    auto repairOk = [] {
        std::printf("  repair() runs, returns true\n");
        return true;
    };
    auto repairGiveUp = [] {
        std::printf("  repair() runs, returns false\n");
        return false;
    };
    auto repairThrows = []() -> bool {
        std::printf("  repair() runs, throws\n");
        throw std::runtime_error("disk full");
    };

    InitRobust();
    Run("nobody died", repairOk);
    KillOwner();
    Run("owner died, repaired", repairOk);
    Run("next lock", repairOk);

    KillOwner();
    Run("owner died, repair gave up", repairGiveUp);
    Run("next lock", repairOk);

    pthread_mutex_destroy(&shared);
    InitRobust();
    KillOwner();
    Run("owner died, repair threw", repairThrows);
    Run("next lock", repairOk);
    pthread_mutex_destroy(&shared);
}
