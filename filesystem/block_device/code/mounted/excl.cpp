// Open a block device for writing, with and without O_EXCL. A mounted filesystem holds the
// device exclusively, so O_EXCL fails with EBUSY; a plain open still succeeds.
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

static void try_open(const char* dev, int flags, const char* label) {
    int fd = open(dev, flags);
    std::printf("  open(%s) -> %s\n", label, fd < 0 ? std::strerror(errno) : "ok");
    if (fd >= 0) close(fd);
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <block device>\n", argv[0]);
        return 2;
    }
    try_open(argv[1], O_RDWR, "O_RDWR");
    try_open(argv[1], O_RDWR | O_EXCL, "O_RDWR | O_EXCL");
    return 0;
}
