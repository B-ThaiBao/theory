// What PTHREAD_PRIO_PROTECT does for a thread that is not realtime: check the
// attribute calls, then lock the same priority-protect mutex three times and
// print each return code with the policy and prio the kernel reports for the
// thread (read from /proc, so the program itself makes no sched_* syscall).
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread code/protect_lock.cpp -o /tmp/protect_lock
//   /tmp/protect_lock
//   strace -qq -e trace=sched_getparam,sched_getscheduler,sched_setscheduler /tmp/protect_lock

#include <pthread.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

constexpr int Ceiling = 10;

static long SchedField(const char* name) {
    std::ifstream file("/proc/thread-self/sched");
    std::string line;
    while (std::getline(file, line)) {
        if (line.compare(0, std::strlen(name), name) == 0 && line[std::strlen(name)] == ' ') {
            return std::stol(line.substr(line.find(':') + 1));
        }
    }
    return -1;
}

static void Report(const char* call, int rc) {
    std::printf("%-26s = %d (%s)\n", call, rc, std::strerror(rc));
}

int main() {
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    Report("setprotocol(3)", pthread_mutexattr_setprotocol(&attr, 3));
    Report("setprotocol(PROTECT)", pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_PROTECT));

    pthread_mutex_t defaultCeiling;
    pthread_mutex_init(&defaultCeiling, &attr);
    int ceiling = 0;
    pthread_mutex_getprioceiling(&defaultCeiling, &ceiling);
    std::printf("%-26s = %d\n", "ceiling when not set", ceiling);
    pthread_mutex_destroy(&defaultCeiling);

    Report("setprioceiling(0)", pthread_mutexattr_setprioceiling(&attr, 0));
    Report("setprioceiling(10)", pthread_mutexattr_setprioceiling(&attr, Ceiling));

    pthread_mutex_t robustMutex;
    pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
    Report("init(robust + PROTECT)", pthread_mutex_init(&robustMutex, &attr));
    pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_STALLED);

    pthread_mutex_t mutex;
    Report("init(PROTECT)", pthread_mutex_init(&mutex, &attr));
    pthread_mutexattr_destroy(&attr);

    std::printf("before: policy %ld, prio %ld\n", SchedField("policy"), SchedField("prio"));
    for (int attempt = 1; attempt <= 3; ++attempt) {
        const int rc = pthread_mutex_lock(&mutex);
        std::printf("lock #%d = %d (%s), policy %ld, prio %ld\n", attempt, rc, std::strerror(rc),
                    SchedField("policy"), SchedField("prio"));
        if (rc == 0) {
            pthread_mutex_unlock(&mutex);
        }
    }
    pthread_mutex_destroy(&mutex);
}
