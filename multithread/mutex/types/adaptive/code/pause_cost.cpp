// How long does one spin of glibc's adaptive mutex take? Each iteration of
// the spin loop in glibc 2.35 is a PAUSE instruction followed by a plain load
// of the lock word. This program times that pair on every CPU given on the
// command line, pinning itself to one CPU at a time.
//
// Build and run:
//   g++ -std=c++17 -O2 -pthread code/pause_cost.cpp -o /tmp/pause_cost
//   /tmp/pause_cost 0 12 20

#include <immintrin.h>
#include <sched.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace {

constexpr int WarmUp = 1000000;
constexpr int Spins = 10000000;
constexpr int GlibcDefaultSpins = 100;

std::atomic<int> lockWord{1};

double NsPerSpin() {
    int sink = 0;
    for (int i = 0; i < WarmUp; ++i) {
        _mm_pause();
        sink += lockWord.load(std::memory_order_relaxed);
    }
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < Spins; ++i) {
        _mm_pause();
        sink += lockWord.load(std::memory_order_relaxed);
    }
    const auto stop = std::chrono::steady_clock::now();
    if (sink == 0)
        std::puts("unreachable");
    return std::chrono::duration<double, std::nano>(stop - start).count() / Spins;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <cpu> [cpu...]\n", argv[0]);
        return 2;
    }
    for (int i = 1; i < argc; ++i) {
        const int cpu = std::atoi(argv[i]);
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(cpu, &set);
        if (sched_setaffinity(0, sizeof(set), &set) != 0) {
            std::perror("sched_setaffinity");
            return 1;
        }
        const double ns = NsPerSpin();
        std::printf("cpu %2d: one spin = %5.1f ns, %d spins = %5.2f us\n", cpu, ns, GlibcDefaultSpins,
                ns * GlibcDefaultSpins / 1000.0);
    }
}
