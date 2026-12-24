// What pipe() and pipe2() create, seen from user space: two new descriptors
// (the lowest free numbers), two open files with their own flags, and one pipe
// inode. Also what a child shares with its parent after fork(), and how pipe()
// fails when the descriptor table is full.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra code/pipe_call.cpp -o /tmp/pipe_call && /tmp/pipe_call

#include <errno.h>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <string>

static std::string describe(int fd) {
    char link[64] = {};
    if (readlink(("/proc/self/fd/" + std::to_string(fd)).c_str(), link, sizeof(link) - 1) < 0)
        return "?";
    int fl = fcntl(fd, F_GETFL);
    std::string s = std::to_string(fd) + " -> " + link + ", ";
    s += (fl & O_ACCMODE) == O_RDONLY ? "O_RDONLY" : "O_WRONLY";
    if (fl & O_NONBLOCK)
        s += " | O_NONBLOCK";
    if (fl & O_DIRECT)
        s += " | O_DIRECT";
    if (fcntl(fd, F_GETFD) & FD_CLOEXEC)
        s += ", FD_CLOEXEC";
    return s;
}

static void fill_descriptor_table() {
    for (int fd = 3; fd < 1024; ++fd)
        close(fd);
    rlimit limit{16, 16};
    setrlimit(RLIMIT_NOFILE, &limit);
    int fd[2], pipes = 0;
    while (pipe(fd) == 0)
        ++pipes;
    int err = errno;
    int next = open("/dev/null", O_RDONLY);
    std::printf("RLIMIT_NOFILE = 16 with fds 0-2 open: %d pipes, then pipe() = -1 (%s), and open() still gets fd %d\n",
                pipes, std::strerror(err), next);
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);

    int a[2];
    if (pipe(a) != 0)
        return 1;
    std::printf("pipe():  fd[0] = %s\n", describe(a[0]).c_str());
    std::printf("         fd[1] = %s\n", describe(a[1]).c_str());

    int b[2];
    if (pipe2(b, O_CLOEXEC | O_NONBLOCK | O_DIRECT) != 0)
        return 1;
    std::printf("pipe2(O_CLOEXEC | O_NONBLOCK | O_DIRECT):\n");
    std::printf("         fd[0] = %s\n", describe(b[0]).c_str());
    std::printf("         fd[1] = %s\n", describe(b[1]).c_str());

    struct stat st;
    fstat(a[0], &st);
    std::printf("fstat(fd[0]): file type %s\n", S_ISFIFO(st.st_mode) ? "FIFO" : "other");

    close(a[0]);
    int c[2];
    if (pipe(c) != 0)
        return 1;
    std::printf("after close(%d), pipe() returns %d and %d\n", a[0], c[0], c[1]);

    if (fork() == 0) {
        fcntl(c[0], F_SETFL, fcntl(c[0], F_GETFL) | O_NONBLOCK);
        fcntl(c[1], F_SETFD, FD_CLOEXEC);
        _exit(0);
    }
    wait(nullptr);
    std::printf("child set O_NONBLOCK on fd %d and FD_CLOEXEC on fd %d; the parent now sees O_NONBLOCK %s, FD_CLOEXEC %s\n",
                c[0], c[1], (fcntl(c[0], F_GETFL) & O_NONBLOCK) ? "set" : "not set",
                (fcntl(c[1], F_GETFD) & FD_CLOEXEC) ? "set" : "not set");

    if (fork() == 0) {
        fill_descriptor_table();
        _exit(0);
    }
    wait(nullptr);
}
