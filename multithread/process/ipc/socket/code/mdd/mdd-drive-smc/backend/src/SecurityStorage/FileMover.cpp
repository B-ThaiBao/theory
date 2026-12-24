#include "FileMover.h"

#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace {

// Whether a directory entry is at `path`: the entry itself, so a link counts even when it points nowhere (a moved link is
// at `to` whatever it names). nullopt when that cannot be told.
std::optional<bool> isThere(const std::string &path)
{
    struct stat status {};
    if (lstat(path.c_str(), &status) == 0)
        return true;
    if (errno == ENOENT || errno == ENOTDIR)
        return false;
    return std::nullopt;
}

} // namespace

FileMover::FileMover(const std::vector<std::string> &command, std::chrono::milliseconds readyWithin)
{
    if (command.empty())
        return;
    // A socket, not pipes: send() with MSG_NOSIGNAL fails a write to a process that is gone, where a pipe would raise
    // SIGPIPE and end smc-be. Close-on-exec, so no other child smc-be starts keeps it open; the dup2s below clear it on
    // the copies the process gets.
    int ends[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, ends) != 0)
        return;

    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, ends[1], STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&actions, ends[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    std::vector<char *> argv;
    for (const auto &argument : command)
        argv.push_back(const_cast<char *>(argument.c_str()));
    argv.push_back(nullptr);
    pid_t pid = -1;
    const int spawned = posix_spawnp(&pid, argv[0], &actions, nullptr, argv.data(), environ);
    posix_spawn_file_actions_destroy(&actions);
    close(ends[1]);
    if (spawned != 0) {
        close(ends[0]);
        return;
    }
    socket_ = ends[0];
    pid_ = pid;
    // Started is not ready: sudo may refuse, or the script not run. Until "ready", no move is handed over.
    if (const auto first = readLine(readyWithin); !first || *first != "ready")
        stop(true);
}

FileMover::~FileMover()
{
    stop();
}

std::optional<int> FileMover::Move(const std::string &from, const std::string &to)
{
    if (socket_ < 0 || from.find('\0') != std::string::npos || to.find('\0') != std::string::npos)
        return std::nullopt;
    std::string request = from;
    request.push_back('\0');
    request += to;
    request.push_back('\0');
    for (size_t sent = 0; sent < request.size();) {
        const ssize_t count = send(socket_, request.data() + sent, request.size() - sent, MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0) {
            stop();
            return std::nullopt;
        }
        sent += static_cast<size_t>(count);
    }

    // The process has the move from here on: if it stops now, the file says whether the move was made
    const auto answer = readLine(std::nullopt);
    if (!answer || answer->empty() || answer->size() > 3 || answer->find_first_not_of("0123456789") != std::string::npos) {
        stop();
        return moveMadeOrNot(from, to);
    }
    return std::stoi(*answer);
}

std::optional<std::string> FileMover::readLine(std::optional<std::chrono::milliseconds> within)
{
    const auto deadline = std::chrono::steady_clock::now() + within.value_or(std::chrono::milliseconds(0));
    for (;;) {
        if (const auto newline = unread_.find('\n'); newline != std::string::npos) {
            std::string line = unread_.substr(0, newline);
            unread_.erase(0, newline + 1);
            return line;
        }
        if (within) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
            if (left.count() <= 0)
                return std::nullopt;
            pollfd ready{ socket_, POLLIN, 0 };
            const int polled = poll(&ready, 1, static_cast<int>(left.count()));
            if (polled < 0 && errno == EINTR)
                continue;
            if (polled <= 0)
                return std::nullopt;
        }
        char buffer[64];
        const ssize_t count = recv(socket_, buffer, sizeof buffer, 0);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return std::nullopt;
        unread_.append(buffer, static_cast<size_t>(count));
    }
}

// Checked once the process and every mv it started are done (they hold the socket until then). A file still at `from`
// is not moved again; it stays where it is for this sync. The entries themselves count, so a link (even one to nothing)
// is judged by where it is, not by what it names.
int FileMover::moveMadeOrNot(const std::string &from, const std::string &to)
{
    return isThere(from) == false && isThere(to) == true ? 0 : StoppedDuringMove;
}

// Closing the socket ends the process's loop at its next read; it is waited for, so it never lingers as a zombie.
void FileMover::stop(bool terminate)
{
    if (socket_ >= 0) {
        close(socket_);
        socket_ = -1;
    }
    if (pid_ > 0) {
        if (terminate)
            kill(pid_, SIGTERM); // one that never got ready may not be reading its stdin
        int status = 0;
        while (waitpid(pid_, &status, 0) < 0 && errno == EINTR) {
        }
        pid_ = -1;
    }
}
