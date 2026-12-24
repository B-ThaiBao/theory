// Return codes of every robust-mutex operation in every state, measured
// instead of read from the manual. A relock that would deadlock is shown
// with pthread_mutex_timedlock (100 ms) so the program never hangs.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread code/semantics.cpp -o /tmp/semantics
//   /tmp/semantics

#include <pthread.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>

constexpr long RelockTimeoutNanoseconds = 100000000;

static const char* Name(int err) {
    if (err == 0)
        return "0";
    return strerrorname_np(err);
}

static void Report(const char* what, int rc) {
    std::printf("%-52s -> %s\n", what, Name(rc));
}

static int Init(pthread_mutex_t* mutex, bool robust, int type, int protocol) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    if (robust)
        pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
    pthread_mutexattr_settype(&attr, type);
    pthread_mutexattr_setprotocol(&attr, protocol);
    const int rc = pthread_mutex_init(mutex, &attr);
    pthread_mutexattr_destroy(&attr);
    return rc;
}

static int InitRobust(pthread_mutex_t* mutex, int type) {
    return Init(mutex, true, type, PTHREAD_PRIO_NONE);
}

static timespec Deadline() {
    timespec deadline{};
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_nsec += RelockTimeoutNanoseconds;
    if (deadline.tv_nsec >= 1000000000) {
        deadline.tv_sec += 1;
        deadline.tv_nsec -= 1000000000;
    }
    return deadline;
}

static void* LockAndExit(void* arg) {
    pthread_mutex_lock(static_cast<pthread_mutex_t*>(arg));
    return nullptr;
}

static void* UnlockFromOtherThread(void* arg) {
    return reinterpret_cast<void*>(static_cast<long>(pthread_mutex_unlock(static_cast<pthread_mutex_t*>(arg))));
}

struct CondCase {
    pthread_mutex_t* mutex;
    pthread_cond_t* cond;
    bool ready;
};

static void* SignalAndExit(void* arg) {
    auto* condCase = static_cast<CondCase*>(arg);
    pthread_mutex_lock(condCase->mutex);
    condCase->ready = true;
    pthread_cond_signal(condCase->cond);
    return nullptr;
}

static void* LockThreeTimesAndExit(void* arg) {
    auto* mutex = static_cast<pthread_mutex_t*>(arg);
    for (int i = 0; i < 3; ++i)
        pthread_mutex_lock(mutex);
    return nullptr;
}

static void* TrylockFromOtherThread(void* arg) {
    auto* mutex = static_cast<pthread_mutex_t*>(arg);
    const int rc = pthread_mutex_trylock(mutex);
    if (rc == 0)
        pthread_mutex_unlock(mutex);
    return reinterpret_cast<void*>(static_cast<long>(rc));
}

static void* LockAndDestroy(void* arg) {
    auto* mutex = static_cast<pthread_mutex_t*>(arg);
    pthread_mutex_lock(mutex);
    return reinterpret_cast<void*>(static_cast<long>(pthread_mutex_destroy(mutex)));
}

static void RunInThread(void* (*function)(void*), pthread_mutex_t* mutex, int* result) {
    pthread_t thread;
    pthread_create(&thread, nullptr, function, mutex);
    void* value = nullptr;
    pthread_join(thread, &value);
    if (result != nullptr)
        *result = static_cast<int>(reinterpret_cast<long>(value));
}

int main() {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    int robustness = -1;
    pthread_mutexattr_getrobust(&attr, &robustness);
    std::printf("%-52s -> %d (PTHREAD_MUTEX_STALLED = %d)\n", "default robustness", robustness, PTHREAD_MUTEX_STALLED);
    Report("setrobust(attr, 2)", pthread_mutexattr_setrobust(&attr, 2));
    pthread_mutexattr_destroy(&attr);

    pthread_mutex_t mutex;
    int rc = Init(&mutex, true, PTHREAD_MUTEX_NORMAL, PTHREAD_PRIO_INHERIT);
    Report("init robust + PTHREAD_PRIO_INHERIT", rc);
    if (rc == 0)
        pthread_mutex_destroy(&mutex);
    Report("init robust + PTHREAD_PRIO_PROTECT", Init(&mutex, true, PTHREAD_MUTEX_NORMAL, PTHREAD_PRIO_PROTECT));

    InitRobust(&mutex, PTHREAD_MUTEX_NORMAL);
    Report("robust NORMAL: unlock while unlocked", pthread_mutex_unlock(&mutex));
    pthread_mutex_lock(&mutex);
    RunInThread(UnlockFromOtherThread, &mutex, &rc);
    Report("robust NORMAL: unlock from a non-owner thread", rc);
    Report("robust NORMAL: consistent while consistent", pthread_mutex_consistent(&mutex));
    timespec deadline = Deadline();
    Report("robust NORMAL: relock by owner (timedlock 100 ms)", pthread_mutex_timedlock(&mutex, &deadline));
    pthread_mutex_unlock(&mutex);
    pthread_mutex_destroy(&mutex);

    InitRobust(&mutex, PTHREAD_MUTEX_ERRORCHECK);
    Report("robust ERRORCHECK: unlock while unlocked", pthread_mutex_unlock(&mutex));
    pthread_mutex_lock(&mutex);
    RunInThread(UnlockFromOtherThread, &mutex, &rc);
    Report("robust ERRORCHECK: unlock from a non-owner thread", rc);
    Report("robust ERRORCHECK: relock by owner", pthread_mutex_lock(&mutex));
    pthread_mutex_unlock(&mutex);
    pthread_mutex_destroy(&mutex);

    InitRobust(&mutex, PTHREAD_MUTEX_RECURSIVE);
    Report("robust RECURSIVE: unlock while unlocked", pthread_mutex_unlock(&mutex));
    pthread_mutex_lock(&mutex);
    RunInThread(UnlockFromOtherThread, &mutex, &rc);
    Report("robust RECURSIVE: unlock from a non-owner thread", rc);
    Report("robust RECURSIVE: relock by owner", pthread_mutex_lock(&mutex));
    pthread_mutex_unlock(&mutex);
    pthread_mutex_unlock(&mutex);
    RunInThread(LockThreeTimesAndExit, &mutex, nullptr);
    Report("robust RECURSIVE: owner died 3 levels deep: lock", pthread_mutex_lock(&mutex));
    pthread_mutex_consistent(&mutex);
    pthread_mutex_unlock(&mutex);
    RunInThread(TrylockFromOtherThread, &mutex, &rc);
    Report("robust RECURSIVE: unlock once, other thread trylock", rc);
    pthread_mutex_destroy(&mutex);

    InitRobust(&mutex, PTHREAD_MUTEX_NORMAL);
    RunInThread(LockAndExit, &mutex, nullptr);
    Report("owner died: trylock", pthread_mutex_trylock(&mutex));
    pthread_mutex_consistent(&mutex);
    pthread_mutex_unlock(&mutex);
    RunInThread(LockAndExit, &mutex, nullptr);
    deadline = Deadline();
    Report("owner died: timedlock", pthread_mutex_timedlock(&mutex, &deadline));
    pthread_mutex_consistent(&mutex);
    pthread_mutex_unlock(&mutex);
    RunInThread(LockAndExit, &mutex, nullptr);
    RunInThread(LockAndExit, &mutex, nullptr);
    Report("owner died, next owner died before consistent: lock", pthread_mutex_lock(&mutex));
    pthread_mutex_consistent(&mutex);
    pthread_mutex_unlock(&mutex);

    pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
    CondCase condCase{&mutex, &cond, false};
    pthread_mutex_lock(&mutex);
    pthread_t signaler;
    pthread_create(&signaler, nullptr, SignalAndExit, &condCase);
    rc = 0;
    while (!condCase.ready && rc == 0)
        rc = pthread_cond_wait(&cond, &mutex);
    Report("cond_wait, signaler exited holding the mutex", rc);
    pthread_join(signaler, nullptr);
    if (rc == EOWNERDEAD)
        pthread_mutex_consistent(&mutex);
    pthread_mutex_unlock(&mutex);
    pthread_cond_destroy(&cond);
    pthread_mutex_destroy(&mutex);

    Init(&mutex, false, PTHREAD_MUTEX_NORMAL, PTHREAD_PRIO_NONE);
    pthread_mutex_lock(&mutex);
    Report("non-robust: consistent", pthread_mutex_consistent(&mutex));
    Report("non-robust: destroy while locked", pthread_mutex_destroy(&mutex));
    pthread_mutex_unlock(&mutex);
    pthread_mutex_destroy(&mutex);

    // Never reused afterwards: it stays on the robust list of a dead thread.
    static pthread_mutex_t doomed;
    InitRobust(&doomed, PTHREAD_MUTEX_NORMAL);
    RunInThread(LockAndDestroy, &doomed, &rc);
    Report("robust: destroy while locked", rc);
}
