// Pipe modes on Linux: packet mode (O_DIRECT, set by pipe2 or fcntl) next to
// the default byte stream, and resizing a pipe with F_SETPIPE_SZ.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra code/pipe_modes.cpp -o /tmp/pipe_modes && /tmp/pipe_modes

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

static void open_pipe(int fd[2], int flags) {
    if (pipe2(fd, flags | O_NONBLOCK) != 0) {
        std::perror("pipe2");
        _exit(1);
    }
}

static void close_pipe(int fd[2]) {
    close(fd[0]);
    close(fd[1]);
}

static void put(int fd, size_t n) {
    std::vector<char> buf(n, 'x');
    if (write(fd, buf.data(), n) != static_cast<ssize_t>(n))
        _exit(1);
}

static std::string drain(int fd, size_t chunk) {
    std::vector<char> buf(chunk);
    std::string out;
    ssize_t r;
    while ((r = read(fd, buf.data(), chunk)) > 0)
        out += " " + std::to_string(r);
    return out;
}

static void three_writes(const char* name, int flags) {
    int fd[2];
    open_pipe(fd, flags);
    put(fd[1], 100);
    put(fd[1], 200);
    put(fd[1], 300);
    std::printf("%-6s: writes of 100, 200, 300 bytes; reads of up to 4096 return%s\n", name,
                drain(fd[0], 4096).c_str());
    close_pipe(fd);
}

static long writes_until_full(int flags, size_t size) {
    int fd[2];
    open_pipe(fd, flags);
    std::vector<char> buf(size, 'x');
    long n = 0;
    while (write(fd[1], buf.data(), size) == static_cast<ssize_t>(size))
        ++n;
    close_pipe(fd);
    return n;
}

static void packet_edges() {
    int fd[2];
    open_pipe(fd, O_DIRECT);
    put(fd[1], 5000);
    std::printf("packet: one write of 5000 bytes; reads of up to 8192 return%s\n",
                drain(fd[0], 8192).c_str());

    put(fd[1], 300);
    char buf[100];
    ssize_t first = read(fd[0], buf, sizeof(buf));
    ssize_t second = read(fd[0], buf, sizeof(buf));
    std::printf("packet: write 300 bytes, read 100 -> %zd, read again -> %zd (%s)\n", first, second,
                second < 0 ? std::strerror(errno) : "data");
    close_pipe(fd);
}

static void set_packet(int fd) {
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_DIRECT);
}

static void packet_by_fcntl() {
    int fd[2];
    open_pipe(fd, 0);
    set_packet(fd[1]);
    put(fd[1], 100);
    put(fd[1], 200);
    put(fd[1], 300);
    std::printf("packet set by fcntl() on an existing pipe: reads return%s\n", drain(fd[0], 4096).c_str());
    close_pipe(fd);

    char dir[] = "/tmp/pipe_modes_XXXXXX";
    if (!mkdtemp(dir))
        _exit(1);
    std::string path = std::string(dir) + "/demo.fifo";
    mkfifo(path.c_str(), 0600);
    int bad = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_DIRECT);
    std::printf("packet on a FIFO: open() with O_DIRECT -> %d (%s)\n", bad, std::strerror(errno));
    int r = open(path.c_str(), O_RDONLY | O_NONBLOCK);
    int w = open(path.c_str(), O_WRONLY | O_NONBLOCK);
    set_packet(w);
    put(w, 100);
    put(w, 200);
    put(w, 300);
    std::printf("packet on a FIFO: fcntl() on the write end after open(), reads return%s\n", drain(r, 4096).c_str());
    close(r);
    close(w);
    unlink(path.c_str());
    rmdir(dir);
}

static void resize() {
    std::ifstream max_file("/proc/sys/fs/pipe-max-size");
    long max_size = 0;
    max_file >> max_size;

    int fd[2];
    open_pipe(fd, 0);
    std::printf("size: default %d, /proc/sys/fs/pipe-max-size %ld\n", fcntl(fd[1], F_GETPIPE_SZ), max_size);
    std::printf("size: set 1 byte -> %d\n", fcntl(fd[1], F_SETPIPE_SZ, 1));
    std::printf("size: set 1 MiB -> %d\n", fcntl(fd[1], F_SETPIPE_SZ, 1 << 20));
    int r = fcntl(fd[1], F_SETPIPE_SZ, (1 << 20) + 1);
    std::printf("size: set 1 MiB + 1 byte as a normal user -> %d (%s)\n", r, std::strerror(errno));
    close_pipe(fd);

    open_pipe(fd, 0);
    put(fd[1], 65536);
    r = fcntl(fd[1], F_SETPIPE_SZ, 4096);
    std::printf("size: shrink a full 64 KiB pipe to 4096 -> %d (%s)\n", r, std::strerror(errno));
    close_pipe(fd);
}

int main() {
    three_writes("stream", 0);
    three_writes("packet", O_DIRECT);
    std::printf("1-byte writes that fit: stream %ld, packet %ld\n", writes_until_full(0, 1),
                writes_until_full(O_DIRECT, 1));
    packet_edges();
    packet_by_fcntl();
    resize();
}
