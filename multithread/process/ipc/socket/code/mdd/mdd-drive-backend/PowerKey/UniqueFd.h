#pragma once

#include <unistd.h>

#include <utility>

namespace mdd::powerkey {

/* Owns one file descriptor. Closing is the one way a lease on a logind inhibitor, an evdev node or
 * an inotify watch is released, so it has exactly one owner. */
class UniqueFd {
public:
    UniqueFd() = default;
    explicit UniqueFd(int fd) :
            _fd(fd) {}
    UniqueFd(const UniqueFd &) = delete;
    UniqueFd &operator=(const UniqueFd &) = delete;
    UniqueFd(UniqueFd &&other) noexcept :
            _fd(other.Release()) {}
    UniqueFd &operator=(UniqueFd &&other) noexcept {
        if (this != &other)
            Reset(other.Release());
        return *this;
    }
    ~UniqueFd() { Reset(); }

    int Get() const { return _fd; }
    bool Valid() const { return _fd >= 0; }
    int Release() { return std::exchange(_fd, -1); }
    void Reset(int fd = -1) {
        if (_fd >= 0)
            ::close(_fd);
        _fd = fd;
    }

private:
    int _fd = -1;
};

} // namespace mdd::powerkey
