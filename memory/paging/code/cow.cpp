// After fork the child shares every page with the parent. Reading costs no
// page fault. The first write to each page faults, and the kernel copies
// that page for the child (copy-on-write).
//
// Build and run:
//   g++ -std=c++17 -O0 code/cow.cpp -o /tmp/cow && /tmp/cow

#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

static long faults() {
    rusage ru{};
    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_minflt;
}

int main() {
    const size_t size = 64UL << 20; // 64 MiB
    auto *p = static_cast<char *>(std::malloc(size));
    std::memset(p, 1, size); // the parent owns real pages

    const pid_t pid = fork();
    if (pid == 0) {
        const long f0 = faults();
        long sum = 0;
        for (size_t i = 0; i < size; i += 4096)
            sum += p[i];
        const long f1 = faults();
        for (size_t i = 0; i < size; i += 4096)
            p[i] = 2;
        const long f2 = faults();
        std::printf("child reads 64 MiB : %ld faults\n", f1 - f0);
        std::printf("child writes 64 MiB: %ld faults\n", f2 - f1);
        std::fflush(stdout); // _exit skips stdio flushing
        _exit(static_cast<int>(sum & 1));
    }
    waitpid(pid, nullptr, 0);
    std::printf("parent still reads : %d\n", p[0]);
}
