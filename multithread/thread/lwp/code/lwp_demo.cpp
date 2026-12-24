// Three threads (main + two named workers) that sleep long enough to be
// inspected with ps -L, top -H and /proc/<PID>/task from another shell.
//
// Build and run:
//   g++ -std=c++17 -pthread code/lwp_demo.cpp -o /tmp/lwp_demo
//   /tmp/lwp_demo &

#include <pthread.h>
#include <unistd.h>

#include <cstdio>

static void* Worker(void*) {
    std::printf("worker: getpid = %d, gettid = %d\n", getpid(), gettid());
    sleep(60);
    return nullptr;
}

int main() {
    std::printf("main:   getpid = %d, gettid = %d\n", getpid(), gettid());

    pthread_t workers[2];
    const char* names[2] = { "worker-1", "worker-2" };
    for (int i = 0; i < 2; ++i) {
        pthread_create(&workers[i], nullptr, Worker, nullptr);
        pthread_setname_np(workers[i], names[i]);
    }

    for (pthread_t worker : workers) {
        pthread_join(worker, nullptr);
    }
}
