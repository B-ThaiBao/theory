// Facts about a Linux pipe that a program relies on:
// capacity, PIPE_BUF atomicity, partial writes, EOF, EPIPE and SIGPIPE.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra code/pipe_facts.cpp -o /tmp/pipe_facts && /tmp/pipe_facts

#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <vector>

// Two writers each send `count` records of `size` bytes filled with their own
// id; the reader counts records that contain bytes from both writers.
static long torn_records(size_t size, int count) {
    int fd[2];
    if (pipe(fd) != 0)
        return -1;
    for (int id = 1; id <= 2; ++id) {
        if (fork() == 0) {
            close(fd[0]);
            std::vector<char> rec(size, static_cast<char>(id));
            for (int i = 0; i < count; ++i) {
                if (write(fd[1], rec.data(), size) < 0)
                    _exit(1);
            }
            _exit(0);
        }
    }
    close(fd[1]);
    std::vector<char> rec(size);
    long torn = 0;
    for (;;) {
        size_t got = 0;
        while (got < size) {
            ssize_t n = read(fd[0], rec.data() + got, size - got);
            if (n <= 0)
                break;
            got += n;
        }
        if (got < size)
            break;
        for (size_t i = 1; i < size; ++i) {
            if (rec[i] != rec[0]) {
                ++torn;
                break;
            }
        }
    }
    close(fd[0]);
    while (wait(nullptr) > 0) {
    }
    return torn;
}

int main() {
    int fd[2];
    if (pipe(fd) != 0)
        return 1;
    std::printf("capacity (F_GETPIPE_SZ): %d bytes\n", fcntl(fd[1], F_GETPIPE_SZ));
    std::printf("PIPE_BUF: %d bytes\n", PIPE_BUF);

    // A non-blocking write larger than the free space is cut short.
    fcntl(fd[1], F_SETFL, O_NONBLOCK);
    std::vector<char> big(100000, 'x');
    ssize_t n = write(fd[1], big.data(), big.size());
    std::printf("non-blocking write of %zu bytes into an empty pipe: %zd\n", big.size(), n);
    n = write(fd[1], big.data(), 1);
    std::printf("next write when full: %zd (%s)\n", n, std::strerror(errno));

    // Reader sees the data, then 0 (EOF) once every write end is closed.
    close(fd[1]);
    std::vector<char> buf(1 << 17);
    long total = 0;
    while ((n = read(fd[0], buf.data(), buf.size())) > 0)
        total += n;
    std::printf("reader got %ld bytes, then read() = %zd (EOF)\n", total, n);
    close(fd[0]);

    // Writing to a pipe with no reader: EPIPE if SIGPIPE is ignored, death otherwise.
    if (pipe(fd) != 0)
        return 1;
    close(fd[0]);
    signal(SIGPIPE, SIG_IGN);
    n = write(fd[1], "x", 1);
    std::printf("write with no reader, SIGPIPE ignored: %zd (%s)\n", n, std::strerror(errno));
    signal(SIGPIPE, SIG_DFL);
    if (fork() == 0) {
        if (write(fd[1], "x", 1) < 0)
            _exit(1);
        _exit(0);
    }
    int status = 0;
    wait(&status);
    std::printf("write with no reader, default SIGPIPE: child killed by signal %d (%s)\n",
                WTERMSIG(status), strsignal(WTERMSIG(status)));
    close(fd[1]);

    // Two writers, 2000 records each: torn records appear only above PIPE_BUF.
    std::printf("two writers, record of %6d bytes: %ld torn of 4000\n", PIPE_BUF, torn_records(PIPE_BUF, 2000));
    std::printf("two writers, record of %6d bytes: %ld torn of 4000\n", 131072, torn_records(131072, 2000));
}
