// A mutex that is ERRORCHECK in debug builds and plain std::mutex when NDEBUG
// is defined. Account::Deposit() has a self-deadlock bug: it calls Log(),
// which locks the same mutex again.
//
// Build and run (debug build, then release build):
//   g++ -std=c++17 -O2 -pthread code/debug_mutex.cpp -o /tmp/debug_mutex && /tmp/debug_mutex
//   g++ -std=c++17 -O2 -DNDEBUG -pthread code/debug_mutex.cpp -o /tmp/release_mutex
//   timeout 2 /tmp/release_mutex; echo "exit status: $?"

#include <pthread.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <system_error>

class CheckedMutex {
public:
    CheckedMutex() {
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
        pthread_mutex_init(&mutex_, &attr);
        pthread_mutexattr_destroy(&attr);
    }

    ~CheckedMutex() {
        pthread_mutex_destroy(&mutex_);
    }

    CheckedMutex(const CheckedMutex&) = delete;
    CheckedMutex& operator=(const CheckedMutex&) = delete;

    void lock() {
        const int code = pthread_mutex_lock(&mutex_);
        if (code != 0) {
            throw std::system_error(code, std::generic_category(), "CheckedMutex::lock");
        }
    }

    bool try_lock() {
        return pthread_mutex_trylock(&mutex_) == 0;
    }

    void unlock() {
        const int code = pthread_mutex_unlock(&mutex_);
        if (code != 0) {
            std::fprintf(stderr, "CheckedMutex::unlock: %s\n", std::strerror(code));
            std::abort();
        }
    }

private:
    pthread_mutex_t mutex_;
};

#ifdef NDEBUG
using AppMutex = std::mutex;
#else
using AppMutex = CheckedMutex;
#endif

class Account {
public:
    void Deposit(int amount) {
        std::lock_guard<AppMutex> guard(mutex_);
        balance_ += amount;
        Log();
    }

private:
    void Log() {
        std::lock_guard<AppMutex> guard(mutex_);
        std::printf("balance = %d\n", balance_);
    }

    AppMutex mutex_;
    int balance_ = 0;
};

int main() {
    Account account;
    try {
        account.Deposit(100);
    } catch (const std::system_error& error) {
        std::printf("caught std::system_error: %s\n", error.what());
        return 1;
    }
}
