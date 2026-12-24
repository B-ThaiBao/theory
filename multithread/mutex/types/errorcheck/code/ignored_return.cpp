// An ERRORCHECK mutex whose return codes are ignored: the inner lock fails
// with EDEADLK, the inner unlock then releases the outer lock, and another
// thread enters while the outer code still thinks it holds the mutex.
//
// Build and run:
//   g++ -std=c++17 -O2 -pthread code/ignored_return.cpp -o /tmp/ignored_return && /tmp/ignored_return

#include <pthread.h>

#include <cstdio>
#include <cstring>

static pthread_mutex_t mutex = PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP;

static void Report(const char* step, int code) {
    std::printf("%-22s -> %2d (%s)\n", step, code, std::strerror(code));
}

static void* Intruder(void*) {
    const int code = pthread_mutex_trylock(&mutex);
    Report("other thread trylock", code);
    if (code == 0) {
        Report("other thread unlock", pthread_mutex_unlock(&mutex));
    }
    return nullptr;
}

int main() {
    Report("outer lock", pthread_mutex_lock(&mutex));
    Report("inner lock", pthread_mutex_lock(&mutex));
    Report("inner unlock", pthread_mutex_unlock(&mutex));

    pthread_t thread;
    pthread_create(&thread, nullptr, Intruder, nullptr);
    pthread_join(thread, nullptr);

    Report("outer unlock", pthread_mutex_unlock(&mutex));
}
