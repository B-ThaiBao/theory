// A string literal lives in .rodata, mapped r--p. Its page table entry has
// no write bit, so the MMU stops the write and the process gets SIGSEGV.
//
// Build and run:
//   g++ -std=c++17 -O0 code/literal.cpp -o /tmp/literal && /tmp/literal; echo "exit code: $?"

#include <cstdio>

int main() {
    char *s = const_cast<char *>("hello"); // the literal lives in .rodata (r--p)
    std::printf("before write: %s\n", s);
    std::fflush(stdout);
    s[0] = 'H'; // the page table entry says read-only
    std::printf("after write: %s\n", s);
}
