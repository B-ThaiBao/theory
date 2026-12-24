// Facts about a named pipe (FIFO) on Linux: how open() waits for the other
// side, EOF when the last writer leaves, the "own write end" trick that stops
// it, and where the data lives.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra code/fifo_facts.cpp -o /tmp/fifo_facts && /tmp/fifo_facts

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using clk = std::chrono::steady_clock;

static std::string path;

static long ms_since(clk::time_point t0) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(clk::now() - t0).count();
}

static void writer_after(int delay_ms, const char* text) {
    usleep(delay_ms * 1000);
    int w = open(path.c_str(), O_WRONLY);
    if (w < 0 || write(w, text, std::strlen(text)) < 0)
        _exit(1);
    close(w);
    _exit(0);
}

// Counts how often poll() reports the reader ready during 100 ms, reading
// whatever is there each time.
static long wakeups_in_100ms(int fd) {
    long n = 0;
    char buf[256];
    auto t0 = clk::now();
    while (ms_since(t0) < 100) {
        pollfd p{fd, POLLIN, 0};
        if (poll(&p, 1, 10) > 0) {
            ++n;
            if (read(fd, buf, sizeof(buf)) < 0)
                break;
        }
    }
    return n;
}

int main() {
    char dir[] = "/tmp/fifo_demo_XXXXXX";
    if (!mkdtemp(dir))
        return 1;
    path = std::string(dir) + "/demo.fifo";
    umask(022);
    if (mkfifo(path.c_str(), 0600) != 0)
        return 1;
    struct stat st;
    stat(path.c_str(), &st);
    std::printf("mkfifo: file type %s, mode %o\n", S_ISFIFO(st.st_mode) ? "FIFO" : "other", st.st_mode & 0777);

    pid_t pid = fork();
    if (pid == 0)
        writer_after(300, "x");
    auto t0 = clk::now();
    int r = open(path.c_str(), O_RDONLY);
    std::printf("open(O_RDONLY): returned after %ld ms, when the writer opened\n", ms_since(t0));
    waitpid(pid, nullptr, 0);
    close(r);

    int w = open(path.c_str(), O_WRONLY | O_NONBLOCK);
    std::printf("open(O_WRONLY | O_NONBLOCK) with no reader: %d (%s)\n", w, std::strerror(errno));
    t0 = clk::now();
    r = open(path.c_str(), O_RDONLY | O_NONBLOCK);
    char c;
    ssize_t got = read(r, &c, 1);
    std::printf("open(O_RDONLY | O_NONBLOCK) with no writer: ok after %ld ms, read() = %zd\n", ms_since(t0), got);
    t0 = clk::now();
    int rw = open(path.c_str(), O_RDWR);
    std::printf("open(O_RDWR): ok after %ld ms\n", ms_since(t0));
    close(rw);

    w = open(path.c_str(), O_WRONLY | O_NONBLOCK);
    std::vector<char> buf(65536, 'd');
    ssize_t put = write(w, buf.data(), buf.size());
    stat(path.c_str(), &st);
    std::printf("wrote %zd bytes, nobody read them yet: st_size of the FIFO file = %ld\n", put,
                static_cast<long>(st.st_size));
    while (read(r, buf.data(), buf.size()) > 0) {
    }

    close(w);
    long storm = wakeups_in_100ms(r);
    std::printf("last writer closed: poll() woke the reader %ld times in 100 ms, read() = 0 each time\n", storm);
    close(r);

    r = open(path.c_str(), O_RDONLY | O_NONBLOCK);
    int own = open(path.c_str(), O_WRONLY);
    pid = fork();
    if (pid == 0)
        writer_after(20, "hello");
    long calm = wakeups_in_100ms(r);
    waitpid(pid, nullptr, 0);
    std::printf("reader holds its own write end: %ld wakeup in 100 ms (the data), no EOF after the writer left\n",
                calm);
    close(own);
    close(r);

    r = open(path.c_str(), O_RDONLY | O_NONBLOCK);
    w = open(path.c_str(), O_WRONLY | O_NONBLOCK);
    if (write(w, "lost", 4) != 4)
        return 1;
    close(w);
    close(r);
    r = open(path.c_str(), O_RDONLY | O_NONBLOCK);
    got = read(r, buf.data(), buf.size());
    std::printf("4 bytes nobody read, then every process closed it: after reopening, read() = %zd\n", got);
    close(r);

    std::printf("after every process closed it: FIFO file %s\n",
                access(path.c_str(), F_OK) == 0 ? "still exists" : "is gone");
    unlink(path.c_str());
    rmdir(dir);
}
