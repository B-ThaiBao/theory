// Two places where a PTHREAD_PRIO_INHERIT mutex behaves differently from a
// default one, both with type PTHREAD_MUTEX_NORMAL:
//   unlock: a thread that does not own the mutex calls pthread_mutex_unlock.
//   relock: the owner calls pthread_mutex_lock again (this mode never returns).
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread code/pi_semantics.cpp -o /tmp/pi_semantics
//   /tmp/pi_semantics unlock
//   timeout 1 strace -f -qq -e trace=futex /tmp/pi_semantics relock inherit

#include <pthread.h>

#include <cstdio>
#include <cstring>

static pthread_mutex_t mutex;

static void Init(int protocol) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_NORMAL);
    pthread_mutexattr_setprotocol(&attr, protocol);
    pthread_mutex_init(&mutex, &attr);
    pthread_mutexattr_destroy(&attr);
}

static void* UnlockFromOtherThread(void* result) {
    *static_cast<int*>(result) = pthread_mutex_unlock(&mutex);
    return nullptr;
}

static void UnlockByNonOwner(int protocol, const char* name) {
    Init(protocol);
    pthread_mutex_lock(&mutex);
    int rc = -1;
    pthread_t other;
    pthread_create(&other, nullptr, UnlockFromOtherThread, &rc);
    pthread_join(other, nullptr);
    const int trylock = pthread_mutex_trylock(&mutex);
    std::printf("%-7s: unlock by non-owner = %d (%s), then owner trylock = %d (%s)\n",
                name, rc, std::strerror(rc), trylock, std::strerror(trylock));
}

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "unlock") == 0) {
        UnlockByNonOwner(PTHREAD_PRIO_NONE, "none");
        UnlockByNonOwner(PTHREAD_PRIO_INHERIT, "inherit");
        return 0;
    }
    if (argc > 2 && std::strcmp(argv[1], "relock") == 0) {
        int protocol = PTHREAD_PRIO_NONE;
        if (std::strcmp(argv[2], "inherit") == 0) {
            protocol = PTHREAD_PRIO_INHERIT;
        }
        Init(protocol);
        pthread_mutex_lock(&mutex);
        std::printf("locked once, locking again\n");
        std::fflush(stdout);
        pthread_mutex_lock(&mutex);
        std::printf("unreachable\n");
        return 0;
    }
    std::fprintf(stderr, "usage: %s unlock | relock none|inherit\n", argv[0]);
    return 2;
}
