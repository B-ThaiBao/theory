// Walk this thread's robust list the way the kernel does at thread exit:
// get_robust_list returns the head that glibc registered with
// set_robust_list, each entry is the __list.__next field inside a held
// robust mutex, and entry + futex_offset is that mutex's lock word.
//
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread code/robust_list.cpp -o /tmp/robust_list
//   /tmp/robust_list

#include <linux/futex.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>

static pthread_mutex_t robustA;
static pthread_mutex_t robustB;
static pthread_mutex_t normal = PTHREAD_MUTEX_INITIALIZER;

static const char* Which(const void* lockWord) {
    if (lockWord == &robustA)
        return "robustA";
    if (lockWord == &robustB)
        return "robustB";
    if (lockWord == &normal)
        return "normal";
    return "?";
}

static void PrintList(const char* when) {
    robust_list_head* head = nullptr;
    size_t length = 0;
    syscall(SYS_get_robust_list, 0, &head, &length);

    std::printf("%s: head", when);
    const robust_list* entry = head->list.next;
    while (entry != &head->list) {
        const char* lockWord = reinterpret_cast<const char*>(entry) + head->futex_offset;
        std::printf(" -> %p (%s)", static_cast<const void*>(entry), Which(lockWord));
        entry = entry->next;
    }
    std::printf(" -> head\n");
}

static void InitRobust(pthread_mutex_t* mutex) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
    pthread_mutex_init(mutex, &attr);
    pthread_mutexattr_destroy(&attr);
}

int main() {
    InitRobust(&robustA);
    InitRobust(&robustB);

    robust_list_head* head = nullptr;
    size_t length = 0;
    syscall(SYS_get_robust_list, 0, &head, &length);
    const auto self = static_cast<uintptr_t>(pthread_self());
    std::printf("head = %p, length = %zu, head - pthread_self() = %ld\n",
            static_cast<void*>(head), length, static_cast<long>(reinterpret_cast<uintptr_t>(head) - self));
    std::printf("futex_offset = %ld, list_op_pending = %p\n",
            head->futex_offset, static_cast<void*>(head->list_op_pending));
    std::printf("&robustA = %p, &robustB = %p, &normal = %p\n",
            static_cast<void*>(&robustA), static_cast<void*>(&robustB), static_cast<void*>(&normal));

    PrintList("nothing held     ");
    pthread_mutex_lock(&robustA);
    pthread_mutex_lock(&normal);
    pthread_mutex_lock(&robustB);
    PrintList("A, normal, B held");
    pthread_mutex_unlock(&robustA);
    PrintList("A unlocked       ");
    pthread_mutex_unlock(&robustB);
    pthread_mutex_unlock(&normal);
    PrintList("all unlocked     ");
}
