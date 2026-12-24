// A pthread_spinlock_t in shared memory, used by several processes.
//   count:       4 child processes each add 1000000 under the lock.
//   dead-holder: a child takes the lock and exits without unlocking;
//                the parent then waits for the lock forever (run it under timeout).
//
// Build and run:
//   g++ -std=c++17 -O2 -pthread code/shared_spin.cpp -o /tmp/shared_spin
//   /tmp/shared_spin count
//   timeout 2 /tmp/shared_spin dead-holder

#include <pthread.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>

namespace {

constexpr int Children = 4;
constexpr long Increments = 1000000;

struct Shared {
    pthread_spinlock_t lock;
    long counter;
};

}  // namespace

int main(int argc, char** argv) {
    void* memory = mmap(nullptr, sizeof(Shared), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) {
        std::perror("mmap");
        return 1;
    }
    Shared* shared = static_cast<Shared*>(memory);
    pthread_spin_init(&shared->lock, PTHREAD_PROCESS_SHARED);
    shared->counter = 0;

    if (argc > 1 && std::strcmp(argv[1], "dead-holder") == 0) {
        if (fork() == 0) {
            pthread_spin_lock(&shared->lock);
            _exit(0);
        }
        wait(nullptr);
        std::puts("child exited while holding the lock; parent now calls pthread_spin_lock");
        std::fflush(stdout);
        pthread_spin_lock(&shared->lock);
        std::puts("never printed");
        return 0;
    }

    for (int c = 0; c < Children; ++c) {
        if (fork() == 0) {
            for (long i = 0; i < Increments; ++i) {
                pthread_spin_lock(&shared->lock);
                ++shared->counter;
                pthread_spin_unlock(&shared->lock);
            }
            _exit(0);
        }
    }
    for (int c = 0; c < Children; ++c) {
        wait(nullptr);
    }
    std::printf("counter = %ld (expected %ld)\n", shared->counter, Children * Increments);
    return 0;
}
