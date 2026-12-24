// Contended-lock benchmark. Each thread locks one shared mutex, increments a
// counter, unlocks, then does some private work outside the lock. Compares
// PTHREAD_MUTEX_NORMAL with PTHREAD_MUTEX_ADAPTIVE_NP and reports wall time,
// the user and system CPU time of the worker threads and their context
// switches. The worker numbers come from getrusage(RUSAGE_THREAD) before and
// after the loop, so the measurement adds no syscall inside the loop.
//
// Build and run:
//   g++ -std=c++17 -O2 -pthread code/adaptive_bench.cpp -o /tmp/adaptive_bench
//   /tmp/adaptive_bench <normal|adaptive> <threads> <iterations> <outside-work>
//   /tmp/adaptive_bench adaptive 16 100000 1000

#include <pthread.h>
#include <sys/resource.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

namespace {

pthread_mutex_t mutex;
pthread_barrier_t startLine;
long counter = 0;

struct Usage {
    double userMs = 0;
    double sysMs = 0;
    long voluntary = 0;
    long involuntary = 0;
};

double Ms(const timeval& t) {
    return t.tv_sec * 1e3 + t.tv_usec / 1e3;
}

void Worker(long iterations, int outsideWork, Usage& usage) {
    pthread_barrier_wait(&startLine);
    rusage begin{};
    getrusage(RUSAGE_THREAD, &begin);

    unsigned local = 1;
    for (long i = 0; i < iterations; ++i) {
        pthread_mutex_lock(&mutex);
        ++counter;
        pthread_mutex_unlock(&mutex);
        for (int k = 0; k < outsideWork; ++k) {
            local = local * 1664525u + 1013904223u;
            asm volatile("" : "+r"(local));  // keep the private work
        }
    }

    rusage end{};
    getrusage(RUSAGE_THREAD, &end);
    usage.userMs = Ms(end.ru_utime) - Ms(begin.ru_utime);
    usage.sysMs = Ms(end.ru_stime) - Ms(begin.ru_stime);
    usage.voluntary = end.ru_nvcsw - begin.ru_nvcsw;
    usage.involuntary = end.ru_nivcsw - begin.ru_nivcsw;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: %s <normal|adaptive> <threads> <iterations> <outside-work>\n", argv[0]);
        return 2;
    }
    int type = PTHREAD_MUTEX_NORMAL;
    if (std::strcmp(argv[1], "adaptive") == 0)
        type = PTHREAD_MUTEX_ADAPTIVE_NP;
    const int threads = std::atoi(argv[2]);
    const long iterations = std::atol(argv[3]);
    const int outsideWork = std::atoi(argv[4]);

    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, type);
    pthread_mutex_init(&mutex, &attr);
    pthread_mutexattr_destroy(&attr);
    pthread_barrier_init(&startLine, nullptr, threads + 1);

    std::vector<Usage> usage(threads);
    std::vector<std::thread> workers;
    for (int t = 0; t < threads; ++t)
        workers.emplace_back(Worker, iterations, outsideWork, std::ref(usage[t]));

    pthread_barrier_wait(&startLine);
    const auto start = std::chrono::steady_clock::now();
    for (std::thread& worker : workers)
        worker.join();
    const auto stop = std::chrono::steady_clock::now();

    Usage total;
    for (const Usage& u : usage) {
        total.userMs += u.userMs;
        total.sysMs += u.sysMs;
        total.voluntary += u.voluntary;
        total.involuntary += u.involuntary;
    }
    const double wallMs = std::chrono::duration<double, std::milli>(stop - start).count();
    std::printf("%-8s threads=%d wall=%.0f ms user=%.0f ms sys=%.0f ms voluntary=%ld involuntary=%ld counter=%ld\n",
            argv[1], threads, wallMs, total.userMs, total.sysMs, total.voluntary, total.involuntary, counter);

    pthread_barrier_destroy(&startLine);
    pthread_mutex_destroy(&mutex);
}
