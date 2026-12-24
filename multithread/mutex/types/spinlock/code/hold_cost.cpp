// Two ways MDD holds its SpinLock (verbatim copy) for a long time, and what a
// waiting thread pays for it:
//   threads: ProcessFork::Fork() creates up to 5 detached threads while
//            holding the lock; here each new thread asks for the lock at once
//            (the worst case: a worker that finishes right away and calls
//            RemoveProcess()).
//   popen:   BigFileHandles::Interrupt() runs "kill -15 <pid>" through popen()
//            for each handle while holding the lock; here 5 x "kill -0 <own pid>".
//
// Build and run:
//   g++ -std=c++17 -O2 -pthread code/hold_cost.cpp -o /tmp/hold_cost
//   /tmp/hold_cost

#include "mdd_spin_lock.h"

#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <string>
#include <thread>

namespace {

constexpr int Workers = 5;
constexpr int Commands = 5;

double ThreadCpuUs() {
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

double SinceUs(std::chrono::steady_clock::time_point begin) {
    return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count();
}

void SpinUntilLocked(SpinLock& lock, std::atomic<long>& spunNs) {
    const double before = ThreadCpuUs();
    lock.lock();
    const double after = ThreadCpuUs();
    lock.unlock();
    spunNs.fetch_add(static_cast<long>((after - before) * 1000));
}

void CreateThreadsWhileHolding() {
    SpinLock lock;
    std::atomic<long> spunNs{0};
    std::atomic<int> done{0};

    lock.lock();
    const auto begin = std::chrono::steady_clock::now();
    for (int i = 0; i < Workers; ++i) {
        std::thread([&] {
            SpinUntilLocked(lock, spunNs);
            done.fetch_add(1);
        }).detach();
    }
    const double heldUs = SinceUs(begin);
    lock.unlock();

    while (done.load() < Workers) {
        std::this_thread::yield();
    }
    std::printf("threads: held %6.0f us to create %d threads, they spun %6.0f us CPU in total\n",
                heldUs, Workers, spunNs.load() / 1000.0);
}

void PopenWhileHolding() {
    SpinLock lock;
    std::atomic<long> spunNs{0};
    const std::string command = "kill -0 " + std::to_string(getpid());

    lock.lock();
    const auto begin = std::chrono::steady_clock::now();
    std::thread waiter([&] { SpinUntilLocked(lock, spunNs); });
    for (int i = 0; i < Commands; ++i) {
        FILE* pipe = popen(command.c_str(), "r");
        char line[256];
        while (pipe != nullptr && std::fgets(line, sizeof line, pipe) != nullptr) {
        }
        if (pipe != nullptr) {
            pclose(pipe);
        }
    }
    const double heldUs = SinceUs(begin);
    lock.unlock();
    waiter.join();

    std::printf("popen:   held %6.0f us to run %d commands, the waiter spun %6.0f us CPU\n",
                heldUs, Commands, spunNs.load() / 1000.0);
}

}  // namespace

int main() {
    CreateThreadsWhileHolding();
    PopenWhileHolding();
    return 0;
}
