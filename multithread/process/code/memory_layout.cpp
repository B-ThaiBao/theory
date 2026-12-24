// Print which region of the address space each kind of variable lives in,
// by looking the address up in /proc/self/maps.
//
// Build and run:
//   g++ -std=c++17 -O0 -pthread code/memory_layout.cpp -o /tmp/memory_layout
//   /tmp/memory_layout

#include <pthread.h>

#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>

int dataVar = 10;              // .data: global initialized to a non-zero value
int bssVar;                    // .bss: global with no initializer, zero-filled
const char *literal = "hello"; // the characters live in .rodata

// "<perms> <file name>" of the /proc/self/maps line that contains p.
static std::string Region(const void *p) {
    std::ifstream maps("/proc/self/maps");
    std::string line;
    const auto addr = reinterpret_cast<unsigned long>(p);
    while (std::getline(maps, line)) {
        std::istringstream fields(line);
        std::string range, perms, offset, dev, inode, path;
        fields >> range >> perms >> offset >> dev >> inode >> path;
        const auto dash = range.find('-');
        const auto low = std::stoul(range.substr(0, dash), nullptr, 16);
        const auto high = std::stoul(range.substr(dash + 1), nullptr, 16);
        if (addr < low || addr >= high)
            continue;
        if (path.empty())
            return perms + " [anonymous]";
        return perms + " " + path.substr(path.find_last_of('/') + 1);
    }
    return "not found";
}

static void Show(const char *what, const void *p) {
    std::printf("%-22s %-16p %s\n", what, p, Region(p).c_str());
}

static void Worker() {
    int local = 0;
    Show("worker thread local", &local);

    pthread_attr_t attr;
    pthread_getattr_np(pthread_self(), &attr);
    size_t stackSize = 0;
    size_t guardSize = 0;
    pthread_attr_getstacksize(&attr, &stackSize);
    pthread_attr_getguardsize(&attr, &guardSize);
    pthread_attr_destroy(&attr);
    std::printf("worker stack size      %zu KiB, guard %zu bytes\n", stackSize / 1024, guardSize);
}

int main() {
    int local = 0;
    auto number = std::make_unique<int>(42);

    Show("text: Worker()", reinterpret_cast<const void *>(&Worker));
    Show("rodata: \"hello\"", literal);
    Show("data: dataVar", &dataVar);
    Show("bss: bssVar", &bssVar);
    Show("heap: *number", number.get());
    Show("main thread local", &local);

    std::thread worker(Worker);
    worker.join();
}
