// Page tables are built one 4 KiB table at a time, on first touch. A level-1
// table covers 2 MiB, so one byte touched in each 2 MiB costs as much page
// table as touching every page.
//
// Build and run:
//   g++ -std=c++17 -O0 code/sparse.cpp -o /tmp/sparse && /tmp/sparse

#include <sys/mman.h>

#include <cstdio>
#include <fstream>
#include <string>

// VmPTE of this process, in KiB.
static long pte_kib() {
    std::ifstream f("/proc/self/status");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("VmPTE:", 0) == 0)
            return std::stol(line.substr(6));
    }
    return -1;
}

static char *map(size_t size) {
    return static_cast<char *>(mmap(nullptr, size, PROT_READ | PROT_WRITE,
                                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
}

int main() {
    const size_t size = 256UL << 20; // 256 MiB
    std::printf("start                         page table %4ld KiB\n", pte_kib());

    char *a = map(size);
    std::printf("mmap 256 MiB                  page table %4ld KiB\n", pte_kib());
    for (size_t i = 0; i < size; i += 2UL << 20)
        a[i] = 1; // one byte per 2 MiB: 128 pages
    std::printf("sparse: 1 byte every 2 MiB    page table %4ld KiB\n", pte_kib());

    char *b = map(size);
    for (size_t i = 0; i < size; i += 4096)
        b[i] = 1; // every page: 65536 pages
    std::printf("dense: every page of 256 MiB  page table %4ld KiB\n", pte_kib());
}
