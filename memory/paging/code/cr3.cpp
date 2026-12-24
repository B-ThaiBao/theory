// CR3 holds the physical address of the top page table. Only the kernel may
// read or write it: from user space the instruction faults and the process
// gets SIGSEGV.
//
// Build and run:
//   g++ -std=c++17 -O0 code/cr3.cpp -o /tmp/cr3 && /tmp/cr3; echo "exit code: $?"

#include <cstdint>
#include <cstdio>

int main() {
    std::printf("reading CR3 from user space...\n");
    std::fflush(stdout);
    uint64_t v = 0;
    asm volatile("mov %%cr3, %0" : "=r"(v)); // privileged instruction
    std::printf("CR3 = %#lx\n", v);
}
