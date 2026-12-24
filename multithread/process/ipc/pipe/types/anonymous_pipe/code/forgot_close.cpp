// What happens when a process keeps a pipe end it does not use.
//   reader side: the child keeps its copy of the write end, so it never sees EOF.
//   writer side: the parent keeps its copy of the read end, so it never gets
//                EPIPE, and a blocking write would wait forever once the pipe is full.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra code/forgot_close.cpp -o /tmp/forgot_close && /tmp/forgot_close

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

using clk = std::chrono::steady_clock;

static long ms_since(clk::time_point t0) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(clk::now() - t0).count();
}

// The child reads until EOF. Returns how long the parent waited for it to
// exit, or -1 if it was still blocked in read() after one second.
static long reader_case(bool child_closes_write_end) {
    int fd[2];
    if (pipe(fd) != 0)
        _exit(1);
    pid_t pid = fork();
    if (pid == 0) {
        if (child_closes_write_end)
            close(fd[1]);
        char buf[64];
        while (read(fd[0], buf, sizeof(buf)) > 0) {
        }
        _exit(0);
    }
    close(fd[0]);
    if (write(fd[1], "hello", 5) != 5)
        _exit(1);
    close(fd[1]);

    auto t0 = clk::now();
    while (waitpid(pid, nullptr, WNOHANG) == 0) {
        if (ms_since(t0) > 1000) {
            kill(pid, SIGKILL);
            waitpid(pid, nullptr, 0);
            return -1;
        }
        usleep(1000);
    }
    return ms_since(t0);
}

// The child exits at once without reading. The parent then writes.
static void writer_case(bool parent_closes_read_end) {
    int fd[2];
    if (pipe(fd) != 0)
        _exit(1);
    pid_t pid = fork();
    if (pid == 0)
        _exit(0);
    waitpid(pid, nullptr, 0);

    if (parent_closes_read_end)
        close(fd[0]);
    fcntl(fd[1], F_SETFL, O_NONBLOCK);
    std::vector<char> buf(4096, 'x');
    long total = 0;
    ssize_t w;
    while ((w = write(fd[1], buf.data(), buf.size())) > 0)
        total += w;
    std::printf("writer %s the read end: wrote %ld bytes, then write() = -1 (%s)\n",
                parent_closes_read_end ? "closed" : "kept", total, std::strerror(errno));
    close(fd[1]);
    if (!parent_closes_read_end)
        close(fd[0]);
}

int main() {
    signal(SIGPIPE, SIG_IGN);

    long kept = reader_case(false);
    long closed = reader_case(true);
    std::printf("reader kept the write end: %s\n",
                kept < 0 ? "still blocked in read() after 1000 ms, no EOF" : "exited");
    std::printf("reader closed the write end: saw EOF and exited after %ld ms\n", closed);

    writer_case(false);
    writer_case(true);
}
