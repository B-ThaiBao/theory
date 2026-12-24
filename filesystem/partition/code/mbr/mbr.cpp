// Decode sector 0 of a disk (image file or block device) as an MBR: the disk signature at
// bytes 440-443, the four 16-byte partition entries from byte 446, and the 55 AA at 510.
#include <cstdint>
#include <cstdio>

static uint32_t le32(const uint8_t* p) {
    return p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24;
}

// CHS packs a 10-bit cylinder into 3 bytes: head, then sector (bits 0-5) with the two high
// cylinder bits (bits 6-7), then the low 8 cylinder bits.
static void chs(const uint8_t* c, char* out) {
    int head = c[0], sector = c[1] & 0x3f, cyl = (c[1] & 0xc0) << 2 | c[2];
    std::snprintf(out, 16, "%d/%d/%d", cyl, head, sector);
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <disk>\n", argv[0]);
        return 2;
    }
    std::FILE* f = std::fopen(argv[1], "rb");
    uint8_t s[512];
    if (!f || std::fread(s, 1, sizeof s, f) != sizeof s) {
        std::perror(argv[1]);
        return 1;
    }
    std::fclose(f);

    std::printf("signature 0x%08x (bytes 440-443), magic %02x %02x (bytes 510-511)\n", le32(s + 440), s[510], s[511]);
    std::printf("entry offset boot type chs_start   chs_end     lba_start  sectors\n");
    for (int i = 0; i < 4; i++) {
        const uint8_t* e = s + 446 + 16 * i;
        char first[16], last[16];
        chs(e + 1, first);
        chs(e + 5, last);
        std::printf("%-5d %-6d %02x   %02x   %-11s %-11s %-10u %u\n", i + 1, 446 + 16 * i, e[0], e[4], first, last,
                    le32(e + 8), le32(e + 12));
    }
    return 0;
}
