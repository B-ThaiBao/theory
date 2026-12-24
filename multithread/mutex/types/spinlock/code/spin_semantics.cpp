// What a pthread_spinlock_t is on x86-64 glibc: an int where 1 means free and
// 0 or less means held, with no owner recorded anywhere. Every misuse that
// POSIX leaves undefined is tried once, and the return code and the int are
// printed.
//
// Build and run:
//   g++ -std=c++17 -O2 -pthread code/spin_semantics.cpp -o /tmp/spin_semantics
//   /tmp/spin_semantics

#include "spinlocks.h"

#include <pthread.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

namespace {

constexpr int NonsensePshared = 12345;

pthread_spinlock_t neverInitialized;

const char* Describe(int rc) {
    if (rc == 0) {
        return "0";
    }
    if (rc == EBUSY) {
        return "EBUSY";
    }
    return std::strerror(rc);
}

}  // namespace

int main() {
    std::printf("sizeof: pthread_spinlock_t %zu, TtasLock %zu, TicketLock %zu, std::mutex %zu\n",
                sizeof(pthread_spinlock_t), sizeof(TtasLock), sizeof(TicketLock), sizeof(std::mutex));

    const int zeroTry = pthread_spin_trylock(&neverInitialized);
    std::printf("never initialized (zero-filled): value=%d, trylock -> %s\n",
                neverInitialized, Describe(zeroTry));

    pthread_spinlock_t lock;
    pthread_spin_init(&lock, PTHREAD_PROCESS_PRIVATE);
    std::printf("after pthread_spin_init:         value=%d\n", lock);

    pthread_spin_lock(&lock);
    std::printf("after pthread_spin_lock:         value=%d\n", lock);
    const int holderTry = pthread_spin_trylock(&lock);
    std::printf("holder calls trylock again:      %s, value=%d\n", Describe(holderTry), lock);

    std::atomic<bool> waiterInside{false};
    std::thread waiter([&] {
        pthread_spin_lock(&lock);
        waiterInside.store(true);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    std::printf("while one thread spins in lock:  value=%d\n", lock);

    std::thread stranger([&] {
        const int rc = pthread_spin_unlock(&lock);
        std::printf("unlock from a non-holder thread: returns %s\n", Describe(rc));
    });
    stranger.join();
    waiter.join();
    std::printf("waiter got the lock while main never unlocked: %s, value=%d\n",
                waiterInside.load() ? "yes" : "no", lock);

    const int destroyRc = pthread_spin_destroy(&lock);
    std::printf("destroy while held:              returns %s, value=%d\n", Describe(destroyRc), lock);

    const int reinitRc = pthread_spin_init(&lock, PTHREAD_PROCESS_PRIVATE);
    std::printf("init again while held:           returns %s, value=%d\n", Describe(reinitRc), lock);

    pthread_spinlock_t odd;
    const int oddRc = pthread_spin_init(&odd, NonsensePshared);
    std::printf("init with pshared = %d:       returns %s, value=%d\n", NonsensePshared, Describe(oddRc), odd);
    return 0;
}
