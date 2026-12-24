// Ask the kernel, through /proc/self/pagemap, which pages of a fresh
// mapping are in RAM. Only touched pages are. Without CAP_SYS_ADMIN the
// physical frame number reads as 0.
//
// Build and run:
//   g++ -std=c++17 -O0 code/pagemap.cpp -o /tmp/pagemap && /tmp/pagemap
//   sudo /tmp/pagemap   # shows the real physical addresses

#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>

int main() {
    const long page = sysconf(_SC_PAGESIZE);
    auto *p = static_cast<char *>(mmap(nullptr, 3 * page, PROT_READ | PROT_WRITE,
                                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    p[0] = 1;        // touch page 0
    p[2 * page] = 1; // touch page 2, leave page 1 untouched

    const int fd = open("/proc/self/pagemap", O_RDONLY);
    for (int i = 0; i < 3; ++i) {
        const auto v = reinterpret_cast<uintptr_t>(p + i * page);
        uint64_t e = 0;
        pread(fd, &e, sizeof e, static_cast<off_t>(v / page * sizeof e));
        const bool in_ram = e >> 63 & 1;
        const uint64_t pfn = e & ((1ULL << 55) - 1);
        std::printf("page %d: virtual %#lx  in RAM: %-3s  physical %#lx\n",
                    i, v, in_ram ? "yes" : "no", pfn * page);
    }
    close(fd);
}
