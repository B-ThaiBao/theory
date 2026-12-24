// A child process locks a robust, process-shared mutex that lives in shared
// memory and starts moving money between two accounts. Two modes:
//   kill - the parent kills the child with SIGKILL halfway through, then
//          gets EOWNERDEAD, finds the invariant A + B == 100 broken,
//          repairs it, and marks the mutex consistent
//   exec - the child calls execve while holding the mutex; the parent gets
//          EOWNERDEAD although the child process is still alive and later
//          exits normally
//
// The lock word is a glibc-internal field of pthread_mutex_t; it is
// printed here only to show the mechanism.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread code/process_died.cpp -o /tmp/process_died
//   /tmp/process_died kill
//   /tmp/process_died exec

#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>

constexpr int Total = 100;
constexpr int Amount = 30;

struct Shared {
    pthread_mutex_t mutex;
    int accountA;
    int accountB;
};

static unsigned LockWord(Shared* shared) {
    return static_cast<unsigned>(__atomic_load_n(&shared->mutex.__data.__lock, __ATOMIC_RELAXED));
}

static const char* Name(int err) {
    if (err == 0)
        return "0";
    return strerrorname_np(err);
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    const std::string mode = argc > 1 ? argv[1] : "kill";

    void* memory = mmap(nullptr, sizeof(Shared), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) {
        std::perror("mmap");
        return 1;
    }
    Shared* shared = new (memory) Shared{};

    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
    pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
    pthread_mutex_init(&shared->mutex, &attr);
    pthread_mutexattr_destroy(&attr);
    shared->accountA = Total;
    shared->accountB = 0;

    int ready[2];
    if (pipe(ready) != 0) {
        std::perror("pipe");
        return 1;
    }

    const pid_t child = fork();
    if (child == 0) {
        pthread_mutex_lock(&shared->mutex);
        shared->accountA -= Amount;
        std::printf("child:  pid = %d (0x%08x), locked, lock word = 0x%08x, A = %d, B = %d\n",
                getpid(), getpid(), LockWord(shared), shared->accountA, shared->accountB);
        if (write(ready[1], "x", 1) != 1)
            _exit(1);
        if (mode == "exec") {
            execl("/bin/sleep", "sleep", "1", static_cast<char*>(nullptr));
            _exit(1);
        }
        pause();
        shared->accountB += Amount;
        _exit(0);
    }

    char byte = 0;
    if (read(ready[0], &byte, 1) != 1) {
        std::perror("read");
        return 1;
    }

    int rc = 0;
    if (mode == "kill") {
        rc = pthread_mutex_trylock(&shared->mutex);
        std::printf("parent: pthread_mutex_trylock -> %s\n", Name(rc));
        kill(child, SIGKILL);
        int status = 0;
        waitpid(child, &status, 0);
        if (WIFSIGNALED(status))
            std::printf("parent: child killed by signal %d, lock word = 0x%08x\n", WTERMSIG(status), LockWord(shared));
    }

    rc = pthread_mutex_lock(&shared->mutex);
    std::printf("parent: pthread_mutex_lock -> %s, A = %d, B = %d, A + B = %d\n",
            Name(rc), shared->accountA, shared->accountB, shared->accountA + shared->accountB);
    if (mode == "exec") {
        const bool exists = kill(child, 0) == 0;
        std::printf("parent: child %d still exists: %s\n", child, exists ? "yes" : "no");
    }

    if (rc == EOWNERDEAD) {
        shared->accountB = Total - shared->accountA;
        std::printf("parent: repaired, A = %d, B = %d\n", shared->accountA, shared->accountB);
        rc = pthread_mutex_consistent(&shared->mutex);
        std::printf("parent: pthread_mutex_consistent -> %s\n", Name(rc));
    }
    rc = pthread_mutex_unlock(&shared->mutex);
    std::printf("parent: pthread_mutex_unlock -> %s\n", Name(rc));

    rc = pthread_mutex_lock(&shared->mutex);
    std::printf("parent: pthread_mutex_lock again -> %s\n", Name(rc));
    if (rc == 0)
        pthread_mutex_unlock(&shared->mutex);

    if (mode == "exec") {
        int status = 0;
        waitpid(child, &status, 0);
        if (WIFEXITED(status))
            std::printf("parent: child exited normally, status %d\n", WEXITSTATUS(status));
    }
    pthread_mutex_destroy(&shared->mutex);
    munmap(memory, sizeof(Shared));
}
