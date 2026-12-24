// Cost of PTHREAD_PRIO_INHERIT compared with the default protocol:
// one thread locking and unlocking with no contention, then several threads
// incrementing one counter under the mutex. Prints wall time and the number
// of voluntary context switches (times a thread went to sleep).
//
// "threaded" first starts and joins one thread. Until a process creates its
// first thread, glibc 2.35 locks and unlocks a default mutex with plain stores
// (no atomic instruction), so the uncontended "none" number is lower than in
// any program that really shares a mutex.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread code/pi_cost.cpp -o /tmp/pi_cost
//   /tmp/pi_cost
//   /tmp/pi_cost threaded

#include <pthread.h>
#include <sys/resource.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

constexpr long UncontendedPairs = 20000000;
constexpr int Threads = 4;
constexpr long PairsPerThread = 250000;

using Clock = std::chrono::steady_clock;

static pthread_mutex_t mutex;
static long counter = 0;

static void Init(int protocol) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setprotocol(&attr, protocol);
    pthread_mutex_init(&mutex, &attr);
    pthread_mutexattr_destroy(&attr);
}

static long VoluntarySwitches() {
    rusage usage{};
    getrusage(RUSAGE_SELF, &usage);
    return usage.ru_nvcsw;
}

static void* Worker(void*) {
    for (long i = 0; i < PairsPerThread; ++i) {
        pthread_mutex_lock(&mutex);
        ++counter;
        pthread_mutex_unlock(&mutex);
    }
    return nullptr;
}

static void Run(int protocol, const char* name) {
    Init(protocol);
    auto start = Clock::now();
    for (long i = 0; i < UncontendedPairs; ++i) {
        pthread_mutex_lock(&mutex);
        pthread_mutex_unlock(&mutex);
    }
    const double uncontendedNs =
        std::chrono::duration<double, std::nano>(Clock::now() - start).count() / UncontendedPairs;

    counter = 0;
    const long switchesBefore = VoluntarySwitches();
    start = Clock::now();
    std::vector<pthread_t> workers(Threads);
    for (pthread_t& worker : workers) {
        pthread_create(&worker, nullptr, Worker, nullptr);
    }
    for (pthread_t worker : workers) {
        pthread_join(worker, nullptr);
    }
    const double contendedMs = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    const long switches = VoluntarySwitches() - switchesBefore;
    pthread_mutex_destroy(&mutex);

    std::printf("%-7s: uncontended %5.1f ns/pair | %d threads: %7.1f ms, %7ld voluntary switches, counter %ld\n",
                name, uncontendedNs, Threads, contendedMs, switches, counter);
}

static void* Idle(void*) {
    return nullptr;
}

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "threaded") == 0) {
        pthread_t idle;
        pthread_create(&idle, nullptr, Idle, nullptr);
        pthread_join(idle, nullptr);
    }
    Run(PTHREAD_PRIO_NONE, "none");
    Run(PTHREAD_PRIO_INHERIT, "inherit");
}
