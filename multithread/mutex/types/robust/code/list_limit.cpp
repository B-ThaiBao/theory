// A thread locks more robust mutexes than ROBUST_LIST_LIMIT and exits.
// The kernel walks the dying thread's robust list newest-first and stops
// after ROBUST_LIST_LIMIT entries, so the oldest mutexes are never marked
// with FUTEX_OWNER_DIED: trylock on them keeps returning EBUSY.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread code/list_limit.cpp -o /tmp/list_limit
//   /tmp/list_limit

#include <linux/futex.h>
#include <pthread.h>

#include <cerrno>
#include <cstdio>
#include <vector>

constexpr int MutexCount = 2100;

static std::vector<pthread_mutex_t> mutexes(MutexCount);

static void* LockAllAndExit(void*) {
    for (auto& mutex : mutexes)
        pthread_mutex_lock(&mutex);
    return nullptr;
}

int main() {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
    for (auto& mutex : mutexes)
        pthread_mutex_init(&mutex, &attr);
    pthread_mutexattr_destroy(&attr);

    pthread_t thread;
    pthread_create(&thread, nullptr, LockAllAndExit, nullptr);
    pthread_join(thread, nullptr);

    int ownerDead = 0;
    int busy = 0;
    int firstOwnerDead = -1;
    for (int i = 0; i < MutexCount; ++i) {
        const int rc = pthread_mutex_trylock(&mutexes[i]);
        if (rc == EOWNERDEAD) {
            ++ownerDead;
            if (firstOwnerDead < 0)
                firstOwnerDead = i;
        } else if (rc == EBUSY) {
            ++busy;
        }
    }
    std::printf("ROBUST_LIST_LIMIT = %d, mutexes held at exit = %d\n", ROBUST_LIST_LIMIT, MutexCount);
    std::printf("trylock -> EOWNERDEAD: %d (index %d to %d)\n", ownerDead, firstOwnerDead, MutexCount - 1);
    std::printf("trylock -> EBUSY:      %d (locked forever by a dead thread)\n", busy);
}
