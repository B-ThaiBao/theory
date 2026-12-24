// std::mutex has no robust option. Forcing one through native_handle()
// (formally undefined: it initializes an already initialized mutex) shows
// why its interface cannot carry EOWNERDEAD: lock() throws and try_lock()
// returns false, yet in both cases the calling thread now holds the mutex.
// Do not do this in real code.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread code/std_mutex_hack.cpp -o /tmp/std_mutex_hack
//   /tmp/std_mutex_hack

#include <pthread.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <system_error>
#include <thread>

static const char* Name(int err) {
    if (err == 0)
        return "0";
    return strerrorname_np(err);
}

static void DieHoldingLock(std::mutex& mutex) {
    std::thread([&mutex] { mutex.lock(); }).join();
}

int main() {
    std::mutex mutex;
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
    pthread_mutex_init(mutex.native_handle(), &attr);
    pthread_mutexattr_destroy(&attr);

    DieHoldingLock(mutex);
    try {
        std::lock_guard<std::mutex> guard(mutex);
        std::printf("lock_guard: locked\n");
    } catch (const std::system_error& e) {
        std::printf("lock_guard threw std::system_error: \"%s\", code %d\n", e.what(), e.code().value());
    }
    std::printf("pthread_mutex_consistent -> %s\n", Name(pthread_mutex_consistent(mutex.native_handle())));
    mutex.unlock();

    DieHoldingLock(mutex);
    const bool locked = mutex.try_lock();
    std::printf("try_lock -> %s\n", locked ? "true" : "false");
    std::printf("pthread_mutex_consistent -> %s\n", Name(pthread_mutex_consistent(mutex.native_handle())));
    mutex.unlock();
}
