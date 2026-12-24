// Return codes of a NORMAL and an ERRORCHECK mutex for each misuse case.
// Relocking a NORMAL mutex hangs forever, so that case lives in relock.cpp.
//
// Build and run:
//   g++ -std=c++17 -O2 -pthread code/semantics.cpp -o /tmp/semantics && /tmp/semantics

#include <pthread.h>

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>

constexpr long TimeoutMs = 200;

struct Shared {
    pthread_mutex_t* mutex;
    int unlockResult;
    int trylockResult;
};

static const char* Name(int code) {
    switch (code) {
    case 0:
        return "0";
    case EDEADLK:
        return "EDEADLK";
    case EPERM:
        return "EPERM";
    case EBUSY:
        return "EBUSY";
    case ETIMEDOUT:
        return "ETIMEDOUT";
    default:
        return "other";
    }
}

static void Report(const char* type, const char* step, int code) {
    std::printf("%-10s %-33s %-9s %s\n", type, step, Name(code), std::strerror(code));
}

static void Init(pthread_mutex_t* mutex, int type) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, type);
    pthread_mutex_init(mutex, &attr);
    pthread_mutexattr_destroy(&attr);
}

static timespec Deadline() {
    timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_nsec += TimeoutMs * 1000000;
    if (deadline.tv_nsec >= 1000000000) {
        deadline.tv_sec += 1;
        deadline.tv_nsec -= 1000000000;
    }
    return deadline;
}

static long ElapsedMs(std::chrono::steady_clock::time_point start) {
    const auto elapsed = std::chrono::steady_clock::now() - start;
    return static_cast<long>(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
}

static void* UnlockFromOtherThread(void* arg) {
    Shared* shared = static_cast<Shared*>(arg);
    shared->unlockResult = pthread_mutex_unlock(shared->mutex);
    shared->trylockResult = pthread_mutex_trylock(shared->mutex);
    if (shared->trylockResult == 0) {
        pthread_mutex_unlock(shared->mutex);
    }
    return nullptr;
}

static void* LockAndExit(void* arg) {
    pthread_mutex_lock(static_cast<pthread_mutex_t*>(arg));
    return nullptr;
}

static void Run(const char* type, int kind) {
    pthread_mutex_t mutex;
    char step[64];

    Init(&mutex, kind);
    pthread_mutex_lock(&mutex);
    Report(type, "owner trylock", pthread_mutex_trylock(&mutex));
    timespec deadline = Deadline();
    auto start = std::chrono::steady_clock::now();
    int code = pthread_mutex_timedlock(&mutex, &deadline);
    std::snprintf(step, sizeof step, "owner timedlock (%ld ms)", ElapsedMs(start));
    Report(type, step, code);
    pthread_mutex_unlock(&mutex);
    pthread_mutex_destroy(&mutex);

    Init(&mutex, kind);
    pthread_mutex_lock(&mutex);
    Shared shared{&mutex, -1, -1};
    pthread_t thread;
    pthread_create(&thread, nullptr, UnlockFromOtherThread, &shared);
    pthread_join(thread, nullptr);
    Report(type, "other thread unlock", shared.unlockResult);
    Report(type, "  then other thread trylock", shared.trylockResult);
    pthread_mutex_unlock(&mutex);
    pthread_mutex_destroy(&mutex);

    Init(&mutex, kind);
    Report(type, "unlock while unlocked", pthread_mutex_unlock(&mutex));
    Report(type, "  then destroy", pthread_mutex_destroy(&mutex));

    Init(&mutex, kind);
    pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
    deadline = Deadline();
    start = std::chrono::steady_clock::now();
    code = pthread_cond_timedwait(&cond, &mutex, &deadline);
    std::snprintf(step, sizeof step, "cond_timedwait, no lock (%ld ms)", ElapsedMs(start));
    Report(type, step, code);
    if (code == ETIMEDOUT) {
        pthread_mutex_unlock(&mutex);
    }
    pthread_cond_destroy(&cond);
    pthread_mutex_destroy(&mutex);

    Init(&mutex, kind);
    pthread_create(&thread, nullptr, LockAndExit, &mutex);
    pthread_join(thread, nullptr);
    deadline = Deadline();
    start = std::chrono::steady_clock::now();
    code = pthread_mutex_timedlock(&mutex, &deadline);
    std::snprintf(step, sizeof step, "owner exited, timedlock (%ld ms)", ElapsedMs(start));
    Report(type, step, code);
}

int main() {
    Run("NORMAL", PTHREAD_MUTEX_NORMAL);
    Run("ERRORCHECK", PTHREAD_MUTEX_ERRORCHECK);
}
