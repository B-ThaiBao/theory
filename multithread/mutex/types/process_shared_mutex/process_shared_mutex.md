# Mutex dùng chung giữa process (process-shared mutex)

> Note này đọc sau [mutex.md](../../mutex.md), nơi giải thích futex word và cách glibc lock, unlock, và [shared_memory.md](../../../process/ipc/shared_memory/shared_memory.md), nơi giải thích cách hai process cùng map một vùng nhớ. Điều đáng ngạc nhiên nhất: quên thuộc tính `PTHREAD_PROCESS_SHARED` không làm mutex chậm đi mà làm nó hỏng. Trong 250 lần chạy một counter dùng chung giữa hai process với mutex thiếu thuộc tính này, không lần nào ra đúng: 190 lần glibc gọi `abort()`, 60 lần một process ngủ mãi (mục 5.2).
>
> Mọi số đo trong note là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` với libstdc++ 11, x86-64, CPU Intel Core Ultra 7 165H. Lab đo thời gian ghi điều kiện đo trong khối Output của nó. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output.

## 1. Ý chính cần nắm

**Mutex dùng chung giữa process** (process-shared mutex) là một `pthread_mutex_t` khởi tạo với thuộc tính `PTHREAD_PROCESS_SHARED` và đặt trong vùng nhớ mà nhiều process cùng map. Mutex này không có tên. Process con thấy nó qua vùng nhớ thừa hưởng từ `fork()`. Process không họ hàng (unrelated process) thấy nó qua một file descriptor nhận từ process khác.

> Shared memory làm cho hai process thấy cùng 40 byte của mutex. Thuộc tính `PTHREAD_PROCESS_SHARED` làm cho glibc và kernel xử lý mutex như một đối tượng của nhiều process. Thiếu một trong hai thì mutex hỏng.

Ba điều quan trọng nhất:

- **Là gì**: vẫn là mutex POSIX, vẫn gọi `pthread_mutex_lock()` và `pthread_mutex_unlock()`, chỉ khác một thuộc tính lúc init. glibc ghi thuộc tính đó thành bit 128 của trường `__kind` (mục 4). C++ chuẩn không có loại mutex này (mục 3.1). Trên Windows, vai trò tương ứng là mutex object không tên, đưa cho process khác bằng thừa hưởng handle hay `DuplicateHandle()` (mục 10).
- **Để làm gì**: cho nhiều process cùng sửa một cấu trúc dữ liệu trong shared memory, như các thread trong một process. Apache httpd dùng nó để các process con lần lượt nhận kết nối (mục 11).
- **Vì sao phải bật tường minh**: mặc định, glibc và kernel tối ưu cho trường hợp mọi bên ở cùng một process. Kernel chỉ ghép `FUTEX_WAKE` với `FUTEX_WAIT` của cùng address space, nên process này không đánh thức được thread đang chờ ở process kia (mục 4.1). glibc lock mutex mặc định trong process một thread bằng một lệnh ghi thường, nên hai process một thread cùng vào được critical section (mục 4.2).

## 2. Định nghĩa

Mutex dùng chung giữa process cần đủ hai điều kiện:

1. **Mutex nằm trong vùng nhớ mà mọi process cùng map.** Vùng nhớ đó là các page của một file mà page table của mỗi process đều trỏ tới (mục 2.1 của [shared_memory.md](../../../process/ipc/shared_memory/shared_memory.md)). Với `mmap(MAP_SHARED | MAP_ANONYMOUS)`, `shm_open()` hay `memfd_create()`, file đó nằm trong shmem, phần cài đặt tmpfs của kernel (mục 2.2 của shared_memory.md). Mutex là biến global, nằm trên heap hay trên stack thì không đủ. Sau `fork()`, mỗi process chạy trong vùng nhớ riêng, và lệnh ghi của process này không ảnh hưởng process kia ([fork(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/fork.2.html#description), mục 5.1 của [process.md](../../../process/process.md)). Bật `PTHREAD_PROCESS_SHARED` không biến một biến global, heap hay stack thành vùng nhớ dùng chung.
2. **Mutex được init đúng một lần với thuộc tính `PTHREAD_PROCESS_SHARED`.** POSIX định nghĩa rằng thuộc tính này cho *"any thread that has access to the memory where the mutex is allocated"* thao tác trên mutex. Điều đó đúng *"even if the mutex is allocated in memory that is shared by multiple processes"* ([POSIX `pthread_mutexattr_getpshared()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutexattr_getpshared.html#tag_16_444_03)). Giá trị mặc định là `PTHREAD_PROCESS_PRIVATE`: mutex chỉ dùng chung giữa các thread của process đã init nó ([pthread_mutexattr_setpshared(3)](https://manpages.ubuntu.com/manpages/jammy/en/man3/pthread_mutexattr_setpshared.3.html#description)).

Toàn bộ trạng thái của mutex nằm trong 40 byte đó (mục 4). `__lock` là futex word với ba giá trị 0, 1, 2 (mục 3.1 của [mutex.md](../../mutex.md)). `__owner` là TID của thread đang giữ. `__kind` là kiểu mutex và các bit thuộc tính. Kernel chỉ giữ hàng đợi các thread đang ngủ chờ mutex, và tìm hàng đợi đó bằng một key tính từ địa chỉ của `__lock` (mục 4.1). Hình dưới lấy từ lab ở mục 3.4, nơi process `serve` tạo mutex trong một memfd rồi gửi fd cho process `join`. Hai process map cùng page ở hai địa chỉ ảo khác nhau và cùng thấy 40 byte của mutex. Kernel tìm hàng đợi của mutex theo inode và vị trí trong file, không theo địa chỉ ảo (mục 4.1).

<p align="center">
  <img src="images/two_mappings.svg" alt="Process serve và process join map page 0 của memfd inode 6216 ở hai địa chỉ ảo khác nhau; mutex 40 byte nằm đầu page; kernel tìm hàng đợi futex theo key gồm i_sequence của inode, page và offset">
</p>

Mutex này không có tên. Các process tìm ra vùng nhớ chứa nó bằng một trong ba cách:

<div align="center">

| Cách tìm vùng nhớ | Quan hệ giữa các process | Mục |
|:---|:---|:---|
| Thừa hưởng mapping `MAP_SHARED` qua `fork()` | Cha con | 3.3 |
| Nhận fd của một memfd qua Unix socket (`SCM_RIGHTS`) | Không họ hàng | 3.4 |
| Mở theo tên: `shm_open()`, đường dẫn file | Không họ hàng | [named_mutex.md](../named_mutex/named_mutex.md) |

</div>

Cách thứ ba thêm một cái tên, và cái tên kéo theo các vấn đề riêng: ai init mutex, ai xóa tên, object sống lâu hơn process. Đó là chủ đề của [named_mutex.md](../named_mutex/named_mutex.md).

POSIX cho phép mỗi process map vùng nhớ ở một địa chỉ khác, nhưng cấm dùng bản sao của mutex. Với `PTHREAD_PROCESS_SHARED`, process được dùng mutex qua một mapping khác, ở địa chỉ khác với địa chỉ lúc init. Lock, unlock hay destroy qua một bản sao của mutex thì là undefined ([System Interfaces mục 2.9.9](https://pubs.opengroup.org/onlinepubs/9699919799/functions/V2_chap02.html#tag_15_09_09)). Ví dụ `memcpy()` mutex sang chỗ khác rồi lock bản sao là undefined behavior, kể cả khi đã bật thuộc tính.

## 3. Khởi tạo

### 3.1. C++ chuẩn

C++ chuẩn không có mutex dùng chung giữa process. Không type nào trong `<mutex>` nhận thuộc tính lúc init. libstdc++ init `std::mutex` bằng `__GTHREAD_MUTEX_INIT` ([`std_mutex.h`, dòng 57-91](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h#L57-L91)), và trên Linux macro này là `PTHREAD_MUTEX_INITIALIZER` ([`gthr-posix.h`, dòng 59](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libgcc/gthr-posix.h#L59)), tức thuộc tính mặc định. Lab ở mục 4 đọc được `__kind` bằng 0 của một `std::mutex`. Vì vậy, đặt `std::mutex` vào shared memory bằng placement new cho ra một mutex private dùng giữa hai process, đúng các ca hỏng ở mục 5.

Muốn API C++ thì dùng Boost.Interprocess. `interprocess_mutex` dùng pthread khi hệ thống định nghĩa `_POSIX_THREAD_PROCESS_SHARED` lớn hơn 0 ([`workaround.hpp`, dòng 54-84](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/detail/workaround.hpp#L54-L84), [`interprocess_mutex.hpp`, dòng 35-44](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/sync/interprocess_mutex.hpp#L35-L44)). glibc trên Linux định nghĩa macro này là `200809L` ([`posix_opt.h`, dòng 161](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/bits/posix_opt.h#L161)). Khi đó `interprocess_mutex` init `pthread_mutex_t` với `PTHREAD_PROCESS_SHARED` ([`pthread_helpers.hpp`, dòng 36-50](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/sync/posix/pthread_helpers.hpp#L36-L50)).

C++20 `std::atomic::wait()` và `notify_one()` cũng không thay được mutex này với libstdc++ 11 (mục 4.3).

### 3.2. POSIX

POSIX đặt thuộc tính bằng `pthread_mutexattr_setpshared()`:

```cpp
#include <pthread.h>

// Initialize a mutex that lives in shared memory. Call it exactly once.
int init_shared_mutex(pthread_mutex_t* m) {
    pthread_mutexattr_t attr;
    int rc = pthread_mutexattr_init(&attr);
    if (rc != 0) {
        return rc;
    }
    rc = pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
    if (rc == 0) {
        rc = pthread_mutex_init(m, &attr);
    }
    pthread_mutexattr_destroy(&attr);
    return rc;
}
```

Các quy tắc đi kèm:

- **Không có static initializer.** `PTHREAD_MUTEX_INITIALIZER` tương đương `pthread_mutex_init()` với `attr` là NULL, tức thuộc tính mặc định ([POSIX `pthread_mutex_destroy()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutex_destroy.html#tag_16_437_03)). Trên glibc x86-64, nó là 40 byte 0 (mục 4). Vùng nhớ mới của `mmap(MAP_ANONYMOUS)` cũng toàn byte 0 ([mmap(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/mmap.2.html#description)). Vì vậy quên `pthread_mutex_init()` không báo lỗi gì, mà cho một mutex private hợp lệ.
- **Init đúng một lần.** Init lại một mutex đã init là undefined ([POSIX `pthread_mutex_destroy()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutex_destroy.html#tag_16_437_03)). glibc không kiểm gì, và init lại một mutex mà process khác đang giữ làm hai process cùng vào critical section (mục 3.5). Với process cha con, cha init trước `fork()` (mục 3.3). Với process không họ hàng, process tạo vùng nhớ init xong rồi mới đưa vùng nhớ cho process khác (mục 3.4).
- **Chỉ destroy khi không còn process nào dùng.** Destroy một mutex đang bị khóa, hay đang có thread khác chờ, là undefined (cùng trang POSIX). glibc chỉ trả `EBUSY` cho mutex thường đang bị giữ. Mutex robust thì bị destroy ngay, và trylock, unlock sau đó trả `EINVAL` (mục 3.5). Thread đang giữ có thể nằm ở process khác, nên chương trình phải đếm số process còn dùng mutex. APR làm việc này bằng một refcount nằm ngay sau mutex (mục 11).
- **Chỉ nhận hai giá trị.** `PTHREAD_PROCESS_PRIVATE` là 0, `PTHREAD_PROCESS_SHARED` là 1. glibc trả `EINVAL` cho giá trị khác ([`futex-internal.h`, dòng 98-110](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/futex-internal.h#L98-L110)) và giữ nguyên giá trị cũ (mục 4). POSIX chỉ ghi lỗi này là *"may fail"* ([POSIX `pthread_mutexattr_setpshared()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutexattr_getpshared.html#tag_16_444_05)).

### 3.3. Process cha con

Cách gọn nhất là xin vùng nhớ `MAP_SHARED | MAP_ANONYMOUS` rồi mới `fork()`. Mapping tạo bằng `mmap()` được giữ qua `fork()` với cùng thuộc tính ([mmap(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/mmap.2.html#notes)), nên process con thấy vùng nhớ ở cùng địa chỉ ảo và cùng page. Kernel cài vùng nhớ này bằng một file shmem tên `dev/zero` ([`mm/mmap.c`, dòng 2876-2882](https://elixir.bootlin.com/linux/v6.8/source/mm/mmap.c#L2876-L2882), [`mm/shmem.c`, dòng 4863-4885](https://elixir.bootlin.com/linux/v6.8/source/mm/shmem.c#L4863-L4885)), vì vậy `/proc/<pid>/maps` ghi nó là `/dev/zero (deleted)`. Lab ở mục 4.1 in dòng đó ở cả cha lẫn con: cùng địa chỉ, cùng inode 10448.

```cpp
#include <pthread.h>
#include <sys/mman.h>

struct shared_state {
    pthread_mutex_t mutex;
    long counter;
};

// Call before fork(): the child inherits the mapping at the same address.
shared_state* create_before_fork() {
    void* p = mmap(nullptr, sizeof(shared_state), PROT_READ | PROT_WRITE,
                   MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
        return nullptr;
    }
    auto* s = static_cast<shared_state*>(p);
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
    pthread_mutex_init(&s->mutex, &attr);
    pthread_mutexattr_destroy(&attr);
    return s;
}
```

Đừng dùng `MAP_PRIVATE` ở đây. Mapping private là copy-on-write ([mmap(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/mmap.2.html#description)): sau `fork()`, lần ghi đầu tiên tách page thành hai bản (mục 3.1 của [process.md](../../../process/process.md)), và hai process khóa hai mutex khác nhau mà không biết. Kể cả khi page chưa bị tách, kernel cũng không ghép futex của hai process trên page `MAP_PRIVATE`, vì key của page anonymous private chứa address space của từng process (ca C ở mục 4.1).

### 3.4. Process không họ hàng

Hai process không sinh ra từ nhau thì không có mapping thừa hưởng. Một process phải đưa vùng nhớ cho process kia, qua một cái tên hay qua một file descriptor:

- **Qua tên**: `shm_open()` tạo object có tên trong `/dev/shm`, hay dùng một file thường. Đó là named mutex trên Linux, với các vấn đề riêng của tên ([named_mutex.md](../named_mutex/named_mutex.md)).
- **Qua fd**: process thứ nhất tạo một memfd, init mutex trong đó, rồi gửi fd qua Unix socket bằng `SCM_RIGHTS`. Kernel nhân bản fd vào bảng fd của process nhận ([unix(7)](https://manpages.ubuntu.com/manpages/jammy/en/man7/unix.7.html#description)). memfd là file vô danh, và tên truyền cho `memfd_create()` chỉ để debug ([memfd_create(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/memfd_create.2.html#description)). Cách truyền fd được giải thích ở mục 3.4 của [shared_memory.md](../../../process/ipc/shared_memory/shared_memory.md), còn đường đi của fd trong kernel ở mục 7 của [socket.md](../../../process/ipc/socket/socket.md#7-truyền-fd-bằng-scm_rights).

Cách thứ hai không cần tên, và tránh được race condition lúc init: process nhận chỉ map được vùng nhớ khi đã có fd, và bên gửi chỉ gửi fd sau khi init xong.

Chương trình dưới đây chạy hai vai trò như hai lệnh riêng từ shell. `serve` tạo memfd, init mutex, lock nó, rồi gửi fd cho `join`. `join` map fd ở địa chỉ của riêng nó rồi gọi `pthread_mutex_lock()`. `serve` đợi tới khi `join` thật sự ngủ trong futex mới unlock:

<details>
<summary>Code</summary>

```cpp
// Two unrelated processes share one mutex that has no name in /dev/shm: serve puts
// the mutex in a memfd and passes the fd over a Unix socket (SCM_RIGHTS), join maps it.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread fd_pass.cpp -o fd_pass
//   ./fd_pass serve & ./fd_pass join; wait
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

struct shared {
    pthread_mutex_t mtx;
    long counter;
};

// Abstract socket name: lives only in the kernel, no file to unlink.
static const char sock_name[] = "psm_fd_lab";

static void die(const char* what) {
    perror(what);
    exit(1);
}

static socklen_t make_addr(sockaddr_un* a) {
    memset(a, 0, sizeof *a);
    a->sun_family = AF_UNIX;
    memcpy(a->sun_path + 1, sock_name, sizeof sock_name - 1);  // sun_path[0] = 0
    return offsetof(sockaddr_un, sun_path) + 1 + sizeof sock_name - 1;
}

static double now_ms() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void nap_ms(long ms) {
    timespec ts{0, ms * 1000000L};
    nanosleep(&ts, nullptr);
}

static unsigned long ino_of(int fd) {
    struct stat st;
    if (fstat(fd, &st) != 0) die("fstat");
    return st.st_ino;
}

static void read_wchan(pid_t pid, char* buf, size_t n) {
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/wchan", pid);
    ssize_t r = -1;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        r = read(fd, buf, n - 1);
        close(fd);
    }
    buf[r > 0 ? r : 0] = 0;
}

static void send_fd(int sock, int fd) {
    char byte = 'f';
    iovec iov{&byte, 1};
    alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int))] = {};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = ctl;
    msg.msg_controllen = sizeof ctl;
    cmsghdr* c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &fd, sizeof fd);
    if (sendmsg(sock, &msg, 0) != 1) die("sendmsg");
}

static int recv_fd(int sock) {
    char byte;
    iovec iov{&byte, 1};
    alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int))] = {};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = ctl;
    msg.msg_controllen = sizeof ctl;
    if (recvmsg(sock, &msg, MSG_CMSG_CLOEXEC) != 1) die("recvmsg");
    cmsghdr* c = CMSG_FIRSTHDR(&msg);
    if (c == nullptr || c->cmsg_type != SCM_RIGHTS) {
        fprintf(stderr, "join: no fd in message\n");
        exit(1);
    }
    int fd;
    memcpy(&fd, CMSG_DATA(c), sizeof fd);
    return fd;
}

static int serve() {
    int mfd = memfd_create("psm", MFD_CLOEXEC);
    if (mfd < 0) die("memfd_create");
    if (ftruncate(mfd, sizeof(shared)) != 0) die("ftruncate");
    void* p = mmap(nullptr, sizeof(shared), PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
    if (p == MAP_FAILED) die("mmap");
    auto* s = static_cast<shared*>(p);

    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
    pthread_mutex_init(&s->mtx, &attr);
    pthread_mutexattr_destroy(&attr);
    s->counter = 0;
    pthread_mutex_lock(&s->mtx);
    printf("serve: pid=%d fd=%d map=%p ino=%lu, holds the mutex\n",
           getpid(), mfd, p, ino_of(mfd));

    int lfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (lfd < 0) die("socket");
    sockaddr_un a;
    socklen_t len = make_addr(&a);
    if (bind(lfd, reinterpret_cast<sockaddr*>(&a), len) != 0) die("bind");
    if (listen(lfd, 1) != 0) die("listen");

    pollfd pl{lfd, POLLIN, 0};
    if (poll(&pl, 1, 5000) != 1) {
        fprintf(stderr, "serve: no join within 5 s\n");
        return 1;
    }
    int cfd = accept4(lfd, nullptr, nullptr, SOCK_CLOEXEC);
    if (cfd < 0) die("accept4");
    ucred cr;
    socklen_t crlen = sizeof cr;
    if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cr, &crlen) != 0) die("SO_PEERCRED");
    printf("serve: peer pid=%d (SO_PEERCRED), sending fd %d\n", cr.pid, mfd);
    send_fd(cfd, mfd);

    // Wait (max 2 s) until join has set __lock to 2 and sleeps in the kernel.
    char wchan[64] = "";
    int lockv = 0;
    double t0 = now_ms();
    while (now_ms() - t0 < 2000) {
        lockv = __atomic_load_n(&s->mtx.__data.__lock, __ATOMIC_ACQUIRE);
        read_wchan(cr.pid, wchan, sizeof wchan);
        if (lockv == 2 && strcmp(wchan, "futex_wait_queue") == 0) break;
        nap_ms(1);
    }
    printf("serve: __lock=%d, /proc/%d/wchan=%s, unlocking\n", lockv, cr.pid, wchan);
    pthread_mutex_unlock(&s->mtx);

    // join closes the socket when it exits; wait for EOF (max 2 s), then the
    // mutex is free and counter can be read without contention.
    pollfd pc{cfd, POLLIN, 0};
    char byte;
    if (poll(&pc, 1, 2000) != 1 || recv(cfd, &byte, 1, 0) != 0) {
        fprintf(stderr, "serve: join did not finish within 2 s\n");
        return 1;
    }
    pthread_mutex_lock(&s->mtx);
    long c = s->counter;
    pthread_mutex_unlock(&s->mtx);
    printf("serve: join closed the socket, counter=%ld\n", c);

    close(cfd);
    close(lfd);
    pthread_mutex_destroy(&s->mtx);
    munmap(p, sizeof(shared));
    close(mfd);
    printf("serve: closed socket (abstract name, no file) and memfd\n");
    return 0;
}

static int join() {
    sockaddr_un a;
    socklen_t len = make_addr(&a);
    int sfd;
    // serve may not be listening yet: retry every 10 ms, max 2 s.
    double t0 = now_ms();
    for (;;) {
        sfd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (sfd < 0) die("socket");
        if (connect(sfd, reinterpret_cast<sockaddr*>(&a), len) == 0) break;
        if (errno != ECONNREFUSED) die("connect");
        close(sfd);
        if (now_ms() - t0 > 2000) {
            fprintf(stderr, "join: no serve within 2 s\n");
            return 1;
        }
        nap_ms(10);
    }

    int fd = recv_fd(sfd);
    char path[64];
    char link[128];
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(path, link, sizeof link - 1);
    link[n > 0 ? n : 0] = 0;
    void* p = mmap(nullptr, sizeof(shared), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (p == MAP_FAILED) die("mmap");
    auto* s = static_cast<shared*>(p);
    printf("join:  pid=%d got fd %d -> %s\n", getpid(), fd, link);
    printf("join:  pid=%d fd=%d map=%p ino=%lu, calling pthread_mutex_lock\n",
           getpid(), fd, p, ino_of(fd));

    pthread_mutex_lock(&s->mtx);
    s->counter++;
    printf("join:  got the lock, __lock=%d, counter=%ld\n", s->mtx.__data.__lock, s->counter);
    pthread_mutex_unlock(&s->mtx);

    munmap(p, sizeof(shared));
    close(fd);
    close(sfd);
    return 0;
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc == 2 && strcmp(argv[1], "serve") == 0) return serve();
    if (argc == 2 && strcmp(argv[1], "join") == 0) return join();
    fprintf(stderr, "usage: %s serve|join\n", argv[0]);
    return 2;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread fd_pass.cpp -o fd_pass
strace -f -e trace=futex -o futex.txt sh -c './fd_pass serve & ./fd_pass join; wait'
# -> serve: pid=785229 fd=3 map=0x7ed2e2f7c000 ino=6216, holds the mutex
# -> serve: peer pid=785230 (SO_PEERCRED), sending fd 3
# -> join:  pid=785230 got fd 4 -> /memfd:psm (deleted)
# -> join:  pid=785230 fd=4 map=0x7532442b3000 ino=6216, calling pthread_mutex_lock
# -> serve: __lock=2, /proc/785230/wchan=futex_wait_queue, unlocking
# -> join:  got the lock, __lock=2, counter=1
# -> serve: join closed the socket, counter=1
# -> serve: closed socket (abstract name, no file) and memfd
grep futex futex.txt
# -> 785230 futex(0x7532442b3000, FUTEX_WAIT, 2, NULL <unfinished ...>
# -> 785229 futex(0x7ed2e2f7c000, FUTEX_WAKE, 1 <unfinished ...>
# -> 785230 <... futex resumed>)             = 0
# -> 785229 <... futex resumed>)             = 1
# -> 785230 futex(0x7532442b3000, FUTEX_WAKE, 1) = 0
rm futex.txt
for i in 1 2 3 4 5; do sh -c './fd_pass serve & ./fd_pass join; wait'; done | grep -c 'join:  got the lock'
# -> 5
ls /dev/shm | grep -c psm
# -> 0
```

</details>

Hai process map vùng nhớ ở hai địa chỉ ảo khác nhau, `0x7ed2e2f7c000` và `0x7532442b3000`, nhưng `fstat()` cho cùng inode 6216. `join` ngủ bằng `FUTEX_WAIT` trên địa chỉ của nó. `serve` gọi `FUTEX_WAKE` trên địa chỉ của mình, và kernel trả 1, tức đã đánh thức một waiter. Kernel ghép được hai lời gọi vì key của futex dùng chung tính từ inode và vị trí trong file, không từ địa chỉ ảo (mục 4.1). Các số còn lại:

- `__lock=2` là giá trị `join` ghi trước khi ngủ, nghĩa là "đang bị giữ và có người chờ" (mục 3.1 của [mutex.md](../../mutex.md)).
- `join` vẫn thấy 2 sau khi có khóa. Thread vừa thức dậy lấy khóa bằng cách đổi `__lock` thành 2, vì nó không biết còn ai chờ nữa không ([`lowlevellock.c`, dòng 39-51](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/lowlevellock.c#L39-L51)). Vì vậy lần unlock của `join` gọi một `FUTEX_WAKE` thừa và nhận 0, dòng strace cuối.
- fd là 3 ở `serve` nhưng 4 ở `join`. Nhận fd qua `SCM_RIGHTS` tương đương `dup()` một fd vào bảng fd của process nhận ([unix(7)](https://manpages.ubuntu.com/manpages/jammy/en/man7/unix.7.html#SCM_RIGHTS)), và `dup()` lấy số fd nhỏ nhất chưa dùng ([dup(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/dup.2.html#description)). `join` mở socket trước khi nhận fd, nên socket lấy số 3 và fd nhận được là 4.
- `ls /dev/shm | grep -c psm` ra 0: không có tên nào được tạo.

### 3.5. Lỗi init lại và destroy sớm

POSIX chỉ nói init lại hay destroy một mutex đang được dùng là undefined (mục 3.2). glibc 2.35 cài hai hàm này như sau:

- `pthread_mutex_init()` xóa cả 40 byte về 0 rồi mới ghi `__kind`, không đọc trạng thái cũ ([`pthread_mutex_init.c`, dòng 88-89](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_init.c#L88-L89), [dòng 138-140](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_init.c#L138-L140)).
- `pthread_mutex_destroy()` trả `EBUSY` khi `__nusers` khác 0, nhưng bỏ qua kiểm này với mutex robust. Rồi nó ghi `__kind = -1` ([`pthread_mutex_destroy.c`, dòng 31-39](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_destroy.c#L31-L39)).
- `__nusers` đếm số lần lock chưa unlock: lock tăng nó, unlock giảm nó ([`pthread_mutex_lock.c`, dòng 167-173](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L167-L173), [`pthread_mutex_unlock.c`, dòng 57-68](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L57-L68)).

Chương trình dưới đây cho process con lock một mutex pshared rồi giữ, trong khi process cha vi phạm một trong hai quy tắc. Chế độ `destroy_plain` destroy một mutex thường, `destroy_robust` destroy một mutex robust, còn `reinit` init lại một mutex thường. Sau mỗi bước, chương trình in giá trị trả về và bốn trường `__lock`, `__owner`, `__nusers`, `__kind`:

<details>
<summary>Code</summary>

```cpp
// A child process holds a process-shared mutex while the parent breaks a
// POSIX rule on it: destroy a locked mutex (plain or robust) or init it again.
// Prints each return code and the glibc fields __lock, __owner, __nusers,
// __kind after every step.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread misuse.cpp -o misuse && ./misuse destroy_plain
//   ./misuse destroy_robust
//   ./misuse reinit

#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

struct shared {
    pthread_mutex_t m;
    std::atomic<int> child_tid;
    std::atomic<int> child_step;  // 1 = locked, 2 = unlock returned
    std::atomic<int> child_rc;
    std::atomic<int> command;     // from parent: 1 = unlock, 2 = exit
};

static void die(const char* what, int rc) {
    std::printf("%s failed: %d %s\n", what, rc, strerrorname_np(rc));
    std::exit(1);
}

// Bounded wait: about 2 s, then give up.
static bool wait_for(const std::atomic<int>& v, int want) {
    for (int i = 0; i < 2000; ++i) {
        if (v.load() >= want) return true;
        usleep(1000);
    }
    return false;
}

static int init_mutex(pthread_mutex_t* m, bool robust) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
    if (robust) pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
    const int rc = pthread_mutex_init(m, &attr);
    pthread_mutexattr_destroy(&attr);
    return rc;
}

static void show(pthread_mutex_t* m) {
    const auto& d = m->__data;
    std::printf("   __lock = %d (0x%08x), __owner = %d, __nusers = %u, __kind = %d\n",
                d.__lock, static_cast<unsigned>(d.__lock), d.__owner, d.__nusers,
                d.__kind);
}

static void report(const char* step, int rc, pthread_mutex_t* m) {
    std::printf("%s: rc = %d %s\n", step, rc, rc == 0 ? "OK" : strerrorname_np(rc));
    show(m);
}

static void child_main(shared* s) {
    s->child_tid = gettid();
    s->child_rc = pthread_mutex_lock(&s->m);
    s->child_step = 1;
    if (!wait_for(s->command, 1)) _exit(1);
    s->child_rc = pthread_mutex_unlock(&s->m);
    s->child_step = 2;
    wait_for(s->command, 2);
    _exit(0);
}

static void child_unlock(const char* step, shared* s, pid_t child) {
    s->command = 1;
    if (!wait_for(s->child_step, 2)) {
        kill(child, SIGKILL);
        die("wait for child unlock", ETIMEDOUT);
    }
    report(step, s->child_rc, &s->m);
}

int main(int argc, char** argv) {
    const char* mode = argc > 1 ? argv[1] : "";
    const bool robust = std::strcmp(mode, "destroy_robust") == 0;
    if (!robust && std::strcmp(mode, "destroy_plain") != 0 &&
        std::strcmp(mode, "reinit") != 0) {
        std::printf("usage: %s destroy_plain|destroy_robust|reinit\n", argv[0]);
        return 2;
    }

    void* p = mmap(nullptr, sizeof(shared), PROT_READ | PROT_WRITE,
                   MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) die("mmap", errno);
    auto* s = new (p) shared();
    pthread_mutex_t* m = &s->m;
    const int rc = init_mutex(m, robust);
    if (rc != 0) die("pthread_mutex_init", rc);
    std::printf("mode %s: PROCESS_SHARED%s\n", mode, robust ? ", ROBUST" : "");
    std::fflush(stdout);

    const pid_t child = fork();
    if (child < 0) die("fork", errno);
    if (child == 0) child_main(s);
    if (!wait_for(s->child_step, 1)) {
        kill(child, SIGKILL);
        die("wait for child lock", ETIMEDOUT);
    }
    std::printf("parent tid = %d, child tid = %d\n", gettid(), s->child_tid.load());
    report("1. child  lock", s->child_rc, m);

    if (std::strcmp(mode, "destroy_plain") == 0) {
        report("2. parent destroy", pthread_mutex_destroy(m), m);
        child_unlock("3. child  unlock", s, child);
        report("4. parent destroy", pthread_mutex_destroy(m), m);
    } else if (robust) {
        report("2. parent destroy", pthread_mutex_destroy(m), m);
        report("3. parent trylock", pthread_mutex_trylock(m), m);
        child_unlock("4. child  unlock", s, child);
    } else {
        report("2. parent init", init_mutex(m, false), m);
        report("3. parent trylock", pthread_mutex_trylock(m), m);
        child_unlock("4. child  unlock", s, child);
        report("5. parent unlock", pthread_mutex_unlock(m), m);
        report("6. parent destroy", pthread_mutex_destroy(m), m);
    }

    s->command = 2;
    int status = 0;
    if (waitpid(child, &status, 0) != child) die("waitpid", errno);
    std::printf("child exited, status %d\n", WEXITSTATUS(status));
    show(m);
    munmap(p, sizeof(shared));
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread misuse.cpp -o misuse
./misuse destroy_plain
# -> mode destroy_plain: PROCESS_SHARED
# -> parent tid = 1003871, child tid = 1003873
# -> 1. child  lock: rc = 0 OK
# ->    __lock = 1 (0x00000001), __owner = 1003873, __nusers = 1, __kind = 128
# -> 2. parent destroy: rc = 16 EBUSY
# ->    __lock = 1 (0x00000001), __owner = 1003873, __nusers = 1, __kind = 128
# -> 3. child  unlock: rc = 0 OK
# ->    __lock = 0 (0x00000000), __owner = 0, __nusers = 0, __kind = 128
# -> 4. parent destroy: rc = 0 OK
# ->    __lock = 0 (0x00000000), __owner = 0, __nusers = 0, __kind = -1
# -> child exited, status 0
# ->    __lock = 0 (0x00000000), __owner = 0, __nusers = 0, __kind = -1
for i in 1 2 3 4 5; do ./misuse destroy_plain | grep 'rc ='; done | sort | uniq -c
# ->       5 1. child  lock: rc = 0 OK
# ->       5 2. parent destroy: rc = 16 EBUSY
# ->       5 3. child  unlock: rc = 0 OK
# ->       5 4. parent destroy: rc = 0 OK
./misuse destroy_robust
# -> mode destroy_robust: PROCESS_SHARED, ROBUST
# -> parent tid = 1003894, child tid = 1003896
# -> 1. child  lock: rc = 0 OK
# ->    __lock = 1003896 (0x000f5178), __owner = 1003896, __nusers = 1, __kind = 144
# -> 2. parent destroy: rc = 0 OK
# ->    __lock = 1003896 (0x000f5178), __owner = 1003896, __nusers = 1, __kind = -1
# -> 3. parent trylock: rc = 22 EINVAL
# ->    __lock = 1003896 (0x000f5178), __owner = 1003896, __nusers = 1, __kind = -1
# -> 4. child  unlock: rc = 22 EINVAL
# ->    __lock = 1003896 (0x000f5178), __owner = 1003896, __nusers = 1, __kind = -1
# -> child exited, status 0
# ->    __lock = 1073741824 (0x40000000), __owner = 1003896, __nusers = 1, __kind = -1
for i in 1 2 3 4 5; do ./misuse destroy_robust | grep 'rc ='; done | sort | uniq -c
# ->       5 1. child  lock: rc = 0 OK
# ->       5 2. parent destroy: rc = 0 OK
# ->       5 3. parent trylock: rc = 22 EINVAL
# ->       5 4. child  unlock: rc = 22 EINVAL
./misuse reinit
# -> mode reinit: PROCESS_SHARED
# -> parent tid = 1003917, child tid = 1003919
# -> 1. child  lock: rc = 0 OK
# ->    __lock = 1 (0x00000001), __owner = 1003919, __nusers = 1, __kind = 128
# -> 2. parent init: rc = 0 OK
# ->    __lock = 0 (0x00000000), __owner = 0, __nusers = 0, __kind = 128
# -> 3. parent trylock: rc = 0 OK
# ->    __lock = 1 (0x00000001), __owner = 1003917, __nusers = 1, __kind = 128
# -> 4. child  unlock: rc = 0 OK
# ->    __lock = 0 (0x00000000), __owner = 0, __nusers = 0, __kind = 128
# -> 5. parent unlock: rc = 0 OK
# ->    __lock = 0 (0x00000000), __owner = 0, __nusers = 4294967295, __kind = 128
# -> 6. parent destroy: rc = 16 EBUSY
# ->    __lock = 0 (0x00000000), __owner = 0, __nusers = 4294967295, __kind = 128
# -> child exited, status 0
# ->    __lock = 0 (0x00000000), __owner = 0, __nusers = 4294967295, __kind = 128
for i in 1 2 3 4 5; do ./misuse reinit | grep 'rc ='; done | sort | uniq -c
# ->       5 1. child  lock: rc = 0 OK
# ->       5 2. parent init: rc = 0 OK
# ->       5 3. parent trylock: rc = 0 OK
# ->       5 4. child  unlock: rc = 0 OK
# ->       5 5. parent unlock: rc = 0 OK
# ->       5 6. parent destroy: rc = 16 EBUSY
```

</details>

<div align="center">

| Chế độ | Bước sai | Giá trị trả về | Hậu quả |
|:---|:---|:---|:---|
| `destroy_plain` | Destroy khi con đang giữ | 16 (`EBUSY`) | Mutex không đổi, destroy được sau khi con unlock |
| `destroy_robust` | Destroy khi con đang giữ | 0 | `__kind` thành -1, trylock và unlock sau đó trả 22 (`EINVAL`) |
| `reinit` | Init lại khi con đang giữ | 0 | Mutex thành rảnh, trylock của cha trả 0 trong khi con vẫn giữ |

</div>

Mỗi chế độ ra cùng kết quả ở cả 5 lần chạy. Các số còn lại:

- **`destroy_plain`.** Destroy lần đầu thấy `__nusers` bằng 1 nên trả `EBUSY` và không đổi trường nào. Sau khi con unlock, `__nusers` về 0, và destroy lần hai ghi `__kind` bằng -1.
- **`destroy_robust`.** Destroy không đọc `__nusers` của mutex robust, nên trả 0 dù con đang giữ. Với `__kind` bằng -1, trylock và unlock không khớp kiểu mutex nào và trả `EINVAL` ([`pthread_mutex_trylock.c`, dòng 444-446](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c#L444-L446), [`pthread_mutex_unlock.c`, dòng 355-357](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L355-L357)). Process con vì vậy không unlock được mutex nó đang giữ. `__lock` vẫn là 1003896, TID của con, vì futex word của mutex robust chứa TID của chủ (mục 6). Khi con thoát, `__lock` thành `0x40000000`, giá trị kernel ghi khi dọn mutex của thread chết (mục 6). Comment ở chỗ destroy ghi rằng mutex đã destroy thì init lại được: *"But you can reinitialize it with pthread_mutex_init."*
- **`reinit`.** Init lại xóa `__lock`, `__owner` và `__nusers` về 0 trong khi con vẫn đang giữ mutex. Trylock của cha vì vậy trả 0, và hai process cùng ở trong critical section. Unlock của con cũng trả 0 và mở luôn khóa cha đang giữ, vì unlock của mutex thường không kiểm ai là chủ ([`pthread_mutex_unlock.c`, dòng 57-68](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L57-L68)). Lần unlock sau đó của cha giảm `__nusers` từ 0 thành 4294967295, tức $2^{32} - 1$, vì `__nusers` là `unsigned int`. Destroy cuối cùng vì vậy trả `EBUSY` dù không process nào giữ mutex.

APR dùng mutex robust, nên glibc không chặn được việc một process destroy mutex mà process khác đang giữ. Vì vậy APR tự đếm số process còn dùng mutex, và chỉ process cuối cùng gọi destroy (mục 11).

## 4. Cài đặt trên Linux

glibc ghi thuộc tính pshared thành một bit trong mutex, rồi dùng bit đó ở hai chỗ. Chỗ thứ nhất là chọn loại futex khi gọi kernel (mục 4.1). Chỗ thứ hai là tắt lối tắt cho process một thread (mục 4.2). Bit đó đi qua ba bước:

1. `pthread_mutexattr_setpshared()` kiểm giá trị bằng `futex_supports_pshared()`, rồi bật bit `PTHREAD_MUTEXATTR_FLAG_PSHARED` (`0x80000000`) trong word của attr ([`pthread_mutexattr_setpshared.c`, dòng 23-40](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutexattr_setpshared.c#L23-L40), [`pthreadP.h`, dòng 155-156](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h#L155-L156)).
2. `pthread_mutex_init()` thấy bit đó, hay bit robust, thì bật `PTHREAD_MUTEX_PSHARED_BIT` (128) trong `__kind` ([`pthread_mutex_init.c`, dòng 132-140](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_init.c#L132-L140)). Comment ở đó nói vì sao robust cũng bật bit này: *"The kernel when waking robust mutexes on exit never uses FUTEX_PRIVATE_FLAG FUTEX_WAKE."*
3. Mỗi lần lock và unlock, macro `PTHREAD_MUTEX_PSHARED(m)` đọc `__kind & 128` ([`pthreadP.h`, dòng 115-139](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h#L115-L139)).

Chương trình dưới đây in layout của `pthread_mutex_t`, word của attr, và `__kind` sau init với từng bộ thuộc tính:

<details>
<summary>Code</summary>

```cpp
// Shows the pthread_mutex_t layout and where glibc keeps the pshared attribute:
// the mutexattr word and the mutex __kind field.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread psm_kind.cpp -o psm_kind && ./psm_kind
#include <pthread.h>
#include <bitset>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>

static uint32_t attr_word(const pthread_mutexattr_t& attr) {
    uint32_t w;
    std::memcpy(&w, &attr, sizeof(w));
    return w;
}

static void print_field(const char* name, size_t offset, size_t size) {
    std::printf("  %-16s %6zu %5zu\n", name, offset, size);
}

static void print_kind(const char* name, int kind) {
    std::printf("  %-20s kind = %3d  0b%s  0x%02x\n", name, kind,
                std::bitset<8>(kind).to_string().c_str(), kind);
}

// Init a mutex with the given type, pshared and robust settings, print __kind.
static void show_init(const char* name, int type, bool pshared, bool robust) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    if (type != PTHREAD_MUTEX_DEFAULT) pthread_mutexattr_settype(&attr, type);
    if (pshared) pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
    if (robust) pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
    pthread_mutex_t m;
    pthread_mutex_init(&m, &attr);
    print_kind(name, m.__data.__kind);
    pthread_mutex_destroy(&m);
    pthread_mutexattr_destroy(&attr);
}

int main() {
    std::printf("1. layout of pthread_mutex_t\n");
    std::printf("  sizeof(pthread_mutex_t) = %zu\n", sizeof(pthread_mutex_t));
    // Only used inside sizeof, never read.
    const pthread_mutex_t lm = PTHREAD_MUTEX_INITIALIZER;
    const auto& mf = lm.__data;
    std::printf("  %-16s %6s %5s\n", "field", "offset", "size");
    print_field("__lock", offsetof(pthread_mutex_t, __data.__lock), sizeof(mf.__lock));
    print_field("__count", offsetof(pthread_mutex_t, __data.__count), sizeof(mf.__count));
    print_field("__owner", offsetof(pthread_mutex_t, __data.__owner), sizeof(mf.__owner));
    print_field("__nusers", offsetof(pthread_mutex_t, __data.__nusers), sizeof(mf.__nusers));
    print_field("__kind", offsetof(pthread_mutex_t, __data.__kind), sizeof(mf.__kind));
    print_field("__spins", offsetof(pthread_mutex_t, __data.__spins), sizeof(mf.__spins));
    print_field("__elision", offsetof(pthread_mutex_t, __data.__elision), sizeof(mf.__elision));
    print_field("__list", offsetof(pthread_mutex_t, __data.__list), sizeof(mf.__list));
    print_field("  __list.__prev", offsetof(pthread_mutex_t, __data.__list.__prev),
                sizeof(mf.__list.__prev));
    print_field("  __list.__next", offsetof(pthread_mutex_t, __data.__list.__next),
                sizeof(mf.__list.__next));

    std::printf("2. pthread_mutexattr_t word (sizeof = %zu)\n", sizeof(pthread_mutexattr_t));
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    std::printf("  after init            0x%x\n", attr_word(attr));
    pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
    std::printf("  after setpshared      0x%x\n", attr_word(attr));
    pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
    std::printf("  after setrobust       0x%x\n", attr_word(attr));
    pthread_mutexattr_destroy(&attr);

    std::printf("3. __data.__kind after pthread_mutex_init\n");
    show_init("default", PTHREAD_MUTEX_DEFAULT, false, false);
    show_init("pshared", PTHREAD_MUTEX_DEFAULT, true, false);
    show_init("robust", PTHREAD_MUTEX_DEFAULT, false, true);
    show_init("robust + pshared", PTHREAD_MUTEX_DEFAULT, true, true);
    show_init("errorcheck + pshared", PTHREAD_MUTEX_ERRORCHECK, true, false);
    show_init("recursive + pshared", PTHREAD_MUTEX_RECURSIVE, true, false);
    std::mutex sm;
    print_kind("std::mutex", sm.native_handle()->__data.__kind);

    std::printf("4. pshared constants and validation\n");
    std::printf("  PTHREAD_PROCESS_PRIVATE = %d\n", PTHREAD_PROCESS_PRIVATE);
    std::printf("  PTHREAD_PROCESS_SHARED  = %d\n", PTHREAD_PROCESS_SHARED);
    pthread_mutexattr_init(&attr);
    int ps = -1;
    pthread_mutexattr_getpshared(&attr, &ps);
    std::printf("  getpshared after init   = %d\n", ps);
    int rc = pthread_mutexattr_setpshared(&attr, 2);
    std::printf("  setpshared(&attr, 2)    = %d (%s)\n", rc, strerrorname_np(rc));
    pthread_mutexattr_getpshared(&attr, &ps);
    std::printf("  getpshared after that   = %d\n", ps);
    pthread_mutexattr_destroy(&attr);

    std::printf("5. PTHREAD_MUTEX_INITIALIZER bytes\n");
    pthread_mutex_t im = PTHREAD_MUTEX_INITIALIZER;
    const unsigned char* p = reinterpret_cast<const unsigned char*>(&im);
    size_t first = sizeof(im);
    for (size_t i = 0; i < sizeof(im); ++i) {
        if (p[i] != 0) {
            first = i;
            break;
        }
    }
    if (first == sizeof(im))
        std::printf("  all %zu bytes are zero\n", sizeof(im));
    else
        std::printf("  first nonzero byte at offset %zu = 0x%02x\n", first, p[first]);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread psm_kind.cpp -o psm_kind && ./psm_kind
# -> 1. layout of pthread_mutex_t
# ->   sizeof(pthread_mutex_t) = 40
# ->   field            offset  size
# ->   __lock                0     4
# ->   __count               4     4
# ->   __owner               8     4
# ->   __nusers             12     4
# ->   __kind               16     4
# ->   __spins              20     2
# ->   __elision            22     2
# ->   __list               24    16
# ->     __list.__prev      24     8
# ->     __list.__next      32     8
# -> 2. pthread_mutexattr_t word (sizeof = 4)
# ->   after init            0x0
# ->   after setpshared      0x80000000
# ->   after setrobust       0xc0000000
# -> 3. __data.__kind after pthread_mutex_init
# ->   default              kind =   0  0b00000000  0x00
# ->   pshared              kind = 128  0b10000000  0x80
# ->   robust               kind = 144  0b10010000  0x90
# ->   robust + pshared     kind = 144  0b10010000  0x90
# ->   errorcheck + pshared kind = 130  0b10000010  0x82
# ->   recursive + pshared  kind = 129  0b10000001  0x81
# ->   std::mutex           kind =   0  0b00000000  0x00
# -> 4. pshared constants and validation
# ->   PTHREAD_PROCESS_PRIVATE = 0
# ->   PTHREAD_PROCESS_SHARED  = 1
# ->   getpshared after init   = 0
# ->   setpshared(&attr, 2)    = 22 (EINVAL)
# ->   getpshared after that   = 0
# -> 5. PTHREAD_MUTEX_INITIALIZER bytes
# ->   all 40 bytes are zero
```

</details>

Cột nhị phân cho thấy bit 128 bật ở mọi mutex có pshared, và ở cả mutex chỉ có robust: 144 = 128 + 16, với 16 là kiểu robust. Kiểu nằm ở các bit thấp, nên errorcheck + pshared là 130 và recursive + pshared là 129. Các số khác:

- Word của attr là `0x80000000` sau `setpshared`, và `0xc0000000` khi thêm robust (bit `0x40000000`, [`pthreadP.h`, dòng 155-156](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h#L155-L156)).
- `std::mutex` có `__kind` 0, và `PTHREAD_MUTEX_INITIALIZER` là 40 byte 0 (mục 3.1 và 3.2).
- `setpshared(&attr, 2)` trả 22 (`EINVAL`), và giá trị đọc lại vẫn là 0.
- `__kind` nằm ở offset 16, trong cùng 40 byte với `__lock` ở offset 0. Process nào map vùng nhớ cũng đọc được các trường này, như các lab ở mục 3.4, 3.5, 5.1, 6 và 8 đọc các trường của mutex mà process khác đang giữ.

Phần 1 của Output cho thấy 40 byte được lấp kín: mỗi trường bắt đầu đúng ở offset cộng kích thước của trường trước, và trường cuối kết thúc ở 32 + 8 = 40. Bảng dưới ghi nghĩa của từng trường ([`struct_mutex.h`, dòng 22-37](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86/nptl/bits/struct_mutex.h#L22-L37)) và việc kernel có dùng trường đó không:

<div align="center">

| Trường | Offset (byte) | Kích thước (byte) | Ý nghĩa | Kernel dùng |
|:---|---:|---:|:---|:---|
| `__lock` | 0 | 4 | Futex word: 0, 1, 2 ở mutex thường, TID của chủ ở robust và PI (mục 6) | Có, trong mọi lời gọi `futex()` |
| `__count` | 4 | 4 | Số lần lock lồng nhau của mutex recursive | Không |
| `__owner` | 8 | 4 | TID của thread đang giữ | Không |
| `__nusers` | 12 | 4 | Số lần lock chưa unlock (mục 3.5) | Không |
| `__kind` | 16 | 4 | Kiểu mutex và các bit thuộc tính | Không |
| `__spins` | 20 | 2 | Số vòng quay của mutex adaptive ([`pthread_mutex_lock.c`, dòng 133-153](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L133-L153)) | Không |
| `__elision` | 22 | 2 | Bộ đếm của lock elision ([`elision-lock.c`, dòng 38-47](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/x86/elision-lock.c#L38-L47)) | Không |
| `__list.__prev` | 24 | 8 | Liên kết trong danh sách robust (robust list) của thread giữ mutex ([`descr.h`, dòng 199-213](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/descr.h#L199-L213)) | Không |
| `__list.__next` | 32 | 8 | Liên kết trong danh sách robust, phần kernel đọc | Có, khi chủ của mutex robust chết |

</div>

Kernel chỉ dùng hai chỗ trong 40 byte. `__lock` là địa chỉ mà mọi lời gọi `futex()` truyền vào. `__list.__next` là phần tử của danh sách robust mà kernel duyệt khi một thread chết. Kernel đọc con trỏ ở đó, rồi tìm `__lock` bằng một độ lệch glibc đã đăng ký từ trước ([`dl-tls_init_tp.c`, dòng 89-94](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/dl-tls_init_tp.c#L89-L94), [`core.c`, dòng 798-840](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/core.c#L798-L840)). Danh sách robust được giải thích ở mục 5.2 của [robust.md](../robust/robust.md). Mọi trường còn lại chỉ glibc đọc và ghi.

### 4.1. Futex key trong kernel

Kernel ghép lời gọi `FUTEX_WAIT` với lời gọi `FUTEX_WAKE` bằng futex key. Thread phải chờ thì ngủ bằng `FUTEX_WAIT`, và lần unlock đánh thức nó bằng `FUTEX_WAKE` (mục 3.3 của [mutex.md](../../mutex.md)). Hai lời gọi này đến từ hai thread, có khi từ hai process. Chúng chỉ gặp nhau khi kernel tính ra cùng một key từ địa chỉ mà mỗi bên truyền vào.

Bit 128 của `__kind` quyết định op mà glibc gửi cho kernel, vì 128 bằng đúng `FUTEX_PRIVATE_FLAG`. Mutex mặc định gửi op có cờ này, còn mutex pshared gửi op không có cờ. glibc làm việc đó bằng một phép XOR: op = `(fl | FUTEX_PRIVATE_FLAG) ^ private`, với `fl` là lệnh futex và `private` = `__kind & 128` ([`lowlevellock-futex.h`, dòng 42-55](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock-futex.h#L42-L55)). Mutex mặc định có `private` = 0, nên op = `fl | 128`. Mutex pshared có `private` = 128, nên op = `fl`. Vì vậy glibc định nghĩa `LLL_PRIVATE` là 0 và `LLL_SHARED` là `FUTEX_PRIVATE_FLAG`, trông như bị ngược. Comment trong file đó viết: *"Yes, the definition seems to be backwards. But it is not. The bit will be reversed before passing to the system call."*

Phía kernel, op không có `FUTEX_PRIVATE_FLAG` thì được thêm cờ `FLAGS_SHARED` ([`futex.h`, dòng 41-53](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/futex.h#L41-L53)). Rồi `get_futex_key()` tính key theo một trong ba nhánh ([`core.c`, dòng 206-214](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/core.c#L206-L214)). Trong bảng, `mm` là cấu trúc mô tả address space của process: mỗi process có một `mm`, và các thread của nó dùng chung.

<div align="center">

| Nhánh | Khi nào | Key | Kernel phải làm |
|:---|:---|:---|:---|
| Private | Op có `FUTEX_PRIVATE_FLAG` | (`mm` của process, địa chỉ ảo) | Chỉ kiểm địa chỉ hợp lệ, không tra page |
| Shared, page anonymous | Op không có cờ, page anonymous như heap, stack, `MAP_PRIVATE \| MAP_ANONYMOUS` | (`mm`, địa chỉ ảo) | Tra page bằng `get_user_pages_fast()` |
| Shared, page của file | Op không có cờ, page của một file, kể cả shmem | (`i_sequence` của inode, vị trí page trong file, offset trong page) | Tra page, rồi lấy inode |

</div>

Comment của nhánh private nói lý do nhánh này rẻ: *"As the mm cannot disappear under us and the 'key' only needs virtual address, we dont even have to find the underlying vma."* ([`core.c`, dòng 248-268](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/core.c#L248-L268)). Nhánh page anonymous gắn futex với `mm` ([dòng 343-366](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/core.c#L343-L366)). Nhánh page của file gắn futex với inode: *"The associated futex object in this case is the inode"* ([dòng 367-403](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/core.c#L367-L403)). Vùng `MAP_SHARED | MAP_ANONYMOUS` và memfd đi nhánh thứ ba, vì cả hai là file shmem (mục 3.3). `i_sequence` là số thứ tự kernel cấp cho inode ở lần đầu inode đó được dùng làm futex key, lấy từ một bộ đếm 64-bit toàn máy ([`core.c`, dòng 154-192](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/core.c#L154-L192), [dòng 398-401](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/core.c#L398-L401)). Nó khác số inode (`i_ino`) mà `/proc/<pid>/maps` và `fstat()` in ra. Bộ đếm không cấp lại số cũ, nên inode bị giải phóng rồi cấp cho file khác không tạo ra key trùng.

`FUTEX_WAKE` tính key của bên đánh thức, tìm hash bucket của key đó, rồi chỉ đánh thức waiter có `futex_match()` đúng ([`waitwake.c`, dòng 155-200](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/waitwake.c#L155-L200)). Hai key bằng nhau khi cả ba trường đều bằng nhau ([`futex.h`, dòng 205-218](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/futex.h#L205-L218)). Giá trị trả về là số waiter đã được đánh thức ([futex(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/futex.2.html#return-value)), nên đọc nó là thấy thẳng quyết định của kernel.

Chương trình dưới đây gọi thẳng `futex()`, không qua pthread, và đổi từng đầu vào một: cờ private, cùng hay khác địa chỉ ảo, cùng hay khác process, page của file hay page anonymous. Trước mỗi `FUTEX_WAKE`, chương trình xác nhận waiter đang ngủ trong `futex_wait_queue` qua `/proc/<pid>/task/<tid>/wchan`:

<details>
<summary>Code</summary>

```cpp
// Shows which FUTEX_WAKE reaches which FUTEX_WAIT: the return value of
// FUTEX_WAKE is the number of waiters the kernel found under the same key.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread futex_key.cpp -o futex_key && ./futex_key
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <linux/futex.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

using clock_type = std::chrono::steady_clock;

static long futex(void* addr, int op, int val)
{
    return syscall(SYS_futex, addr, op, val, nullptr, nullptr, 0);
}

static const char* op_name(int op)
{
    return (op & FUTEX_PRIVATE_FLAG) ? "PRIVATE" : "SHARED";
}

// Poll /proc/<pid>/task/<tid>/wchan until the task sleeps in futex_wait_queue.
static bool wait_asleep(pid_t pid, pid_t tid)
{
    std::string path = "/proc/" + std::to_string(pid) + "/task/" +
                       std::to_string(tid) + "/wchan";
    auto end = clock_type::now() + std::chrono::seconds(2);
    while (clock_type::now() < end) {
        std::ifstream f(path);
        std::string w;
        std::getline(f, w);
        if (w == "futex_wait_queue")
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::printf("  ERROR: tid %d not in futex_wait_queue after 2 s\n", tid);
    return false;
}

// Print the /proc/self/maps line of the mapping that starts at addr,
// with runs of spaces collapsed to one.
static void print_maps(const char* who, void* addr)
{
    char start[32];
    std::snprintf(start, sizeof start, "%lx-", (unsigned long)addr);
    std::ifstream f("/proc/self/maps");
    std::string line;
    while (std::getline(f, line)) {
        if (line.compare(0, std::strlen(start), start) != 0)
            continue;
        std::istringstream in(line);
        std::string word, out;
        while (in >> word)
            out += (out.empty() ? "" : " ") + word;
        std::printf("  %s maps: %s\n", who, out.c_str());
        return;
    }
    std::printf("  %s maps: not found\n", who);
}

// One process: a thread waits on wait_addr, the main thread wakes wake_addr.
static void thread_case(const char* label, int* wait_addr, int wait_op,
                        int* wake_addr, int wake_op)
{
    std::atomic<pid_t> tid{0};
    long wait_ret = -1;
    std::thread waiter([&] {
        tid = gettid();
        wait_ret = futex(wait_addr, wait_op, 0);
    });
    while (tid == 0)
        std::this_thread::yield();
    wait_asleep(getpid(), tid);
    long woke = futex(wake_addr, wake_op, 1);
    std::printf("%s %s wait / %s wake: wake returned %ld\n",
                label, op_name(wait_op), op_name(wake_op), woke);
    if (woke == 0) {
        // Wake the waiter through its own key: same address, same flag.
        int own_wake = FUTEX_WAKE | (wait_op & FUTEX_PRIVATE_FLAG);
        long again = futex(wait_addr, own_wake, 1);
        waiter.join();
        std::printf("  cleanup: %s wake on the wait address returned %ld, "
                    "wait returned %ld\n", op_name(own_wake), again, wait_ret);
    } else {
        waiter.join();
        std::printf("  cleanup: none, wait returned %ld\n", wait_ret);
    }
}

// Reap a child: up to 2 s for a normal exit, then SIGKILL.
static void reap(pid_t pid, bool kill_now)
{
    int status = 0;
    if (!kill_now) {
        auto end = clock_type::now() + std::chrono::seconds(2);
        while (clock_type::now() < end) {
            if (waitpid(pid, &status, WNOHANG) == pid) {
                std::printf("  cleanup: none, child exited with status %d\n",
                            WEXITSTATUS(status));
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    std::printf("  cleanup: SIGKILL, child killed by signal %d\n",
                WIFSIGNALED(status) ? WTERMSIG(status) : 0);
}

// Two processes: the child waits on addr, the parent wakes the same address.
static void fork_case(const char* label, int* addr, int wait_op, int wake_op)
{
    print_maps("parent", addr);
    pid_t pid = fork();
    if (pid == 0) {
        print_maps("child ", addr);
        long r = futex(addr, wait_op, 0);
        _exit(r == 0 ? 0 : 1);
    }
    wait_asleep(pid, pid);
    long woke = futex(addr, wake_op, 1);
    std::printf("%s %s wait / %s wake: wake returned %ld\n",
                label, op_name(wait_op), op_name(wake_op), woke);
    reap(pid, woke == 0);
}

int main()
{
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    const int wait_priv = FUTEX_WAIT_PRIVATE, wake_priv = FUTEX_WAKE_PRIVATE;
    const int wait_shr = FUTEX_WAIT, wake_shr = FUTEX_WAKE;
    const size_t len = 4096;

    // A: one memfd page mapped twice in one process.
    int fd = memfd_create("psm", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, len) != 0)
        return 1;
    auto* a1 = (int*)mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    auto* a2 = (int*)mmap(nullptr, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (a1 == MAP_FAILED || a2 == MAP_FAILED)
        return 1;
    print_maps("addr1", a1);
    print_maps("addr2", a2);
    thread_case("A1 one process, two addresses,", a1, wait_priv, a2, wake_priv);
    thread_case("A2 one process, two addresses,", a1, wait_shr, a2, wake_shr);
    thread_case("A3 one process, one address,", a1, wait_shr, a1, wake_priv);
    munmap(a1, len);
    munmap(a2, len);
    close(fd);

    // B: MAP_SHARED|MAP_ANONYMOUS page created before fork().
    auto* b = (int*)mmap(nullptr, len, PROT_READ | PROT_WRITE,
                         MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (b == MAP_FAILED)
        return 1;
    fork_case("B1 two processes, MAP_SHARED anon,", b, wait_priv, wake_priv);
    fork_case("B2 two processes, MAP_SHARED anon,", b, wait_shr, wake_shr);
    munmap(b, len);

    // C: MAP_PRIVATE|MAP_ANONYMOUS page, written once before fork().
    auto* c = (int*)mmap(nullptr, len, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (c == MAP_FAILED)
        return 1;
    *(volatile int*)c = 0;
    fork_case("C  two processes, MAP_PRIVATE anon,", c, wait_shr, wake_shr);
    munmap(c, len);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread futex_key.cpp -o futex_key && ./futex_key
# ->   addr1 maps: 70866c2a1000-70866c2a2000 rw-s 00000000 00:01 16423 /memfd:psm (deleted)
# ->   addr2 maps: 70866c267000-70866c268000 rw-s 00000000 00:01 16423 /memfd:psm (deleted)
# -> A1 one process, two addresses, PRIVATE wait / PRIVATE wake: wake returned 0
# ->   cleanup: PRIVATE wake on the wait address returned 1, wait returned 0
# -> A2 one process, two addresses, SHARED wait / SHARED wake: wake returned 1
# ->   cleanup: none, wait returned 0
# -> A3 one process, one address, SHARED wait / PRIVATE wake: wake returned 0
# ->   cleanup: SHARED wake on the wait address returned 1, wait returned 0
# ->   parent maps: 70866c2a1000-70866c2a2000 rw-s 00000000 00:01 10448 /dev/zero (deleted)
# ->   child  maps: 70866c2a1000-70866c2a2000 rw-s 00000000 00:01 10448 /dev/zero (deleted)
# -> B1 two processes, MAP_SHARED anon, PRIVATE wait / PRIVATE wake: wake returned 0
# ->   cleanup: SIGKILL, child killed by signal 9
# ->   parent maps: 70866c2a1000-70866c2a2000 rw-s 00000000 00:01 10448 /dev/zero (deleted)
# ->   child  maps: 70866c2a1000-70866c2a2000 rw-s 00000000 00:01 10448 /dev/zero (deleted)
# -> B2 two processes, MAP_SHARED anon, SHARED wait / SHARED wake: wake returned 1
# ->   cleanup: none, child exited with status 0
# ->   parent maps: 70866c2a1000-70866c2a2000 rw-p 00000000 00:00 0
# ->   child  maps: 70866c2a1000-70866c2a2000 rw-p 00000000 00:00 0
# -> C  two processes, MAP_PRIVATE anon, SHARED wait / SHARED wake: wake returned 0
# ->   cleanup: SIGKILL, child killed by signal 9
for i in 1 2 3 4 5; do ./futex_key; done | grep '^[ABC]' | sort | uniq -c
# ->       5 A1 one process, two addresses, PRIVATE wait / PRIVATE wake: wake returned 0
# ->       5 A2 one process, two addresses, SHARED wait / SHARED wake: wake returned 1
# ->       5 A3 one process, one address, SHARED wait / PRIVATE wake: wake returned 0
# ->       5 B1 two processes, MAP_SHARED anon, PRIVATE wait / PRIVATE wake: wake returned 0
# ->       5 B2 two processes, MAP_SHARED anon, SHARED wait / SHARED wake: wake returned 1
# ->       5 C  two processes, MAP_PRIVATE anon, SHARED wait / SHARED wake: wake returned 0
```

</details>

<div align="center">

| Ca | Op của waiter, waker | Process | Page và địa chỉ | Key hai bên | `FUTEX_WAKE` trả |
|:---|:---|:---|:---|:---|---:|
| A1 | private, private | Một | memfd, hai địa chỉ | (`mm`, địa chỉ 1) và (`mm`, địa chỉ 2) | 0 |
| A2 | shared, shared | Một | memfd, hai địa chỉ | (`i_sequence` của inode 16423, page 0, offset 0) ở cả hai | 1 |
| A3 | shared, private | Một | memfd, một địa chỉ | (`i_sequence` của inode 16423, page 0, offset 0) và (`mm`, địa chỉ) | 0 |
| B1 | private, private | Hai | `MAP_SHARED` anonymous, cùng địa chỉ | (`mm` của con, địa chỉ) và (`mm` của cha, địa chỉ) | 0 |
| B2 | shared, shared | Hai | `MAP_SHARED` anonymous, cùng địa chỉ | (`i_sequence` của inode 10448, page 0, offset 0) ở cả hai | 1 |
| C | shared, shared | Hai | `MAP_PRIVATE` anonymous, cùng địa chỉ | (`mm` của con, địa chỉ) và (`mm` của cha, địa chỉ) | 0 |

</div>

Mỗi ca ra cùng một kết quả ở cả 5 lần chạy. 16423 và 10448 là số inode (`i_ino`) in trong maps. `i_sequence` không hiện trong maps, nhưng cùng một inode thì có cùng `i_sequence`, nên hai bên của A2 và B2 ra cùng key. Dòng maps cho biết loại page: `rw-s` là mapping shared, và inode khác 0 nghĩa là mapping trỏ tới một file. Dòng của ca C có inode 0 và tên trống, tức mapping anonymous ([proc(5)](https://manpages.ubuntu.com/manpages/jammy/en/man5/proc.5.html#description)). Ba điều rút ra:

- **Cùng page vật lý chưa đủ.** Ở A1, hai địa chỉ ảo trỏ tới cùng page, vì hai dòng maps cùng inode 16423 và offset 0. Nhưng key private chứa địa chỉ ảo, nên hai bên không gặp nhau.
- **Cùng địa chỉ ảo cũng chưa đủ.** Ở B1, cha và con dùng cùng địa chỉ `0x70866c2a1000` và cùng page, nhưng key private chứa `mm`, mà mỗi process có một `mm`. Process cha không đánh thức được waiter này bằng bất kỳ lời gọi futex nào, nên lab phải dọn bằng `SIGKILL`.
- **Hai bên phải dùng cùng loại key.** Ở A3, waiter tính key theo inode, waker tính theo `mm`, nên không gặp nhau dù cùng địa chỉ và cùng process.

Hình dưới đặt ca B1 cạnh ca B2: cùng page, cùng địa chỉ ảo, chỉ khác cờ private. Có cờ, cha và con tính ra hai key khác nhau vì khác `mm`. Không có cờ, kernel tra page, lấy inode của `/dev/zero (deleted)`, và hai process ra cùng một key.

<p align="center">
  <img src="images/futex_key.svg" alt="Ca B1: hai key private chứa mm khác nhau nên FUTEX_WAKE_PRIVATE trả 0; ca B2: get_user_pages_fast ra page của /dev/zero inode 10448, key gồm i_sequence của inode đó, hai process cùng một key nên FUTEX_WAKE trả 1">
</p>

Theo comment ở nhánh private, key private rẻ hơn vì kernel không phải tra page. Mục 7 đo được 77.9 ns cho một `FUTEX_WAKE_PRIVATE` khi không có waiter, so với 119.0 ns cho `FUTEX_WAKE` shared trên page anonymous private và 120.4 ns trên page shmem.

### 4.2. Lối tắt một thread trong glibc

glibc lock mutex private trong process chỉ có một thread bằng một lệnh ghi thường, không có lệnh atomic ([`pthread_mutex_lock.c`, dòng 33-49](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L33-L49)):

```c
  int private = PTHREAD_MUTEX_PSHARED (mutex);
  if (private == LLL_PRIVATE && SINGLE_THREAD_P && mutex->__data.__lock == 0)
    mutex->__data.__lock = 1;
  else
    lll_lock (mutex->__data.__lock, private);
```

Unlock cũng vậy. Mutex private trong process một thread được unlock bằng lệnh ghi thường `__lock = 0`, không xem có ai chờ không ([`pthread_mutex_unlock.c`, dòng 31-45](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L31-L45)). Comment ở chỗ lock nói rõ lối tắt chỉ dành cho mutex private: *"For process-shared mutexes, the mutex could be in a shared mapping, so synchronization with another process is needed even without any threads."*

`SINGLE_THREAD_P` đọc cờ "process đã có thread thứ hai". `single-thread.h` có hai cách cài macro này: đọc trường `header.multiple_threads` trong TCB của thread, hay đọc biến toàn cục `__libc_multiple_threads` ([`single-thread.h`, dòng 22-40](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/single-thread.h#L22-L40)). Mã máy của `pthread_mutex_lock` trong libc của máy đo dùng cách thứ nhất: nó đọc `%fs:0x18` (mục 3.3 của [mutex.md](../../mutex.md)), tức trường `multiple_threads` trong TCB ([`tls.h`, dòng 42-49](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86_64/nptl/tls.h#L42-L49)). `pthread_create()` bật cờ ở thread gọi nó ([`pthread_create.c`, dòng 882-885](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_create.c#L882-L885)) và ở thread mới ([`allocatestack.c`, dòng 416-420](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/allocatestack.c#L416-L420)). Cờ không bị tắt khi thread thứ hai kết thúc. Lab ở mục 7 cho thấy điều đó. Với mutex private, process đã tạo rồi join thread thứ hai vẫn tốn 11.6 ns mỗi cặp lock + unlock, ngang 11.7 ns lúc thread đó còn sống. Process chưa từng tạo thread chỉ tốn 2.8 ns.

Trong một process, lối tắt đúng, vì không thread nào khác chạm vào mutex. Đặt mutex private vào shared memory cho hai process một thread thì hai lần lock ở hai process là hai lần đọc rồi ghi không atomic trên cùng một word. Có hai cách hỏng. Cách thứ nhất là cả hai cùng vào critical section:

<div align="center">

| Bước | Process A | Process B | `__lock` | `__owner` |
|---:|:---|:---|---:|:---|
| 1 | Đọc `__lock`, thấy 0 | | 0 | 0 |
| 2 | | Đọc `__lock`, thấy 0 | 0 | 0 |
| 3 | Ghi `__lock = 1`, ghi TID vào `__owner`, vào critical section | | 1 | TID của A |
| 4 | | Ghi `__lock = 1`, tới `assert`, thấy `__owner` khác 0, gọi `abort()` | 1 | TID của A |

</div>

Bước 4 là dòng `assert (mutex->__data.__owner == 0)` ngay sau lời gọi lock ở nhánh mutex thường ([`pthread_mutex_lock.c`, dòng 88-95](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L88-L95)). `__owner` chỉ được gán TID ở [dòng 167-170](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L167-L170). Nếu B qua `assert` trước khi A kịp ghi `__owner`, cả hai process cùng ở trong critical section mà `assert` không bắt được. Đó là các lần mất cập nhật (lost update) ở mục 5.2.

Cách thứ hai là mất lời đánh thức (lost wakeup):

<div align="center">

| Bước | Process A | Process B | `__lock` |
|---:|:---|:---|---:|
| 1 | Lock: ghi thường `__lock = 1` | | 1 |
| 2 | | Lock: thấy `__lock` khác 0, đổi thành 2, rồi `FUTEX_WAIT_PRIVATE` | 2 |
| 3 | Unlock: ghi thường `__lock = 0`, không gọi futex | | 0 |
| 4 | | Vẫn ngủ trong kernel, không ai đánh thức | 0 |

</div>

Bước 2 là `__lll_lock_wait()` ([`lowlevellock.c`, dòng 39-51](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/lowlevellock.c#L39-L51)). Nếu process A có thêm thread, A đi đường atomic, và unlock của A có gọi `FUTEX_WAKE_PRIVATE` ([`lowlevellock.h`, dòng 145-158](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock.h#L145-L158)). Lời gọi đó vẫn không tới B, vì key private chứa `mm` của A (ca B1 ở mục 4.1). Mục 5 đo cả hai trường hợp.

### 4.3. `std::atomic::wait()` giữa hai process

C++20 `std::atomic::wait()` và `notify_one()` cũng dùng futex, nhưng với libstdc++ 11 chúng không thay được mutex dùng chung giữa process. Futex bên dưới không có lỗi. Lỗi nằm ở chỗ `notify_one()` chỉ gọi futex khi chính process gọi nó đang có waiter, theo một bảng đếm nằm trong vùng nhớ riêng của process đó.

Chương trình dưới đây đặt một `std::atomic<int>` trong vùng `MAP_SHARED | MAP_ANONYMOUS` tạo trước `fork()`. Ở chế độ `process`, process con gọi `wait(0)`, còn process cha đợi tới khi con ngủ trong futex rồi gọi `store(1)` và `notify_one()`. Chế độ `thread` làm y hệt với waiter là một thread cùng process. Chế độ `raw_wake` gọi thêm `FUTEX_WAKE` bằng tay sau `notify_one()`. Chế độ `same_bucket` như `process`, nhưng trước đó process cha cho một thread của mình chờ trên một atomic thứ hai, đặt sau atomic thứ nhất 64 byte:

<details>
<summary>Code</summary>

```cpp
// std::atomic<int>::wait/notify_one (libstdc++ 11) on an atomic in
// MAP_SHARED|MAP_ANONYMOUS memory: notify_one() wakes a waiter thread in the
// same process but not a waiter in a forked child; a raw FUTEX_WAKE does.
// same_bucket: a parent thread waits on a second atomic 64 bytes away (same
// waiter pool index), so the parent's notify_one() on the first atomic does
// call FUTEX_WAKE and the child wakes.
// Build and run:
//   g++ -std=c++20 -O2 -Wall -Wextra -pthread atomic_wait.cpp -o atomic_wait
//   ./atomic_wait process|thread|raw_wake|same_bucket

#include <linux/futex.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <thread>

// Poll /proc/.../syscall (up to 2 s) until the task sleeps in futex().
static bool in_futex(const char* path, unsigned long* addr, long* op) {
    for (int ms = 0; ms < 2000; ++ms) {
        FILE* f = std::fopen(path, "r");
        if (f) {
            long nr = -1;
            int n = std::fscanf(f, "%ld %lx %lx", &nr, addr, op);
            std::fclose(f);
            if (n == 3 && nr == SYS_futex)
                return true;
        }
        usleep(1000);
    }
    return false;
}

static void read_wchan(const char* path, char* buf, size_t len) {
    std::snprintf(buf, len, "?");
    FILE* f = std::fopen(path, "r");
    if (!f)
        return;
    size_t n = std::fread(buf, 1, len - 1, f);
    buf[n] = '\0';
    std::fclose(f);
}

// Poll waitpid (up to ms milliseconds) until the child exits.
static bool reaped(pid_t pid, int ms) {
    for (int i = 0; i < ms; ++i) {
        if (waitpid(pid, nullptr, WNOHANG) == pid)
            return true;
        usleep(1000);
    }
    return false;
}

static int run_thread(std::atomic<int>* a) {
    std::atomic<pid_t> tid{0};
    std::atomic<bool> done{false};
    std::thread t([&] {
        tid = gettid();
        a->wait(0);
        std::printf("waiter: woke, value %d\n", a->load());
        done = true;
    });
    for (int ms = 0; ms < 2000 && tid == 0; ++ms)
        usleep(1000);

    char path[64];
    std::snprintf(path, sizeof path, "/proc/self/task/%d/syscall", tid.load());
    unsigned long addr = 0;
    long op = -1;
    if (!in_futex(path, &addr, &op)) {
        std::printf("waiter: not in futex after 2 s\n");
        _exit(1);
    }
    std::printf("waiter tid %d in futex: addr 0x%lx, op %ld\n", tid.load(), addr, op);

    a->store(1);
    a->notify_one();
    std::printf("main: store(1), notify_one() done\n");
    for (int ms = 0; ms < 1000 && !done; ++ms)
        usleep(1000);
    if (!done) {
        char wchan[64];
        std::snprintf(path, sizeof path, "/proc/self/task/%d/wchan", tid.load());
        read_wchan(path, wchan, sizeof wchan);
        std::printf("waiter: still asleep 1 s after notify_one(), wchan %s\n", wchan);
        _exit(1);  // ends the stuck thread too
    }
    t.join();
    return 0;
}

static int run_process(std::atomic<int>* a, bool raw_wake) {
    pid_t pid = fork();
    if (pid < 0) {
        std::perror("fork");
        return 1;
    }
    if (pid == 0) {
        a->wait(0);
        std::printf("waiter: woke, value %d\n", a->load());
        _exit(0);
    }

    char path[64];
    std::snprintf(path, sizeof path, "/proc/%d/syscall", pid);
    unsigned long addr = 0;
    long op = -1;
    if (!in_futex(path, &addr, &op)) {
        std::printf("waiter: not in futex after 2 s\n");
        kill(pid, SIGKILL);
        waitpid(pid, nullptr, 0);
        return 1;
    }
    std::printf("waiter pid %d in futex: addr 0x%lx, op %ld\n", pid, addr, op);

    a->store(1);
    a->notify_one();
    std::printf("parent: store(1), notify_one() done\n");
    if (reaped(pid, 1000))
        return 0;

    char wchan[64];
    std::snprintf(path, sizeof path, "/proc/%d/wchan", pid);
    read_wchan(path, wchan, sizeof wchan);
    std::printf("waiter: still asleep 1 s after notify_one(), wchan %s\n", wchan);

    if (raw_wake) {
        // Same flags as the waiter's op, command FUTEX_WAKE.
        int wake = (op & FUTEX_PRIVATE_FLAG) | FUTEX_WAKE;
        long r = syscall(SYS_futex, a, wake, 1, nullptr, nullptr, 0);
        bool woke = reaped(pid, 1000);
        std::printf("parent: futex(addr, op %d, 1) returned %ld\n", wake, r);
        if (woke)
            return 0;
        std::printf("waiter: still asleep 1 s after raw wake\n");
    }

    kill(pid, SIGKILL);
    waitpid(pid, nullptr, 0);
    std::printf("parent: killed waiter\n");
    return 0;
}

// Index that libstdc++ 11 __waiter_pool_base::_S_for() picks for an address.
static unsigned long pool_index(const void* p) {
    return (reinterpret_cast<uintptr_t>(p) >> 2) % 16;
}

// A parent thread sleeps on b, then run_process() forks a waiter on a.
static int run_same_bucket(std::atomic<int>* a, std::atomic<int>* b) {
    std::printf("second atomic at %p, pool index %lu and %lu\n",
                static_cast<void*>(b), pool_index(a), pool_index(b));
    std::atomic<pid_t> tid{0};
    std::thread t([&] {
        tid = gettid();
        b->wait(0);
        std::printf("parent thread: woke, value %d\n", b->load());
    });
    for (int ms = 0; ms < 2000 && tid == 0; ++ms)
        usleep(1000);

    char path[64];
    std::snprintf(path, sizeof path, "/proc/self/task/%d/syscall", tid.load());
    unsigned long addr = 0;
    long op = -1;
    if (!in_futex(path, &addr, &op)) {
        std::printf("parent thread: not in futex after 2 s\n");
        _exit(1);
    }
    std::printf("parent thread tid %d in futex: addr 0x%lx, op %ld\n", tid.load(), addr, op);

    int rc = run_process(a, false);
    b->store(1);
    b->notify_one();
    t.join();
    return rc;
}

int main(int argc, char** argv) {
    const char* mode = argc > 1 ? argv[1] : "";
    bool thread = std::strcmp(mode, "thread") == 0;
    bool raw_wake = std::strcmp(mode, "raw_wake") == 0;
    bool same_bucket = std::strcmp(mode, "same_bucket") == 0;
    if (!thread && !raw_wake && !same_bucket && std::strcmp(mode, "process") != 0) {
        std::fprintf(stderr, "usage: %s process|thread|raw_wake|same_bucket\n", argv[0]);
        return 2;
    }
    std::setvbuf(stdout, nullptr, _IOLBF, 0);

    const size_t map_len = 4096;
    void* mem = mmap(nullptr, map_len, PROT_READ | PROT_WRITE,
                     MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) {
        std::perror("mmap");
        return 1;
    }
    auto* a = new (mem) std::atomic<int>(0);
    // 64 bytes = 16 ints, so (addr >> 2) % 16 is the same for a and b.
    auto* b = new (static_cast<char*>(mem) + 64) std::atomic<int>(0);
    std::printf("atomic at %p, mode %s\n", static_cast<void*>(a), mode);

    int rc;
    if (same_bucket)
        rc = run_same_bucket(a, b);
    else
        rc = thread ? run_thread(a) : run_process(a, raw_wake);
    munmap(mem, map_len);
    return rc;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++20 -O2 -Wall -Wextra -pthread atomic_wait.cpp -o atomic_wait
for m in process thread raw_wake same_bucket; do
  strace -f -e trace=futex -o $m.log ./atomic_wait $m | tee $m.out
  grep -F "$(sed -n 's/.*atomic at \([^,]*\),.*/\1/p' $m.out)" $m.log
done
# -> atomic at 0x705e42ba7000, mode process
# -> waiter pid 1002387 in futex: addr 0x705e42ba7000, op 0
# -> parent: store(1), notify_one() done
# -> waiter: still asleep 1 s after notify_one(), wchan futex_wait_queue
# -> parent: killed waiter
# -> 1002387 futex(0x705e42ba7000, FUTEX_WAIT, 0, NULL) = ?
# -> atomic at 0x724197fd1000, mode thread
# -> waiter tid 1002430 in futex: addr 0x724197fd1000, op 0
# -> main: store(1), notify_one() done
# -> waiter: woke, value 1
# -> 1002430 futex(0x724197fd1000, FUTEX_WAIT, 0, NULL <unfinished ...>
# -> 1002429 futex(0x724197fd1000, FUTEX_WAKE, 1) = 1
# -> atomic at 0x78f068ba8000, mode raw_wake
# -> waiter pid 1002438 in futex: addr 0x78f068ba8000, op 0
# -> parent: store(1), notify_one() done
# -> waiter: still asleep 1 s after notify_one(), wchan futex_wait_queue
# -> waiter: woke, value 1
# -> parent: futex(addr, op 1, 1) returned 1
# -> 1002438 futex(0x78f068ba8000, FUTEX_WAIT, 0, NULL <unfinished ...>
# -> 1002437 futex(0x78f068ba8000, FUTEX_WAKE, 1) = 1
# -> atomic at 0x7b1452bce000, mode same_bucket
# -> second atomic at 0x7b1452bce040, pool index 0 and 0
# -> parent thread tid 1002462 in futex: addr 0x7b1452bce040, op 0
# -> waiter pid 1002463 in futex: addr 0x7b1452bce000, op 0
# -> parent: store(1), notify_one() done
# -> waiter: woke, value 1
# -> parent thread: woke, value 1
# -> 1002462 futex(0x7b1452bce040, FUTEX_WAIT, 0, NULL <unfinished ...>
# -> 1002463 futex(0x7b1452bce000, FUTEX_WAIT, 0, NULL <unfinished ...>
# -> 1002461 futex(0x7b1452bce000, FUTEX_WAKE, 1) = 1
# -> 1002461 futex(0x7b1452bce040, FUTEX_WAKE, 1) = 1
for m in process thread raw_wake same_bucket; do
  echo "$m: $(for i in 1 2 3 4 5; do ./atomic_wait $m; done | grep -c '^waiter: woke') of 5 woke"
done
# -> process: 0 of 5 woke
# -> thread: 5 of 5 woke
# -> raw_wake: 5 of 5 woke
# -> same_bucket: 5 of 5 woke
```

</details>

Futex của waiter không có lỗi. Op 0 là `FUTEX_WAIT` không có cờ private, nên key tính theo inode của page shmem (mục 4.1). Vì vậy `FUTEX_WAKE` gọi bằng tay ở chế độ `raw_wake` đánh thức process con ngay, 5 trên 5 lần. Op không có cờ private vì libstdc++ chỉ thêm `FUTEX_PRIVATE_FLAG` khi có macro `_GLIBCXX_HAVE_LINUX_FUTEX_PRIVATE` ([`atomic_wait.h`, dòng 86-124](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/atomic_wait.h#L86-L124)).

Ở chế độ `process`, strace không có dòng `FUTEX_WAKE` nào, và process con không thức lần nào trong 5 lần chạy. libstdc++ 11 đếm số waiter trong một bảng 16 phần tử là biến `static` của hàm `_S_for()`, và chọn phần tử bằng `(addr >> 2) % 16` ([`atomic_wait.h`, dòng 248-255](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/atomic_wait.h#L248-L255)). Notify chỉ gọi futex khi bộ đếm của phần tử đó khác 0 ([dòng 209-245](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/atomic_wait.h#L209-L245), [dòng 455-461](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/atomic_wait.h#L455-L461)). Process con tăng bộ đếm trong vùng nhớ riêng của nó ([fork(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/fork.2.html#description)), nên bộ đếm ở process cha vẫn là 0.

Chế độ `same_bucket` đổi đúng bộ đếm đó. Hai atomic cách nhau 64 byte nên rơi vào cùng phần tử 0 của bảng (dòng `pool index 0 and 0`). Thread chờ trên atomic thứ hai làm bộ đếm của phần tử 0 ở process cha bằng 1. `notify_one()` trên atomic thứ nhất vì vậy gọi `FUTEX_WAKE`, kernel trả 1, và process con thức dậy cả 5 lần. Waiter ở process khác được đánh thức hay không vì thế phụ thuộc một thread không liên quan trong process gọi notify, không phải điều libstdc++ bảo đảm.

Dòng strace kết thúc bằng `= ?` là lời gọi `FUTEX_WAIT` của process con chưa trả về khi process cha `kill()` nó. strace in `= ?` khi process kết thúc lúc syscall chưa trả về ([`strace.c`, dòng 3161-3190](https://github.com/strace/strace/blob/v5.16/src/strace.c#L3161-L3190)).

## 5. Kết quả đo

### 5.1. Lời đánh thức giữa hai process

Lời đánh thức chỉ tới process kia khi mutex có thuộc tính dùng chung. Chương trình dưới đây cho holder lock mutex, rồi mới cho waiter lock. Process cha đọc `/proc/<pid>/task/<tid>/syscall` của waiter, file cho số system call đang chạy và các tham số của nó ([proc(5)](https://manpages.ubuntu.com/manpages/jammy/en/man5/proc.5.html#description)). Khi waiter ngủ trong futex, tức system call số 202 trên x86-64 ([`syscall_64.tbl`, dòng 213](https://elixir.bootlin.com/linux/v6.8/source/arch/x86/entry/syscalls/syscall_64.tbl#L213)) và trạng thái `S`, cha in op, val và `__lock`, rồi mới cho holder unlock. Waiter không có khóa sau 1 s thì cha in `HANG`. Bốn chế độ:

<div align="center">

| Chế độ | Holder và waiter | Thuộc tính |
|:---|:---|:---|
| `threads` | Hai thread của một process | Mặc định |
| `shared` | Hai process con | `PTHREAD_PROCESS_SHARED` |
| `private` | Hai process con, mỗi process một thread | Mặc định |
| `private_mt` | Như `private`, mỗi process thêm một thread rảnh | Mặc định |

</div>

<details>
<summary>Code</summary>

```cpp
// Shows that the futex wake sent by pthread_mutex_unlock reaches a waiter in
// another process only when the mutex is PTHREAD_PROCESS_SHARED.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread handoff.cpp -o handoff && ./handoff shared
// Modes:
//   threads     holder and waiter are two threads of one process, default mutex
//   shared      two processes, PTHREAD_PROCESS_SHARED mutex in MAP_SHARED memory
//   private     two single-threaded processes, default mutex in MAP_SHARED memory
//   private_mt  like private, but each process first starts one idle thread

#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>

// Lives in MAP_SHARED memory, so parent and children see the same fields.
struct area {
    pthread_mutex_t mtx;
    std::atomic<int> held{0};     // holder owns the mutex
    std::atomic<int> release{0};  // parent tells the holder to unlock
    std::atomic<int> got{0};      // waiter owns the mutex
    std::atomic<int> holder_tid{0};
    std::atomic<int> waiter_tid{0};
    std::atomic<long long> unlock_ns{0};
    std::atomic<long long> lock_ns{0};
};

static area* a;

static long long now_ns() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

// Spin until the flag is non-zero; false after limit_ms.
static bool wait_flag(const std::atomic<int>& flag, long long limit_ms) {
    const long long end = now_ns() + limit_ms * 1000000;
    while (flag.load() == 0) {
        if (now_ns() > end) {
            return false;
        }
        __builtin_ia32_pause();
    }
    return true;
}

static void holder() {
    a->holder_tid = gettid();
    pthread_mutex_lock(&a->mtx);
    a->held = 1;
    wait_flag(a->release, 5000);
    a->unlock_ns = now_ns();
    pthread_mutex_unlock(&a->mtx);
}

static void waiter() {
    if (!wait_flag(a->held, 5000)) {
        return;
    }
    a->waiter_tid = gettid();
    pthread_mutex_lock(&a->mtx);
    a->lock_ns = now_ns();
    a->got = 1;
    pthread_mutex_unlock(&a->mtx);
}

static void* idle(void*) {
    for (;;) {
        pause();
    }
}

static pid_t spawn(void (*role)(), bool idle_thread) {
    const pid_t pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        if (idle_thread) {
            pthread_t t;
            pthread_create(&t, nullptr, idle, nullptr);
        }
        role();
        _exit(0);
    }
    return pid;
}

// Reads a small /proc file without the trailing newline; false if open fails.
static bool read_file(const std::string& path, std::string& out) {
    FILE* f = std::fopen(path.c_str(), "r");
    if (f == nullptr) {
        return false;
    }
    char buf[256];
    const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
    std::fclose(f);
    buf[n] = '\0';
    out = buf;
    while (!out.empty() && out.back() == '\n') {
        out.pop_back();
    }
    return true;
}

static int lock_word() {
    return __atomic_load_n(&a->mtx.__data.__lock, __ATOMIC_RELAXED);
}

// Waits up to 2 s until the waiter sleeps in futex(): syscall 202, state S.
static bool watch(pid_t pid) {
    const long long end = now_ns() + 2000000000LL;
    while (a->waiter_tid == 0) {
        if (now_ns() > end) {
            std::printf("waiter never started\n");
            return false;
        }
    }
    std::printf("tids: holder %d, waiter %d\n", a->holder_tid.load(), a->waiter_tid.load());
    const std::string task = "/proc/" + std::to_string(pid) + "/task/" +
                             std::to_string(a->waiter_tid.load());
    std::string sc, st;
    while (now_ns() <= end) {
        if (!read_file(task + "/syscall", sc) || !read_file(task + "/stat", st)) {
            std::printf("cannot read %s/syscall: %s\n", task.c_str(), std::strerror(errno));
            return false;
        }
        const size_t paren = st.rfind(')');
        const char state = paren + 2 < st.size() ? st[paren + 2] : '?';
        char nr[32], addr[32], op[32], val[32];
        if (std::sscanf(sc.c_str(), "%31s %31s %31s %31s", nr, addr, op, val) == 4 &&
            std::strcmp(nr, "202") == 0 && state == 'S') {
            std::printf("waiter asleep: syscall %s, op %s, val %s, __lock %d\n",
                        nr, op, val, lock_word());
            return true;
        }
    }
    std::printf("waiter not asleep in futex after 2 s: syscall %s\n", sc.c_str());
    return false;
}

// Waits up to 1 s for pid to exit, then kills it.
static void reap(pid_t pid) {
    const long long end = now_ns() + 1000000000LL;
    while (waitpid(pid, nullptr, WNOHANG) == 0) {
        if (now_ns() > end) {
            kill(pid, SIGKILL);
            waitpid(pid, nullptr, 0);
            return;
        }
    }
}

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    const bool threads = mode == "threads";
    const bool shared = mode == "shared";
    const bool private_mt = mode == "private_mt";
    if (!threads && !shared && !private_mt && mode != "private") {
        std::fprintf(stderr, "usage: handoff threads|shared|private|private_mt\n");
        return 2;
    }

    void* mem = mmap(nullptr, sizeof(area), PROT_READ | PROT_WRITE,
                     MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) {
        std::perror("mmap");
        return 1;
    }
    a = new (mem) area;
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    if (shared) {
        pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
    }
    pthread_mutex_init(&a->mtx, &attr);
    pthread_mutexattr_destroy(&attr);

    std::string scope = "?";
    read_file("/proc/sys/kernel/yama/ptrace_scope", scope);
    std::printf("mode %s, mutex at %p, ptrace_scope %s\n", mode.c_str(),
                static_cast<void*>(&a->mtx), scope.c_str());
    std::fflush(stdout);

    pthread_t th, tw;
    pid_t holder_pid = 0, waiter_pid = 0;
    if (threads) {
        pthread_create(&th, nullptr, [](void*) -> void* { holder(); return nullptr; }, nullptr);
        pthread_create(&tw, nullptr, [](void*) -> void* { waiter(); return nullptr; }, nullptr);
    } else {
        holder_pid = spawn(holder, private_mt);
        waiter_pid = spawn(waiter, private_mt);
    }

    const pid_t pid = threads ? getpid() : waiter_pid;
    watch(pid);
    a->release = 1;
    if (wait_flag(a->got, 1000)) {
        std::printf("OK %s: waiter has the lock %lld us after holder unlock\n", mode.c_str(),
                    (a->lock_ns - a->unlock_ns) / 1000);
    } else {
        std::string wchan = "?";
        read_file("/proc/" + std::to_string(pid) + "/task/" +
                      std::to_string(a->waiter_tid.load()) + "/wchan", wchan);
        std::printf("HANG %s: waiter still blocked 1 s after release, wchan %s, __lock %d\n",
                    mode.c_str(), wchan.c_str(), lock_word());
        std::fflush(stdout);
        if (threads) {
            _exit(1);
        }
        kill(waiter_pid, SIGKILL);
    }
    std::fflush(stdout);

    if (threads) {
        pthread_join(th, nullptr);
        pthread_join(tw, nullptr);
    } else {
        reap(holder_pid);
        reap(waiter_pid);
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread handoff.cpp -o handoff
cut -d' ' -f1-3 /proc/loadavg
# -> 3.50 3.20 3.00
cat /sys/class/power_supply/AC/online
# -> 0
cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
# -> powersave
cat /sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference
# -> balance_performance
cat /sys/devices/system/cpu/intel_pstate/no_turbo
# -> 0
strace -f -e trace=futex -o threads.log ./handoff threads
# -> mode threads, mutex at 0x7787d4c2d000, ptrace_scope 1
# -> tids: holder 790005, waiter 790006
# -> waiter asleep: syscall 202, op 0x80, val 0x2, __lock 2
# -> OK threads: waiter has the lock 73 us after holder unlock
grep -e 'futex(0x7787d4c2d000' -e 'futex resumed' threads.log
# -> 790006 futex(0x7787d4c2d000, FUTEX_WAIT_PRIVATE, 2, NULL <unfinished ...>
# -> 790005 futex(0x7787d4c2d000, FUTEX_WAKE_PRIVATE, 1 <unfinished ...>
# -> 790006 <... futex resumed>)             = 0
# -> 790005 <... futex resumed>)             = 1
# -> 790006 futex(0x7787d4c2d000, FUTEX_WAKE_PRIVATE, 1) = 0
strace -f -e trace=futex -o shared.log ./handoff shared
# -> mode shared, mutex at 0x709a4d242000, ptrace_scope 1
# -> tids: holder 790019, waiter 790020
# -> waiter asleep: syscall 202, op 0x0, val 0x2, __lock 2
# -> OK shared: waiter has the lock 54 us after holder unlock
grep -e 'futex(0x709a4d242000' -e 'futex resumed' shared.log
# -> 790020 futex(0x709a4d242000, FUTEX_WAIT, 2, NULL <unfinished ...>
# -> 790019 futex(0x709a4d242000, FUTEX_WAKE, 1) = 1
# -> 790020 <... futex resumed>)             = 0
# -> 790020 futex(0x709a4d242000, FUTEX_WAKE, 1) = 0
strace -f -e trace=futex -o private.log ./handoff private
# -> mode private, mutex at 0x78fca1340000, ptrace_scope 1
# -> tids: holder 790033, waiter 790034
# -> waiter asleep: syscall 202, op 0x80, val 0x2, __lock 2
# -> HANG private: waiter still blocked 1 s after release, wchan futex_wait_queue, __lock 0
grep -e 'futex(0x78fca1340000' -e 'futex resumed' private.log
# -> 790034 futex(0x78fca1340000, FUTEX_WAIT_PRIVATE, 2, NULL <unfinished ...>
# -> 790034 <... futex resumed>)             = ?
strace -f -e trace=futex -o private_mt.log ./handoff private_mt
# -> mode private_mt, mutex at 0x7a9c089b4000, ptrace_scope 1
# -> tids: holder 790069, waiter 790070
# -> waiter asleep: syscall 202, op 0x80, val 0x2, __lock 2
# -> HANG private_mt: waiter still blocked 1 s after release, wchan futex_wait_queue, __lock 0
grep -e 'futex(0x7a9c089b4000' -e 'futex resumed' private_mt.log
# -> 790070 futex(0x7a9c089b4000, FUTEX_WAIT_PRIVATE, 2, NULL <unfinished ...>
# -> 790069 futex(0x7a9c089b4000, FUTEX_WAKE_PRIVATE, 1) = 0
# -> 790070 <... futex resumed>)             = ?
for i in 1 2 3 4 5; do ./handoff threads | grep -E '^(OK|HANG)'; done
# -> OK threads: waiter has the lock 5 us after holder unlock
# -> OK threads: waiter has the lock 6 us after holder unlock
# -> OK threads: waiter has the lock 6 us after holder unlock
# -> OK threads: waiter has the lock 5 us after holder unlock
# -> OK threads: waiter has the lock 5 us after holder unlock
for i in 1 2 3 4 5; do ./handoff shared | grep -E '^(OK|HANG)'; done
# -> OK shared: waiter has the lock 9 us after holder unlock
# -> OK shared: waiter has the lock 13 us after holder unlock
# -> OK shared: waiter has the lock 12 us after holder unlock
# -> OK shared: waiter has the lock 11 us after holder unlock
# -> OK shared: waiter has the lock 9 us after holder unlock
for i in 1 2 3 4 5; do ./handoff private | grep -E '^(OK|HANG)'; done
# -> HANG private: waiter still blocked 1 s after release, wchan futex_wait_queue, __lock 0
# -> HANG private: waiter still blocked 1 s after release, wchan futex_wait_queue, __lock 0
# -> HANG private: waiter still blocked 1 s after release, wchan futex_wait_queue, __lock 0
# -> HANG private: waiter still blocked 1 s after release, wchan futex_wait_queue, __lock 0
# -> HANG private: waiter still blocked 1 s after release, wchan futex_wait_queue, __lock 0
for i in 1 2 3 4 5; do ./handoff private_mt | grep -E '^(OK|HANG)'; done
# -> HANG private_mt: waiter still blocked 1 s after release, wchan futex_wait_queue, __lock 0
# -> HANG private_mt: waiter still blocked 1 s after release, wchan futex_wait_queue, __lock 0
# -> HANG private_mt: waiter still blocked 1 s after release, wchan futex_wait_queue, __lock 0
# -> HANG private_mt: waiter still blocked 1 s after release, wchan futex_wait_queue, __lock 0
# -> HANG private_mt: waiter still blocked 1 s after release, wchan futex_wait_queue, __lock 0
```

</details>

<div align="center">

| Chế độ | Waiter ngủ bằng | Holder đánh thức bằng | `FUTEX_WAKE` trả | Kết quả, 5 lần chạy |
|:---|:---|:---|---:|:---|
| `threads` | `FUTEX_WAIT_PRIVATE` (`0x80`) | `FUTEX_WAKE_PRIVATE` | 1 | OK cả 5, median 5 µs |
| `shared` | `FUTEX_WAIT` (`0x0`) | `FUTEX_WAKE` | 1 | OK cả 5, median 11 µs |
| `private` | `FUTEX_WAIT_PRIVATE` (`0x80`) | Không gọi futex | không có | HANG cả 5 |
| `private_mt` | `FUTEX_WAIT_PRIVATE` (`0x80`) | `FUTEX_WAKE_PRIVATE` | 0 | HANG cả 5 |

</div>

- Ở cả `threads` và `private_mt`, waiter gọi `FUTEX_WAIT_PRIVATE` và holder gọi `FUTEX_WAKE_PRIVATE` trên cùng địa chỉ của mutex. Hai chế độ chỉ khác ở chỗ holder và waiter cùng process hay khác process: cùng process thì `FUTEX_WAKE_PRIVATE` trả 1, khác process thì trả 0 (ca B1 ở mục 4.1).
- `private`: holder không gọi futex lần nào, vì process của nó chỉ có một thread nên unlock là lệnh ghi thường (mục 4.2). Dòng `HANG` có `__lock 0`: mutex đã mở, mà waiter vẫn ngủ trong kernel. Đây là mất lời đánh thức, không phải deadlock.
- Op của waiter chỉ phụ thuộc thuộc tính của mutex: `0x80` ở ba chế độ dùng mutex mặc định, `0x0` ở `shared`.
- val `0x2` là giá trị waiter vừa ghi vào `__lock`. Kernel chỉ cho waiter ngủ khi `__lock` vẫn bằng giá trị đó (mục 3.1 của [mutex.md](../../mutex.md)).
- Thời gian từ lúc holder unlock tới lúc waiter có khóa, xếp tăng dần, là 5, 5, 5, 6, 6 µs với hai thread (median 5 µs) và 9, 9, 11, 12, 13 µs với hai process (median 11 µs). Lab không ghim CPU, và máy chạy pin. Dưới strace, hai số này là 73 µs và 54 µs, nên chỉ so các lần chạy không có strace.
- Ở `threads` và `shared`, waiter cũng gọi một `FUTEX_WAKE` trả 0 khi unlock, vì nó có khóa với `__lock` bằng 2 (mục 3.4).
- Dòng strace kết thúc bằng `= ?` ở `private` và `private_mt` là lời gọi `FUTEX_WAIT` của waiter chưa trả về khi process cha `kill()` nó (mục 4.3).
- `ptrace_scope 1` được in vì file `syscall` của process khác chỉ đọc được khi qua kiểm quyền ptrace ([proc(5)](https://manpages.ubuntu.com/manpages/jammy/en/man5/proc.5.html#Files_and_directories)). Ở mức 1, process chỉ qua kiểm này với process con cháu của nó ([ptrace(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/ptrace.2.html#/proc/sys/kernel/yama/ptrace_scope)). Ở ba chế độ dùng hai process, holder và waiter là con của process đọc file, nên lab đọc được.

### 5.2. Counter dùng chung

Chương trình dưới đây `fork()` hai worker. Mỗi worker tăng một `long counter` trong shared memory 1000000 lần dưới mutex, và ghi số lần đã xong vào ô `done` của riêng nó. Process cha chờ tối đa 1 s, dư nhiều so với 99.4 ms (median 5 lần) của một lần chạy đúng. Rồi cha in `OK`, `WRONG`, `CRASH` hay `HANG`, kèm `lost = done - counter`, tức số lần tăng đã xong mà không còn trong counter. Chế độ `shared` có thuộc tính, `private` bỏ đúng dòng `pthread_mutexattr_setpshared()`, còn `private_mt` thêm một thread rảnh cho mỗi worker:

<details>
<summary>Code</summary>

```cpp
// Shows what happens to a counter shared by two forked processes when its
// pthread mutex is not PTHREAD_PROCESS_SHARED. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread fork_counter.cpp -o fork_counter && ./fork_counter shared
// Modes:
//   shared      mutex attr has PTHREAD_PROCESS_SHARED
//   private     same code without the pthread_mutexattr_setpshared() line
//   private_mt  like private, each worker first starts one blocked thread
// Prints one line: OK, WRONG, CRASH or HANG, then counter, done (increments
// the workers finished), lost = done - counter, time, and how each worker ended.

#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

constexpr int workers = 2;
constexpr long iters = 1000000;
constexpr auto deadline = std::chrono::seconds(1);

// Lives in a MAP_SHARED region created before fork().
struct region {
    pthread_mutex_t mutex;
    long counter;
    long done[workers];  // done[i] is written only by worker i
};

static void* idle(void*) {
    for (;;) {
        pause();
    }
    return nullptr;
}

[[noreturn]] static void work(region* r, int id, bool idle_thread) {
    if (idle_thread) {
        pthread_t t;
        pthread_create(&t, nullptr, idle, nullptr);
    }
    for (long i = 0; i < iters; ++i) {
        pthread_mutex_lock(&r->mutex);
        ++r->counter;
        pthread_mutex_unlock(&r->mutex);
        ++r->done[id];
    }
    _exit(0);
}

static std::string wchan(pid_t pid) {
    std::ifstream f("/proc/" + std::to_string(pid) + "/wchan");
    std::string name;
    std::getline(f, name);
    return name;
}

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode != "shared" && mode != "private" && mode != "private_mt") {
        std::fprintf(stderr, "usage: fork_counter shared|private|private_mt\n");
        return 2;
    }

    void* mem = mmap(nullptr, sizeof(region), PROT_READ | PROT_WRITE,
                     MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) {
        std::perror("mmap");
        return 1;
    }
    auto* r = static_cast<region*>(mem);

    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    if (mode == "shared") {
        pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
    }
    pthread_mutex_init(&r->mutex, &attr);
    pthread_mutexattr_destroy(&attr);

    const auto start = std::chrono::steady_clock::now();
    pid_t pids[workers];
    for (int i = 0; i < workers; ++i) {
        pids[i] = fork();
        if (pids[i] == 0) {
            work(r, i, mode == "private_mt");
        }
    }

    // Poll both workers until they end or the deadline passes.
    bool ended[workers] = {};
    int status[workers] = {};
    int left = workers;
    auto now = start;
    while (left > 0 && now - start < deadline) {
        for (int i = 0; i < workers; ++i) {
            if (!ended[i] && waitpid(pids[i], &status[i], WNOHANG) == pids[i]) {
                ended[i] = true;
                --left;
            }
        }
        if (left > 0) {
            usleep(1000);
        }
        now = std::chrono::steady_clock::now();
    }
    const double ms = std::chrono::duration<double, std::milli>(now - start).count();

    bool crashed = false;
    std::string how[workers];
    for (int i = 0; i < workers; ++i) {
        if (!ended[i]) {
            how[i] = "stuck in " + wchan(pids[i]);
            kill(pids[i], SIGKILL);
            waitpid(pids[i], nullptr, 0);
        } else if (WIFSIGNALED(status[i])) {
            how[i] = std::string("SIG") + sigabbrev_np(WTERMSIG(status[i]));
            crashed = true;
        } else {
            how[i] = "exit " + std::to_string(WEXITSTATUS(status[i]));
        }
    }

    const long done = r->done[0] + r->done[1];
    const char* verdict = "OK";
    if (crashed) {
        verdict = "CRASH";
    } else if (left > 0) {
        verdict = "HANG";
    } else if (r->counter != workers * iters) {
        verdict = "WRONG";
    }
    std::printf("%s counter = %ld done = %ld lost = %ld time = %.1f ms; workers: %s, %s\n",
                verdict, r->counter, done, done - r->counter, ms, how[0].c_str(),
                how[1].c_str());
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread fork_counter.cpp -o fork_counter
objdump -d --no-show-raw-insn fork_counter | grep -B3 -A8 'call.*<pthread_mutex_lock@plt>' | expand
# ->     324f:       add    $0x6,%rbx
# ->     3253:       mov    %rax,%r15
# ->     3256:       mov    %r12,%rdi
# ->     3259:       call   2550 <pthread_mutex_lock@plt>
# ->     325e:       addq   $0x1,0x28(%r12)
# ->     3264:       mov    %r12,%rdi
# ->     3267:       call   2420 <pthread_mutex_unlock@plt>
# ->     326c:       mov    %r15,%rax
# ->     326f:       addq   $0x1,(%r12,%rbx,8)
# ->     3274:       sub    $0x1,%rax
# ->     3278:       mov    %rax,%r15
# ->     327b:       jne    3256 <main+0xb26>
cut -d' ' -f1-3 /proc/loadavg
# -> 2.81 2.89 2.88
cat /sys/class/power_supply/AC/online
# -> 0
cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
# -> powersave
cat /sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference
# -> balance_performance
cat /sys/devices/system/cpu/intel_pstate/no_turbo
# -> 0
for i in $(seq 5); do ./fork_counter shared; done > time.txt
cat time.txt
# -> OK counter = 2000000 done = 2000000 lost = 0 time = 89.8 ms; workers: exit 0, exit 0
# -> OK counter = 2000000 done = 2000000 lost = 0 time = 99.4 ms; workers: exit 0, exit 0
# -> OK counter = 2000000 done = 2000000 lost = 0 time = 77.6 ms; workers: exit 0, exit 0
# -> OK counter = 2000000 done = 2000000 lost = 0 time = 120.1 ms; workers: exit 0, exit 0
# -> OK counter = 2000000 done = 2000000 lost = 0 time = 104.1 ms; workers: exit 0, exit 0
grep -o 'time = [0-9.]*' time.txt | cut -d' ' -f3 | sort -n | awk '{t[NR] = $1} END {print "median", t[3], "ms, min", t[1], "ms, max", t[5], "ms"}'
# -> median 99.4 ms, min 77.6 ms, max 120.1 ms
for i in $(seq 100); do ./fork_counter shared; done > shared.txt 2> shared.err
wc -l < shared.txt
# -> 100
cut -d' ' -f1 shared.txt | sort | uniq -c
# ->     100 OK
awk '!seen[$1]++' shared.txt
# -> OK counter = 2000000 done = 2000000 lost = 0 time = 114.7 ms; workers: exit 0, exit 0
grep -c 'lost = [1-9]' shared.txt
# -> 0
sed 's/ counter.*;//' shared.txt | sort | uniq -c
# ->     100 OK workers: exit 0, exit 0
wc -l < shared.err
# -> 0
for i in $(seq 200); do ./fork_counter private; done > private.txt 2> private.err
wc -l < private.txt
# -> 200
cut -d' ' -f1 private.txt | sort | uniq -c
# ->     190 CRASH
# ->      10 HANG
awk '!seen[$1]++' private.txt
# -> CRASH counter = 1000000 done = 1000001 lost = 1 time = 58.1 ms; workers: exit 0, SIGABRT
# -> HANG counter = 1021307 done = 1021307 lost = 0 time = 1000.7 ms; workers: stuck in futex_wait_queue, exit 0
grep -c 'lost = [1-9]' private.txt
# -> 122
grep 'lost = [1-9]' private.txt | cut -d' ' -f1 | sort | uniq -c
# ->     121 CRASH
# ->       1 HANG
cut -d' ' -f10 private.txt | sort -n | tail -1
# -> 8587
sed 's/ counter.*;//' private.txt | sort | uniq -c
# ->     102 CRASH workers: exit 0, SIGABRT
# ->      87 CRASH workers: SIGABRT, exit 0
# ->       1 CRASH workers: stuck in futex_wait_queue, SIGABRT
# ->       2 HANG workers: exit 0, stuck in futex_wait_queue
# ->       8 HANG workers: stuck in futex_wait_queue, exit 0
wc -l < private.err
# -> 190
sort private.err | uniq -c
# ->     190 fork_counter: pthread_mutex_lock.c:94: ___pthread_mutex_lock: Assertion `mutex->__data.__owner == 0' failed.
for i in $(seq 50); do ./fork_counter private_mt; done > private_mt.txt 2> private_mt.err
wc -l < private_mt.txt
# -> 50
cut -d' ' -f1 private_mt.txt | sort | uniq -c
# ->      50 HANG
awk '!seen[$1]++' private_mt.txt
# -> HANG counter = 1036874 done = 1036874 lost = 0 time = 1000.1 ms; workers: stuck in futex_wait_queue, exit 0
grep -c 'lost = [1-9]' private_mt.txt
# -> 0
sed 's/ counter.*;//' private_mt.txt | sort | uniq -c
# ->      21 HANG workers: exit 0, stuck in futex_wait_queue
# ->      29 HANG workers: stuck in futex_wait_queue, exit 0
wc -l < private_mt.err
# -> 0
```

</details>

<div align="center">

| Chế độ | Số lần chạy | OK | CRASH | HANG | Số lần có `lost` > 0 |
|:---|---:|---:|---:|---:|---:|
| `shared` | 100 | 100 | 0 | 0 | 0 |
| `private` | 200 | 0 | 190 | 10 | 122 |
| `private_mt` | 50 | 0 | 0 | 50 | 0 |

</div>

- `shared` đúng cả 100 lần.
- `private`: 190 lần một worker chết vì `SIGABRT` từ dòng `assert` ở `pthread_mutex_lock.c:94`, cách hỏng thứ nhất ở mục 4.2. 10 lần còn lại là `HANG`: một worker ngủ mãi trong `futex_wait_queue`, cách hỏng thứ hai.
- `lost` > 0 ở 122 lần chạy `private`, lớn nhất là 8587. Dòng `objdump` trong Output cho thấy lệnh tăng counter là `addq $0x1,0x28(%r12)`. `%r12` giữ địa chỉ của `region`, cũng là địa chỉ mutex truyền cho lock và unlock, nên `0x28` là offset 40 của `counter`. Lệnh cộng thẳng vào bộ nhớ và không có tiền tố `lock`. Hai worker chạy nó cùng lúc thì cả hai đọc cùng giá trị cũ, và một lần tăng bị ghi đè. Lệnh nằm giữa lời gọi lock và unlock, nên mỗi lần tăng bị mất là một vòng lặp chạy trong lúc worker kia cũng ở trong critical section. Lần chạy có `lost` bằng 8587 vì vậy có ít nhất 8587 vòng lặp như thế. `assert` không bắt được vòng nào, vì nó chỉ kiểm `__owner` một lần, ngay sau khi lock lấy được `__lock` (mục 4.2). Lệnh `addq` thứ hai, sau lời gọi unlock, là `++r->done[id]`.
- `private_mt`: cả 50 lần là `HANG`, và `lost` luôn bằng 0. Có thêm thread thì glibc dùng lệnh atomic, nên hai worker không còn cùng vào critical section. Nhưng lời đánh thức vẫn không tới process kia, nên chỉ cần một lần tranh chấp là một worker ngủ mãi.

> Mutex private dùng giữa hai process hỏng ở cả 250 lần chạy. Kiểu hỏng phụ thuộc vào số thread của process: process một thread thì crash, mất cập nhật hay treo, còn process nhiều thread thì treo.

## 6. Mutex của process đã chết

Trong một process, thread giữ mutex mà crash thì cả process chết theo, không còn ai chờ mutex đó. Giữa các process thì khác. Process giữ khóa chết vì segfault, `kill -9` hay OOM killer để lại mutex đang bị khóa trong shared memory, trong khi các process khác vẫn sống và chờ.

Chương trình dưới đây cho process con lock rồi `_exit(0)` mà không unlock. Process cha đọc `__lock` và `__owner`, kiểm process chủ còn sống không bằng `kill(owner, 0)`, rồi gọi `pthread_mutex_timedlock()` với hạn 1 s. Chế độ `robust` thêm `PTHREAD_MUTEX_ROBUST`, và tách `__lock` thành ba phần: TID, bit `FUTEX_WAITERS` và bit `FUTEX_OWNER_DIED`:

<details>
<summary>Code</summary>

```cpp
// A process locks a process-shared mutex and exits without unlocking.
// Shows the mutex words left behind and what the next locker gets:
// ETIMEDOUT for a plain mutex, EOWNERDEAD for a robust one.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread owner_died.cpp -o owner_died && ./owner_died plain
//   ./owner_died robust

#include <linux/futex.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static void die(const char* what, int rc) {
    std::printf("%s failed: %d %s\n", what, rc, strerrorname_np(rc));
    std::exit(1);
}

static void check(const char* what, int rc) {
    if (rc != 0) die(what, rc);
}

static double now_ms() {
    timespec t {};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

// Raw glibc fields: __lock is the futex word, __owner the owner TID.
// A robust futex word holds the owner TID plus two flag bits.
static void show(const char* when, pthread_mutex_t* m, bool robust) {
    const unsigned lock = static_cast<unsigned>(m->__data.__lock);
    if (robust) {
        std::printf("%s: __lock = 0x%08x (tid %u, waiters %d, owner_died %d), __owner = %d\n",
                    when, lock, lock & FUTEX_TID_MASK, (lock & FUTEX_WAITERS) != 0,
                    (lock & FUTEX_OWNER_DIED) != 0, m->__data.__owner);
    } else {
        std::printf("%s: __lock = 0x%08x, __owner = %d\n", when, lock, m->__data.__owner);
    }
}

static void probe_owner(pthread_mutex_t* m) {
    const int owner = m->__data.__owner;
    const int rc = kill(owner, 0);
    std::printf("kill(%d, 0) = %d, errno = %s\n", owner, rc,
                rc == 0 ? "-" : strerrorname_np(errno));
}

static int timed_lock(pthread_mutex_t* m) {
    const double start = now_ms();
    timespec deadline {};
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 1;
    const int rc = pthread_mutex_timedlock(m, &deadline);
    const double waited = now_ms() - start;
    std::printf("timedlock: rc = %d %s after %.3f ms (limit 1 s)\n", rc,
                rc == 0 ? "OK" : strerrorname_np(rc), waited);
    return rc;
}

static void init_mutex(pthread_mutex_t* m, bool robust) {
    pthread_mutexattr_t attr;
    check("mutexattr_init", pthread_mutexattr_init(&attr));
    check("setpshared", pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED));
    if (robust) check("setrobust", pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST));
    check("mutex_init", pthread_mutex_init(m, &attr));
    pthread_mutexattr_destroy(&attr);
}

static void report(const char* step, int rc, pthread_mutex_t* m) {
    std::printf("%s: rc = %d %s\n", step, rc, rc == 0 ? "OK" : strerrorname_np(rc));
    show("  then", m, true);
}

static int run_anon(bool robust) {
    void* p = mmap(nullptr, sizeof(pthread_mutex_t), PROT_READ | PROT_WRITE,
                   MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) die("mmap", errno);
    auto* m = static_cast<pthread_mutex_t*>(p);
    init_mutex(m, robust);
    std::printf("mode %s: MAP_SHARED|MAP_ANONYMOUS, PROCESS_SHARED%s\n",
                robust ? "robust" : "plain", robust ? ", ROBUST" : "");
    std::printf("parent tid = %d\n", gettid());

    const pid_t child = fork();
    if (child < 0) die("fork", errno);
    if (child == 0) {
        pthread_mutex_lock(m);
        _exit(0);
    }
    int status = 0;
    if (waitpid(child, &status, 0) != child) die("waitpid", errno);
    std::printf("child pid %d locked, then _exit(0); exit status %d\n", child,
                WEXITSTATUS(status));
    show("after waitpid", m, robust);
    probe_owner(m);

    const int rc = timed_lock(m);
    show("after timedlock", m, robust);
    if (rc == EOWNERDEAD) {
        report("pthread_mutex_consistent", pthread_mutex_consistent(m), m);
        report("pthread_mutex_unlock", pthread_mutex_unlock(m), m);
        report("pthread_mutex_lock", pthread_mutex_lock(m), m);
        report("pthread_mutex_unlock", pthread_mutex_unlock(m), m);
    }
    munmap(p, sizeof(pthread_mutex_t));
    return 0;
}

int main(int argc, char** argv) {
    const char* mode = argc > 1 ? argv[1] : "";
    if (std::strcmp(mode, "plain") == 0) return run_anon(false);
    if (std::strcmp(mode, "robust") == 0) return run_anon(true);
    std::printf("usage: %s plain|robust\n", argv[0]);
    return 2;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread owner_died.cpp -o owner_died
cut -d' ' -f1-3 /proc/loadavg
# -> 3.27 2.53 2.44
cat /sys/class/power_supply/AC/online
# -> 1
cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor
# -> powersave
cat /sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference
# -> balance_performance
cat /sys/devices/system/cpu/intel_pstate/no_turbo
# -> 0
./owner_died plain
# -> mode plain: MAP_SHARED|MAP_ANONYMOUS, PROCESS_SHARED
# -> parent tid = 1001903
# -> child pid 1001904 locked, then _exit(0); exit status 0
# -> after waitpid: __lock = 0x00000001, __owner = 1001904
# -> kill(1001904, 0) = -1, errno = ESRCH
# -> timedlock: rc = 110 ETIMEDOUT after 1000.069 ms (limit 1 s)
# -> after timedlock: __lock = 0x00000002, __owner = 1001904
stats() { grep '^timedlock' "$1" | awk '{print $7}' | sort -n | awk '{a[NR]=$1} END {printf "n = %d, median %s ms, min %s ms, max %s ms\n", NR, a[(NR+1)/2], a[1], a[NR]}'; }
for i in 1 2 3 4 5; do ./owner_died plain | grep '^timedlock'; done | tee plain.txt
# -> timedlock: rc = 110 ETIMEDOUT after 1000.061 ms (limit 1 s)
# -> timedlock: rc = 110 ETIMEDOUT after 1000.075 ms (limit 1 s)
# -> timedlock: rc = 110 ETIMEDOUT after 1000.144 ms (limit 1 s)
# -> timedlock: rc = 110 ETIMEDOUT after 1000.063 ms (limit 1 s)
# -> timedlock: rc = 110 ETIMEDOUT after 1000.072 ms (limit 1 s)
stats plain.txt
# -> n = 5, median 1000.072 ms, min 1000.061 ms, max 1000.144 ms
./owner_died robust
# -> mode robust: MAP_SHARED|MAP_ANONYMOUS, PROCESS_SHARED, ROBUST
# -> parent tid = 1002061
# -> child pid 1002062 locked, then _exit(0); exit status 0
# -> after waitpid: __lock = 0x40000000 (tid 0, waiters 0, owner_died 1), __owner = 1002062
# -> kill(1002062, 0) = -1, errno = ESRCH
# -> timedlock: rc = 130 EOWNERDEAD after 0.001 ms (limit 1 s)
# -> after timedlock: __lock = 0x000f4a4d (tid 1002061, waiters 0, owner_died 0), __owner = 2147483647
# -> pthread_mutex_consistent: rc = 0 OK
# ->   then: __lock = 0x000f4a4d (tid 1002061, waiters 0, owner_died 0), __owner = 1002061
# -> pthread_mutex_unlock: rc = 0 OK
# ->   then: __lock = 0x00000000 (tid 0, waiters 0, owner_died 0), __owner = 0
# -> pthread_mutex_lock: rc = 0 OK
# ->   then: __lock = 0x000f4a4d (tid 1002061, waiters 0, owner_died 0), __owner = 1002061
# -> pthread_mutex_unlock: rc = 0 OK
# ->   then: __lock = 0x00000000 (tid 0, waiters 0, owner_died 0), __owner = 0
for i in 1 2 3 4 5; do ./owner_died robust | grep '^timedlock'; done | tee robust.txt
# -> timedlock: rc = 130 EOWNERDEAD after 0.001 ms (limit 1 s)
# -> timedlock: rc = 130 EOWNERDEAD after 0.001 ms (limit 1 s)
# -> timedlock: rc = 130 EOWNERDEAD after 0.001 ms (limit 1 s)
# -> timedlock: rc = 130 EOWNERDEAD after 0.001 ms (limit 1 s)
# -> timedlock: rc = 130 EOWNERDEAD after 0.001 ms (limit 1 s)
stats robust.txt
# -> n = 5, median 0.001 ms, min 0.001 ms, max 0.001 ms
```

</details>

- **Mutex thường** (`plain`). Sau khi con chết, `__lock` vẫn là 1 và `__owner` vẫn là TID 1001904 của con, nhưng `kill()` báo `ESRCH`: không còn process nào có PID đó. Kernel không đụng vào futex word của mutex này. `timedlock` của cha ghi 2 vào `__lock` trước khi ngủ trong futex ([`futex-internal.h`, dòng 316-332](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/futex-internal.h#L316-L332)), nên dòng cuối có `__lock` bằng 2. Nó trả `ETIMEDOUT` sau 1000.072 ms (median 5 lần), còn `pthread_mutex_lock()` không có hạn thì chờ mãi.
- **Robust, lúc con chết.** Futex word của robust mutex không dùng ba giá trị 0, 1, 2 mà chứa TID của chủ cộng hai bit cờ (mục 5.1 của [robust.md](../robust/robust.md)). Mỗi thread khai báo với kernel một danh sách các robust mutex nó đang giữ (mục 5.2 của robust.md). Khi con thoát, kernel duyệt danh sách đó và ghi `FUTEX_OWNER_DIED` (`0x40000000`, [`futex.h`, dòng 148-165](https://elixir.bootlin.com/linux/v6.8/source/include/uapi/linux/futex.h#L148-L165)) vào `__lock` (mục 5.3 của robust.md). Dòng `after waitpid` vì vậy có TID 0 và `owner_died 1`. `__owner` vẫn là TID 1002062 của con, vì kernel không dùng trường này (mục 4).
- **Robust, lần lock kế tiếp.** `timedlock` của cha trả `EOWNERDEAD` sau 0.001 ms, và `__lock` thành `0x000f4a4d`, tức TID 1002061 của process cha, chủ mới của mutex. Thread nhận `EOWNERDEAD` đang giữ mutex, nhưng dữ liệu mutex bảo vệ được đánh dấu là không nhất quán ([POSIX `pthread_mutex_lock()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutex_lock.html#tag_16_439_03)). Thread đó phải sửa dữ liệu, gọi `pthread_mutex_consistent()`, rồi mới unlock (mục 6.4 của [robust.md](../robust/robust.md)). `__owner` bằng 2147483647 (`INT_MAX`) là dấu glibc đặt cho tới khi có lời gọi `pthread_mutex_consistent()` (mục 5.4 của robust.md). Sau lời gọi đó, `__owner` thành TID của cha, và mutex dùng lại bình thường.

Vùng nhớ không tên được giải phóng khi không còn tham chiếu nào: memfd như vậy ([memfd_create(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/memfd_create.2.html#description)), và vùng `MAP_SHARED | MAP_ANONYMOUS` cũng vậy (mục 5.1 của [shared_memory.md](../../../process/ipc/shared_memory/shared_memory.md)). Mutex kẹt trong đó vì vậy không sống lâu hơn các process dùng nó. Object có tên thì sống tiếp sau mọi process, cùng mutex kẹt bên trong (mục 4.4 của [named_mutex.md](../named_mutex/named_mutex.md)).

> Process có thể chết riêng lẻ, còn shared memory không chết theo nó. Mutex dùng chung giữa process nên bật thêm robust, trừ khi mọi process dùng mutex luôn chết cùng nhau.

## 7. Chi phí lock và unlock

Thuộc tính pshared chỉ làm lock và unlock đắt hơn khi process chưa từng có thread thứ hai. Chương trình dưới đây đo hai thứ, mỗi process ghim vào CPU 6 bằng `taskset`:

- Một cặp `pthread_mutex_lock()` + `pthread_mutex_unlock()` không tranh chấp, ns mỗi cặp. Mutex private và mutex pshared nằm trong cùng loại vùng nhớ. Process ở một trong ba trạng thái: chưa từng tạo thread (`single`), có một thread thứ hai đang ngủ (`live`), đã tạo rồi join một thread (`joined`).
- Một lời gọi `FUTEX_WAKE` khi không có waiter, ns mỗi lời gọi, gồm cả phần vào kernel và phần tính futex key ở mục 4.1. Lab đo với key private, key shared trên page anonymous private, và key shared trên page shmem.

Output in bằng chứng cho từng điều kiện đo:

- **CPU 6 là P-core.** Trên CPU hybrid của Intel, kernel tạo PMU `cpu_core` cho các core loại Intel Core và PMU `cpu_atom` cho các core loại Intel Atom ([`core.c`, dòng 4775-4783](https://elixir.bootlin.com/linux/v6.8/source/arch/x86/events/intel/core.c#L4775-L4783), [dòng 6051-6054](https://elixir.bootlin.com/linux/v6.8/source/arch/x86/events/intel/core.c#L6051-L6054)). File `cpus` của mỗi PMU liệt kê các CPU nó phụ trách ([dòng 5930-5948](https://elixir.bootlin.com/linux/v6.8/source/arch/x86/events/intel/core.c#L5930-L5948)). `cpu_core` có CPU 0-11, nên CPU 6 là P-core.
- **Process chạy trên CPU 6.** Mỗi dòng kết quả ghi CPU mà process đang chạy lúc in, và cả 63 dòng đều là `cpu 6`.
- **CPU 7 gần như rảnh.** CPU 7 là hyper-thread thứ hai của cùng core (`thread_siblings_list` là `6-7`). Output chụp dòng `cpu6` và `cpu7` của `/proc/stat` trước và sau vòng đo. Mỗi cột là thời gian CPU ở một trạng thái, đơn vị USER_HZ ([proc(5)](https://manpages.ubuntu.com/manpages/jammy/en/man5/proc.5.html#user)). Trong lúc đo, CPU 7 chỉ bận 5 trên 734 đơn vị, tức 0.7%, còn CPU 6 bận 98.8%.

Mỗi cấu hình chạy 7 lần, mỗi lần một process riêng:

<details>
<summary>Code</summary>

```cpp
// Price of PTHREAD_PROCESS_SHARED, one configuration per run:
//   lock <private|pshared> <single|live|joined>: ns per uncontended
//     pthread_mutex_lock + pthread_mutex_unlock pair; the mutex lives in
//     MAP_SHARED|MAP_ANONYMOUS memory in both cases. single = no thread was
//     ever created, live = a second thread is blocked in read() on a pipe,
//     joined = a second thread was created and joined before timing.
//   wake <private|shared> <private_map|shared_map>: ns per futex FUTEX_WAKE
//     (private or shared key) with no waiter, on a MAP_PRIVATE or MAP_SHARED
//     anonymous page.
// Each result line ends with the CPU the process ran on when it finished.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread cost.cpp -o cost
//   taskset -c 6 ./cost lock pshared live
//   taskset -c 6 ./cost wake shared shared_map

#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

constexpr long lock_pairs = 10000000;
constexpr long wake_calls = 1000000;
constexpr long page = 4096;

static std::atomic<int> blocked_tid{0};

static double now_ns() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e9 + ts.tv_nsec;
}

static void die(const char* what) {
    perror(what);
    exit(1);
}

static void* map_page(int flags) {
    void* p = mmap(nullptr, page, PROT_READ | PROT_WRITE, flags | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) {
        die("mmap");
    }
    // touch the page so no page fault lands in the timed loop
    memset(p, 0, page);
    return p;
}

static void* blocker(void* arg) {
    blocked_tid = static_cast<int>(syscall(SYS_gettid));
    char c;
    // returns only when main closes the write end
    if (read(*static_cast<int*>(arg), &c, 1) < 0) {
        perror("read");
    }
    return nullptr;
}

static void* nothing(void*) {
    return nullptr;
}

// state field of /proc/self/task/<tid>/stat: R running, S sleeping
static char thread_state(int tid) {
    char path[64];
    snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
    FILE* f = fopen(path, "r");
    if (!f) {
        die("fopen");
    }
    char line[512] = {};
    if (!fgets(line, sizeof line, f)) {
        die("fgets");
    }
    fclose(f);
    const char* end = strrchr(line, ')');
    return end ? end[2] : '?';
}

static double lock_ns(pthread_mutex_t* m, long n) {
    double t0 = now_ns();
    for (long i = 0; i < n; ++i) {
        pthread_mutex_lock(m);
        pthread_mutex_unlock(m);
    }
    return (now_ns() - t0) / n;
}

static void run_lock(const char* kind, const char* state) {
    bool pshared = strcmp(kind, "pshared") == 0;
    bool live = strcmp(state, "live") == 0;
    bool joined = strcmp(state, "joined") == 0;
    if ((!pshared && strcmp(kind, "private") != 0) ||
        (!live && !joined && strcmp(state, "single") != 0)) {
        fprintf(stderr, "bad lock arguments\n");
        exit(2);
    }

    auto* m = static_cast<pthread_mutex_t*>(map_page(MAP_SHARED));
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_setpshared(&attr, pshared ? PTHREAD_PROCESS_SHARED : PTHREAD_PROCESS_PRIVATE);
    pthread_mutex_init(m, &attr);
    pthread_mutexattr_destroy(&attr);

    int fds[2] = {-1, -1};
    pthread_t t;
    if (live) {
        if (pipe(fds) != 0) {
            die("pipe");
        }
        pthread_create(&t, nullptr, blocker, &fds[0]);
        // time only after the second thread sleeps in read()
        while (blocked_tid == 0 || thread_state(blocked_tid) != 'S') {
            usleep(1000);
        }
    } else if (joined) {
        pthread_create(&t, nullptr, nothing, nullptr);
        pthread_join(t, nullptr);
    }

    lock_ns(m, lock_pairs / 10);
    double ns = lock_ns(m, lock_pairs);

    if (live) {
        close(fds[1]);
        pthread_join(t, nullptr);
        close(fds[0]);
    }
    printf("lock %s %s %.1f ns cpu %d\n", kind, state, ns, sched_getcpu());
}

static long wake_loop(int* word, int op, long n) {
    long woken = 0;
    for (long i = 0; i < n; ++i) {
        woken += syscall(SYS_futex, word, op, 1, nullptr, nullptr, 0);
    }
    return woken;
}

static void run_wake(const char* key, const char* map) {
    bool shared_key = strcmp(key, "shared") == 0;
    bool shared_map = strcmp(map, "shared_map") == 0;
    if ((!shared_key && strcmp(key, "private") != 0) ||
        (!shared_map && strcmp(map, "private_map") != 0)) {
        fprintf(stderr, "bad wake arguments\n");
        exit(2);
    }

    auto* word = static_cast<int*>(map_page(shared_map ? MAP_SHARED : MAP_PRIVATE));
    int op = shared_key ? FUTEX_WAKE : FUTEX_WAKE_PRIVATE;

    long woken = wake_loop(word, op, wake_calls / 10);
    double t0 = now_ns();
    woken += wake_loop(word, op, wake_calls);
    double ns = (now_ns() - t0) / wake_calls;

    // every call must return 0 (no waiter); -1 means the call failed
    if (woken != 0) {
        fprintf(stderr, "futex returned a sum of %ld\n", woken);
        exit(1);
    }
    printf("wake %s %s %.1f ns cpu %d\n", key, map, ns, sched_getcpu());
}

int main(int argc, char** argv) {
    if (argc == 4 && strcmp(argv[1], "lock") == 0) {
        run_lock(argv[2], argv[3]);
    } else if (argc == 4 && strcmp(argv[1], "wake") == 0) {
        run_wake(argv[2], argv[3]);
    } else {
        fprintf(stderr, "usage: cost lock <private|pshared> <single|live|joined>\n"
                        "       cost wake <private|shared> <private_map|shared_map>\n");
        return 2;
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
export LC_ALL=C
g++ -std=c++17 -O2 -Wall -Wextra -pthread cost.cpp -o cost
uname -r
# -> 6.8.0-40-generic
cut -d' ' -f1-3 /proc/loadavg
# -> 3.04 2.46 2.42
cat /sys/class/power_supply/AC/online
# -> 1
cat /sys/devices/system/cpu/intel_pstate/no_turbo
# -> 0
cat /sys/devices/cpu_core/cpus
# -> 0-11
cat /sys/devices/cpu_atom/cpus
# -> 12-21
cat /sys/devices/system/cpu/cpu6/topology/thread_siblings_list
# -> 6-7
cat /sys/devices/system/cpu/cpu6/cpufreq/scaling_governor
# -> powersave
cat /sys/devices/system/cpu/cpu6/cpufreq/energy_performance_preference
# -> balance_performance
grep -E '^cpu[67] ' /proc/stat > stat_before.txt
for i in 1 2 3 4 5 6 7; do
  for k in private pshared; do
    for s in single live joined; do taskset -c 6 ./cost lock $k $s; done
  done
  taskset -c 6 ./cost wake private shared_map
  taskset -c 6 ./cost wake shared private_map
  taskset -c 6 ./cost wake shared shared_map
done > runs.txt
grep -E '^cpu[67] ' /proc/stat > stat_after.txt
grep -c 'cpu 6$' runs.txt; wc -l < runs.txt
# -> 63
# -> 63
sort -s -k1,3 runs.txt
# -> lock private joined 11.5 ns cpu 6
# -> lock private joined 11.6 ns cpu 6
# -> lock private joined 11.6 ns cpu 6
# -> lock private joined 11.8 ns cpu 6
# -> lock private joined 11.6 ns cpu 6
# -> lock private joined 11.5 ns cpu 6
# -> lock private joined 11.7 ns cpu 6
# -> lock private live 11.9 ns cpu 6
# -> lock private live 11.6 ns cpu 6
# -> lock private live 11.6 ns cpu 6
# -> lock private live 11.7 ns cpu 6
# -> lock private live 11.8 ns cpu 6
# -> lock private live 11.7 ns cpu 6
# -> lock private live 11.7 ns cpu 6
# -> lock private single 2.8 ns cpu 6
# -> lock private single 2.8 ns cpu 6
# -> lock private single 2.8 ns cpu 6
# -> lock private single 2.8 ns cpu 6
# -> lock private single 2.8 ns cpu 6
# -> lock private single 2.8 ns cpu 6
# -> lock private single 2.8 ns cpu 6
# -> lock pshared joined 11.7 ns cpu 6
# -> lock pshared joined 11.8 ns cpu 6
# -> lock pshared joined 11.9 ns cpu 6
# -> lock pshared joined 11.6 ns cpu 6
# -> lock pshared joined 11.6 ns cpu 6
# -> lock pshared joined 11.5 ns cpu 6
# -> lock pshared joined 11.5 ns cpu 6
# -> lock pshared live 12.2 ns cpu 6
# -> lock pshared live 11.5 ns cpu 6
# -> lock pshared live 11.4 ns cpu 6
# -> lock pshared live 11.5 ns cpu 6
# -> lock pshared live 11.5 ns cpu 6
# -> lock pshared live 11.7 ns cpu 6
# -> lock pshared live 11.9 ns cpu 6
# -> lock pshared single 12.1 ns cpu 6
# -> lock pshared single 11.4 ns cpu 6
# -> lock pshared single 11.4 ns cpu 6
# -> lock pshared single 11.3 ns cpu 6
# -> lock pshared single 11.6 ns cpu 6
# -> lock pshared single 12.2 ns cpu 6
# -> lock pshared single 11.8 ns cpu 6
# -> wake private shared_map 77.8 ns cpu 6
# -> wake private shared_map 77.9 ns cpu 6
# -> wake private shared_map 85.4 ns cpu 6
# -> wake private shared_map 77.6 ns cpu 6
# -> wake private shared_map 77.9 ns cpu 6
# -> wake private shared_map 77.1 ns cpu 6
# -> wake private shared_map 78.7 ns cpu 6
# -> wake shared private_map 128.0 ns cpu 6
# -> wake shared private_map 117.6 ns cpu 6
# -> wake shared private_map 119.0 ns cpu 6
# -> wake shared private_map 120.0 ns cpu 6
# -> wake shared private_map 119.8 ns cpu 6
# -> wake shared private_map 118.9 ns cpu 6
# -> wake shared private_map 119.0 ns cpu 6
# -> wake shared shared_map 119.7 ns cpu 6
# -> wake shared shared_map 119.3 ns cpu 6
# -> wake shared shared_map 121.8 ns cpu 6
# -> wake shared shared_map 120.4 ns cpu 6
# -> wake shared shared_map 120.3 ns cpu 6
# -> wake shared shared_map 121.1 ns cpu 6
# -> wake shared shared_map 129.3 ns cpu 6
sort -k1,3 -k4,4n runs.txt | awk '{
  k = $1 " " $2 " " $3; n[k]++; v[k, n[k]] = $4
  if (n[k] == 1) order[++m] = k
} END {
  for (j = 1; j <= m; j++) {
    k = order[j]; c = n[k]
    printf "%-26s runs %d  median %5.1f ns  min-max %5.1f-%5.1f ns\n", k, c, v[k, int((c + 1) / 2)], v[k, 1], v[k, c]
  }
}' > summary.txt; cat summary.txt
# -> lock private joined        runs 7  median  11.6 ns  min-max  11.5- 11.8 ns
# -> lock private live          runs 7  median  11.7 ns  min-max  11.6- 11.9 ns
# -> lock private single        runs 7  median   2.8 ns  min-max   2.8-  2.8 ns
# -> lock pshared joined        runs 7  median  11.6 ns  min-max  11.5- 11.9 ns
# -> lock pshared live          runs 7  median  11.5 ns  min-max  11.4- 12.2 ns
# -> lock pshared single        runs 7  median  11.6 ns  min-max  11.3- 12.2 ns
# -> wake private shared_map    runs 7  median  77.9 ns  min-max  77.1- 85.4 ns
# -> wake shared private_map    runs 7  median 119.0 ns  min-max 117.6-128.0 ns
# -> wake shared shared_map     runs 7  median 120.4 ns  min-max 119.3-129.3 ns
awk '{ med[$1 " " $2 " " $3] = $7 } END {
  printf "single, pshared / private:  %.1fx\n", med["lock pshared single"] / med["lock private single"]
  printf "live, pshared / private:    %.2fx\n", med["lock pshared live"] / med["lock private live"]
  printf "private, live / single:     %.1fx\n", med["lock private live"] / med["lock private single"]
  printf "private, joined / single:   %.1fx\n", med["lock private joined"] / med["lock private single"]
  printf "wake shared key, private page - private key: %+.1f ns\n", med["wake shared private_map"] - med["wake private shared_map"]
  printf "wake shared key, shared page - private key:  %+.1f ns\n", med["wake shared shared_map"] - med["wake private shared_map"]
  printf "wake shared key, shared page / private key:  %.2fx\n", med["wake shared shared_map"] / med["wake private shared_map"]
}' summary.txt
# -> single, pshared / private:  4.1x
# -> live, pshared / private:    0.98x
# -> private, live / single:     4.2x
# -> private, joined / single:   4.1x
# -> wake shared key, private page - private key: +41.1 ns
# -> wake shared key, shared page - private key:  +42.5 ns
# -> wake shared key, shared page / private key:  1.55x
cat stat_before.txt stat_after.txt
# -> cpu6 39080 101 24998 4091894 23631 0 137 0 0 0
# -> cpu7 11443 38 8901 4164640 4401 0 327 0 0 0
# -> cpu6 39614 101 25188 4091903 23631 0 137 0 0 0
# -> cpu7 11445 38 8902 4165369 4401 0 329 0 0 0
# busy = user + nice + system + irq + softirq + steal, total = busy + idle + iowait
cat stat_before.txt stat_after.txt | awk '{
  busy = $2 + $3 + $4 + $7 + $8 + $9; total = busy + $5 + $6
  if ($1 in b0) {
    printf "%s busy %d of %d jiffies, %.1f%%\n", $1, busy - b0[$1], total - t0[$1], 100 * (busy - b0[$1]) / (total - t0[$1])
  } else { b0[$1] = busy; t0[$1] = total }
}'
# -> cpu6 busy 724 of 733 jiffies, 98.8%
# -> cpu7 busy 5 of 734 jiffies, 0.7%
```

</details>

Hai bảng dưới ghi median của 7 lần, trong ngoặc là min-max:

<div align="center">

| Lock + unlock không tranh chấp | Private (ns) | Pshared (ns) |
|:---|---:|---:|
| `single`: chưa từng tạo thread | 2.8 (2.8-2.8) | 11.6 (11.3-12.2) |
| `live`: thread thứ hai đang sống | 11.7 (11.6-11.9) | 11.5 (11.4-12.2) |
| `joined`: thread thứ hai đã join | 11.6 (11.5-11.8) | 11.6 (11.5-11.9) |

</div>

<div align="center">

| `FUTEX_WAKE` khi không có waiter | Thời gian (ns) |
|:---|---:|
| Key private, page shmem | 77.9 (77.1-85.4) |
| Key shared, page anonymous private | 119.0 (117.6-128.0) |
| Key shared, page shmem | 120.4 (119.3-129.3) |

</div>

- Chỉ dòng `single` chênh: mutex pshared tốn gấp 4.1 lần mutex private, theo phép chia 11.6 / 2.8 ở cuối Output. Mutex private trong process một thread đi lối tắt ghi thường (mục 4.2). Mutex pshared không bao giờ đi lối tắt, nên luôn trả giá hai lệnh atomic `lock cmpxchg` và `xchg` (mục 3.3 của [mutex.md](../../mutex.md)).
- Ở `live` và `joined`, cả hai loại đều đi đường atomic, tỉ lệ 0.98. `joined` ngang `live`, tức glibc không tắt lại cờ nhiều thread khi thread thứ hai kết thúc (mục 4.2).
- Khi phải vào kernel, key shared tốn thêm khoảng 42 ns mỗi lời gọi: +41.1 ns và +42.5 ns so với key private, theo hai dòng hiệu ở cuối Output. Theo source, phần thêm nằm ở nhánh shared của `get_futex_key()`, nơi kernel tra page bằng `get_user_pages_fast()` (mục 4.1). Lab chỉ đo cả lời gọi, không đo riêng bước này. Bước lấy inode của page shmem không thấy được trong số đo: hai dòng shared chỉ cách nhau 120.4 - 119.0 = 1.4 ns ở median, và hai khoảng min-max chồng lên nhau.
- Các số đo trên một P-core, máy cắm sạc, governor `powersave`, EPP `balance_performance`, turbo bật. Kết luận chỉ đúng cho điều kiện đó.

> Đừng bật pshared "cho chắc" với mutex chỉ dùng trong một process. Process một thread sẽ mất lối tắt: 11.6 ns thay vì 2.8 ns mỗi cặp lock + unlock.

## 8. Phạm vi áp dụng

Nên dùng khi nhiều process phải cùng sửa một cấu trúc dữ liệu nằm sẵn trong shared memory, như bảng trạng thái, ring buffer hay cache. Chép dữ liệu đó qua pipe hay socket thì quá đắt (mục 3 của [ipc.md](../../../process/ipc/ipc.md)). Điều kiện đi kèm:

- **Các process tin nhau.** Process nào ghi được vào vùng nhớ cũng ghi được vào mutex, ví dụ ghi `__lock = 1` rồi không bao giờ unlock (mục 6.2 của [shared_memory.md](../../../process/ipc/shared_memory/shared_memory.md)).
- **Các process cùng ABI của pthread.** `pthread_mutex_t` dài 40 byte trên x86-64, 32 byte trên x32 và 24 byte trên i386 ([`pthreadtypes-arch.h`, dòng 23-36](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86/nptl/bits/pthreadtypes-arch.h#L23-L36)). Process 32-bit và process 64-bit không dùng chung một mutex được.
- **Các process cùng PID namespace, khi kiểu mutex so TID.** glibc nhận ra chủ của mutex errorcheck và recursive bằng cách so `__owner` với TID của thread gọi ([`pthread_mutex_lock.c`, dòng 108-125](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L108-L125), [dòng 157-165](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L157-L165), [`pthread_mutex_unlock.c`, dòng 80-101](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L80-L101)). Với robust và PI, glibc so TID trong `__lock` ([`pthread_mutex_lock.c`, dòng 268-269](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L268-L269)). Kernel tìm chủ của mutex PI theo TID trong futex word, trong PID namespace của thread gọi ([`pi.c`, dòng 411-427](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/pi.c#L411-L427)). Mà TID chỉ có nghĩa trong một PID namespace: process ở hai PID namespace khác nhau có thể có cùng TID ([pid_namespaces(7)](https://manpages.ubuntu.com/manpages/jammy/en/man7/pid_namespaces.7.html#The_namespace_init_process)).

Chương trình dưới đây cho hai process A và B dùng chung một mutex recursive pshared. A lock rồi giữ mutex, sau đó B gọi `pthread_mutex_trylock()`. Chế độ `same_ns` để A và B ở PID namespace của process cha. Chế độ `two_ns` cho mỗi bên một PID namespace mới. Một process trung gian gọi `unshare(CLONE_NEWUSER | CLONE_NEWPID)` rồi `fork()`: process trung gian không vào namespace mới, còn con đầu tiên của nó là PID 1 trong đó ([unshare(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/unshare.2.html#CLONE_NEWPID)). Có `CLONE_NEWUSER` đi kèm thì lời gọi không cần root ([user_namespaces(7)](https://manpages.ubuntu.com/manpages/jammy/en/man7/user_namespaces.7.html#Interaction_of_user_namespaces_and_other_types_of_namespaces)):

<details>
<summary>Code</summary>

```cpp
// Two processes share a recursive PTHREAD_PROCESS_SHARED mutex. A locks it,
// then B calls trylock. glibc decides "already mine" by comparing __owner
// with the caller's TID, and a TID only means something inside one PID
// namespace. same_ns: A and B share the parent's PID namespace, B gets EBUSY.
// two_ns: A and B are each PID 1 in a new user+PID namespace, so B's TID
// equals __owner and B "re-enters" the mutex A holds.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread pidns.cpp -o pidns && ./pidns same_ns
//   ./pidns two_ns

#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

struct shared {
    pthread_mutex_t m;
    std::atomic<int> a_pid, b_pid;  // PIDs as seen from the root namespace
    std::atomic<int> a_locked, b_tried, b_go, b_done, a_go;
};

static void die(const char* what, int rc) {
    std::printf("%s failed: %d %s\n", what, rc, strerrorname_np(rc));
    std::exit(1);
}

static const char* rc_name(int rc) { return rc == 0 ? "OK" : strerrorname_np(rc); }

// Bounded wait: poll every 100 us, give up after 5 s.
static bool wait_flag(std::atomic<int>& f, const char* what) {
    for (int i = 0; i < 50000; ++i) {
        if (f.load() != 0) return true;
        usleep(100);
    }
    std::printf("timeout waiting for %s\n", what);
    return false;
}

static void role_a(shared* s) {
    const int rc = pthread_mutex_lock(&s->m);
    std::printf("A: gettid() = %d, lock rc = %d %s, __owner = %d, __count = %u\n",
                gettid(), rc, rc_name(rc), s->m.__data.__owner, s->m.__data.__count);
    if (rc != 0) _exit(1);
    s->a_locked = 1;
    wait_flag(s->a_go, "a_go");
    const int un = pthread_mutex_unlock(&s->m);
    std::printf("A: unlock rc = %d %s, __owner = %d, __count = %u\n", un, rc_name(un),
                s->m.__data.__owner, s->m.__data.__count);
}

static void role_b(shared* s) {
    const int rc = pthread_mutex_trylock(&s->m);
    std::printf("B: trylock rc = %d %s, __count = %u\n", rc, rc_name(rc),
                s->m.__data.__count);
    std::printf("B: gettid() = %d, __owner = %d\n", gettid(), s->m.__data.__owner);
    s->b_tried = 1;
    wait_flag(s->b_go, "b_go");
    if (rc == 0) {
        const int un = pthread_mutex_unlock(&s->m);
        std::printf("B: unlock rc = %d %s, __owner = %d, __count = %u\n", un, rc_name(un),
                    s->m.__data.__owner, s->m.__data.__count);
    }
    s->b_done = 1;
}

// Fork a process that runs role. With new_ns, an intermediate process enters
// a new user+PID namespace first, so its child (the role) is PID 1 there.
static pid_t spawn(shared* s, bool new_ns, void (*role)(shared*), std::atomic<int>& pid_slot) {
    const pid_t mid = fork();
    if (mid < 0) die("fork", errno);
    if (mid > 0) {
        if (!new_ns) pid_slot = mid;
        return mid;
    }
    if (!new_ns) {
        role(s);
        _exit(0);
    }
    if (unshare(CLONE_NEWUSER | CLONE_NEWPID) != 0) die("unshare", errno);
    const pid_t child = fork();
    if (child < 0) die("fork in new ns", errno);
    if (child == 0) {
        role(s);
        _exit(0);
    }
    pid_slot = child;
    int status = 0;
    if (waitpid(child, &status, 0) != child) die("waitpid in new ns", errno);
    _exit(WIFEXITED(status) ? WEXITSTATUS(status) : 1);
}

static void show_nspid(const char* who, pid_t pid) {
    char path[64];
    std::snprintf(path, sizeof path, "/proc/%d/status", pid);
    FILE* f = std::fopen(path, "r");
    if (f == nullptr) die("fopen status", errno);
    char line[256];
    while (std::fgets(line, sizeof line, f) != nullptr) {
        if (std::strncmp(line, "NSpid:", 6) != 0) continue;
        for (char* c = line; *c != '\0'; ++c)
            if (*c == '\t') *c = ' ';
        std::printf("parent: %s pid in root ns = %d, %s", who, pid, line);
    }
    std::fclose(f);
}

int main(int argc, char** argv) {
    const char* mode = argc > 1 ? argv[1] : "";
    const bool new_ns = std::strcmp(mode, "two_ns") == 0;
    if (!new_ns && std::strcmp(mode, "same_ns") != 0) {
        std::printf("usage: %s same_ns|two_ns\n", argv[0]);
        return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);

    void* p = mmap(nullptr, sizeof(shared), PROT_READ | PROT_WRITE,
                   MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (p == MAP_FAILED) die("mmap", errno);
    auto* s = new (p) shared {};
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutexattr_setpshared(&attr, PTHREAD_PROCESS_SHARED);
    const int irc = pthread_mutex_init(&s->m, &attr);
    if (irc != 0) die("mutex_init", irc);
    pthread_mutexattr_destroy(&attr);
    std::printf("mode %s: RECURSIVE, PROCESS_SHARED, A and B %s\n", mode,
                new_ns ? "each in a new user+PID namespace" : "in the parent's PID namespace");

    const pid_t mid_a = spawn(s, new_ns, role_a, s->a_pid);
    pid_t mid_b = -1;
    if (wait_flag(s->a_locked, "A to lock")) {
        mid_b = spawn(s, new_ns, role_b, s->b_pid);
        if (wait_flag(s->b_tried, "B to try") && wait_flag(s->a_pid, "A pid") &&
            wait_flag(s->b_pid, "B pid")) {
            show_nspid("A", s->a_pid);
            show_nspid("B", s->b_pid);
        }
        s->b_go = 1;
        wait_flag(s->b_done, "B to finish");
    }
    s->a_go = 1;

    int reaped = 0, failed = 0;
    const pid_t kids[] = {mid_a, mid_b};
    for (pid_t c : kids) {
        if (c <= 0) continue;
        int status = 0;
        if (waitpid(c, &status, 0) != c) die("waitpid", errno);
        ++reaped;
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) ++failed;
    }
    std::printf("parent: reaped %d children, %d failed\n", reaped, failed);
    munmap(p, sizeof(shared));
    return failed == 0 ? 0 : 1;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread pidns.cpp -o pidns
cat /proc/sys/kernel/unprivileged_userns_clone
# -> 1
cat /proc/sys/user/max_user_namespaces
# -> 125407
./pidns same_ns
# -> mode same_ns: RECURSIVE, PROCESS_SHARED, A and B in the parent's PID namespace
# -> A: gettid() = 1003088, lock rc = 0 OK, __owner = 1003088, __count = 1
# -> B: trylock rc = 16 EBUSY, __count = 1
# -> B: gettid() = 1003089, __owner = 1003088
# -> parent: A pid in root ns = 1003088, NSpid: 1003088
# -> parent: B pid in root ns = 1003089, NSpid: 1003089
# -> A: unlock rc = 0 OK, __owner = 0, __count = 0
# -> parent: reaped 2 children, 0 failed
./pidns two_ns
# -> mode two_ns: RECURSIVE, PROCESS_SHARED, A and B each in a new user+PID namespace
# -> A: gettid() = 1, lock rc = 0 OK, __owner = 1, __count = 1
# -> B: trylock rc = 0 OK, __count = 2
# -> B: gettid() = 1, __owner = 1
# -> parent: A pid in root ns = 1003093, NSpid: 1003093 1
# -> parent: B pid in root ns = 1003095, NSpid: 1003095 1
# -> B: unlock rc = 0 OK, __owner = 1, __count = 1
# -> A: unlock rc = 0 OK, __owner = 0, __count = 0
# -> parent: reaped 2 children, 0 failed
for i in 1 2 3 4 5; do ./pidns same_ns | grep '^B: trylock'; done | sort | uniq -c
# ->       5 B: trylock rc = 16 EBUSY, __count = 1
for i in 1 2 3 4 5; do ./pidns two_ns | grep '^B: trylock'; done | sort | uniq -c
# ->       5 B: trylock rc = 0 OK, __count = 2
```

</details>

Hai dòng đầu của Output in hai thiết lập kernel về user namespace trên máy đo. Ở `same_ns`, B có TID 1003089, khác `__owner` 1003088 của A, nên trylock trả `EBUSY`. Ở `two_ns`, nhìn từ namespace gốc, A và B là hai process 1003093 và 1003095. Dòng `NSpid` ghi TID của process trong từng PID namespace nó thuộc về ([proc(5)](https://manpages.ubuntu.com/manpages/jammy/en/man5/proc.5.html#NSpid)). Cột cuối của dòng này cho thấy cả A lẫn B là 1 trong namespace của mình. glibc so `__owner` bằng 1 với TID 1 của B, coi B là chủ đang lock lại, nên trylock trả 0 và `__count` thành 2. Hai process khác nhau vì vậy cùng giữ mutex, 5 trên 5 lần.

Không nên dùng khi:

- **Chỉ có các thread trong một process.** Dùng `std::mutex`. Bật pshared "cho chắc" chỉ làm mất lối tắt một thread (mục 7).
- **Các process chỉ cần gửi message cho nhau.** Pipe hay Unix socket đơn giản hơn. Kernel lo phần chờ và báo khi bên kia đóng kênh (mục 2 của [ipc.md](../../../process/ipc/ipc.md)), và process chết không để lại khóa kẹt.
- **Cần loại trừ giữa process nhưng không cần nhanh.** `flock()` đơn giản hơn. Khóa của `flock()` gắn với open file description, và được mở khi mọi fd trỏ tới nó đã đóng ([flock(2)](https://manpages.ubuntu.com/manpages/jammy/man2/flock.2.html#description)). Process kết thúc thì mọi fd của nó bị đóng ([_exit(2)](https://manpages.ubuntu.com/manpages/jammy/man2/_exit.2.html#description)), nên khóa không kẹt.

## 9. Quan hệ với các loại khác

Thuộc tính pshared là một bit riêng trong `__kind`, nên ghép được với hầu hết các loại mutex khác:

<div align="center">

| Loại | Ghép với pshared | Ghi chú |
|:---|:---|:---|
| [errorcheck_mutex](../errorcheck_mutex/errorcheck_mutex.md), [recursive_mutex](../recursive_mutex/recursive_mutex.md) | Được, nếu cùng PID namespace (mục 8) | Kiểu nằm ở bit thấp: `__kind` là 130 và 129 (mục 4) |
| [adaptive](../adaptive/adaptive.md) | Được | `__kind` là 131 (mục 4.1 của adaptive.md) |
| [timed_mutex](../timed_mutex/timed_mutex.md) | Được | Op futex không có cờ private, như lock thường (mục 3.5 của timed_mutex.md) |
| [priority](../priority/priority.md) | Được, nếu cùng PID namespace (mục 8) | Mục 10 của priority.md |
| [robust](../robust/robust.md) | Được và nên bật, nếu cùng PID namespace (mục 8) | Robust tự bật bit pshared, vì kernel đánh thức waiter của robust mutex bằng futex shared (mục 4) |
| [spinlock](../spinlock/spinlock.md) | Tham số bị bỏ qua | glibc không đọc `pshared` ([`pthread_spin_init.c`, dòng 22-28](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_spin_init.c#L22-L28)); spinlock không ngủ trong kernel (mục 4.3 của spinlock.md) |
| [shared_mutex](../shared_mutex/shared_mutex.md) | Được với `pthread_rwlock_t` | Qua `pthread_rwlockattr_setpshared()`; `std::shared_mutex` không đặt được thuộc tính này |
| Condition variable | Phải bật riêng | Qua `pthread_condattr_setpshared()` ([POSIX](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_condattr_getpshared.html#tag_16_423_03)); glibc chọn op futex theo cờ của chính condvar ([`pthread_cond_common.c`, dòng 180-189](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_common.c#L180-L189)) |
| [named_mutex](../named_mutex/named_mutex.md) | Là loại này cộng một tên | Tên giúp process không họ hàng tìm ra vùng nhớ |

</div>

## 10. Đối chiếu trên Windows

Windows không có mutex nằm trong shared memory như `pthread_mutex_t`. Các khóa chạy ở user mode của Windows chỉ dùng trong một process:

- Critical section: *"a critical section can be used only by the threads of a single process. Critical section objects cannot be shared across processes."* ([Critical Section Objects](https://learn.microsoft.com/en-us/windows/win32/sync/critical-section-objects))
- SRW lock: *"Slim reader-writer locks cannot be shared across processes."* ([Slim Reader/Writer (SRW) Locks](https://learn.microsoft.com/en-us/windows/win32/sync/slim-reader-writer--srw--locks))
- `WaitOnAddress()`, hàm gần với futex nhất, chỉ được đánh thức bởi *"another thread in the same process"* gọi `WakeByAddressSingle()` hay `WakeByAddressAll()` ([WaitOnAddress](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-waitonaddress)).

Khóa giữa các process trên Windows là mutex object của kernel, mà process truy cập qua handle. `CreateMutexW()` với `lpName` là NULL tạo mutex không tên ([CreateMutexW](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createmutexw)). Có hai cách đưa mutex không tên cho process khác: *"To pass a handle to an unnamed mutex to another process, use the DuplicateHandle function or parent-child handle inheritance."* ([Mutex Objects](https://learn.microsoft.com/en-us/windows/win32/sync/mutex-objects)).

<div align="center">

| Khía cạnh | Linux: `pthread_mutex_t` pshared | Windows: mutex object không tên |
|:---|:---|:---|
| Trạng thái nằm ở | 40 byte trong shared memory | Kernel; process chỉ giữ handle |
| Lock | Lệnh atomic trên `__lock`, chỉ vào kernel khi phải chờ | Hàm chờ trên handle, như `WaitForSingleObject()` |
| Process khác có được nó qua | Mapping thừa hưởng qua `fork()`, hay fd nhận qua `SCM_RIGHTS` | Handle thừa hưởng qua `CreateProcess()`, hay `DuplicateHandle()` |
| Chủ sở hữu | Thread có TID trong `__owner`, TID tính trong PID namespace (mục 8) | Thread đã lấy mutex |
| Chủ chết khi đang giữ | Kẹt mãi, trừ khi bật robust (`EOWNERDEAD`) | Thread chờ kế tiếp nhận `WAIT_ABANDONED` |

</div>

- **Thừa hưởng handle.** Process con tạo bằng `CreateProcess()` thừa hưởng được handle khi `lpMutexAttributes` của `CreateMutexW()` cho phép, và *"This mechanism works for both named and unnamed mutexes."* ([CreateMutexW](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createmutexw)).
- **`DuplicateHandle()`.** Hàm tạo một handle hợp lệ trong process đích. Process gọi phải tự báo giá trị handle đó cho process đích qua một kênh IPC ([DuplicateHandle](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-duplicatehandle)).
- **Mutex bị bỏ rơi (abandoned).** Thread kết thúc mà chưa release mutex thì mutex bị coi là bỏ rơi. Thread chờ kế tiếp vẫn lấy được mutex, nhưng hàm chờ trả `WAIT_ABANDONED` ([Mutex Objects](https://learn.microsoft.com/en-us/windows/win32/sync/mutex-objects), [WaitForSingleObject](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-waitforsingleobject)). Linux chỉ có tín hiệu tương tự khi bật robust (mục 6).

## 11. Ứng dụng trên Linux

MDD không dùng mutex dùng chung giữa process: mã nguồn MDD không gọi `pthread_mutexattr_setpshared()` lần nào. Ví dụ dưới đây lấy từ Apache httpd 2.4.71 và thư viện APR 1.7.6 mà httpd dùng.

**Bài toán.** Apache httpd với prefork MPM chạy nhiều process con, mỗi process phục vụ một kết nối một lúc. Khi server nghe trên nhiều socket, ví dụ cổng 80 và 443, mỗi process con chờ trên mọi socket rồi `accept()` socket có kết nối. Không có gì sắp thứ tự thì một kết nối mới đánh thức mọi process con đang chờ trong `select()`, và số process thức dậy tùy hệ điều hành. Các process này cùng gọi `accept()` trên socket có kết nối, nhưng chỉ một process nhận được kết nối. `accept()` chặn thread gọi khi hàng đợi không còn kết nối và socket không ở chế độ nonblocking ([accept(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/accept.2.html#description)). Các process còn lại vì vậy bị chặn trong `accept()` trên đúng socket đó, và kết nối tới các socket khác không ai nhận. Tài liệu httpd viết: *"This effectively locks those children into serving requests from that one socket and no other sockets"* ([Apache Performance Tuning](https://httpd.apache.org/docs/2.4/misc/perf-tuning.html#serialize)). Comment trong prefork ghi: *"it's never safe to do it in the case where there's multiple Listen statements"* ([`prefork.c`, dòng 284-293](https://github.com/apache/httpd/blob/2.4.71/server/mpm/prefork/prefork.c#L284-L293)). Khóa cần ở đây phải dùng được giữa các process con, và không được kẹt khi một process con chết.

**Cách làm.** httpd tuần tự hóa việc chờ và `accept()` bằng một accept mutex. Khi APR được build trên hệ thống có cả pshared lẫn robust, như Linux với glibc, accept mutex mặc định là một mutex pthread dùng chung giữa process, không tên, tạo ở process cha trước `fork()`:

1. **Chọn cơ chế lúc build.** APR có nhiều cơ chế khóa giữa process: `flock()`, `fcntl()`, semaphore SysV và mutex pthread. `configure` của APR xét mutex pthread sau cùng, và mỗi lần `APR_DECIDE` ghi đè quyết định trước ([`apr_common.m4`, dòng 412-419](https://github.com/apache/apr/blob/1.7.6/build/apr_common.m4#L412-L419)). Vì vậy mutex pthread thắng, nhưng chỉ khi hệ thống có cả pshared lẫn robust, và người build không ép cơ chế khác. Comment ở đó là *"pthread mutex both pshared and robust[_np] is the best default"* ([`configure.in`, dòng 2591-2611](https://github.com/apache/apr/blob/1.7.6/configure.in#L2591-L2611)).
2. **Tạo mutex ở process cha.** httpd tạo accept mutex trong `prefork_open_logs()`, hook `open_logs` chạy ở process cha trước khi fork các process con ([`prefork.c`, dòng 1267-1276](https://github.com/apache/httpd/blob/2.4.71/server/mpm/prefork/prefork.c#L1267-L1276)). Với cơ chế pthread, APR mở `/dev/zero`, `mmap()` nó với `MAP_SHARED`, rồi init mutex với `PTHREAD_PROCESS_SHARED`, robust và `PTHREAD_PRIO_INHERIT` ([`proc_mutex.c`, dòng 586-666](https://github.com/apache/apr/blob/1.7.6/locks/unix/proc_mutex.c#L586-L666)). Vì là mutex PI, futex word chứa TID của chủ, và lock có tranh chấp đi qua `FUTEX_LOCK_PI` (mục 6.1 và 6.2 của [priority.md](../priority/priority.md)). Op vẫn không có `FUTEX_PRIVATE_FLAG` ([`pthread_mutex_lock.c`, dòng 415-430](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L415-L430)), và `FUTEX_LOCK_PI` tính key bằng cùng hàm `get_futex_key()` ([`pi.c`, dòng 936](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/pi.c#L936)), nên key vẫn theo inode như mục 4.1. Kernel cài mapping `MAP_SHARED` của `/dev/zero` bằng chính `shmem_zero_setup()` như `MAP_SHARED | MAP_ANONYMOUS` ([`drivers/char/mem.c`, dòng 520-529](https://elixir.bootlin.com/linux/v6.8/source/drivers/char/mem.c#L520-L529)), nên đây đúng là vùng nhớ ở mục 3.3.
3. **Process con không map lại gì.** Mutex không có tên, và process con có nó qua mapping thừa hưởng từ `fork()`. `apr_proc_mutex_child_init()` ([`prefork.c`, dòng 459-463](https://github.com/apache/httpd/blob/2.4.71/server/mpm/prefork/prefork.c#L459-L463)) không map lại gì. Nó tăng refcount trong vùng nhớ chung, và đăng ký hàm bớt refcount khi process con dọn dẹp ([`proc_mutex.c`, dòng 682-692](https://github.com/apache/apr/blob/1.7.6/locks/unix/proc_mutex.c#L682-L692)).
4. **Lock quanh việc chờ và `accept()`.** Vòng lặp của process con lock mutex, gọi `apr_pollset_poll()` trên mọi socket trong lúc giữ khóa, `accept()`, rồi mới unlock ([`prefork.c`, dòng 572-647](https://github.com/apache/httpd/blob/2.4.71/server/mpm/prefork/prefork.c#L572-L647)). Mỗi lúc chỉ một process con chờ trên các socket. Các process còn lại ngủ trong `pthread_mutex_lock()` thay vì cùng thức dậy vì một kết nối.
5. **Process con chết khi giữ khóa.** Lock trả `EOWNERDEAD` thì APR giảm refcount thay cho process đã chết, gọi `pthread_mutex_consistent()`, rồi coi như đã lấy được khóa ([`proc_mutex.c`, dòng 820-834](https://github.com/apache/apr/blob/1.7.6/locks/unix/proc_mutex.c#L820-L834)). Mutex này chỉ sắp thứ tự các lần `accept()`, không bảo vệ dữ liệu nào trong shared memory, nên không có gì phải sửa trước khi gọi consistent. Tài liệu httpd ghi rằng trên đa số hệ thống, process con chết khi giữ mutex pthread làm server deadlock, và *"Solaris and Linux are notable exceptions"* ([directive `Mutex`](https://httpd.apache.org/docs/2.4/mod/core.html#mutex)).
6. **Destroy.** APR giữ một refcount ngay sau `pthread_mutex_t` trong vùng nhớ chung. Mỗi process bớt một tham chiếu khi dọn dẹp, và chỉ process cuối cùng gọi `pthread_mutex_destroy()` ([`proc_mutex.c`, dòng 478-486](https://github.com/apache/apr/blob/1.7.6/locks/unix/proc_mutex.c#L478-L486)). Comment ở đó nói lý do: destroy khi process khác còn dùng *"may mark the shared pthread_mutex_t as invalid for everyone, including forked children"*.

## 12. Ứng dụng trên Windows

MDD và DTK chỉ dùng mutex Windows có tên: trong mã nguồn của hai sản phẩm, ngoài thư viện bên thứ ba, mọi lời gọi `CreateMutex()` và `CreateMutexW()` đều truyền tên. Các mutex đó thuộc chủ đề của [named_mutex.md](../named_mutex/named_mutex.md). Ví dụ mutex không tên dưới đây lấy từ sandbox của Chromium 155 trên Windows.

**Bài toán.** Process trong sandbox của Chromium gửi lời gọi IPC cho process broker qua shared memory, rồi chờ broker trả lời. Broker có thể chết giữa chừng. Process trong sandbox cần biết điều đó để không chờ mãi.

**Cách làm.** Broker tạo một mutex không tên, giữ nó suốt đời mình, và đưa handle cho process trong sandbox. Windows báo mutex bị bỏ rơi khi broker chết:

1. **Tạo và giữ.** Broker gọi `CreateMutexW(nullptr, true, nullptr)`: không tên, và thread gọi giữ mutex ngay ([`sharedmem_ipc_server.cc`, dòng 43-55](https://github.com/chromium/chromium/blob/155.0.8059.39/sandbox/win/src/sharedmem_ipc_server.cc#L43-L55)). Comment ở đó giải thích: broker chết đột ngột thì thread giữ mutex không release được, và *"windows will report to the target (when it tries to acquire it) that the wait was abandoned."* Broker không bao giờ release mutex, và cố ý không đóng handle để Windows tự đóng khi broker chết.
2. **Đưa handle sang process trong sandbox.** Broker gọi `DuplicateHandle()` với quyền `SYNCHRONIZE | EVENT_MODIFY_STATE`, rồi ghi giá trị handle mới vào trường `server_alive` ở đầu vùng nhớ chung ([dòng 136-144](https://github.com/chromium/chromium/blob/155.0.8059.39/sandbox/win/src/sharedmem_ipc_server.cc#L136-L144), [`sharedmem_ipc_client.h`, dòng 92-99](https://github.com/chromium/chromium/blob/155.0.8059.39/sandbox/win/src/sharedmem_ipc_client.h#L92-L99)). Vùng nhớ chung đóng vai kênh IPC mà tài liệu `DuplicateHandle()` yêu cầu để báo giá trị handle cho process đích ([DuplicateHandle](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-duplicatehandle)). `EVENT_MODIFY_STATE` (`0x0002`) là quyền đổi trạng thái của event, và không có trong danh sách quyền của mutex. Process trong sandbox chỉ cần `SYNCHRONIZE`, quyền chờ trên handle ([Synchronization Object Security and Access Rights](https://learn.microsoft.com/en-us/windows/win32/sync/synchronization-object-security-and-access-rights)).
3. **Kiểm khi chờ quá lâu.** Process trong sandbox chờ trả lời tối đa `kIPCWaitTimeOut1`, tức 1000 ms ([`sharedmem_ipc_client.h`, dòng 74-75](https://github.com/chromium/chromium/blob/155.0.8059.39/sandbox/win/src/sharedmem_ipc_client.h#L74-L75)). Hết hạn thì nó gọi `WaitForSingleObject(server_alive, 0)` ([`sharedmem_ipc_client.cc`, dòng 97-131](https://github.com/chromium/chromium/blob/155.0.8059.39/sandbox/win/src/sharedmem_ipc_client.cc#L97-L131)). `WAIT_TIMEOUT` nghĩa là broker còn giữ mutex, tức còn sống, nên process trong sandbox chờ tiếp. Kết quả khác nghĩa là mutex đã bị bỏ rơi: kênh được đánh dấu bỏ rơi, và lời gọi trả `SBOX_ERROR_CHANNEL_ERROR`.

Mutex ở đây không dùng để loại trừ: không bên nào lock rồi unlock nó. Chromium dùng một tính chất của mutex Windows: mutex thuộc về thread đã lấy nó, và khi thread đó kết thúc thì thread chờ kế tiếp nhận `WAIT_ABANDONED` ([WaitForSingleObject](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-waitforsingleobject)). Trên Linux, tín hiệu gần nhất là `EOWNERDEAD` của robust mutex (mục 6).

## 13. Sai lầm thường gặp

- **Bật `PTHREAD_PROCESS_SHARED` cho mutex là biến global hay nằm trên heap rồi `fork()`.** Thuộc tính không chia sẻ bộ nhớ: mỗi process vẫn có một bản riêng (mục 2).
- **Đặt `std::mutex` hay mutex mặc định vào shared memory.** Kết quả là crash, mất cập nhật hay treo (mục 5.2).
- **Tin rằng vùng nhớ toàn byte 0 là một mutex dùng chung.** Đó là một mutex private hợp lệ, và không có lỗi nào báo ra (mục 3.2).
- **Nhiều process cùng gọi `pthread_mutex_init()`, hay lock trước khi init xong.** glibc init lại mà không kiểm gì, nên mutex đang bị giữ thành rảnh và hai process cùng vào critical section (mục 3.5). Gửi fd sau khi init thì tránh được cả hai lỗi (mục 3.4).
- **Dùng `MAP_PRIVATE` thay cho `MAP_SHARED`.** Copy-on-write tách page, và hai process khóa hai mutex khác nhau (mục 3.3).
- **Destroy mutex khi process khác còn dùng nó.** glibc chỉ chặn được với mutex thường. Mutex robust bị destroy ngay, và process đang giữ không unlock được nữa (mục 3.5). Chỉ process cuối cùng được destroy, như refcount của APR (mục 11).
- **Không bật robust dù process có thể chết khi đang giữ khóa.** Các process khác chờ mãi (mục 6).
- **Dùng condition variable private với mutex dùng chung.** Condition variable có thuộc tính pshared riêng (mục 9).
- **Dùng C++20 `std::atomic::wait()` và `notify_one()` để chờ giữa process.** Với libstdc++ 11, waiter ở process kia chỉ thức khi process gọi `notify_one()` tình cờ có waiter trong cùng phần tử bảng đếm (mục 4.3).
- **Dùng chung mutex giữa process 32-bit và 64-bit.** Kích thước và layout khác nhau (mục 8).
- **Dùng mutex errorcheck, recursive, robust hay PI giữa hai PID namespace.** Hai process có thể cùng TID, và glibc coi cả hai là chủ (mục 8).
- **Bật pshared "cho chắc" với mutex chỉ dùng trong một process.** Process một thread mất lối tắt: 11.6 ns thay vì 2.8 ns mỗi cặp lock + unlock (mục 7).

## 14. Tóm tắt nhanh (cheat sheet)

- **Hai điều kiện**: mutex nằm trong vùng nhớ mọi process cùng map, và được init đúng một lần với `PTHREAD_PROCESS_SHARED`.
- **Không có tên**: process con thừa hưởng mapping qua `fork()`, process không họ hàng nhận fd của memfd qua `SCM_RIGHTS`. Có tên thì là named mutex.
- **C++ chuẩn không có**: dùng pthread trực tiếp, hay `interprocess_mutex` của Boost.Interprocess.
- **Trong glibc**: thuộc tính là bit 128 của `__kind`, và robust cũng bật bit này.
- **Vì sao phải bật**: futex private có key (`mm`, địa chỉ ảo) nên lời đánh thức không tới process khác, và process một thread lock mutex private bằng lệnh ghi thường.
- **Quên thuộc tính**: process một thread thì crash, mất cập nhật hay treo, process nhiều thread thì treo. 250 trên 250 lần chạy đều hỏng.
- **Init, destroy**: mỗi việc đúng một lần, khi không process nào đang dùng mutex. glibc không chặn init lại, và chỉ chặn destroy mutex thường đang bị giữ (`EBUSY`).
- **Process chết khi giữ khóa**: bật thêm robust và xử lý `EOWNERDEAD`.
- **PID namespace**: errorcheck, recursive, robust và PI nhận ra chủ bằng TID, nên mọi process phải cùng PID namespace.
- **Giá**: chỉ đắt hơn khi process chưa từng có thread thứ hai, 11.6 ns so với 2.8 ns trên một P-core. Khi phải vào kernel, key shared tốn thêm khoảng 42 ns mỗi lời gọi futex.
- **Windows**: mutex object không tên, đưa cho process khác bằng thừa hưởng handle hay `DuplicateHandle()`. Chủ chết thì thread chờ kế tiếp nhận `WAIT_ABANDONED`.

## 15. Nguồn tham khảo

- The Open Group, *POSIX.1-2017 (IEEE Std 1003.1-2017)*, 2018: [`pthread_mutexattr_getpshared()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutexattr_getpshared.html) (thuộc tính process-shared, `EINVAL`), [System Interfaces mục 2.9.9](https://pubs.opengroup.org/onlinepubs/9699919799/functions/V2_chap02.html#tag_15_09_09) (*Synchronization Object Copies and Alternative Mappings*), [`pthread_mutex_destroy()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutex_destroy.html) (init, destroy, `PTHREAD_MUTEX_INITIALIZER`), [`pthread_mutex_lock()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutex_lock.html) (`EOWNERDEAD`), [`pthread_condattr_getpshared()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_condattr_getpshared.html).
- Linux man-pages project, *Linux man-pages 5.10*, 2020, bản trong Ubuntu 22.04: [`pthread_mutexattr_setpshared(3)`](https://manpages.ubuntu.com/manpages/jammy/en/man3/pthread_mutexattr_setpshared.3.html), [`futex(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/futex.2.html), [`mmap(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/mmap.2.html), [`fork(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/fork.2.html), [`_exit(2)`](https://manpages.ubuntu.com/manpages/jammy/man2/_exit.2.html), [`flock(2)`](https://manpages.ubuntu.com/manpages/jammy/man2/flock.2.html), [`memfd_create(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/memfd_create.2.html), [`unix(7)`](https://manpages.ubuntu.com/manpages/jammy/en/man7/unix.7.html), [`proc(5)`](https://manpages.ubuntu.com/manpages/jammy/en/man5/proc.5.html), [`dup(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/dup.2.html), [`accept(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/accept.2.html), [`ptrace(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/ptrace.2.html) (Yama `ptrace_scope`), [`unshare(2)`](https://manpages.ubuntu.com/manpages/jammy/en/man2/unshare.2.html), [`pid_namespaces(7)`](https://manpages.ubuntu.com/manpages/jammy/en/man7/pid_namespaces.7.html), [`user_namespaces(7)`](https://manpages.ubuntu.com/manpages/jammy/en/man7/user_namespaces.7.html).
- GNU C Library, *glibc 2.35*, 2022: [`nptl/pthread_mutexattr_setpshared.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutexattr_setpshared.c), [`nptl/pthread_mutex_init.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_init.c), [`nptl/pthread_mutex_destroy.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_destroy.c), [`nptl/pthread_mutex_lock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c), [`nptl/pthread_mutex_trylock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c), [`nptl/pthread_mutex_unlock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c), [`nptl/lowlevellock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/lowlevellock.c), [`sysdeps/nptl/lowlevellock.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock.h), [`nptl/descr.h`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/descr.h), [`sysdeps/nptl/pthreadP.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h), [`sysdeps/nptl/lowlevellock-futex.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock-futex.h), [`sysdeps/nptl/futex-internal.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/futex-internal.h), [`sysdeps/unix/sysv/linux/single-thread.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/single-thread.h), [`sysdeps/x86_64/nptl/tls.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86_64/nptl/tls.h), [`nptl/pthread_create.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_create.c), [`nptl/allocatestack.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/allocatestack.c), [`sysdeps/nptl/dl-tls_init_tp.c`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/dl-tls_init_tp.c), [`sysdeps/x86/nptl/bits/struct_mutex.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86/nptl/bits/struct_mutex.h), [`sysdeps/x86/nptl/bits/pthreadtypes-arch.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86/nptl/bits/pthreadtypes-arch.h), [`sysdeps/unix/sysv/linux/x86/elision-lock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/x86/elision-lock.c), [`sysdeps/unix/sysv/linux/bits/posix_opt.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/bits/posix_opt.h), [`nptl/pthread_spin_init.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_spin_init.c), [`nptl/pthread_cond_common.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_common.c).
- Linux kernel, *mã nguồn v6.8*, 2024: [`kernel/futex/core.c`](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/core.c) (`get_futex_key()`, `get_inode_sequence_number()`), [`kernel/futex/futex.h`](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/futex.h) (`futex_match()`, `futex_to_flags()`), [`kernel/futex/waitwake.c`](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/waitwake.c) (`futex_wake()`), [`kernel/futex/pi.c`](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/pi.c) (`attach_to_pi_owner()`, `futex_lock_pi()`), [`include/uapi/linux/futex.h`](https://elixir.bootlin.com/linux/v6.8/source/include/uapi/linux/futex.h), [`mm/mmap.c`](https://elixir.bootlin.com/linux/v6.8/source/mm/mmap.c), [`mm/shmem.c`](https://elixir.bootlin.com/linux/v6.8/source/mm/shmem.c) (`shmem_zero_setup()`), [`drivers/char/mem.c`](https://elixir.bootlin.com/linux/v6.8/source/drivers/char/mem.c) (`mmap_zero()`), [`arch/x86/entry/syscalls/syscall_64.tbl`](https://elixir.bootlin.com/linux/v6.8/source/arch/x86/entry/syscalls/syscall_64.tbl), [`arch/x86/events/intel/core.c`](https://elixir.bootlin.com/linux/v6.8/source/arch/x86/events/intel/core.c) (PMU `cpu_core` và `cpu_atom`).
- GCC, *libstdc++ và libgcc của GCC 11.4*, 2023: [`bits/std_mutex.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h), [`bits/atomic_wait.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/atomic_wait.h), [`gthr-posix.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libgcc/gthr-posix.h).
- strace, *mã nguồn 5.16*, 2022: [`src/strace.c`](https://github.com/strace/strace/blob/v5.16/src/strace.c) (`print_event_exit()`, cách in `= ?`).
- Boost, *Boost.Interprocess 1.92.0*, 2026: [`sync/interprocess_mutex.hpp`](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/sync/interprocess_mutex.hpp), [`sync/posix/pthread_helpers.hpp`](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/sync/posix/pthread_helpers.hpp), [`detail/workaround.hpp`](https://github.com/boostorg/interprocess/blob/boost-1.92.0/include/boost/interprocess/detail/workaround.hpp).
- The Apache Software Foundation, *APR 1.7.6*, 2025: [`locks/unix/proc_mutex.c`](https://github.com/apache/apr/blob/1.7.6/locks/unix/proc_mutex.c), [`configure.in`](https://github.com/apache/apr/blob/1.7.6/configure.in), [`build/apr_common.m4`](https://github.com/apache/apr/blob/1.7.6/build/apr_common.m4) (`APR_DECIDE`). *Apache HTTP Server 2.4.71*, 2026: [`server/mpm/prefork/prefork.c`](https://github.com/apache/httpd/blob/2.4.71/server/mpm/prefork/prefork.c). *Apache HTTP Server 2.4 documentation*, truy cập 2026: [directive *Mutex*](https://httpd.apache.org/docs/2.4/mod/core.html#mutex), [*Apache Performance Tuning*](https://httpd.apache.org/docs/2.4/misc/perf-tuning.html#serialize), mục accept Serialization.
- Chromium, *mã nguồn 155.0.8059.39*, 2026: [`sandbox/win/src/sharedmem_ipc_server.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/sandbox/win/src/sharedmem_ipc_server.cc), [`sharedmem_ipc_client.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/sandbox/win/src/sharedmem_ipc_client.cc), [`sharedmem_ipc_client.h`](https://github.com/chromium/chromium/blob/155.0.8059.39/sandbox/win/src/sharedmem_ipc_client.h).
- Microsoft, *Win32 documentation*, truy cập 2026: [*Critical Section Objects*](https://learn.microsoft.com/en-us/windows/win32/sync/critical-section-objects), [*Slim Reader/Writer (SRW) Locks*](https://learn.microsoft.com/en-us/windows/win32/sync/slim-reader-writer--srw--locks), [*WaitOnAddress*](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-waitonaddress), [*CreateMutexW*](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-createmutexw), [*Mutex Objects*](https://learn.microsoft.com/en-us/windows/win32/sync/mutex-objects), [*WaitForSingleObject*](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-waitforsingleobject), [*DuplicateHandle*](https://learn.microsoft.com/en-us/windows/win32/api/handleapi/nf-handleapi-duplicatehandle), [*Synchronization Object Security and Access Rights*](https://learn.microsoft.com/en-us/windows/win32/sync/synchronization-object-security-and-access-rights).
