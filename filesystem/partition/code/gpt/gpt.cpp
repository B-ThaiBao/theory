// Decode a GPT disk image: the primary header at LBA 1, the backup header at the last LBA, and
// the used entries of the partition entry array. Both CRC32 values are recomputed and checked.
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

static std::FILE* disk;

static uint64_t le(const uint8_t* p, int n) {
    uint64_t v = 0;
    for (int i = n - 1; i >= 0; i--) v = v << 8 | p[i];
    return v;
}

static std::vector<uint8_t> read_lba(uint64_t lba, size_t count) {
    std::vector<uint8_t> buf(512 * count);
    std::fseek(disk, long(lba * 512), SEEK_SET);
    if (std::fread(buf.data(), 1, buf.size(), disk) != buf.size()) buf.clear();
    return buf;
}

static uint32_t crc32(const uint8_t* p, size_t n) {
    uint32_t c = 0xffffffff;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = c >> 1 ^ (0xedb88320 & (0 - (c & 1)));
    }
    return ~c;
}

// The first three GUID fields are stored little-endian, the last two as plain bytes.
static void guid(const uint8_t* g, char* out) {
    std::snprintf(out, 37, "%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X", uint32_t(le(g, 4)),
                  unsigned(le(g + 4, 2)), unsigned(le(g + 6, 2)), g[8], g[9], g[10], g[11], g[12], g[13], g[14],
                  g[15]);
}

static void header(uint64_t lba, bool entries) {
    std::vector<uint8_t> h = read_lba(lba, 1);
    if (h.empty() || std::memcmp(h.data(), "EFI PART", 8) != 0) {
        std::printf("lba %llu: no GPT header\n", (unsigned long long)lba);
        return;
    }
    uint32_t size = uint32_t(le(&h[12], 4)), crc = uint32_t(le(&h[16], 4));
    std::vector<uint8_t> z(h.begin(), h.begin() + size);
    std::memset(&z[16], 0, 4);
    uint64_t array_lba = le(&h[72], 8);
    uint32_t count = uint32_t(le(&h[80], 4)), entry_size = uint32_t(le(&h[84], 4));
    std::vector<uint8_t> a = read_lba(array_lba, (size_t(count) * entry_size + 511) / 512);
    char disk_guid[37];
    guid(&h[56], disk_guid);
    std::printf("lba %llu: \"EFI PART\" revision 0x%08x header_size %u header_crc32 0x%08x (%s)\n",
                (unsigned long long)lba, uint32_t(le(&h[8], 4)), size, crc, crc32(z.data(), size) == crc ? "ok" : "bad");
    std::printf("  my_lba %llu alternate_lba %llu first_usable_lba %llu last_usable_lba %llu\n",
                (unsigned long long)le(&h[24], 8), (unsigned long long)le(&h[32], 8), (unsigned long long)le(&h[40], 8),
                (unsigned long long)le(&h[48], 8));
    std::printf("  disk_guid %s\n", disk_guid);
    std::printf("  entries at lba %llu: %u x %u bytes, array_crc32 0x%08x (%s)\n", (unsigned long long)array_lba, count,
                entry_size, uint32_t(le(&h[88], 4)),
                crc32(a.data(), size_t(count) * entry_size) == le(&h[88], 4) ? "ok" : "bad");
    if (!entries) return;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t* e = &a[size_t(i) * entry_size];
        if (le(e, 8) == 0 && le(e + 8, 8) == 0) continue;
        char type[37], name[37] = {};
        guid(e, type);
        for (int k = 0; k < 36 && e[56 + 2 * k]; k++) name[k] = char(e[56 + 2 * k]);
        std::printf("  entry %u: type %s first_lba %llu last_lba %llu name \"%s\"\n", i + 1, type,
                    (unsigned long long)le(e + 32, 8), (unsigned long long)le(e + 40, 8), name);
    }
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <disk image>\n", argv[0]);
        return 2;
    }
    disk = std::fopen(argv[1], "rb");
    if (!disk) {
        std::perror(argv[1]);
        return 1;
    }
    std::fseek(disk, 0, SEEK_END);
    uint64_t last = uint64_t(std::ftell(disk)) / 512 - 1;
    header(1, true);
    header(last, false);
    std::fclose(disk);
    return 0;
}
