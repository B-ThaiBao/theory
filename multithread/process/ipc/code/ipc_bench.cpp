// Round-trip latency and throughput between a parent and its child over
// pipe (default 64 KiB and enlarged to 1 MiB), Unix domain socket, TCP on
// 127.0.0.1, and shared memory with POSIX semaphores.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread code/ipc_bench.cpp -o /tmp/ipc_bench && /tmp/ipc_bench

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <semaphore.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using clk = std::chrono::steady_clock;

constexpr int rounds = 100000;
constexpr size_t msg_size = 64;
constexpr size_t chunk = 64 * 1024;
constexpr long total_bytes = 1L << 30;

static void read_full(int fd, char* p, size_t n) {
    while (n > 0) {
        ssize_t r = read(fd, p, n);
        if (r <= 0)
            _exit(1);
        p += r;
        n -= r;
    }
}

static void write_full(int fd, const char* p, size_t n) {
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w <= 0)
            _exit(1);
        p += w;
        n -= w;
    }
}

// Opens a connected pair of descriptors for one kind of channel:
// to_child[1] -> to_child[0] and to_parent[1] -> to_parent[0].
static void open_channel(const std::string& kind, int to_child[2], int to_parent[2]) {
    if (kind == "pipe" || kind == "pipe_1m") {
        if (pipe(to_child) != 0 || pipe(to_parent) != 0)
            _exit(1);
        if (kind == "pipe_1m") {
            fcntl(to_child[1], F_SETPIPE_SZ, 1 << 20);
            fcntl(to_parent[1], F_SETPIPE_SZ, 1 << 20);
        }
    } else if (kind == "unix") {
        int sv[2];
        socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        to_child[1] = sv[0];
        to_parent[0] = sv[0];
        to_child[0] = sv[1];
        to_parent[1] = sv[1];
    } else {
        int srv = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        bind(srv, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        listen(srv, 1);
        socklen_t len = sizeof(addr);
        getsockname(srv, reinterpret_cast<sockaddr*>(&addr), &len);
        int cli = socket(AF_INET, SOCK_STREAM, 0);
        connect(cli, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
        int acc = accept(srv, nullptr, nullptr);
        close(srv);
        int one = 1;
        setsockopt(cli, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        setsockopt(acc, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        to_child[1] = cli;
        to_parent[0] = cli;
        to_child[0] = acc;
        to_parent[1] = acc;
    }
}

static void bench_fd(const std::string& kind) {
    int to_child[2], to_parent[2];
    open_channel(kind, to_child, to_parent);
    std::vector<char> msg(msg_size, 'p');
    std::vector<char> buf(chunk, 'd');

    pid_t pid = fork();
    if (pid == 0) {
        for (int i = 0; i < rounds; ++i) {
            read_full(to_child[0], msg.data(), msg_size);
            write_full(to_parent[1], msg.data(), msg_size);
        }
        for (long sent = 0; sent < total_bytes; sent += chunk)
            write_full(to_parent[1], buf.data(), chunk);
        _exit(0);
    }

    auto t0 = clk::now();
    for (int i = 0; i < rounds; ++i) {
        write_full(to_child[1], msg.data(), msg_size);
        read_full(to_parent[0], msg.data(), msg_size);
    }
    double rtt_us = std::chrono::duration<double, std::micro>(clk::now() - t0).count() / rounds;

    auto t1 = clk::now();
    for (long got = 0; got < total_bytes; got += chunk)
        read_full(to_parent[0], buf.data(), chunk);
    double secs = std::chrono::duration<double>(clk::now() - t1).count();
    waitpid(pid, nullptr, 0);
    std::printf("%-7s round trip %6.2f us, throughput %6.2f GiB/s\n", kind.c_str(), rtt_us,
                total_bytes / secs / (1L << 30));
}

// Shared memory: one 64-byte mailbox for ping-pong, and two 64 KiB slots used
// as a bounded buffer (semaphores "free" and "full") for the bulk transfer.
struct shared_area {
    sem_t ping, pong, free_slots, full_slots;
    char msg[msg_size];
    char slot[2][chunk];
};

static void bench_shm() {
    auto* s = static_cast<shared_area*>(mmap(nullptr, sizeof(shared_area), PROT_READ | PROT_WRITE,
                                             MAP_SHARED | MAP_ANONYMOUS, -1, 0));
    sem_init(&s->ping, 1, 0);
    sem_init(&s->pong, 1, 0);
    sem_init(&s->free_slots, 1, 2);
    sem_init(&s->full_slots, 1, 0);
    std::vector<char> buf(chunk, 'd');

    pid_t pid = fork();
    if (pid == 0) {
        for (int i = 0; i < rounds; ++i) {
            sem_wait(&s->ping);
            s->msg[0]++;
            sem_post(&s->pong);
        }
        long i = 0;
        for (long sent = 0; sent < total_bytes; sent += chunk, ++i) {
            sem_wait(&s->free_slots);
            std::memcpy(s->slot[i % 2], buf.data(), chunk);
            sem_post(&s->full_slots);
        }
        _exit(0);
    }

    auto t0 = clk::now();
    for (int i = 0; i < rounds; ++i) {
        s->msg[0]++;
        sem_post(&s->ping);
        sem_wait(&s->pong);
    }
    double rtt_us = std::chrono::duration<double, std::micro>(clk::now() - t0).count() / rounds;

    auto t1 = clk::now();
    long i = 0;
    for (long got = 0; got < total_bytes; got += chunk, ++i) {
        sem_wait(&s->full_slots);
        std::memcpy(buf.data(), s->slot[i % 2], chunk);
        sem_post(&s->free_slots);
    }
    double secs = std::chrono::duration<double>(clk::now() - t1).count();
    waitpid(pid, nullptr, 0);
    std::printf("%-7s round trip %6.2f us, throughput %6.2f GiB/s\n", "shm", rtt_us,
                total_bytes / secs / (1L << 30));
}

int main() {
    bench_fd("pipe");
    bench_fd("pipe_1m");
    bench_fd("unix");
    bench_fd("tcp");
    bench_shm();
}
