// Random reads over 1 GiB. With 4 KiB pages the data spans 262144 pages and
// almost every read needs a translation the TLB does not hold. With 2 MiB
// huge pages (MADV_HUGEPAGE) the same data spans only 512 pages.
//
// Build and run:
//   g++ -std=c++17 -O2 code/tlb.cpp -o /tmp/tlb && /tmp/tlb

#include <sys/mman.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

// AnonHugePages of this process, in KiB.
static long huge_kib() {
    std::ifstream f("/proc/self/smaps_rollup");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("AnonHugePages:", 0) == 0)
            return std::stol(line.substr(14));
    }
    return -1;
}

static void run(bool huge) {
    const size_t size = 1UL << 30; // 1 GiB
    const size_t align = 2UL << 20;
    auto *raw = static_cast<char *>(mmap(nullptr, size + align, PROT_READ | PROT_WRITE,
                                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    auto *base = reinterpret_cast<uint64_t *>(
        (reinterpret_cast<uintptr_t>(raw) + align - 1) & ~(align - 1));
    madvise(base, size, huge ? MADV_HUGEPAGE : MADV_NOHUGEPAGE);
    std::memset(base, 1, size);

    const size_t n = size / sizeof(uint64_t);
    uint64_t x = 88172645463325252ULL;
    uint64_t sum = 0;
    const long reads = 50'000'000;
    const auto t0 = std::chrono::steady_clock::now();
    for (long i = 0; i < reads; ++i) {
        x ^= x << 13; // xorshift: a cheap random index
        x ^= x >> 7;
        x ^= x << 17;
        sum += base[x % n];
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double ns = std::chrono::duration<double, std::nano>(t1 - t0).count() / reads;
    std::printf("%-15s %5.1f ns per read, AnonHugePages %7ld KiB  (sum %lu)\n",
                huge ? "2 MiB pages" : "4 KiB pages", ns, huge_kib(), sum & 1);
    munmap(raw, size + align);
}

int main() {
    run(false);
    run(true);
}
