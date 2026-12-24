// Ask the CPU how many translations its TLBs hold (CPUID leaf 0x18, Intel).
// Hybrid CPUs answer for the core the program runs on, so pin it with taskset.
//
// Build and run:
//   g++ -std=c++17 -O0 code/tlb_info.cpp -o /tmp/tlb_info
//   taskset -c 0 /tmp/tlb_info

#include <cpuid.h>

#include <cstdio>

int main() {
    unsigned a, b, c, d;
    __cpuid_count(0x18, 0, a, b, c, d);
    const unsigned last = a;
    const char *types[] = {"-", "data", "instruction", "unified", "load", "store"};
    for (unsigned sub = 0; sub <= last; ++sub) {
        __cpuid_count(0x18, sub, a, b, c, d);
        const unsigned type = d & 0x1f;
        if (type == 0)
            continue;
        const unsigned level = (d >> 5) & 0x7;
        const unsigned entries = (b >> 16) * c; // ways * sets
        std::printf("L%u %-11s %5u entries  pages:%s%s%s%s\n", level,
                    type < 6 ? types[type] : "?", entries, (b & 1) ? " 4K" : "",
                    (b & 2) ? " 2M" : "", (b & 4) ? " 4M" : "", (b & 8) ? " 1G" : "");
    }
}
