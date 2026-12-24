// A GNU make style jobserver on a FIFO: the FIFO holds one byte per free job
// slot, a job reads a byte before it runs and writes it back when it is done.
// Measures how many jobs run at once, and what happens to the slot of a job
// that is killed while it holds a token.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra code/jobserver.cpp -o /tmp/jobserver && /tmp/jobserver

#include <fcntl.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

using clk = std::chrono::steady_clock;

static std::string path;

// A job opens the jobserver by path, like a sub-make that only got the path
// from MAKEFLAGS. O_RDWR keeps open() from waiting for the other side.
static void job(bool give_back) {
    int fd = open(path.c_str(), O_RDWR);
    char token;
    if (fd < 0 || read(fd, &token, 1) != 1)
        _exit(1);
    if (!give_back)
        pause();  // holds the token until it is killed
    usleep(100 * 1000);
    if (write(fd, &token, 1) != 1)
        _exit(1);
    _exit(0);
}

static long run_jobs(int count) {
    auto t0 = clk::now();
    std::vector<pid_t> pids;
    for (int i = 0; i < count; ++i) {
        pid_t pid = fork();
        if (pid == 0)
            job(true);
        pids.push_back(pid);
    }
    for (pid_t pid : pids)
        waitpid(pid, nullptr, 0);
    return std::chrono::duration_cast<std::chrono::milliseconds>(clk::now() - t0).count();
}

static int tokens_left(int fd) {
    int n = 0;
    ioctl(fd, FIONREAD, &n);
    return n;
}

int main() {
    char dir[] = "/tmp/jobserver_XXXXXX";
    if (!mkdtemp(dir))
        return 1;
    path = std::string(dir) + "/fifo";
    if (mkfifo(path.c_str(), 0600) != 0)
        return 1;
    int fd = open(path.c_str(), O_RDWR);
    if (fd < 0 || write(fd, "+++", 3) != 3)
        return 1;

    long ms = run_jobs(9);
    std::printf("3 tokens in the FIFO, 9 jobs of 100 ms each: done in %ld ms\n", ms);

    pid_t holder = fork();
    if (holder == 0)
        job(false);
    usleep(50 * 1000);
    kill(holder, SIGKILL);
    waitpid(holder, nullptr, 0);
    std::printf("a job took a token and was killed by SIGKILL before giving it back\n");

    ms = run_jobs(9);
    std::printf("9 jobs again: done in %ld ms\n", ms);
    std::printf("tokens left in the FIFO: %d of 3\n", tokens_left(fd));

    close(fd);
    unlink(path.c_str());
    rmdir(dir);
}
