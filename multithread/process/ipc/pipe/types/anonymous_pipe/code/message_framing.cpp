// How mdd and mdproxy cut messages out of a pipe. A reader that calls read()
// gets the writer's pieces, not its messages. An fgets() loop that stops at the
// "\t\n\t\n" delimiter, like ProxyRead(), gets every message whole. Also shows
// why a FILE* on a pipe needs fflush().
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra code/message_framing.cpp -o /tmp/message_framing && /tmp/message_framing

#include <poll.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <string>

static const char delimiter[] = "\t\n\t\n";

// A json11-style message: no raw tab or newline inside the JSON, then the delimiter.
static std::string make_message(size_t json_size) {
    return "{\"d\":\"" + std::string(json_size - 8, 'x') + "\"}" + delimiter;
}

static void put(int fd, const std::string& s) {
    if (write(fd, s.data(), s.size()) != static_cast<ssize_t>(s.size()))
        _exit(1);
    usleep(50 * 1000);  // let the reader take this piece on its own
}

// Message 1 in three write() calls, messages 2 and 3 in one,
// message 4 bigger than the reader's 1024-byte buffer.
static void writer(int fd) {
    std::string first = make_message(40);
    put(fd, first.substr(0, 20));
    put(fd, first.substr(20, 20));
    put(fd, first.substr(40));
    put(fd, make_message(30) + make_message(50));
    put(fd, make_message(2000));
    _exit(0);
}

static pid_t start_writer(int& read_fd) {
    int fd[2];
    if (pipe(fd) != 0)
        _exit(1);
    pid_t pid = fork();
    if (pid == 0) {
        close(fd[0]);
        writer(fd[1]);
    }
    close(fd[1]);
    read_fd = fd[0];
    return pid;
}

int main() {
    char buf[1024];
    int fd;
    pid_t pid = start_writer(fd);
    std::printf("read() of up to 1024 bytes returned:");
    ssize_t n;
    while ((n = read(fd, buf, sizeof(buf))) > 0)
        std::printf(" %zd", n);
    std::printf("\n");
    close(fd);
    waitpid(pid, nullptr, 0);

    pid = start_writer(fd);
    FILE* in = fdopen(fd, "r");
    std::string message, pieces;
    std::printf("fgets() into 1024 bytes until the delimiter, like ProxyRead():\n");
    while (std::fgets(buf, sizeof(buf), in) != nullptr) {
        message += buf;
        pieces += (pieces.empty() ? "" : " + ") + std::to_string(std::strlen(buf));
        if (message.size() >= 4 && message.compare(message.size() - 4, 4, delimiter) == 0) {
            std::printf("  message of %zu bytes, from fgets() pieces of %s\n", message.size(), pieces.c_str());
            message.clear();
            pieces.clear();
        }
    }
    std::fclose(in);
    waitpid(pid, nullptr, 0);

    int p[2];
    if (pipe(p) != 0)
        return 1;
    FILE* out = fdopen(p[1], "w");
    std::fputs(make_message(40).c_str(), out);
    pollfd ready{p[0], POLLIN, 0};
    int got = poll(&ready, 1, 300);
    std::printf("fputs() without fflush(): the reader saw %s in 300 ms\n", got > 0 ? "data" : "nothing");
    std::fflush(out);
    std::printf("after fflush(): read() = %zd\n", read(p[0], buf, sizeof(buf)));
    std::fclose(out);
    close(p[0]);
}
