// Lock the same mutex twice from one thread. The argument picks the mutex:
// normal or errorcheck (pthread), std (std::mutex), shared (std::shared_mutex).
//
// Build and run:
//   g++ -std=c++17 -O2 -pthread code/relock.cpp -o /tmp/relock
//   timeout 2 /tmp/relock errorcheck; echo "exit status: $?"

#include <pthread.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <system_error>

static void RelockPthread(int type) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, type);
    pthread_mutex_t mutex;
    pthread_mutex_init(&mutex, &attr);
    pthread_mutexattr_destroy(&attr);

    std::printf("first lock: %d\n", pthread_mutex_lock(&mutex));
    std::fflush(stdout);
    const int code = pthread_mutex_lock(&mutex);
    std::printf("second lock: %d (%s)\n", code, std::strerror(code));
}

template <typename Mutex>
static void RelockStd() {
    Mutex mutex;
    mutex.lock();
    std::printf("first lock: done\n");
    std::fflush(stdout);
    try {
        mutex.lock();
        std::printf("second lock: done\n");
    } catch (const std::system_error& error) {
        std::printf("second lock threw std::system_error: %s\n", error.what());
    }
}

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "normal") {
        RelockPthread(PTHREAD_MUTEX_NORMAL);
    } else if (mode == "errorcheck") {
        RelockPthread(PTHREAD_MUTEX_ERRORCHECK);
    } else if (mode == "std") {
        RelockStd<std::mutex>();
    } else if (mode == "shared") {
        RelockStd<std::shared_mutex>();
    } else {
        std::fprintf(stderr, "usage: relock normal|errorcheck|std|shared\n");
        return 2;
    }
}
