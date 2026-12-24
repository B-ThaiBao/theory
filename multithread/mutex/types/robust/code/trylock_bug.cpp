// glibc bug 27458: on a robust mutex that is already ENOTRECOVERABLE,
// pthread_mutex_trylock returns ENOTRECOVERABLE but leaves the mutex
// locked by the caller, so other threads now block instead of getting
// ENOTRECOVERABLE. pthread_mutex_lock does not have this problem.
// With the argument "unlock", the caller then unlocks the mutex: the
// mutex is not on the robust list, and the unlock crashes with SIGSEGV.
//
// The lock word is a glibc-internal field of pthread_mutex_t; it is
// printed here only to show the mechanism.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread code/trylock_bug.cpp -o /tmp/trylock_bug
//   /tmp/trylock_bug
//   /tmp/trylock_bug unlock

#include <pthread.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>

constexpr long TimeoutNanoseconds = 200000000;

static pthread_mutex_t mutex;

static unsigned LockWord() {
    return static_cast<unsigned>(__atomic_load_n(&mutex.__data.__lock, __ATOMIC_RELAXED));
}

static const char* Name(int err) {
    if (err == 0)
        return "0";
    return strerrorname_np(err);
}

static void* DieHoldingLock(void*) {
    pthread_mutex_lock(&mutex);
    return nullptr;
}

static void* TimedLock(void*) {
    timespec deadline{};
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_nsec += TimeoutNanoseconds;
    if (deadline.tv_nsec >= 1000000000) {
        deadline.tv_sec += 1;
        deadline.tv_nsec -= 1000000000;
    }
    const int rc = pthread_mutex_timedlock(&mutex, &deadline);
    std::printf("thread: pthread_mutex_timedlock (200 ms) -> %s\n", Name(rc));
    return nullptr;
}

static void RunTimedLockInNewThread() {
    pthread_t thread;
    pthread_create(&thread, nullptr, TimedLock, nullptr);
    pthread_join(thread, nullptr);
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    const std::string mode = argc > 1 ? argv[1] : "";

    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
    pthread_mutex_init(&mutex, &attr);
    pthread_mutexattr_destroy(&attr);

    pthread_t worker;
    pthread_create(&worker, nullptr, DieHoldingLock, nullptr);
    pthread_join(worker, nullptr);

    int rc = pthread_mutex_lock(&mutex);
    std::printf("main:   pthread_mutex_lock -> %s\n", Name(rc));
    rc = pthread_mutex_unlock(&mutex);
    std::printf("main:   pthread_mutex_unlock without consistent -> %s\n", Name(rc));

    std::printf("main:   tid = %d (0x%08x)\n", gettid(), gettid());
    rc = pthread_mutex_lock(&mutex);
    std::printf("main:   pthread_mutex_lock -> %s, lock word = 0x%08x\n", Name(rc), LockWord());
    RunTimedLockInNewThread();

    rc = pthread_mutex_trylock(&mutex);
    std::printf("main:   pthread_mutex_trylock -> %s, lock word = 0x%08x\n", Name(rc), LockWord());
    RunTimedLockInNewThread();

    if (mode == "unlock") {
        std::printf("main:   calling pthread_mutex_unlock\n");
        rc = pthread_mutex_unlock(&mutex);
        std::printf("main:   pthread_mutex_unlock -> %s\n", Name(rc));
    }
}
