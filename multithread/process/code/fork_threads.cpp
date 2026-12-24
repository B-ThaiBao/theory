// fork() in a multithreaded process: the child gets a copy of the calling
// thread only. The parent counts threads in /proc/<pid>/task (one entry per
// thread), so the child itself only calls async-signal-safe functions.
//
// Build and run:
//   g++ -std=c++17 -O0 -pthread code/fork_threads.cpp -o /tmp/fork_threads
//   /tmp/fork_threads

#include <dirent.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

static int count_threads(pid_t pid) {
    const std::string path = "/proc/" + std::to_string(pid) + "/task";
    int count = 0;
    DIR *dir = opendir(path.c_str());
    while (dirent *entry = readdir(dir)) {
        if (entry->d_name[0] != '.')
            ++count;
    }
    closedir(dir);
    return count;
}

int main() {
    std::atomic<bool> stop{false};
    auto idle = [&stop] {
        while (!stop)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    };
    std::thread a(idle);
    std::thread b(idle);

    std::printf("parent threads before fork: %d\n", count_threads(getpid()));

    pid_t pid = fork();
    if (pid == 0) {
        // Until exec, the child may only call async-signal-safe functions.
        pause();
        _exit(0);
    }

    std::printf("child threads after fork:   %d\n", count_threads(pid));
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);

    stop = true;
    a.join();
    b.join();
}
