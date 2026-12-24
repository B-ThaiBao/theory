// Priority inversion with three threads pinned to one CPU. L (low) locks the
// mutex and burns CPU inside it, H (high) then blocks on the mutex, M (medium)
// spins without touching the mutex. Prints how long H waited, and the kernel
// prio and CFS weight of L read from /proc while H was blocked.
//
//   fifo: L, M, H are SCHED_FIFO 10, 20, 30. Needs CAP_SYS_NICE or RLIMIT_RTPRIO >= 30.
//   nice: L, M, H are SCHED_OTHER with nice 19, 0, 0. Runs as any user.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread code/inversion.cpp -o /tmp/inversion
//   /tmp/inversion nice
//   /tmp/inversion fifo

#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

constexpr int MainCpu = 0;
constexpr int WorkCpu = 1;
constexpr int CriticalCpuMs = 10;
constexpr int MediumMaxMs = 3000;
constexpr int LowFifo = 10;
constexpr int MediumFifo = 20;
constexpr int HighFifo = 30;
constexpr int LowNice = 19;

using Clock = std::chrono::steady_clock;

static bool fifoMode = false;
static pthread_mutex_t mutex;
static std::atomic<int> lowTid{0};
static std::atomic<bool> lowHasLock{false};
static std::atomic<bool> highDone{false};
static double highWaitMs = 0;

static double ThreadCpuMs() {
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void* Low(void*) {
    lowTid = gettid();
    if (!fifoMode) {
        setpriority(PRIO_PROCESS, gettid(), LowNice);
    }
    pthread_mutex_lock(&mutex);
    lowHasLock = true;
    const double start = ThreadCpuMs();
    while (ThreadCpuMs() - start < CriticalCpuMs) {
    }
    pthread_mutex_unlock(&mutex);
    return nullptr;
}

static void* Medium(void*) {
    const auto start = Clock::now();
    while (!highDone && Clock::now() - start < std::chrono::milliseconds(MediumMaxMs)) {
    }
    return nullptr;
}

static void* High(void*) {
    const auto start = Clock::now();
    pthread_mutex_lock(&mutex);
    highWaitMs = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    pthread_mutex_unlock(&mutex);
    highDone = true;
    return nullptr;
}

static int Start(pthread_t* thread, void* (*body)(void*), int fifoPriority) {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    cpu_set_t cpus;
    CPU_ZERO(&cpus);
    CPU_SET(WorkCpu, &cpus);
    pthread_attr_setaffinity_np(&attr, sizeof(cpus), &cpus);
    if (fifoMode) {
        sched_param param{};
        param.sched_priority = fifoPriority;
        pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
        pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
        pthread_attr_setschedparam(&attr, &param);
    }
    const int rc = pthread_create(thread, &attr, body, nullptr);
    pthread_attr_destroy(&attr);
    return rc;
}

static bool HighIsBlocked(int protocol) {
    const unsigned int word = static_cast<unsigned int>(__atomic_load_n(&mutex.__data.__lock, __ATOMIC_RELAXED));
    if (protocol == PTHREAD_PRIO_INHERIT) {
        return (word & 0x80000000u) != 0;
    }
    return word == 2;
}

static long SchedField(int tid, const char* name) {
    std::ifstream file("/proc/self/task/" + std::to_string(tid) + "/sched");
    std::string line;
    while (std::getline(file, line)) {
        if (line.compare(0, std::strlen(name), name) == 0 && line[std::strlen(name)] == ' ') {
            return std::stol(line.substr(line.find(':') + 1));
        }
    }
    return -1;
}

static bool RunScenario(int protocol, bool withMedium) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setprotocol(&attr, protocol);
    pthread_mutex_init(&mutex, &attr);
    pthread_mutexattr_destroy(&attr);
    lowHasLock = false;
    highDone = false;

    pthread_t low;
    pthread_t medium;
    pthread_t high;
    int rc = Start(&low, Low, LowFifo);
    if (rc != 0) {
        std::printf("pthread_create for L failed: %s\n", std::strerror(rc));
        return false;
    }
    while (!lowHasLock) {
        usleep(100);
    }
    rc = Start(&high, High, HighFifo);
    if (rc != 0) {
        std::printf("pthread_create for H failed: %s\n", std::strerror(rc));
        return false;
    }
    while (!HighIsBlocked(protocol) && !highDone) {
        usleep(100);
    }
    const long lowPrio = SchedField(lowTid, "prio");
    const long lowWeight = SchedField(lowTid, "se.load.weight");
    if (withMedium) {
        rc = Start(&medium, Medium, MediumFifo);
        if (rc != 0) {
            std::printf("pthread_create for M failed: %s\n", std::strerror(rc));
            return false;
        }
    }
    pthread_join(high, nullptr);
    pthread_join(low, nullptr);
    if (withMedium) {
        pthread_join(medium, nullptr);
    }
    pthread_mutex_destroy(&mutex);

    const char* protocolName = "none   ";
    if (protocol == PTHREAD_PRIO_INHERIT) {
        protocolName = "inherit";
    }
    const char* mediumName = "no M  ";
    if (withMedium) {
        mediumName = "with M";
    }
    std::printf("%s, %s: L prio %ld, weight %6ld while H waits; H waited %7.1f ms\n",
                protocolName, mediumName, lowPrio, lowWeight, highWaitMs);
    return true;
}

int main(int argc, char** argv) {
    if (argc < 2 || (std::strcmp(argv[1], "fifo") != 0 && std::strcmp(argv[1], "nice") != 0)) {
        std::fprintf(stderr, "usage: %s fifo|nice\n", argv[0]);
        return 2;
    }
    fifoMode = std::strcmp(argv[1], "fifo") == 0;

    cpu_set_t cpus;
    CPU_ZERO(&cpus);
    CPU_SET(MainCpu, &cpus);
    sched_setaffinity(0, sizeof(cpus), &cpus);

    if (fifoMode) {
        std::printf("fifo: L, M, H = SCHED_FIFO %d, %d, %d on CPU %d\n", LowFifo, MediumFifo, HighFifo, WorkCpu);
    } else {
        std::printf("nice: L, M, H = SCHED_OTHER nice %d, 0, 0 on CPU %d\n", LowNice, WorkCpu);
    }
    std::printf("L burns %d ms CPU inside the lock, M spins until H is done (max %d ms)\n", CriticalCpuMs, MediumMaxMs);

    if (!RunScenario(PTHREAD_PRIO_NONE, false)) {
        return 1;
    }
    RunScenario(PTHREAD_PRIO_NONE, true);
    RunScenario(PTHREAD_PRIO_INHERIT, true);
}
