// Two ways a parent and its child block each other through pipes, and the fix.
//   wait first: the parent calls waitpid() before reading the child's stdout.
//   write first: the parent writes all input to the child before reading any
//                output, while the child echoes everything back.
//   poll: the parent writes and reads in the same poll() loop.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra code/pipe_deadlock.cpp -o /tmp/pipe_deadlock && /tmp/pipe_deadlock

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <vector>

using clk = std::chrono::steady_clock;

static long ms_since(clk::time_point t0) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(clk::now() - t0).count();
}

static void make_pipe(int fd[2]) {
    if (pipe(fd) != 0)
        _exit(1);
}

static void wait_first() {
    const long output = 100 * 1024;
    int out[2];
    make_pipe(out);
    pid_t pid = fork();
    if (pid == 0) {
        close(out[0]);
        std::vector<char> buf(4096, 'o');
        for (long sent = 0; sent < output; sent += 4096)
            if (write(out[1], buf.data(), 4096) != 4096)
                _exit(1);
        _exit(0);
    }
    close(out[1]);

    auto t0 = clk::now();
    while (waitpid(pid, nullptr, WNOHANG) == 0 && ms_since(t0) < 1000)
        usleep(1000);
    int queued = 0;
    ioctl(out[0], FIONREAD, &queued);
    std::printf("wait first: child still running after %ld ms, %d of %ld bytes waiting in the pipe\n",
                ms_since(t0), queued, output);

    std::vector<char> buf(65536);
    long got = 0;
    ssize_t r;
    while ((r = read(out[0], buf.data(), buf.size())) > 0)
        got += r;
    waitpid(pid, nullptr, 0);
    std::printf("wait first, fixed by reading until EOF before waitpid(): got %ld bytes, child exited\n", got);
    close(out[0]);
}

// Starts a child that copies its input pipe to its output pipe, 4096 bytes at a time.
static pid_t start_echo(int in[2], int out[2]) {
    make_pipe(in);
    make_pipe(out);
    pid_t pid = fork();
    if (pid == 0) {
        close(in[1]);
        close(out[0]);
        char buf[4096];
        ssize_t r;
        while ((r = read(in[0], buf, sizeof(buf))) > 0)
            if (write(out[1], buf, r) != r)
                _exit(1);
        _exit(0);
    }
    close(in[0]);
    close(out[1]);
    fcntl(in[1], F_SETFL, O_NONBLOCK);
    return pid;
}

static void write_first(long total) {
    int in[2], out[2];
    pid_t pid = start_echo(in, out);
    std::vector<char> buf(4096, 'i');
    long sent = 0;
    while (sent < total) {
        ssize_t w = write(in[1], buf.data(), std::min<long>(buf.size(), total - sent));
        if (w > 0) {
            sent += w;
            continue;
        }
        pollfd p{in[1], POLLOUT, 0};
        if (poll(&p, 1, 1000) == 0)
            break;
    }
    std::printf("write first: wrote %ld of %ld bytes, then neither side moved for 1000 ms\n", sent, total);
    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
    close(in[1]);
    close(out[0]);
}

static void with_poll(long total) {
    int in[2], out[2];
    pid_t pid = start_echo(in, out);
    std::vector<char> wbuf(4096, 'i'), rbuf(65536);
    long sent = 0, got = 0;
    auto t0 = clk::now();
    while (got < total) {
        pollfd p[2] = {{sent < total ? in[1] : -1, POLLOUT, 0}, {out[0], POLLIN, 0}};
        poll(p, 2, 1000);
        if (p[0].revents & POLLOUT) {
            ssize_t w = write(in[1], wbuf.data(), std::min<long>(wbuf.size(), total - sent));
            if (w > 0)
                sent += w;
            if (sent == total)
                close(in[1]);
        }
        if (p[1].revents & (POLLIN | POLLHUP)) {
            ssize_t r = read(out[0], rbuf.data(), rbuf.size());
            if (r <= 0)
                break;
            got += r;
        }
    }
    waitpid(pid, nullptr, 0);
    std::printf("poll: sent %ld bytes and read %ld back in %ld ms\n", sent, got, ms_since(t0));
    close(out[0]);
}

int main() {
    signal(SIGPIPE, SIG_IGN);
    wait_first();
    write_first(1 << 20);
    with_poll(1 << 20);
}
