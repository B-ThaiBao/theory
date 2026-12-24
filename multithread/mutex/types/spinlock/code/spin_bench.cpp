// Contention benchmark. T threads share Total lock operations equally
// (default 880000, so 22 and 44 threads do the same work). Each operation is
// lock -> add 1 to a shared counter Inside times (default 1) -> unlock, with
// no work outside the lock; Inside sets how long the lock is held.
// Prints wall time (from the first worker leaving the start barrier to the
// last worker finishing, so a late main thread cannot shorten it), CPU time of
// the whole process (user + sys, from getrusage), the average number of busy
// CPUs (cpu / wall), the cost per operation, and context switches: voluntary
// (the thread slept) and involuntary (the scheduler took the CPU away).
//
// Build and run:
//   g++ -std=c++17 -O2 -pthread code/spin_bench.cpp -o /tmp/spin_bench
//   /tmp/spin_bench <tas|ttas|ticket|pthread|mdd|mutex> <T> [Total] [Inside]

#include "mdd_spin_lock.h"
#include "spinlocks.h"

#include <pthread.h>
#include <sys/resource.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

namespace {

constexpr long DefaultTotal = 880000;
constexpr int DefaultInside = 1;

using Clock = std::chrono::steady_clock;

struct Config {
    int threads = 0;
    long total = DefaultTotal;
    int inside = DefaultInside;
};

struct alignas(64) SharedCounter {
    volatile long value = 0;
};

struct alignas(64) Span {
    Clock::time_point begin;
    Clock::time_point end;
};

double Milliseconds(const timeval& tv) {
    return tv.tv_sec * 1000.0 + tv.tv_usec / 1000.0;
}

template <typename Lock>
int Run(const char* name, const Config& config) {
    const long rounds = config.total / config.threads;
    Lock lock;
    SharedCounter counter;
    pthread_barrier_t start;
    pthread_barrier_init(&start, nullptr, config.threads + 1);

    rusage before{};
    getrusage(RUSAGE_SELF, &before);

    std::vector<Span> spans(config.threads);
    std::vector<std::thread> workers;
    for (int t = 0; t < config.threads; ++t) {
        workers.emplace_back([&, t] {
            pthread_barrier_wait(&start);
            spans[t].begin = Clock::now();
            for (long r = 0; r < rounds; ++r) {
                lock.lock();
                for (int i = 0; i < config.inside; ++i) {
                    counter.value = counter.value + 1;
                }
                lock.unlock();
            }
            spans[t].end = Clock::now();
        });
    }

    pthread_barrier_wait(&start);
    for (std::thread& worker : workers) {
        worker.join();
    }

    rusage after{};
    getrusage(RUSAGE_SELF, &after);
    pthread_barrier_destroy(&start);

    Clock::time_point begin = spans[0].begin;
    Clock::time_point end = spans[0].end;
    for (const Span& span : spans) {
        begin = std::min(begin, span.begin);
        end = std::max(end, span.end);
    }
    const double wallMs = std::chrono::duration<double, std::milli>(end - begin).count();
    const double userMs = Milliseconds(after.ru_utime) - Milliseconds(before.ru_utime);
    const double sysMs = Milliseconds(after.ru_stime) - Milliseconds(before.ru_stime);
    const long done = rounds * config.threads;
    const bool correct = counter.value == done * config.inside;

    std::printf("%-7s T=%2d wall=%6.0f ms cpu=%6.0f ms (usr %6.0f, sys %5.0f) cpus=%4.1f ns/op=%9.1f vcsw=%6ld ivcsw=%7ld %s\n",
                name, config.threads, wallMs, userMs + sysMs, userMs, sysMs, (userMs + sysMs) / wallMs,
                wallMs * 1e6 / done, after.ru_nvcsw - before.ru_nvcsw,
                after.ru_nivcsw - before.ru_nivcsw, correct ? "ok" : "WRONG");
    return correct ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: spin_bench <tas|ttas|ticket|pthread|mdd|mutex> <T> [Total] [Inside]\n");
        return 2;
    }
    const char* kind = argv[1];
    Config config;
    config.threads = std::atoi(argv[2]);
    if (argc > 3) {
        config.total = std::atol(argv[3]);
    }
    if (argc > 4) {
        config.inside = std::atoi(argv[4]);
    }
    if (config.threads < 1 || config.total < config.threads || config.inside < 1) {
        std::fprintf(stderr, "need T >= 1, Total >= T and Inside >= 1\n");
        return 2;
    }

    if (std::strcmp(kind, "tas") == 0) {
        return Run<TasLock>(kind, config);
    }
    if (std::strcmp(kind, "ttas") == 0) {
        return Run<TtasLock>(kind, config);
    }
    if (std::strcmp(kind, "ticket") == 0) {
        return Run<TicketLock>(kind, config);
    }
    if (std::strcmp(kind, "pthread") == 0) {
        return Run<PthreadSpinLock>(kind, config);
    }
    if (std::strcmp(kind, "mdd") == 0) {
        return Run<SpinLock>(kind, config);
    }
    if (std::strcmp(kind, "mutex") == 0) {
        return Run<std::mutex>(kind, config);
    }
    std::fprintf(stderr, "unknown lock: %s\n", kind);
    return 2;
}
