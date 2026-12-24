// mmap only reserves address space. RAM arrives one page at a time, on the
// first touch of each page. A read of an untouched anonymous page maps the
// shared zero page, so only a write makes RSS grow.
//
// Build and run:
//   g++ -std=c++17 -O0 code/fault.cpp -o /tmp/fault && /tmp/fault

#include <sys/mman.h>
#include <sys/resource.h>

#include <cstdio>
#include <fstream>
#include <string>

// Value of a "Key:   123 kB" line in /proc/self/status.
static long status_kib(const std::string &key) {
    std::ifstream f("/proc/self/status");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind(key, 0) == 0)
            return std::stol(line.substr(key.size()));
    }
    return -1;
}

static void show(const char *when) {
    rusage ru{};
    getrusage(RUSAGE_SELF, &ru);
    std::printf("%-14s RSS %7ld KiB  page table %4ld KiB  minor faults %6ld\n",
                when, status_kib("VmRSS:"), status_kib("VmPTE:"), ru.ru_minflt);
}

int main() {
    const size_t size = 256UL << 20; // 256 MiB
    show("start");
    auto *p = static_cast<char *>(mmap(nullptr, size, PROT_READ | PROT_WRITE,
                                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    show("after mmap");

    long sum = 0;
    for (size_t i = 0; i < size; i += 4096)
        sum += p[i]; // read only
    show("after reading");

    for (size_t i = 0; i < size; i += 4096)
        p[i] = 1; // first write to each page
    show("after writing");
    return static_cast<int>(sum);
}
