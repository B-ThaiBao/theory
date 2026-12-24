// Standard C++ has no adaptive mutex. This wrapper gives a glibc
// PTHREAD_MUTEX_ADAPTIVE_NP mutex the lock()/try_lock()/unlock() members, so
// std::lock_guard, std::unique_lock, std::scoped_lock and
// std::condition_variable_any accept it. std::condition_variable does not:
// its wait() only takes std::unique_lock<std::mutex>.
//
// Build and run:
//   g++ -std=c++17 -O2 -pthread code/adaptive_lock.cpp -o /tmp/adaptive_lock
//   /tmp/adaptive_lock

#include <pthread.h>

#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <system_error>
#include <thread>
#include <vector>

class AdaptiveMutex {
public:
    AdaptiveMutex() = default;
    AdaptiveMutex(const AdaptiveMutex&) = delete;
    AdaptiveMutex& operator=(const AdaptiveMutex&) = delete;
    ~AdaptiveMutex() { pthread_mutex_destroy(&mutex_); }

    void lock() {
        const int rc = pthread_mutex_lock(&mutex_);
        if (rc != 0)
            throw std::system_error(rc, std::generic_category(), "pthread_mutex_lock");
    }
    bool try_lock() { return pthread_mutex_trylock(&mutex_) == 0; }
    void unlock() { pthread_mutex_unlock(&mutex_); }
    pthread_mutex_t* native_handle() { return &mutex_; }

private:
    pthread_mutex_t mutex_ = PTHREAD_ADAPTIVE_MUTEX_INITIALIZER_NP;
};

int main() {
    constexpr int Threads = 8;
    constexpr int Iterations = 100000;

    AdaptiveMutex counterMutex;
    long counter = 0;
    std::vector<std::thread> workers;
    for (int t = 0; t < Threads; ++t) {
        workers.emplace_back([&] {
            for (int i = 0; i < Iterations; ++i) {
                std::lock_guard<AdaptiveMutex> guard(counterMutex);
                ++counter;
            }
        });
    }
    for (std::thread& worker : workers)
        worker.join();
    std::printf("lock_guard:  counter = %ld\n", counter);

    AdaptiveMutex from;
    AdaptiveMutex to;
    {
        std::scoped_lock both(from, to);
        std::printf("scoped_lock: both mutexes locked\n");
    }

    AdaptiveMutex queueMutex;
    std::condition_variable_any ready;
    bool hasItem = false;
    std::thread consumer([&] {
        std::unique_lock<AdaptiveMutex> lock(queueMutex);
        ready.wait(lock, [&] { return hasItem; });
        std::printf("condition_variable_any: consumer woke up\n");
    });
    {
        std::lock_guard<AdaptiveMutex> guard(queueMutex);
        hasItem = true;
    }
    ready.notify_one();
    consumer.join();
}
