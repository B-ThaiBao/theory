// Wall-clock cost of one lock + increment + unlock on a default pthread
// mutex and on a robust one, with 1 thread (uncontended) and 4 threads
// (contended). Same method as code/lock_cost.cpp of the hub note.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread code/robust_cost.cpp -o /tmp/robust_cost && /tmp/robust_cost

#include <pthread.h>

#include <chrono>
#include <cstdio>
#include <thread>
#include <vector>

constexpr long TotalOps = 10000000;

static double NanosecondsPerOp(bool robust, int threadCount) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    if (robust)
        pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
    pthread_mutex_t mutex;
    pthread_mutex_init(&mutex, &attr);
    pthread_mutexattr_destroy(&attr);

    long counter = 0;
    std::vector<std::thread> threads;
    const auto start = std::chrono::steady_clock::now();
    for (int t = 0; t < threadCount; ++t) {
        threads.emplace_back([&] {
            for (long i = 0; i < TotalOps / threadCount; ++i) {
                pthread_mutex_lock(&mutex);
                ++counter;
                pthread_mutex_unlock(&mutex);
            }
        });
    }
    for (auto& thread : threads)
        thread.join();
    const auto elapsed = std::chrono::steady_clock::now() - start;
    pthread_mutex_destroy(&mutex);

    const double ns = std::chrono::duration<double, std::nano>(elapsed).count();
    return ns / static_cast<double>(counter);
}

int main() {
    for (int threadCount : { 1, 4 }) {
        const double normal = NanosecondsPerOp(false, threadCount);
        const double robust = NanosecondsPerOp(true, threadCount);
        std::printf("threads = %d: default %6.1f ns, robust %6.1f ns per lock+unlock\n", threadCount, normal, robust);
    }
}
