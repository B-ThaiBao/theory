#pragma once
// FD-8523: moves files through one process that runs for a whole sync pass (move_files.sh, as root through sudo), not
// through a `sudo bash move.sh` per file: sudo alone takes about 50 ms on the A80R, 40 s of a pass that moves 676 files.
// mv still does each move, so a moved file keeps its times and its streams as before.
//
// The process first says "ready" on its stdout. Then each move is written to its stdin as two NUL-terminated paths, and
// its stdout answers one line per move: mv's exit status. The process ends when its stdin closes (this object goes).

#include <chrono>
#include <optional>
#include <string>
#include <sys/types.h>
#include <vector>

class FileMover {
public:
    // command: the program and its arguments, run with stdin and stdout on a socket to this object, stderr to
    // /dev/null. Usable() once it said "ready" within readyWithin: a sudo that refused, or a script that could not
    // run, takes no move, so every file can move some other way.
    explicit FileMover(const std::vector<std::string> &command,
                       std::chrono::milliseconds readyWithin = std::chrono::seconds(10));
    ~FileMover();
    FileMover(const FileMover &) = delete;
    FileMover &operator=(const FileMover &) = delete;

    // Move's answer when the process stopped (or answered something else) after it took this move, and the file is not
    // at `to` alone: it may not have moved. Do not move it again.
    static constexpr int StoppedDuringMove = -1;

    // Whether the process is ready and has answered every move so far.
    bool Usable() const { return socket_ >= 0; }
    // mv's exit status for this move (0: moved), or StoppedDuringMove. nullopt when the process was gone before it took
    // this move, which can then be made some other way. Once the process stops it is never used again; a move it was
    // making counts as made (0) when the file's entry is at `to` and no longer at `from`. The process's mv holds the
    // socket open until it is done (move_files.sh), so that is only looked at once no mv still runs.
    std::optional<int> Move(const std::string &from, const std::string &to);

private:
    // The next line the process writes, without its newline; nullopt at its end, or when `within` passes first.
    std::optional<std::string> readLine(std::optional<std::chrono::milliseconds> within);
    // Closes the socket (the process's loop ends at its next read) and waits for the process; terminate: asks it to
    // stop first, for one that never got ready.
    void stop(bool terminate = false);
    // After the process stopped during a move: 0 when it was made, else StoppedDuringMove.
    static int moveMadeOrNot(const std::string &from, const std::string &to);

    int socket_ = -1;
    pid_t pid_ = -1;
    std::string unread_; // what the process wrote past the last line read
};
