// Error semantics of PTHREAD_MUTEX_ADAPTIVE_NP next to NORMAL and ERRORCHECK.
// Every check uses a fresh mutex. The last rows read glibc's private __spins
// field after one contended lock (or timedlock) to show which calls and which
// mutex kinds really spin.
// With the arguments "selflock <normal|adaptive|errorcheck>" the program locks
// one mutex twice from the same thread; normal and adaptive hang forever, so
// run that mode under timeout.
//
// Build and run:
//   g++ -std=c++17 -O2 -pthread code/adaptive_semantics.cpp -o /tmp/adaptive_semantics
//   /tmp/adaptive_semantics
//   timeout 2 /tmp/adaptive_semantics selflock adaptive; echo "exit status: $?"

#include <pthread.h>
#include <time.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

namespace {

struct Kind {
    const char* name;
    int type;
    bool robust;
    int protocol;
    bool processShared;
};

constexpr Kind Normal{"normal", PTHREAD_MUTEX_NORMAL, false, PTHREAD_PRIO_NONE, false};
constexpr Kind Adaptive{"adaptive", PTHREAD_MUTEX_ADAPTIVE_NP, false, PTHREAD_PRIO_NONE, false};
constexpr Kind ErrorCheck{"errorcheck", PTHREAD_MUTEX_ERRORCHECK, false, PTHREAD_PRIO_NONE, false};
constexpr Kind RobustAdaptive{"robust+adaptive", PTHREAD_MUTEX_ADAPTIVE_NP, true, PTHREAD_PRIO_NONE, false};
constexpr Kind InheritAdaptive{"inherit+adaptive", PTHREAD_MUTEX_ADAPTIVE_NP, false, PTHREAD_PRIO_INHERIT, false};
constexpr Kind SharedAdaptive{"pshared+adaptive", PTHREAD_MUTEX_ADAPTIVE_NP, false, PTHREAD_PRIO_NONE, true};

std::string Name(int rc) {
    if (rc == 0)
        return "0";
    return strerrorname_np(rc);
}

// Setup failures go to stderr, so a clean run prints nothing extra.
void Check(int rc, const char* call, const Kind& kind) {
    if (rc != 0)
        std::fprintf(stderr, "%s: %s returned %s\n", kind.name, call, Name(rc).c_str());
}

void Init(pthread_mutex_t& mutex, const Kind& kind) {
    pthread_mutexattr_t attr;
    Check(pthread_mutexattr_init(&attr), "pthread_mutexattr_init", kind);
    Check(pthread_mutexattr_settype(&attr, kind.type), "pthread_mutexattr_settype", kind);
    if (kind.robust)
        Check(pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST), "pthread_mutexattr_setrobust", kind);
    if (kind.processShared)
        Check(pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED), "pthread_mutexattr_setpshared", kind);
    Check(pthread_mutexattr_setprotocol(&attr, kind.protocol), "pthread_mutexattr_setprotocol", kind);
    Check(pthread_mutex_init(&mutex, &attr), "pthread_mutex_init", kind);
    pthread_mutexattr_destroy(&attr);
}

timespec InMs(int ms) {
    timespec deadline{};
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_nsec += ms * 1000000L;
    deadline.tv_sec += deadline.tv_nsec / 1000000000L;
    deadline.tv_nsec %= 1000000000L;
    return deadline;
}

int GetType(const Kind& kind) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, kind.type);
    int type = -1;
    pthread_mutexattr_gettype(&attr, &type);
    pthread_mutexattr_destroy(&attr);
    return type;
}

int KindField(const Kind& kind) {
    pthread_mutex_t mutex;
    Init(mutex, kind);
    const int value = mutex.__data.__kind;
    pthread_mutex_destroy(&mutex);
    return value;
}

int TrylockWhileHeld(const Kind& kind) {
    pthread_mutex_t mutex;
    Init(mutex, kind);
    pthread_mutex_lock(&mutex);
    int rc = -1;
    std::thread other([&] { rc = pthread_mutex_trylock(&mutex); });
    other.join();
    pthread_mutex_unlock(&mutex);
    pthread_mutex_destroy(&mutex);
    return rc;
}

int OwnerRelocks(const Kind& kind) {
    pthread_mutex_t mutex;
    Init(mutex, kind);
    pthread_mutex_lock(&mutex);
    const timespec deadline = InMs(100);
    const int rc = pthread_mutex_timedlock(&mutex, &deadline);
    pthread_mutex_unlock(&mutex);
    pthread_mutex_destroy(&mutex);
    return rc;
}

int UnlockByOtherThread(const Kind& kind) {
    pthread_mutex_t mutex;
    Init(mutex, kind);
    pthread_mutex_lock(&mutex);
    int rc = -1;
    std::thread other([&] { rc = pthread_mutex_unlock(&mutex); });
    other.join();
    return rc;
}

int UnlockWhenUnlocked(const Kind& kind) {
    pthread_mutex_t mutex;
    Init(mutex, kind);
    pthread_mutex_lock(&mutex);
    pthread_mutex_unlock(&mutex);
    return pthread_mutex_unlock(&mutex);
}

int DestroyWhileLocked(const Kind& kind) {
    pthread_mutex_t mutex;
    Init(mutex, kind);
    pthread_mutex_lock(&mutex);
    return pthread_mutex_destroy(&mutex);
}

// The main thread holds the mutex for 20 ms while a waiter blocks on it, so
// the waiter exhausts its spin budget once and then sleeps.
int SpinsAfterContention(const Kind& kind, bool timed) {
    pthread_mutex_t mutex;
    Init(mutex, kind);
    pthread_mutex_lock(&mutex);
    std::thread waiter([&] {
        if (timed) {
            const timespec deadline = InMs(1000);
            pthread_mutex_timedlock(&mutex, &deadline);
        } else {
            pthread_mutex_lock(&mutex);
        }
        pthread_mutex_unlock(&mutex);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    pthread_mutex_unlock(&mutex);
    waiter.join();
    const int spins = mutex.__data.__spins;
    pthread_mutex_destroy(&mutex);
    return spins;
}

void Row(const char* check, std::string (*run)(const Kind&)) {
    std::printf("%-27s %-10s %-10s %s\n", check, run(Normal).c_str(), run(Adaptive).c_str(),
            run(ErrorCheck).c_str());
}

void SelfLock(const Kind& kind) {
    pthread_mutex_t mutex;
    Init(mutex, kind);
    std::printf("%s: first lock = %s, locking again from the same thread\n", kind.name,
            Name(pthread_mutex_lock(&mutex)).c_str());
    std::fflush(stdout);
    std::printf("%s: second lock = %s\n", kind.name, Name(pthread_mutex_lock(&mutex)).c_str());
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "selflock") == 0) {
        const Kind* kind = &Adaptive;
        if (argc > 2 && std::strcmp(argv[2], "normal") == 0)
            kind = &Normal;
        if (argc > 2 && std::strcmp(argv[2], "errorcheck") == 0)
            kind = &ErrorCheck;
        SelfLock(*kind);
        return 0;
    }
    std::printf("%-27s %-10s %-10s %s\n", "check", "normal", "adaptive", "errorcheck");
    Row("gettype", [](const Kind& k) { return std::to_string(GetType(k)); });
    Row("__kind after init", [](const Kind& k) { return std::to_string(KindField(k)); });
    Row("trylock while held", [](const Kind& k) { return Name(TrylockWhileHeld(k)); });
    Row("owner relocks (timedlock)", [](const Kind& k) { return Name(OwnerRelocks(k)); });
    Row("unlock by other thread", [](const Kind& k) { return Name(UnlockByOtherThread(k)); });
    Row("unlock when unlocked", [](const Kind& k) { return Name(UnlockWhenUnlocked(k)); });
    Row("destroy while locked", [](const Kind& k) { return Name(DestroyWhileLocked(k)); });
    Row("__spins after lock", [](const Kind& k) { return std::to_string(SpinsAfterContention(k, false)); });
    Row("__spins after timedlock", [](const Kind& k) { return std::to_string(SpinsAfterContention(k, true)); });

    for (const Kind* kind : {&RobustAdaptive, &InheritAdaptive, &SharedAdaptive})
        std::printf("%-17s __kind = %3d, __spins after lock = %d\n", kind->name, KindField(*kind),
                SpinsAfterContention(*kind, false));
}
