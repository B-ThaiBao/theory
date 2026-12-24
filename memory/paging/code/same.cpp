// Two processes alive at the same time use the same virtual address for a
// global variable, yet each one reads its own value: each process has its
// own page table, so the same address lands on different physical pages.
//
// Build and run (ASLR off so both processes get the same address):
//   g++ -std=c++17 -O0 code/same.cpp -o /tmp/same
//   setarch -R /tmp/same 111 & setarch -R /tmp/same 222 & wait

#include <unistd.h>

#include <cstdio>
#include <cstdlib>

int value = 0;

int main(int argc, char **argv) {
    value = argc > 1 ? std::atoi(argv[1]) : 1;
    sleep(1); // both processes are alive at the same time
    std::printf("&value = %p, value = %d\n", static_cast<void *>(&value), value);
}
