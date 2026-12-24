// Uncontended lock+unlock cost of a NORMAL and an ERRORCHECK mutex: first
// while the process is still single-threaded, then after one thread has been
// created and joined. Prints the best of Rounds runs for each case.
//
// Build and run:
//   g++ -std=c++17 -O2 -pthread code/bench.cpp -o /tmp/bench && taskset -c 2 /tmp/bench

#include <pthread.h>

#include <algorithm>
#include <chrono>
#include <cstdio>

constexpr long Iterations = 10000000;
constexpr int Rounds = 5;

static double NsPerPair(pthread_mutex_t* mutex) {
    const auto start = std::chrono::steady_clock::now();
    for (long i = 0; i < Iterations; ++i) {
        pthread_mutex_lock(mutex);
        pthread_mutex_unlock(mutex);
    }
    const auto stop = std::chrono::steady_clock::now();
    return std::chrono::duration<double, std::nano>(stop - start).count() / Iterations;
}

static void Measure(const char* mode, pthread_mutex_t* normal, pthread_mutex_t* checked) {
    double bestNormal = 1e9;
    double bestChecked = 1e9;
    for (int round = 0; round < Rounds; ++round) {
        bestNormal = std::min(bestNormal, NsPerPair(normal));
        bestChecked = std::min(bestChecked, NsPerPair(checked));
    }
    std::printf("%-16s NORMAL %5.2f ns   ERRORCHECK %5.2f ns\n", mode, bestNormal, bestChecked);
}

static void* Idle(void*) {
    return nullptr;
}

int main() {
    pthread_mutex_t normal = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_t checked = PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP;

    Measure("single-threaded", &normal, &checked);

    pthread_t thread;
    pthread_create(&thread, nullptr, Idle, nullptr);
    pthread_join(thread, nullptr);

    Measure("multi-threaded", &normal, &checked);
}
