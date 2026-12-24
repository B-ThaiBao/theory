// Watch glibc's adaptive spin budget. In every round the main thread holds an
// ADAPTIVE mutex for HoldTime while a waiter calls pthread_mutex_lock(), so
// the waiter spins, gives up and sleeps in the kernel. The program prints the
// mutex's __spins field (glibc's moving average of spin iterations) after
// every round, and how many rounds the waiter really slept: a voluntary
// context switch while it was inside pthread_mutex_lock().
//
// Build and run:
//   g++ -std=c++17 -O2 -pthread code/spin_budget.cpp -o /tmp/spin_budget
//   /tmp/spin_budget
//   GLIBC_TUNABLES=glibc.pthread.mutex_spin_count=1000 /tmp/spin_budget
//   GLIBC_TUNABLES=glibc.pthread.mutex_spin_count=0 /tmp/spin_budget

#include <pthread.h>
#include <sys/resource.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>

namespace {

constexpr int Rounds = 40;
constexpr int PerLine = 20;
constexpr auto HoldTime = std::chrono::milliseconds(2);

pthread_mutex_t mutex = PTHREAD_ADAPTIVE_MUTEX_INITIALIZER_NP;
std::atomic<int> started{0};
std::atomic<int> finished{0};
int spinsAfter[Rounds + 1];
int sleptRounds = 0;

long VoluntarySwitches() {
    rusage usage{};
    getrusage(RUSAGE_THREAD, &usage);
    return usage.ru_nvcsw;
}

void Waiter() {
    for (int round = 1; round <= Rounds; ++round) {
        while (started.load() < round)
            std::this_thread::yield();
        const long switchesBefore = VoluntarySwitches();
        pthread_mutex_lock(&mutex);
        if (VoluntarySwitches() > switchesBefore)
            ++sleptRounds;
        spinsAfter[round] = mutex.__data.__spins;
        pthread_mutex_unlock(&mutex);
        finished.store(round);
    }
}

}  // namespace

int main() {
    const char* tunables = std::getenv("GLIBC_TUNABLES");
    if (tunables == nullptr)
        tunables = "(unset)";

    std::thread waiter(Waiter);
    for (int round = 1; round <= Rounds; ++round) {
        pthread_mutex_lock(&mutex);
        started.store(round);
        std::this_thread::sleep_for(HoldTime);
        pthread_mutex_unlock(&mutex);
        while (finished.load() < round)
            std::this_thread::yield();
    }
    waiter.join();

    std::printf("GLIBC_TUNABLES: %s\n", tunables);
    for (int first = 1; first <= Rounds; first += PerLine) {
        std::printf("__spins after rounds %2d-%2d:", first, first + PerLine - 1);
        for (int round = first; round < first + PerLine; ++round)
            std::printf(" %d", spinsAfter[round]);
        std::printf("\n");
    }
    std::printf("rounds that slept in the kernel: %d of %d\n", sleptRounds, Rounds);
}
