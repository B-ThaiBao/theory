// Lock the same lock twice from one thread. A spinlock spins on the CPU
// forever; std::mutex sleeps in the kernel forever. Run it under timeout.
//
// Build and run:
//   g++ -std=c++17 -O2 -pthread code/relock.cpp -o /tmp/relock
//   /usr/bin/time -f '%e s wall, %U s user, %S s sys' timeout 2 /tmp/relock spin
//   /usr/bin/time -f '%e s wall, %U s user, %S s sys' timeout 2 /tmp/relock mutex

#include <pthread.h>

#include <cstdio>
#include <cstring>
#include <mutex>

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "spin") == 0) {
        pthread_spinlock_t lock;
        pthread_spin_init(&lock, PTHREAD_PROCESS_PRIVATE);
        pthread_spin_lock(&lock);
        std::puts("spin: locked once, locking again");
        std::fflush(stdout);
        pthread_spin_lock(&lock);
        std::puts("never printed");
        return 0;
    }

    std::mutex lock;
    lock.lock();
    std::puts("mutex: locked once, locking again");
    std::fflush(stdout);
    lock.lock();
    std::puts("never printed");
    return 0;
}
