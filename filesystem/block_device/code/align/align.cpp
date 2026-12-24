// Probe which reads a block device accepts. With O_DIRECT the offset and the length must be
// multiples of the logical sector size, and the buffer address must be suitably aligned.
// Without O_DIRECT the page cache absorbs any offset and length.
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

struct probe {
    long long offset;
    size_t length;
    size_t buffer_shift;
};

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <block device> [buffered]\n", argv[0]);
        return 2;
    }
    bool buffered = argc > 2;
    int fd = open(argv[1], O_RDONLY | (buffered ? 0 : O_DIRECT));
    if (fd < 0) {
        std::perror("open");
        return 1;
    }
    char* buf = static_cast<char*>(std::aligned_alloc(4096, 16384));
    const probe probes[] = {
        {0, 512, 0}, {512, 512, 0}, {4096, 4096, 0}, {100, 512, 0}, {0, 100, 0}, {0, 512, 1}, {0, 4096, 512},
    };
    for (const auto& p : probes) {
        ssize_t n = pread(fd, buf + p.buffer_shift, p.length, p.offset);
        std::printf("  offset=%-5lld length=%-5zu buffer=4096*k+%-4zu %s\n", p.offset, p.length, p.buffer_shift,
                    n < 0 ? std::strerror(errno) : "ok");
    }
    close(fd);
    return 0;
}
