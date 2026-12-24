// The usual pthread_atfork pattern: lock in prepare, unlock in the parent and
// child handlers. The child's only thread has a new TID, so the ERRORCHECK
// owner check refuses the unlock and the child keeps a locked mutex.
// With the argument "reinit" the child handler re-initializes the mutex instead.
//
// Build and run:
//   g++ -std=c++17 -O2 -pthread code/atfork.cpp -o /tmp/atfork
//   /tmp/atfork
//   /tmp/atfork reinit

#include <pthread.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>

static pthread_mutex_t normalMutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t checkedMutex = PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP;
static bool reinitInChild = false;

static void Prepare() {
    pthread_mutex_lock(&normalMutex);
    pthread_mutex_lock(&checkedMutex);
}

static void Parent() {
    pthread_mutex_unlock(&checkedMutex);
    pthread_mutex_unlock(&normalMutex);
}

static void Child() {
    std::printf("child:  gettid = %d, ERRORCHECK __owner = %d\n", gettid(),
            checkedMutex.__data.__owner);
    const int normalCode = pthread_mutex_unlock(&normalMutex);
    std::printf("child:  unlock NORMAL      -> %d (%s)\n", normalCode, std::strerror(normalCode));
    if (reinitInChild) {
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
        const int code = pthread_mutex_init(&checkedMutex, &attr);
        pthread_mutexattr_destroy(&attr);
        std::printf("child:  re-init ERRORCHECK -> %d (%s)\n", code, std::strerror(code));
    } else {
        const int code = pthread_mutex_unlock(&checkedMutex);
        std::printf("child:  unlock ERRORCHECK  -> %d (%s)\n", code, std::strerror(code));
    }
}

int main(int argc, char** argv) {
    reinitInChild = argc > 1 && std::strcmp(argv[1], "reinit") == 0;
    pthread_atfork(Prepare, Parent, Child);
    std::printf("parent: gettid = %d\n", gettid());
    std::fflush(stdout);

    const pid_t pid = fork();
    if (pid == 0) {
        const int code = pthread_mutex_trylock(&checkedMutex);
        std::printf("child:  trylock ERRORCHECK -> %d (%s)\n", code, std::strerror(code));
        std::fflush(stdout);
        _exit(0);
    }
    waitpid(pid, nullptr, 0);
    const int code = pthread_mutex_trylock(&checkedMutex);
    std::printf("parent: trylock ERRORCHECK -> %d (%s)\n", code, std::strerror(code));
}
