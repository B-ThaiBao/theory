// One contended lock on a mutex whose protocol is picked on the command line
// ("none" or "inherit"). Prints the futex word (glibc's __data.__lock) while
// main holds the mutex, before and after a second thread blocks on it. Run it
// under strace to see which futex operations glibc uses for that protocol.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread code/protocol_futex.cpp -o /tmp/protocol_futex
//   /tmp/protocol_futex inherit
//   strace -f -qq -e trace=futex /tmp/protocol_futex inherit > /dev/null

#include <pthread.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>

static pthread_mutex_t mutex;

static unsigned int LockWord() {
    return static_cast<unsigned int>(__atomic_load_n(&mutex.__data.__lock, __ATOMIC_RELAXED));
}

static void* Waiter(void*) {
    pthread_mutex_lock(&mutex);
    pthread_mutex_unlock(&mutex);
    return nullptr;
}

int main(int argc, char** argv) {
    int protocol = PTHREAD_PRIO_NONE;
    const char* name = "none";
    if (argc > 1 && std::strcmp(argv[1], "inherit") == 0) {
        protocol = PTHREAD_PRIO_INHERIT;
        name = "inherit";
    }

    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setprotocol(&attr, protocol);
    pthread_mutex_init(&mutex, &attr);
    pthread_mutexattr_destroy(&attr);

    std::printf("protocol %s, main tid = %d (0x%x)\n", name, gettid(), static_cast<unsigned int>(gettid()));
    std::printf("unlocked        : lock word = 0x%08x\n", LockWord());

    pthread_mutex_lock(&mutex);
    std::printf("held, no waiter : lock word = 0x%08x\n", LockWord());

    pthread_t waiter;
    pthread_create(&waiter, nullptr, Waiter, nullptr);
    usleep(200 * 1000); // long enough for the waiter to block in the kernel
    std::printf("held, 1 waiter  : lock word = 0x%08x\n", LockWord());

    pthread_mutex_unlock(&mutex);
    pthread_join(waiter, nullptr);
    std::printf("after join      : lock word = 0x%08x\n", LockWord());
    pthread_mutex_destroy(&mutex);
}
