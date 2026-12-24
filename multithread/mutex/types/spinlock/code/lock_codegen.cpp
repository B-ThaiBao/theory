// Compile only, then read the machine code of three lock() bodies:
// the MDD SpinLock (verbatim), the plain TAS lock, and the TTAS lock that
// the MDD code was meant to be.
//
// Build and inspect:
//   g++ -std=c++17 -O2 -c code/lock_codegen.cpp -o /tmp/lock_codegen.o
//   objdump -d --no-show-raw-insn -C /tmp/lock_codegen.o

#include "mdd_spin_lock.h"
#include "spinlocks.h"

void LockMdd(SpinLock& lock) {
    lock.lock();
}

void LockTas(TasLock& lock) {
    lock.lock();
}

void LockTtas(TtasLock& lock) {
    lock.lock();
}
