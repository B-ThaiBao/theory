// RSS counts a shared page in full in every process that maps it. PSS
// splits the page between them. libc's code is mapped by almost every
// process, so its PSS is a small fraction of its RSS.
//
// Build and run:
//   g++ -std=c++17 -O0 code/share.cpp -o /tmp/share && /tmp/share

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>

int main() {
    std::ifstream f("/proc/self/smaps");
    std::string line;
    bool libc_text = false;
    while (std::getline(f, line)) {
        const char c = line.empty() ? ' ' : line[0];
        const bool header = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (header) {
            libc_text = line.find(" r-xp ") != std::string::npos &&
                        line.find("libc.so.6") != std::string::npos;
            continue;
        }
        if (!libc_text)
            continue;
        std::istringstream in(line);
        std::string key;
        long kib = 0;
        in >> key >> kib;
        if (key == "Size:" || key == "Rss:" || key == "Pss:" || key == "Shared_Clean:")
            std::printf("libc code %-14s %5ld KiB\n", key.c_str(), kib);
    }
}
