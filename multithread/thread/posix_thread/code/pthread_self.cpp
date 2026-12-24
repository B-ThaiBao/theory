// Show what a pthread_t really is on Linux/glibc: compare pthread_self()
// with the kernel TID, and find which /proc/self/maps region holds it.
//
// Build and run:
//   g++ -std=c++17 -pthread code/pthread_self.cpp -o /tmp/pthread_self
//   /tmp/pthread_self

#include <pthread.h>
#include <unistd.h>

#include <cstdio>
#include <fstream>
#include <string>

// Address range of the /proc/self/maps line that contains addr.
static std::string Region(unsigned long addr) {
    std::ifstream maps("/proc/self/maps");
    std::string line;
    while (std::getline(maps, line)) {
        unsigned long low = 0;
        unsigned long high = 0;
        if (std::sscanf(line.c_str(), "%lx-%lx", &low, &high) == 2 && addr >= low && addr < high)
            return line.substr(0, line.find(' '));
    }
    return "not found";
}

static void* Worker(void*) {
    int local = 0;
    const auto self = static_cast<unsigned long>(pthread_self());
    const auto localAddr = reinterpret_cast<unsigned long>(&local);
    std::printf("worker: pthread_self = 0x%lx, gettid = %d\n", self, gettid());
    std::printf("worker: &local       = 0x%lx\n", localAddr);
    std::printf("worker: region of pthread_self = %s\n", Region(self).c_str());
    std::printf("worker: region of &local       = %s\n", Region(localAddr).c_str());
    return nullptr;
}

int main() {
    std::printf("main:   pthread_self = 0x%lx, gettid = %d, getpid = %d\n",
            static_cast<unsigned long>(pthread_self()), gettid(), getpid());

    pthread_t thread;
    pthread_create(&thread, nullptr, Worker, nullptr);
    pthread_join(thread, nullptr);
}
