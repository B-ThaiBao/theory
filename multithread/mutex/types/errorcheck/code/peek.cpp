// Print the glibc fields inside pthread_mutex_t: __kind holds the type,
// __owner holds the TID of the thread that locked the mutex.
// The __data fields are glibc internals, read here for teaching only.
//
// Build and run:
//   g++ -std=c++17 -O2 -pthread code/peek.cpp -o /tmp/peek && /tmp/peek

#include <pthread.h>
#include <unistd.h>

#include <cstdio>

static void Show(const char* label, const pthread_mutex_t& mutex) {
    std::printf("%-30s __kind=%-3d __lock=%d __owner=%-7d __nusers=%u\n", label,
            mutex.__data.__kind, mutex.__data.__lock, mutex.__data.__owner,
            mutex.__data.__nusers);
}

static void* LockInWorker(void* arg) {
    pthread_mutex_t* mutex = static_cast<pthread_mutex_t*>(arg);
    pthread_mutex_lock(mutex);
    std::printf("worker gettid() = %d\n", gettid());
    Show("ERRORCHECK, locked by worker", *mutex);
    pthread_mutex_unlock(mutex);
    return nullptr;
}

int main() {
    pthread_mutex_t normal = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_t byMacro = PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP;

    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
    pthread_mutex_t byAttr;
    pthread_mutex_init(&byAttr, &attr);
    pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
    pthread_mutex_t byAttrShared;
    pthread_mutex_init(&byAttrShared, &attr);
    pthread_mutexattr_destroy(&attr);

    Show("NORMAL, initializer", normal);
    Show("ERRORCHECK, _NP initializer", byMacro);
    Show("ERRORCHECK, settype", byAttr);
    Show("ERRORCHECK + PROCESS_SHARED", byAttrShared);

    std::printf("main gettid() = %d\n", gettid());
    pthread_mutex_lock(&normal);
    Show("NORMAL, locked by main", normal);
    pthread_mutex_unlock(&normal);
    Show("NORMAL, unlocked", normal);
    pthread_mutex_unlock(&normal);
    Show("NORMAL, unlocked twice", normal);

    pthread_mutex_lock(&byAttr);
    Show("ERRORCHECK, locked by main", byAttr);
    pthread_mutex_unlock(&byAttr);

    pthread_t worker;
    pthread_create(&worker, nullptr, LockInWorker, &byAttr);
    pthread_join(worker, nullptr);
}
