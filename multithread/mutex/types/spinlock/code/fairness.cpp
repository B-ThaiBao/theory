// Throughput and fairness over a fixed time: T threads (default 8) start
// together and hammer one lock for about 500 ms. Acquisitions after the stop
// flag is set are not counted. Prints the real length of the window (first
// worker start to the stop flag), the total number of acquisitions, and the
// smallest and largest count of a single thread.
//
// Build and run:
//   g++ -std=c++17 -O2 -pthread code/fairness.cpp -o /tmp/fairness
//   /tmp/fairness [T]

#include "spinlocks.h"

#include <pthread.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <numeric>
#include <thread>
#include <vector>

namespace {

constexpr int DefaultThreads = 8;
constexpr auto Duration = std::chrono::milliseconds(500);

using Clock = std::chrono::steady_clock;

struct alignas(64) Started {
    Clock::time_point at;
};

template <typename Lock>
void Measure(const char* name, int threads) {
    Lock lock;
    long shared = 0;
    std::atomic<bool> stop{false};
    std::vector<long> counts(threads, 0);
    std::vector<Started> started(threads);
    pthread_barrier_t start;
    pthread_barrier_init(&start, nullptr, threads + 1);

    std::vector<std::thread> workers;
    for (int t = 0; t < threads; ++t) {
        workers.emplace_back([&, t] {
            long mine = 0;
            pthread_barrier_wait(&start);
            started[t].at = Clock::now();
            for (;;) {
                lock.lock();
                if (stop.load(std::memory_order_relaxed)) {
                    lock.unlock();
                    break;
                }
                ++shared;
                lock.unlock();
                ++mine;
            }
            counts[t] = mine;
        });
    }

    pthread_barrier_wait(&start);
    std::this_thread::sleep_for(Duration);
    stop.store(true, std::memory_order_relaxed);
    const Clock::time_point stopped = Clock::now();
    for (std::thread& worker : workers) {
        worker.join();
    }
    pthread_barrier_destroy(&start);

    Clock::time_point begin = started[0].at;
    for (const Started& s : started) {
        begin = std::min(begin, s.at);
    }
    const double windowMs = std::chrono::duration<double, std::milli>(stopped - begin).count();

    const long total = std::accumulate(counts.begin(), counts.end(), 0L);
    const auto [low, high] = std::minmax_element(counts.begin(), counts.end());
    std::printf("%-6s T=%2d in %3.0f ms: total %8ld, per thread min %8ld max %8ld%s\n",
                name, threads, windowMs, total, *low, *high, total == shared ? "" : " WRONG");
}

}  // namespace

int main(int argc, char** argv) {
    int threads = DefaultThreads;
    if (argc > 1) {
        threads = std::atoi(argv[1]);
    }
    Measure<TasLock>("tas", threads);
    Measure<TtasLock>("ttas", threads);
    Measure<TicketLock>("ticket", threads);
    Measure<std::mutex>("mutex", threads);
    return 0;
}
