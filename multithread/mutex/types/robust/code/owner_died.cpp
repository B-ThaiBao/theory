// A worker thread exits while it still holds a mutex and main is blocked
// waiting for that mutex. Three modes:
//   recover - robust mutex: main gets EOWNERDEAD, repairs the data, calls
//             pthread_mutex_consistent, and the mutex works again
//   giveup  - robust mutex: main unlocks without pthread_mutex_consistent,
//             so every later lock fails with ENOTRECOVERABLE
//   stalled - default (non-robust) mutex: main blocks forever
//
// The lock word and owner field are glibc-internal fields of
// pthread_mutex_t; they are printed here only to show the mechanism.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread code/owner_died.cpp -o /tmp/owner_died
//   /tmp/owner_died recover
//   /tmp/owner_died giveup
//   timeout 2 /tmp/owner_died stalled

#include <pthread.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

constexpr unsigned FutexWaiters = 0x80000000u;
constexpr unsigned NormalLockedWithWaiters = 2;
constexpr int MaxPollMilliseconds = 2000;

static pthread_mutex_t mutex;
static bool robust = true;
static std::atomic<bool> workerHoldsLock{false};

static unsigned LockWord() {
    return static_cast<unsigned>(__atomic_load_n(&mutex.__data.__lock, __ATOMIC_RELAXED));
}

static int OwnerField() {
    return __atomic_load_n(&mutex.__data.__owner, __ATOMIC_RELAXED);
}

static const char* Name(int err) {
    if (err == 0)
        return "0";
    return strerrorname_np(err);
}

static bool MainIsWaiting() {
    if (robust)
        return (LockWord() & FutexWaiters) != 0;
    return LockWord() == NormalLockedWithWaiters;
}

static void* Worker(void*) {
    pthread_mutex_lock(&mutex);
    std::printf("worker: tid = %d (0x%08x), locked, lock word = 0x%08x, owner field = %d\n",
            gettid(), gettid(), LockWord(), OwnerField());
    workerHoldsLock = true;
    for (int i = 0; i < MaxPollMilliseconds && !MainIsWaiting(); ++i)
        usleep(1000);
    std::printf("worker: main is waiting, lock word = 0x%08x, exiting without unlock\n", LockWord());
    return nullptr;
}

static void* LockFromNewThread(void*) {
    const int rc = pthread_mutex_lock(&mutex);
    std::printf("thread: tid = %d, pthread_mutex_lock -> %s\n", gettid(), Name(rc));
    if (rc == 0)
        pthread_mutex_unlock(&mutex);
    return nullptr;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    const std::string mode = argc > 1 ? argv[1] : "recover";
    robust = mode != "stalled";

    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    if (robust)
        pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
    pthread_mutex_init(&mutex, &attr);
    pthread_mutexattr_destroy(&attr);

    pthread_t worker;
    pthread_create(&worker, nullptr, Worker, nullptr);
    while (!workerHoldsLock)
        usleep(1000);

    std::printf("main:   tid = %d, calling pthread_mutex_lock\n", gettid());
    int rc = pthread_mutex_lock(&mutex);
    std::printf("main:   pthread_mutex_lock -> %s, lock word = 0x%08x, owner field = %d\n",
            Name(rc), LockWord(), OwnerField());
    pthread_join(worker, nullptr);

    if (rc == EOWNERDEAD) {
        if (mode == "recover") {
            // Repair the data the mutex protects here, then:
            rc = pthread_mutex_consistent(&mutex);
            std::printf("main:   pthread_mutex_consistent -> %s, owner field = %d\n", Name(rc), OwnerField());
        }
        rc = pthread_mutex_unlock(&mutex);
        std::printf("main:   pthread_mutex_unlock -> %s, owner field = %d\n", Name(rc), OwnerField());
    }

    rc = pthread_mutex_lock(&mutex);
    std::printf("main:   pthread_mutex_lock again -> %s\n", Name(rc));
    if (rc == 0)
        pthread_mutex_unlock(&mutex);

    pthread_t other;
    pthread_create(&other, nullptr, LockFromNewThread, nullptr);
    pthread_join(other, nullptr);

    if (mode == "giveup") {
        rc = pthread_mutex_destroy(&mutex);
        std::printf("main:   pthread_mutex_destroy -> %s\n", Name(rc));
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
        pthread_mutex_init(&mutex, &attr);
        pthread_mutexattr_destroy(&attr);
        rc = pthread_mutex_lock(&mutex);
        std::printf("main:   after init again, pthread_mutex_lock -> %s\n", Name(rc));
        if (rc == 0)
            pthread_mutex_unlock(&mutex);
    }

    pthread_mutex_destroy(&mutex);
}
