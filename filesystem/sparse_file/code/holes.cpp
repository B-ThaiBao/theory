// Print where a file holds data, using lseek(SEEK_DATA) and lseek(SEEK_HOLE): the same walk as
// mdd FindDataWithHoles. Ranges are 512-byte sectors, first and last inclusive, as mdd prints them.
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <file or block device>\n", argv[0]);
        return 2;
    }
    int fd = open(argv[1], O_RDONLY);
    if (fd < 0) {
        std::perror("open");
        return 1;
    }
    struct stat st;
    fstat(fd, &st);
    off_t size = lseek(fd, 0, SEEK_END);
    std::printf("size=%lld st_blocks=%lld ", static_cast<long long>(size), static_cast<long long>(st.st_blocks));

    std::string ranges;
    for (off_t pos = 0; pos < size;) {
        off_t data = lseek(fd, pos, SEEK_DATA);
        if (data < 0 && errno == ENXIO) break;  // no data at or after pos
        if (data < 0) {
            std::printf("lseek(SEEK_DATA): %s\n", std::strerror(errno));
            return 1;
        }
        off_t hole = lseek(fd, data, SEEK_HOLE);
        if (!ranges.empty()) ranges += ",";
        ranges += "[" + std::to_string(data / 512) + "," + std::to_string((hole + 511) / 512 - 1) + "]";
        pos = hole;
    }
    std::printf("data=[%s]\n", ranges.c_str());
    close(fd);
    return 0;
}
