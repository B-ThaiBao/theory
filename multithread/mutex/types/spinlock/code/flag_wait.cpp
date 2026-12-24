// A waiter needs a flag that main sets after 300 ms. Spinning on test() keeps
// the waiter on a CPU the whole time; atomic_flag::wait() (C++20) lets it
// sleep in the kernel. Prints the waiter thread's own CPU time and the
// address of the flag (compare it with the futex address under strace).
//
// Build and run:
//   g++ -std=c++20 -O2 -pthread code/flag_wait.cpp -o /tmp/flag_wait
//   /tmp/flag_wait

#include <atomic>
#include <chrono>
#include <cstdio>
#include <ctime>
#include <thread>

namespace {

constexpr auto Delay = std::chrono::milliseconds(300);

double ThreadCpuMs() {
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

void Measure(const char* name, bool sleepWhileWaiting) {
    std::atomic_flag ready;
    double waiterCpuMs = 0;

    const auto begin = std::chrono::steady_clock::now();
    std::thread waiter([&] {
        const double cpuBefore = ThreadCpuMs();
        if (sleepWhileWaiting) {
            ready.wait(false, std::memory_order_acquire);
        } else {
            while (!ready.test(std::memory_order_acquire)) {
                __builtin_ia32_pause();
            }
        }
        waiterCpuMs = ThreadCpuMs() - cpuBefore;
    });

    std::this_thread::sleep_for(Delay);
    ready.test_and_set(std::memory_order_release);
    ready.notify_one();
    waiter.join();

    const double wallMs = std::chrono::duration<double, std::milli>(
                              std::chrono::steady_clock::now() - begin).count();
    std::printf("%-5s wall %4.0f ms, waiter CPU %7.3f ms, flag at %p\n",
                name, wallMs, waiterCpuMs, static_cast<void*>(&ready));
}

}  // namespace

int main() {
    Measure("spin", false);
    Measure("wait", true);
    return 0;
}
