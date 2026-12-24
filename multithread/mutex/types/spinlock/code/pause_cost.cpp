// How long one PAUSE instruction takes on the CPU this runs on. Uses the
// thread's own CPU time, so time spent preempted is not counted.
//
// Build and run (pin to one CPU at a time with taskset):
//   g++ -std=c++17 -O2 code/pause_cost.cpp -o /tmp/pause_cost
//   for cpu in 2 14 20; do taskset -c $cpu /tmp/pause_cost; done

#include <sched.h>

#include <cstdio>
#include <ctime>

namespace {

constexpr long Pauses = 10000000;

double ThreadCpuNs() {
    timespec ts{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return ts.tv_sec * 1e9 + ts.tv_nsec;
}

}  // namespace

int main() {
    const double begin = ThreadCpuNs();
    for (long i = 0; i < Pauses; ++i) {
        __builtin_ia32_pause();
    }
    const double elapsedNs = ThreadCpuNs() - begin;
    std::printf("CPU %2d: %5.1f ns per pause\n", sched_getcpu(), elapsedNs / Pauses);
    return 0;
}
