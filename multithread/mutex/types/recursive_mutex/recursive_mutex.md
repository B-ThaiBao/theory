# Mutex đệ quy (recursive mutex)

> Note này đọc sau [mutex.md](../../mutex.md), nhất là mục 3.1 (futex word và ba trạng thái 0, 1, 2), mục 3.3 (lock và unlock trong glibc) và mục 5 (deadlock). Mục 8.2 dùng thêm hợp đồng của wait và notify, ở mục 2.2 của [condition_variable.md](../../../condition_variable/condition_variable.md).
>
> Điều đáng ngạc nhiên nhất: `unlock()` trả về bình thường chưa có nghĩa là thread khác lấy được mutex. Mutex đệ quy cho thread đang giữ nó lock tiếp, và mỗi lần lock như vậy là thêm một cấp (level). Trong lab ở mục 8.1, hàm `save()` unlock rồi mới ngủ 50 ms. Gọi trực tiếp, nó để thread khác lấy mutex sau 0.12 µs. Gọi từ một hàm đang giữ mutex, nó bắt thread đó chờ 50.15 ms. Cũng vì vậy, chờ condition variable khi giữ hai cấp làm chương trình treo ở cả 20 lần chạy (mục 8.2).
>
> Số đo là output thật, trên CPU Intel Core Ultra 7 165H (x86-64) với Ubuntu 22.04.5, kernel `6.8.0-40-generic` và glibc 2.35 (gói `2.35-0ubuntu3.20`). Công cụ là GCC 11.4 với libstdc++ 11, gdb 12.1, strace 5.16 và perf 6.8. Lab nào ghim thread thì ghim vào CPU 6 và CPU 10, là hai P-core khác nhau. Lab ghim bốn thread dùng thêm CPU 0 và CPU 3, là hai P-core khác nữa. Lab ở mục 15.1 chạy trong máy ảo Ubuntu 24.04.5, kernel `6.8.0-147-generic`, glibc 2.39, GCC 13.3 và cryptsetup 2.7.0 (gói `2:2.7.0-1ubuntu4.2`). Link tới glibc trỏ vào tag `glibc-2.35`, tới libstdc++ vào tag `releases/gcc-11.4.0`, tới kernel vào tag `v6.8`. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Muốn chạy lại thì đặt mọi file vào một thư mục và chạy theo thứ tự của note, vì lab sau có thể dùng file của lab trước. Code của MetaDefender Drive (MDD) được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/), giữ đúng số dòng.

## 1. Ý chính cần nắm

> **Mutex đệ quy là một mutex nhớ chủ (owner) và đếm số cấp.** Thread đang giữ nó được lock tiếp. Mỗi lần lock thêm một cấp, mỗi lần unlock bớt một cấp. Thread khác chỉ lấy được mutex khi số cấp về 0.

- **Là gì.** Với glibc 2.35, `std::recursive_mutex` là một `pthread_mutex_t` kiểu `PTHREAD_MUTEX_RECURSIVE` (mục 3). glibc nhớ chủ bằng TID và đếm cấp trong một số nguyên (mục 6.1). Từ cấp 2, lock và unlock chỉ đổi bộ đếm, không có lệnh atomic và không gọi futex (mục 6.2, 6.4).
- **Để làm gì.** Nó cho một hàm đang giữ mutex gọi hàm khác cũng lock mutex đó. Có những chỗ lần gọi lồng này thuộc về thiết kế: `fprintf()` bên trong `flockfile()` (mục 11.3), constructor gọi `dlopen()` (mục 15.2), callback chạy khi đang giữ mutex (mục 16.1). Còn khi hai hàm của cùng một class gọi nhau, tách phần không lock ra thì đơn giản hơn (mục 11.2). Lock trong signal handler thì vẫn không an toàn, dù handler chạy trên chính thread đang giữ mutex (mục 7.4).
- **Vì sao phải hiểu cơ chế.** Bộ đếm giấu đi hai điều. Thứ nhất, hàm lồng chạy ngay trong critical section của hàm ngoài. Nó có thể dùng dữ liệu đang sửa dở (mục 11.1), hay tạo ra một thứ tự khóa ngược khó thấy (mục 9.1). Thứ hai, `unlock()` xong chưa chắc mutex đã tự do. Unlock trước một việc chậm vì vậy có thể vô ích (mục 8.1), và chờ condition variable ở cấp 2 thì treo (mục 8.2).

## 2. Định nghĩa

Thread đang giữ một mutex là **chủ** (owner) của nó. Khi chủ của một mutex thường lock lại chính mutex đó, nó chờ một lần unlock mà chỉ nó làm được. Đó là tự deadlock (self-deadlock).

Mutex đệ quy (recursive mutex) cho chủ lock tiếp, và đếm chủ đã lock bao nhiêu lần. Mỗi lần lock thành công của chủ là một **cấp** (level). Số cấp đang giữ nằm trong **bộ đếm** (lock count). Chuẩn C++ đặt ba quy tắc ([[thread.mutex.recursive], đoạn 3](https://timsong-cpp.github.io/cppwp/n4861/thread.mutex.recursive#3)):

- Chủ gọi `lock()` hay `try_lock()` thì giữ thêm một cấp.
- Mỗi cấp cần một lần `unlock()`.
- Thread khác chỉ lấy được mutex khi chủ đã unlock hết các cấp.

Hình dưới đây vẽ các trạng thái đó. Thread T là chủ, thread U muốn lấy mutex và phải chờ tới khi bộ đếm về 0:

<p align="center">
  <img src="images/lock_count.svg" alt="Bộ đếm của mutex đệ quy: thread T lock thì bộ đếm tăng từ 0 lên 1, 2, mỗi unlock giảm một, thread U chỉ lấy được mutex khi bộ đếm về 0">
</p>

Chương trình dưới đây cho `add_twice()` giữ mutex rồi gọi `add()` hai lần, và `add()` lock lại chính mutex đó. Sau mỗi bước, nó in ba trường của glibc: `__lock` là futex word, `__count` là bộ đếm, `__owner` là chủ (mục 6.1). Nó cũng cho một thread khác thử `try_lock()` ngay lúc đó. Chế độ `plain` chạy cùng code với `std::mutex`:

<details>
<summary>Code</summary>

```cpp
// A function that holds a mutex calls another function that locks the same
// mutex. std::recursive_mutex counts the levels; std::mutex makes the thread
// wait for itself. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread nested.cpp -o nested
//   ./nested recursive
//   timeout 2 ./nested plain; echo "exit status: $?"

#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

template <typename mutex_type>
struct counter {
    mutex_type m;
    int value = 0;

    // Print the mutex fields, then let another thread call try_lock().
    void show(const char* step) {
        auto& data = m.native_handle()->__data;
        const char* owner = "other";
        if (data.__owner == 0) {
            owner = "0";
        } else if (data.__owner == gettid()) {
            owner = "self";
        }
        std::printf("%-20s %6d %7u  %-7s", step, data.__lock, data.__count, owner);

        bool locked = false;
        std::thread other([&] {
            locked = m.try_lock();
            if (locked) {
                m.unlock();
            }
        });
        other.join();
        std::printf("  %s\n", locked ? "true" : "false");
    }

    void add() {
        std::puts("  add() calls lock()");
        m.lock();
        ++value;
        show("  add: lock");
        m.unlock();
        show("  add: unlock");
    }

    void add_twice() {
        m.lock();
        show("add_twice: lock");
        add();
        add();
        m.unlock();
        show("add_twice: unlock");
    }
};

template <typename mutex_type>
void run() {
    counter<mutex_type> c;
    std::printf("%-20s %6s %7s  %-7s  %s\n", "step", "__lock", "__count", "__owner", "try_lock by other");
    c.add_twice();
    std::printf("value = %d\n", c.value);
}

int main(int argc, char** argv) {
    // Line-buffer stdout so the output survives being killed by timeout.
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc > 1 && std::strcmp(argv[1], "plain") == 0) {
        run<std::mutex>();
    } else {
        run<std::recursive_mutex>();
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread nested.cpp -o nested
./nested recursive
# -> step                 __lock __count  __owner  try_lock by other
# -> add_twice: lock           1       1  self     false
# ->   add() calls lock()
# ->   add: lock               1       2  self     false
# ->   add: unlock             1       1  self     false
# ->   add() calls lock()
# ->   add: lock               1       2  self     false
# ->   add: unlock             1       1  self     false
# -> add_twice: unlock         0       0  0        true
# -> value = 2
timeout 2 ./nested plain; echo "exit status: $?"
# -> step                 __lock __count  __owner  try_lock by other
# -> add_twice: lock           1       0  self     false
# ->   add() calls lock()
# -> exit status: 124
```

</details>

- **Bộ đếm đi 1, 2, 1, 2, 1, 0.** Lần lock của `add_twice()` là cấp 1. Mỗi lần lock của `add()` là cấp 2.
- **Unlock trong `add()` chỉ bớt một cấp.** Thread khác nhận `false` ở mọi dòng có bộ đếm từ 1 trở lên. Nó chỉ nhận `true` ở dòng cuối, khi bộ đếm về 0.
- **Futex word là 1 trong suốt thời gian đó.** Cấp thứ hai không đụng tới nó. Mục 6.2 cho thấy nhờ vậy cấp thứ hai không cần lệnh atomic nào.
- **Với `std::mutex`, Output dừng ở `add() calls lock()`.** Lần lock thứ hai không trả về, và `timeout` dừng chương trình sau 2 giây với mã 124. Mutex thường cũng ghi `__owner`, nhưng lock không so trường này với thread gọi ([`pthread_mutex_lock.c`, dòng 88-95](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L88-L95)). Nó cũng không dùng `__count`, nên cột này là 0 dù mutex đang bị giữ.

Theo chuẩn C++, lock lại một `std::mutex` mình đang giữ là undefined behavior ([[thread.mutex.requirements.mutex], đoạn 7](https://timsong-cpp.github.io/cppwp/n4861/thread.mutex.requirements.mutex#7)). Treo là hành vi của glibc 2.35. Mỗi chế độ chạy một lần, vì kết quả không phụ thuộc lịch chạy: thread phụ kết thúc rồi thread chính mới đi tiếp.

## 3. Cách tạo

Trên glibc 2.35, bốn cách dưới đây cho cùng một loại mutex:

<div align="center">

| Cách | Viết | Cần |
|:---|:---|:---|
| C++ | `std::recursive_mutex m;` | `<mutex>` |
| POSIX, lúc chạy | `pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE)`, rồi `pthread_mutex_init(&m, &attr)` | `<pthread.h>` |
| glibc, lúc compile | `pthread_mutex_t m = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;` | `<pthread.h>` và `_GNU_SOURCE` |
| C11 | `mtx_init(&m, mtx_plain \| mtx_recursive)` | `<threads.h>` |

</div>

C++ còn có `std::recursive_timed_mutex`, thêm `try_lock_for()` và `try_lock_until()` (mục 2.1 của [timed_mutex.md](../timed_mutex/timed_mutex.md)).

Hai chương trình dưới đây tạo mutex theo các cách trên, rồi in kích thước và trường `__kind`, nơi glibc ghi loại mutex (mục 13). Chương trình C++ kiểm thêm một ca của biến toàn cục: constructor của biến khác có dùng được mutex trước `main` không.

<details>
<summary>Code (init.c)</summary>

```c
/* Three ways to create a recursive mutex in C, and what they leave in __kind.
   The static initializer needs _GNU_SOURCE. Build and run:
     LC_ALL=C gcc -Wall -Wextra init.c -o init_c 2>&1 | grep error:
     gcc -D_GNU_SOURCE -Wall -Wextra init.c -o init_c && ./init_c */

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <threads.h>

static pthread_mutex_t by_macro = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;

int main(void) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_t by_attr;
    pthread_mutex_init(&by_attr, &attr);
    pthread_mutexattr_destroy(&attr);

    mtx_t by_c11;
    mtx_init(&by_c11, mtx_plain | mtx_recursive);
    pthread_mutex_t copy; /* mtx_t is opaque: read its bytes as a pthread_mutex_t */
    memcpy(&copy, &by_c11, sizeof(copy));

    printf("%-34s %6s %6s\n", "created by", "__kind", "sizeof");
    printf("%-34s %6d %6zu\n", "static initializer", by_macro.__data.__kind, sizeof(by_macro));
    printf("%-34s %6d %6zu\n", "pthread_mutexattr_settype", by_attr.__data.__kind, sizeof(by_attr));
    printf("%-34s %6d %6zu\n", "mtx_init(mtx_plain|mtx_recursive)", copy.__data.__kind, sizeof(by_c11));

    mtx_destroy(&by_c11);
    pthread_mutex_destroy(&by_attr);
}
```

</details>

<details>
<summary>Code (init.cpp)</summary>

```cpp
// The C++ mutex classes and their __kind, and a constinit recursive mutex that
// the constructor of an earlier global already uses. Build and run:
//   g++ -std=c++20 -Wall -Wextra -pthread init.cpp -o init_cpp && ./init_cpp
// The internal macro _GTHREAD_USE_RECURSIVE_MUTEX_INIT_FUNC makes libstdc++
// call pthread_mutex_init in the constructor instead. Lab use only: it shows
// what happens without constant initialization.

#include <cstdio>
#include <mutex>

extern std::recursive_mutex early_mutex;

struct early_user {
    early_user() {
        // Line-buffer stdout so the output survives being killed by timeout.
        std::setvbuf(stdout, nullptr, _IOLBF, 0);
        auto& data = early_mutex.native_handle()->__data;
        std::printf("before main: __kind = %d, locking twice\n", data.__kind);
        std::lock_guard<std::recursive_mutex> first(early_mutex);
        std::lock_guard<std::recursive_mutex> second(early_mutex);
        std::printf("before main: __count = %u\n", data.__count);
    }
};

early_user user;                             // its constructor runs before main
constinit std::recursive_mutex early_mutex;  // defined after user, on purpose

template <typename mutex_type>
void show(const char* name) {
    mutex_type m;
    std::printf("%-34s %6d %6zu\n", name, m.native_handle()->__data.__kind, sizeof(m));
}

int main() {
    std::printf("%-34s %6s %6s\n", "type", "__kind", "sizeof");
    show<std::recursive_mutex>("std::recursive_mutex");
    show<std::recursive_timed_mutex>("std::recursive_timed_mutex");
    show<std::mutex>("std::mutex");
}
```

</details>

<details>
<summary>Output</summary>

```bash
LC_ALL=C gcc -Wall -Wextra init.c -o init_c 2>&1 | grep error:
# -> init.c:11:35: error: 'PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP' undeclared here (not in a function); did you mean 'PTHREAD_MUTEX_INITIALIZER'?
gcc -D_GNU_SOURCE -Wall -Wextra init.c -o init_c && ./init_c
# -> created by                         __kind sizeof
# -> static initializer                      1     40
# -> pthread_mutexattr_settype               1     40
# -> mtx_init(mtx_plain|mtx_recursive)       1     40
g++ -std=c++20 -Wall -Wextra -pthread init.cpp -o init_cpp && ./init_cpp
# -> before main: __kind = 1, locking twice
# -> before main: __count = 2
# -> type                               __kind sizeof
# -> std::recursive_mutex                    1     40
# -> std::recursive_timed_mutex              1     40
# -> std::mutex                              0     40
nm -C init_cpp | grep early_mutex | cut -c18-
# -> D early_mutex
LC_ALL=C g++ -std=c++20 -D_GTHREAD_USE_RECURSIVE_MUTEX_INIT_FUNC -pthread init.cpp -o init_func 2>&1 | grep error:
# -> init.cpp:26:32: error: 'constinit' variable 'early_mutex' does not have a constant initializer
# -> init.cpp:26:32: error: call to non-'constexpr' function 'std::recursive_mutex::recursive_mutex()'
g++ -std=c++20 -D_GTHREAD_USE_RECURSIVE_MUTEX_INIT_FUNC -Dconstinit= -pthread init.cpp -o init_func
timeout 2 ./init_func; echo "exit status: $?"
# -> before main: __kind = 0, locking twice
# -> exit status: 124
```

</details>

- **Cả bốn cách cho `__kind` là 1 và 40 byte.** 1 là giá trị của `PTHREAD_MUTEX_RECURSIVE_NP` ([`pthread.h`, dòng 47-52](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthread.h#L47-L52)). `std::mutex` cũng 40 byte, với `__kind` là 0. Bộ đếm không làm mutex to thêm, vì `pthread_mutex_t` của mutex thường cũng có sẵn trường đó (mục 6.1).
- **Trong C, macro khởi tạo tĩnh cần `_GNU_SOURCE`.** Thiếu nó thì gcc báo `undeclared` và gợi ý `PTHREAD_MUTEX_INITIALIZER`. Làm theo gợi ý thì compile được, nhưng nhận một mutex thường ([dòng 90-99](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthread.h#L90-L99)). Trên Linux, g++ tự định nghĩa `_GNU_SOURCE`, gcc thì không ([FAQ của libstdc++](https://gcc.gnu.org/onlinedocs/libstdc++/faq.html#faq.predefined)).
- **Với libstdc++ 11, `std::recursive_mutex` toàn cục dùng được trước khi constructor của nó tới lượt.** Biến `user` được định nghĩa trước `early_mutex`, nên constructor của `user` chạy trước. Nó vẫn thấy `__kind = 1` và lock được hai cấp. Lý do: constructor của mutex chỉ gán hằng số ([`std/mutex`, dòng 67-91](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L67-L91)), nên compiler ghi sẵn giá trị vào file chương trình. `constinit` compile được là nhờ vậy. Chữ `D` của [`nm`](https://manpages.ubuntu.com/manpages/jammy/en/man1/nm.1.html) cũng nói điều đó: biến nằm trong vùng dữ liệu đã khởi tạo.
- **Chuẩn C++ không hứa điều này.** Constructor của `std::mutex` là `constexpr` ([[thread.mutex.class]](https://timsong-cpp.github.io/cppwp/n4861/thread.mutex.class)), của `std::recursive_mutex` thì không ([[thread.mutex.recursive]](https://timsong-cpp.github.io/cppwp/n4861/thread.mutex.recursive)). Code phải compile với nhiều thư viện chuẩn thì không nên dựa vào nó.

Phần cuối của Output là mẫu đối chứng. Một macro nội bộ của libstdc++ buộc constructor gọi `pthread_mutex_init()` lúc chạy, và khi đó `constinit` bị từ chối. Bỏ `constinit` thì compile được, nhưng chương trình treo. Lúc `user` dùng mutex, vùng nhớ của nó còn toàn số 0, tức một mutex thường (`__kind = 0`). Lần lock thứ hai vì vậy tự deadlock, và `timeout` trả 124.

## 4. Quy tắc lock và unlock

POSIX và C++ đếm cấp như nhau, nhưng báo lỗi khác nhau. Khi thread không phải chủ unlock một mutex đệ quy, POSIX buộc hàm trả `EPERM`. C++ coi lời gọi đó là undefined behavior.

### 4.1. POSIX và glibc

Chương trình dưới đây thử chín tình huống trên ba loại mutex của POSIX, rồi in mã mà glibc trả về. Ở tình huống đầu, chủ lock lại bằng `pthread_mutex_timedlock()` với hạn 200 ms, để ca tự deadlock kết thúc được.

<details>
<summary>Code</summary>

```cpp
// What each POSIX mutex type answers when the rules are bent. Every cell uses
// a fresh mutex. The owner locks again through pthread_mutex_timedlock with a
// 200 ms limit, so a self-deadlock ends as ETIMEDOUT. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread rules.cpp -o rules && ./rules

#include <pthread.h>

#include <cstdio>
#include <cstring>
#include <ctime>
#include <thread>

using action = int (*)(pthread_mutex_t*);

static int on_other_thread(action act, pthread_mutex_t* m) {
    int rc = 0;
    std::thread other([&] { rc = act(m); });
    other.join();
    return rc;
}

static int lock_200ms(pthread_mutex_t* m) {
    timespec end;
    clock_gettime(CLOCK_REALTIME, &end);
    end.tv_nsec += 200'000'000;
    if (end.tv_nsec >= 1'000'000'000) {
        end.tv_sec += 1;
        end.tv_nsec -= 1'000'000'000;
    }
    return pthread_mutex_timedlock(m, &end);
}

static int owner_relocks(pthread_mutex_t* m) {
    pthread_mutex_lock(m);
    return lock_200ms(m);
}

static int owner_trylocks(pthread_mutex_t* m) {
    pthread_mutex_lock(m);
    return pthread_mutex_trylock(m);
}

static int other_trylocks(pthread_mutex_t* m) {
    pthread_mutex_lock(m);
    return on_other_thread(pthread_mutex_trylock, m);
}

static int other_unlocks(pthread_mutex_t* m) {
    pthread_mutex_lock(m);
    return on_other_thread(pthread_mutex_unlock, m);
}

static int third_trylocks(pthread_mutex_t* m) {
    other_unlocks(m);
    return on_other_thread(pthread_mutex_trylock, m);
}

static int destroy_held(pthread_mutex_t* m) {
    pthread_mutex_lock(m);
    return pthread_mutex_destroy(m);
}

static int two_locks_one_unlock(pthread_mutex_t* m) {
    pthread_mutex_lock(m);
    pthread_mutex_lock(m);
    pthread_mutex_unlock(m);
    return on_other_thread(pthread_mutex_trylock, m);
}

static int two_locks_two_unlocks(pthread_mutex_t* m) {
    pthread_mutex_lock(m);
    pthread_mutex_lock(m);
    pthread_mutex_unlock(m);
    pthread_mutex_unlock(m);
    return on_other_thread(pthread_mutex_trylock, m);
}

static const char* cell(int type, action act) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, type);
    pthread_mutex_t m;
    pthread_mutex_init(&m, &attr);
    int rc = act(&m);
    return rc == 0 ? "0" : strerrorname_np(rc);
}

static void row(const char* label, action act) {
    std::printf("%-38s %-10s %-11s %s\n", label, cell(PTHREAD_MUTEX_NORMAL, act),
                cell(PTHREAD_MUTEX_ERRORCHECK, act), cell(PTHREAD_MUTEX_RECURSIVE, act));
}

static void recursive_row(const char* label, action act) {
    std::printf("%-38s %-10s %-11s %s\n", label, "-", "-", cell(PTHREAD_MUTEX_RECURSIVE, act));
}

int main() {
    std::printf("%-38s %-10s %-11s %s\n", "situation", "NORMAL", "ERRORCHECK", "RECURSIVE");
    row("owner locks again (200 ms limit)", owner_relocks);
    row("owner calls trylock", owner_trylocks);
    row("another thread calls trylock", other_trylocks);
    row("another thread calls unlock", other_unlocks);
    row("  after that, a third thread: trylock", third_trylocks);
    row("unlock of a free mutex", pthread_mutex_unlock);
    row("destroy while held", destroy_held);
    recursive_row("2 locks, 1 unlock, other: trylock", two_locks_one_unlock);
    recursive_row("2 locks, 2 unlocks, other: trylock", two_locks_two_unlocks);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread rules.cpp -o rules && ./rules
# -> situation                              NORMAL     ERRORCHECK  RECURSIVE
# -> owner locks again (200 ms limit)       ETIMEDOUT  EDEADLK     0
# -> owner calls trylock                    EBUSY      EBUSY       0
# -> another thread calls trylock           EBUSY      EBUSY       EBUSY
# -> another thread calls unlock            0          EPERM       EPERM
# ->   after that, a third thread: trylock  0          EBUSY       EBUSY
# -> unlock of a free mutex                 0          EPERM       EPERM
# -> destroy while held                     EBUSY      EBUSY       EBUSY
# -> 2 locks, 1 unlock, other: trylock      -          -           EBUSY
# -> 2 locks, 2 unlocks, other: trylock     -          -           0
for i in $(seq 20); do ./rules | md5sum; done | sort | uniq -c
# ->      20 7739cabe8a347d3008fdf78cfdae2dc0  -
```

</details>

Output là câu trả lời của glibc 2.35, còn đặc tả là chuyện khác. Bảng dưới đây ghép hai thứ, theo [`pthread_mutex_lock`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutex_lock.html) và [`pthread_mutex_destroy`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutex_destroy.html). UB là undefined behavior theo POSIX, kèm câu trả lời của glibc trong Output:

<div align="center">

| Tình huống | `NORMAL` | `ERRORCHECK` | `RECURSIVE` |
|:---|:---|:---|:---|
| Chủ gọi lock | Deadlock | `EDEADLK` | `0`, thêm một cấp |
| Chủ gọi trylock | `EBUSY` | `EBUSY` | `0`, thêm một cấp |
| Thread khác gọi trylock | `EBUSY` | `EBUSY` | `EBUSY` |
| Thread khác gọi unlock | UB. glibc trả `0` và unlock thật | `EPERM` | `EPERM` |
| Unlock một mutex tự do | UB. glibc trả `0` | `EPERM` | `EPERM` |
| Destroy khi đang bị giữ | UB. glibc trả `EBUSY` | UB. glibc trả `EBUSY` | UB. glibc trả `EBUSY` |

</div>

- **Chủ lock lại là chỗ ba loại khác nhau.** `NORMAL` chờ chính nó: trong lab, nó hết hạn 200 ms và trả `ETIMEDOUT`. `ERRORCHECK` báo lỗi. `RECURSIVE` đếm thêm một cấp.
- **Unlock sai thread bị từ chối và không đổi gì.** Sau lần unlock sai, thread thứ ba vẫn nhận `EBUSY` từ mutex đệ quy. Với `NORMAL`, thread thứ ba lấy được mutex dù chủ chưa unlock.
- **Số lần unlock phải bằng số lần lock.** Sau 2 lock và 1 unlock, thread khác nhận `EBUSY`. Sau 2 lock và 2 unlock, nó nhận `0`.
- **Unlock một cấp bên trong không đồng bộ bộ nhớ.** Với mutex đệ quy, POSIX ghi rằng chủ lock lại thì không acquire mutex, và unlock khi bộ đếm lớn hơn 1 thì không release nó ([POSIX XBD 4.15.2](https://pubs.opengroup.org/onlinepubs/9799919799/basedefs/V1_chap04.html#tag_04_15_02)). Chỉ lần lock đầu và lần unlock cuối đồng bộ bộ nhớ với thread khác.

Bảng của Output giống hệt nhau ở 20 lần chạy tiếp theo. Còn hai lỗi không có trong bảng: vượt số cấp tối đa (mục 6.5) và chủ kết thúc khi đang giữ (mục 7.1). Loại `ERRORCHECK` có note riêng, [errorcheck_mutex.md](../errorcheck_mutex/errorcheck_mutex.md).

### 4.2. C++

Chương trình dưới đây kiểm bốn điều khi dùng `std::recursive_mutex`: `try_lock()` của chủ, `unlock()` từ thread khác, hai `unique_lock` trên một mutex, và `std::scoped_lock` nhận một mutex hai lần. Script đi kèm chạy hai ca `std::mutex` bị kẹt. Nó đọc trạng thái và thời gian CPU của thread kẹt, để biết thread đang quay vòng hay đang ngủ.

<details>
<summary>Code (cpp_rules.cpp)</summary>

```cpp
// The C++ side of a recursive mutex: try_lock by the owner, unlock by the
// wrong thread, unique_lock, and scoped_lock given the same mutex twice.
// The modes "transfer" and "relock" use std::mutex and never finish; they
// report how the stuck thread behaves. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread cpp_rules.cpp -o cpp_rules && ./cpp_rules
//   bash stuck.sh

#include <pthread.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>

template <typename mutex_type>
struct account {
    mutex_type m;
    int balance = 100;
};

template <typename mutex_type>
void transfer(account<mutex_type>& from, account<mutex_type>& to, int amount) {
    std::scoped_lock lock(from.m, to.m);
    from.balance -= amount;
    to.balance += amount;
    std::printf("transfer(acc, acc): inside, __count = %u\n", from.m.native_handle()->__data.__count);
}

static void show(const char* label, std::recursive_mutex& m) {
    auto& data = m.native_handle()->__data;
    const char* owner = "other";
    if (data.__owner == 0) {
        owner = "0";
    } else if (data.__owner == getpid()) {  // the main thread's TID is the PID
        owner = "main";
    }
    std::printf("%s: __count = %u, __owner = %s\n", label, data.__count, owner);
}

static void check_recursive() {
    std::recursive_mutex m;

    m.lock();
    bool again = m.try_lock();
    std::printf("try_lock() by the owner -> %s\n", again ? "true" : "false");
    show("  after it", m);

    show("before unlock() by another thread", m);
    std::thread other([&] {
        m.unlock();  // breaks the precondition on purpose: this thread is not the owner
        std::puts("  unlock() returned, no exception");
    });
    other.join();
    show("after unlock() by another thread", m);
    m.unlock();
    m.unlock();

    {
        std::unique_lock<std::recursive_mutex> first(m);
        try {
            first.lock();
        } catch (const std::system_error& e) {
            std::printf("same unique_lock, lock() again -> system_error %s\n", strerrorname_np(e.code().value()));
        }
        show("  after it", m);
        std::unique_lock<std::recursive_mutex> second(m);
        show("second unique_lock on the same mutex", m);
    }
    show("both unique_lock destroyed", m);

    account<std::recursive_mutex> acc;
    transfer(acc, acc, 30);
    show("transfer(acc, acc): returned", acc.m);
}

// Run a body that never returns, and look at its thread 1 s later.
template <typename body_type>
void watch(body_type body) {
    pid_t tid = 0;
    std::thread stuck([&] {
        __atomic_store_n(&tid, gettid(), __ATOMIC_RELEASE);
        body();
    });
    std::this_thread::sleep_for(std::chrono::seconds(1));

    timespec cpu;
    clockid_t clock;
    pthread_getcpuclockid(stuck.native_handle(), &clock);
    clock_gettime(clock, &cpu);
    std::ifstream file("/proc/self/task/" + std::to_string(__atomic_load_n(&tid, __ATOMIC_ACQUIRE)) + "/stat");
    std::string stat;
    std::getline(file, stat);
    char state = stat[stat.rfind(')') + 2];
    std::printf("state %c cpu_ms %.0f\n", state, cpu.tv_sec * 1e3 + cpu.tv_nsec / 1e6);
    stuck.join();
}

int main(int argc, char** argv) {
    // Line-buffer stdout so the output survives being killed by timeout.
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc > 1 && std::strcmp(argv[1], "transfer") == 0) {
        account<std::mutex> acc;
        watch([&] { transfer(acc, acc, 30); });
    } else if (argc > 1 && std::strcmp(argv[1], "relock") == 0) {
        std::mutex m;
        watch([&] {
            m.lock();
            m.lock();
        });
    } else {
        check_recursive();
    }
}
```

</details>

<details>
<summary>Code (stuck.sh)</summary>

```bash
#!/bin/bash
# Run each mode that never finishes 5 times under timeout, print every run,
# then the median and min-max of the CPU time used in the first second.
for mode in transfer relock; do
    for run in 1 2 3 4 5; do
        line=$(timeout 2 ./cpp_rules $mode)
        echo "$mode run $run: $line, exit status $?"
    done | tee "$mode.log"
    sed 's/.*cpu_ms \([0-9]*\).*/\1/' "$mode.log" | sort -n |
        awk -v mode=$mode '{ v[NR] = $1 } END { printf "%s: cpu_ms median %d, min-max %d-%d\n", mode, v[3], v[1], v[NR] }'
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread cpp_rules.cpp -o cpp_rules && ./cpp_rules
# -> try_lock() by the owner -> true
# ->   after it: __count = 2, __owner = main
# -> before unlock() by another thread: __count = 2, __owner = main
# ->   unlock() returned, no exception
# -> after unlock() by another thread: __count = 2, __owner = main
# -> same unique_lock, lock() again -> system_error EDEADLK
# ->   after it: __count = 1, __owner = main
# -> second unique_lock on the same mutex: __count = 2, __owner = main
# -> both unique_lock destroyed: __count = 0, __owner = 0
# -> transfer(acc, acc): inside, __count = 2
# -> transfer(acc, acc): returned: __count = 0, __owner = 0
for i in $(seq 20); do ./cpp_rules | md5sum; done | sort | uniq -c
# ->      20 2efbb70baa428992696a8312365ff237  -
bash stuck.sh
# -> transfer run 1: state R cpu_ms 999, exit status 124
# -> transfer run 2: state R cpu_ms 999, exit status 124
# -> transfer run 3: state R cpu_ms 999, exit status 124
# -> transfer run 4: state R cpu_ms 999, exit status 124
# -> transfer run 5: state R cpu_ms 1002, exit status 124
# -> transfer: cpu_ms median 999, min-max 999-1002
# -> relock run 1: state S cpu_ms 0, exit status 124
# -> relock run 2: state S cpu_ms 0, exit status 124
# -> relock run 3: state S cpu_ms 0, exit status 124
# -> relock run 4: state S cpu_ms 0, exit status 124
# -> relock run 5: state S cpu_ms 0, exit status 124
# -> relock: cpu_ms median 0, min-max 0-0
```

</details>

- **Chủ gọi `try_lock()` thì nhận `true` và giữ thêm một cấp.** Vì vậy `true` không có nghĩa là mutex vừa rảnh.
- **`unlock()` từ thread khác trả về mà không báo gì.** glibc trả `EPERM`, nhưng `std::recursive_mutex::unlock()` bỏ giá trị trả về ([`std/mutex`, dòng 122-127](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L122-L127)). Bộ đếm vẫn là 2 và chủ không đổi. Theo chuẩn, đây là undefined behavior, vì thread gọi phải đang giữ mutex ([[thread.mutex.requirements.mutex], đoạn 22](https://timsong-cpp.github.io/cppwp/n4861/thread.mutex.requirements.mutex#22)).
- **Đệ quy là tính chất của mutex, không phải của `unique_lock`.** Gọi `lock()` lần nữa trên cùng một `unique_lock` thì nhận `system_error` với mã `EDEADLK`. `unique_lock` kiểm cờ sở hữu của chính nó trước khi gọi mutex ([[thread.lock.unique.locking], đoạn 4](https://timsong-cpp.github.io/cppwp/n4861/thread.lock.unique.locking#4), [`bits/unique_lock.h`, dòng 130-142](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/unique_lock.h#L130-L142)), nên bộ đếm vẫn là 1. Một `unique_lock` thứ hai trên cùng mutex thì thêm được một cấp.
- **`std::scoped_lock` nhận một mutex đệ quy hai lần thì giữ hai cấp.** Trong `transfer(acc, acc)`, bộ đếm là 2. Ra khỏi hàm, bộ đếm về 0.

Với `std::mutex`, hai ca dưới đây là undefined behavior, vì thread gọi `lock()` hay `try_lock()` trên mutex mình đang giữ ([[thread.mutex.requirements.mutex], đoạn 7 và 15](https://timsong-cpp.github.io/cppwp/n4861/thread.mutex.requirements.mutex#7)). Trên máy đo, cả hai đều kẹt ở cả 5 lần chạy, nhưng theo hai kiểu:

<div align="center">

| Ca | Trạng thái của thread | CPU dùng trong giây đầu, median (min-max) | Kiểu kẹt |
|:---|:---:|---:|:---|
| `transfer(acc, acc)` | `R`, đang chạy | 999 ms (999-1002) | Livelock |
| Lock hai lần (`relock`) | `S`, đang ngủ | 0 ms (0-0) | Tự deadlock |

</div>

Livelock nằm trong vòng lặp của `std::lock()`, hàm mà `scoped_lock` gọi. Mỗi vòng, nó lock tham số thứ nhất, rồi `try_lock()` tham số thứ hai. Hai tham số là một mutex, nên `try_lock()` thất bại. Nó unlock rồi làm lại từ đầu ([dòng 589-606](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L589-L606)). Mục 9.2 gặp lại vòng lặp này ở một ca mà mutex đệ quy cũng không thoát.

## 5. Thuật toán

Có sẵn một mutex thường, chỉ cần thêm hai biến là dựng được mutex đệ quy. Mục này dựng nó bằng C++, rồi trả lời hai câu hỏi của bản cài: đọc chủ thế nào khi chưa giữ mutex, và xóa chủ lúc nào.

### 5.1. Ba biến trạng thái

Bản cài giữ trạng thái trong ba biến:

<div align="center">

| Biến | Kiểu | Giữ gì | Ai được ghi |
|:---|:---|:---|:---|
| `base` | `std::mutex` | Loại trừ lẫn nhau giữa các thread | Mọi thread, qua lock và unlock |
| `owner` | `std::atomic<std::thread::id>` | Id của chủ, hay id rỗng khi không có chủ | Chỉ thread đang giữ `base` |
| `count` | `unsigned` | Số cấp chủ đang giữ | Chỉ thread đang giữ `base` |

</div>

`lock()` làm ba bước:

1. So `owner` với id của mình. Bằng nhau thì tăng `count` rồi xong.
2. Khác nhau thì gọi `base.lock()`. Đây là chỗ duy nhất phải chờ.
3. Ghi id của mình vào `owner`, đặt `count` là 1.

`unlock()` cũng làm ba bước:

1. `owner` không phải id của mình thì báo lỗi `EPERM`.
2. Trừ `count` đi 1. Còn khác 0 thì xong, `base` vẫn bị giữ.
3. Về 0 thì xóa `owner`, rồi mới gọi `base.unlock()`.

`try_lock()` giống `lock()`, chỉ thay `base.lock()` bằng `base.try_lock()`. Class `recursive_lock` ở khối Code đầu tiên dưới đây làm đúng các bước đó. Khi `count` đã đầy, cả hai hàm ném `EAGAIN`. Ở ca này, `try_lock()` của `std::recursive_mutex` không ném mà trả `false` (mục 6.5). `recursive_lock` báo lỗi cùng một cách ở cả hai hàm để code ngắn hơn. Hai hàm `unlock_all()` và `lock_levels()` dành cho condition variable (mục 8.3).

Chương trình thứ hai kiểm `recursive_lock`: hai thread, ghim vào CPU 6 và CPU 10, lock hai cấp rồi tăng một biến `long` thường. Mỗi thread chạy 1 000 000 vòng. Output còn có hai bản cố ý làm sai `unlock()`: `clear_last` xóa `owner` sau `base.unlock()`, `never_clear` không xóa. Mục 5.3 giải thích hai bản này.

<details>
<summary>Code (recursive_lock.hpp)</summary>

```cpp
// A recursive mutex built on std::mutex. Three variables: the base lock, the
// owner and the number of levels the owner holds.
#pragma once

#include <atomic>
#include <limits>
#include <mutex>
#include <system_error>
#include <thread>

class recursive_lock {
public:
    void lock() {
        std::thread::id self = std::this_thread::get_id();
        if (owner.load(std::memory_order_relaxed) == self) {
            add_level();
            return;
        }
        base.lock();
        take(self);
    }

    bool try_lock() {
        std::thread::id self = std::this_thread::get_id();
        if (owner.load(std::memory_order_relaxed) == self) {
            add_level();
            return true;
        }
        if (!base.try_lock()) {
            return false;
        }
        take(self);
        return true;
    }

    void unlock() {
        check_owner();
        if (--count != 0) {
            return;
        }
        owner.store(std::thread::id(), std::memory_order_relaxed);
        base.unlock();
    }

    // Gives up every level at once and returns how many there were.
    unsigned unlock_all() {
        check_owner();
        unsigned levels = count;
        count = 1;
        unlock();
        return levels;
    }

    // Takes the lock again with the number of levels unlock_all() returned.
    void lock_levels(unsigned levels) {
        lock();
        count = levels;
    }

private:
    void take(std::thread::id self) {
        owner.store(self, std::memory_order_relaxed);
        count = 1;
    }

    void add_level() {
        if (count == std::numeric_limits<unsigned>::max()) {
            throw std::system_error(std::make_error_code(std::errc::resource_unavailable_try_again));
        }
        ++count;
    }

    void check_owner() const {
        if (owner.load(std::memory_order_relaxed) != std::this_thread::get_id()) {
            throw std::system_error(std::make_error_code(std::errc::operation_not_permitted));
        }
    }

    std::mutex base;
    std::atomic<std::thread::id> owner{};
    unsigned count = 0;
};
```

</details>

<details>
<summary>Code (stress.cpp)</summary>

```cpp
// Two threads take the same lock two levels deep and increment a plain counter.
// The run ends in one of: ok, lost (wrong counter), not_owner (EPERM thrown),
// overflow (EAGAIN thrown), hang (no round finished for 2 seconds), abort.
// The header under test is chosen on the build line. Build and run:
//   g++ -std=c++17 -O2 -g -Wall -Wextra -pthread -DLOCK_HEADER='"recursive_lock.hpp"' ./stress.cpp -o stress
//   ./stress <rounds> [pauses while holding one level] [pauses while holding two]
#include LOCK_HEADER

#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <immintrin.h>
#include <pthread.h>
#include <sched.h>
#include <unistd.h>

recursive_lock m;
long counter = 0;

struct alignas(64) progress {
    std::atomic<long> rounds{0};
};
progress done[2];
std::atomic<int> ready{0};

void spin(int n) {
    for (int i = 0; i < n; ++i) {
        _mm_pause();
    }
}

void worker(int id, int cpu, long rounds, int one, int two) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof set, &set) != 0) {
        printf("cannot pin to CPU %d\n", cpu);
        _exit(1);
    }
    ++ready;
    while (ready != 2) {
    }
    try {
        for (long i = 1; i <= rounds; ++i) {
            m.lock();
            spin(one);
            m.lock();
            ++counter;
            spin(two);
            m.unlock();
            m.unlock();
            done[id].rounds.store(i, std::memory_order_relaxed);
        }
    } catch (const std::system_error& e) {
        int err = e.code().value();
        printf("%s errno=%d round=%ld\n", err == EPERM ? "not_owner" : "overflow", err, done[id].rounds + 1);
        fflush(stdout);
        _exit(2);
    }
}

[[gnu::noinline]] void hang(long a, long b) {
    printf("hang rounds=%ld+%ld\n", a, b);
    fflush(stdout);
    _exit(3);
}

int main(int argc, char** argv) {
    long rounds = argc > 1 ? atol(argv[1]) : 1000000;
    int one = argc > 2 ? atoi(argv[2]) : 0;
    int two = argc > 3 ? atoi(argv[3]) : 0;
    std::thread t0(worker, 0, 6, rounds, one, two);
    std::thread t1(worker, 1, 10, rounds, one, two);
    long last = -1;
    int idle = 0;
    while (true) {
        long a = done[0].rounds;
        long b = done[1].rounds;
        if (a == rounds && b == rounds) {
            break;
        }
        idle = a + b == last ? idle + 1 : 0;
        if (idle == 200) {
            hang(a, b);
        }
        last = a + b;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    t0.join();
    t1.join();
    bool ok = counter == 2 * rounds;
    printf("%s counter=%ld expected=%ld\n", ok ? "ok" : "lost", counter, 2 * rounds);
    return ok ? 0 : 4;
}
```

</details>

<details>
<summary>Code (runs.sh)</summary>

```bash
#!/bin/bash
# Runs a stress binary several times, prints run number, exit code and result
# of each run, three runs per line, then counts the outcomes.
# Usage: ./runs.sh <runs> <binary> [arguments of the binary]
n=$1
shift
for ((i = 1; i <= n; i++)); do
    line=$(timeout 120 "./$@" 2>&1)
    code=$?
    if ((code == 134)); then line="abort ${line%%$'\n'*}"; fi
    if ((code == 124)); then line="timeout"; fi
    echo "$i exit=$code $line"
done | awk '{ printf "%-48.47s%s", $0, NR % 3 ? "" : "\n"; count[$3]++ } END {
    if (NR % 3) print ""
    printf "summary: runs=%d", NR
    k = split("ok lost not_owner overflow hang abort timeout", name)
    for (j = 1; j <= k; j++) printf " %s=%d", name[j], count[name[j]]
    print "" }'
```

</details>

<details>
<summary>Output</summary>

```bash
sed '/owner.store(std::thread::id()/{N;s/\(.*\)\n\(.*\)/\2\n\1/}' recursive_lock.hpp > clear_last.hpp
diff -U1 --label recursive_lock.hpp --label clear_last.hpp recursive_lock.hpp clear_last.hpp
# -> --- recursive_lock.hpp
# -> +++ clear_last.hpp
# -> @@ -40,4 +40,4 @@
# ->          }
# -> -        owner.store(std::thread::id(), std::memory_order_relaxed);
# ->          base.unlock();
# -> +        owner.store(std::thread::id(), std::memory_order_relaxed);
# ->      }
sed '/owner.store(std::thread::id()/d' recursive_lock.hpp > never_clear.hpp
diff -U1 --label recursive_lock.hpp --label never_clear.hpp recursive_lock.hpp never_clear.hpp
# -> --- recursive_lock.hpp
# -> +++ never_clear.hpp
# -> @@ -40,3 +40,2 @@
# ->          }
# -> -        owner.store(std::thread::id(), std::memory_order_relaxed);
# ->          base.unlock();
for h in recursive_lock clear_last never_clear; do g++ -std=c++17 -O2 -g -Wall -Wextra -pthread -DLOCK_HEADER="\"$h.hpp\"" ./stress.cpp -o $h; done
./runs.sh 20 recursive_lock 1000000
# -> 1 exit=0 ok counter=2000000 expected=2000000    2 exit=0 ok counter=2000000 expected=2000000    3 exit=0 ok counter=2000000 expected=2000000
# -> 4 exit=0 ok counter=2000000 expected=2000000    5 exit=0 ok counter=2000000 expected=2000000    6 exit=0 ok counter=2000000 expected=2000000
# -> 7 exit=0 ok counter=2000000 expected=2000000    8 exit=0 ok counter=2000000 expected=2000000    9 exit=0 ok counter=2000000 expected=2000000
# -> 10 exit=0 ok counter=2000000 expected=2000000   11 exit=0 ok counter=2000000 expected=2000000   12 exit=0 ok counter=2000000 expected=2000000
# -> 13 exit=0 ok counter=2000000 expected=2000000   14 exit=0 ok counter=2000000 expected=2000000   15 exit=0 ok counter=2000000 expected=2000000
# -> 16 exit=0 ok counter=2000000 expected=2000000   17 exit=0 ok counter=2000000 expected=2000000   18 exit=0 ok counter=2000000 expected=2000000
# -> 19 exit=0 ok counter=2000000 expected=2000000   20 exit=0 ok counter=2000000 expected=2000000
# -> summary: runs=20 ok=20 lost=0 not_owner=0 overflow=0 hang=0 abort=0 timeout=0
./runs.sh 100 clear_last 1000000
# -> 1 exit=2 not_owner errno=1 round=1361           2 exit=2 not_owner errno=1 round=69             3 exit=2 not_owner errno=1 round=609
# -> 4 exit=2 not_owner errno=1 round=122            5 exit=2 not_owner errno=1 round=8563           6 exit=2 not_owner errno=1 round=307
# -> 7 exit=2 not_owner errno=1 round=691            8 exit=2 not_owner errno=1 round=91             9 exit=2 not_owner errno=1 round=166
# -> 10 exit=2 not_owner errno=1 round=335           11 exit=2 not_owner errno=1 round=44061         12 exit=2 not_owner errno=1 round=1065
# -> 13 exit=2 not_owner errno=1 round=18953         14 exit=2 not_owner errno=1 round=791           15 exit=2 not_owner errno=1 round=8505
# -> 16 exit=2 not_owner errno=1 round=31013         17 exit=2 not_owner errno=1 round=1336          18 exit=2 not_owner errno=1 round=606
# -> 19 exit=2 not_owner errno=1 round=518           20 exit=2 not_owner errno=1 round=342           21 exit=2 not_owner errno=1 round=9869
# -> 22 exit=2 not_owner errno=1 round=183           23 exit=2 not_owner errno=1 round=884           24 exit=2 not_owner errno=1 round=5564
# -> 25 exit=2 not_owner errno=1 round=390           26 exit=3 hang rounds=3215+3253                 27 exit=2 not_owner errno=1 round=1950
# -> 28 exit=2 not_owner errno=1 round=2207          29 exit=2 not_owner errno=1 round=3397          30 exit=2 not_owner errno=1 round=1278
# -> 31 exit=3 hang rounds=9265+9052                 32 exit=2 not_owner errno=1 round=13            33 exit=2 not_owner errno=1 round=949
# -> 34 exit=2 not_owner errno=1 round=16459         35 exit=2 not_owner errno=1 round=4159          36 exit=2 not_owner errno=1 round=121
# -> 37 exit=2 not_owner errno=1 round=6635          38 exit=2 not_owner errno=1 round=4234          39 exit=2 not_owner errno=1 round=11659
# -> 40 exit=2 not_owner errno=1 round=11951         41 exit=2 not_owner errno=1 round=967           42 exit=2 not_owner errno=1 round=569
# -> 43 exit=2 not_owner errno=1 round=445           44 exit=2 not_owner errno=1 round=1917          45 exit=2 not_owner errno=1 round=45291
# -> 46 exit=2 not_owner errno=1 round=1512          47 exit=2 not_owner errno=1 round=9066          48 exit=2 not_owner errno=1 round=251
# -> 49 exit=2 not_owner errno=1 round=5102          50 exit=2 not_owner errno=1 round=15329         51 exit=2 not_owner errno=1 round=20800
# -> 52 exit=2 not_owner errno=1 round=574           53 exit=2 not_owner errno=1 round=572           54 exit=2 not_owner errno=1 round=375
# -> 55 exit=2 not_owner errno=1 round=123           56 exit=2 not_owner errno=1 round=25176         57 exit=2 not_owner errno=1 round=7294
# -> 58 exit=2 not_owner errno=1 round=26997         59 exit=2 not_owner errno=1 round=498           60 exit=2 not_owner errno=1 round=3024
# -> 61 exit=2 not_owner errno=1 round=592           62 exit=2 not_owner errno=1 round=5724          63 exit=2 not_owner errno=1 round=4500
# -> 64 exit=2 not_owner errno=1 round=45770         65 exit=2 not_owner errno=1 round=16442         66 exit=2 not_owner errno=1 round=2950
# -> 67 exit=2 not_owner errno=1 round=12584         68 exit=2 not_owner errno=1 round=2374          69 exit=2 not_owner errno=1 round=2588
# -> 70 exit=2 not_owner errno=1 round=589           71 exit=2 not_owner errno=1 round=4157          72 exit=2 not_owner errno=1 round=340
# -> 73 exit=2 not_owner errno=1 round=8040          74 exit=2 not_owner errno=1 round=1153          75 exit=2 not_owner errno=1 round=6057
# -> 76 exit=2 not_owner errno=1 round=17099         77 exit=2 not_owner errno=1 round=1826          78 exit=2 not_owner errno=1 round=2751
# -> 79 exit=2 not_owner errno=1 round=11078         80 exit=2 not_owner errno=1 round=1270          81 exit=2 not_owner errno=1 round=3054
# -> 82 exit=2 not_owner errno=1 round=322           83 exit=2 not_owner errno=1 round=2355          84 exit=2 not_owner errno=1 round=6693
# -> 85 exit=2 not_owner errno=1 round=112           86 exit=2 not_owner errno=1 round=4754          87 exit=2 not_owner errno=1 round=4204
# -> 88 exit=2 not_owner errno=1 round=966           89 exit=2 not_owner errno=1 round=2388          90 exit=2 not_owner errno=1 round=7962
# -> 91 exit=2 not_owner errno=1 round=6106          92 exit=2 not_owner errno=1 round=240           93 exit=2 not_owner errno=1 round=1456
# -> 94 exit=2 not_owner errno=1 round=228           95 exit=2 not_owner errno=1 round=1390          96 exit=2 not_owner errno=1 round=774
# -> 97 exit=2 not_owner errno=1 round=469           98 exit=2 not_owner errno=1 round=425           99 exit=2 not_owner errno=1 round=199
# -> 100 exit=2 not_owner errno=1 round=5722
# -> summary: runs=100 ok=0 lost=0 not_owner=98 overflow=0 hang=2 abort=0 timeout=0
./runs.sh 20 clear_last 1000000 10 0
# -> 1 exit=3 hang rounds=8+21                       2 exit=3 hang rounds=43+37                      3 exit=3 hang rounds=46+69
# -> 4 exit=3 hang rounds=80+159                     5 exit=3 hang rounds=11+7                       6 exit=3 hang rounds=45+50
# -> 7 exit=3 hang rounds=6+0                        8 exit=3 hang rounds=43+36                      9 exit=3 hang rounds=27+260
# -> 10 exit=3 hang rounds=0+4                       11 exit=3 hang rounds=8+16                      12 exit=3 hang rounds=16+15
# -> 13 exit=3 hang rounds=12+44                     14 exit=3 hang rounds=19+22                     15 exit=3 hang rounds=24+0
# -> 16 exit=3 hang rounds=117+71                    17 exit=3 hang rounds=0+1                       18 exit=3 hang rounds=7+0
# -> 19 exit=3 hang rounds=11+27                     20 exit=3 hang rounds=36+114
# -> summary: runs=20 ok=0 lost=0 not_owner=0 overflow=0 hang=20 abort=0 timeout=0
./runs.sh 20 clear_last 1000000 0 10
# -> 1 exit=2 not_owner errno=1 round=1              2 exit=2 not_owner errno=1 round=25             3 exit=2 not_owner errno=1 round=1
# -> 4 exit=2 not_owner errno=1 round=78             5 exit=2 not_owner errno=1 round=23             6 exit=2 not_owner errno=1 round=22
# -> 7 exit=2 not_owner errno=1 round=20             8 exit=2 not_owner errno=1 round=7              9 exit=2 not_owner errno=1 round=44
# -> 10 exit=2 not_owner errno=1 round=36            11 exit=2 not_owner errno=1 round=57            12 exit=2 not_owner errno=1 round=16
# -> 13 exit=2 not_owner errno=1 round=30            14 exit=2 not_owner errno=1 round=28            15 exit=2 not_owner errno=1 round=14
# -> 16 exit=2 not_owner errno=1 round=23            17 exit=2 not_owner errno=1 round=1             18 exit=2 not_owner errno=1 round=15
# -> 19 exit=2 not_owner errno=1 round=1             20 exit=2 not_owner errno=1 round=53
# -> summary: runs=20 ok=0 lost=0 not_owner=20 overflow=0 hang=0 abort=0 timeout=0
./runs.sh 100 never_clear 1000000
# -> 1 exit=134 abort never_clear: pthread_mutex_loc 2 exit=2 not_owner errno=1 round=14             3 exit=2 overflow errno=11 round=3
# -> 4 exit=134 abort never_clear: pthread_mutex_loc 5 exit=2 overflow errno=11 round=28             6 exit=2 not_owner errno=1 round=14
# -> 7 exit=2 not_owner errno=1 round=23             8 exit=2 not_owner errno=1 round=8              9 exit=134 abort never_clear: pthread_mutex_loc
# -> 10 exit=2 not_owner errno=1 round=32            11 exit=2 overflow errno=11 round=37            12 exit=2 overflow errno=11 round=4
# -> 13 exit=2 not_owner errno=1 round=7             14 exit=2 not_owner errno=1 round=5             15 exit=2 not_owner errno=1 round=9
# -> 16 exit=2 not_owner errno=1 round=17            17 exit=2 not_owner errno=1 round=13            18 exit=2 overflow errno=11 round=2
# -> 19 exit=2 not_owner errno=1 round=2             20 exit=2 overflow errno=11 round=8             21 exit=2 not_owner errno=1 round=43
# -> 22 exit=2 overflow errno=11 round=4             23 exit=2 overflow errno=11 round=2             24 exit=2 overflow errno=11 round=15
# -> 25 exit=2 not_owner errno=1 round=2             26 exit=2 overflow errno=11 round=2             27 exit=134 abort never_clear: pthread_mutex_lo
# -> 28 exit=134 abort never_clear: pthread_mutex_lo 29 exit=2 not_owner errno=1 round=2             30 exit=2 overflow errno=11 round=6
# -> 31 exit=2 not_owner errno=1 round=15            32 exit=134 abort never_clear: pthread_mutex_lo 33 exit=2 overflow errno=11 round=111
# -> 34 exit=2 overflow errno=11 round=7             35 exit=2 not_owner errno=1 round=43            36 exit=2 overflow errno=11 round=7
# -> 37 exit=2 not_owner errno=1 round=2             38 exit=134 abort never_clear: pthread_mutex_lo 39 exit=2 overflow errno=11 round=4
# -> 40 exit=2 overflow errno=11 round=17            41 exit=2 overflow errno=11 round=5             42 exit=2 not_owner errno=1 round=6
# -> 43 exit=2 not_owner errno=1 round=21            44 exit=2 not_owner errno=1 round=16            45 exit=2 not_owner errno=1 round=11
# -> 46 exit=134 abort never_clear: pthread_mutex_lo 47 exit=134 abort never_clear: pthread_mutex_lo 48 exit=2 not_owner errno=1 round=18
# -> 49 exit=2 overflow errno=11 round=5             50 exit=134 abort never_clear: pthread_mutex_lo 51 exit=134 abort never_clear: pthread_mutex_lo
# -> 52 exit=2 not_owner errno=1 round=3             53 exit=2 not_owner errno=1 round=17            54 exit=2 not_owner errno=1 round=59
# -> 55 exit=2 not_owner errno=1 round=3             56 exit=2 not_owner errno=1 round=34            57 exit=134 abort never_clear: pthread_mutex_lo
# -> 58 exit=2 overflow errno=11 round=15            59 exit=2 overflow errno=11 round=4             60 exit=2 not_owner errno=1 round=3
# -> 61 exit=2 not_owner errno=1 round=18            62 exit=2 not_owner errno=1 round=14            63 exit=2 not_owner errno=1 round=3
# -> 64 exit=134 abort never_clear: pthread_mutex_lo 65 exit=2 overflow errno=11 round=14            66 exit=2 not_owner errno=1 round=27
# -> 67 exit=2 not_owner errno=1 round=14            68 exit=2 not_owner errno=1 round=5             69 exit=134 abort never_clear: pthread_mutex_lo
# -> 70 exit=134 abort never_clear: pthread_mutex_lo 71 exit=2 not_owner errno=1 round=4             72 exit=2 not_owner errno=1 round=8
# -> 73 exit=2 overflow errno=11 round=6             74 exit=2 overflow errno=11 round=4             75 exit=134 abort never_clear: pthread_mutex_lo
# -> 76 exit=134 abort never_clear: pthread_mutex_lo 77 exit=2 overflow errno=11 round=55            78 exit=134 abort never_clear: pthread_mutex_lo
# -> 79 exit=2 not_owner errno=1 round=23            80 exit=2 overflow errno=11 round=14            81 exit=2 not_owner errno=1 round=4
# -> 82 exit=2 overflow errno=11 round=4             83 exit=2 not_owner errno=1 round=12            84 exit=2 not_owner errno=1 round=24
# -> 85 exit=2 not_owner errno=1 round=12            86 exit=2 overflow errno=11 round=4             87 exit=134 abort never_clear: pthread_mutex_lo
# -> 88 exit=2 not_owner errno=1 round=5             89 exit=2 overflow errno=11 round=4             90 exit=2 not_owner errno=1 round=8
# -> 91 exit=2 not_owner errno=1 round=3             92 exit=2 overflow errno=11 round=2             93 exit=2 not_owner errno=1 round=9
# -> 94 exit=2 not_owner errno=1 round=4             95 exit=2 not_owner errno=1 round=30            96 exit=2 overflow errno=11 round=3
# -> 97 exit=134 abort never_clear: pthread_mutex_lo 98 exit=2 not_owner errno=1 round=8             99 exit=2 overflow errno=11 round=15
# -> 100 exit=2 overflow errno=11 round=26
# -> summary: runs=100 ok=0 lost=0 not_owner=48 overflow=32 hang=0 abort=20 timeout=0
```

</details>

`recursive_lock` cho kết quả đúng ở cả 20 lần chạy: biến đếm là 2 000 000, bằng 2 thread nhân 1 000 000 vòng, và không có lỗi nào. Chạy đúng 20 lần chưa chứng minh nó đúng với mọi lịch chạy. Phần chứng minh là lập luận ở mục 5.2 và 5.3.

### 5.2. Đọc chủ khi chưa giữ mutex

Bước 1 của `lock()` đọc `owner` khi chưa giữ `base`, trong lúc chủ có thể đang ghi nó. Vì vậy `owner` phải là atomic. Memory order thì chỉ cần `relaxed`, vì phép đọc này chỉ trả lời một câu hỏi: chủ có phải là thread đang gọi không. Câu trả lời đúng trong cả hai trường hợp:

- **Thread đang giữ mutex đọc ra id của mình.** Lần ghi cuối vào `owner` là của chính nó, ở bước 3 của `lock()`. Khi nó còn giữ `base`, không thread nào khác được ghi `owner`.
- **Thread không giữ mutex không đọc ra id của mình.** Nếu nó chưa từng lock, không lần ghi nào mang id của nó. Nếu nó từng lock, lần ghi cuối của nó là id rỗng, ở bước 3 của `unlock()`. Mọi lần ghi vào một biến atomic xếp thành một thứ tự duy nhất mà mọi thread cùng thấy, gọi là modification order ([[intro.races], đoạn 4](https://timsong-cpp.github.io/cppwp/n4861/intro.races#4)). Một phép đọc xảy ra sau một lần ghi thì chỉ trả về giá trị của lần ghi đó, hoặc của một lần ghi đứng sau trong thứ tự đó ([[intro.races], đoạn 18](https://timsong-cpp.github.io/cppwp/n4861/intro.races#18), write-read coherence). Các lần ghi đứng sau đều của thread khác, nên không mang id của nó.

Thread không giữ mutex có thể đọc ra id cũ của một thread khác. Điều đó vô hại, vì mọi giá trị khác id của mình đều dẫn tới `base.lock()`. Quy tắc coherence áp dụng cả cho phép đọc `relaxed` ([[intro.races], đoạn 19](https://timsong-cpp.github.io/cppwp/n4861/intro.races#19)). Còn `count` và dữ liệu được bảo vệ thì đi theo `base`: lần unlock của chủ cũ đồng bộ hóa với lần lock của chủ mới, như ở mục 2 của [mutex.md](../../mutex.md).

Lập luận trên giả định các thread đang chạy có id khác nhau. Chuẩn bảo đảm điều đó ([[thread.thread.id], đoạn 1](https://timsong-cpp.github.io/cppwp/n4861/thread.thread.id#1)). Id của một thread đã kết thúc thì có thể được cấp lại, và mục 7.2 xét ca đó.

Lab tiếp theo bỏ `std::atomic` khỏi `owner`, giữ nguyên mọi thứ khác, rồi chạy lại bài kiểm ở mục 5.1 có và không có ThreadSanitizer (TSan). `setarch -R` trong Output tắt ASLR cho TSan, vì lý do ở mục 5 của [mutex.md](../../mutex.md).

<details>
<summary>Output</summary>

```bash
sed 's/owner.load(std::memory_order_relaxed)/owner/; s/owner.store(\(.*\), std::memory_order_relaxed)/owner = \1/; s/std::atomic<std::thread::id> owner{}/std::thread::id owner/' recursive_lock.hpp > plain_owner.hpp
diff recursive_lock.hpp plain_owner.hpp
# -> 15c15
# -> <         if (owner.load(std::memory_order_relaxed) == self) {
# -> ---
# -> >         if (owner == self) {
# -> 25c25
# -> <         if (owner.load(std::memory_order_relaxed) == self) {
# -> ---
# -> >         if (owner == self) {
# -> 41c41
# -> <         owner.store(std::thread::id(), std::memory_order_relaxed);
# -> ---
# -> >         owner = std::thread::id();
# -> 62c62
# -> <         owner.store(self, std::memory_order_relaxed);
# -> ---
# -> >         owner = self;
# -> 74c74
# -> <         if (owner.load(std::memory_order_relaxed) != std::this_thread::get_id()) {
# -> ---
# -> >         if (owner != std::this_thread::get_id()) {
# -> 80c80
# -> <     std::atomic<std::thread::id> owner{};
# -> ---
# -> >     std::thread::id owner;
g++ -std=c++17 -O2 -g -Wall -Wextra -pthread -DLOCK_HEADER='"plain_owner.hpp"' ./stress.cpp -o plain_owner
for h in recursive_lock plain_owner; do g++ -std=c++17 -O1 -g -fsanitize=thread -Wall -Wextra -pthread -DLOCK_HEADER="\"$h.hpp\"" ./stress.cpp -o tsan_$h; done
setarch -R ./tsan_plain_owner 100000 2>&1 | grep -E 'WARNING|(Read|Write|write|read) of size|recursive_lock::|worker\(int, int, long, int, int\) stress|Location|SUMMARY|reported|^ok'
# -> WARNING: ThreadSanitizer: data race (pid=437922)
# ->   Read of size 8 at 0x55555555a188 by thread T2:
# ->     #0 recursive_lock::lock() plain_owner.hpp:15 (tsan_plain_owner+0x2a2f)
# ->     #1 worker(int, int, long, int, int) stress.cpp:46 (tsan_plain_owner+0x2a2f)
# ->   Previous write of size 8 at 0x55555555a188 by thread T1 (mutexes: write M10):
# ->     #0 recursive_lock::take(std::thread::id) plain_owner.hpp:62 (tsan_plain_owner+0x2a51)
# ->     #1 recursive_lock::lock() plain_owner.hpp:20 (tsan_plain_owner+0x2a51)
# ->     #2 worker(int, int, long, int, int) stress.cpp:46 (tsan_plain_owner+0x2a51)
# ->   Location is global 'm' of size 56 at 0x55555555a160 (tsan_plain_owner+0x000000006188)
# ->     #3 recursive_lock::lock() plain_owner.hpp:19 (tsan_plain_owner+0x2a41)
# ->     #4 worker(int, int, long, int, int) stress.cpp:46 (tsan_plain_owner+0x2a41)
# -> SUMMARY: ThreadSanitizer: data race plain_owner.hpp:15 in recursive_lock::lock()
# -> ThreadSanitizer: reported 1 warnings
# -> ok counter=200000 expected=200000
for i in {1..20}; do setarch -R ./tsan_plain_owner 100000 2>&1 | grep -E 'reported|^ok'; done | sort | uniq -c
# ->      20 ok counter=200000 expected=200000
# ->      20 ThreadSanitizer: reported 1 warnings
for i in {1..20}; do setarch -R ./tsan_recursive_lock 100000 2>&1; done | sort | uniq -c
# ->      20 ok counter=200000 expected=200000
./runs.sh 20 plain_owner 1000000
# -> 1 exit=0 ok counter=2000000 expected=2000000    2 exit=0 ok counter=2000000 expected=2000000    3 exit=0 ok counter=2000000 expected=2000000
# -> 4 exit=0 ok counter=2000000 expected=2000000    5 exit=0 ok counter=2000000 expected=2000000    6 exit=0 ok counter=2000000 expected=2000000
# -> 7 exit=0 ok counter=2000000 expected=2000000    8 exit=0 ok counter=2000000 expected=2000000    9 exit=0 ok counter=2000000 expected=2000000
# -> 10 exit=0 ok counter=2000000 expected=2000000   11 exit=0 ok counter=2000000 expected=2000000   12 exit=0 ok counter=2000000 expected=2000000
# -> 13 exit=0 ok counter=2000000 expected=2000000   14 exit=0 ok counter=2000000 expected=2000000   15 exit=0 ok counter=2000000 expected=2000000
# -> 16 exit=0 ok counter=2000000 expected=2000000   17 exit=0 ok counter=2000000 expected=2000000   18 exit=0 ok counter=2000000 expected=2000000
# -> 19 exit=0 ok counter=2000000 expected=2000000   20 exit=0 ok counter=2000000 expected=2000000
# -> summary: runs=20 ok=20 lost=0 not_owner=0 overflow=0 hang=0 abort=0 timeout=0
gdb -batch -ex 'print &((recursive_lock *)0)->owner' recursive_lock
# -> $1 = (std::atomic<std::thread::id> *) 0x28
for h in recursive_lock plain_owner; do echo "$h:"; objdump -dC --no-show-raw-insn --no-addresses $h | grep '<m+0x28>'; done
# -> recursive_lock:
# -> 	movq   $0x0,0x29ca(%rip)        # <m+0x28>
# -> 	mov    0x27e9(%rip),%rax        # <m+0x28>
# -> 	mov    %rbx,0x27c9(%rip)        # <m+0x28>
# -> 	mov    0x27a7(%rip),%rax        # <m+0x28>
# -> 	mov    %rbx,0x2787(%rip)        # <m+0x28>
# -> 	mov    0x2757(%rip),%rdx        # <m+0x28>
# -> 	movq   $0x0,0x2732(%rip)        # <m+0x28>
# -> 	mov    0x2721(%rip),%rax        # <m+0x28>
# -> 	movq   $0x0,0x2704(%rip)        # <m+0x28>
# -> plain_owner:
# -> 	movq   $0x0,0x29ca(%rip)        # <m+0x28>
# -> 	cmp    0x27e9(%rip),%rbx        # <m+0x28>
# -> 	mov    %rbx,0x27c7(%rip)        # <m+0x28>
# -> 	cmp    0x279f(%rip),%rbx        # <m+0x28>
# -> 	mov    %rbx,0x2782(%rip)        # <m+0x28>
# -> 	cmp    0x2757(%rip),%rbx        # <m+0x28>
# -> 	movq   $0x0,0x2735(%rip)        # <m+0x28>
# -> 	cmp    0x2726(%rip),%rbx        # <m+0x28>
# -> 	movq   $0x0,0x2704(%rip)        # <m+0x28>
```

</details>

- **TSan báo data race ở cả 20 lần chạy.** Một thread đọc `owner` ở dòng 15 của class, trong `lock()`, khi chưa giữ mutex nào. Thread kia ghi nó ở dòng 62, trong `take()`, khi đang giữ `base` (`mutexes: write M10`). TSan chỉ báo một lần cho mỗi địa chỉ ([`tsan_flags.inc`, dòng 26-28](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/tsan/tsan_flags.inc#L26-L28)), nên `reported 1 warnings` không phải số lần race. Với `owner` atomic, TSan không báo gì ở 20 lần chạy.
- **Không có TSan, bản này vẫn đếm đúng ở cả 20 lần.** `objdump` cho thấy ở `-O2`, cả hai bản đều đọc và ghi `owner` bằng một lệnh 8 byte, chín lệnh mỗi bản. Khác biệt chỉ là bản atomic đọc bằng `mov`, bản thường đọc ngay trong `cmp`.
- **Đếm đúng không làm bản này đúng.** Data race là undefined behavior ([[intro.races], đoạn 21](https://timsong-cpp.github.io/cppwp/n4861/intro.races#21)). Kết quả trên chỉ đúng cho file chương trình đã đo. Lab chưa tạo được ca nào mà compiler làm hỏng bản này.

glibc cũng có một trường chủ, `__owner`. Nó đọc trường này bằng một lệnh đọc thường, và mục 6.2 nói vì sao nó làm được như vậy.

### 5.3. Thứ tự xóa chủ

`unlock()` phải xóa `owner` trước khi unlock `base`. Đổi chỗ hai dòng đó, hay bỏ dòng xóa, đều làm hỏng mutex. Trong Output ở mục 5.1, cả hai bản cố ý làm sai đều hỏng ở cả 100 lần chạy. Có bốn kiểu hỏng:

- `not_owner`: `unlock()` báo `EPERM` với một thread đang ở trong critical section.
- `hang`: 2 giây liền không vòng nào xong.
- `overflow`: `lock()` báo `EAGAIN`.
- `abort`: một assertion của glibc thất bại.

Bảng dưới đây đếm số lần chạy hỏng theo từng kiểu:

<div align="center">

| Bản cố ý làm sai | `not_owner` | `hang` | `overflow` | `abort` |
|:---|---:|---:|---:|---:|
| `clear_last`: xóa sau `base.unlock()` | 98 | 2 | 0 | 0 |
| `never_clear`: không xóa | 48 | 0 | 32 | 20 |

</div>

Các con số phụ thuộc CPU và độ dài critical section, nên không phải xác suất cố định.

**Xóa sau khi unlock.** Hình dưới đây vẽ một lịch chạy làm `clear_last` treo. Lệnh xóa của A tới muộn, khi B đã là chủ mới, nên nó xóa mất id của B:

<p align="center">
  <img src="images/clear_order.svg" alt="Bốn bước làm clear_last treo: A unlock base, B lấy base và ghi owner, A xóa owner muộn, B lock cấp 2 thấy owner rỗng nên chờ base mà chính nó đang giữ">
</p>

Các script gdb dưới đây ép từng lịch chạy bằng cách cho mỗi lúc chỉ một thread chạy, và in ba biến sau mỗi bước. Khối đầu là phần chung. Khối thứ hai dựng lại ca treo ở hình trên. Hai khối sau dựng lại hai kiểu hỏng của `never_clear`:

<details>
<summary>Code (replay.gdb)</summary>

```bash
# Definitions shared by the three replays. Only the selected thread runs.
set pagination off
set debuginfod enabled off
set print thread-events off
set print inferior-events off
set print address off
set print frame-arguments none
define state
  printf "state: base.__lock=%d base.__owner=%d owner=0x%lx count=%u\n", m.base._M_mutex.__data.__lock, m.base._M_mutex.__data.__owner, m.owner._M_i._M_thread, m.count
end
tbreak stress.cpp:46
run
set scheduler-locking on
set $a = $_thread
set $b = 5 - $a
thread $b
thread $a
python
for name in "a", "b":
    num = int(gdb.convenience_variable(name))
    t = [x for x in gdb.selected_inferior().threads() if x.num == num][0]
    print("%s: LWP %d, id 0x%x" % (name.upper(), t.ptid[1], int.from_bytes(t.handle(), "little")))
end
```

</details>

<details>
<summary>Code (replay_clear_last.gdb)</summary>

```bash
# Forces the interleaving behind the hang of clear_last.hpp.
source replay.gdb
echo step 1: A has released base, owner still holds the id of A\n
tbreak clear_last.hpp:42
continue
state
echo step 2: B takes the first level\n
thread $b
tbreak stress.cpp:48
continue
state
echo step 3: A clears owner\n
thread $a
tbreak stress.cpp:53
continue
state
echo step 4: B calls lock() for the second level, all threads run again\n
break hang
thread $b
set scheduler-locking off
continue
thread $b
backtrace
state
kill
```

</details>

<details>
<summary>Code (replay_never_clear.gdb)</summary>

```bash
# Forces an interleaving that ends in the glibc assertion with never_clear.hpp.
source replay.gdb
echo step 1: A finishes round 1, owner still holds the id of A\n
tbreak stress.cpp:53
continue
state
echo step 2: A locks twice in round 2 without taking base\n
tbreak stress.cpp:49
continue
state
echo step 3: A unlocks base, stopped after __owner = 0 and before __lock = 0\n
tbreak pthread_mutex_unlock.c:43
continue
state
echo step 4: B takes base, which is free\n
thread $b
tbreak stress.cpp:48
continue
state
echo step 5: A finishes the unlock of base\n
thread $a
tbreak stress.cpp:53
continue
state
echo step 6: A calls lock() in round 3, sees the id of B and calls base.lock()\n
continue
backtrace
state
kill
```

</details>

<details>
<summary>Code (replay_overflow.gdb)</summary>

```bash
# Forces an interleaving that ends in EAGAIN with never_clear.hpp.
source replay.gdb
echo step 1: A finishes round 1, owner still holds the id of A\n
tbreak stress.cpp:53
continue
state
echo step 2: A is in the last unlock() of round 2, after check_owner(), before --count\n
tbreak stress.cpp:52
continue
tbreak never_clear.hpp:38
continue
state
echo step 3: B runs a whole round\n
thread $b
tbreak stress.cpp:53
continue
state
echo step 4: A executes --count\n
thread $a
tbreak stress.cpp:53
continue
state
echo step 5: B calls lock() in its next round\n
thread $b
catch throw
continue
backtrace
state
kill
```

</details>

<details>
<summary>Output</summary>

```bash
for h in clear_last never_clear; do g++ -std=c++17 -O0 -g -Wall -Wextra -pthread -DLOCK_HEADER="\"$h.hpp\"" ./stress.cpp -o replay_$h; done
keep='^(A|B|step|state):?|Assertion|^#([0-9]|1[01]) +(__cxa|_|recursive_lock::(add|lock)|worker.*:4[68]$)'
gdb -batch -x replay_clear_last.gdb ./replay_clear_last 2>&1 | grep -E "$keep"
# -> #0  worker (id=..., cpu=..., rounds=..., one=..., two=...) at ./stress.cpp:46
# -> #0  worker (id=..., cpu=..., rounds=..., one=..., two=...) at ./stress.cpp:46
# -> A: LWP 842692, id 0x7ffff7000640
# -> B: LWP 842691, id 0x7ffff7a00640
# -> step 1: A has released base, owner still holds the id of A
# -> state: base.__lock=0 base.__owner=0 owner=0x7ffff7000640 count=0
# -> step 2: B takes the first level
# -> #0  worker (id=..., cpu=..., rounds=..., one=..., two=...) at ./stress.cpp:46
# -> state: base.__lock=1 base.__owner=842691 owner=0x7ffff7a00640 count=1
# -> step 3: A clears owner
# -> state: base.__lock=1 base.__owner=842691 owner=0x0 count=1
# -> step 4: B calls lock() for the second level, all threads run again
# -> Breakpoint 5: file ./stress.cpp, line 64.
# -> #0  worker (id=..., cpu=..., rounds=..., one=..., two=...) at ./stress.cpp:48
# -> #1  __GI___lll_lock_wait (futex=..., private=...) at ./nptl/lowlevellock.c:49
# -> #3  ___pthread_mutex_lock (mutex=...) at ./nptl/pthread_mutex_lock.c:93
# -> #4  __gthread_mutex_lock (__mutex=...) at /usr/include/x86_64-linux-gnu/c++/11/bits/gthr-default.h:749
# -> #6  recursive_lock::lock (this=...) at ./clear_last.hpp:19
# -> #7  worker (id=..., cpu=..., rounds=..., one=..., two=...) at ./stress.cpp:48
# -> state: base.__lock=2 base.__owner=842691 owner=0x0 count=1
gdb -batch -x replay_never_clear.gdb ./replay_never_clear 2>&1 | grep -E "$keep"
# -> #0  worker (id=..., cpu=..., rounds=..., one=..., two=...) at ./stress.cpp:46
# -> #0  worker (id=..., cpu=..., rounds=..., one=..., two=...) at ./stress.cpp:46
# -> A: LWP 842781, id 0x7ffff7000640
# -> B: LWP 842780, id 0x7ffff7a00640
# -> step 1: A finishes round 1, owner still holds the id of A
# -> state: base.__lock=0 base.__owner=0 owner=0x7ffff7000640 count=0
# -> step 2: A locks twice in round 2 without taking base
# -> state: base.__lock=0 base.__owner=0 owner=0x7ffff7000640 count=2
# -> step 3: A unlocks base, stopped after __owner = 0 and before __lock = 0
# -> state: base.__lock=0 base.__owner=0 owner=0x7ffff7000640 count=0
# -> step 4: B takes base, which is free
# -> #0  worker (id=..., cpu=..., rounds=..., one=..., two=...) at ./stress.cpp:46
# -> state: base.__lock=1 base.__owner=842780 owner=0x7ffff7a00640 count=1
# -> step 5: A finishes the unlock of base
# -> state: base.__lock=0 base.__owner=842780 owner=0x7ffff7a00640 count=1
# -> step 6: A calls lock() in round 3, sees the id of B and calls base.lock()
# -> replay_never_clear: pthread_mutex_lock.c:94: ___pthread_mutex_lock: Assertion `mutex->__data.__owner == 0' failed.
# -> #0  __pthread_kill_implementation (no_tid=..., signo=..., threadid=...) at ./nptl/pthread_kill.c:44
# -> #1  __pthread_kill_internal (signo=..., threadid=...) at ./nptl/pthread_kill.c:78
# -> #2  __GI___pthread_kill (threadid=..., signo=...) at ./nptl/pthread_kill.c:89
# -> #3  __GI_raise (sig=...) at ../sysdeps/posix/raise.c:26
# -> #4  __GI_abort () at ./stdlib/abort.c:79
# -> #5  __assert_fail_base (fmt=..., assertion=..., file=..., line=..., function=...) at ./assert/assert.c:94
# -> #6  __GI___assert_fail (assertion=..., file=..., line=..., function=...) at ./assert/assert.c:103
# -> #7  ___pthread_mutex_lock (mutex=...) at ./nptl/pthread_mutex_lock.c:94
# -> #8  __gthread_mutex_lock (__mutex=...) at /usr/include/x86_64-linux-gnu/c++/11/bits/gthr-default.h:749
# -> #10 recursive_lock::lock (this=...) at ./never_clear.hpp:19
# -> #11 worker (id=..., cpu=..., rounds=..., one=..., two=...) at ./stress.cpp:46
# -> state: base.__lock=1 base.__owner=842780 owner=0x7ffff7a00640 count=1
gdb -batch -x replay_overflow.gdb ./replay_never_clear 2>&1 | grep -E "$keep"
# -> #0  worker (id=..., cpu=..., rounds=..., one=..., two=...) at ./stress.cpp:46
# -> #0  worker (id=..., cpu=..., rounds=..., one=..., two=...) at ./stress.cpp:46
# -> A: LWP 842828, id 0x7ffff7a00640
# -> B: LWP 842829, id 0x7ffff7000640
# -> step 1: A finishes round 1, owner still holds the id of A
# -> state: base.__lock=0 base.__owner=0 owner=0x7ffff7a00640 count=0
# -> step 2: A is in the last unlock() of round 2, after check_owner(), before --count
# -> state: base.__lock=0 base.__owner=0 owner=0x7ffff7a00640 count=1
# -> step 3: B runs a whole round
# -> #0  worker (id=..., cpu=..., rounds=..., one=..., two=...) at ./stress.cpp:46
# -> state: base.__lock=0 base.__owner=0 owner=0x7ffff7000640 count=0
# -> step 4: A executes --count
# -> state: base.__lock=0 base.__owner=0 owner=0x7ffff7000640 count=4294967295
# -> step 5: B calls lock() in its next round
# -> #0  __cxa_throw () from /lib/x86_64-linux-gnu/libstdc++.so.6
# -> #1  recursive_lock::add_level (this=...) at ./never_clear.hpp:67
# -> #2  recursive_lock::lock (this=...) at ./never_clear.hpp:16
# -> #3  worker (id=..., cpu=..., rounds=..., one=..., two=...) at ./stress.cpp:46
# -> state: base.__lock=0 base.__owner=0 owner=0x7ffff7000640 count=4294967295
```

</details>

Ở bước 4, futex word của `base` là 2 và `base.__owner` là 842691, đúng bằng LWP của B ở đầu Output (gdb gọi TID là LWP). B đang ngủ chờ mutex mà nó giữ. Lệnh xóa muộn tới lúc khác thì cùng lỗi đó cho triệu chứng khác:

<div align="center">

| Lệnh xóa muộn tới khi B | Bước kế tiếp của B | Triệu chứng |
|:---|:---|:---|
| Giữ cấp 1, chưa lock cấp 2 | `lock()` thấy `owner` rỗng, gọi `base.lock()` | `hang` |
| Giữ cấp 2, chưa unlock xong | `unlock()` thấy `owner` rỗng | `not_owner` |

</div>

Hai lượt chạy cuối của `clear_last` trong mục 5.1 xác nhận bảng này. Kéo dài đoạn giữ cấp 1 thì cả 20 lần là `hang`. Kéo dài đoạn giữ cấp 2 thì cả 20 lần là `not_owner`. Lỗi này cũng có thể lộ rất muộn: có lần chạy tới vòng 45770 mới hỏng.

`recursive_lock` không gặp lịch chạy này. Nó xóa `owner` khi còn giữ `base`, lúc chưa thread nào khác được ghi `owner`.

**Không xóa.** Thread đã unlock xong vẫn đọc ra id của mình trong `owner`. Lần lock sau, nó đi thẳng vào nhánh thêm cấp mà không lấy `base`. Chương trình dưới đây cho thấy hậu quả mà không cần hai thread đua nhau: thread chính lock, unlock rồi lock lại, sau đó thread thứ hai mới gọi `try_lock()`.

<details>
<summary>Code</summary>

```cpp
// One thread locks, unlocks and locks again. Then a second thread calls
// try_lock(). With a correct lock the second thread must get false.
// Build and run:
//   g++ -std=c++17 -O2 -g -Wall -Wextra -pthread -DLOCK_HEADER='"never_clear.hpp"' ./both.cpp -o both && ./both
#include LOCK_HEADER

#include <cstdio>

recursive_lock m;

int main() {
    m.lock();
    m.unlock();
    m.lock();
    std::thread other([] {
        bool got = m.try_lock();
        printf("main thread holds the lock, second thread try_lock() = %s\n", got ? "true" : "false");
        if (got) {
            m.unlock();
        }
    });
    other.join();
}
```

</details>

<details>
<summary>Output</summary>

```bash
for h in recursive_lock never_clear; do g++ -std=c++17 -O2 -g -Wall -Wextra -pthread -DLOCK_HEADER="\"$h.hpp\"" ./both.cpp -o both && echo "$h:" && ./both; done
# -> recursive_lock:
# -> main thread holds the lock, second thread try_lock() = false
# -> never_clear:
# -> main thread holds the lock, second thread try_lock() = true
```

</details>

Với `never_clear`, `try_lock()` trả `true` khi thread chính đang giữ mutex. Hai thread cùng ở trong critical section, tức mutex không còn loại trừ lẫn nhau. Hai kiểu hỏng khác của bản này cũng từ đó mà ra, và nằm trong Output của gdb ở trên:

- **`overflow`.** A và B cùng sửa `count`. A đã qua phép so chủ trong `unlock()` nhưng chưa trừ. B chạy trọn một vòng, để `count` về 0 và `owner` là B. A trừ tiếp, nên `count` quay vòng thành 4294967295. Lần lock sau của B tưởng bộ đếm đã đầy và báo `EAGAIN`, dù không ai giữ quá hai cấp.
- **`abort`.** A gọi `base.unlock()` khi không giữ `base`. Mutex thường không kiểm chủ (mục 4.1), nên glibc vẫn chạy lời gọi đó. glibc ghi `__owner = 0` rồi mới ghi `__lock = 0`. B lấy `base` đúng vào giữa hai lần ghi đó và ghi TID của mình vào `__owner`. Sau đó A ghi `__lock = 0`. Trạng thái để lại là `__lock` bằng 0 mà `__owner` là B. Ở lần lock sau, glibc lấy được futex word rồi kiểm `__owner`, và assertion thất bại ([`pthread_mutex_lock.c`, dòng 93-94](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L93-L94)).

Quy tắc cho bản cài: chỉ ghi `owner` khi đang giữ `base`, và xóa nó trước khi unlock `base`. Hai bản cài thật dưới đây cũng theo thứ tự đó. glibc ghi `__owner = 0` trước, rồi mới unlock futex word ([`pthread_mutex_unlock.c`, dòng 62-68](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L62-L68)). `RLock` của CPython 3.14 cũng là một mutex, id của thread và một bộ đếm ([`pycore_lock.h`, dòng 148-153](https://github.com/python/cpython/blob/v3.14.8/Include/internal/pycore_lock.h#L148-L153)). Nó đọc chủ bằng `relaxed` ([`lock.c`, dòng 368-372](https://github.com/python/cpython/blob/v3.14.8/Python/lock.c#L368-L372)), và đặt chủ về 0 trước khi unlock ([dòng 430-431](https://github.com/python/cpython/blob/v3.14.8/Python/lock.c#L430-L431)).

## 6. Cài đặt trên Linux

Bản cài của glibc 2.35 theo đúng thuật toán ở mục 5, với hai khác biệt. Một là nó nhận chủ bằng TID, id của thread trong kernel, chứ không bằng `std::thread::id`. Mục 7 cho thấy lựa chọn đó đổi hành vi thế nào. Hai là trường chủ của nó, `__owner`, là một `int` thường, không phải biến atomic (mục 6.2).

### 6.1. Các trường của pthread_mutex_t

Trên x86-64, `pthread_mutex_t` dài 40 byte ([`struct_mutex.h`, dòng 22-36](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86/nptl/bits/struct_mutex.h#L22-L36)). Mutex đệ quy dùng năm trường đầu:

<div align="center">

| Offset | Dài (byte) | Trường | Giữ gì |
|---:|---:|:---|:---|
| 0 | 4 | `__lock` | Futex word: 0, 1 hay 2, như mục 3.1 của [mutex.md](../../mutex.md) |
| 4 | 4 | `__count` | Bộ đếm |
| 8 | 4 | `__owner` | TID của chủ, 0 khi tự do |
| 12 | 4 | `__nusers` | Số thread đang dùng mutex, để `pthread_mutex_destroy()` kiểm ([dòng 29-34](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_destroy.c#L29-L34)) |
| 16 | 4 | `__kind` | Loại mutex, 1 là đệ quy |
| 20 | 2 | `__spins` | Của mutex thích nghi (adaptive) |
| 22 | 2 | `__elision` | Của lock elision |
| 24 | 16 | `__list` | Của danh sách robust |

</div>

Ba trường cuối thuộc các tính năng khác: thích nghi (quay vòng một lúc trước khi ngủ), lock elision (thử chạy critical section bằng transaction phần cứng) và robust (báo cho thread kế tiếp khi chủ đã kết thúc). Mục 13 nói tính năng nào ghép được với mutex đệ quy.

Chương trình dưới đây in offset của các trường, rồi in cả 40 byte của một `std::recursive_mutex` ở bốn trạng thái: tự do, giữ một cấp, giữ ba cấp, và giữ ba cấp khi một thread khác đang ngủ chờ.

<details>
<summary>Code</summary>

```cpp
// Prints the layout of pthread_mutex_t, then the 40 bytes of one
// std::recursive_mutex in four states. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread bytes.cpp -o bytes && ./bytes

#include <pthread.h>
#include <unistd.h>

#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

#define FIELD(f)                                                          \
    std::printf("%-10s offset %2zu, %2zu bytes\n", #f,                    \
                offsetof(pthread_mutex_t, __data.f),                      \
                sizeof(static_cast<pthread_mutex_t*>(nullptr)->__data.f))

std::recursive_mutex m;

// State letter of a thread: S means sleeping, R means running.
char thread_state(int tid) {
    char name[64], line[256] = "";
    std::snprintf(name, sizeof name, "/proc/self/task/%d/stat", tid);
    if (FILE* f = std::fopen(name, "r")) {
        if (!std::fgets(line, sizeof line, f)) line[0] = 0;
        std::fclose(f);
    }
    const char* end = std::strrchr(line, ')');
    return end ? end[2] : '?';
}

void dump(const char* state) {
    unsigned char b[sizeof m];
    std::memcpy(b, static_cast<void*>(&m), sizeof b);
    std::printf("%s:\n", state);
    for (std::size_t i = 0; i < sizeof b; ++i) {
        if (i % 16 == 0) std::printf("  %2zu:", i);
        std::printf("%s%02x", i % 4 == 0 ? "  " : " ", b[i]);
        if (i % 16 == 15 || i + 1 == sizeof b) std::printf("\n");
    }
}

int main() {
    std::printf("sizeof(std::recursive_mutex) = %zu, sizeof(pthread_mutex_t) = %zu\n",
                sizeof m, sizeof(pthread_mutex_t));
    FIELD(__lock);
    FIELD(__count);
    FIELD(__owner);
    FIELD(__nusers);
    FIELD(__kind);
    FIELD(__spins);
    FIELD(__elision);
    FIELD(__list);
    std::printf("owner's TID = %d = 0x%08x\n", gettid(), gettid());

    dump("free");
    m.lock();
    dump("held once");
    m.lock();
    m.lock();
    dump("held three times");

    std::atomic<int> tid{0};
    std::thread waiter([&] {
        tid = gettid();
        m.lock();
        m.unlock();
    });
    while (tid == 0 || thread_state(tid) != 'S') usleep(1000);
    dump("held three times, another thread sleeps in lock()");

    for (int i = 0; i < 3; ++i) m.unlock();
    waiter.join();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread bytes.cpp -o bytes && ./bytes
# -> sizeof(std::recursive_mutex) = 40, sizeof(pthread_mutex_t) = 40
# -> __lock     offset  0,  4 bytes
# -> __count    offset  4,  4 bytes
# -> __owner    offset  8,  4 bytes
# -> __nusers   offset 12,  4 bytes
# -> __kind     offset 16,  4 bytes
# -> __spins    offset 20,  2 bytes
# -> __elision  offset 22,  2 bytes
# -> __list     offset 24, 16 bytes
# -> owner's TID = 373686 = 0x0005b3b6
# -> free:
# ->    0:  00 00 00 00  00 00 00 00  00 00 00 00  00 00 00 00
# ->   16:  01 00 00 00  00 00 00 00  00 00 00 00  00 00 00 00
# ->   32:  00 00 00 00  00 00 00 00
# -> held once:
# ->    0:  01 00 00 00  01 00 00 00  b6 b3 05 00  01 00 00 00
# ->   16:  01 00 00 00  00 00 00 00  00 00 00 00  00 00 00 00
# ->   32:  00 00 00 00  00 00 00 00
# -> held three times:
# ->    0:  01 00 00 00  03 00 00 00  b6 b3 05 00  01 00 00 00
# ->   16:  01 00 00 00  00 00 00 00  00 00 00 00  00 00 00 00
# ->   32:  00 00 00 00  00 00 00 00
# -> held three times, another thread sleeps in lock():
# ->    0:  02 00 00 00  03 00 00 00  b6 b3 05 00  01 00 00 00
# ->   16:  01 00 00 00  00 00 00 00  00 00 00 00  00 00 00 00
# ->   32:  00 00 00 00  00 00 00 00
```

</details>

Ở mỗi trạng thái, dòng `0:` lần lượt là `__lock`, `__count`, `__owner` và `__nusers`, mỗi trường bốn byte. Dòng `16:` bắt đầu bằng `__kind`.

- **Tự do thì chỉ `__kind` khác 0.** glibc nhận ra mutex đệ quy bằng đúng trường này.
- **Giữ một cấp thì bốn trường đầu đổi.** `__owner` là `b6 b3 05 00`. Đọc theo little-endian là `0x0005b3b6`, tức 373686, đúng TID mà chương trình in ra.
- **Từ một lên ba cấp, chỉ `__count` đổi.** `__lock` và `__nusers` vẫn là 1.
- **Khi có thread ngủ chờ, chỉ `__lock` đổi, từ 1 thành 2.** Chính thread chờ ghi số 2 trước khi ngủ ([`lowlevellock.c`, dòng 45-49](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/lowlevellock.c#L45-L49)).

12 byte đầu vì vậy cho biết mutex có bị giữ không, giữ mấy cấp, và ai giữ. Mục 12 dùng cách đọc này để tìm nguyên nhân của một chương trình bị treo.

### 6.2. Lock, trylock và unlock trong glibc 2.35

Hình dưới đây vẽ các nhánh của `pthread_mutex_lock` ([dòng 108-132](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L108-L132) và [dòng 167-177](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L167-L177)) và của `pthread_mutex_unlock` ([dòng 57-73](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L57-L73) và [dòng 80-91](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L80-L91)) khi mutex là loại đệ quy:

<p align="center">
  <img src="images/glibc_paths.svg" alt="Lock: thread là chủ thì tăng __count, không thì lấy futex word rồi ghi chủ. Unlock: không phải chủ thì trả EPERM, còn cấp thì chỉ giảm __count, hết cấp thì xóa chủ và unlock futex word">
</p>

Giữa lúc lấy futex word và lúc ghi `__owner`, mutex đã bị giữ mà `__owner` vẫn là 0. Giữa lúc xóa `__owner` và lúc unlock futex word cũng vậy. Mục 7.4 xét signal đến đúng lúc đó.

`pthread_mutex_trylock` có cùng phép so đầu tiên. Thread là chủ thì thêm một cấp và nhận `0`. Không phải chủ thì thử CAS đúng một lần, thất bại thì trả `EBUSY` ([`pthread_mutex_trylock.c`, dòng 36-59](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c#L36-L59) và [dòng 449](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c#L449)).

Nhánh "đã là chủ" không đụng tới futex word. Chương trình dưới đây kiểm điều đó ở mức lệnh máy. Nó dùng `ptrace` chạy từng lệnh của mỗi thao tác trong libc, rồi đếm số lệnh và số lệnh atomic (cột `locked`): lệnh có tiền tố `lock`, hoặc `xchg` với bộ nhớ. Script đi kèm in từng lệnh cùng dòng source.

<details>
<summary>Code (steps.cpp)</summary>

```cpp
// Single-steps a child process with ptrace and records every instruction it
// executes inside libc during one mutex operation. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread steps.cpp -o steps
//   ./steps      table of all operations
//   ./steps N    libc offsets of the instructions of operation N, in order

#include <dlfcn.h>
#include <pthread.h>
#include <sys/ptrace.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#define MARK() __asm__ volatile("int3" ::: "memory")
#define TRACED(op) MARK(); op; MARK()

const char* const names[] = {
    "normal lock",
    "normal unlock",
    "recursive lock, level 1",
    "recursive lock, level 2",
    "recursive unlock, 2 to 1",
    "recursive unlock, 1 to 0",
    "recursive trylock, level 2",
};

pthread_mutex_t n = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t r = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;

void* sleeper(void*) {
    for (;;) pause();
}

void child() {
    ptrace(PTRACE_TRACEME, 0, nullptr, nullptr);
    pthread_t t;
    pthread_create(&t, nullptr, sleeper, nullptr);  // no single-thread shortcut
    pthread_mutex_lock(&r);  // first calls: lazy binding is done here
    pthread_mutex_trylock(&r);
    pthread_mutex_unlock(&r);
    pthread_mutex_unlock(&r);

    TRACED(pthread_mutex_lock(&n));
    TRACED(pthread_mutex_unlock(&n));
    TRACED(pthread_mutex_lock(&r));
    TRACED(pthread_mutex_lock(&r));
    TRACED(pthread_mutex_unlock(&r));
    TRACED(pthread_mutex_unlock(&r));
    pthread_mutex_lock(&r);
    TRACED(pthread_mutex_trylock(&r));
    _exit(0);
}

// True for a lock prefix, or for xchg with a memory operand (always locked).
bool is_locked(const unsigned char* p) {
    for (;; ++p) {
        if (*p == 0xf0) return true;
        bool prefix = *p == 0x64 || *p == 0x66 || *p == 0xf2 || *p == 0xf3 || (*p & 0xf0) == 0x40;
        if (!prefix) break;
    }
    return (*p == 0x86 || *p == 0x87) && (p[1] >> 6) != 3;
}

int main(int argc, char** argv) {
    pid_t pid = fork();
    if (pid == 0) child();

    // The child is a fork, so libc sits at the same address in both processes.
    Dl_info libc, info;
    dladdr(dlsym(RTLD_DEFAULT, "pthread_mutex_lock"), &libc);

    int want = argc > 1 ? std::atoi(argv[1]) : 0;
    if (!want)
        std::printf("%-29s %12s %7s  %s\n", "operation", "instructions", "locked",
                    "offsets of the locked ones");
    int id = 0, st;
    for (const char* name : names) {
        waitpid(pid, &st, 0);  // stopped just after the first int3
        std::vector<unsigned long> path;
        for (;;) {
            user_regs_struct regs;
            ptrace(PTRACE_GETREGS, pid, nullptr, &regs);
            auto* ip = reinterpret_cast<unsigned char*>(regs.rip);
            if (*ip == 0xcc) break;  // the second int3 is next
            if (dladdr(ip, &info) && info.dli_fbase == libc.dli_fbase) path.push_back(regs.rip);
            ptrace(PTRACE_SINGLESTEP, pid, nullptr, nullptr);
            waitpid(pid, &st, 0);
        }
        ptrace(PTRACE_CONT, pid, nullptr, nullptr);
        waitpid(pid, &st, 0);  // stopped just after the second int3
        ptrace(PTRACE_CONT, pid, nullptr, nullptr);

        int locked = 0;
        std::string where;
        char hex[32];
        for (unsigned long ip : path) {
            std::snprintf(hex, sizeof hex, "%lx",
                          ip - reinterpret_cast<unsigned long>(libc.dli_fbase));
            if (is_locked(reinterpret_cast<unsigned char*>(ip))) {
                ++locked;
                where += std::string("  ") + hex;
            }
            if (want == id + 1) std::puts(hex);
        }
        ++id;
        if (!want)
            std::printf("%d %-27s %12zu %7d%s\n", id, name, path.size(), locked,
                        where.c_str());
    }
    waitpid(pid, &st, 0);
}
```

</details>

<details>
<summary>Code (show.sh)</summary>

```bash
#!/bin/bash
# Prints the instructions that ./steps recorded for operation $1, in the order
# they ran: libc offset, instruction, source line. Needs the package libc6-dbg.
libc=$(ldd ./steps | awk '/libc\.so/ {print $3}')
id=$(readelf -n "$libc" | awk '/Build ID/ {print $3}')
debug=/usr/lib/debug/.build-id/${id:0:2}/${id:2}.debug
for a in $(./steps "$1"); do
    ins=$(objdump -d --no-show-raw-insn --start-address=0x$a --stop-address=$((0x$a + 16)) "$libc" |
          sed -n "s/^ *$a:[[:space:]]*//p" | tr -s ' ' | sed 's/ <.*>//')
    line=$(addr2line -s -e "$debug" 0x$a)
    printf '%s  %-28s %s\n' "$a" "$ins" "${line%% *}"
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread steps.cpp -o steps && ./steps
# -> operation                     instructions  locked  offsets of the locked ones
# -> 1 normal lock                           35       1  97e60
# -> 2 normal unlock                         24       1  999c4
# -> 3 recursive lock, level 1               43       1  97f6d
# -> 4 recursive lock, level 2               30       0
# -> 5 recursive unlock, 2 to 1              22       0
# -> 6 recursive unlock, 1 to 0              36       1  999c4
# -> 7 recursive trylock, level 2            37       0
for i in $(seq 20); do ./steps | md5sum; done | sort | uniq -c
# ->      20 dad1426aa334c9bbfd348f72f7d049b7  -
for i in $(seq 7); do ./show.sh $i | grep -E '  (lock|xchg) '; done
# -> 97e60  lock cmpxchg %edx,(%rdi)     pthread_mutex_lock.c:48
# -> 999c4  xchg %edx,(%rdi)             pthread_mutex_unlock.c:43
# -> 97f6d  lock cmpxchg %edx,(%rdi)     pthread_mutex_lock.c:48
# -> 999c4  xchg %edx,(%rdi)             pthread_mutex_unlock.c:43
gdb -q -batch -ex 'p/x (long)&((struct pthread *)0)->tid' /lib/x86_64-linux-gnu/libc.so.6
# -> $1 = 0x2d0
readelf -n /lib/x86_64-linux-gnu/libc.so.6 | grep -B1 97e1f | cut -d, -f1
# ->     Name: mutex_entry
# ->     Location: 0x0000000000097e1f
./show.sh 4
# -> 97e10  endbr64                      pthread_mutex_lock.c:77
# -> 97e14  mov 0x10(%rdi),%eax          pthread_mutex_lock.c:80
# -> 97e17  mov %eax,%edx                pthread_mutex_lock.c:80
# -> 97e19  and $0x17f,%edx              pthread_mutex_lock.c:80
# -> 97e1f  nop                          pthread_mutex_lock.c:82
# -> 97e20  and $0x7c,%eax               pthread_mutex_lock.c:84
# -> 97e23  jne 97ed0                    pthread_mutex_lock.c:84
# -> 97e29  push %rbx                    pthread_mutex_lock.c:77
# -> 97e2a  sub $0x10,%rsp               pthread_mutex_lock.c:77
# -> 97e2e  test %edx,%edx               pthread_mutex_lock.c:88
# -> 97e30  jne 97ed8                    pthread_mutex_lock.c:88
# -> 97ed8  cmp $0x100,%edx              pthread_mutex_lock.c:97
# -> 97ede  je 97eb6                     pthread_mutex_lock.c:97
# -> 97ee0  mov 0x10(%rdi),%edx          pthread_mutex_lock.c:108
# -> 97ee3  and $0x7f,%edx               pthread_mutex_lock.c:108
# -> 97ee6  cmp $0x1,%edx                pthread_mutex_lock.c:108
# -> 97ee9  jne 97f84                    pthread_mutex_lock.c:108
# -> 97eef  mov %fs:0x2d0,%eax           pthread_mutex_lock.c:112
# -> 97ef7  cmp %eax,0x8(%rdi)           pthread_mutex_lock.c:115
# -> 97efa  jne 97f2c                    pthread_mutex_lock.c:115
# -> 97efc  mov 0x4(%rdi),%eax           pthread_mutex_lock.c:118
# -> 97eff  cmp $0xffffffff,%eax         pthread_mutex_lock.c:118
# -> 97f02  je 97fc7                     pthread_mutex_lock.c:118
# -> 97f08  add $0x1,%eax                pthread_mutex_lock.c:122
# -> 97f0b  mov %eax,0x4(%rdi)           pthread_mutex_lock.c:122
# -> 97f0e  xor %eax,%eax                pthread_mutex_lock.c:124
# -> 97f10  jmp 97e87                    pthread_mutex_lock.c:124
# -> 97e87  add $0x10,%rsp               pthread_mutex_lock.c:178
# -> 97e8b  pop %rbx                     pthread_mutex_lock.c:178
# -> 97e8c  ret                          pthread_mutex_lock.c:178
./show.sh 5
# -> 99990  endbr64                      pthread_mutex_unlock.c:367
# -> 99994  mov 0x10(%rdi),%eax          pthread_mutex_unlock.c:51
# -> 99997  mov %eax,%edx                pthread_mutex_unlock.c:51
# -> 99999  and $0x17f,%edx              pthread_mutex_unlock.c:51
# -> 9999f  and $0x7c,%eax               pthread_mutex_unlock.c:52
# -> 999a2  jne 999f0                    pthread_mutex_unlock.c:52
# -> 999a4  sub $0x18,%rsp               pthread_mutex_unlock.c:367
# -> 999a8  test %edx,%edx               pthread_mutex_unlock.c:57
# -> 999aa  jne 99a00                    pthread_mutex_unlock.c:57
# -> 99a00  cmp $0x100,%edx              pthread_mutex_unlock.c:74
# -> 99a06  jne 99a37                    pthread_mutex_unlock.c:74
# -> 99a37  mov 0x10(%rdi),%ecx          pthread_mutex_unlock.c:80
# -> 99a3a  and $0x7f,%ecx               pthread_mutex_unlock.c:80
# -> 99a3d  cmp $0x1,%ecx                pthread_mutex_unlock.c:80
# -> 99a40  jne 99a68                    pthread_mutex_unlock.c:80
# -> 99a42  mov %fs:0x2d0,%edx           pthread_mutex_unlock.c:84
# -> 99a4a  cmp %edx,0x8(%rdi)           pthread_mutex_unlock.c:84
# -> 99a4d  je 99a59                     pthread_mutex_unlock.c:84
# -> 99a59  subl $0x1,0x4(%rdi)          pthread_mutex_unlock.c:87
# -> 99a5d  jne 999cc                    pthread_mutex_unlock.c:87
# -> 999cc  add $0x18,%rsp               pthread_mutex_unlock.c:369
# -> 999d0  ret                          pthread_mutex_unlock.c:369
```

</details>

Ghép mỗi lần lock với lần unlock tương ứng trong bảng đầu của Output:

<div align="center">

| Cặp lock và unlock | Số lệnh | Lệnh atomic |
|:---|---:|---:|
| Mutex thường | 35 + 24 = 59 | 2 |
| Mutex đệ quy, cấp 1 | 43 + 36 = 79 | 2 |
| Mutex đệ quy, cấp 2 | 30 + 22 = 52 | 0 |

</div>

- **Cấp 2 không có lệnh atomic nào.** `pthread_mutex_trylock` lên cấp 2 cũng vậy (37 lệnh). Số lệnh của cặp cấp 2 chỉ ít hơn mutex thường 7 lệnh. Lợi ích là bớt được hai lệnh atomic, không phải bớt 7 lệnh. Mục 10 đo khác biệt đó bằng thời gian.
- **Cấp 1 có cùng hai lệnh atomic như mutex thường.** Nó chạy thêm 20 lệnh để kiểm loại, so chủ và ghi bộ đếm.

Bảng dưới đây giải thích đủ 30 lệnh của lần lock từ cấp 1 lên cấp 2. `%rdi` là địa chỉ mutex, nên `0x4(%rdi)` là `__count`, `0x8(%rdi)` là `__owner`, `0x10(%rdi)` là `__kind`. Cột cuối là số dòng trong `pthread_mutex_lock.c`:

<div align="center">

| Địa chỉ | Lệnh | Ý nghĩa | Dòng |
|:---|:---|:---|:---|
| `97e10` | `endbr64` | Đánh dấu đích hợp lệ của lệnh nhảy gián tiếp | [76-77](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L76-L77) |
| `97e14`-`97e19` | `mov 0x10(%rdi),%eax`, `mov`, `and $0x17f,%edx` | Đọc `__kind`, lấy các bit loại. Ở đây là 1 | [80](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L80) |
| `97e1f` | `nop` | Điểm dò `mutex_entry` cho công cụ theo dõi | [82](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L82) |
| `97e20`, `97e23` | `and $0x7c,%eax`, `jne 97ed0` | Mutex robust, PI (kế thừa ưu tiên, priority inheritance) hay PP (trần ưu tiên, priority ceiling) thì sang hàm khác. Ở đây không nhảy | [84-86](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L84-L86) |
| `97e29`, `97e2a` | `push %rbx`, `sub $0x10,%rsp` | Chuẩn bị stack | [76-77](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L76-L77) |
| `97e2e`, `97e30` | `test %edx,%edx`, `jne 97ed8` | Là mutex thường? Không, nên nhảy | [88](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L88) |
| `97ed8`, `97ede` | `cmp $0x100,%edx`, `je 97eb6` | Là mutex thường có elision? Không | [97](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L97) |
| `97ee0`-`97ee9` | `mov 0x10(%rdi),%edx`, `and`, `cmp $0x1,%edx`, `jne 97f84` | Là mutex đệ quy? Đúng, đi tiếp | [108-109](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L108-L109) |
| `97eef` | `mov %fs:0x2d0,%eax` | Đọc TID của thread đang chạy từ `struct pthread` | [112](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L112) |
| `97ef7`, `97efa` | `cmp %eax,0x8(%rdi)`, `jne 97f2c` | `__owner` là TID này? Đúng, đi tiếp. Sai thì nhảy tới chỗ lấy futex word | [115](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L115) |
| `97efc`-`97f02` | `mov 0x4(%rdi),%eax`, `cmp $0xffffffff,%eax`, `je 97fc7` | Bộ đếm đã đầy? Đúng thì trả `EAGAIN`. Ở đây không | [118-120](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L118-L120) |
| `97f08`, `97f0b` | `add $0x1,%eax`, `mov %eax,0x4(%rdi)` | Tăng bộ đếm bằng một lệnh ghi thường | [122](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L122) |
| `97f0e`, `97f10` | `xor %eax,%eax`, `jmp 97e87` | Giá trị trả về là 0 | [124](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L124) |
| `97e87`-`97e8c` | `add $0x10,%rsp`, `pop %rbx`, `ret` | Dọn stack và trả về | [178](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L178) |

</div>

Unlock từ cấp 2 xuống cấp 1 mở đầu bằng cùng các bước kiểm loại. Phần riêng của mutex đệ quy chỉ còn năm lệnh:

<div align="center">

| Địa chỉ | Lệnh | Ý nghĩa | Dòng trong `pthread_mutex_unlock.c` |
|:---|:---|:---|:---|
| `99a42` | `mov %fs:0x2d0,%edx` | Đọc TID của thread đang chạy | [84](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L84) |
| `99a4a`, `99a4d` | `cmp %edx,0x8(%rdi)`, `je 99a59` | `__owner` là TID này? Đúng, nên nhảy. Sai thì trả `EPERM` | [84-85](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L84-L85) |
| `99a59` | `subl $0x1,0x4(%rdi)` | Giảm bộ đếm, không có tiền tố `lock` | [87](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L87) |
| `99a5d` | `jne 999cc` | Còn cấp: nhảy thẳng tới chỗ trả về | [87-89](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L87-L89) |

</div>

Bộ đếm được sửa bằng lệnh thường mà không mất lần nào, vì chỉ chủ mới tới được các lệnh đó. Phép so `__owner` đã chặn mọi thread khác, đúng lập luận ở mục 5.2. TID nằm sẵn trong `struct pthread` của thread, đọc qua thanh ghi `%fs`, nên phép so không cần syscall.

Khi chưa giữ mutex, thread vẫn phải đọc `__owner` để so với TID của mình ([`pthread_mutex_lock.c`, dòng 115](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L115)). glibc làm việc đó bằng một phép đọc thường, là lệnh `cmp %eax,0x8(%rdi)` ở địa chỉ `97ef7`. Thread khác có thể đang ghi trường này, nên xét theo C11 đó là một data race. Suy ra glibc dựa vào một điều mà chuẩn C không hứa: compiler và CPU mà nó hỗ trợ đọc và ghi một `int` thẳng hàng (aligned) bằng một lệnh. Trên x86-64, một lần đọc hay ghi như vậy là nguyên tử (mục 3.1 của [atomic.md](../../../atomic/atomic.md)). Giá trị đọc được vì vậy là một giá trị đã từng được ghi, và lập luận ở mục 5.2 vẫn đúng. Code C++ của ứng dụng thì dùng `std::atomic`.

Bảng đếm giống hệt nhau ở 20 lần chạy. Nó đúng cho gói glibc `2.35-0ubuntu3.20` trên x86-64, và cho process có hơn một thread. Process một thread đi lối tắt không có lệnh atomic (mục 3.3 của [mutex.md](../../mutex.md)).

### 6.3. libstdc++

`std::recursive_mutex` của libstdc++ 11 chứa một `pthread_mutex_t`, và mỗi hàm của nó gọi thẳng hàm pthread cùng tên. Phần C++ thêm vào là cách xử lý mã trả về:

<div align="center">

| Hàm C++ | Gọi | Xử lý mã trả về | Dòng trong `std/mutex` |
|:---|:---|:---|:---|
| Constructor | Không gọi gì, chỉ gán hằng số | | [75-78](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L75-L78) |
| `lock()` | `pthread_mutex_lock()` | Khác 0 thì ném `std::system_error` với mã đó | [105-113](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L105-L113) |
| `try_lock()` | `pthread_mutex_trylock()` | 0 là `true`, mọi mã khác là `false` | [115-120](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L115-L120) |
| `unlock()` | `pthread_mutex_unlock()` | Bỏ qua | [122-127](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L122-L127) |
| Destructor | Không gọi gì | | [75-91](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L75-L91) |

</div>

Hàm dưới đây lock một `std::recursive_mutex`, tăng một biến, rồi unlock. Mã assembly của nó cho thấy lời gọi nào có đọc mã trả về:

<details>
<summary>Code</summary>

```cpp
// Which return codes of glibc the compiled code of lock() and unlock() reads.
// Build to assembly:
//   g++ -std=c++17 -O2 -Wall -Wextra -S -o - unlock_ret.cpp

#include <mutex>
#include <type_traits>

// The destructor does nothing, so it never calls pthread_mutex_destroy().
static_assert(std::is_trivially_destructible_v<std::recursive_mutex>);

int value;

void nested_add(std::recursive_mutex& m) {
    m.lock();
    ++value;
    m.unlock();
    ++value;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -S -o - unlock_ret.cpp | sed -n '/^_Z10nested_add/,/size/p' | grep -vE '^\s+\.|^\.LF' | expand
# -> _Z10nested_addRSt15recursive_mutex:
# ->         endbr64
# ->         pushq   %rbp
# ->         movq    %rdi, %rbp
# ->         call    pthread_mutex_lock@PLT
# ->         testl   %eax, %eax
# ->         jne     .L5
# ->         movq    %rbp, %rdi
# ->         addl    $1, value(%rip)
# ->         call    pthread_mutex_unlock@PLT
# ->         addl    $1, value(%rip)
# ->         popq    %rbp
# ->         ret
# -> .L5:
# ->         movl    %eax, %edi
# ->         call    _ZSt20__throw_system_errori@PLT
```

</details>

- **Sau `pthread_mutex_lock` có `testl %eax, %eax` và `jne .L5`.** Mã khác 0 thì nhánh `.L5` ném `std::system_error`.
- **Sau `pthread_mutex_unlock` là ngay `addl` của `++value`.** Không lệnh nào đọc `%eax`. `EPERM` của glibc mất ở đây (mục 4.2).
- **Destructor không gọi `pthread_mutex_destroy()`.** `static_assert` trong chương trình xác nhận nó không làm gì. Hủy một `std::recursive_mutex` đang bị giữ là undefined behavior ([[thread.mutex.recursive], đoạn 4](https://timsong-cpp.github.io/cppwp/n4861/thread.mutex.recursive#4)), và libstdc++ không báo gì.

### 6.4. Lời gọi futex

Kernel chỉ tham gia ở hai chỗ: khi một thread phải chờ, và khi lần unlock cuối đánh thức nó. Trong chương trình dưới đây, thread A giữ ba cấp, thread B ngủ trong `lock()`, rồi A unlock ba lần. strace ghi các lời gọi futex trên địa chỉ của mutex.

<details>
<summary>Code (futex_calls.cpp)</summary>

```cpp
// Thread A holds three levels while thread B sleeps in lock(). A then unlocks
// three times and writes a line before each unlock. Run it under strace to see
// which operations call futex(). Build:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread futex_calls.cpp -o futex_calls

#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

std::recursive_mutex m;

// State letter of a thread: S means sleeping, R means running.
char thread_state(int tid) {
    char name[64], line[256] = "";
    std::snprintf(name, sizeof name, "/proc/self/task/%d/stat", tid);
    if (FILE* f = std::fopen(name, "r")) {
        if (!std::fgets(line, sizeof line, f)) line[0] = 0;
        std::fclose(f);
    }
    const char* end = std::strrchr(line, ')');
    return end ? end[2] : '?';
}

// dprintf() makes one write() call per line.
int main() {
    dprintf(1, "mutex %p\n", static_cast<void*>(&m));
    for (int i = 1; i <= 3; ++i) {
        dprintf(1, "A: lock %d\n", i);
        m.lock();
    }

    std::atomic<int> tid{0};
    std::thread b([&] {
        dprintf(1, "B: lock\n");
        tid = gettid();
        m.lock();
        dprintf(1, "B: unlock\n");
        m.unlock();
    });
    while (tid == 0 || thread_state(tid) != 'S') usleep(1000);

    for (int i = 1; i <= 3; ++i) {
        dprintf(1, "A: unlock %d\n", i);
        m.unlock();
    }
    b.join();
}
```

</details>

<details>
<summary>Code (count.sh)</summary>

```bash
#!/bin/bash
# Runs ./futex_calls 20 times under strace. Prints one line per run: the futex
# calls on the address of the mutex, by type.
for i in $(seq 20); do
    strace -f -e trace=futex,write -o t.txt ./futex_calls > /dev/null
    m=$(grep -o -m1 '0x[0-9a-f]*' t.txt)
    echo "WAIT $(grep -c "futex($m, FUTEX_WAIT_PRIVATE" t.txt), WAKE $(grep -c "futex($m, FUTEX_WAKE_PRIVATE" t.txt)"
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread futex_calls.cpp -o futex_calls
strace -f -e trace=futex,write -o trace.txt ./futex_calls > /dev/null
m=$(grep -o -m1 '0x[0-9a-f]*' trace.txt)
grep -E "write|$m|resumed" trace.txt
# -> 373720 write(1, "mutex 0x5fb781cde020\n", 21) = 21
# -> 373720 write(1, "A: lock 1\n", 10)      = 10
# -> 373720 write(1, "A: lock 2\n", 10)      = 10
# -> 373720 write(1, "A: lock 3\n", 10)      = 10
# -> 373721 write(1, "B: lock\n", 8)         = 8
# -> 373721 futex(0x5fb781cde020, FUTEX_WAIT_PRIVATE, 2, NULL <unfinished ...>
# -> 373720 write(1, "A: unlock 1\n", 12)    = 12
# -> 373720 write(1, "A: unlock 2\n", 12)    = 12
# -> 373720 write(1, "A: unlock 3\n", 12)    = 12
# -> 373720 futex(0x5fb781cde020, FUTEX_WAKE_PRIVATE, 1) = 1
# -> 373721 <... futex resumed>)             = 0
# -> 373721 write(1, "B: unlock\n", 10)      = 10
# -> 373721 futex(0x5fb781cde020, FUTEX_WAKE_PRIVATE, 1) = 0
# -> 373720 <... futex resumed>)             = 0
./count.sh | sort | uniq -c
# ->      20 WAIT 1, WAKE 2
```

</details>

- **Ba lần lock của A không gọi futex.** B thì gọi một `FUTEX_WAIT_PRIVATE` với giá trị 2 và ngủ.
- **Hai lần unlock đầu của A cũng không gọi futex.** Chúng chỉ giảm bộ đếm, và B vẫn ngủ. Lần thứ ba đưa bộ đếm về 0 và gọi `FUTEX_WAKE_PRIVATE`. Kết quả `= 1` là một thread được đánh thức, tức B.
- **Lần unlock của B cũng gọi `FUTEX_WAKE_PRIVATE`, dù không còn ai chờ** (`= 0`). B từng phải chờ, nên nó lấy mutex bằng cách ghi 2 chứ không phải 1. Đó là cơ chế chung của futex word, ở mục 3.3 của [mutex.md](../../mutex.md).

Cả 20 lần chạy tiếp theo đều có đúng một lần WAIT và hai lần WAKE. Dòng cuối của phần strace là A thức dậy trong `join()`, trên một địa chỉ khác.

### 6.5. Số cấp tối đa

`__count` là `unsigned int`, nên một thread giữ được nhiều nhất $2^{32} - 1$ cấp. Chương trình dưới đây lock một `std::recursive_mutex` cho tới khi `lock()` ném exception, năm lần trên CPU 6 và năm lần trên CPU 10. `flock` trong lệnh chạy giữ cho không có phép đo nào khác chạy cùng lúc.

<details>
<summary>Code (max_depth.cpp)</summary>

```cpp
// Locks one std::recursive_mutex until lock() throws, five times, each time
// with a new mutex, on the CPU given as argument. Build:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread max_depth.cpp -o max_depth

#include <pthread.h>
#include <sched.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <system_error>

int main(int argc, char** argv) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(argc > 1 ? std::atoi(argv[1]) : 0, &set);
    if (sched_setaffinity(0, sizeof set, &set) != 0) return 1;

    double sec[5], ns[5];
    for (int run = 0; run < 5; ++run) {
        // Never destroyed: destroying an owned recursive_mutex is undefined behavior.
        auto* m = new std::recursive_mutex;
        unsigned long long levels = 0;
        auto start = std::chrono::steady_clock::now();
        try {
            for (;;) {
                m->lock();
                ++levels;
            }
        } catch (const std::system_error& e) {
            std::chrono::duration<double> t = std::chrono::steady_clock::now() - start;
            sec[run] = t.count();
            ns[run] = t.count() * 1e9 / levels;
            std::printf("run %d: lock() threw after %llu levels, %.2f s, %.2f ns per lock\n",
                        run + 1, levels, sec[run], ns[run]);
            std::printf("  code %d (%s), what() = \"%s\"\n", e.code().value(),
                        strerrorname_np(e.code().value()), e.what());
        }
        bool again = m->try_lock();
        int err = pthread_mutex_lock(m->native_handle());
        std::printf("  try_lock() = %s, pthread_mutex_lock() = %s, __count = %u\n",
                    again ? "true" : "false", strerrorname_np(err),
                    m->native_handle()->__data.__count);
    }
    std::sort(sec, sec + 5);
    std::sort(ns, ns + 5);
    std::printf("median %.2f s (min %.2f, max %.2f), median %.2f ns per lock (min %.2f, max %.2f)\n",
                sec[2], sec[0], sec[4], ns[2], ns[0], ns[4]);
}
```

</details>

<details>
<summary>Code (max_depth.sh)</summary>

```bash
#!/bin/bash
# Prints the measuring conditions, then runs ./max_depth on CPU $1.
sys=/sys/devices/system/cpu/cpu$1
echo "CPU $1, SMT siblings $(cat $sys/topology/thread_siblings_list), governor $(cat $sys/cpufreq/scaling_governor), load average $(cut -d' ' -f1-3 /proc/loadavg)"
./max_depth "$1"
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread max_depth.cpp -o max_depth
timeout 280 flock /tmp/lab.lock ./max_depth.sh 6
# -> CPU 6, SMT siblings 6-7, governor powersave, load average 5.48 5.25 5.00
# -> run 1: lock() threw after 4294967295 levels, 7.16 s, 1.67 ns per lock
# ->   code 11 (EAGAIN), what() = "Resource temporarily unavailable"
# ->   try_lock() = false, pthread_mutex_lock() = EAGAIN, __count = 4294967295
# -> run 2: lock() threw after 4294967295 levels, 7.08 s, 1.65 ns per lock
# ->   code 11 (EAGAIN), what() = "Resource temporarily unavailable"
# ->   try_lock() = false, pthread_mutex_lock() = EAGAIN, __count = 4294967295
# -> run 3: lock() threw after 4294967295 levels, 7.20 s, 1.68 ns per lock
# ->   code 11 (EAGAIN), what() = "Resource temporarily unavailable"
# ->   try_lock() = false, pthread_mutex_lock() = EAGAIN, __count = 4294967295
# -> run 4: lock() threw after 4294967295 levels, 7.59 s, 1.77 ns per lock
# ->   code 11 (EAGAIN), what() = "Resource temporarily unavailable"
# ->   try_lock() = false, pthread_mutex_lock() = EAGAIN, __count = 4294967295
# -> run 5: lock() threw after 4294967295 levels, 7.58 s, 1.77 ns per lock
# ->   code 11 (EAGAIN), what() = "Resource temporarily unavailable"
# ->   try_lock() = false, pthread_mutex_lock() = EAGAIN, __count = 4294967295
# -> median 7.20 s (min 7.08, max 7.59), median 1.68 ns per lock (min 1.65, max 1.77)
timeout 280 flock /tmp/lab.lock ./max_depth.sh 10
# -> CPU 10, SMT siblings 10-11, governor powersave, load average 5.50 5.25 5.02
# -> run 1: lock() threw after 4294967295 levels, 7.68 s, 1.79 ns per lock
# ->   code 11 (EAGAIN), what() = "Resource temporarily unavailable"
# ->   try_lock() = false, pthread_mutex_lock() = EAGAIN, __count = 4294967295
# -> run 2: lock() threw after 4294967295 levels, 8.00 s, 1.86 ns per lock
# ->   code 11 (EAGAIN), what() = "Resource temporarily unavailable"
# ->   try_lock() = false, pthread_mutex_lock() = EAGAIN, __count = 4294967295
# -> run 3: lock() threw after 4294967295 levels, 8.67 s, 2.02 ns per lock
# ->   code 11 (EAGAIN), what() = "Resource temporarily unavailable"
# ->   try_lock() = false, pthread_mutex_lock() = EAGAIN, __count = 4294967295
# -> run 4: lock() threw after 4294967295 levels, 8.76 s, 2.04 ns per lock
# ->   code 11 (EAGAIN), what() = "Resource temporarily unavailable"
# ->   try_lock() = false, pthread_mutex_lock() = EAGAIN, __count = 4294967295
# -> run 5: lock() threw after 4294967295 levels, 8.53 s, 1.99 ns per lock
# ->   code 11 (EAGAIN), what() = "Resource temporarily unavailable"
# ->   try_lock() = false, pthread_mutex_lock() = EAGAIN, __count = 4294967295
# -> median 8.53 s (min 7.68, max 8.76), median 1.99 ns per lock (min 1.79, max 2.04)
```

</details>

- **Cả 10 lần đều dừng sau 4294967295 cấp, bằng $2^{32} - 1$.** Lần lock kế tiếp nhận `EAGAIN` từ glibc, và libstdc++ ném `std::system_error` với mã đó. Chuẩn C++ chỉ nói kiểu exception và để ngỏ số cấp tối đa ([[thread.mutex.recursive], đoạn 3](https://timsong-cpp.github.io/cppwp/n4861/thread.mutex.recursive#3)).
- **`try_lock()` trả `false` dù không thread nào khác giữ mutex.** Ở mutex đệ quy, `false` còn có nghĩa là bộ đếm đã đầy.
- **Bộ đếm không quay vòng về 0.** glibc kiểm trước khi tăng ([dòng 118-122](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L118-L122)), nên lần lock thất bại không đổi gì.
- **Mỗi lần lock thêm một cấp mất 1.68 ns trên CPU 6 (1.65-1.77) và 1.99 ns trên CPU 10 (1.79-2.04).** Đây là median và khoảng min-max của 5 lần chạy, tính cả vòng lặp. Lock liên tục không unlock thì sau 7.08-8.76 giây mới chạm số cấp tối đa.

## 7. Danh tính của chủ

Mutex đệ quy phải nhận ra chủ, nên phải lưu một id của thread. glibc lưu TID, `recursive_lock` ở mục 5.1 lưu `std::thread::id`. Mục này xét bốn ca mà việc nhận ra chủ có thể sai. Ở ba ca đầu, id đã lưu không còn trỏ đúng thread đã lock: chủ kết thúc khi đang giữ mutex, id của nó được cấp lại, và process gọi `fork()`. Ca thứ tư là signal handler: nó chạy trên chính thread của chủ, nhưng có lúc mutex bị giữ mà chưa ghi chủ.

### 7.1. Mutex có chủ đã kết thúc

Thread kết thúc mà chưa unlock hết các cấp thì mutex vẫn bị giữ. Chuẩn C++ coi đây là undefined behavior ([[thread.mutex.recursive], đoạn 4](https://timsong-cpp.github.io/cppwp/n4861/thread.mutex.recursive#4)). POSIX thì chia hai loại ([`pthread_mutexattr_getrobust`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutexattr_getrobust.html)). Với mutex không robust, tức giá trị mặc định, hệ thống không làm gì thêm. Với mutex robust, thread lock kế tiếp có thể được báo `EOWNERDEAD`.

Trong chương trình dưới đây, một thread lock hai cấp rồi kết thúc, sau đó thread chính thử dùng mutex. Nửa đầu của Output là mutex không robust, nửa sau là mutex robust.

<details>
<summary>Code</summary>

```cpp
// A thread locks a recursive mutex twice and ends without unlocking it. Shows
// what the main thread gets afterwards, first from a plain recursive mutex,
// then from one that is also PTHREAD_MUTEX_ROBUST. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread owner_exit.cpp -o owner_exit && ./owner_exit

#include <pthread.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <thread>

static const char* err_name(int rc) {
    return rc == 0 ? "0" : strerrorname_np(rc);
}

// pthread_join() can return a moment before the kernel removes the task.
static bool wait_until_gone(pid_t tid) {
    std::string task = "/proc/self/task/" + std::to_string(tid);
    for (int i = 0; i < 1000; ++i) {
        if (access(task.c_str(), F_OK) != 0) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

static void end_holding_two_levels(pthread_mutex_t* m) {
    pid_t tid = 0;
    std::thread owner([m, &tid] {
        tid = gettid();
        pthread_mutex_lock(m);
        pthread_mutex_lock(m);
    });
    owner.join();
    std::printf("thread %d locked twice and ended, gone from /proc/self/task: %s\n",
            tid, wait_until_gone(tid) ? "yes" : "no");
}

static void show(const char* step, const char* result, const pthread_mutex_t& m) {
    std::printf("  %-18s -> %-10s  __lock = 0x%x, __owner = %d, __count = %u\n", step, result,
            static_cast<unsigned>(m.__data.__lock), m.__data.__owner, m.__data.__count);
}

static void plain_recursive() {
    pthread_mutex_t m = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
    std::printf("[recursive] ");
    end_holding_two_levels(&m);
    show("(before)", "", m);
    show("main: unlock", err_name(pthread_mutex_unlock(&m)), m);
    show("main: trylock", err_name(pthread_mutex_trylock(&m)), m);

    timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 1;
    auto start = std::chrono::steady_clock::now();
    int rc = pthread_mutex_timedlock(&m, &deadline);
    std::chrono::duration<double> waited = std::chrono::steady_clock::now() - start;
    show("main: timedlock", err_name(rc), m);
    std::printf("  timedlock waited %.1f s\n", waited.count());
}

static void robust_recursive() {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
    pthread_mutex_t m;
    pthread_mutex_init(&m, &attr);
    pthread_mutexattr_destroy(&attr);

    std::printf("[recursive + robust] ");
    end_holding_two_levels(&m);
    show("(before)", "", m);
    show("main: lock", err_name(pthread_mutex_lock(&m)), m);
    show("main: consistent", err_name(pthread_mutex_consistent(&m)), m);
    show("main: unlock", err_name(pthread_mutex_unlock(&m)), m);
    show("main: unlock", err_name(pthread_mutex_unlock(&m)), m);
    pthread_mutex_destroy(&m);
}

int main() {
    std::printf("main thread is %d\n", gettid());
    plain_recursive();
    robust_recursive();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread owner_exit.cpp -o owner_exit
./owner_exit | tee run0.txt
# -> main thread is 349147
# -> [recursive] thread 349151 locked twice and ended, gone from /proc/self/task: yes
# ->   (before)           ->             __lock = 0x1, __owner = 349151, __count = 2
# ->   main: unlock       -> EPERM       __lock = 0x1, __owner = 349151, __count = 2
# ->   main: trylock      -> EBUSY       __lock = 0x1, __owner = 349151, __count = 2
# ->   main: timedlock    -> ETIMEDOUT   __lock = 0x2, __owner = 349151, __count = 2
# ->   timedlock waited 1.0 s
# -> [recursive + robust] thread 349411 locked twice and ended, gone from /proc/self/task: yes
# ->   (before)           ->             __lock = 0x40000000, __owner = 349411, __count = 2
# ->   main: lock         -> EOWNERDEAD  __lock = 0x553db, __owner = 2147483647, __count = 1
# ->   main: consistent   -> 0           __lock = 0x553db, __owner = 349147, __count = 1
# ->   main: unlock       -> 0           __lock = 0x0, __owner = 0, __count = 0
# ->   main: unlock       -> EPERM       __lock = 0x0, __owner = 0, __count = 0
for i in $(seq 19); do ./owner_exit > run$i.txt; done
for i in $(seq 0 19); do sed -E 's/\b(0x)?[0-9a-f]{4,7}\b/TID/g' run$i.txt | md5sum; done | sort | uniq -c
# ->      20 6ca75e5c87b6cf067168db641d89e7aa  -
```

</details>

Với mutex không robust, phần `[recursive]`:

- **`__owner` vẫn là TID của thread đã kết thúc, `__count` vẫn là 2.** Thread chính không phải chủ, nên `unlock` trả `EPERM` và `trylock` trả `EBUSY`. `timedlock` hết hạn sau 1.0 s, đúng hạn mà chương trình đặt.
- **`pthread_mutex_lock()` không có hạn thì sẽ chờ mãi.** Lab chỉ thử lời gọi có hạn, còn điều này suy ra từ source: chỉ lần unlock cuối của chủ đưa `__lock` về 0, mà chủ không còn.
- **`__lock` đổi từ 1 thành 2.** Thread chính ghi 2 trước khi ngủ. Hết hạn, nó trả lỗi mà không ghi lại 1 ([`futex-internal.h`, dòng 322-328](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/futex-internal.h#L322-L328)).

Với mutex robust, thread chính nhận lại được mutex qua các bước sau:

<div align="center">

| Lời gọi | Trả về | `__lock` | `__owner` | `__count` |
|:---|:---|:---|:---|---:|
| Chưa gọi gì | | `0x40000000` | TID của thread đã kết thúc | 2 |
| `lock` | `EOWNERDEAD` | TID của thread chính | 2147483647 | 1 |
| `consistent` | `0` | TID của thread chính | TID của thread chính | 1 |
| `unlock` | `0` | 0 | 0 | 0 |
| `unlock` lần nữa | `EPERM` | 0 | 0 | 0 |

</div>

- **Kernel chỉ sửa futex word.** Khi thread kết thúc, nó xóa TID khỏi `__lock` và bật bit `FUTEX_OWNER_DIED`, tức `0x40000000` ([`core.c`, dòng 731](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/core.c#L731)). Hai trường kia là của glibc, nên còn nguyên giá trị cũ.
- **Hai cấp của thread cũ không chuyển sang chủ mới.** glibc gán `__count` bằng 1 ([`pthread_mutex_lock.c`, dòng 242-245](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L242-L245)), nên một lần unlock là đủ. Các trang POSIX về mutex robust không nói bộ đếm là bao nhiêu lúc đó.
- **2147483647 đánh dấu dữ liệu chưa được sửa.** glibc gọi giá trị này là `PTHREAD_MUTEX_INCONSISTENT` ([`pthreadP.h`, dòng 61-62](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h#L61-L62)). `pthread_mutex_consistent()` thay nó bằng TID của thread chính ([`pthread_mutex_consistent.c`, dòng 33](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_consistent.c#L33)).

Cả 20 lần chạy cho cùng kết quả, sau khi thay mọi TID bằng một chữ. Cách kernel tìm ra các mutex robust của một thread nằm ở mục 5.2 và 5.3 của [robust.md](../robust/robust.md). Trong C++, giữ mỗi cấp bằng `std::lock_guard` thì cấp đó được unlock khi ra khỏi scope, kể cả khi hàm ném exception (mục 4 của [mutex.md](../../mutex.md)).

### 7.2. Id được cấp lại

Thread kết thúc rồi thì id của nó có thể được cấp cho thread khác. Hai loại id quay lại theo hai cách:

<div align="center">

| Điểm so sánh | TID | `std::thread::id` |
|:---|:---|:---|
| Giá trị trên Linux | Số do kernel cấp | Giá trị của `pthread_self()` ([`std_thread.h`, dòng 320](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_thread.h#L320)), tức địa chỉ `struct pthread` ([`pthread_self.c`, dòng 21-25](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_self.c#L21-L25)) |
| Khi nào giá trị cũ quay lại | Bộ cấp số tăng dần, tới `pid_max` thì quay vòng ([`pid.c`, dòng 224-237](https://github.com/torvalds/linux/blob/v6.8/kernel/pid.c#L224-L237)) | Vùng stack chứa `struct pthread` được dùng lại cho thread mới ([`allocatestack.c`, dòng 71-82](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/allocatestack.c#L71-L82)) |

</div>

Chuẩn C++ cho phép điều đó với `std::thread::id`: thư viện được dùng lại id của một thread đã kết thúc và không còn join được ([[thread.thread.id], đoạn 2](https://timsong-cpp.github.io/cppwp/n4861/thread.thread.id#2)).

Chương trình dưới đây đếm hai việc qua 100 lượt thử: id nào quay lại, và lock nào nhận nhầm thread mới là chủ. Ở mỗi lượt, một thread lock rồi kết thúc mà không unlock. Thread thứ hai so id của nó với id của thread đó, rồi gọi `try_lock()`. Hai lock được thử là `std::recursive_mutex` và `recursive_lock` ở mục 5.1. Hai phần sau của Output là đối chứng: thread thứ hai được tạo khi thread thứ nhất còn chạy.

<details>
<summary>Code</summary>

```cpp
// A thread takes a recursive lock and ends without unlocking it. A new thread
// then compares its std::thread::id and TID with those of the dead owner, and
// calls try_lock(). Counts, over 100 trials, how often each identity comes back
// and how often the new thread passes as the owner. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread id_reuse.cpp -o id_reuse && ./id_reuse

#include <unistd.h>

#include <cstdio>
#include <future>
#include <mutex>
#include <sstream>
#include <thread>

#include "recursive_lock.hpp"

struct identity {
    std::thread::id id = std::this_thread::get_id();
    pid_t tid = gettid();
};

static std::string text(const identity& who) {
    std::ostringstream out;
    out << "id 0x" << std::hex << who.id << std::dec << " tid " << who.tid;
    return out.str();
}

// overlap: the new thread is created while the owner is still running.
template <class Lock>
static void run(const char* name, bool overlap) {
    constexpr int trials = 100;
    int same_id = 0;
    int same_tid = 0;
    int locked = 0;
    std::printf("[%s, new thread starts %s]\n", name, overlap ? "before the owner ends" : "after join()");
    for (int i = 1; i <= trials; ++i) {
        Lock lock;
        identity dead;
        identity fresh;
        bool got_lock = false;
        std::promise<void> may_end;
        std::promise<void> owner_gone;

        std::thread owner([&] {
            dead = identity();
            lock.lock();
            may_end.get_future().wait();
        });
        auto use_lock = [&] {
            fresh = identity();
            owner_gone.get_future().wait();
            got_lock = lock.try_lock();
        };
        std::thread heir;
        if (overlap) {
            heir = std::thread(use_lock);
        }
        may_end.set_value();
        owner.join();
        if (!overlap) {
            heir = std::thread(use_lock);
        }
        owner_gone.set_value();
        heir.join();

        same_id += dead.id == fresh.id;
        same_tid += dead.tid == fresh.tid;
        locked += got_lock;
        if (i <= 3) {
            std::printf("  trial %d: owner %s, new %s, try_lock -> %s\n", i,
                    text(dead).c_str(), text(fresh).c_str(), got_lock ? "true" : "false");
        }
    }
    std::printf("  %d trials: same thread::id %d, same TID %d, try_lock true %d\n", trials, same_id, same_tid, locked);
}

int main() {
    run<recursive_lock>("recursive_lock", false);
    run<std::recursive_mutex>("std::recursive_mutex", false);
    run<recursive_lock>("recursive_lock", true);
    run<std::recursive_mutex>("std::recursive_mutex", true);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread id_reuse.cpp -o id_reuse
./id_reuse | tee run0.txt
# -> [recursive_lock, new thread starts after join()]
# ->   trial 1: owner id 0x7933e2600640 tid 350802, new id 0x7933e2600640 tid 350803, try_lock -> true
# ->   trial 2: owner id 0x7933e2600640 tid 350804, new id 0x7933e2600640 tid 350805, try_lock -> true
# ->   trial 3: owner id 0x7933e2600640 tid 350806, new id 0x7933e2600640 tid 350807, try_lock -> true
# ->   100 trials: same thread::id 100, same TID 0, try_lock true 100
# -> [std::recursive_mutex, new thread starts after join()]
# ->   trial 1: owner id 0x7933e2600640 tid 351002, new id 0x7933e2600640 tid 351003, try_lock -> false
# ->   trial 2: owner id 0x7933e2600640 tid 351004, new id 0x7933e2600640 tid 351005, try_lock -> false
# ->   trial 3: owner id 0x7933e2600640 tid 351006, new id 0x7933e2600640 tid 351007, try_lock -> false
# ->   100 trials: same thread::id 100, same TID 0, try_lock true 0
# -> [recursive_lock, new thread starts before the owner ends]
# ->   trial 1: owner id 0x7933e2600640 tid 351202, new id 0x7933e1c00640 tid 351203, try_lock -> false
# ->   trial 2: owner id 0x7933e1c00640 tid 351204, new id 0x7933e2600640 tid 351205, try_lock -> false
# ->   trial 3: owner id 0x7933e2600640 tid 351206, new id 0x7933e1c00640 tid 351207, try_lock -> false
# ->   100 trials: same thread::id 0, same TID 0, try_lock true 0
# -> [std::recursive_mutex, new thread starts before the owner ends]
# ->   trial 1: owner id 0x7933e2600640 tid 351402, new id 0x7933e1c00640 tid 351403, try_lock -> false
# ->   trial 2: owner id 0x7933e1c00640 tid 351404, new id 0x7933e2600640 tid 351405, try_lock -> false
# ->   trial 3: owner id 0x7933e2600640 tid 351406, new id 0x7933e1c00640 tid 351407, try_lock -> false
# ->   100 trials: same thread::id 0, same TID 0, try_lock true 0
for i in $(seq 19); do ./id_reuse > run$i.txt; done
for i in $(seq 0 19); do grep -v 'trial [0-9]' run$i.txt | md5sum; done | sort | uniq -c
# ->      20 0e31d88d712d2a58a8125c7f5fb607cd  -
GLIBC_TUNABLES=glibc.pthread.stack_cache_size=0 ./id_reuse | grep -v 'trial [0-9]'
# -> [recursive_lock, new thread starts after join()]
# ->   100 trials: same thread::id 100, same TID 0, try_lock true 100
# -> [std::recursive_mutex, new thread starts after join()]
# ->   100 trials: same thread::id 100, same TID 0, try_lock true 0
# -> [recursive_lock, new thread starts before the owner ends]
# ->   100 trials: same thread::id 0, same TID 0, try_lock true 0
# -> [std::recursive_mutex, new thread starts before the owner ends]
# ->   100 trials: same thread::id 0, same TID 0, try_lock true 0
strace -f -e trace=mmap ./id_reuse 2>&1 | grep -c MAP_STACK
# -> 2
GLIBC_TUNABLES=glibc.pthread.stack_cache_size=0 strace -f -e trace=mmap ./id_reuse 2>&1 | grep -c MAP_STACK
# -> 800
```

</details>

<div align="center">

| Lock | Thread mới được tạo | Trùng `std::thread::id` | Trùng TID | `try_lock()` trả `true` |
|:---|:---|---:|---:|---:|
| `recursive_lock` | Sau khi join chủ | 100 | 0 | 100 |
| `std::recursive_mutex` | Sau khi join chủ | 100 | 0 | 0 |
| `recursive_lock` | Khi chủ còn chạy | 0 | 0 | 0 |
| `std::recursive_mutex` | Khi chủ còn chạy | 0 | 0 | 0 |

</div>

- **`recursive_lock` nhận nhầm chủ ở cả 100 lượt.** Biến `owner` còn giữ id của thread cũ, và thread mới có đúng id đó. `try_lock()` vì vậy đi vào nhánh thêm cấp. Lập luận ở mục 5.2 dựa vào một điều kiện: id của một thread chỉ do chính thread đó ghi vào `owner`. Id được cấp lại phá điều kiện này, vì thread cũ đã ghi cùng một giá trị.
- **`std::recursive_mutex` không nhận nhầm lần nào.** Thread mới có TID khác, nên `try_lock()` trả `false`. Mutex bị giữ mãi như ở mục 7.1, nhưng thread mới không vào được critical section mà thread cũ bỏ dở.
- **Hai thread cùng sống thì id khác nhau.** Khi thread mới được tạo lúc chủ còn chạy, nó cần một `struct pthread` riêng, nên không id nào trùng.
- **Tắt cache stack của glibc không đổi kết quả.** Có cache, cả chương trình chỉ `mmap` 2 stack cho 800 thread (4 phần, 100 lượt, 2 thread). Tắt cache (tunable [`stack_cache_size`](https://github.com/bminor/glibc/blob/glibc-2.35/manual/tunables.texi#L435-L443)) thì có 800 lần `mmap`, nhưng id vẫn trùng 100 trên 100. Vậy `mmap` đã trả lại đúng vùng địa chỉ vừa trống.

Cả 20 lần chạy, tức 2000 lượt cho mỗi phần, cho cùng bảng tổng kết. Trong lab, không thread nào khác được tạo giữa hai thread của một lượt. Chương trình có nhiều thread có thể trùng ít hơn (suy ra, chưa đo).

TID cũng quay lại, chỉ là phải chờ bộ cấp số đi hết một vòng. Chương trình dưới đây tạo ca đó ngay lập tức. Nó ghi vào `/proc/sys/kernel/ns_last_pid`, nơi kernel giữ số vừa cấp ([pid_namespaces(7)](https://manpages.ubuntu.com/manpages/noble/man7/pid_namespaces.7.html)), để thread kế tiếp nhận đúng TID của thread vừa kết thúc. Việc ghi này cần quyền trong PID namespace. PID namespace là một không gian số PID và TID riêng, container thường có một cái. Trong namespace mới, việc cấp số bắt đầu lại từ 1. Lệnh chạy dùng `unshare` để tạo một namespace như vậy.

<details>
<summary>Code</summary>

```cpp
// A thread ends while it holds a std::recursive_mutex. The kernel is then told,
// through /proc/sys/kernel/ns_last_pid, to give the dead thread's TID to the
// next new thread, and that thread uses a mutex it never locked.
// Writing ns_last_pid needs a capability in the user namespace that owns the
// PID namespace, so the program runs in new user and PID namespaces. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread tid_reuse.cpp -o tid_reuse
//   unshare -Urpf --mount-proc ./tid_reuse

#include <fcntl.h>
#include <pthread.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>

// pthread_join() can return a moment before the kernel removes the task.
static bool wait_until_gone(pid_t tid) {
    std::string task = "/proc/self/task/" + std::to_string(tid);
    for (int i = 0; i < 1000; ++i) {
        if (access(task.c_str(), F_OK) != 0) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

static bool set_last_pid(pid_t pid) {
    int fd = open("/proc/sys/kernel/ns_last_pid", O_WRONLY);
    if (fd < 0) {
        return false;
    }
    std::string text = std::to_string(pid);
    bool ok = write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
    if (!ok) {
        std::perror("write ns_last_pid");
    }
    close(fd);
    return ok;
}

int main() {
    std::recursive_mutex m;
    const auto& data = m.native_handle()->__data;

    pid_t dead_tid = 0;
    std::thread owner([&m, &dead_tid] {
        dead_tid = gettid();
        m.lock();
        m.lock();
    });
    owner.join();
    if (!wait_until_gone(dead_tid)) {
        std::printf("thread %d still listed in /proc/self/task\n", dead_tid);
        return 1;
    }
    std::printf("thread %d ended with the mutex: __owner = %d, __count = %u\n", dead_tid, data.__owner, data.__count);
    std::fflush(stdout);

    if (!set_last_pid(dead_tid - 1)) {
        return 1;
    }

    std::thread heir([&m, &data] {
        std::printf("new thread %d: ", gettid());
        bool locked = m.try_lock();
        std::printf("try_lock -> %s, __count = %u\n", locked ? "true" : "false", data.__count);
        if (!locked) {
            return;
        }
        for (int i = 0; i < 3; ++i) {
            m.unlock();
        }
        std::printf("new thread %d: 3 x unlock, __owner = %d, __count = %u\n", gettid(), data.__owner, data.__count);
    });
    heir.join();

    bool main_locked = m.try_lock();
    std::printf("main thread %d: try_lock -> %s\n", gettid(), main_locked ? "true" : "false");
    if (main_locked) {
        m.unlock();
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread tid_reuse.cpp -o tid_reuse
unshare -Urpf --mount-proc ./tid_reuse | tee run0.txt
# -> thread 2 ended with the mutex: __owner = 2, __count = 2
# -> new thread 2: try_lock -> true, __count = 3
# -> new thread 2: 3 x unlock, __owner = 0, __count = 0
# -> main thread 1: try_lock -> true
for i in $(seq 19); do unshare -Urpf --mount-proc ./tid_reuse > run$i.txt; done
for i in $(seq 0 19); do md5sum < run$i.txt; done | sort | uniq -c
# ->      20 1c09f5eb9290ba7c3db6fe51021b28be  -
./tid_reuse; echo "exit status: $?"
# -> thread 350748 ended with the mutex: __owner = 350748, __count = 2
# -> write ns_last_pid: Operation not permitted
# -> exit status: 1
```

</details>

- **Thread mới thành chủ của mutex mà nó chưa từng lock.** TID của nó là 2, bằng `__owner`. `try_lock()` trả `true` và tăng bộ đếm từ 2 lên 3.
- **Nó unlock được cả hai cấp của thread cũ.** Ba lần unlock đều qua phép so chủ. Sau đó thread chính lấy được mutex, dù thread cũ chưa unlock lần nào.

Kết quả giống nhau ở cả 20 lần chạy trong `unshare`. Không có `unshare`, kernel từ chối lần ghi (`Operation not permitted`).

Vậy cả hai loại id chỉ chắc chắn trỏ đúng chủ khi chủ còn chạy. Với TID, ca nhận nhầm phải chờ kernel quay hết một vòng số. Với địa chỉ, nó xảy ra được ngay ở thread kế tiếp. Quy tắc cho người dùng vì vậy không đổi theo bản cài: thread phải unlock hết các cấp trước khi kết thúc. Mutex dùng chung giữa các process còn một ca trùng TID khác, khi hai process ở hai PID namespace. Ca đó ở mục 8 của [process_shared_mutex.md](../process_shared_mutex/process_shared_mutex.md).

### 7.3. `fork()`

`fork()` chép cả bộ nhớ, kể cả mutex đang bị giữ, nhưng process con chỉ có một thread: bản sao của thread đã gọi `fork()`. Thread đó có TID mới, vì kernel ghi TID mới vào `struct pthread` của nó ([`_Fork.c`, dòng 28](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/_Fork.c#L28), [`arch-fork.h`, dòng 37](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/arch-fork.h#L37)). Địa chỉ của `struct pthread` thì giữ nguyên. Vì vậy thread con có còn là chủ hay không phụ thuộc vào loại id mà lock dùng.

Trong chương trình dưới đây, process cha giữ một lock rồi gọi `fork()`. Process con thử unlock bản sao của mình, rồi thử lock lại, với hạn 200 ms hay bằng `try_lock()`. Ngoài mutex, chương trình thử cả lock của `FILE` trong stdio, cũng là một lock đệ quy (mục 11.3).

<details>
<summary>Code</summary>

```cpp
// The parent holds a lock and calls fork(). The child tries to unlock its own
// copy, then to lock it with a 200 ms limit. Compares three glibc mutex types,
// the hand-written recursive_lock and a stdio FILE held with flockfile().
// Without an argument the parent has one thread. With "multi" it has a second
// thread, which holds the lock of another FILE. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread fork_child.cpp -o fork_child
//   ./fork_child; ./fork_child multi

#include <pthread.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <future>
#include <system_error>
#include <thread>

#include "recursive_lock.hpp"

// Layout of the lock behind FILE::_lock, from glibc sysdeps/nptl/stdio-lock.h.
struct stdio_lock {
    int lock;
    int cnt;
    void* owner;
};

static const char* err_name(int rc) {
    return rc == 0 ? "0" : strerrorname_np(rc);
}

template <class Body>
static void in_child(Body body) {
    std::fflush(stdout);
    pid_t child = fork();
    if (child == 0) {
        body();
        std::fflush(stdout);
        _exit(0);
    }
    waitpid(child, nullptr, 0);
}

static void test_mutex(const char* name, int type) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, type);
    pthread_mutex_t m;
    pthread_mutex_init(&m, &attr);
    pthread_mutex_lock(&m);
    in_child([&] {
        int owner = m.__data.__owner;
        int unlock = pthread_mutex_unlock(&m);
        timespec deadline;
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_nsec += 200'000'000;
        if (deadline.tv_nsec >= 1'000'000'000) {
            deadline.tv_nsec -= 1'000'000'000;
            ++deadline.tv_sec;
        }
        auto start = std::chrono::steady_clock::now();
        int lock = pthread_mutex_timedlock(&m, &deadline);
        std::chrono::duration<double, std::milli> waited = std::chrono::steady_clock::now() - start;
        std::printf("%-14s child %d, __owner %d: unlock -> %-5s  timedlock -> %s after %.0f ms\n",
                name, gettid(), owner, err_name(unlock), err_name(lock), waited.count());
    });
    pthread_mutex_unlock(&m);
}

static void test_recursive_lock() {
    recursive_lock lock;
    lock.lock();
    pthread_t parent_self = pthread_self();
    in_child([&] {
        const char* unlock = "ok";
        try {
            lock.unlock();
        } catch (const std::system_error&) {
            unlock = "system_error";
        }
        bool locked = lock.try_lock();
        std::printf("%-14s child %d, pthread_self() %s: unlock -> %s, try_lock -> %s\n", "recursive_lock", gettid(),
                pthread_equal(parent_self, pthread_self()) ? "as in parent" : "changed", unlock, locked ? "true" : "false");
    });
    lock.unlock();
}

static void test_file(const char* name, FILE* file) {
    in_child([&] {
        auto* lock = reinterpret_cast<stdio_lock*>(file->_lock);
        int before = lock->cnt;
        int rc = ftrylockfile(file);
        std::printf("%-14s child %d, cnt %d: ftrylockfile -> %s, cnt %d\n",
                name, gettid(), before, rc == 0 ? "0" : "busy", lock->cnt);
    });
}

int main(int argc, char**) {
    bool multi = argc > 1;
    FILE* file = std::fopen("/dev/null", "w");
    FILE* other = std::fopen("/dev/null", "w");
    std::promise<void> ready;
    std::promise<void> done;
    std::thread helper;
    if (multi) {
        helper = std::thread([&] {
            flockfile(other);
            ready.set_value();
            done.get_future().wait();
            funlockfile(other);
        });
        ready.get_future().wait();
    }
    std::printf("parent %d, %s\n", getpid(), multi ? "two threads" : "one thread");

    test_mutex("NORMAL", PTHREAD_MUTEX_NORMAL);
    test_mutex("ERRORCHECK", PTHREAD_MUTEX_ERRORCHECK);
    test_mutex("RECURSIVE", PTHREAD_MUTEX_RECURSIVE);
    test_recursive_lock();
    flockfile(file);
    test_file("FILE, own", file);
    funlockfile(file);
    if (multi) {
        test_file("FILE, helper", other);
        done.set_value();
        helper.join();
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread fork_child.cpp -o fork_child
{ ./fork_child; ./fork_child multi; } | tee run0.txt
# -> parent 369430, one thread
# -> NORMAL         child 369433, __owner 369430: unlock -> 0      timedlock -> 0 after 0 ms
# -> ERRORCHECK     child 369434, __owner 369430: unlock -> EPERM  timedlock -> ETIMEDOUT after 200 ms
# -> RECURSIVE      child 369439, __owner 369430: unlock -> EPERM  timedlock -> ETIMEDOUT after 200 ms
# -> recursive_lock child 369443, pthread_self() as in parent: unlock -> ok, try_lock -> true
# -> FILE, own      child 369444, cnt 1: ftrylockfile -> 0, cnt 2
# -> parent 369445, two threads
# -> NORMAL         child 369447, __owner 369445: unlock -> 0      timedlock -> 0 after 0 ms
# -> ERRORCHECK     child 369448, __owner 369445: unlock -> EPERM  timedlock -> ETIMEDOUT after 200 ms
# -> RECURSIVE      child 369449, __owner 369445: unlock -> EPERM  timedlock -> ETIMEDOUT after 200 ms
# -> recursive_lock child 369450, pthread_self() as in parent: unlock -> ok, try_lock -> true
# -> FILE, own      child 369451, cnt 0: ftrylockfile -> 0, cnt 1
# -> FILE, helper   child 369452, cnt 0: ftrylockfile -> 0, cnt 1
for i in $(seq 19); do { ./fork_child; ./fork_child multi; } > run$i.txt; done
for i in $(seq 0 19); do sed -E 's/\b(0x)?[0-9a-f]{4,7}\b/TID/g' run$i.txt | md5sum; done | sort | uniq -c
# ->      20 4602af660deec46b57207ecff5764735  -
```

</details>

<div align="center">

| Lock | Chủ được ghi bằng | Unlock trong process con | Lock lại trong process con |
|:---|:---|:---|:---|
| `NORMAL` | Không so chủ | `0` | `0` ngay |
| `ERRORCHECK` | TID | `EPERM` | `ETIMEDOUT` sau 200 ms |
| `RECURSIVE` | TID | `EPERM` | `ETIMEDOUT` sau 200 ms |
| `recursive_lock` | Địa chỉ | Được | `true` |
| `FILE`, process cha một thread | Địa chỉ | Không thử | `0`, bộ đếm từ 1 lên 2 |
| `FILE`, process cha hai thread | Địa chỉ | Không thử | `0`, bộ đếm từ 0 lên 1 |

</div>

- **Mutex đệ quy kẹt trong process con.** `__owner` còn là TID của process cha. Thread duy nhất của process con không phải chủ, nên nó không unlock được, và lock lại thì phải chờ. Process cha không bị ảnh hưởng, vì nó có bản riêng.
- **Lock nhận chủ bằng địa chỉ thì vẫn dùng được.** `recursive_lock` và `FILE` coi thread con là chủ, vì địa chỉ `struct pthread` không đổi. Với process cha một thread, process con thừa hưởng bộ đếm 1 của lock `FILE`, và lần lock mới đưa nó lên 2.
- **Process cha nhiều thread thì glibc đặt lại lock của các `FILE`.** Bộ đếm bắt đầu từ 0 ([`fork.c`, dòng 29-37](https://github.com/bminor/glibc/blob/glibc-2.35/posix/fork.c#L29-L37), [dòng 79-90](https://github.com/bminor/glibc/blob/glibc-2.35/posix/fork.c#L79-L90)). Trong Output, dòng `FILE, helper` là stream mà thread kia của process cha đang giữ lúc `fork()`. Process con lấy được lock của stream đó ngay. glibc không làm việc này cho mutex của chương trình.

Kết quả giống nhau ở 20 lần chạy, cả với process cha một thread lẫn hai thread.

Có thể thử làm mutex tự do trong process con bằng `pthread_atfork()`. Hàm này đăng ký ba handler: `prepare` chạy trước `fork()`, hai handler kia chạy sau, một ở process cha và một ở process con. Theo ý định ban đầu của POSIX, `prepare` lock mutex, còn hai handler kia unlock nó ([POSIX, `pthread_atfork`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_atfork.html)). Chương trình dưới đây thử cách đó, và thử thêm cách thứ hai: handler trong process con khởi tạo lại mutex thay vì unlock.

<details>
<summary>Code</summary>

```cpp
// A parent with two threads keeps a mutex usable across fork() with
// pthread_atfork(): prepare locks it, the parent handler unlocks it. The child
// handler either unlocks it or initialises it again. Shows which of the two
// works for a NORMAL and for a RECURSIVE mutex. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread atfork_reset.cpp -o atfork_reset && ./atfork_reset

#include <pthread.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <thread>

static pthread_mutex_t mutex;
static int mutex_type;
static bool init_again;
static int child_rc;

static const char* err_name(int rc) {
    return rc == 0 ? "0" : strerrorname_np(rc);
}

static int init_mutex() {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, mutex_type);
    int rc = pthread_mutex_init(&mutex, &attr);
    pthread_mutexattr_destroy(&attr);
    return rc;
}

static void prepare() {
    pthread_mutex_lock(&mutex);
}

static void parent() {
    pthread_mutex_unlock(&mutex);
}

static void child() {
    child_rc = init_again ? init_mutex() : pthread_mutex_unlock(&mutex);
}

static int lock_for_200_ms() {
    timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_nsec += 200'000'000;
    if (deadline.tv_nsec >= 1'000'000'000) {
        deadline.tv_nsec -= 1'000'000'000;
        ++deadline.tv_sec;
    }
    return pthread_mutex_timedlock(&mutex, &deadline);
}

static void test(const char* name, int type, bool again) {
    mutex_type = type;
    init_again = again;
    init_mutex();
    std::atomic<bool> stop{false};
    std::thread worker([&stop] {
        while (!stop) {
            pthread_mutex_lock(&mutex);
            pthread_mutex_unlock(&mutex);
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        }
    });

    std::fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        int owner = mutex.__data.__owner;
        int rc = lock_for_200_ms();
        std::printf("%-9s child handler %-6s -> %-5s  __owner = %d, child = %d, timedlock -> %s\n",
                name, again ? "init" : "unlock", err_name(child_rc), owner, gettid(), err_name(rc));
        std::fflush(stdout);
        _exit(0);
    }
    waitpid(pid, nullptr, 0);
    stop = true;
    worker.join();
    int rc = lock_for_200_ms();
    std::printf("%-9s parent %d: timedlock -> %s\n", "", getpid(), err_name(rc));
    pthread_mutex_unlock(&mutex);
    pthread_mutex_destroy(&mutex);
}

int main() {
    pthread_atfork(prepare, parent, child);
    test("NORMAL", PTHREAD_MUTEX_NORMAL, false);
    test("NORMAL", PTHREAD_MUTEX_NORMAL, true);
    test("RECURSIVE", PTHREAD_MUTEX_RECURSIVE, false);
    test("RECURSIVE", PTHREAD_MUTEX_RECURSIVE, true);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread atfork_reset.cpp -o atfork_reset
./atfork_reset | tee run0.txt
# -> NORMAL    child handler unlock -> 0      __owner = 0, child = 370216, timedlock -> 0
# ->           parent 370213: timedlock -> 0
# -> NORMAL    child handler init   -> 0      __owner = 0, child = 370218, timedlock -> 0
# ->           parent 370213: timedlock -> 0
# -> RECURSIVE child handler unlock -> EPERM  __owner = 370213, child = 370220, timedlock -> ETIMEDOUT
# ->           parent 370213: timedlock -> 0
# -> RECURSIVE child handler init   -> 0      __owner = 0, child = 370222, timedlock -> 0
# ->           parent 370213: timedlock -> 0
for i in $(seq 19); do ./atfork_reset > run$i.txt; done
for i in $(seq 0 19); do sed -E 's/\b(0x)?[0-9a-f]{4,7}\b/TID/g' run$i.txt | md5sum; done | sort | uniq -c
# ->      20 88be658ccf36f5bc13fdbf40d77f8186  -
```

</details>

<div align="center">

| Loại mutex | Handler của process con | Handler nhận | Lock trong process con |
|:---|:---|:---|:---|
| `NORMAL` | Unlock | `0` | `0` |
| `NORMAL` | Khởi tạo lại | `0` | `0` |
| `RECURSIVE` | Unlock | `EPERM` | `ETIMEDOUT` |
| `RECURSIVE` | Khởi tạo lại | `0` | `0` |

</div>

Với mutex đệ quy, handler `prepare` lock bằng TID của process cha, còn handler của process con unlock bằng TID mới. Unlock vì vậy trả `EPERM`, và mutex vẫn kẹt. Handler không trả về giá trị nào, nên lỗi này mất nếu handler không tự kiểm. Khởi tạo lại thì chạy được trên glibc 2.35, ở cả 20 lần chạy.

Lab này cho thấy hành vi của glibc 2.35, không phải một cách viết portable. Trong process con của một chương trình nhiều thread, POSIX chỉ cho gọi hàm async-signal-safe cho tới khi `exec` thành công ([`fork`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/fork.html)). Hàm async-signal-safe là hàm gọi được an toàn từ signal handler, như `write()` hay `_exit()` ([POSIX XSH 2.4.3](https://pubs.opengroup.org/onlinepubs/9799919799/functions/V2_chap02.html#tag_16_04_03)). Hàm unlock của mutex không thuộc nhóm đó, nên gọi nó trong handler của process con là undefined behavior ([`pthread_atfork`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_atfork.html)). Cách portable là gọi `exec` ngay sau `fork()` và không đụng tới mutex nào (mục 3.3 của [process.md](../../../process/process.md)).

### 7.4. Signal handler

Signal handler chạy trên chính thread mà nó ngắt. Khi thread đó là chủ của một mutex đệ quy, handler có cùng TID, nên lock mutex trong handler trông như chỉ thêm một cấp. Điều đó chỉ đúng ở một phần các chỗ mà signal có thể tới.

Chương trình dưới đây chạy một cặp lock và unlock nhiều lượt. Ở mỗi lượt, signal tới trước một lệnh máy khác của cặp đó, tổng cộng 88 chỗ. Handler đọc các trường của mutex rồi gọi `pthread_mutex_trylock()`, và lấy được thì unlock ngay. Nó không gọi `pthread_mutex_lock()`, vì ở một số chỗ lời gọi đó không trả về.

Trong Output, mỗi hàng gộp các chỗ liền nhau có cùng kết quả, và cột `places` đếm chúng. Ba cột tiếp theo là trạng thái của mutex lúc handler bắt đầu. Cột `trylock` là mã trả về trong handler. Cột cuối là `__nusers` khi cả handler lẫn cặp lock và unlock đã xong. Các hàng xếp theo thứ tự chạy của lệnh, nên địa chỉ không tăng dần từ hàng này sang hàng kia. Lệnh cuối dùng lại chương trình và script in lệnh ở mục 6.2, để in các lệnh ghi vào mutex.

<details>
<summary>Code (at_signal.cpp)</summary>

```cpp
// Runs one recursive lock+unlock pair again and again. Each time a signal
// arrives one instruction later, and its handler tries to lock the same mutex.
// EBUSY means that lock() would wait there for the very thread that it stopped.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread at_signal.cpp -o at_signal && ./at_signal

#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <string>

#define MARK() __asm__ volatile("int3" ::: "memory")

pthread_mutex_t m = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;

struct report {
    int lock, owned, count;  // the fields when the handler starts
    int rc;                  // trylock in the handler
    int users;               // __nusers after the pair, 0 when all is well
};
report* shared;

void on_signal(int) {
    auto& d = m.__data;
    int lock = d.__lock, owned = d.__owner != 0, count = d.__count;
    int rc = pthread_mutex_trylock(&m);
    if (rc == 0) pthread_mutex_unlock(&m);
    *shared = {lock, owned, count, rc, 0};
}

void child() {
    ptrace(PTRACE_TRACEME, 0, nullptr, nullptr);
    signal(SIGUSR1, on_signal);
    pthread_t t;  // a second thread: no single-thread shortcut in glibc
    pthread_create(&t, nullptr, [](void*) -> void* { for (;;) pause(); }, nullptr);
    pthread_mutex_lock(&m);  // first calls: lazy binding is done here
    pthread_mutex_trylock(&m);
    pthread_mutex_unlock(&m);
    pthread_mutex_unlock(&m);
    MARK();
    pthread_mutex_lock(&m);
    pthread_mutex_unlock(&m);
    MARK();
    shared->users = m.__data.__nusers;
    _exit(0);
}

// Name of the next instruction: its libc offset, or "program" outside libc.
std::string where(unsigned long ip) {
    Dl_info info, libc;
    dladdr(dlsym(RTLD_DEFAULT, "pthread_mutex_lock"), &libc);
    if (!dladdr(reinterpret_cast<void*>(ip), &info) || info.dli_fbase != libc.dli_fbase) return "program";
    char hex[32];
    std::snprintf(hex, sizeof hex, "%lx", ip - reinterpret_cast<unsigned long>(libc.dli_fbase));
    return hex;
}

int main() {
    shared = static_cast<report*>(mmap(nullptr, sizeof(report), PROT_READ | PROT_WRITE,
                                       MAP_SHARED | MAP_ANONYMOUS, -1, 0));
    std::printf("%-19s %6s  %6s %7s %7s  %-7s  %s\n", "stopped before", "places", "__lock", "__owner",
                "__count", "trylock", "__nusers after the pair");
    report last{};
    std::string from, to;
    int places = 0;
    auto print = [&] {
        if (places)
            std::printf("%-8s - %-8s %6d  %6d %7s %7d  %-7s  %d\n", from.c_str(), to.c_str(), places,
                        last.lock, last.owned ? "self" : "0", last.count,
                        last.rc ? strerrorname_np(last.rc) : "0", last.users);
    };
    for (int steps = 0;; ++steps) {
        std::fflush(stdout);
        pid_t pid = fork();
        if (pid == 0) child();
        int st;
        waitpid(pid, &st, 0);  // stopped just after the first int3
        user_regs_struct regs;
        for (int i = 0; i < steps; ++i) {
            ptrace(PTRACE_SINGLESTEP, pid, nullptr, nullptr);
            waitpid(pid, &st, 0);
        }
        ptrace(PTRACE_GETREGS, pid, nullptr, &regs);
        bool done = *reinterpret_cast<unsigned char*>(regs.rip) == 0xcc;  // the second int3 is next
        ptrace(PTRACE_CONT, pid, nullptr, SIGUSR1);  // the handler runs first, then the rest of the pair
        waitpid(pid, &st, 0);                        // stopped just after the second int3
        ptrace(PTRACE_CONT, pid, nullptr, nullptr);
        waitpid(pid, &st, 0);
        if (std::memcmp(shared, &last, sizeof last) != 0 || places == 0) {
            print();
            last = *shared;
            from = where(regs.rip);
            places = 0;
        }
        to = where(regs.rip);
        ++places;
        if (done) break;
    }
    print();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread at_signal.cpp -o at_signal && ./at_signal
# -> stopped before      places  __lock __owner __count  trylock  __nusers after the pair
# -> program  - 97f6d        33       0       0       0  0        0
# -> 97f71    - 97f5a         5       1       0       0  EBUSY    0
# -> 97f61    - 97e7d         3       1       0       1  EBUSY    0
# -> 97e80    - 99a59        29       1    self       1  0        0
# -> 99a5d    - 999b0         4       1    self       0  0        -1
# -> 999b7    - 999c4         8       1       0       0  EBUSY    0
# -> 999c6    - program       6       0       0       0  0        0
for i in $(seq 20); do ./at_signal | md5sum; done | sort | uniq -c
# ->      20 27bbe0d7a1720e66bdc89e6e232e4f11  -
for i in 3 6; do ./show.sh $i | grep -E '(xchg|movl?|addl|subl) [^ ]*,(0x[48c])?\(%rdi\)'; done
# -> 97f6d  lock cmpxchg %edx,(%rdi)     pthread_mutex_lock.c:48
# -> 97f5a  movl $0x1,0x4(%rdi)          pthread_mutex_lock.c:131
# -> 97e7d  mov %eax,0x8(%rdi)           pthread_mutex_lock.c:170
# -> 97e80  addl $0x1,0xc(%rdi)          pthread_mutex_lock.c:172
# -> 99a59  subl $0x1,0x4(%rdi)          pthread_mutex_unlock.c:87
# -> 999ac  subl $0x1,0xc(%rdi)          pthread_mutex_unlock.c:65
# -> 999b0  movl $0x0,0x8(%rdi)          pthread_mutex_unlock.c:62
# -> 999c4  xchg %edx,(%rdi)             pthread_mutex_unlock.c:43
```

</details>

<div align="center">

| Trạng thái lúc signal tới | Số chỗ | `trylock` trong handler |
|:---|---:|:---|
| `__lock` là 0 | 33 + 6 = 39 | `0`, như ở một thread bất kỳ |
| `__lock` là 1, `__owner` là 0 | 5 + 3 + 8 = 16 | `EBUSY` |
| `__owner` là thread này, `__count` là 1 | 29 | `0`, lên cấp 2 |
| `__owner` là thread này, `__count` là 0 | 4 | `0`, nhưng mutex được unlock hai lần |

</div>

- **Ở 16 chỗ, mutex bị giữ mà không ghi ai là chủ.** Tám chỗ nằm giữa lúc lock lấy futex word và lúc nó ghi `__owner`. Tám chỗ nằm giữa lúc unlock xóa `__owner` và lúc nó đưa futex word về 0. Handler không được nhận là chủ, nên `pthread_mutex_lock()` sẽ chờ thread đang giữ mutex. Đó là chính thread mà handler đang ngắt.
- **Ở 29 chỗ, handler được nhận là chủ.** Nó lên cấp 2 rồi về cấp 1, và thread chạy tiếp bình thường. Nhưng handler chạy ngay giữa critical section, nên dữ liệu có thể đang sửa dở (mục 11.1).
- **Ở 4 chỗ, mutex được unlock hai lần.** Thread đã giảm `__count` về 0 nhưng chưa xóa `__owner`. Handler thêm một cấp rồi unlock, và lần unlock đó làm mutex tự do. Sau đó thread chạy tiếp và unlock lần nữa, nên `__nusers` là -1. Nếu thread khác lấy mutex vào giữa hai lần đó, lần unlock thứ hai làm mutex tự do dù thread kia đang giữ nó (suy ra từ source, lab không có ca này).

Bảng của Output giống hệt nhau ở 20 lần chạy tiếp theo.

Chương trình thứ hai gọi `lock()` thật trong handler. Một thread lock và unlock một `std::recursive_mutex` trong vòng lặp. Một timer gửi `SIGALRM` mỗi 20 µs, và handler lock cùng mutex đó. Khi vòng lặp không tiến thêm trong một giây, thread thứ hai in các trường của mutex rồi dừng chương trình.

<details>
<summary>Code (alarm_lock.cpp)</summary>

```cpp
// One thread locks and unlocks a recursive mutex in a loop. A timer sends
// SIGALRM every 20 us, and the handler locks the same mutex. A second thread
// prints the mutex fields when the loop has made no progress for one second.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread alarm_lock.cpp -o alarm_lock && ./alarm_lock

#include <pthread.h>
#include <signal.h>
#include <sys/time.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>

std::recursive_mutex m;
std::atomic<long> loops{0}, handled{0};

void on_alarm(int) {
    std::lock_guard<std::recursive_mutex> lk(m);
    ++handled;
}

void watch() {
    for (long seen = -1; seen != loops; std::this_thread::sleep_for(std::chrono::seconds(1))) seen = loops;
    auto& d = m.native_handle()->__data;
    std::printf("stuck after %6ld loops, %3ld handler runs: __lock %d  __owner %d  __count %u\n",
                loops.load(), handled.load(), d.__lock, d.__owner, d.__count);
    std::fflush(stdout);
    _exit(1);
}

int main() {
    sigset_t alarm_only;
    sigemptyset(&alarm_only);
    sigaddset(&alarm_only, SIGALRM);
    pthread_sigmask(SIG_BLOCK, &alarm_only, nullptr);
    std::thread(watch).detach();  // keeps SIGALRM blocked
    pthread_sigmask(SIG_UNBLOCK, &alarm_only, nullptr);

    signal(SIGALRM, on_alarm);
    itimerval every{{0, 20}, {0, 20}};
    setitimer(ITIMER_REAL, &every, nullptr);
    for (int i = 0; i < 500'000'000; ++i) {
        std::lock_guard<std::recursive_mutex> lk(m);
        ++loops;
    }
    std::puts("finished");
    _exit(0);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread alarm_lock.cpp -o alarm_lock
for i in $(seq 20); do ./alarm_lock; done
# -> stuck after    830 loops,   0 handler runs: __lock 2  __owner 0  __count 0
# -> stuck after   1273 loops,   2 handler runs: __lock 2  __owner 0  __count 0
# -> stuck after    855 loops,   2 handler runs: __lock 2  __owner 0  __count 0
# -> stuck after   1730 loops,   4 handler runs: __lock 2  __owner 0  __count 0
# -> stuck after   1638 loops,   3 handler runs: __lock 2  __owner 0  __count 0
# -> stuck after   1214 loops,   2 handler runs: __lock 2  __owner 0  __count 0
# -> stuck after    482 loops,   0 handler runs: __lock 2  __owner 0  __count 0
# -> stuck after   1205 loops,   2 handler runs: __lock 2  __owner 0  __count 0
# -> stuck after   2289 loops,   4 handler runs: __lock 2  __owner 0  __count 0
# -> stuck after    781 loops,   1 handler runs: __lock 2  __owner 0  __count 0
# -> stuck after   1353 loops,   2 handler runs: __lock 2  __owner 0  __count 0
# -> stuck after   4155 loops,   9 handler runs: __lock 2  __owner 0  __count 0
# -> stuck after    525 loops,   0 handler runs: __lock 2  __owner 0  __count 0
# -> stuck after    511 loops,   0 handler runs: __lock 2  __owner 0  __count 0
# -> stuck after    537 loops,   0 handler runs: __lock 2  __owner 0  __count 0
# -> stuck after    722 loops,   1 handler runs: __lock 2  __owner 0  __count 0
# -> stuck after   2284 loops,   4 handler runs: __lock 2  __owner 0  __count 0
# -> stuck after    512 loops,   0 handler runs: __lock 2  __owner 0  __count 0
# -> stuck after   2676 loops,   5 handler runs: __lock 2  __owner 0  __count 0
# -> stuck after   2163 loops,   2 handler runs: __lock 2  __owner 0  __count 0
```

</details>

- **Cả 20 lần chạy đều kẹt, sau 482 tới 4155 vòng.** Trước đó handler đã chạy xong 0 tới 9 lần, khi signal tới ở những chỗ khác.
- **Trạng thái lúc kẹt là của nhóm `EBUSY`.** `__owner` và `__count` là 0. `__lock` là 2 thay vì 1, vì `lock()` trong handler ghi 2 trước khi ngủ (mục 6.1). Handler chờ thread, còn thread chỉ chạy tiếp khi handler trả về.

POSIX cũng không cho lock trong handler. Bảng các hàm async-signal-safe không có hàm nào của mutex. Trong process nhiều thread, gọi một hàm của POSIX ngoài bảng đó từ handler là undefined behavior ([POSIX XSH 2.4.3](https://pubs.opengroup.org/onlinepubs/9799919799/functions/V2_chap02.html#tag_16_04_03)). `recursive_lock` ở mục 5.1 có cùng khoảng trống: `lock()` lấy `base` rồi mới ghi `owner`, `unlock()` xóa `owner` rồi mới unlock `base`. Thứ tự đó là bắt buộc (mục 5.3).

Có hai cách làm thay cho việc lock trong handler:

- **Handler chỉ đặt cờ.** Cờ là một `volatile std::sig_atomic_t` hoặc một biến atomic lock-free. Thread đọc cờ trong vòng lặp của nó, rồi làm phần việc cần lock ở ngoài handler.
- **Một thread nhận signal bằng `sigwait()`.** Signal đó phải bị chặn từ trước, bằng `pthread_sigmask()` ([`sigwait`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/sigwait.html)). Không có handler nào chạy, nên thread này lock được như các thread khác.

## 8. Unlock khi giữ nhiều cấp

`unlock()` chỉ bớt một cấp, và nó không cho biết mutex đã tự do hay chưa. Vì vậy, code unlock giữa chừng để thread khác vào được chỉ đúng khi đang ở cấp 1. Mục này xét hai chỗ như vậy: unlock quanh một việc chậm, và chờ condition variable.

### 8.1. Unlock một cấp trước việc chậm

Hàm `save()` trong chương trình dưới đây unlock trước một lần ghi chậm 50 ms rồi lock lại, để thread khác không phải chờ lần ghi đó. Chương trình đo thread khác chờ `lock()` bao lâu trong hai ca: `save()` được gọi trực tiếp, và `save()` được gọi từ `update()`, hàm đang giữ mutex. Script đi kèm in điều kiện đo, rồi ghim chương trình vào CPU 6 và CPU 10.

<details>
<summary>Code (slow_unlock.cpp)</summary>

```cpp
// save() unlocks its std::unique_lock around a slow write. How long does another
// thread wait for the mutex when save() is called directly, and through update()?
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread slow_unlock.cpp -o slow_unlock
//   taskset -c 6,10 ./slow_unlock
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

using namespace std::chrono_literals;

class store {
public:
    void save() {
        std::unique_lock<std::recursive_mutex> lk(mtx);
        int copy = data;
        lk.unlock();  // meant to free the mutex during the slow write
        slow_write(copy);
        lk.lock();
        if (data == copy) {
            dirty = false;
        }
    }

    void update(int value) {
        std::lock_guard<std::recursive_mutex> lk(mtx);
        data = value;
        dirty = true;
        save();
    }

    std::recursive_mutex mtx;
    std::atomic<bool> writing{false};
    unsigned count_in_write = 0;

private:
    void slow_write(int) {
        count_in_write = mtx.native_handle()->__data.__count;
        writing = true;
        std::this_thread::sleep_for(50ms);
    }

    int data = 0;
    bool dirty = false;
};

struct result {
    std::chrono::duration<double, std::micro> wait;
    unsigned count;
};

static result measure(bool nested) {
    store st;
    std::thread writer([&] { nested ? st.update(1) : st.save(); });
    while (!st.writing) {
    }
    auto start = std::chrono::steady_clock::now();
    st.mtx.lock();
    auto end = std::chrono::steady_clock::now();
    st.mtx.unlock();
    writer.join();
    return {end - start, st.count_in_write};
}

static void report(const char *name, bool nested, const char *unit, double us_per_unit) {
    const int runs = 21;
    std::vector<double> waits;
    printf("%s\n", name);
    for (int i = 1; i <= runs; ++i) {
        result r = measure(nested);
        waits.push_back(r.wait.count() / us_per_unit);
        printf("  run %2d: __count in slow write = %u, lock() took %.2f %s\n", i, r.count, waits.back(), unit);
    }
    std::sort(waits.begin(), waits.end());
    printf("  median %.2f %s, min %.2f, max %.2f\n", waits[runs / 2], unit, waits.front(), waits.back());
}

int main() {
    report("save() called directly", false, "us", 1);
    report("save() called by update()", true, "ms", 1000);
}
```

</details>

<details>
<summary>Code (run_slow.sh)</summary>

```bash
#!/bin/bash
# Prints the test conditions, then runs the program on CPUs 6 and 10.
for c in 6 10; do
    d=/sys/devices/system/cpu/cpu$c
    echo "cpu $c: SMT siblings $(cat $d/topology/thread_siblings_list), governor $(cat $d/cpufreq/scaling_governor)"
done
echo "load average: $(cut -d' ' -f1-3 /proc/loadavg)"
taskset -c 6,10 ./slow_unlock
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread slow_unlock.cpp -o slow_unlock
flock /tmp/lab.lock ./run_slow.sh
# -> cpu 6: SMT siblings 6-7, governor powersave
# -> cpu 10: SMT siblings 10-11, governor powersave
# -> load average: 5.18 5.19 4.99
# -> save() called directly
# ->   run  1: __count in slow write = 0, lock() took 0.24 us
# ->   run  2: __count in slow write = 0, lock() took 0.13 us
# ->   run  3: __count in slow write = 0, lock() took 0.13 us
# ->   run  4: __count in slow write = 0, lock() took 0.12 us
# ->   run  5: __count in slow write = 0, lock() took 0.10 us
# ->   run  6: __count in slow write = 0, lock() took 0.16 us
# ->   run  7: __count in slow write = 0, lock() took 0.12 us
# ->   run  8: __count in slow write = 0, lock() took 0.12 us
# ->   run  9: __count in slow write = 0, lock() took 0.12 us
# ->   run 10: __count in slow write = 0, lock() took 0.14 us
# ->   run 11: __count in slow write = 0, lock() took 0.14 us
# ->   run 12: __count in slow write = 0, lock() took 0.14 us
# ->   run 13: __count in slow write = 0, lock() took 0.13 us
# ->   run 14: __count in slow write = 0, lock() took 0.13 us
# ->   run 15: __count in slow write = 0, lock() took 0.07 us
# ->   run 16: __count in slow write = 0, lock() took 0.12 us
# ->   run 17: __count in slow write = 0, lock() took 0.15 us
# ->   run 18: __count in slow write = 0, lock() took 0.11 us
# ->   run 19: __count in slow write = 0, lock() took 0.10 us
# ->   run 20: __count in slow write = 0, lock() took 0.09 us
# ->   run 21: __count in slow write = 0, lock() took 0.12 us
# ->   median 0.12 us, min 0.07, max 0.24
# -> save() called by update()
# ->   run  1: __count in slow write = 1, lock() took 50.16 ms
# ->   run  2: __count in slow write = 1, lock() took 50.19 ms
# ->   run  3: __count in slow write = 1, lock() took 50.17 ms
# ->   run  4: __count in slow write = 1, lock() took 50.16 ms
# ->   run  5: __count in slow write = 1, lock() took 50.14 ms
# ->   run  6: __count in slow write = 1, lock() took 50.15 ms
# ->   run  7: __count in slow write = 1, lock() took 50.16 ms
# ->   run  8: __count in slow write = 1, lock() took 50.14 ms
# ->   run  9: __count in slow write = 1, lock() took 50.16 ms
# ->   run 10: __count in slow write = 1, lock() took 50.17 ms
# ->   run 11: __count in slow write = 1, lock() took 50.15 ms
# ->   run 12: __count in slow write = 1, lock() took 50.14 ms
# ->   run 13: __count in slow write = 1, lock() took 50.15 ms
# ->   run 14: __count in slow write = 1, lock() took 50.14 ms
# ->   run 15: __count in slow write = 1, lock() took 50.14 ms
# ->   run 16: __count in slow write = 1, lock() took 50.18 ms
# ->   run 17: __count in slow write = 1, lock() took 50.07 ms
# ->   run 18: __count in slow write = 1, lock() took 50.15 ms
# ->   run 19: __count in slow write = 1, lock() took 50.08 ms
# ->   run 20: __count in slow write = 1, lock() took 50.15 ms
# ->   run 21: __count in slow write = 1, lock() took 50.06 ms
# ->   median 50.15 ms, min 50.06, max 50.19
```

</details>

<div align="center">

| `save()` được gọi | `__count` trong lúc ghi | Thread khác chờ `lock()`, median (min-max) của 21 lần |
|:---|---:|---:|
| Trực tiếp | 0 | 0.12 µs (0.07-0.24) |
| Từ `update()` | 1 | 50.15 ms (50.06-50.19) |

</div>

Con số 0.12 µs gồm cả hai lần đọc đồng hồ và việc lấy cache line của mutex từ CPU kia. Vì vậy nó chỉ cho biết là thread không phải chờ. Giá của một cặp lock và unlock được đo ở mục 10.1.

- **Cùng một dòng `lk.unlock()` cho hai kết quả.** Gọi trực tiếp, `save()` giữ cấp 1, nên unlock đưa bộ đếm về 0. Gọi từ `update()`, nó giữ cấp 2, nên unlock chỉ đưa bộ đếm từ 2 về 1.
- **Thread khác phải chờ hết lần ghi chậm.** Mutex chỉ tự do khi `update()` trả về, tức sau 50 ms ngủ trong `save()`.
- **`save()` không biết điều đó.** `unique_lock::unlock()` gọi `unlock()` của mutex đúng một lần ([`bits/unique_lock.h`, dòng 188-198](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/unique_lock.h#L188-L198)). glibc trả 0 ngay khi bộ đếm còn khác 0 ([`pthread_mutex_unlock.c`, dòng 87-89](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L87-L89)). `std::recursive_mutex` cũng không có hàm nào cho biết đang ở cấp mấy ([[thread.mutex.recursive]](https://timsong-cpp.github.io/cppwp/n4861/thread.mutex.recursive)).

Quy tắc: chỉ unlock giữa chừng trong hàm ngoài cùng, hàm mà không ai gọi khi đang giữ mutex. SMC (SmartTouch Console), một thiết bị của MetaDefender Drive, làm như vậy với `setupMutex`. Mutex này giữ cho việc khởi tạo Secure Storage, vùng lưu file của thiết bị, không chạy cùng lúc với việc xóa dữ liệu ([`SecurityStorage.cpp`, dòng 2161-2197](code/mdd/smc/SecurityStorage.cpp#L2161-L2197)):

```cpp
bool CleanDirtyStorage(bool* filesDeleted) {
...
    std::unique_lock setupLock(setupMutex);
...
        if (!SecurityStorageGlobal::isInitialized) {
            alwaysLogAsError("security storage not inited, setup again", 0, {});
            SetupSecurityStorage( SecurityStorageGlobal::message );
...
    setupLock.unlock();
...
    return StartSecurityStorage();
}
```

- **Mutex phải đệ quy vì có lần gọi lồng nhau.** `SetupSecurityStorage()` tự lock `setupMutex` ([dòng 1749-1750](code/mdd/smc/SecurityStorage.cpp#L1749-L1750)), và ở đây nó được gọi khi `CleanDirtyStorage()` đang giữ mutex đó.
- **`setupLock.unlock()` đưa bộ đếm về 0.** Cấp mà `SetupSecurityStorage()` lấy đã được unlock khi hàm này trả về. Sau đó, `StartSecurityStorage()` có thể phải chờ một lần khởi tạo ở thread khác ([dòng 1853-1861](code/mdd/smc/SecurityStorage.cpp#L1853-L1861)). Lần khởi tạo đó cần lock `setupMutex`. Nếu `CleanDirtyStorage()` còn giữ mutex, hai thread chờ nhau.
- **`CleanDirtyStorage()` là hàm ngoài cùng.** `setupMutex` nằm trong unnamed namespace ([dòng 1735-1737](code/mdd/smc/SecurityStorage.cpp#L1735-L1737)), nên chỉ file này lock được nó. Ba hàm lock nó là `SetupSecurityStorage()`, `CleanDirtyStorage()` và `WipeStorage()`, và không hàm nào trong số đó gọi `CleanDirtyStorage()`.

### 8.2. Condition variable

`wait()` của condition variable phải unlock mutex trong lúc ngủ, để thread báo hiệu lock được và đổi điều kiện (mục 2.2 của [condition_variable.md](../../../condition_variable/condition_variable.md)). Với mutex đệ quy, lần unlock đó cũng chỉ bớt một cấp.

Chương trình dưới đây cho một thread chờ khi đang giữ một cấp hoặc hai cấp, rồi cho thread thứ hai lock mutex để đặt cờ và báo hiệu. Nó thử hai API nhận mutex đệ quy: `std::condition_variable_any` và `pthread_cond_wait()`. Nếu sau 1 giây chưa xong, nó in chủ, bộ đếm và chỗ ngủ của từng thread, rồi thoát với mã 3. Script đi kèm chạy mỗi ca 20 lần.

<details>
<summary>Code (cv_depth.cpp)</summary>

```cpp
// A thread holds a recursive mutex at level 1 or 2 and waits on a condition
// variable. Can the notifier lock the mutex to set the flag?
// Usage: ./cv_depth any|posix 1|2. Exit status 0: the waiter woke up,
// 3: nothing moved for 1 second.
// Build:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread cv_depth.cpp -o cv_depth
// With -DUSE_CONDITION_VARIABLE it does not compile.
#include <pthread.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>

static std::recursive_mutex mtx;
#ifdef USE_CONDITION_VARIABLE
static std::condition_variable cv;
#else
static std::condition_variable_any cv;
#endif
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static bool done = false;
static std::atomic<int> waiter_tid{0};
static std::atomic<int> notifier_tid{0};
static std::atomic<bool> finished{false};

static unsigned level() { return mtx.native_handle()->__data.__count; }

static void wait_done(bool posix) {
    std::unique_lock<std::recursive_mutex> lk(mtx);
    printf("waiter: calls wait at __count = %u\n", level());
    waiter_tid = gettid();
    if (posix) {
        while (!done) {
            pthread_cond_wait(&cond, mtx.native_handle());
        }
    } else {
        cv.wait(lk, [] { return done; });
    }
    printf("waiter: wait returned, __count = %u\n", level());
}

static void outer(bool posix) {
    std::unique_lock<std::recursive_mutex> lk(mtx);
    wait_done(posix);
}

static void notify(bool posix) {
    notifier_tid = gettid();
    {
        std::unique_lock<std::recursive_mutex> lk(mtx);
        done = true;
    }
    posix ? (void)pthread_cond_signal(&cond) : cv.notify_one();
}

static bool inside(unsigned long addr, const void *obj, size_t size) {
    unsigned long begin = reinterpret_cast<unsigned long>(obj);
    return addr >= begin && addr < begin + size;
}

// Prints the scheduler state of a thread and the object whose futex it sleeps on.
static void print_thread(const char *name, int tid) {
    std::string dir = "/proc/self/task/" + std::to_string(tid);
    char state = '?';
    long nr = -1;
    unsigned long addr = 0;
    if (FILE *f = fopen((dir + "/stat").c_str(), "r")) {
        if (fscanf(f, "%*d (%*[^)]) %c", &state) != 1) state = '?';
        fclose(f);
    }
    if (FILE *f = fopen((dir + "/syscall").c_str(), "r")) {
        if (fscanf(f, "%ld %lx", &nr, &addr) != 2) nr = -1;
        fclose(f);
    }
    const char *object = inside(addr, &mtx, sizeof mtx) ? "the mutex"
        : inside(addr, &cv, sizeof cv) || inside(addr, &cond, sizeof cond) ? "the condition variable"
        : "something else";
    printf("%s: state %c, syscall %ld on %s\n", name, state, nr, object);
}

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    bool posix = std::string(argv[1]) == "posix";
    bool nested = std::string(argv[2]) == "2";
    std::thread waiter([=] {
        nested ? outer(posix) : wait_done(posix);
        finished = true;
    });
    while (waiter_tid == 0) std::this_thread::yield();
    std::thread notifier(notify, posix);
    for (int i = 0; i < 100 && !finished; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (finished) {
        waiter.join();
        notifier.join();
        return 0;
    }
    int owner = mtx.native_handle()->__data.__owner;
    printf("stuck for 1 s: __owner = %d, __count = %u\n", owner, level());
    printf("waiter tid = %d, notifier tid = %d, owner is the %s\n", waiter_tid.load(), notifier_tid.load(),
           owner == waiter_tid ? "waiter" : owner == notifier_tid ? "notifier" : "other");
    print_thread("waiter", waiter_tid);
    print_thread("notifier", notifier_tid);
    fflush(stdout);
    _exit(3);
}
```

</details>

<details>
<summary>Code (run_cv.sh)</summary>

```bash
#!/bin/bash
# Runs every case 20 times. Prints the exit statuses, then counts equal lines
# of all 20 outputs (thread ids replaced by TID).
for kind in any posix; do
    for level in 1 2; do
        : > cv_all.txt
        codes=""
        for i in $(seq 20); do
            timeout 10 ./cv_depth $kind $level >> cv_all.txt
            codes="$codes $?"
        done
        echo "$kind, level $level: exit status$codes"
        sed -E 's/(owner|tid) = [0-9]+/\1 = TID/g' cv_all.txt | sort | uniq -c
    done
done
```

</details>

<details>
<summary>Output</summary>

```bash
LC_ALL=C g++ -std=c++17 -DUSE_CONDITION_VARIABLE -fsyntax-only cv_depth.cpp 2>&1 | grep -m1 error
# -> cv_depth.cpp:43:16: error: no matching function for call to 'std::condition_variable::wait(std::unique_lock<std::recursive_mutex>&, wait_done(bool)::<lambda()>)'
g++ -std=c++17 -O2 -Wall -Wextra -pthread cv_depth.cpp -o cv_depth
./cv_depth any 1; echo "exit status $?"
# -> waiter: calls wait at __count = 1
# -> waiter: wait returned, __count = 1
# -> exit status 0
./cv_depth any 2; echo "exit status $?"
# -> waiter: calls wait at __count = 2
# -> stuck for 1 s: __owner = 345614, __count = 1
# -> waiter tid = 345614, notifier tid = 345615, owner is the waiter
# -> waiter: state S, syscall 202 on the condition variable
# -> notifier: state S, syscall 202 on the mutex
# -> exit status 3
./cv_depth posix 2; echo "exit status $?"
# -> waiter: calls wait at __count = 2
# -> stuck for 1 s: __owner = 345778, __count = 1
# -> waiter tid = 345778, notifier tid = 345779, owner is the waiter
# -> waiter: state S, syscall 202 on the condition variable
# -> notifier: state S, syscall 202 on the mutex
# -> exit status 3
./run_cv.sh
# -> any, level 1: exit status 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0
# ->      20 waiter: calls wait at __count = 1
# ->      20 waiter: wait returned, __count = 1
# -> any, level 2: exit status 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3
# ->      20 notifier: state S, syscall 202 on the mutex
# ->      20 stuck for 1 s: __owner = TID, __count = 1
# ->      20 waiter: calls wait at __count = 2
# ->      20 waiter: state S, syscall 202 on the condition variable
# ->      20 waiter tid = TID, notifier tid = TID, owner is the waiter
# -> posix, level 1: exit status 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0
# ->      20 waiter: calls wait at __count = 1
# ->      20 waiter: wait returned, __count = 1
# -> posix, level 2: exit status 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3 3
# ->      20 notifier: state S, syscall 202 on the mutex
# ->      20 stuck for 1 s: __owner = TID, __count = 1
# ->      20 waiter: calls wait at __count = 2
# ->      20 waiter: state S, syscall 202 on the condition variable
# ->      20 waiter tid = TID, notifier tid = TID, owner is the waiter
```

</details>

`std::condition_variable` thì không compile được với mutex đệ quy, như dòng lỗi đầu Output. `wait()` của nó chỉ nhận `std::unique_lock<std::mutex>` ([`std/condition_variable`, dòng 95-104](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L95-L104)). Hai API kia compile được, và kết quả chỉ phụ thuộc số cấp:

<div align="center">

| API | Chờ ở cấp 1 | Chờ ở cấp 2 |
|:---|:---|:---|
| `std::condition_variable_any` | Xong, 20 trên 20 lần | Treo, 20 trên 20 lần |
| `pthread_cond_wait()` | Xong, 20 trên 20 lần | Treo, 20 trên 20 lần |

</div>

Ở cấp 2, hai thread chờ nhau, tức deadlock:

<div align="center">

| Bước | Thread chờ | Thread báo hiệu | `__count` |
|---:|:---|:---|---:|
| 1 | Giữ hai cấp, gọi `wait()` | | 2 |
| 2 | `wait()` unlock một lần, rồi ngủ trên condition variable | | 1 |
| 3 | Vẫn là chủ | Gọi `lock()` để đặt cờ, ngủ trên mutex | 1 |
| 4 | Chờ cờ | Chờ mutex | 1 |

</div>

Output in đúng trạng thái ở bước 4: `__owner` là thread chờ, `__count` là 1, một thread ngủ trên condition variable và một thread ngủ trên mutex.

- **glibc chỉ unlock một cấp.** `pthread_cond_wait()` gọi hàm unlock của mutex đúng một lần. Hàm đó bớt một cấp và trả 0, nên `pthread_cond_wait()` ngủ như thể mutex đã tự do ([`pthread_cond_wait.c`, dòng 412-425](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L412-L425)). Khi thức dậy, nó lock lại một cấp ([dòng 607](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L607)).
- **`condition_variable_any` cũng vậy.** `wait()` của libstdc++ gọi `unlock()` một lần trước khi ngủ và `lock()` một lần khi xong ([`std/condition_variable`, dòng 252-273](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L252-L273), [dòng 303-314](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L303-L314)).
- **Đây là quy tắc của POSIX, không phải của riêng glibc.** Với mutex đệ quy, các hàm wait *"do not release and re-acquire the mutex if it has a lock count greater than one"* ([POSIX XBD 4.15.2](https://pubs.opengroup.org/onlinepubs/9799919799/basedefs/V1_chap04.html#tag_04_15_02)). Phần giải thích của POSIX viết mạnh hơn: *"Never use a recursive mutex with condition variables"*, rồi cho phép một ca: chương trình không bao giờ lock chồng mutex đó ([POSIX XRAT B.2.9](https://pubs.opengroup.org/onlinepubs/9799919799/xrat/V4_xsh_chap01.html#tag_22_02_09_08)).

Vì vậy mutex đi với condition variable nên là `std::mutex`. Buộc phải dùng mutex đệ quy thì chỉ gọi `wait()` khi chắc chắn đang ở cấp 1.

### 8.3. Unlock hết các cấp

Cách khác là cho `wait()` unlock hết các cấp rồi lock lại đủ số đó. `std::recursive_mutex` không cho làm vậy, vì nó không cho biết đang ở cấp mấy. `recursive_lock` ở mục 5.1 thì làm được, bằng `unlock_all()` và `lock_levels()`.

Trong chương trình dưới đây, `run_once()`, `take_job()` và `wait_for_job()` gọi nhau, mỗi hàm lock thêm một cấp. Hàm trong cùng gọi `wait()` khi đang ở cấp 3, qua một adapter nhỏ dùng hai hàm trên.

<details>
<summary>Code (full_unlock.cpp)</summary>

```cpp
// An adapter gives up every level of a recursive lock during a wait. The wait
// works at level 3, but the outermost function loses what it had checked.
// Build and run (recursive_lock.hpp is in the same directory):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread full_unlock.cpp -o full_unlock
//   ./full_unlock
#include <condition_variable>
#include <cstdio>
#include <deque>
#include <future>
#include <mutex>
#include <thread>

#include "recursive_lock.hpp"

using guard = std::lock_guard<recursive_lock>;

// What condition_variable_any needs: unlock() and lock(), here for all levels.
struct all_levels {
    recursive_lock &lk;
    unsigned levels = 0;

    void unlock() { levels = lk.unlock_all(); }
    void lock() { lk.lock_levels(levels); }
};

class job_queue {
public:
    void push_two() {
        guard g(lk);
        jobs.push_back(1);
        jobs.push_back(2);
        printf("producer: locked the queue, size() = %zu\n", size());
        ready.notify_one();
    }

    std::size_t size() {
        guard g(lk);
        return jobs.size();
    }

    void run_once() {
        guard g(lk);  // level 1, held until this function returns
        std::size_t before = size();
        printf("run_once: size() = %zu before take_job()\n", before);
        int job = take_job();
        printf("run_once: got job %d, size() = %zu after take_job()\n", job, size());
        printf("at level 1, another thread can lock: %s\n", other_can_lock());
    }

    // Asks a new thread to try the lock once.
    const char *other_can_lock() {
        auto attempt = [this] {
            bool ok = lk.try_lock();
            if (ok) lk.unlock();
            return ok;
        };
        return std::async(std::launch::async, attempt).get() ? "yes" : "no";
    }

    std::promise<void> waiting;

private:
    int take_job() {
        guard g(lk);  // level 2
        wait_for_job();
        printf("at level 2, another thread can lock: %s\n", other_can_lock());
        int job = jobs.front();
        jobs.pop_front();
        return job;
    }

    void wait_for_job() {
        guard g(lk);  // level 3
        all_levels all{lk};
        waiting.set_value();  // the producer starts now and blocks in push_two()
        ready.wait(all, [this] { return !jobs.empty(); });
        printf("wait_for_job: wait() gave up and took back %u levels\n", all.levels);
        printf("at level 3, another thread can lock: %s\n", other_can_lock());
    }

    recursive_lock lk;
    std::condition_variable_any ready;
    std::deque<int> jobs;
};

int main() {
    job_queue queue;
    std::thread producer([&] {
        queue.waiting.get_future().wait();
        queue.push_two();
    });
    queue.run_once();
    producer.join();
    printf("at level 0, another thread can lock: %s\n", queue.other_can_lock());
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread full_unlock.cpp -o full_unlock
./full_unlock
# -> run_once: size() = 0 before take_job()
# -> producer: locked the queue, size() = 2
# -> wait_for_job: wait() gave up and took back 3 levels
# -> at level 3, another thread can lock: no
# -> at level 2, another thread can lock: no
# -> run_once: got job 1, size() = 1 after take_job()
# -> at level 1, another thread can lock: no
# -> at level 0, another thread can lock: yes
for i in $(seq 20); do timeout 10 ./full_unlock | md5sum; done | sort | uniq -c
# ->      20 93b4e875693d68d3afcf74027d09338e  -
g++ -std=c++17 -O2 -Wall -Wextra -pthread -g -fsanitize=thread ./full_unlock.cpp -o full_unlock_tsan
for i in $(seq 20); do timeout 20 setarch -R ./full_unlock_tsan > /dev/null 2> tsan.txt; echo "exit status $?, $(grep -c WARNING tsan.txt) warnings"; done | sort | uniq -c
# ->      20 exit status 0, 0 warnings
```

</details>

- **Thread khác vào được trong lúc chờ.** `producer: locked the queue` xuất hiện trước khi `wait()` xong, dù waiter đang ở cấp 3. Adapter đã unlock cả 3 cấp.
- **Sau `wait()`, waiter giữ lại đúng 3 cấp.** Thread khác thử `try_lock()` sau mỗi lần waiter bớt một cấp. Nó nhận `no` ở cấp 3, 2, 1 và `yes` ở cấp 0.
- **Hàm ngoài cùng mất điều nó vừa kiểm.** `run_once()` đọc `size()` là 0, rồi 1 ở lần đọc sau, dù trong code nó giữ mutex suốt thời gian đó. Lời gọi `wait()` ở hàm trong cùng đã unlock cả cấp của nó.

Output giống nhau ở cả 20 lần chạy, và TSan không báo gì ở 20 lần chạy khác.

Python và Java chọn cách này làm mặc định. `Condition.wait()` của Python lưu số cấp của `RLock`, unlock hết, rồi khôi phục khi thức dậy ([`threading.py`, dòng 352-365](https://github.com/python/cpython/blob/v3.14.8/Lib/threading.py#L352-L365), [`_threadmodule.c`, dòng 1149-1165](https://github.com/python/cpython/blob/v3.14.8/Modules/_threadmodule.c#L1149-L1165)). Trong Java, `wait()` thực hiện $n$ lần unlock rồi $n$ lần lock, với $n$ là số cấp thread đang giữ ([JLS 21, mục 17.2.1](https://docs.oracle.com/javase/specs/jls/se21/html/jls-17.html#jls-17.2.1)). C++ và POSIX chỉ unlock một cấp.

Mỗi cách có một điều phải nhớ. Unlock một cấp thì không được chờ khi đang giữ nhiều cấp. Unlock hết thì dữ liệu phải hợp lệ trước khi chờ, vì thread khác sẽ thấy nó. Mọi hàm ở ngoài cũng phải đọc lại dữ liệu sau lời gọi, như `run_once()` ở trên.

## 9. Nhiều mutex

Mutex đệ quy chỉ bỏ được một loại deadlock: thread chờ chính nó. Khi có từ hai mutex trở lên, nó còn làm hai việc khó thấy: che một thứ tự khóa ngược, và làm `std::lock` không lùi được khi thread đã giữ sẵn một trong các mutex.

### 9.1. Thứ tự khóa bị ẩn

Hai thread lock hai mutex theo hai thứ tự ngược nhau thì có thể deadlock (mục 5 của [mutex.md](../../mutex.md)). Với `std::mutex` trên glibc, code gọi ngược lại một object đang bị lock thì treo ngay ở lần gọi đầu, nên người viết phải sửa. Với mutex đệ quy, code đó chạy được, và thứ tự ngược nằm lại trong chương trình.

Trong chương trình dưới đây, một hàng đợi in và một log có hai mutex riêng. `submit()` lock `queue` rồi gọi `write()` của log. `write()` lock `log`, rồi gọi ngược lại `size()` để lấy độ dài hàng đợi, và `size()` lock `queue` lần nữa. Hình dưới đây vẽ hai tình huống của code đó:

<p align="center">
  <img src="images/lock_order.svg" alt="Bên trái, một thread lock queue, log, rồi queue lần nữa ở cấp 2 và chạy được. Bên phải, thread A giữ queue và chờ log, thread B giữ log và chờ queue">
</p>

Chương trình có sáu chế độ. Hai chế độ `seq` và `mix` dành cho TSan, ở phần sau. Khi không lần gọi nào xong trong 1 giây, nó in chủ của từng mutex và mutex mà từng thread đang chờ.

<details>
<summary>Code</summary>

```cpp
// A print queue and its log call each other, each with its own mutex.
// submit() locks queue -> log -> queue again. write() locks log -> queue.
//   g++ -std=c++17 -O2 -g -Wall -Wextra -pthread ./hidden_order.cpp -o hidden_order
//   ./hidden_order once|one|two|seq|mix|fixed
//   once : std::mutex, one call of submit()
//   one  : std::recursive_mutex, one thread calls submit()
//   two  : std::recursive_mutex, one thread calls submit(), one calls write()
//   seq  : like two, but the first thread ends before the second one starts
//   mix  : std::recursive_mutex, one thread calls submit() and then write()
//   fixed: std::mutex, two threads, the log gets the queue length as an argument
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>

constexpr long rounds = 100000;

template <class M> struct spooler;

template <class M> struct job_log {
    M m;
    spooler<M>* queue = nullptr;
    char line[64];

    void write(const char* text);  // asks the queue for its length
    void write(const char* text, size_t len) {
        std::lock_guard<M> g(m);
        std::snprintf(line, sizeof line, "%s, %zu queued", text, len);
    }
};

template <class M> struct spooler {
    M m;
    job_log<M>* log = nullptr;
    std::deque<long> jobs;

    size_t size() {
        std::lock_guard<M> g(m);
        return jobs.size();
    }
    void submit(long id) {
        std::lock_guard<M> g(m);
        jobs.push_back(id);
        log->write("submit");
    }
    void submit_fixed(long id) {
        std::lock_guard<M> g(m);
        jobs.push_back(id);
        log->write("submit", jobs.size());
    }
};

template <class M> void job_log<M>::write(const char* text) {
    std::lock_guard<M> g(m);
    std::snprintf(line, sizeof line, "%s, %zu queued", text, queue->size());
}

const char* names[] = {"submit", "write"};
std::atomic<int> tids[2];
std::atomic<long> done[2];

template <class F> void loop(int me, F call) {
    tids[me] = gettid();
    for (long r = 0; r < rounds; ++r) {
        call(r);
        ++done[me];
    }
}

// Owner and count, from the fields of the glibc mutex.
template <class M> std::string holder(M& m) {
    auto& d = m.native_handle()->__data;
    std::string who = d.__owner == tids[0] ? names[0] : d.__owner == tids[1] ? names[1] : "nobody";
    return "owner " + who + " count " + std::to_string(d.__count);
}

// The kernel shows the futex address a sleeping thread waits on.
template <class M> const char* waits_for(int me, M& queue, M& log) {
    char file[64];
    std::snprintf(file, sizeof file, "/proc/self/task/%d/syscall", tids[me].load());
    long nr = -1;
    unsigned long addr = 0;
    if (FILE* f = std::fopen(file, "r")) {
        if (std::fscanf(f, "%ld %lx", &nr, &addr) != 2) nr = -1;
        std::fclose(f);
    }
    if (nr != 202) return "no futex";  // 202 is futex on x86-64
    if (addr == (unsigned long)queue.native_handle()) return "queue";
    return addr == (unsigned long)log.native_handle() ? "log" : "other";
}

// Ends the process when no call finished for one second.
template <class M> void watch(M& queue, M& log) {
    long last = -1;
    for (int still = 0; still < 10;) {
        long now = done[0] + done[1];
        if (now == 2 * rounds) return;
        still = now == last ? still + 1 : 0;
        last = now;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    std::printf("deadlock: submit call %ld, write call %ld | queue %s | log %s"
                " | submit waits %s, write waits %s\n",
                done[0] + 1, done[1] + 1, holder(queue).c_str(), holder(log).c_str(),
                waits_for(0, queue, log), waits_for(1, queue, log));
    std::fflush(stdout);
    std::_Exit(1);
}

int main(int argc, char** argv) {
    std::string mode = argc > 1 ? argv[1] : "";
    spooler<std::mutex> q1;
    job_log<std::mutex> l1;
    q1.log = &l1;
    l1.queue = &q1;
    spooler<std::recursive_mutex> q2;
    job_log<std::recursive_mutex> l2;
    q2.log = &l2;
    l2.queue = &q2;
    std::thread a, b;

    if (mode == "once") {
        std::puts("submit call 1 starts");
        std::fflush(stdout);
        q1.submit(1);
        std::puts("submit call 1 returned");
        return 0;
    }
    if (mode == "one") {
        loop(0, [&](long r) { q2.submit(r); });
    } else if (mode == "mix") {
        loop(0, [&](long r) { q2.submit(r); });
        loop(1, [&](long) { l2.write("status"); });
    } else if (mode == "two" || mode == "seq") {
        a = std::thread([&] { loop(0, [&](long r) { q2.submit(r); }); });
        if (mode == "seq") a.join();
        b = std::thread([&] { loop(1, [&](long) { l2.write("status"); }); });
        if (mode == "two") watch(q2.m, l2.m);
    } else if (mode == "fixed") {
        a = std::thread([&] { loop(0, [&](long r) { q1.submit_fixed(r); }); });
        b = std::thread([&] { loop(1, [&](long) { l1.write("status", q1.size()); }); });
        watch(q1.m, l1.m);
    } else {
        return 2;
    }
    if (a.joinable()) a.join();
    if (b.joinable()) b.join();
    std::printf("finished: submit calls %ld, write calls %ld\n", done[0].load(), done[1].load());
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -g -Wall -Wextra -pthread ./hidden_order.cpp -o hidden_order
timeout 3 ./hidden_order once; echo "exit $?"
# -> submit call 1 starts
# -> exit 124
./hidden_order one
# -> finished: submit calls 100000, write calls 0
for i in $(seq 20); do taskset -c 6,10 ./hidden_order two; done > two.txt; cat two.txt
# -> deadlock: submit call 61, write call 2 | queue owner submit count 1 | log owner write count 1 | submit waits log, write waits queue
# -> deadlock: submit call 26, write call 1 | queue owner submit count 1 | log owner write count 1 | submit waits log, write waits queue
# -> deadlock: submit call 1, write call 311 | queue owner submit count 1 | log owner write count 1 | submit waits log, write waits queue
# -> deadlock: submit call 15, write call 1 | queue owner submit count 1 | log owner write count 1 | submit waits log, write waits queue
# -> deadlock: submit call 44, write call 1 | queue owner submit count 1 | log owner write count 1 | submit waits log, write waits queue
# -> deadlock: submit call 46, write call 1 | queue owner submit count 1 | log owner write count 1 | submit waits log, write waits queue
# -> deadlock: submit call 745, write call 2 | queue owner submit count 1 | log owner write count 1 | submit waits log, write waits queue
# -> deadlock: submit call 1, write call 164 | queue owner submit count 1 | log owner write count 1 | submit waits log, write waits queue
# -> deadlock: submit call 12, write call 1 | queue owner submit count 1 | log owner write count 1 | submit waits log, write waits queue
# -> deadlock: submit call 43, write call 1 | queue owner submit count 1 | log owner write count 1 | submit waits log, write waits queue
# -> deadlock: submit call 29, write call 2 | queue owner submit count 1 | log owner write count 1 | submit waits log, write waits queue
# -> deadlock: submit call 52, write call 1 | queue owner submit count 1 | log owner write count 1 | submit waits log, write waits queue
# -> deadlock: submit call 47, write call 1 | queue owner submit count 1 | log owner write count 1 | submit waits log, write waits queue
# -> deadlock: submit call 32, write call 2 | queue owner submit count 1 | log owner write count 1 | submit waits log, write waits queue
# -> deadlock: submit call 28, write call 1 | queue owner submit count 1 | log owner write count 1 | submit waits log, write waits queue
# -> deadlock: submit call 3617, write call 1 | queue owner submit count 1 | log owner write count 1 | submit waits log, write waits queue
# -> deadlock: submit call 20546, write call 1 | queue owner submit count 1 | log owner write count 1 | submit waits log, write waits queue
# -> deadlock: submit call 25, write call 1 | queue owner submit count 1 | log owner write count 1 | submit waits log, write waits queue
# -> deadlock: submit call 2, write call 1 | queue owner submit count 1 | log owner write count 1 | submit waits log, write waits queue
# -> deadlock: submit call 49, write call 1 | queue owner submit count 1 | log owner write count 1 | submit waits log, write waits queue
cut -d: -f1 two.txt | sort | uniq -c
# ->      20 deadlock
for i in $(seq 20); do taskset -c 6,10 ./hidden_order fixed; done | sort | uniq -c
# ->      20 finished: submit calls 100000, write calls 100000
```

</details>

<div align="center">

| Chế độ | Loại mutex | Việc chạy | Kết quả |
|:---|:---|:---|:---|
| `once` | `std::mutex` | Một lần `submit()` | Treo, `timeout` trả 124 |
| `one` | Đệ quy | Một thread, 100000 lần `submit()` | Xong |
| `two` | Đệ quy | Hai thread, một gọi `submit()`, một gọi `write()` | Deadlock, 20 trên 20 lần |
| `fixed` | `std::mutex` | Hai thread, log nhận độ dài qua tham số | Xong, 20 trên 20 lần |

</div>

- **`std::mutex` báo lỗi ngay ở lần gọi đầu.** Chế độ `once` in `submit call 1 starts` rồi treo, dù chỉ có một thread.
- **Mutex đệ quy che cùng lỗi đó.** Chế độ `one` chạy đủ 100000 lần. Test chỉ có một thread sẽ không thấy gì.
- **Thêm thread thứ hai thì deadlock.** Cả 20 lần có cùng trạng thái: thread chạy `submit()` giữ `queue` và chờ `log`, thread chạy `write()` giữ `log` và chờ `queue`. Mutex đệ quy không giúp được, vì mỗi thread chờ mutex mà thread kia là chủ.
- **Thời điểm kẹt không đoán trước được.** `submit()` kẹt sớm nhất ở lần gọi 1, muộn nhất ở lần gọi 20546.
- **Cách sửa là bỏ lời gọi ngược.** `submit_fixed()` đưa `jobs.size()` cho `write()` làm tham số. Log không lock `queue` nữa, chỉ còn một thứ tự, nên `std::mutex` là đủ.

TSan tìm được thứ tự ngược mà không cần deadlock xảy ra thật. Lab dưới đây build lại chương trình trên với TSan. Chế độ `seq` chạy xong thread thứ nhất rồi mới tạo thread thứ hai. Chế độ `mix` chỉ có một thread, gọi hết `submit()` rồi gọi `write()`. Cả hai chế độ vì vậy không thể deadlock.

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -g -Wall -Wextra -fsanitize=thread -pthread ./hidden_order.cpp -o hidden_order_tsan
taskset -c 6,10 setarch -R ./hidden_order_tsan seq 2>&1 | grep -E "WARNING|Cycle|acquired here|hidden_order.cpp|finished:"
# -> WARNING: ThreadSanitizer: lock-order-inversion (potential deadlock) (pid=383144)
# ->   Cycle in lock order graph: M10 (0x7fffffffd420) => M11 (0x7fffffffd330) => M10
# ->   Mutex M11 acquired here while holding mutex M10 in thread T1:
# ->     #5 job_log<std::recursive_mutex>::write(char const*) hidden_order.cpp:59 (hidden_order_tsan+0x40d9)
# ->     #6 spooler<std::recursive_mutex>::submit(long) hidden_order.cpp:49 (hidden_order_tsan+0x3b2d)
# ->     #7 operator() hidden_order.cpp:140 (hidden_order_tsan+0x3b2d)
# ->     #8 loop<main(int, char**)::<lambda()>::<lambda(long int)> > hidden_order.cpp:70 (hidden_order_tsan+0x3b2d)
# ->     #9 operator() hidden_order.cpp:140 (hidden_order_tsan+0x3b2d)
# ->   Mutex M10 acquired here while holding mutex M11 in thread T2:
# ->     #5 spooler<std::recursive_mutex>::size() hidden_order.cpp:43 (hidden_order_tsan+0x40f8)
# ->     #6 job_log<std::recursive_mutex>::write(char const*) hidden_order.cpp:60 (hidden_order_tsan+0x40f8)
# ->     #7 operator() hidden_order.cpp:142 (hidden_order_tsan+0x37e2)
# ->     #8 loop<main(int, char**)::<lambda()>::<lambda(long int)> > hidden_order.cpp:70 (hidden_order_tsan+0x37e2)
# ->     #9 operator() hidden_order.cpp:142 (hidden_order_tsan+0x37e2)
# -> finished: submit calls 100000, write calls 100000
for i in $(seq 20); do taskset -c 6,10 setarch -R ./hidden_order_tsan seq 2>&1 | grep -c WARNING; done | sort | uniq -c
# ->      20 1
for i in $(seq 20); do taskset -c 6,10 setarch -R ./hidden_order_tsan mix 2>&1 | grep -c WARNING; done | sort | uniq -c
# ->      20 1
for i in $(seq 20); do taskset -c 6,10 setarch -R ./hidden_order_tsan one 2>&1; done | sort | uniq -c
# ->      20 finished: submit calls 100000, write calls 0
for i in $(seq 20); do taskset -c 6,10 setarch -R ./hidden_order_tsan fixed 2>&1; done | sort | uniq -c
# ->      20 finished: submit calls 100000, write calls 100000
```

</details>

- **TSan báo `lock-order-inversion` ở cả hai chế độ, 20 trên 20 lần.** `M10` là `queue`, `M11` là `log`. `submit()` tạo cạnh `queue` tới `log`, `write()` gọi từ ngoài tạo cạnh `log` tới `queue`, và hai cạnh khép thành vòng.
- **Riêng việc lock lại thì TSan không báo.** Chế độ `one` không có cảnh báo nào. Khi thread đã là chủ, TSan bỏ qua bước kiểm thứ tự ([`tsan_rtl_mutex.cpp`, dòng 147-154](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/tsan/tsan_rtl_mutex.cpp#L147-L154)).
- **Test phải chạy cả hai đường gọi.** Test chỉ gọi `submit()` thì TSan không báo gì, như ở chế độ `one`, dù code có lời gọi ngược.

### 9.2. `std::lock` khi đã giữ một mutex

`std::lock(a, b)` tránh deadlock bằng cách lùi: không lấy đủ các mutex thì nó unlock những mutex vừa lấy, rồi thử lại. Với mutex đệ quy, unlock chỉ bớt cấp mà nó vừa lấy. Thread đã giữ sẵn một cấp từ trước thì sau khi lùi, mutex vẫn có chủ, và thread kia không lấy được.

Chương trình dưới đây in từng lời gọi bên trong `std::lock`, cùng bộ đếm của `a` và `b` sau lời gọi đó. Thread T1 giữ sẵn `a` rồi gọi `std::lock(a, b)`. Thread T2 giữ sẵn `b` rồi gọi `std::lock(b, a)`. Chế độ `std` dùng `std::lock` của GCC 11.4 ([`std/mutex`, dòng 589-606](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L589-L606)). Chế độ `rotate` dùng vòng lặp mà `std::lock` có từ GCC 12 ([`std/mutex` của GCC 12.1, dòng 657-671](https://github.com/gcc-mirror/gcc/blob/releases/gcc-12.1.0/libstdc++-v3/include/std/mutex#L657-L671)).

<details>
<summary>Code</summary>

```cpp
// Prints each call that std::lock makes when T1 already holds a and T2 holds b.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread lock_steps.cpp -o lock_steps
//   ./lock_steps std|rotate
//   std   : std::lock of this compiler
//   rotate: the loop that std::lock has since GCC 12
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>

std::mutex turn;  // one step at a time, so the counts on a line are exact
int step = 0;
thread_local const char* self = "";

struct traced_mutex {
    char name;
    std::recursive_mutex m;

    void lock();
    bool try_lock();
    void unlock();
};

traced_mutex a{'a', {}}, b{'b', {}};

void show(const char* call, char name, const char* result) {
    std::printf("%2d %s %c.%-10s %-6s a=%u b=%u\n", ++step, self, name, call, result,
                a.m.native_handle()->__data.__count, b.m.native_handle()->__data.__count);
    std::fflush(stdout);
    if (step == 16) std::_Exit(0);
}

void pause_step() { std::this_thread::sleep_for(std::chrono::milliseconds(10)); }

void traced_mutex::lock() {
    pause_step();
    {
        std::lock_guard<std::mutex> g(turn);
        bool ok = m.try_lock();
        show("lock()", name, ok ? "ok" : "waits");
        if (ok) return;
    }
    m.lock();
}

bool traced_mutex::try_lock() {
    pause_step();
    std::lock_guard<std::mutex> g(turn);
    bool ok = m.try_lock();
    show("try_lock()", name, ok ? "ok" : "fails");
    return ok;
}

void traced_mutex::unlock() {
    pause_step();
    std::lock_guard<std::mutex> g(turn);
    m.unlock();
    show("unlock()", name, "ok");
}

void lock_rotate(traced_mutex& x, traced_mutex& y) {
    traced_mutex* m[] = {&x, &y};
    for (int first = 0;; first = 1 - first) {
        m[first]->lock();
        if (m[1 - first]->try_lock()) return;
        m[first]->unlock();
    }
}

int main(int argc, char** argv) {
    bool rotate = argc > 1 && std::string(argv[1]) == "rotate";
    auto run = [&](const char* name, traced_mutex& first, traced_mutex& second) {
        self = name;
        first.lock();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));  // both hold one now
        rotate ? lock_rotate(first, second) : std::lock(first, second);
    };
    std::thread t1(run, "T1", std::ref(a), std::ref(b));
    std::thread t2(run, "T2", std::ref(b), std::ref(a));
    std::this_thread::sleep_for(std::chrono::seconds(1));
    std::puts("no step for the rest of the second");
    std::fflush(stdout);
    std::_Exit(0);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread lock_steps.cpp -o lock_steps
./lock_steps std
# ->  1 T2 b.lock()     ok     a=0 b=1
# ->  2 T1 a.lock()     ok     a=1 b=1
# ->  3 T2 b.lock()     ok     a=1 b=2
# ->  4 T1 a.lock()     ok     a=2 b=2
# ->  5 T2 a.try_lock() fails  a=2 b=2
# ->  6 T1 b.try_lock() fails  a=2 b=2
# ->  7 T2 b.unlock()   ok     a=2 b=1
# ->  8 T1 a.unlock()   ok     a=1 b=1
# ->  9 T2 b.lock()     ok     a=1 b=2
# -> 10 T1 a.lock()     ok     a=2 b=2
# -> 11 T2 a.try_lock() fails  a=2 b=2
# -> 12 T1 b.try_lock() fails  a=2 b=2
# -> 13 T2 b.unlock()   ok     a=2 b=1
# -> 14 T1 a.unlock()   ok     a=1 b=1
# -> 15 T2 b.lock()     ok     a=1 b=2
# -> 16 T1 a.lock()     ok     a=2 b=2
./lock_steps rotate
# ->  1 T1 a.lock()     ok     a=1 b=0
# ->  2 T2 b.lock()     ok     a=1 b=1
# ->  3 T2 b.lock()     ok     a=1 b=2
# ->  4 T1 a.lock()     ok     a=2 b=2
# ->  5 T2 a.try_lock() fails  a=2 b=2
# ->  6 T1 b.try_lock() fails  a=2 b=2
# ->  7 T2 b.unlock()   ok     a=2 b=1
# ->  8 T1 a.unlock()   ok     a=1 b=1
# ->  9 T2 a.lock()     waits  a=1 b=1
# -> 10 T1 b.lock()     waits  a=1 b=1
# -> no step for the rest of the second
for m in std rotate; do for i in $(seq 20); do ./lock_steps $m | awk -v m=$m '/ T[12] / {s[$2] = s[$2] " " $3 ($4 == "ok" ? "" : ":" $4)} END {for (t in s) print m, t ":" s[t]}'; done; done | sort | uniq -c
# ->      20 rotate T1: a.lock() a.lock() b.try_lock():fails a.unlock() b.lock():waits
# ->      20 rotate T2: b.lock() b.lock() a.try_lock():fails b.unlock() a.lock():waits
# ->      20 std T1: a.lock() a.lock() b.try_lock():fails a.unlock() a.lock() b.try_lock():fails a.unlock() a.lock()
# ->      20 std T2: b.lock() b.lock() a.try_lock():fails b.unlock() b.lock() a.try_lock():fails b.unlock() b.lock()
```

</details>

Thứ tự xen kẽ của hai thread tùy lịch chạy, nên lần chạy khác có thể cho thứ tự khác. Vòng lặp cuối Output chạy mỗi chế độ 20 lần: chuỗi lời gọi của từng thread và kết cục giống nhau ở cả 20 lần. Ở chế độ `std`, chương trình tự dừng ở bước 16, nên lời gọi cuối của mỗi dòng `std` là chỗ nó bị cắt.

Hai chế độ giống nhau tới bước 8, rồi tách ra:

<div align="center">

| Bước | GCC 11.4 (`std`) | Từ GCC 12 (`rotate`) | Bộ đếm của `a` và `b` |
|---:|:---|:---|:---:|
| 1-2 | Mỗi thread giữ sẵn một cấp | Như cột bên | 1 và 1 |
| 3-4 | Lock mutex thứ nhất, lên cấp 2 | Như cột bên | 2 và 2 |
| 5-6 | `try_lock()` mutex thứ hai, thất bại | Như cột bên | 2 và 2 |
| 7-8 | Unlock mutex thứ nhất, về cấp 1 | Như cột bên | 1 và 1 |
| 9-10 | Lock lại mutex thứ nhất, được ngay | Lock mutex vừa thất bại, phải chờ | 2 và 2, hoặc 1 và 1 |
| Sau đó | Lặp các bước 5-10: livelock | Hai thread ngủ chờ nhau: deadlock | |

</div>

Bộ đếm không về 0 ở bước nào sau khi hai thread đã giữ sẵn một cấp. Đó là nguyên nhân chung của cả hai kiểu treo.

Chương trình tiếp theo đếm xem việc này xảy ra bao nhiêu lần. Hai thread, mỗi thread 200000 vòng, gọi `std::lock` với hai thứ tự tham số ngược nhau. Khi bị treo, nó đọc trạng thái của hai thread 1000 lần, rồi in số lần gặp mỗi giá trị của bộ đếm và thời gian CPU đã dùng.

<details>
<summary>Code</summary>

```cpp
// Two threads take the same two recursive mutexes in opposite argument order.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread std_lock_levels.cpp -o std_lock_levels
//   ./std_lock_levels free|held|rotate|fixed
//   free  : std::lock(first, second), the thread holds nothing before
//   held  : the thread already holds `first` when it calls std::lock
//   rotate: like held, with the loop that std::lock has since GCC 12
//   fixed : the outermost call takes both, then the same std::lock runs inside
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <time.h>
#include <unistd.h>

constexpr long rounds = 200000;

// A recursive mutex that counts how often try_lock() fails.
struct level_mutex : std::recursive_mutex {
    std::atomic<long> misses{0};
    bool try_lock() {
        bool ok = std::recursive_mutex::try_lock();
        if (!ok) ++misses;
        return ok;
    }
};

level_mutex a, b;
std::atomic<int> tids[2];
std::atomic<long> done[2];

// After a failed try_lock(), start again with lock() on the mutex that failed.
void lock_rotate(level_mutex& x, level_mutex& y) {
    level_mutex* m[] = {&x, &y};
    for (int first = 0;; first = 1 - first) {
        m[first]->lock();
        if (m[1 - first]->try_lock()) return;
        m[first]->unlock();
    }
}

void worker(int me, const std::string& mode, level_mutex& first, level_mutex& second) {
    tids[me] = gettid();
    for (long r = 0; r < rounds; ++r) {
        if (mode == "held" || mode == "rotate") first.lock();
        if (mode == "fixed") std::lock(first, second);
        if (mode == "rotate") {
            lock_rotate(first, second);
        } else {
            std::lock(first, second);
        }
        first.unlock();
        second.unlock();
        if (mode != "free") first.unlock();
        if (mode == "fixed") second.unlock();
        ++done[me];
    }
}

// What the kernel says about a thread: "running", or the futex it sleeps on.
std::string state(int me) {
    char file[64], text[64] = "";
    std::snprintf(file, sizeof file, "/proc/self/task/%d/syscall", tids[me].load());
    if (FILE* f = std::fopen(file, "r")) {
        if (!std::fgets(text, sizeof text, f)) text[0] = 0;
        std::fclose(f);
    }
    unsigned long addr = 0;
    if (std::sscanf(text, "202 %lx", &addr) != 1) return std::string(text, 7);
    if (addr == (unsigned long)a.native_handle()) return "waits a";
    return addr == (unsigned long)b.native_handle() ? "waits b" : "other futex";
}

double cpu_time(std::thread& t) {
    clockid_t id;
    timespec ts;
    pthread_getcpuclockid(t.native_handle(), &id);
    clock_gettime(id, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

// Looks at the stuck threads 1000 times and prints every value it saw.
void report(std::thread* t) {
    long seen[2][4] = {};
    long same[2] = {};
    std::string first[2] = {state(0), state(1)};
    auto start = std::chrono::steady_clock::now();
    int owner[2] = {a.native_handle()->__data.__owner, b.native_handle()->__data.__owner};
    long misses = a.misses + b.misses;
    double cpu[2] = {cpu_time(t[0]), cpu_time(t[1])};
    for (int i = 0; i < 1000; ++i) {
        ++seen[0][__atomic_load_n(&a.native_handle()->__data.__count, __ATOMIC_RELAXED) & 3];
        ++seen[1][__atomic_load_n(&b.native_handle()->__data.__count, __ATOMIC_RELAXED) & 3];
        for (int k = 0; k < 2; ++k) same[k] += state(k) == first[k];
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::chrono::duration<double> wall = std::chrono::steady_clock::now() - start;
    std::printf("hang: round %ld/%ld", done[0] + 1, done[1] + 1);
    for (int k = 0; k < 2; ++k) {
        std::printf(" | %c: T%d 1:%ld 2:%ld", "ab"[k],
                    owner[k] == tids[0] ? 1 : owner[k] == tids[1] ? 2 : 0, seen[k][1], seen[k][2]);
    }
    for (int k = 0; k < 2; ++k) std::printf(" | T%d %s %ld", k + 1, first[k].c_str(), same[k]);
    std::printf(" | cpu %.1f %.1f of %.1f s | misses %.1f M\n", cpu_time(t[0]) - cpu[0],
                cpu_time(t[1]) - cpu[1], wall.count(), (a.misses + b.misses - misses) / 1e6);
}

int main(int argc, char** argv) {
    std::string mode = argc > 1 ? argv[1] : "";
    std::thread t[2] = {std::thread([&] { worker(0, mode, a, b); }),
                        std::thread([&] { worker(1, mode, b, a); })};
    long last = -1;
    for (int still = 0; still < 10;) {
        long now = done[0] + done[1];
        if (now == 2 * rounds) {
            t[0].join();
            t[1].join();
            std::printf("finished: rounds %ld/%ld | misses %ld\n", done[0].load(),
                        done[1].load(), a.misses + b.misses);
            return 0;
        }
        still = now == last ? still + 1 : 0;
        last = now;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    report(t);
    std::fflush(stdout);
    std::_Exit(1);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread std_lock_levels.cpp -o std_lock_levels
for i in $(seq 20); do taskset -c 6,10 ./std_lock_levels free; done
# -> finished: rounds 200000/200000 | misses 39795
# -> finished: rounds 200000/200000 | misses 61331
# -> finished: rounds 200000/200000 | misses 40115
# -> finished: rounds 200000/200000 | misses 31823
# -> finished: rounds 200000/200000 | misses 51889
# -> finished: rounds 200000/200000 | misses 54022
# -> finished: rounds 200000/200000 | misses 60199
# -> finished: rounds 200000/200000 | misses 53072
# -> finished: rounds 200000/200000 | misses 51249
# -> finished: rounds 200000/200000 | misses 61995
# -> finished: rounds 200000/200000 | misses 43229
# -> finished: rounds 200000/200000 | misses 52925
# -> finished: rounds 200000/200000 | misses 45550
# -> finished: rounds 200000/200000 | misses 12252
# -> finished: rounds 200000/200000 | misses 31374
# -> finished: rounds 200000/200000 | misses 52027
# -> finished: rounds 200000/200000 | misses 31098
# -> finished: rounds 200000/200000 | misses 30552
# -> finished: rounds 200000/200000 | misses 31047
# -> finished: rounds 200000/200000 | misses 133938
for i in $(seq 20); do taskset -c 6,10 ./std_lock_levels held; done > held.txt; cat held.txt
# -> hang: round 237/1 | a: T1 1:116 2:884 | b: T2 1:29 2:971 | T1 running 1000 | T2 running 1000 | cpu 1.1 1.1 of 1.1 s | misses 17.7 M
# -> hang: round 199/1 | a: T1 1:106 2:894 | b: T2 1:25 2:975 | T1 running 1000 | T2 running 1000 | cpu 1.1 1.1 of 1.1 s | misses 18.2 M
# -> hang: round 1/31 | a: T1 1:92 2:908 | b: T2 1:25 2:975 | T1 running 1000 | T2 running 1000 | cpu 1.1 1.1 of 1.1 s | misses 21.9 M
# -> hang: round 150/1 | a: T1 1:84 2:916 | b: T2 1:32 2:968 | T1 running 1000 | T2 running 1000 | cpu 1.1 1.1 of 1.1 s | misses 17.4 M
# -> hang: round 156/1 | a: T1 1:97 2:903 | b: T2 1:36 2:964 | T1 running 1000 | T2 running 1000 | cpu 1.1 1.1 of 1.1 s | misses 16.9 M
# -> hang: round 116/2 | a: T1 1:87 2:913 | b: T2 1:24 2:976 | T1 running 1000 | T2 running 1000 | cpu 1.1 1.1 of 1.1 s | misses 16.5 M
# -> hang: round 267/1 | a: T1 1:75 2:925 | b: T2 1:30 2:970 | T1 running 1000 | T2 running 1000 | cpu 1.1 1.1 of 1.1 s | misses 19.3 M
# -> hang: round 9/3 | a: T1 1:28 2:972 | b: T2 1:91 2:909 | T1 running 1000 | T2 running 1000 | cpu 1.1 1.1 of 1.1 s | misses 23.1 M
# -> hang: round 1/2 | a: T1 1:77 2:923 | b: T2 1:44 2:956 | T1 running 1000 | T2 running 1000 | cpu 1.1 1.1 of 1.1 s | misses 20.8 M
# -> hang: round 19164/1 | a: T1 1:45 2:955 | b: T2 1:81 2:919 | T1 running 1000 | T2 running 1000 | cpu 1.1 1.1 of 1.1 s | misses 17.9 M
# -> hang: round 63797/25414 | a: T1 1:84 2:916 | b: T2 1:33 2:967 | T1 running 1000 | T2 running 1000 | cpu 1.1 1.1 of 1.1 s | misses 16.7 M
# -> hang: round 18/1 | a: T1 1:89 2:911 | b: T2 1:45 2:955 | T1 running 1000 | T2 running 1000 | cpu 1.1 1.1 of 1.1 s | misses 17.8 M
# -> hang: round 1/3 | a: T1 1:81 2:919 | b: T2 1:44 2:956 | T1 running 1000 | T2 running 1000 | cpu 1.1 1.1 of 1.1 s | misses 20.3 M
# -> hang: round 1/4 | a: T1 1:62 2:938 | b: T2 1:65 2:935 | T1 running 1000 | T2 running 1000 | cpu 1.1 1.1 of 1.1 s | misses 15.2 M
# -> hang: round 62508/15 | a: T1 1:68 2:932 | b: T2 1:50 2:950 | T1 running 1000 | T2 running 1000 | cpu 1.1 1.1 of 1.1 s | misses 22.7 M
# -> hang: round 1/844 | a: T1 1:87 2:913 | b: T2 1:33 2:967 | T1 running 1000 | T2 running 1000 | cpu 1.1 1.1 of 1.1 s | misses 17.1 M
# -> hang: round 269/1 | a: T1 1:80 2:920 | b: T2 1:41 2:959 | T1 running 1000 | T2 running 1000 | cpu 1.1 1.1 of 1.1 s | misses 17.1 M
# -> hang: round 63291/1 | a: T1 1:63 2:937 | b: T2 1:95 2:905 | T1 running 1000 | T2 running 1000 | cpu 1.1 1.1 of 1.1 s | misses 17.4 M
# -> hang: round 3577/1 | a: T1 1:63 2:937 | b: T2 1:92 2:908 | T1 running 1000 | T2 running 1000 | cpu 1.1 1.1 of 1.1 s | misses 15.9 M
# -> hang: round 33976/1 | a: T1 1:33 2:967 | b: T2 1:89 2:911 | T1 running 1000 | T2 running 1000 | cpu 1.1 1.1 of 1.1 s | misses 22.3 M
for i in $(seq 20); do taskset -c 6,10 ./std_lock_levels rotate; done > rotate.txt; cat rotate.txt
# -> hang: round 4070/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 91/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 112/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 192/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 37131/2137 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 21880/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 91/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 69/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 60/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 123/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 72/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 24561/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 61/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 45/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 38/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 99/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 1/690 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 1/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 7/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 134/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
for i in $(seq 20); do taskset -c 6,10 ./std_lock_levels fixed; done > fixed.txt; cat fixed.txt
# -> finished: rounds 200000/200000 | misses 48510
# -> finished: rounds 200000/200000 | misses 47687
# -> finished: rounds 200000/200000 | misses 50893
# -> finished: rounds 200000/200000 | misses 44669
# -> finished: rounds 200000/200000 | misses 52681
# -> finished: rounds 200000/200000 | misses 52976
# -> finished: rounds 200000/200000 | misses 46769
# -> finished: rounds 200000/200000 | misses 46532
# -> finished: rounds 200000/200000 | misses 44710
# -> finished: rounds 200000/200000 | misses 42368
# -> finished: rounds 200000/200000 | misses 49940
# -> finished: rounds 200000/200000 | misses 47403
# -> finished: rounds 200000/200000 | misses 36211
# -> finished: rounds 200000/200000 | misses 38654
# -> finished: rounds 200000/200000 | misses 48667
# -> finished: rounds 200000/200000 | misses 38569
# -> finished: rounds 200000/200000 | misses 48533
# -> finished: rounds 200000/200000 | misses 58254
# -> finished: rounds 200000/200000 | misses 38066
# -> finished: rounds 200000/200000 | misses 43405
for f in held rotate fixed; do echo "$f: $(cut -d: -f1 $f.txt | sort | uniq -c)"; done
# -> held:      20 hang
# -> rotate:      20 hang
# -> fixed:      20 finished
```

</details>

<div align="center">

| Chế độ | Trước khi gọi `std::lock` | Kết quả của 20 lần | Trạng thái khi treo |
|:---|:---|:---|:---|
| `free` | Không giữ gì | Xong cả 20 | |
| `held` | Giữ sẵn mutex thứ nhất | Treo cả 20 | Hai thread chạy, 1.1 s CPU trong 1.1 s |
| `rotate` | Giữ sẵn mutex thứ nhất | Treo cả 20 | Hai thread ngủ, 0.0 s CPU trong 1.1 s |
| `fixed` | Đã giữ cả hai mutex | Xong cả 20 | |

</div>

- **`free` cũng phải lùi, và lùi được.** Mỗi lần chạy có 12252-133938 lần `try_lock()` thất bại (cột `misses`). Mỗi lần như vậy, unlock đưa bộ đếm về 0, nên thread kia lấy được mutex.
- **`held` là livelock.** `a: T1 1:116 2:884` nghĩa là trong 1000 lần đọc, bộ đếm của `a` là 1 ở 116 lần và là 2 ở 884 lần. Không lần nào nó là 0. Trong 1.1 giây đó, hai thread cộng lại có 15.2-23.1 triệu lần `try_lock()` thất bại.
- **`rotate` là deadlock.** Bộ đếm đứng ở 1 trong cả 1000 lần đọc, và mỗi thread ngủ trên mutex mà thread kia giữ.
- **`fixed` là cách đúng.** Lời gọi ngoài cùng lấy cả hai mutex khi thread chưa giữ gì, nên khi `std::lock` lùi, bộ đếm về được 0. `std::lock` bên trong chỉ thêm cấp cho hai mutex đã giữ, nên `try_lock()` của nó không thất bại. Các `misses` ở chế độ này là của lời gọi ngoài cùng, lúc hai thread còn tranh nhau.

`rotate` là bản chép của vòng lặp mới. Lab dưới đây kiểm lại bằng file `<mutex>` của GCC 12.1, chỉ đổi một dòng include vì GCC 11.4 không có `<bits/chrono.h>`. Compiler vẫn là GCC 11.4.

<details>
<summary>Output</summary>

```bash
mkdir -p gcc12
curl -sSf -o gcc12/mutex https://raw.githubusercontent.com/gcc-mirror/gcc/releases/gcc-12.1.0/libstdc++-v3/include/std/mutex
sed -i 's/<bits\/chrono.h>/<chrono>/' gcc12/mutex
g++ -std=c++17 -O2 -Wall -Wextra -pthread -isystem gcc12 std_lock_levels.cpp -o std_lock_levels12
for i in $(seq 20); do taskset -c 6,10 ./std_lock_levels12 held; done > held12.txt; cat held12.txt
# -> hang: round 125/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 21719/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 164/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 56/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 132/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 23441/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 37100/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 2/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 127/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 7/3 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 135/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 202/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 12/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 157/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 72/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 33400/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 55/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 1/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 37442/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
# -> hang: round 6830/1 | a: T1 1:1000 2:0 | b: T2 1:1000 2:0 | T1 waits b 1000 | T2 waits a 1000 | cpu 0.0 0.0 of 1.1 s | misses 0.0 M
for i in $(seq 20); do taskset -c 6,10 ./std_lock_levels12 free; done
# -> finished: rounds 200000/200000 | misses 62919
# -> finished: rounds 200000/200000 | misses 75490
# -> finished: rounds 200000/200000 | misses 38624
# -> finished: rounds 200000/200000 | misses 30862
# -> finished: rounds 200000/200000 | misses 42437
# -> finished: rounds 200000/200000 | misses 27248
# -> finished: rounds 200000/200000 | misses 26963
# -> finished: rounds 200000/200000 | misses 25648
# -> finished: rounds 200000/200000 | misses 43434
# -> finished: rounds 200000/200000 | misses 30992
# -> finished: rounds 200000/200000 | misses 33523
# -> finished: rounds 200000/200000 | misses 36435
# -> finished: rounds 200000/200000 | misses 25759
# -> finished: rounds 200000/200000 | misses 38160
# -> finished: rounds 200000/200000 | misses 30158
# -> finished: rounds 200000/200000 | misses 33421
# -> finished: rounds 200000/200000 | misses 27610
# -> finished: rounds 200000/200000 | misses 37240
# -> finished: rounds 200000/200000 | misses 25052
# -> finished: rounds 200000/200000 | misses 28014
```

</details>

Kết quả khớp với bản chép: chế độ `held` treo cả 20 lần, mỗi thread ngủ chờ mutex của thread kia. Chế độ `free` xong cả 20 lần. Vậy cùng một lỗi có hai triệu chứng tùy bản libstdc++: hai CPU chạy 100%, hoặc hai thread ngủ và không dùng CPU. `std::scoped_lock` với hai mutex gọi chính `std::lock` ([`std/mutex`, dòng 615-620](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L615-L620)), nên có cùng giới hạn.

Hành vi này không trái chuẩn C++. Chuẩn hứa rằng chuỗi lời gọi của `std::lock` không dẫn tới deadlock ([[thread.lock.algorithm], đoạn 5](https://timsong-cpp.github.io/cppwp/n4861/thread.lock.algorithm#5)). Đoạn đó không nhắc tới mutex mà thread đã giữ từ trước, nên lời hứa không bao gồm ca này (suy ra từ câu chữ).

Quy tắc: lấy mọi mutex cần dùng trong một lời gọi ở hàm ngoài cùng, như `std::scoped_lock(a, b)`. Hàm bên trong chỉ lock lại những mutex đã có.

## 10. Chi phí

Mục 6.2 cho thấy cấp 1 có hai lệnh atomic như mutex thường, còn cấp 2 không có lệnh nào. Mục này đo điều đó bằng thời gian, khi mutex không có ai tranh và khi có bốn thread tranh nhau.

### 10.1. Giá khi không tranh chấp

Chương trình dưới đây đo một cặp lock và unlock của một thread ghim vào CPU 6. Nó so `std::mutex`, `std::recursive_mutex` (cột `rec`) và `recursive_lock` ở mục 5.1 (cột `hand`). `L1` là cấp 1. `L2` là cấp 2, đo khi thread đang giữ sẵn cấp 1. Mỗi ô là 20 triệu cặp, chạy 10 lần.

Phép đo có hai điều kiện, vì glibc có lối tắt cho process một thread (mục 3.3 của [mutex.md](../../mutex.md)). `alone` là process chưa từng có thread thứ hai. `threads` là process có thêm một thread đang ngủ. Script đi kèm build chương trình tám lần, mỗi lần dời code thêm 8 byte trong bộ nhớ (cột `shift`), để thấy kết quả nào phụ thuộc vào địa chỉ của code.

<details>
<summary>Code (pair.hpp)</summary>

```cpp
// The code under test, shared by cost.cpp and pair_steps.cpp: one lock+unlock
// pair on each lock type. pair() is one function call for every type, so all
// types pay the same call. The empty asm stands for the critical section: the
// compiler may not merge lock() and unlock() across it.
#pragma once

#include <mutex>

#include "recursive_lock.hpp"

template <class Lock>
[[gnu::noinline]] void pair(Lock& m) {
    m.lock();
    asm volatile("" ::: "memory");
    m.unlock();
}

inline std::mutex normal;
inline std::recursive_mutex recursive;
inline recursive_lock hand;

// Calls run(column, lock) for one column. At level 2 the caller of pair()
// already holds level 1.
constexpr int columns = 5;
inline const char* const names[columns] = {"mutex", "rec L1", "rec L2", "hand L1", "hand L2"};

template <class Run>
void with_column(int c, Run run) {
    switch (c) {
        case 0: run(normal); break;
        case 1: run(recursive); break;
        case 2: recursive.lock(); run(recursive); recursive.unlock(); break;
        case 3: run(hand); break;
        case 4: hand.lock(); run(hand); hand.unlock(); break;
    }
}
```

</details>

<details>
<summary>Code (cost.cpp)</summary>

```cpp
// Price of one uncontended lock+unlock pair, in ns, on CPU 6.
//   mutex    std::mutex
//   rec L1   std::recursive_mutex, level 1
//   rec L2   std::recursive_mutex, level 2 while level 1 is held
//   hand L1  recursive_lock, level 1
//   hand L2  recursive_lock, level 2 while level 1 is held
// "alone": the process never had a second thread. "threads": one more thread
// exists and sleeps. Build and run (bench.sh also moves the code in memory):
//   ./bench.sh cost 6 alone; ./bench.sh cost 6 threads

#include <pthread.h>
#include <sched.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "pair.hpp"

constexpr int runs = 10;

int main(int argc, char** argv) {
    bool threads = argc > 1 && std::strcmp(argv[1], "threads") == 0;
    long pairs = argc > 2 ? std::atol(argv[2]) : 20000000;

    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(6, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof set, &set) != 0) return 1;
    if (threads) std::thread([] { for (;;) pause(); }).detach();

    double ns[columns][runs];
    for (int r = 0; r < runs; ++r)
        for (int k = 0; k < columns; ++k) {
            int c = (r + k) % columns;  // rotated order
            with_column(c, [&](auto& m) {
                auto t0 = std::chrono::steady_clock::now();
                for (long i = 0; i < pairs; ++i) pair(m);
                std::chrono::duration<double, std::nano> d = std::chrono::steady_clock::now() - t0;
                ns[c][r] = d.count() / pairs;
            });
        }

    std::printf("%s: ns per pair, %ld pairs per cell\n%-7s", threads ? "threads" : "alone", pairs, "run");
    for (const char* n : names) std::printf("%9s", n);
    for (int r = 0; r < runs; ++r) {
        std::printf("\n%-7d", r + 1);
        for (auto& col : ns) std::printf("%9.2f", col[r]);
    }
    for (auto& col : ns) std::sort(col, col + runs);
    std::printf("\n%-7s", "median");
    for (auto& col : ns) std::printf("%9.2f", (col[runs / 2 - 1] + col[runs / 2]) / 2);
    std::printf("\n%-7s", "min");
    for (auto& col : ns) std::printf("%9.2f", col[0]);
    std::printf("\n%-7s", "max");
    for (auto& col : ns) std::printf("%9.2f", col[runs - 1]);
    std::printf("\n");
}
```

</details>

<details>
<summary>Code (bench.sh)</summary>

```bash
#!/bin/bash
# Usage: ./bench.sh PROGRAM CPUS [ARG...]
# Prints the measuring conditions, then builds and runs PROGRAM.cpp eight times.
# The source and the options that choose instructions stay the same. Only the
# start address of every function moves: 0, 8, ... 56 bytes past a multiple of
# 64. Prints every run for shift 0, and median, min and max for each shift.
prog=$1 cpus=$2
shift 2
for c in ${cpus//,/ }; do
    sys=/sys/devices/system/cpu/cpu$c
    echo "CPU $c, SMT siblings $(cat $sys/topology/thread_siblings_list), governor $(cat $sys/cpufreq/scaling_governor)"
done
echo "load average $(cut -d' ' -f1-3 /proc/loadavg)"
for s in 0 8 16 24 32 40 48 56; do
    g++ -std=c++17 -O2 -Wall -Wextra -pthread -falign-functions=64 \
        -fpatchable-function-entry=$s,$s "$prog.cpp" -o "$prog" || exit 1
    "./$prog" "$@" > out.txt || exit 1
    if [ $s = 0 ]; then cat out.txt; echo "shift"; fi
    grep -E '^(median|min|max|counter)' out.txt | sed "s/^/$(printf '%-6d' $s)/"
done
```

</details>

<details>
<summary>Output</summary>

```bash
flock /tmp/lab.lock ./bench.sh cost 6 alone
# -> CPU 6, SMT siblings 6-7, governor powersave
# -> load average 3.45 4.32 4.59
# -> alone: ns per pair, 20000000 pairs per cell
# -> run        mutex   rec L1   rec L2  hand L1  hand L2
# -> 1           3.24     6.53     2.80     6.44     1.56
# -> 2           3.04     6.39     2.76     6.23     1.56
# -> 3           3.12     6.40     2.76     6.33     1.63
# -> 4           3.03     6.48     2.85     6.37     1.55
# -> 5           3.02     6.40     2.79     6.33     1.57
# -> 6           3.05     6.45     2.83     6.30     1.55
# -> 7           3.10     6.49     2.85     6.37     1.56
# -> 8           3.06     6.46     2.89     6.47     1.55
# -> 9           3.43     7.70     2.95     6.86     1.79
# -> 10          3.17     6.62     2.86     6.43     1.65
# -> median      3.08     6.47     2.84     6.37     1.56
# -> min         3.02     6.39     2.76     6.23     1.55
# -> max         3.43     7.70     2.95     6.86     1.79
# -> shift
# -> 0     median      3.08     6.47     2.84     6.37     1.56
# -> 0     min         3.02     6.39     2.76     6.23     1.55
# -> 0     max         3.43     7.70     2.95     6.86     1.79
# -> 8     median      3.08     6.50     5.03     6.51     1.60
# -> 8     min         2.99     6.35     4.97     6.40     1.55
# -> 8     max         3.42     6.59     5.15     6.72     1.82
# -> 16    median      3.10     6.52     5.07     6.47     1.57
# -> 16    min         3.02     6.42     5.01     6.37     1.56
# -> 16    max         3.38     6.99     5.21     6.63     1.64
# -> 24    median      3.14     6.53     2.87     6.55     1.66
# -> 24    min         3.06     6.47     2.82     6.38     1.60
# -> 24    max         3.38     7.13     3.09     7.12     1.73
# -> 32    median      3.13     6.62     2.89     6.81     1.62
# -> 32    min         3.10     6.52     2.83     6.72     1.57
# -> 32    max         3.50     6.96     2.99     6.95     1.66
# -> 40    median      3.23     6.90     5.25     7.10     1.64
# -> 40    min         3.16     6.81     5.10     7.03     1.61
# -> 40    max         3.49     7.12     6.08     7.36     1.69
# -> 48    median      3.16     6.85     5.20     6.40     1.69
# -> 48    min         3.11     6.79     5.10     6.25     1.62
# -> 48    max         4.52     7.25     5.94     7.28     1.74
# -> 56    median      3.19     6.82     5.05     6.49     1.65
# -> 56    min         3.10     6.71     4.90     6.36     1.60
# -> 56    max         3.51     6.88     5.15     6.98     1.75
flock /tmp/lab.lock ./bench.sh cost 6 threads
# -> CPU 6, SMT siblings 6-7, governor powersave
# -> load average 3.66 4.27 4.56
# -> threads: ns per pair, 20000000 pairs per cell
# -> run        mutex   rec L1   rec L2  hand L1  hand L2
# -> 1          11.56    11.56     3.04    12.37     1.73
# -> 2          11.14    11.70     2.97    11.95     1.63
# -> 3          11.14    11.63     3.14    12.04     1.62
# -> 4          11.19    11.63     2.92    12.00     1.77
# -> 5          11.12    11.99     3.13    12.37     1.61
# -> 6          11.23    11.67     3.00    11.94     1.66
# -> 7          11.20    11.62     2.95    12.32     1.65
# -> 8          11.13    11.60     2.95    11.95     1.67
# -> 9          11.40    11.56     2.91    12.27     1.77
# -> 10         11.17    11.54     2.91    11.89     1.64
# -> median     11.18    11.62     2.96    12.02     1.66
# -> min        11.12    11.54     2.91    11.89     1.61
# -> max        11.56    11.99     3.14    12.37     1.77
# -> shift
# -> 0     median     11.18    11.62     2.96    12.02     1.66
# -> 0     min        11.12    11.54     2.91    11.89     1.61
# -> 0     max        11.56    11.99     3.14    12.37     1.77
# -> 8     median     11.33    11.67     5.17    12.05     1.67
# -> 8     min        11.10    11.57     5.11    11.93     1.65
# -> 8     max        11.69    12.56     5.56    12.68     1.75
# -> 16    median     11.83    12.67     5.65    12.86     1.79
# -> 16    min        11.49    12.20     5.38    12.43     1.75
# -> 16    max        12.58    15.22     5.89    13.20     2.01
# -> 24    median     11.85    12.50     3.29    12.85     1.83
# -> 24    min        11.56    12.08     3.05    12.47     1.68
# -> 24    max        15.69    16.39     4.97    13.97     2.95
# -> 32    median     11.98    12.21     3.13    12.47     1.77
# -> 32    min        11.46    11.94     3.05    12.27     1.67
# -> 32    max        12.82    12.79     3.40    14.11     1.92
# -> 40    median     11.82    12.26     5.53    12.81     1.80
# -> 40    min        11.46    11.90     5.34    12.48     1.69
# -> 40    max        13.31    12.72     6.27    14.16     2.30
# -> 48    median     11.66    12.10     5.49    12.42     1.76
# -> 48    min        11.42    11.90     5.33    12.27     1.70
# -> 48    max        12.61    12.91     5.60    13.71     2.21
# -> 56    median     11.49    12.08     5.27    12.37     1.73
# -> 56    min        11.42    11.85     5.14    12.17     1.66
# -> 56    max        11.68    12.20     5.38    12.74     1.77
```

</details>

Chương trình thứ hai đếm lệnh máy của đúng các cặp đó, bằng `ptrace` như ở mục 6.2. Ở điều kiện `threads`, cột `in libc` ra đúng ba tổng của mục 6.2: 59, 79 và 52 lệnh. Phần `nm` ở cuối Output chỉ có hai hàm `pair` cho ba loại lock. Mã máy của `std::mutex` và `std::recursive_mutex` ở đây giống hệt nhau, nên GCC gộp làm một. Hai loại chỉ khác ở `__kind`, và glibc đọc trường đó lúc chạy.

<details>
<summary>Code (pair_steps.cpp)</summary>

```cpp
// Counts the instructions of one pair() call, the same pair() that cost.cpp
// times, by single-stepping a child process with ptrace. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread pair_steps.cpp -o pair_steps
//   ./pair_steps alone; ./pair_steps threads

#include <dlfcn.h>
#include <sys/ptrace.h>
#include <sys/user.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <thread>

#include "pair.hpp"

#define MARK() __asm__ volatile("int3" ::: "memory")

void child(bool threads) {
    ptrace(PTRACE_TRACEME, 0, nullptr, nullptr);
    if (threads) std::thread([] { for (;;) pause(); }).detach();
    for (int c = 0; c < columns; ++c)
        with_column(c, [](auto& m) {
            pair(m);  // first call: lazy binding is done here
            MARK();
            pair(m);
            MARK();
        });
    _exit(0);
}

// True for a lock prefix, or for xchg with a memory operand (always locked).
bool is_locked(const unsigned char* p) {
    for (;; ++p) {
        if (*p == 0xf0) return true;
        bool prefix = *p == 0x64 || *p == 0x66 || *p == 0xf2 || *p == 0xf3 || (*p & 0xf0) == 0x40;
        if (!prefix) break;
    }
    return (*p == 0x86 || *p == 0x87) && (p[1] >> 6) != 3;
}

int main(int argc, char** argv) {
    bool threads = argc > 1 && std::strcmp(argv[1], "threads") == 0;
    pid_t pid = fork();
    if (pid == 0) child(threads);

    // The child is a fork, so libc sits at the same address in both processes.
    Dl_info libc, info;
    dladdr(dlsym(RTLD_DEFAULT, "pthread_mutex_lock"), &libc);

    std::printf("%-8s %12s %8s %8s %8s\n", threads ? "threads" : "alone", "instructions", "in libc",
                "outside", "locked");
    int st;
    for (const char* name : names) {
        waitpid(pid, &st, 0);  // stopped just after the first int3
        int in = 0, out = 0, locked = 0;
        for (;;) {
            user_regs_struct regs;
            ptrace(PTRACE_GETREGS, pid, nullptr, &regs);
            auto* ip = reinterpret_cast<unsigned char*>(regs.rip);
            if (*ip == 0xcc) break;  // the second int3 is next
            bool libc_code = dladdr(ip, &info) && info.dli_fbase == libc.dli_fbase;
            ++(libc_code ? in : out);
            locked += is_locked(ip);
            ptrace(PTRACE_SINGLESTEP, pid, nullptr, nullptr);
            waitpid(pid, &st, 0);
        }
        std::printf("%-8s %12d %8d %8d %8d\n", name, in + out, in, out, locked);
        ptrace(PTRACE_CONT, pid, nullptr, nullptr);
        waitpid(pid, &st, 0);  // stopped just after the second int3
        ptrace(PTRACE_CONT, pid, nullptr, nullptr);
    }
    waitpid(pid, &st, 0);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread pair_steps.cpp -o pair_steps && ./pair_steps alone && ./pair_steps threads
# -> alone    instructions  in libc  outside   locked
# -> mutex              73       58       15        0
# -> rec L1             92       77       15        0
# -> rec L2             67       52       15        0
# -> hand L1            96       61       35        0
# -> hand L2            32        3       29        0
# -> threads  instructions  in libc  outside   locked
# -> mutex              74       59       15        2
# -> rec L1             94       79       15        2
# -> rec L2             67       52       15        0
# -> hand L1            97       62       35        2
# -> hand L2            32        3       29        0
for i in $(seq 20); do ./pair_steps alone | md5sum; ./pair_steps threads | md5sum; done | sort | uniq -c
# ->      20 8bc0fd39a2ba7abd4ccdd4226d09cc96  -
# ->      20 b7c12423b14947e669a0ac1e62b02c30  -
nm -C pair_steps | grep 'pair<'
# -> 0000000000002c00 W void pair<recursive_lock>(recursive_lock&)
# -> 0000000000002bd0 W void pair<std::mutex>(std::mutex&)
```

</details>

Bảng dưới đây ghép hai Output. Mỗi ô thời gian là khoảng của tám median, mỗi median của một bản build. Hai cột cuối là của điều kiện `threads`:

<div align="center">

| Cặp lock và unlock | Process một thread (ns) | Process nhiều thread (ns) | Số lệnh | Lệnh atomic |
|:---|---:|---:|---:|---:|
| `std::mutex` | 3.08-3.23 | 11.18-11.98 | 74 | 2 |
| `std::recursive_mutex`, cấp 1 | 6.47-6.90 | 11.62-12.67 | 94 | 2 |
| `std::recursive_mutex`, cấp 2 | 2.84-5.25 | 2.96-5.65 | 67 | 0 |
| `recursive_lock`, cấp 1 | 6.37-7.10 | 12.02-12.86 | 97 | 2 |
| `recursive_lock`, cấp 2 | 1.56-1.69 | 1.66-1.83 | 32 | 0 |

</div>

- **Trong process nhiều thread, cấp 1 tốn gần bằng `std::mutex`.** Ở cả tám bản build, median của mutex đệ quy cao hơn 0.23-0.84 ns. Khác biệt đó ngang với dao động giữa các lần chạy: khoảng min-max của hai loại chồng nhau ở bảy trong tám bản.
- **Hai lệnh atomic thêm 5-9 ns vào mỗi cặp.** Từ một thread sang nhiều thread, hai lệnh đọc ghi thường trở thành lệnh atomic. Lấy hiệu hai median ở cùng `shift`, qua tám bản build, `std::mutex` tăng 8.10-8.85 ns, mutex đệ quy cấp 1 tăng 5.15-6.15 ns. `std::mutex` tăng nhiều hơn vì giá một thread của nó được vòng lặp đo làm thấp đi (cuối mục này).
- **Trong process nhiều thread, thêm một cấp tốn dưới một nửa giá của cấp 1.** Cặp này không có lệnh atomic, và tốn 2.96-5.65 ns.
- **`recursive_lock` tốn gần bằng bản của glibc ở cấp 1, và rẻ hơn ở cấp 2.** Trong process nhiều thread, median cấp 1 của nó cao hơn 0.19-0.55 ns, còn khoảng min-max của hai bên chồng nhau ở cả tám bản build. Ở cấp 2, nó chỉ chạy 32 lệnh so với 67. Compiler nhúng phần đếm cấp vào nơi gọi, và `recursive_lock` không phải kiểm loại mutex như glibc.
- **Hai chỗ trong bảng không khớp với số lệnh.** Trong process một thread, cấp 1 tốn gấp đôi `std::mutex` dù chỉ thêm 19 lệnh (92 so với 73 ở điều kiện `alone`, trong Output thứ hai). Trong process nhiều thread, cấp 2 có hai mức giá dù tám bản build chạy cùng các lệnh: 2.96-3.29 ns ở `shift` 0, 24, 32 và 5.17-5.65 ns ở năm `shift` còn lại.

Hai chỗ không khớp đó đến từ vòng lặp đo, không phải từ mutex. CPU tách mỗi lệnh máy thành một hay vài thao tác nhỏ (uop). Với một vòng lặp đủ nhỏ, CPU có thể giữ các uop trong một hàng đợi và phát lại từ đó. Bộ phận này là LSD (Loop Stream Detector, [tài liệu tối ưu của Intel, mục 3.4.2.4](https://cdrdv2-public.intel.com/930021/248966-051-optimization-reference-manual-vol1.pdf#page=110)). Khi không dùng được LSD, ở mỗi vòng CPU lấy uop từ cache uop (DSB, Decode Stream Buffer). Với các vòng lặp ở đây, cách này chậm hơn. Dời code đi vài byte cũng đổi được nguồn uop.

Chương trình dưới đây chạy riêng từng ô của bảng trên và đếm uop từ mỗi nguồn bằng bộ đếm phần cứng. Nó dùng lại hàm đo và cách dời code của lab trên. Đọc bộ đếm cần `kernel.perf_event_paranoid` từ 2 trở xuống ([`kernel.rst`, dòng 930-932](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/sysctl/kernel.rst?plain=1#L930-L932)). Mỗi hàng của Output tính cho một cặp lock và unlock: số cycle, số uop từ LSD và số uop từ DSB.

<details>
<summary>Code (cell.cpp)</summary>

```cpp
// Runs lock+unlock in one cell of cost.cpp, on CPU 6, so that "perf stat"
// counts that cell alone. Usage: ./cell COLUMN alone|threads PAIRS
// pair_x() is pair() of pair.hpp plus extra code between lock() and unlock():
//   -DJUMPS=j  j times "jmp" to the start of the next 64-byte window
//   -DNOPS=n   n times "nop", straight on
// Both default to 0, and then pair_x() is pair().

#include <pthread.h>
#include <sched.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "pair.hpp"

#ifndef JUMPS
#define JUMPS 0
#endif
#ifndef NOPS
#define NOPS 0
#endif

template <class Lock>
[[gnu::noinline]] void pair_x(Lock& m) {
    m.lock();
    asm volatile(".rept %c0; jmp 1f; .balign 64; 1:; .endr; .rept %c1; nop; .endr"
                 :: "i"(JUMPS), "i"(NOPS) : "memory");
    m.unlock();
}

int main(int argc, char** argv) {
    if (argc != 4) return 1;
    long pairs = std::atol(argv[3]);
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(6, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof set, &set) != 0) return 1;
    if (std::strcmp(argv[2], "threads") == 0) std::thread([] { for (;;) pause(); }).detach();
    with_column(std::atoi(argv[1]), [&](auto& m) {
        auto t0 = std::chrono::steady_clock::now();
        for (long i = 0; i < pairs; ++i) pair_x(m);
        std::chrono::duration<double, std::nano> d = std::chrono::steady_clock::now() - t0;
        std::printf("%.2f\n", d.count() / pairs);
    });
}
```

</details>

<details>
<summary>Code (uops.py)</summary>

```python
# Where do the uops of the measuring loop come from? Prints, for one lock+unlock
# pair, the cycles and the uops delivered by the loop stream detector (lsd) and by
# the uop cache (dsb): median of 5 runs of 5 million pairs, and min-max for cycles.
#   python3 uops.py
import os
import subprocess
from statistics import median

os.environ["LC_ALL"] = "C"
PAIRS = 5000000
EVENTS = ",".join(f"cpu_core/{e}/u" for e in ["cycles", "lsd.uops", "idq.dsb_uops"])
LOOPS = {"mutex alone": ("0", "alone"), "rec L1 alone": ("1", "alone"), "rec L2 threads": ("2", "threads")}


def row(name, shift, extra=""):
    subprocess.run(["g++", "-std=c++17", "-O2", "-Wall", "-Wextra", "-pthread", "-falign-functions=64",
                    f"-fpatchable-function-entry={shift},{shift}", *extra.split(), "cell.cpp", "-o", "cell"],
                   check=True)
    runs = []
    for _ in range(5):
        r = subprocess.run(["taskset", "-c", "6", "perf", "stat", "-x;", "-e", EVENTS, "./cell", *LOOPS[name],
                            str(PAIRS)], capture_output=True, text=True, check=True)
        runs.append([float(line.split(";")[0]) / PAIRS for line in r.stderr.splitlines() if "cpu_core/" in line])
    cycles, lsd, dsb = zip(*runs)
    print(f"{name:15} {shift:5}  {extra:9} {median(cycles):6.1f} ({min(cycles):.1f}-{max(cycles):.1f})"
          f"{median(lsd):8.1f}{median(dsb):8.1f}")


sys = "/sys/devices/system/cpu/cpu6/"
print("CPU 6, SMT siblings", open(sys + "topology/thread_siblings_list").read().strip() +
      ", governor", open(sys + "cpufreq/scaling_governor").read().strip() +
      ", load average", *open("/proc/loadavg").read().split()[:3])
print(f"{'loop':15} {'shift':>5}  {'extra':9} {'cycles':>18}{'lsd':>8}{'dsb':>8}")
for loop in LOOPS:
    for s in range(0, 64, 8):
        row(loop, s)
row("mutex alone", 0, "-DNOPS=2")
row("mutex alone", 0, "-DJUMPS=2")
```

</details>

<details>
<summary>Output</summary>

```bash
flock /tmp/lab.lock python3 uops.py
# -> CPU 6, SMT siblings 6-7, governor powersave, load average 3.63 4.30 4.39
# -> loop            shift  extra                 cycles     lsd     dsb
# -> mutex alone         0              12.3 (12.2-12.7)    69.9     0.8
# -> mutex alone         8              12.3 (12.3-12.5)    69.9     0.8
# -> mutex alone        16              12.3 (12.2-12.5)    69.9     0.7
# -> mutex alone        24              12.3 (12.2-12.6)    69.9     0.7
# -> mutex alone        32              12.3 (12.3-12.6)    69.8     0.9
# -> mutex alone        40              12.3 (12.3-13.8)    69.9     0.7
# -> mutex alone        48              12.3 (12.3-12.5)    69.8     0.8
# -> mutex alone        56              12.2 (12.2-12.3)    70.0     0.7
# -> rec L1 alone        0              26.9 (26.8-27.7)     0.1    85.2
# -> rec L1 alone        8              27.5 (26.8-29.5)     0.1    85.0
# -> rec L1 alone       16              27.8 (27.6-28.6)     0.1    85.0
# -> rec L1 alone       24              27.2 (26.9-27.6)     0.1    85.4
# -> rec L1 alone       32              27.2 (26.3-27.4)     0.1    84.9
# -> rec L1 alone       40              28.0 (27.9-28.6)     0.1    85.4
# -> rec L1 alone       48              27.9 (27.7-28.3)     0.1    85.3
# -> rec L1 alone       56              27.2 (26.9-27.9)     0.1    85.1
# -> rec L2 threads      0              11.3 (11.2-11.4)    62.0     0.6
# -> rec L2 threads      8              21.1 (20.7-21.5)     0.1    62.6
# -> rec L2 threads     16              20.9 (20.8-21.2)     0.1    62.6
# -> rec L2 threads     24              11.2 (11.2-11.3)    62.0     0.6
# -> rec L2 threads     32              11.3 (11.3-11.8)    61.9     0.7
# -> rec L2 threads     40              21.2 (20.9-21.5)     0.1    62.6
# -> rec L2 threads     48              21.2 (21.2-21.6)     0.1    62.6
# -> rec L2 threads     56              20.8 (20.7-21.6)     0.1    62.6
# -> mutex alone         0  -DNOPS=2    12.3 (12.3-12.3)    72.0     0.7
# -> mutex alone         0  -DJUMPS=2   22.3 (22.2-22.6)     0.1    72.6
```

</details>

- **Hai mức giá của cấp 2 là hai nguồn uop.** Ở `shift` 0, 24 và 32, uop đến từ LSD, khoảng 62 uop mỗi cặp, và một cặp tốn 11.2-11.3 cycle. Ở năm `shift` còn lại, uop đến từ DSB, và một cặp tốn 20.8-21.2 cycle. Hai nhóm `shift` này trùng với hai mức giá ở trên.
- **Trong process một thread, `std::mutex` chạy từ LSD, còn cấp 1 thì không.** Ở cả tám bản build, một cặp của `std::mutex` tốn 12.2-12.3 cycle. Mutex đệ quy cấp 1 lấy uop từ DSB ở cả tám bản, và tốn 26.9-28.0 cycle.
- **Đổi nguồn uop là đổi giá, dù mutex không đổi.** Thêm hai lệnh `jmp` giữa lock và unlock thì `std::mutex` không còn chạy từ LSD, và một cặp tăng từ 12.3 lên 22.3 cycle. Thêm hai lệnh `nop` thì giá vẫn là 12.3 cycle. Khi cả hai loại cùng lấy uop từ DSB, chúng gần nhau hơn: 22.3 cycle so với 26.9 cycle ở `shift` 0.

LSD chỉ giúp khi một vòng lặp nhỏ chạy lại liên tục. Trong chương trình thật, giữa các lần lock còn có code khác, nên giá thường gần mức cao hơn. Đây là suy ra, lab không đo điều đó.

Các số ở mục này cho P-core của CPU đo. Mục 3.4 của [mutex.md](../../mutex.md) đo cùng loại cặp bằng chương trình khác, nên chỉ so các số trong cùng một bảng.

### 10.2. Giá khi có tranh chấp

Chương trình dưới đây cho bốn thread, ghim vào bốn P-core, tranh một mutex ở cấp 1 trong 300 ms. Mỗi thread lặp lock, tăng một biến, unlock. Giá của một cặp là thời gian thực chia cho tổng số cặp của cả bốn thread. Cột `sleeps` đếm số lần thread ngủ trong kernel. Chương trình chạy bằng script ở mục 10.1.

<details>
<summary>Code (contended.cpp)</summary>

```cpp
// Four threads on four P-cores (CPU 0, 3, 6, 10) fight over one lock: lock,
// increment, unlock, for 300 ms per cell. Compares std::mutex with
// std::recursive_mutex at level 1. "sleeps" counts voluntary context switches,
// that is how often a thread slept in the kernel. Build and run:
//   ./bench.sh contended 0,3,6,10

#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

constexpr int runs = 10;
constexpr int cpus[] = {0, 3, 6, 10};

struct result {
    double ns;      // wall time / total pairs
    long sleeps;
    bool exact;     // the counter equals the pairs that the threads counted
};

long sleeps() {
    rusage u;
    getrusage(RUSAGE_SELF, &u);
    return u.ru_nvcsw;
}

template <class Lock>
result cell(int ms) {
    struct alignas(64) {
        Lock m;
        long counter = 0;
    } shared;
    std::atomic<int> ready{0};
    std::atomic<bool> go{false}, stop{false};
    std::atomic<long> total{0};
    std::vector<std::thread> pool;
    for (int cpu : cpus)
        pool.emplace_back([&, cpu] {
            cpu_set_t set;
            CPU_ZERO(&set);
            CPU_SET(cpu, &set);
            if (pthread_setaffinity_np(pthread_self(), sizeof set, &set) != 0) std::abort();
            ++ready;
            while (!go) {}
            long mine = 0;
            for (; !stop.load(std::memory_order_relaxed); ++mine) {
                std::lock_guard<Lock> g(shared.m);
                ++shared.counter;
            }
            total += mine;
        });
    while (ready != 4) std::this_thread::yield();
    long before = sleeps();
    auto t0 = std::chrono::steady_clock::now();
    go = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    stop = true;
    for (auto& t : pool) t.join();
    std::chrono::duration<double, std::nano> d = std::chrono::steady_clock::now() - t0;
    return {d.count() / shared.counter, sleeps() - before, shared.counter == total};
}

int main(int argc, char** argv) {
    int ms = argc > 1 ? std::atoi(argv[1]) : 300;
    double ns[2][runs];
    int exact = 0;
    std::printf("%-7s %18s %27s\n", "", "std::mutex", "std::recursive_mutex");
    std::printf("%-7s %9s %8s %18s %8s\n", "run", "ns/pair", "sleeps", "ns/pair", "sleeps");
    for (int r = 0; r < runs; ++r) {
        result a, b;
        if (r % 2 == 0) {  // alternating order
            a = cell<std::mutex>(ms);
            b = cell<std::recursive_mutex>(ms);
        } else {
            b = cell<std::recursive_mutex>(ms);
            a = cell<std::mutex>(ms);
        }
        ns[0][r] = a.ns;
        ns[1][r] = b.ns;
        exact += a.exact + b.exact;
        std::printf("%-7d %9.1f %8ld %18.1f %8ld\n", r + 1, a.ns, a.sleeps, b.ns, b.sleeps);
    }
    for (auto& col : ns) std::sort(col, col + runs);
    auto median = [](double* c) { return (c[runs / 2 - 1] + c[runs / 2]) / 2; };
    std::printf("%-7s %9.1f %27.1f\n", "median", median(ns[0]), median(ns[1]));
    std::printf("%-7s %9.1f %27.1f\n", "min", ns[0][0], ns[1][0]);
    std::printf("%-7s %9.1f %27.1f\n", "max", ns[0][runs - 1], ns[1][runs - 1]);
    std::printf("counter == pairs done in %d of %d cells\n", exact, 2 * runs);
}
```

</details>

<details>
<summary>Output</summary>

```bash
flock /tmp/lab.lock ./bench.sh contended 0,3,6,10
# -> CPU 0, SMT siblings 0,5, governor powersave
# -> CPU 3, SMT siblings 3-4, governor powersave
# -> CPU 6, SMT siblings 6-7, governor powersave
# -> CPU 10, SMT siblings 10-11, governor powersave
# -> load average 3.99 4.29 4.54
# ->                 std::mutex        std::recursive_mutex
# -> run       ns/pair   sleeps            ns/pair   sleeps
# -> 1            82.5   103413               87.0   107556
# -> 2            80.7   106636               87.9   108760
# -> 3            81.1   107075               88.7   109204
# -> 4            84.5   104021               88.5   109970
# -> 5            82.3   107417               90.2   110316
# -> 6            82.3   107064               89.9   110113
# -> 7            82.0   107967               89.8   110607
# -> 8            82.7   107786               89.9   107829
# -> 9            82.7   107084               90.8   112239
# -> 10           84.2   106652               90.4   109395
# -> median       82.4                        89.8
# -> min          80.7                        87.0
# -> max          84.5                        90.8
# -> counter == pairs done in 20 of 20 cells
# -> shift
# -> 0     median       82.4                        89.8
# -> 0     min          80.7                        87.0
# -> 0     max          84.5                        90.8
# -> 0     counter == pairs done in 20 of 20 cells
# -> 8     median       74.4                        79.7
# -> 8     min          73.9                        78.8
# -> 8     max          75.3                        82.3
# -> 8     counter == pairs done in 20 of 20 cells
# -> 16    median       78.9                        83.9
# -> 16    min          77.4                        83.1
# -> 16    max          80.2                        85.9
# -> 16    counter == pairs done in 20 of 20 cells
# -> 24    median       85.4                        91.7
# -> 24    min          82.6                        87.8
# -> 24    max          91.8                        98.6
# -> 24    counter == pairs done in 20 of 20 cells
# -> 32    median       84.8                        91.0
# -> 32    min          83.4                        89.3
# -> 32    max          86.3                        94.8
# -> 32    counter == pairs done in 20 of 20 cells
# -> 40    median       89.3                        94.5
# -> 40    min          86.3                        92.2
# -> 40    max          92.3                       103.0
# -> 40    counter == pairs done in 20 of 20 cells
# -> 48    median       90.1                        99.7
# -> 48    min          87.1                        96.2
# -> 48    max         110.1                       113.9
# -> 48    counter == pairs done in 20 of 20 cells
# -> 56    median       92.5                        99.2
# -> 56    min          91.3                        97.3
# -> 56    max          99.5                       103.2
# -> 56    counter == pairs done in 20 of 20 cells
```

</details>

- **Tranh chấp đắt hơn việc chọn loại mutex.** Qua tám bản build, median của một cặp là 74.4-92.5 ns với `std::mutex` và 79.7-99.7 ns với mutex đệ quy. Khi không tranh chấp, hai loại chỉ tốn 11-13 ns. Khi có tranh chấp, cache line của futex word phải chuyển giữa các CPU, và thread có lúc phải ngủ rồi được đánh thức (mục 3.5 của [mutex.md](../../mutex.md)).
- **Mutex đệ quy chậm hơn một ít.** Ở bốn trong tám bản build, hai khoảng min-max tách hẳn nhau, và mutex đệ quy chậm hơn 5.0-7.4 ns mỗi cặp, tức 6-9%. Ở bốn bản còn lại, median cũng cao hơn (5.2-9.6 ns), nhưng hai khoảng chồng nhau nên không kết luận được. Lab không tìm nguyên nhân của khoảng chênh này.
- **Hai loại ngủ gần như nhau.** Ở `shift` 0, mỗi ô có 103-108 nghìn lần ngủ với `std::mutex` và 108-112 nghìn lần với mutex đệ quy. Ở cấp 1, chúng chờ bằng cùng một cách, qua futex word (mục 6.2).
- **Không lần tăng nào bị mất.** Biến đếm bằng đúng tổng số cặp ở mọi ô.

Lab chỉ đo tranh chấp ở cấp 1. Các cấp sau không có tranh chấp, vì chỉ chủ mới tới được chúng.

Vậy vài ns không phải lý do để chọn hay tránh mutex đệ quy. Lý do nằm ở thiết kế, là chủ đề của mục 11.

## 11. Thiết kế

Mutex đệ quy cho hàm lồng chạy ngay trong critical section của hàm ngoài. Việc đó đúng khi dữ liệu đang ở trạng thái dùng được, và sai khi hàm ngoài đang sửa dở. Mục này đi từ ca sai, tới cách bỏ lần lock lồng, rồi tới các trường hợp nên giữ nó.

### 11.1. Critical section đang dở

Code trong critical section dựa vào một điều: từ lúc lock tới lúc unlock, không code nào khác đụng vào dữ liệu. Nhờ vậy, hàm được kiểm một điều kiện rồi dùng nó vài dòng sau, hoặc để dữ liệu sai tạm thời rồi sửa lại trước khi unlock. Mutex đệ quy giữ điều đó với thread khác. Nó không giữ với hàm lồng của chính thread này, vì hàm lồng lock được ngay giữa chừng.

Chương trình dưới đây là một tài khoản có một bất biến (invariant), tức điều kiện phải đúng mỗi khi mutex tự do: `balance >= 0`. `withdraw()` kiểm số dư, gọi một callback, rồi mới trừ tiền. Callback gọi lại `withdraw()` một lần. Ba chế độ đầu chạy cùng code đó với mutex đệ quy, mutex thường và mutex kiểm lỗi (`ERRORCHECK`). Chế độ `fixed` trừ tiền và unlock xong mới gọi callback.

<details>
<summary>Code</summary>

```cpp
// A callback calls withdraw() again while the outer withdraw() is half done.
// The same class runs over three mutex types, then a class with a fixed order.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread withdraw.cpp -o withdraw
//   ./withdraw recursive      (also: errorcheck, fixed)
//   timeout 2 ./withdraw plain; echo "exit status: $?"
#include <pthread.h>

#include <cstdio>
#include <functional>
#include <mutex>
#include <string>
#include <system_error>

class errorcheck_mutex {
public:
    errorcheck_mutex() {
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
        pthread_mutex_init(&mtx, &attr);
        pthread_mutexattr_destroy(&attr);
    }
    ~errorcheck_mutex() { pthread_mutex_destroy(&mtx); }
    void lock() {
        if (int err = pthread_mutex_lock(&mtx)) {
            throw std::system_error(err, std::generic_category());
        }
    }
    void unlock() { pthread_mutex_unlock(&mtx); }

private:
    pthread_mutex_t mtx;
};

// Invariant: balance >= 0.
template <class Mutex>
class account {
public:
    std::function<void(int)> on_withdraw;  // set once, before any withdraw()

    bool withdraw(int amount) {
        std::lock_guard<Mutex> lk(mtx);
        if (balance < amount) {
            return false;
        }
        std::printf("  check passed: balance = %d\n", balance);
        on_withdraw(amount);  // foreign code runs between the check and the update
        balance -= amount;
        std::printf("  updated:      balance = %d\n", balance);
        return true;
    }

private:
    Mutex mtx;
    int balance = 100;
};

class fixed_account {
public:
    std::function<void(int)> on_withdraw;

    bool withdraw(int amount) {
        {
            std::lock_guard<std::mutex> lk(mtx);
            if (balance < amount) {
                return false;
            }
            std::printf("  check passed: balance = %d\n", balance);
            balance -= amount;
            std::printf("  updated:      balance = %d\n", balance);
        }
        on_withdraw(amount);  // the invariant holds and the mutex is free
        return true;
    }

private:
    std::mutex mtx;
    int balance = 100;
};

template <class Account>
static void run() {
    Account acc;
    bool nested = false;
    acc.on_withdraw = [&](int) {
        if (nested) {
            return;
        }
        nested = true;
        std::puts("callback: withdraw(80)");
        try {
            std::printf("callback: withdraw(80) -> %s\n", acc.withdraw(80) ? "true" : "false");
        } catch (const std::system_error& e) {
            std::printf("callback: lock() threw, code %d (%s)\n", e.code().value(), e.what());
        }
    };
    std::puts("main: withdraw(80)");
    std::printf("main: withdraw(80) -> %s\n", acc.withdraw(80) ? "true" : "false");
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);  // keep the output when timeout kills us
    std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "recursive") {
        run<account<std::recursive_mutex>>();
    } else if (mode == "plain") {
        run<account<std::mutex>>();
    } else if (mode == "errorcheck") {
        run<account<errorcheck_mutex>>();
    } else if (mode == "fixed") {
        run<fixed_account>();
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread withdraw.cpp -o withdraw
./withdraw recursive
# -> main: withdraw(80)
# ->   check passed: balance = 100
# -> callback: withdraw(80)
# ->   check passed: balance = 100
# ->   updated:      balance = 20
# -> callback: withdraw(80) -> true
# ->   updated:      balance = -60
# -> main: withdraw(80) -> true
timeout 2 ./withdraw plain; echo "exit status: $?"
# -> main: withdraw(80)
# ->   check passed: balance = 100
# -> callback: withdraw(80)
# -> exit status: 124
./withdraw errorcheck
# -> main: withdraw(80)
# ->   check passed: balance = 100
# -> callback: withdraw(80)
# -> callback: lock() threw, code 35 (Resource deadlock avoided)
# ->   updated:      balance = 20
# -> main: withdraw(80) -> true
./withdraw fixed
# -> main: withdraw(80)
# ->   check passed: balance = 100
# ->   updated:      balance = 20
# -> callback: withdraw(80)
# -> callback: withdraw(80) -> false
# -> main: withdraw(80) -> true
```

</details>

Bảng dưới đây là các bước của chế độ `recursive`, với hai lần gọi `withdraw(80)`:

<div align="center">

| Bước | Lần gọi | Việc | Số cấp | `balance` |
|---:|:---|:---|---:|---:|
| 1 | Ngoài | Lock, kiểm 100 >= 80: đủ tiền | 1 | 100 |
| 2 | Ngoài | Gọi callback, chưa trừ tiền | 1 | 100 |
| 3 | Trong | Lock thêm một cấp, kiểm 100 >= 80: đủ tiền | 2 | 100 |
| 4 | Trong | Trừ 80, unlock một cấp, trả `true` | 1 | 20 |
| 5 | Ngoài | Trừ 80, không kiểm lại | 1 | -60 |
| 6 | Ngoài | Unlock, trả `true` | 0 | -60 |

</div>

- **Mutex đệ quy: dữ liệu sai mà không có dấu hiệu nào.** Cả hai lần gọi trả `true`, và số dư là 100 - 80 - 80 = -60.
- **Mutex thường: treo ngay ở lần lock lồng.** Dòng cuối in ra là `callback: withdraw(80)`. `timeout` dừng chương trình sau 2 giây với mã 124. Theo chuẩn C++, ca này là undefined behavior (mục 4.2). Treo là hành vi của glibc.
- **Mutex kiểm lỗi: báo đúng chỗ lock lồng.** `pthread_mutex_lock()` trả mã 35, tức `EDEADLK`, và class trong lab đổi nó thành exception. Vì vậy loại này dùng để tìm các lần lock lồng trong code cũ. Mục 9.1 của [errorcheck_mutex.md](../errorcheck_mutex/errorcheck_mutex.md) có một class bọc cho việc đó.
- **Đổi thứ tự: đúng với mutex thường.** Khi callback chạy, tiền đã trừ và mutex đã tự do. Lần gọi lồng thấy số dư 20 và trả `false`.

Quy tắc cho mọi loại mutex: trước khi gọi code có thể quay lại class này, dữ liệu phải đúng bất biến, và hàm ngoài không dùng tiếp điều đã kiểm trước lời gọi. Khi quy tắc bị phá, mutex thường trên glibc làm chương trình treo, còn mutex đệ quy để chương trình chạy tiếp với dữ liệu sai.

### 11.2. Tách hàm đã giữ khóa

Khi lần gọi lồng nằm trong cùng một class, lần lock lồng bỏ được. Tách phần việc của hàm trong thành một hàm private không lock, chỉ được gọi khi đã giữ mutex. Mỗi hàm public lock một lần rồi gọi hàm private đó. Đoạn dưới đây chỉ là phác thảo:

```cpp
class counter {
public:
    void add() {
        std::lock_guard<std::mutex> g(m);
        add_locked();
    }
    void add_batch() {
        std::lock_guard<std::mutex> g(m);
        for (int i = 0; i < 100; ++i) add_locked();
    }

private:
    void add_locked() { ++value; }  // the caller holds m
    std::mutex m;
    long value = 0;
};
```

- **Điều kiện gọi nằm trong tên hàm.** Hậu tố `_locked` nhắc rằng nơi gọi phải đang giữ mutex. Hàm private nên code ngoài class không gọi nhầm được.
- **Mutex thường là đủ.** Không có cấp 2, nên `unlock()` giữa chừng làm mutex tự do (mục 8.1), và condition variable dùng được (mục 8.2).
- **Cần sửa được cả hai hàm.** Khi lần gọi lồng đi qua code của người khác, như ở mục 15.2 và 16.1, cách này không dùng được.

Bỏ lần lock lồng cũng bớt một ít thời gian. Trong chương trình dưới đây, hàm ngoài lock một lần rồi gọi hàm trong 100 lần. Ở A, hàm trong lock lại mutex đệ quy. Ở B, hàm trong là `add_locked()`. Chương trình chạy bằng script ở mục 10.1. Phần `objdump` ở cuối Output cho thấy cả hai hàm trong đều là hàm riêng, không bị nhúng vào vòng lặp.

<details>
<summary>Code (batch.cpp)</summary>

```cpp
// The price of recursion in a design. An outer function takes the lock once and
// calls an inner function 100 times.
//   A: the inner function locks again (std::recursive_mutex, level 2)
//   B: the inner function is add_locked(): the caller must hold the lock, the
//      function does not lock (std::mutex)
// A second thread exists and sleeps, as in a program that needs a lock. Build
// and run on CPU 6:
//   ./bench.sh batch 6

#include <pthread.h>
#include <sched.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>

constexpr int runs = 10;
constexpr int batch = 100;

class counter_a {
public:
    [[gnu::noinline]] void add() {
        std::lock_guard<std::recursive_mutex> g(m);
        ++value;
    }
    [[gnu::noinline]] void add_batch() {
        std::lock_guard<std::recursive_mutex> g(m);
        for (int i = 0; i < batch; ++i) add();
    }
    long value = 0;

private:
    std::recursive_mutex m;
};

class counter_b {
public:
    [[gnu::noinline]] void add_batch() {
        std::lock_guard<std::mutex> g(m);
        for (int i = 0; i < batch; ++i) add_locked();
    }
    long value = 0;

private:
    [[gnu::noinline]] void add_locked() { ++value; }
    std::mutex m;
};

template <class Counter>
double ns_per_add(long batches) {
    static Counter c;
    long before = c.value;
    auto t0 = std::chrono::steady_clock::now();
    for (long i = 0; i < batches; ++i) c.add_batch();
    std::chrono::duration<double, std::nano> d = std::chrono::steady_clock::now() - t0;
    if (c.value - before != batches * batch) std::abort();
    return d.count() / (batches * batch);
}

int main(int argc, char** argv) {
    long batches = argc > 1 ? std::atol(argv[1]) : 1000000;
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(6, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof set, &set) != 0) return 1;
    std::thread([] { for (;;) pause(); }).detach();

    double ns[2][runs];
    std::printf("ns per inner call, %ld batches of %d calls per cell\n", batches, batch);
    std::printf("%-7s %14s %14s\n", "run", "A: lock again", "B: add_locked");
    for (int r = 0; r < runs; ++r) {
        for (int k = 0; k < 2; ++k) {  // alternating order
            int c = (r + k) % 2;
            ns[c][r] = c == 0 ? ns_per_add<counter_a>(batches) : ns_per_add<counter_b>(batches);
        }
        std::printf("%-7d %14.2f %14.2f\n", r + 1, ns[0][r], ns[1][r]);
    }
    for (auto& col : ns) std::sort(col, col + runs);
    auto median = [](double* c) { return (c[runs / 2 - 1] + c[runs / 2]) / 2; };
    std::printf("%-7s %14.2f %14.2f\n", "median", median(ns[0]), median(ns[1]));
    std::printf("%-7s %14.2f %14.2f\n", "min", ns[0][0], ns[1][0]);
    std::printf("%-7s %14.2f %14.2f\n", "max", ns[0][runs - 1], ns[1][runs - 1]);
}
```

</details>

<details>
<summary>Output</summary>

```bash
flock /tmp/lab.lock ./bench.sh batch 6
# -> CPU 6, SMT siblings 6-7, governor powersave
# -> load average 6.08 4.79 4.70
# -> ns per inner call, 1000000 batches of 100 calls per cell
# -> run      A: lock again  B: add_locked
# -> 1                 4.73           0.82
# -> 2                 4.42           0.83
# -> 3                 4.32           0.78
# -> 4                 4.32           0.79
# -> 5                 4.18           0.76
# -> 6                 4.24           0.76
# -> 7                 4.20           0.76
# -> 8                 4.17           0.76
# -> 9                 4.11           0.74
# -> 10                4.13           0.74
# -> median            4.22           0.76
# -> min               4.11           0.74
# -> max               4.73           0.83
# -> shift
# -> 0     median            4.22           0.76
# -> 0     min               4.11           0.74
# -> 0     max               4.73           0.83
# -> 8     median            4.10           0.75
# -> 8     min               3.99           0.72
# -> 8     max               4.44           0.83
# -> 16    median            5.08           0.86
# -> 16    min               4.45           0.76
# -> 16    max               7.32           0.93
# -> 24    median            8.20           0.82
# -> 24    min               6.48           0.79
# -> 24    max               8.71           1.00
# -> 32    median            7.67           0.87
# -> 32    min               6.78           0.74
# -> 32    max               9.48           1.04
# -> 40    median            6.79           0.74
# -> 40    min               6.44           0.73
# -> 40    max               7.56           0.81
# -> 48    median            6.54           0.73
# -> 48    min               6.14           0.72
# -> 48    max               8.99           0.92
# -> 56    median            6.19           0.73
# -> 56    min               6.11           0.72
# -> 56    max               6.57           0.75
objdump -d --no-show-raw-insn batch | sed -n '/<_ZN9counter_a3addEv>:/,/unlock@plt/p; /<_ZN9counter_b10add_lockedEv>:/,/ret/p'
# -> 0000000000001eb8 <_ZN9counter_a3addEv>:
# ->     1eb8:	endbr64 
# ->     1ebc:	push   %rbp
# ->     1ebd:	lea    0x8(%rdi),%rbp
# ->     1ec1:	push   %rbx
# ->     1ec2:	mov    %rdi,%rbx
# ->     1ec5:	mov    %rbp,%rdi
# ->     1ec8:	sub    $0x8,%rsp
# ->     1ecc:	call   1250 <pthread_mutex_lock@plt>
# ->     1ed1:	test   %eax,%eax
# ->     1ed3:	jne    1ee7 <_ZN9counter_a3addEv+0x2f>
# ->     1ed5:	addq   $0x1,(%rbx)
# ->     1ed9:	add    $0x8,%rsp
# ->     1edd:	mov    %rbp,%rdi
# ->     1ee0:	pop    %rbx
# ->     1ee1:	pop    %rbp
# ->     1ee2:	jmp    11d0 <pthread_mutex_unlock@plt>
# -> 0000000000001ff8 <_ZN9counter_b10add_lockedEv>:
# ->     1ff8:	endbr64 
# ->     1ffc:	addq   $0x1,(%rdi)
# ->     2000:	ret    
```

</details>

- **Lock lại tốn 4.1-8.2 ns mỗi lần gọi, `add_locked()` tốn 0.73-0.87 ns.** Đó là khoảng của tám median. Hai khoảng min-max không chồng nhau ở bản build nào. Ở A, giá là 4.10-5.08 ns tại `shift` 0, 8, 16 và 6.19-8.20 ns tại năm `shift` còn lại. Hai mức này đi theo địa chỉ của code, như ở mục 10.1. Lab này không đếm uop.
- **Phần chênh chỉ đáng kể khi hàm trong rất ngắn.** Hàm trong ở đây chỉ cộng một biến. Ở `shift` 0, 100 lần gọi tốn khoảng 422 ns ở A và 76 ns ở B.

Vì vậy lý do chính để tách hàm vẫn là thiết kế: đọc tên hàm là biết ai lock, và mỗi mutex chỉ có một cấp.

### 11.3. Trường hợp dùng mutex đệ quy

Mutex đệ quy hợp khi có đủ hai điều. Một là dữ liệu đúng bất biến ở mọi chỗ mà hàm lồng có thể chạy. Hai là lần gọi lồng thuộc về thiết kế, hoặc đi qua code không sửa được. Hai ví dụ dưới đây có đủ cả hai điều.

**Hợp đồng API cho phép gọi lồng.** Mỗi `FILE` có một lock riêng. POSIX yêu cầu các hàm đọc và ghi stream tự lock nó, trừ các hàm có tên kết thúc bằng `_unlocked`. Lock này phải cho một thread giữ nhiều lần cùng lúc ([POSIX XSH 2.5](https://pubs.opengroup.org/onlinepubs/9799919799/functions/V2_chap02.html#tag_16_05)). Yêu cầu thứ hai có lý do. `fprintf()` tự lock thì từng lần gọi được an toàn, nhưng thread khác vẫn ghi được vào giữa một bản ghi gồm ba lần gọi. Muốn giữ stream qua cả bản ghi, thread gọi [`flockfile`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/flockfile.html) trước, rồi gọi `fprintf()` như thường. Lần lock của `fprintf()` khi đó là cấp 2.

Chương trình dưới đây có hai phần. `levels` đọc lock của một `FILE` ở từng cấp, kể cả từ trong callback ghi của stream. `mix` cho bốn thread ghi các bản ghi gồm ba lần `fprintf()`, có và không có `flockfile()`, rồi đếm số dòng bị trộn. Script đi kèm in điều kiện đo rồi ghim chương trình vào CPU.

<details>
<summary>Code (stdio_lock.cpp)</summary>

```cpp
// Every FILE has a recursive lock.
//   levels: read the lock of a stream at each level, also from inside its write callback
//   mix:    4 threads write records of three fprintf() calls to one file, without and
//           with flockfile() around the record; count the lines that are mixed
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread stdio_lock.cpp -o stdio_lock
//   ./stdio_lock levels; taskset -c 0,3,6,10 ./stdio_lock mix
#include <pthread.h>
#include <stdio.h>

#include <string>
#include <thread>
#include <vector>

// Same layout as _IO_lock_t in glibc 2.35, sysdeps/nptl/stdio-lock.h.
struct stream_lock {
    int lock;
    int cnt;
    void* owner;
};

static void show(const char* where, FILE* f) {
    const auto* l = reinterpret_cast<const stream_lock*>(f->_lock);
    const char* owner = "other";
    if (l->owner == nullptr) {
        owner = "none";
    } else if (l->owner == reinterpret_cast<void*>(pthread_self())) {
        owner = "this thread";
    }
    printf("%-34s lock = %d, cnt = %d, owner = %s\n", where, l->lock, l->cnt, owner);
}

// The cookie points to the stream itself, so the callback can read its lock.
static ssize_t on_write(void* cookie, const char*, size_t size) {
    show("  write callback", *static_cast<FILE**>(cookie));
    return static_cast<ssize_t>(size);
}

static void levels() {
    FILE* f = nullptr;
    cookie_io_functions_t io = {};
    io.write = on_write;
    f = fopencookie(&f, "w", io);
    setvbuf(f, nullptr, _IOLBF, BUFSIZ);  // "\n" makes fprintf() call on_write()
    show("new stream", f);
    puts("fprintf(line)");
    fprintf(f, "line\n");
    show("after fprintf", f);
    flockfile(f);
    show("flockfile #1", f);
    flockfile(f);
    show("flockfile #2", f);
    puts("fprintf(line)");
    fprintf(f, "line\n");
    puts("fprintf(no newline), fflush");
    fprintf(f, "text");
    fflush(f);
    show("after fflush", f);
    funlockfile(f);
    show("funlockfile #1", f);
    funlockfile(f);
    show("funlockfile #2", f);
    fclose(f);
}

constexpr int writers = 4;
constexpr int records = 20000;

static int mixed_lines(bool keep_lock) {
    FILE* f = fopen("records.txt", "w+");
    std::vector<std::thread> threads;
    for (int t = 0; t < writers; ++t) {
        threads.emplace_back([f, t, keep_lock] {
            for (int i = 0; i < records; ++i) {
                if (keep_lock) {
                    flockfile(f);
                }
                fprintf(f, "%d:%d ", t, i);
                fprintf(f, "%d:%d ", t, i);
                fprintf(f, "%d:%d\n", t, i);
                if (keep_lock) {
                    funlockfile(f);
                }
            }
        });
    }
    for (std::thread& t : threads) {
        t.join();
    }
    rewind(f);
    int mixed = 0;
    char line[4096];
    while (fgets(line, sizeof line, f)) {
        // A whole record is the same "thread:number" three times.
        std::string text = line;
        std::string part = text.substr(0, text.find_first_of(" \n"));
        mixed += text != part + " " + part + " " + part + "\n";
    }
    fclose(f);
    return mixed;
}

int main(int argc, char** argv) {
    if (argc > 1 && std::string(argv[1]) == "levels") {
        levels();
        return 0;
    }
    printf("mixed lines of %d\n", writers * records);
    for (int run = 1; run <= 10; ++run) {
        int without = mixed_lines(false);
        int with = mixed_lines(true);
        printf("run %2d: without flockfile %5d, with flockfile %d\n", run, without, with);
    }
}
```

</details>

<details>
<summary>Code (timed.sh)</summary>

```bash
#!/bin/bash
# Print the test conditions, then run a command on the given CPUs.
# Usage: ./timed.sh 6,10 ./prog args...
cpus=$1
shift
for c in ${cpus//,/ }; do
    d=/sys/devices/system/cpu/cpu$c
    echo "cpu $c: SMT siblings $(cat $d/topology/thread_siblings_list), governor $(cat $d/cpufreq/scaling_governor)"
done
echo "load average: $(cut -d' ' -f1-3 /proc/loadavg)"
taskset -c "$cpus" "$@"
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread stdio_lock.cpp -o stdio_lock
./stdio_lock levels
# -> new stream                         lock = 0, cnt = 0, owner = none
# -> fprintf(line)
# ->   write callback                   lock = 1, cnt = 1, owner = this thread
# -> after fprintf                      lock = 0, cnt = 0, owner = none
# -> flockfile #1                       lock = 1, cnt = 1, owner = this thread
# -> flockfile #2                       lock = 1, cnt = 2, owner = this thread
# -> fprintf(line)
# ->   write callback                   lock = 1, cnt = 3, owner = this thread
# -> fprintf(no newline), fflush
# ->   write callback                   lock = 1, cnt = 3, owner = this thread
# -> after fflush                       lock = 1, cnt = 2, owner = this thread
# -> funlockfile #1                     lock = 1, cnt = 1, owner = this thread
# -> funlockfile #2                     lock = 0, cnt = 0, owner = none
flock /tmp/lab.lock ./timed.sh 0,3,6,10 ./stdio_lock mix
# -> cpu 0: SMT siblings 0,5, governor powersave
# -> cpu 3: SMT siblings 3-4, governor powersave
# -> cpu 6: SMT siblings 6-7, governor powersave
# -> cpu 10: SMT siblings 10-11, governor powersave
# -> load average: 3.68 4.54 4.79
# -> mixed lines of 80000
# -> run  1: without flockfile 54091, with flockfile 0
# -> run  2: without flockfile 53539, with flockfile 0
# -> run  3: without flockfile 53580, with flockfile 0
# -> run  4: without flockfile 56946, with flockfile 0
# -> run  5: without flockfile 57542, with flockfile 0
# -> run  6: without flockfile 57284, with flockfile 0
# -> run  7: without flockfile 57730, with flockfile 0
# -> run  8: without flockfile 56516, with flockfile 0
# -> run  9: without flockfile 56092, with flockfile 0
# -> run 10: without flockfile 56874, with flockfile 0
```

</details>

- **`fprintf()` chạy ở cấp 3.** Thread gọi `flockfile()` hai lần, và `fprintf()` lock thêm một cấp ([`vfprintf-internal.c`, dòng 1258-1260](https://github.com/bminor/glibc/blob/glibc-2.35/stdio-common/vfprintf-internal.c#L1258-L1260)), nên callback thấy `cnt = 3`. Nếu lock này không đệ quy, `fprintf()` sẽ chờ chính thread của nó. Đó là suy ra từ source, lab không chạy ca này.
- **Thuật toán giống mục 5.1.** Khi `owner` là thread này, lock chỉ tăng `cnt`. Unlock xóa `owner` trước khi unlock futex word ([`stdio-lock.h`, dòng 37-46](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/stdio-lock.h#L37-L46) và [dòng 67-74](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/stdio-lock.h#L67-L74)). Khác một điểm: `owner` là địa chỉ `struct pthread` của thread, không phải TID.
- **Giữ stream qua cả bản ghi thì không dòng nào bị trộn.** Không có `flockfile()`, 53539-57730 trong 80000 dòng bị trộn ở mỗi lần chạy. Có `flockfile()`, con số là 0 ở cả 10 lần.

stdio cũng có sẵn bản không lock của mục 11.2. `putc_unlocked()` chỉ an toàn khi thread gọi đang giữ stream ([`getc_unlocked`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/getc_unlocked.html)). Chương trình dưới đây ghi 50 triệu ký tự theo ba cách, mỗi cách 10 lần:

<details>
<summary>Code (putc_cost.cpp)</summary>

```cpp
// Cost of one character through stdio, written to /dev/null:
//   putc              putc(), the caller holds nothing
//   flockfile+putc    putc() inside one flockfile()
//   flockfile+unlocked  putc_unlocked() inside one flockfile()
// "1": the process never had a second thread. "2": a second thread sleeps.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread putc_cost.cpp -o putc_cost
//   taskset -c 6 ./putc_cost 1; taskset -c 6 ./putc_cost 2
#include <stdio.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

constexpr int chars = 50000000;
constexpr int runs = 10;
constexpr int need_lock = 128;  // _IO_FLAGS2_NEED_LOCK, glibc 2.35, libio/libio.h

static char buffer[1 << 20];

static void put_all(FILE* f) {
    for (int i = 0; i < chars; ++i) {
        putc('x', f);
    }
}

static void put_all_unlocked(FILE* f) {
    for (int i = 0; i < chars; ++i) {
        putc_unlocked('x', f);
    }
}

struct cell {
    const char* name;
    bool hold;
    void (*put)(FILE*);
    int flag = 0;
    std::vector<double> ns = {};
};

static void measure(cell& c) {
    FILE* f = fopen("/dev/null", "w");
    setvbuf(f, buffer, _IOFBF, sizeof buffer);
    if (c.hold) {
        flockfile(f);
    }
    c.flag = (f->_flags2 & need_lock) != 0;
    auto start = std::chrono::steady_clock::now();
    c.put(f);
    std::chrono::duration<double, std::nano> took = std::chrono::steady_clock::now() - start;
    if (c.hold) {
        funlockfile(f);
    }
    fclose(f);
    c.ns.push_back(took.count() / chars);
}

int main(int argc, char** argv) {
    bool two = argc > 1 && std::string(argv[1]) == "2";
    if (two) {
        std::thread([] { pause(); }).detach();
    }
    std::vector<cell> cells = {
        {"putc", false, put_all},
        {"flockfile+putc", true, put_all},
        {"flockfile+unlocked", true, put_all_unlocked},
    };
    for (int run = 0; run < runs; ++run) {
        for (size_t i = 0; i < cells.size(); ++i) {
            measure(cells[(run + i) % cells.size()]);
        }
    }
    printf("%s, %d runs, ns per character\n", two ? "second thread asleep" : "one thread", runs);
    for (cell& c : cells) {
        std::sort(c.ns.begin(), c.ns.end());
        double median = (c.ns[runs / 2 - 1] + c.ns[runs / 2]) / 2;
        printf("  %-19s NEED_LOCK = %d, median %5.2f, min %5.2f, max %5.2f\n", c.name, c.flag, median, c.ns.front(), c.ns.back());
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread putc_cost.cpp -o putc_cost
flock /tmp/lab.lock ./timed.sh 6 ./putc_cost 1
# -> cpu 6: SMT siblings 6-7, governor powersave
# -> load average: 3.68 4.54 4.79
# -> one thread, 10 runs, ns per character
# ->   putc                NEED_LOCK = 0, median  1.37, min  1.35, max  1.48
# ->   flockfile+putc      NEED_LOCK = 1, median  2.30, min  2.26, max  4.65
# ->   flockfile+unlocked  NEED_LOCK = 1, median  0.48, min  0.46, max  0.81
flock /tmp/lab.lock ./timed.sh 6 ./putc_cost 2
# -> cpu 6: SMT siblings 6-7, governor powersave
# -> load average: 3.79 4.55 4.79
# -> second thread asleep, 10 runs, ns per character
# ->   putc                NEED_LOCK = 1, median 11.74, min 11.56, max 12.07
# ->   flockfile+putc      NEED_LOCK = 1, median  2.32, min  2.27, max  2.51
# ->   flockfile+unlocked  NEED_LOCK = 1, median  0.47, min  0.46, max  0.49
objdump -d --no-show-raw-insn putc_cost | grep -c 'call.*<putc@plt>'
# -> 1
objdump -d --no-show-raw-insn putc_cost | grep -c 'call.*<putc_unlocked@plt>'
# -> 0
objdump -d --no-show-raw-insn --disassemble=_IO_putc /lib/x86_64-linux-gnu/libc.so.6 | grep -E 'testb|cmpxchg|xchg|%fs'
# ->    87d41:	testb  $0x80,0x74(%rsi)
# ->    87d94:	xchg   %edx,(%rdi)
# ->    87db0:	mov    %fs:0x10,%r12
# ->    87dcb:	lock cmpxchg %edx,(%rdi)
```

</details>

Mỗi số trong bảng dưới đây là median của 10 lần chạy:

<div align="center">

| Cách ghi một ký tự | Process một thread (ns) | Có thêm một thread ngủ (ns) |
|:---|---:|---:|
| `putc()` | 1.37 | 11.74 |
| `putc()` trong `flockfile()` | 2.30 | 2.32 |
| `putc_unlocked()` trong `flockfile()` | 0.48 | 0.47 |

</div>

- **Giữ sẵn một cấp làm `putc()` rẻ đi khoảng năm lần.** Khi process có hai thread, `putc()` tự lock và unlock cho từng ký tự, tốn 11.74 ns. Trong `flockfile()`, nó chỉ tăng rồi giảm `cnt`, tốn 2.32 ns.
- **`putc_unlocked()` rẻ thêm gần năm lần**, còn 0.47 ns. Nó bỏ cả phần đếm cấp lẫn lần gọi hàm: compiler nhúng nó vào nơi gọi, và `objdump` đếm được 0 lời gọi. Đổi lại, `putc_unlocked()` không kiểm được nơi gọi có đang giữ stream không.
- **Process một thread có lối tắt.** `putc()` bỏ qua lock khi stream chưa có cờ `NEED_LOCK` ([`putc.c`, dòng 28-29](https://github.com/bminor/glibc/blob/glibc-2.35/libio/putc.c#L28-L29)). Đó là lệnh `testb` trong Output. `flockfile()` bật cờ này ([`flockfile.c`, dòng 25](https://github.com/bminor/glibc/blob/glibc-2.35/stdio-common/flockfile.c#L25)), nên hàng thứ hai không có lối tắt.

**Đọc, kiểm rồi ghi trong một lần giữ.** SMC (mục 8.1) giữ trạng thái đồng bộ của Secure Storage trong một biến. `SetSecurityStorageStatus()` ghi trạng thái mới và gửi nó lên UI. Hàm này tự lock `statusMutex` ([dòng 263](code/mdd/smc/SecurityStorage.cpp#L263)), một `std::recursive_mutex`. Hơn 50 dòng trong file gọi hàm này. Hàm báo tiến độ thì phải làm ba bước liền nhau: đọc trạng thái, kiểm xem còn đang đồng bộ không, rồi ghi lại chính trạng thái đó kèm phần trăm mới ([`SecurityStorage.cpp`, dòng 351-366](code/mdd/smc/SecurityStorage.cpp#L351-L366)):

```cpp
void reportSyncProgress(int percent, int remainingSeconds) {
...
    std::lock_guard lock(SecurityStorageGlobal::statusMutex);
    const auto state = SecurityStorageGlobal::status.first;
...
    if (!isSyncState(state))
        return; // e.g. an error the sync just set: a late report must not replace it
...
    SetSecurityStorageStatus(state, data, false);
}
```

Nếu mutex tự do ở giữa ba bước, thread khác ghi được trạng thái mới vào đó, rồi báo cáo muộn ghi đè lên. Vì vậy `reportSyncProgress()` giữ một cấp qua cả ba bước, và `SetSecurityStorageStatus()` lấy cấp thứ hai. Comment ở chỗ khai báo nêu đúng lý do này ([dòng 77-79](code/mdd/smc/SecurityStorage.cpp#L77-L79)).

Chương trình dưới đây là mô hình của tình huống đó. Một thread báo tiến độ bốn lần, còn một thread đặt `error` gần như cùng lúc. `split` unlock sau bước đọc. `recursive` giữ mutex qua cả ba bước. `plain` là code của `recursive` với `std::mutex`. Chương trình chạy bằng script đo ở trên.

<details>
<summary>Code (read_check_set.cpp)</summary>

```cpp
// A progress report reads the state, checks it, then sets the same state again.
// Another thread sets `error` at about the same time. Does `error` survive?
//   split:     report() unlocks after the read, set_state() locks again
//   recursive: report() holds the mutex over all three steps
//   plain:     the code of `recursive` with std::mutex
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread read_check_set.cpp -o read_check_set
//   taskset -c 6,10 ./read_check_set split; taskset -c 6,10 ./read_check_set recursive
//   timeout 1 ./read_check_set plain; echo "exit status: $?"
#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>

enum class sync_state { syncing, error };

template <class Mutex, bool hold>
class sync_status {
public:
    // Locks by itself: most callers call it alone.
    void set_state(sync_state next, int next_percent) {
        std::lock_guard<Mutex> lk(mtx);
        state = next;
        percent = next_percent;
    }

    // Returns true when it has set the state again.
    bool report(int next_percent) {
        std::unique_lock<Mutex> lk(mtx);
        const sync_state now = state;  // read
        if (!hold) {
            lk.unlock();
        }
        if (now != sync_state::syncing) {  // check
            return false;
        }
        set_state(now, next_percent);  // set
        return true;
    }

    sync_state get_state() {
        std::lock_guard<Mutex> lk(mtx);
        return state;
    }

private:
    Mutex mtx;
    sync_state state = sync_state::syncing;
    int percent = 0;
};

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof set, &set);
}

constexpr int rounds = 200000;
constexpr int reports = 4;

struct counts {
    int seen = 0;   // rounds where error arrived between two reports
    int wrong = 0;  // rounds that did not end in error
};

template <class Mutex, bool hold>
static counts run() {
    static bool first = true;
    sync_status<Mutex, hold> status;
    std::atomic<int> started{0};
    std::atomic<int> finished{0};
    std::thread failing([&] {
        pin(10);
        for (int i = 1; i <= rounds; ++i) {
            while (started.load() != i) {
            }
            status.set_state(sync_state::error, 0);
            finished = i;
        }
    });
    counts n;
    for (int i = 1; i <= rounds; ++i) {
        status.set_state(sync_state::syncing, 0);
        started = i;
        int sets = 0;
        for (int percent = 1; percent <= reports; ++percent) {
            sets += status.report(percent);
            if (first) {
                std::puts("  first report() returned");
                first = false;
            }
        }
        while (finished.load() != i) {
        }
        n.seen += sets > 0 && sets < reports;
        n.wrong += status.get_state() != sync_state::error;
    }
    failing.join();
    return n;
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);  // keep the output when timeout kills us
    std::string mode = argc > 1 ? argv[1] : "";
    pin(6);
    std::printf("%s, %d rounds per run\n", mode.c_str(), rounds);
    counts total;
    constexpr int runs = 7;
    for (int r = 1; r <= runs; ++r) {
        counts n;
        if (mode == "split") {
            n = run<std::recursive_mutex, false>();
        } else if (mode == "recursive") {
            n = run<std::recursive_mutex, true>();
        } else {
            n = run<std::mutex, true>();
        }
        std::printf("  run %d: error seen by a report %6d, final state wrong %6d\n", r, n.seen, n.wrong);
        total.seen += n.seen;
        total.wrong += n.wrong;
    }
    std::printf("  total: error seen by a report %6d, final state wrong %6d of %d\n", total.seen, total.wrong, runs * rounds);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread read_check_set.cpp -o read_check_set
flock /tmp/lab.lock ./timed.sh 6,10 ./read_check_set split
# -> cpu 6: SMT siblings 6-7, governor powersave
# -> cpu 10: SMT siblings 10-11, governor powersave
# -> load average: 3.89 4.64 4.83
# -> split, 200000 rounds per run
# ->   first report() returned
# ->   run 1: error seen by a report  80170, final state wrong  93491
# ->   run 2: error seen by a report  94979, final state wrong  77290
# ->   run 3: error seen by a report  93838, final state wrong  80223
# ->   run 4: error seen by a report  97390, final state wrong  73537
# ->   run 5: error seen by a report 100640, final state wrong  68236
# ->   run 6: error seen by a report  98376, final state wrong  69801
# ->   run 7: error seen by a report  96334, final state wrong  75636
# ->   total: error seen by a report 661727, final state wrong 538214 of 1400000
flock /tmp/lab.lock ./timed.sh 6,10 ./read_check_set recursive
# -> cpu 6: SMT siblings 6-7, governor powersave
# -> cpu 10: SMT siblings 10-11, governor powersave
# -> load average: 3.90 4.63 4.82
# -> recursive, 200000 rounds per run
# ->   first report() returned
# ->   run 1: error seen by a report  26406, final state wrong      0
# ->   run 2: error seen by a report  32777, final state wrong      0
# ->   run 3: error seen by a report  23584, final state wrong      0
# ->   run 4: error seen by a report  22817, final state wrong      0
# ->   run 5: error seen by a report  22501, final state wrong      0
# ->   run 6: error seen by a report  22603, final state wrong      0
# ->   run 7: error seen by a report  24064, final state wrong      0
# ->   total: error seen by a report 174752, final state wrong      0 of 1400000
timeout 1 ./read_check_set plain; echo "exit status: $?"
# -> plain, 200000 rounds per run
# -> exit status: 124
for i in $(seq 20); do timeout 1 ./read_check_set plain > plain$i.txt; echo "exit $?, 'returned' lines: $(grep -c returned plain$i.txt)"; done | sort | uniq -c
# ->      20 exit 124, 'returned' lines: 0
```

</details>

Ở `split`, `error` mất theo thứ tự sau:

<div align="center">

| Bước | Thread báo tiến độ | Thread báo lỗi | `state` |
|---:|:---|:---|:---|
| 1 | Lock, đọc `syncing`, unlock | | `syncing` |
| 2 | | Lock, ghi `error`, unlock | `error` |
| 3 | Kiểm giá trị đã đọc: vẫn là `syncing` | | `error` |
| 4 | Lock, ghi lại `syncing`, unlock | | `syncing` |

</div>

- **`split` mất `error` ở cả 7 lần chạy**, từ 68236 tới 93491 lượt trên mỗi 200000 lượt. Mọi lần đọc và ghi đều có lock, nên đây không phải data race. Lỗi là điều đã kiểm không còn đúng lúc ghi.
- **`recursive` không mất lượt nào trong 1400000 lượt.** Thread kia chỉ ghi được `error` trước bước đọc hoặc sau bước ghi. Trong 174752 lượt, `error` tới giữa hai lần báo, nên con số 0 không phải do hai thread không gặp nhau.
- **`plain` treo ngay ở lần báo đầu tiên**, cả 20 lần chạy. `report()` giữ `std::mutex` rồi gọi `set_state()`, và `set_state()` lock lại chính nó.
- **Lần gọi lồng ở đây an toàn.** `report()` mới chỉ đọc, chưa sửa gì, nên không rơi vào ca của mục 11.1.

Số lượt mất phụ thuộc lúc hai thread gặp nhau, không nói gì về sản phẩm. Mô hình này chỉ giữ phần mutex. Trong SMC, `SetSecurityStorageStatus()` còn tự kiểm khi trạng thái đang là `Error`: nó bỏ qua phần lớn trạng thái mới, trừ vài trạng thái được cho phép ([dòng 264-272](code/mdd/smc/SecurityStorage.cpp#L264-L272)). Tách một hàm `set_state_locked()` như mục 11.2 cũng giữ được ba bước liền nhau.

Ngoài hai ví dụ trên, phần giải thích của POSIX nêu một chỗ dùng nữa: chuyển đổi code cũ, nơi khó vạch rõ ranh giới đồng bộ ([POSIX XRAT B.2.9](https://pubs.opengroup.org/onlinepubs/9799919799/xrat/V4_xsh_chap01.html#tag_22_02_09_08)). David Butenhof kể rằng ông viết mutex đệ quy để chứng minh một ý về attributes object của POSIX (biến `attr` ở mục 3): thêm được loại mutex mới mà đường lock thường vẫn đơn giản. Nó đi vào thư viện DCE threads, rồi về sau The Open Group đưa nó vào UNIX 98. Theo ông, nó hữu ích khi thử thêm thread vào một thư viện có sẵn, và việc chưa xong khi chưa bỏ hết chúng ([bài viết năm 2005, bản chép lại](http://zaval.org/resources/library/butenhof1.html)). Đó là ý kiến của một tác giả, không phải yêu cầu của chuẩn.

Bảng dưới đây gom các lựa chọn của mục này và của những mục khác:

<div align="center">

| Tình huống | Cách làm | Mục |
|:---|:---|:---|
| Hàm public gọi hàm public khác của cùng class | Mutex thường, tách hàm `_locked` | 11.2 |
| Callback có thể quay lại class | Sửa xong dữ liệu, unlock, rồi mới gọi | 11.1 |
| Các bước phải liền nhau, một bước tự lock | Mutex đệ quy, hoặc tách hàm `_locked` | 11.3, 15.1 |
| API cho phép gọi lồng | Mutex đệ quy | 11.3 |
| Lần gọi lồng đi qua code không sửa được | Mutex đệ quy, dữ liệu phải đúng bất biến trước lời gọi | 15.2, 16.1 |
| Cần condition variable, hoặc cần unlock giữa chừng | Mutex thường | 8.1, 8.2 |
| Cần nhiều mutex | Lấy hết ở hàm ngoài cùng | 9.2 |
| Tìm lần lock lồng trong code cũ | Mutex kiểm lỗi, khi chạy test | 11.1 |

</div>

## 12. Debug

Khi chương trình treo ở một mutex đệ quy, cần biết hai điều: thread nào là chủ, và chủ còn giữ mấy cấp. Cả hai nằm trong 12 byte đầu của mutex (mục 6.1), nên đọc được từ một process đang treo. Cách dùng gdb nói chung nằm ở mục 13 của [tool.md](../../../tool.md).

### 12.1. Tìm chủ và số cấp

Trong chương trình dưới đây, `import_file()` lock mutex rồi `return` sớm khi file rỗng, và quên unlock trên nhánh đó. Thread `status` sau đó treo ở `lock()`. Các lệnh gdb trong Output đi từ thread đang chờ tới chỗ sai.

<details>
<summary>Code</summary>

```cpp
// A worker leaks two levels of a recursive mutex: import_file() returns early
// without unlock(). The status thread then hangs in lock(). Build and run:
//   g++ -std=c++17 -O2 -g -Wall -Wextra -pthread stuck.cpp -o stuck && ./stuck

#include <pthread.h>
#include <sys/prctl.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>

using namespace std::chrono_literals;

static std::recursive_mutex state_mutex;
static int imported = 0;

static bool import_file(const std::string& text) {
    state_mutex.lock();
    if (text.empty()) {
        return false;  // bug: this path does not unlock
    }
    ++imported;
    state_mutex.unlock();
    return true;
}

static void import_batch() {
    std::lock_guard<std::recursive_mutex> guard(state_mutex);
    for (const char* text : {"id,name", "", "id,size", ""}) {
        if (!import_file(text)) {
            std::printf("worker: skipped an empty file\n");
        }
    }
}

static void worker() {
    pthread_setname_np(pthread_self(), "worker");
    import_batch();
    std::printf("worker: batch done, waiting for the next one\n");
    for (;;) {
        std::this_thread::sleep_for(100ms);
    }
}

static void status() {
    pthread_setname_np(pthread_self(), "status");
    std::this_thread::sleep_for(500ms);
    std::printf("status: calling lock()\n");
    std::lock_guard<std::recursive_mutex> guard(state_mutex);
    std::printf("status: %d files imported\n", imported);
}

int main() {
    prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY);  // lets gdb attach when ptrace_scope is 1
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::printf("pid %d\n", getpid());
    std::thread worker_thread(worker);
    std::thread status_thread(status);
    status_thread.join();
    worker_thread.join();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -g -Wall -Wextra -pthread stuck.cpp -o stuck
timeout 60 ./stuck > log.txt &
sleep 1; cat log.txt
# -> pid 415355
# -> worker: skipped an empty file
# -> worker: skipped an empty file
# -> worker: batch done, waiting for the next one
# -> status: calling lock()
gdb -q -batch -p 415355 -ex 'set print frame-arguments none' -ex 'info threads' 2>/dev/null | grep -E '^(\*| ) '
# ->   Id   Target Id                                   Frame
# -> * 1    Thread 0x70fea71e13c0 (LWP 415355) "stuck"  __futex_abstimed_wait_common64 (private=..., cancel=..., abstime=..., op=..., expected=..., futex_word=...) at ./nptl/futex-internal.c:57
# ->   2    Thread 0x70fea7000640 (LWP 415356) "worker" 0x000070fea73ae738 in __GI___clock_nanosleep (clock_id=..., flags=..., req=..., rem=...) at ../sysdeps/unix/sysv/linux/clock_nanosleep.c:78
# ->   3    Thread 0x70fea6600640 (LWP 415357) "status" futex_wait (private=..., expected=..., futex_word=...) at ../sysdeps/nptl/futex-internal.h:146
gdb -q -batch -p 415355 -ex 'thread apply 3 bt' 2>/dev/null | grep '^#'
# -> #0  futex_wait (private=0, expected=2, futex_word=0x5d007c5b4020 <state_mutex>) at ../sysdeps/nptl/futex-internal.h:146
# -> #1  __GI___lll_lock_wait (futex=futex@entry=0x5d007c5b4020 <state_mutex>, private=0) at ./nptl/lowlevellock.c:49
# -> #2  0x000070fea7360f7d in lll_mutex_lock_optimized (mutex=0x5d007c5b4020 <state_mutex>) at ./nptl/pthread_mutex_lock.c:48
# -> #3  ___pthread_mutex_lock (mutex=0x5d007c5b4020 <state_mutex>) at ./nptl/pthread_mutex_lock.c:128
# -> #4  0x00005d007c5b183c in __gthread_mutex_lock (__mutex=0x5d007c5b4020 <state_mutex>) at /usr/include/x86_64-linux-gnu/c++/11/bits/gthr-default.h:749
# -> #5  __gthread_recursive_mutex_lock (__mutex=0x5d007c5b4020 <state_mutex>) at /usr/include/x86_64-linux-gnu/c++/11/bits/gthr-default.h:811
# -> #6  std::recursive_mutex::lock (this=0x5d007c5b4020 <state_mutex>) at /usr/include/c++/11/mutex:108
# -> #7  std::lock_guard<std::recursive_mutex>::lock_guard (__m=..., this=<synthetic pointer>) at /usr/include/c++/11/bits/std_mutex.h:229
# -> #8  status () at stuck.cpp:52
# -> #9  0x000070fea75ee283 in ?? () from /lib/x86_64-linux-gnu/libstdc++.so.6
# -> #10 0x000070fea735d9e3 in start_thread (arg=<optimized out>) at ./nptl/pthread_create.c:442
# -> #11 0x000070fea73ef760 in clone3 () at ../sysdeps/unix/sysv/linux/x86_64/clone3.S:81
gdb -q -batch -p 415355 -ex 'print ((pthread_mutex_t *)0x5d007c5b4020)->__data' 2>/dev/null | grep __owner
# -> $1 = {__lock = 2, __count = 2, __owner = 415356, __nusers = 1, __kind = 1, __spins = 0, __elision = 0, __list = {__prev = 0x0, __next = 0x0}}
gdb -q -batch -p 415355 -ex 'thread find LWP 415356' 2>/dev/null | grep 'has target id'
# -> Thread 2 has target id 'Thread 0x70fea7000640 (LWP 415356)'
gdb -q -batch -p 415355 -ex 'thread apply 2 bt' 2>/dev/null | grep '^#'
# -> #0  0x000070fea73ae738 in __GI___clock_nanosleep (clock_id=clock_id@entry=0, flags=flags@entry=0, req=0x70fea6fffda0, rem=0x70fea6fffda0) at ../sysdeps/unix/sysv/linux/clock_nanosleep.c:78
# -> #1  0x000070fea73b35b7 in __GI___nanosleep (req=<optimized out>, rem=<optimized out>) at ../sysdeps/unix/sysv/linux/nanosleep.c:25
# -> #2  0x00005d007c5b1753 in std::this_thread::sleep_for<long, std::ratio<1l, 1000l> > (__rtime=..., __rtime=...) at /usr/include/c++/11/bits/this_thread_sleep.h:82
# -> #3  worker () at stuck.cpp:44
# -> #4  0x000070fea75ee283 in ?? () from /lib/x86_64-linux-gnu/libstdc++.so.6
# -> #5  0x000070fea735d9e3 in start_thread (arg=<optimized out>) at ./nptl/pthread_create.c:442
# -> #6  0x000070fea73ef760 in clone3 () at ../sysdeps/unix/sysv/linux/x86_64/clone3.S:81
kill 415355
for i in $(seq 20); do timeout 2 ./stuck > run$i.txt; echo "exit status $?"; done | sort | uniq -c
# ->      20 exit status 124
cat run?.txt run??.txt | grep -v '^pid' | sort | uniq -c
# ->      20 status: calling lock()
# ->      20 worker: batch done, waiting for the next one
# ->      40 worker: skipped an empty file
```

</details>

<div align="center">

| Bước | Lệnh gdb | Kết quả |
|---:|:---|:---|
| 1 | `info threads` | Thread 3 (`status`) đang chờ trong `futex_wait` |
| 2 | `thread apply 3 bt` | Mutex nằm ở `0x5d007c5b4020`, là biến `state_mutex` |
| 3 | `print ((pthread_mutex_t *)0x5d007c5b4020)->__data` | `__owner = 415356`, `__count = 2` |
| 4 | `thread find LWP 415356` | Chủ là thread 2 (`worker`) |
| 5 | `thread apply 2 bt` | `worker()` đang ngủ ở dòng 44, trên stack không có hàm nào giữ mutex |

</div>

- **Kết luận nằm ở bước 5.** Chủ đã ra khỏi mọi critical section mà vẫn giữ hai cấp, vậy có `unlock()` bị sót.
- **Bộ đếm cho biết sót mấy lần.** Hai file rỗng làm sót hai lần, và `__count` là 2. Cách đọc này chỉ đúng khi chủ đã ra khỏi mọi critical section. Nếu chủ còn ở trong hàm đang giữ mutex, phải trừ các cấp mà những hàm trên stack đang giữ.
- **`lock_guard` không để sót.** `import_batch()` dùng `lock_guard`, nên cấp của nó được unlock dù hàm kết thúc ở đâu. `import_file()` gọi `lock()` và `unlock()` bằng tay, và một nhánh `return` không unlock (mục 4 của [mutex.md](../../mutex.md)).
- **`__lock` khác 0 mà `__owner` bằng 0 là một ca khác.** Thread giữ mutex bị dừng ở giữa lock hay unlock, ví dụ bởi một signal handler (mục 7.4). Khi đó không tìm được chủ bằng `__owner`.

Cả 20 lần chạy đều treo. Lời gọi `prctl(PR_SET_PTRACER, ...)` trong chương trình cho phép gdb attach khi hệ thống chặn việc trace process không phải con của mình ([prctl(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/prctl.2.html)).

### 12.2. Chương trình không có symbol

Khi chương trình đã strip và máy không có debug info của glibc, gdb không in được tham số `mutex`. Địa chỉ đó vẫn lấy được từ thanh ghi. Thread đang chờ nằm trong syscall `futex`, và tham số thứ nhất của syscall là địa chỉ futex word, tức trường đầu tiên của mutex. Các lệnh dưới đây làm lại mục 12.1 trên bản strip của cùng chương trình:

<details>
<summary>Output</summary>

```bash
strip stuck -o stuck_stripped
timeout 60 ./stuck_stripped > log.txt &
sleep 1; head -1 log.txt
# -> pid 436587
gdb -q -batch -iex 'set debug-file-directory /none' -p 436587 -ex 'info threads' 2>/dev/null | grep -E '^(\*| ) '
# ->   Id   Target Id                                           Frame
# -> * 1    Thread 0x7e6c4ccf53c0 (LWP 436587) "stuck_stripped" 0x00007e6c4ce6e037 in ?? () from /lib/x86_64-linux-gnu/libc.so.6
# ->   2    Thread 0x7e6c4cc00640 (LWP 436588) "worker"         0x00007e6c4cec2738 in clock_nanosleep () from /lib/x86_64-linux-gnu/libc.so.6
# ->   3    Thread 0x7e6c4c200640 (LWP 436589) "status"         0x00007e6c4ce6e1e0 in ?? () from /lib/x86_64-linux-gnu/libc.so.6
gdb -q -batch -iex 'set debug-file-directory /none' -p 436587 -ex 'thread 3' -ex 'bt 3' -ex 'info registers orig_rax rdi rsi rdx' -ex 'x/5dw $rdi' 2>/dev/null | sed -n '/Switching/,/^0x.*:\t1$/p'
# -> [Switching to thread 3 (Thread 0x7e6c4c200640 (LWP 436589))]
# -> #0  0x00007e6c4ce6e1e0 in ?? () from /lib/x86_64-linux-gnu/libc.so.6
# -> #0  0x00007e6c4ce6e1e0 in ?? () from /lib/x86_64-linux-gnu/libc.so.6
# -> #1  0x00007e6c4ce74f7d in pthread_mutex_lock () from /lib/x86_64-linux-gnu/libc.so.6
# -> #2  0x000061c20c71383c in ?? ()
# -> orig_rax       0xca                202
# -> rdi            0x61c20c716020      107486060306464
# -> rsi            0x80                128
# -> rdx            0x2                 2
# -> 0x61c20c716020:	2	2	436588	1
# -> 0x61c20c716030:	1
cat /proc/436587/task/436589/syscall
# -> 202 0x61c20c716020 0x80 0x2 0x0 0x0 0x7ffebff169bf 0x7e6c4c1ffdd8 0x7e6c4ce6e1e0
gdb -q -batch -iex 'set debug-file-directory /none' -p 436587 -ex 'thread find LWP 436588' -ex 'thread apply 2 bt' 2>/dev/null | grep -E '^#|has target id'
# -> Thread 2 has target id 'Thread 0x7e6c4cc00640 (LWP 436588)'
# -> #0  0x00007e6c4cec2738 in clock_nanosleep () from /lib/x86_64-linux-gnu/libc.so.6
# -> #1  0x00007e6c4cec75b7 in nanosleep () from /lib/x86_64-linux-gnu/libc.so.6
# -> #2  0x000061c20c713753 in ?? ()
# -> #3  0x00007e6c4d102283 in ?? () from /lib/x86_64-linux-gnu/libstdc++.so.6
# -> #4  0x00007e6c4ce719e3 in ?? () from /lib/x86_64-linux-gnu/libc.so.6
# -> #5  0x00007e6c4cf03760 in ?? () from /lib/x86_64-linux-gnu/libc.so.6
gdb -q -batch -iex 'set debug-file-directory /none' -p 436587 stuck -ex 'thread apply 2 bt' 2>/dev/null | grep '^#'
# -> #0  0x00007e6c4cec2738 in clock_nanosleep () from /lib/x86_64-linux-gnu/libc.so.6
# -> #1  0x00007e6c4cec75b7 in nanosleep () from /lib/x86_64-linux-gnu/libc.so.6
# -> #2  0x000061c20c713753 in std::this_thread::sleep_for<long, std::ratio<1l, 1000l> > (__rtime=..., __rtime=...) at /usr/include/c++/11/bits/this_thread_sleep.h:82
# -> #3  worker () at stuck.cpp:44
# -> #4  0x00007e6c4d102283 in ?? () from /lib/x86_64-linux-gnu/libstdc++.so.6
# -> #5  0x00007e6c4ce719e3 in ?? () from /lib/x86_64-linux-gnu/libc.so.6
# -> #6  0x00007e6c4cf03760 in ?? () from /lib/x86_64-linux-gnu/libc.so.6
kill 436587
```

</details>

- **`orig_rax` là 202, tức syscall `futex`** ([`syscall_64.tbl`, dòng 213](https://github.com/torvalds/linux/blob/v6.8/arch/x86/entry/syscalls/syscall_64.tbl#L213)). Vậy `rdi` là địa chỉ mutex ([`sysdep.h`, dòng 161-163](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/x86_64/sysdep.h#L161-L163)). `rsi` là 128, tức `FUTEX_WAIT_PRIVATE`. `rdx` là 2, giá trị futex word phải có thì thread mới ngủ. Hai số này khớp với dòng WAIT của strace ở mục 6.4.
- **`x/5dw $rdi` in năm số nguyên đầu của mutex.** Theo thứ tự ở mục 6.1, đó là `__lock = 2`, `__count = 2`, `__owner = 436588`, `__nusers = 1` và `__kind = 1`.
- **`/proc/<pid>/task/<tid>/syscall` cho cùng địa chỉ mà không cần gdb.** Số đầu là số syscall, số thứ hai là tham số thứ nhất ([proc(5)](https://manpages.ubuntu.com/manpages/jammy/en/man5/proc.5.html)).
- **Giữ bản chưa strip của mỗi lần phát hành.** Lệnh cuối nạp nó vào gdb, và khung `?? ()` của chủ hiện thành `worker ()` ở dòng 44.

Thanh ghi và thứ tự năm số chỉ đúng cho x86-64.

### 12.3. Tìm lần lock chưa được unlock

Bộ đếm chỉ cho biết còn hai cấp, không cho biết dòng code nào lấy chúng. Muốn biết thì phải ghi lại từng lần lock. Script gdb dưới đây đặt breakpoint ở `pthread_mutex_lock` và `pthread_mutex_unlock`. Mỗi lần lock, nó ghi hàm và dòng gọi. Mỗi lần unlock, nó xóa cấp mới nhất do chính hàm đó lấy. Khi không còn lần lock hay unlock nào trong 3 giây, nó in những cấp còn lại. Chương trình được theo dõi là chương trình ở mục 12.1.

<details>
<summary>Code</summary>

```python
# Lists the lock() calls on one recursive mutex that have no matching unlock().
# It stops the program after 3 seconds without a lock or unlock. Run:
#   gdb -q -batch -ex start -ex 'set $m = &state_mutex' -x levels.py ./stuck
import os, signal, threading
import gdb

pid = gdb.selected_inferior().pid
address = int(gdb.parse_and_eval("(long)$m"))
levels = {}  # LWP -> [(function, "file:line"), ...], oldest level first
timer = None

def call_site():
    frame = gdb.newest_frame().older()
    while frame.older() and (not frame.find_sal().symtab
                             or frame.find_sal().symtab.filename.startswith("/usr/")):
        frame = frame.older()  # skip the C++ library
    where = frame.find_sal()
    return frame.name(), f"{where.symtab.filename}:{where.line}"

def restart_timer():
    global timer
    if timer:
        timer.cancel()
    timer = threading.Timer(3, os.kill, (pid, signal.SIGINT))
    timer.daemon = True
    timer.start()

class Watch(gdb.Breakpoint):
    def stop(self):
        if int(gdb.parse_and_eval("$rdi")) == address:
            held = levels.setdefault(gdb.selected_thread().ptid[1], [])
            site = call_site()
            if "unlock" not in self.location:
                held.append(site)
            else:  # drop the newest level that the same function locked
                same = [i for i, s in enumerate(held) if s[0] == site[0]]
                held.pop(same[-1] if same else -1)
            restart_timer()
        return False  # never stop here

Watch("*pthread_mutex_lock")
Watch("*pthread_mutex_unlock")
restart_timer()
gdb.execute("continue")
state = gdb.parse_and_eval("((pthread_mutex_t *)$m)->__data")
owner = int(state["__owner"])
print(f"owner is LWP {owner}, __count = {int(state['__count'])}")
for lwp, held in levels.items():
    for function, line in held:
        print("HELD   " if lwp == owner else "WAITING", f"LWP {lwp}  {function}()  {line}")
```

</details>

<details>
<summary>Output</summary>

```bash
gdb -q -batch -ex start -ex 'set $m = &state_mutex' -x levels.py ./stuck > levels.txt 2>/dev/null; tail -4 levels.txt
# -> owner is LWP 399113, __count = 2
# -> HELD    LWP 399113  import_file()  stuck.cpp:21
# -> HELD    LWP 399113  import_file()  stuck.cpp:21
# -> WAITING LWP 399116  status()  stuck.cpp:52
for i in $(seq 20); do gdb -q -batch -ex start -ex 'set $m = &state_mutex' -x levels.py ./stuck 2>/dev/null | tail -4; done | sed -E 's/LWP [0-9]+/LWP n/' | sort | uniq -c
# ->      40 HELD    LWP n  import_file()  stuck.cpp:21
# ->      20 owner is LWP n, __count = 2
# ->      20 WAITING LWP n  status()  stuck.cpp:52
sed 's/ if s\[0\] == site\[0\]//' levels.py > lifo.py; diff levels.py lifo.py
# -> 36c36
# -> <                 same = [i for i, s in enumerate(held) if s[0] == site[0]]
# -> ---
# -> >                 same = [i for i, s in enumerate(held)]
gdb -q -batch -ex start -ex 'set $m = &state_mutex' -x lifo.py ./stuck 2>/dev/null | tail -4
# -> owner is LWP 402667, __count = 2
# -> HELD    LWP 402667  import_batch()  stuck.cpp:31
# -> HELD    LWP 402667  import_file()  stuck.cpp:21
# -> WAITING LWP 402669  status()  stuck.cpp:52
```

</details>

- **Hai dòng `HELD` chỉ đúng chỗ sai.** Cả hai cấp do `import_file()` lấy ở dòng 21, khớp với `__count = 2`. Kết quả như nhau ở 21 lần chạy.
- **Ghép theo kiểu vào sau ra trước thì chỉ sai chỗ.** Bản đối chứng ở cuối Output xóa cấp mới nhất ở mỗi lần unlock, không so tên hàm. Nó báo `import_batch()`, hàm đã unlock đúng. glibc chỉ có một bộ đếm, nên thông tin cấp nào của ai phải do script tự ghi.

Script cần chạy chương trình từ đầu dưới gdb, nên không dùng được cho process đã treo sẵn. Nó ghép theo tên hàm, và không theo dõi `try_lock()`, lock có thời hạn hay condition variable. Mỗi lần lock và unlock dừng ở một breakpoint, nên nó không hợp với lỗi phụ thuộc vào thời điểm.

### 12.4. TID trong container

`__owner` là TID trong PID namespace của chương trình. Chương trình chạy trong container thì gdb ở ngoài thấy một số khác. Chương trình dưới đây giữ một mutex đệ quy trong một PID namespace mới, để so hai số đó.

<details>
<summary>Code</summary>

```cpp
// A thread takes a recursive mutex and keeps it. Prints __owner next to the
// thread's own TID, to compare with what other PID namespaces see. Build and run:
//   g++ -std=c++17 -O2 -g -Wall -Wextra -pthread ns_tid.cpp -o ns_tid
//   unshare -Urpf --mount-proc ./ns_tid

#include <pthread.h>
#include <sys/prctl.h>
#include <unistd.h>

#include <cstdio>
#include <mutex>
#include <thread>

static std::recursive_mutex state_mutex;

static void holder() {
    pthread_setname_np(pthread_self(), "holder");
    std::lock_guard<std::recursive_mutex> guard(state_mutex);
    std::printf("holder: getpid() = %d, gettid() = %d, __owner = %d\n", getpid(), gettid(),
            state_mutex.native_handle()->__data.__owner);
    std::fflush(stdout);
    pause();
}

int main() {
    prctl(PR_SET_PTRACER, PR_SET_PTRACER_ANY);  // lets gdb attach when ptrace_scope is 1
    std::thread(holder).join();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -g -Wall -Wextra -pthread ns_tid.cpp -o ns_tid
unshare -Urpf --mount-proc ./ns_tid > log.txt &
sleep 1; cat log.txt
# -> holder: getpid() = 1, gettid() = 2, __owner = 2
pgrep -x ns_tid
# -> 439050
grep -H NSpid /proc/439050/task/*/status
# -> /proc/439050/task/439050/status:NSpid:	439050	1
# -> /proc/439050/task/439051/status:NSpid:	439051	2
gdb -q -batch -p 439050 2>&1 | grep -o 'could not open as an executable.*'
# -> could not open as an executable file: Operation not permitted.
gdb -q -batch -iex 'set sysroot /' -p 439050 -ex 'set print frame-arguments none' -ex 'info threads' -ex 'print state_mutex._M_mutex.__data.__owner' -ex 'thread find LWP 2)' 2>/dev/null | grep -E '^(\*| ) |^.1 =|match'
# ->   Id   Target Id                                   Frame
# -> * 1    Thread 0x78b7bd0b23c0 (LWP 439050) "ns_tid" __futex_abstimed_wait_common64 (private=..., cancel=..., abstime=..., op=..., expected=..., futex_word=...) at ./nptl/futex-internal.c:57
# ->   2    Thread 0x78b7bd000640 (LWP 439051) "holder" 0x000078b7bd284552 in __libc_pause () at ../sysdeps/unix/sysv/linux/pause.c:29
# -> $1 = 2
# -> No threads match 'LWP 2)'
gdb -q -batch -iex 'set sysroot /' -p 439050 -ex 'set print frame-arguments none' 2>&1 | grep namespaces
# -> warning: Target and debugger are in different PID namespaces; thread lists and other data are likely unreliable.  Connect to gdbserver inside the container.
nsenter -t 439050 -U -m -p --preserve-credentials gdb -q -batch -p 1 -ex 'set print frame-arguments none' -ex 'info threads' -ex 'thread find LWP 2)' 2>/dev/null | grep -E '^(\*| ) |has target id'
# ->   Id   Target Id                              Frame
# -> * 1    Thread 0x78b7bd0b23c0 (LWP 1) "ns_tid" __futex_abstimed_wait_common64 (private=..., cancel=..., abstime=..., op=..., expected=..., futex_word=...) at ./nptl/futex-internal.c:57
# ->   2    Thread 0x78b7bd000640 (LWP 2) "holder" 0x000078b7bd284552 in __libc_pause () at ../sysdeps/unix/sysv/linux/pause.c:29
# -> Thread 2 has target id 'Thread 0x78b7bd000640 (LWP 2)'
kill -KILL 439050
```

</details>

- **`__owner = 2`, nhưng gdb ở ngoài thấy LWP 439051.** Tìm `LWP 2)` từ bên ngoài không ra thread nào.
- **Dòng `NSpid` nối hai số.** `439051 2` là TID của cùng một thread, từ namespace ngoài vào namespace trong. Tìm dòng có số cuối bằng `__owner` thì ra TID ở ngoài.
- **Cách khác là chạy gdb bên trong namespace.** Qua `nsenter`, `thread find LWP 2)` ra đúng thread `holder`.

Mục 8 của [process_shared_mutex.md](../process_shared_mutex/process_shared_mutex.md) nói tiếp trường hợp hai process ở hai PID namespace cùng dùng một mutex.

## 13. Quan hệ với các loại mutex khác

"Đệ quy" là một loại (type), và mỗi mutex chỉ có một loại. Các thuộc tính còn lại là những bit riêng, nên ghép thêm được vào mutex đệ quy. glibc cộng tất cả thành một số nguyên, trường `__kind` ([`pthreadP.h`, dòng 68-116](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h#L68-L116)):

<div align="center">

| Giá trị cộng vào `__kind` | Ý nghĩa |
|---:|:---|
| 0, 1, 2 hoặc 3 | Loại: thường, đệ quy, kiểm lỗi, thích nghi (adaptive) |
| 16 | Robust |
| 32 | PI, kế thừa ưu tiên (priority inheritance) |
| 64 | PP, trần ưu tiên (priority ceiling) |
| 128 | Futex dạng dùng chung giữa process |
| 256, 512 | Bật hoặc tắt lock elision |

</div>

Chương trình dưới đây ghép mutex đệ quy với từng thuộc tính và in `__kind`. Sau đó một thread lock hai lần (cột `1st lock` và `2nd lock`), rồi chương trình in các trường. Khởi tạo hay lần lock đầu mà thất bại thì hàng dừng ở đó. Lần lock thứ hai có hạn 200 ms, để hàng cuối (loại thích nghi) kết thúc được.

<details>
<summary>Code</summary>

```cpp
// A recursive mutex combined with the other mutex attributes: the __kind that
// pthread_mutex_init stores, then the fields after one thread locked twice.
// The second lock has a 200 ms limit so the adaptive row does not hang.
// A failed init or a failed first lock ends the row.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread kinds.cpp -o kinds && ./kinds

#include <pthread.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>

static const char* err_name(int rc) {
    return rc == 0 ? "0" : strerrorname_np(rc);
}

static void row(const char* label, int type, int pshared, int robust, int protocol) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, type);
    pthread_mutexattr_setpshared(&attr, pshared);
    pthread_mutexattr_setrobust(&attr, robust);
    pthread_mutexattr_setprotocol(&attr, protocol);

    pthread_mutex_t m;
    int init = pthread_mutex_init(&m, &attr);
    std::printf("%-28s %-5s", label, err_name(init));
    if (init != 0) {
        std::puts("");
        return;
    }
    std::printf(" %6d  0x%02x", m.__data.__kind, m.__data.__kind);

    int first = pthread_mutex_lock(&m);
    std::printf("  %-8s", err_name(first));
    if (first != 0) {
        std::puts("");
        return;
    }
    timespec end;
    clock_gettime(CLOCK_REALTIME, &end);
    end.tv_nsec += 200'000'000;
    if (end.tv_nsec >= 1'000'000'000) {
        end.tv_sec += 1;
        end.tv_nsec -= 1'000'000'000;
    }
    int second = pthread_mutex_timedlock(&m, &end);

    std::string lock = std::to_string(m.__data.__lock);
    if ((m.__data.__lock & 0x3fffffff) == gettid()) {
        lock = "tid";
    }
    std::printf("  %-9s %7u  %-6s  %s\n", err_name(second), m.__data.__count, lock.c_str(),
                m.__data.__owner == gettid() ? "self" : "other");

    if (second == 0) {
        pthread_mutex_unlock(&m);
    }
    pthread_mutex_unlock(&m);
    pthread_mutex_destroy(&m);
}

int main() {
    const int rec = PTHREAD_MUTEX_RECURSIVE;
    const int priv = PTHREAD_PROCESS_PRIVATE;
    const int shared = PTHREAD_PROCESS_SHARED;
    const int stalled = PTHREAD_MUTEX_STALLED;
    const int robust = PTHREAD_MUTEX_ROBUST;
    const int none = PTHREAD_PRIO_NONE;
    const int inherit = PTHREAD_PRIO_INHERIT;
    const int protect = PTHREAD_PRIO_PROTECT;

    std::printf("%-28s %-5s %6s  %-4s  %-8s  %-9s %7s  %-6s  %s\n", "attributes", "init", "__kind", "hex",
                "1st lock", "2nd lock", "__count", "__lock", "__owner");
    row("recursive", rec, priv, stalled, none);
    row("recursive + pshared", rec, shared, stalled, none);
    row("recursive + robust", rec, priv, robust, none);
    row("recursive + PI", rec, priv, stalled, inherit);
    row("recursive + PP", rec, priv, stalled, protect);
    row("recursive + robust + pshared", rec, shared, robust, none);
    row("recursive + PI + robust", rec, priv, robust, inherit);
    row("recursive + PP + robust", rec, priv, robust, protect);
    row("adaptive", PTHREAD_MUTEX_ADAPTIVE_NP, priv, stalled, none);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread kinds.cpp -o kinds && ./kinds
# -> attributes                   init  __kind  hex   1st lock  2nd lock  __count  __lock  __owner
# -> recursive                    0          1  0x01  0         0               2  1       self
# -> recursive + pshared          0        129  0x81  0         0               2  1       self
# -> recursive + robust           0        145  0x91  0         0               2  tid     self
# -> recursive + PI               0         33  0x21  0         0               2  tid     self
# -> recursive + PP               0         65  0x41  EINVAL
# -> recursive + robust + pshared 0        145  0x91  0         0               2  tid     self
# -> recursive + PI + robust      0        177  0xb1  0         0               2  tid     self
# -> recursive + PP + robust      EOPNOTSUPP
# -> adaptive                     0          3  0x03  0         ETIMEDOUT       0  2       self
for i in $(seq 20); do ./kinds | md5sum; done | sort | uniq -c
# ->      20 518c4cf0962a11b1acfb2ee2460d401b  -
```

</details>

- **Thuộc tính khác không đổi cách đếm cấp.** Ở mọi hàng đệ quy có lần lock đầu trả `0`, lần lock thứ hai cũng trả `0` và `__count` là 2.
- **Robust và PI đổi nội dung của `__lock`.** Futex word khi đó giữ TID của chủ thay cho số 1, vì kernel cần biết chủ. Với robust, khi một thread kết thúc, kernel dựa vào TID này để biết mutex có phải của thread đó không (mục 5.3 của [robust.md](../robust/robust.md)). Với PI, kernel nâng ưu tiên cho chủ (mục 6.1 của [priority.md](../priority/priority.md)).
- **Robust bật thêm bit 128.** 145 = 1 + 16 + 128, dù mutex không khai báo dùng chung. Khi thread kết thúc, kernel đánh thức thread chờ bằng futex dạng dùng chung, nên glibc phải chờ bằng cùng dạng đó ([`pthread_mutex_init.c`, dòng 132-136](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_init.c#L132-L136)).
- **PP cần nâng ưu tiên trước khi lock.** `pthread_mutex_init()` trả `0` và `__kind` là 65, nhưng lần lock đầu trả `EINVAL`. Trước khi lấy mutex, glibc phải nâng ưu tiên của thread lên trần, và trả lại lỗi nếu không nâng được ([`pthread_mutex_lock.c`, dòng 555-557](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L555-L557)). Thread trong lab là thread thường, nên bước đó thất bại (mục 7.2 của [priority.md](../priority/priority.md)).
- **Robust không ghép được với PP.** `pthread_mutex_init()` trả `EOPNOTSUPP` ([`pthread_mutex_init.c`, dòng 81-85](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_init.c#L81-L85)).
- **Loại thích nghi không có cấp.** Lần lock thứ hai chờ chính nó tới hết hạn, và `__count` vẫn là 0.

Bảng dưới đây tóm tắt loại nào đi cùng mutex đệ quy được. Mục 7 của [mutex.md](../../mutex.md) so sánh các loại nói chung.

<div align="center">

| Loại hoặc tính năng | Đi cùng mutex đệ quy | Note |
|:---|:---|:---|
| Kiểm lỗi | Không, vì là một loại khác | [errorcheck_mutex.md](../errorcheck_mutex/errorcheck_mutex.md) |
| Thích nghi | Không, vì là một loại khác | [adaptive.md](../adaptive/adaptive.md) |
| Có hẹn giờ | Được, `std::recursive_timed_mutex` | [timed_mutex.md](../timed_mutex/timed_mutex.md) |
| Robust | Được. Sau `EOWNERDEAD`, bộ đếm là 1 (mục 7.1) | [robust.md](../robust/robust.md) |
| PI | Được. Từ cấp 2 cũng chỉ tăng bộ đếm ([`pthread_mutex_lock.c`, dòng 398-412](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L398-L412)) | [priority.md](../priority/priority.md) |
| PP | Khởi tạo được. Thread thường nhận `EINVAL` ở lần lock đầu. Từ cấp 2 cũng chỉ tăng bộ đếm ([dòng 529-539](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L529-L539)) | [priority.md](../priority/priority.md) |
| Lock elision | Không. glibc chỉ thử elision với mutex thường ([dòng 88-107](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L88-L107)) | |
| Dùng chung giữa process | Được | [process_shared_mutex.md](../process_shared_mutex/process_shared_mutex.md) |
| Đọc-ghi | Không. Lock đọc lồng nhau có thể deadlock (mục 4.2 của note đó) | [shared_mutex.md](../shared_mutex/shared_mutex.md) |

</div>

## 14. Đối chiếu trên Windows

Mục này lấy từ tài liệu của Microsoft và source của MSVC STL. Note này không chạy thử gì trên Windows.

Windows có sẵn hai khóa đệ quy, `CRITICAL_SECTION` và mutex object. `SRWLOCK` thì không đệ quy:

<div align="center">

| Khóa | Chủ lock lại | Thread khác unlock | Chủ kết thúc khi đang giữ |
|:---|:---|:---|:---|
| `CRITICAL_SECTION` | Vào ngay. Mỗi lần vào cần một lần ra ([tài liệu](https://learn.microsoft.com/en-us/windows/win32/sync/critical-section-objects)) | Lỗi, có thể làm thread khác chờ mãi ([tài liệu](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-leavecriticalsection)) | Trạng thái không xác định ([tài liệu](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-entercriticalsection)) |
| Mutex object | Vào ngay. Mỗi lần chờ cần một `ReleaseMutex` ([tài liệu](https://learn.microsoft.com/en-us/windows/win32/sync/mutex-objects)) | `ReleaseMutex` thất bại ([tài liệu](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-releasemutex)) | Thread kế tiếp nhận `WAIT_ABANDONED` ([tài liệu](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-waitforsingleobject)) |
| `SRWLOCK`, chế độ exclusive | `TryAcquire` thất bại, `Acquire` deadlock ([tài liệu](https://learn.microsoft.com/en-us/windows/win32/sync/slim-reader-writer--srw--locks)) | Tài liệu trên không nói | Tài liệu trên không nói |

</div>

- **Condition variable có cùng điều kiện với mục 8.2.** `SleepConditionVariableCS` đòi thread gọi đã vào critical section đúng một lần ([tài liệu](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-sleepconditionvariablecs)).
- **Chuyển code từ `CRITICAL_SECTION` sang `std::mutex` có thể làm lộ lần lock lồng.** Lần lock đó chạy được trên `CRITICAL_SECTION`, nhưng là undefined behavior với `std::mutex` (mục 4.2). Đây là suy ra từ hai tài liệu. Cách tìm các lần lock lồng nằm ở mục 11.1.

`std::recursive_mutex` của MSVC là thuật toán ở mục 5.1, đặt trên một `SRWLOCK`:

<div align="center">

| Bước | MSVC STL | Source |
|:---|:---|:---|
| Trạng thái | `_Critical_section` (chứa `SRWLOCK`), `_Thread_id`, `_Count` | [dòng 43-50](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/__msvc_threads_core.hpp#L43-L50) |
| So chủ | So `_Thread_id` với `GetCurrentThreadId()`. Khác thì lấy `SRWLOCK` | [dòng 89-96](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/src/mutex.cpp#L89-L96) |
| Thêm cấp | Tăng `_Count`. Ở cấp 1 thì ghi `_Thread_id` | [dòng 124-133](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/src/mutex.cpp#L124-L133) |
| Unlock | Giảm `_Count`. Về 0 thì gán `_Thread_id` bằng -1, rồi mới release `SRWLOCK` | [dòng 154-160](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/src/mutex.cpp#L154-L160) |
| Quá số cấp | `lock()` ném `resource_unavailable_try_again` khi `_Count` chạm `INT_MAX` | [dòng 57-62](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/mutex#L57-L62) |

</div>

- **Thứ tự xóa chủ cũng là xóa trước, release sau**, đúng yêu cầu ở mục 5.3.
- **Giữ được tối đa 2147483646 cấp**, vì `_Count` là `int` và lần chạm `INT_MAX` bị trừ lại ([dòng 77-85](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/mutex#L77-L85)). glibc giữ được 4294967295 cấp (mục 6.5).
- **`unlock()` từ thread khác là undefined behavior theo chuẩn.** Source chỉ kiểm chủ bằng `_THREAD_ASSERT` ([dòng 149-152](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/src/mutex.cpp#L149-L152)).

Mục 9 của [mutex.md](../../mutex.md) đối chiếu `std::mutex` và các khóa còn lại của Windows.

## 15. Ứng dụng trên Linux

### 15.1. Remount ổ BitLocker trong MDD

**Bài toán.** MDD đổi một volume giữa mount chỉ đọc và mount đọc ghi bằng cách unmount rồi mount lại, gọi là remount. Với ổ BitLocker, dữ liệu đã giải mã nằm ở một block device riêng do `cryptsetup` tạo, `/dev/mapper/DiskN`, sau đây gọi là mapper device ([`media.cpp`, dòng 145](code/mdd/media.cpp#L145), [dòng 256](code/mdd/media.cpp#L256)). Unmount volume cũng gỡ luôn mapper device ([`MediaManager.h`, dòng 79](code/mdd/MediaManager.h#L79)). Vì vậy một lần remount có bốn bước: unmount, đóng mapper device, mở lại nó, mount.

Cùng lúc đó, một thread khác nghe uevent, tức thông báo mà kernel gửi khi một device được thêm hay bị gỡ ([`DiskMonitor.cpp`, dòng 122-131](code/mdd/DiskMonitor.cpp#L122-L131)). Mục này gọi nó là listener. Khi có device bị gỡ, listener dọn phần của device đó, rồi gọi `UpdateObjectModel()` để dựng lại danh sách volume theo các device đang có ([`MediaMonitoring.h`, dòng 157-172](code/mdd/MediaMonitoring.h#L157-L172)). Bước đóng mapper device của lần remount cũng làm kernel gửi uevent như vậy ([`dm-ioctl.c`, dòng 1023-1024](https://github.com/torvalds/linux/blob/v6.8/drivers/md/dm-ioctl.c#L1023-L1024)).

Nếu hai việc này xen nhau, listener chạy đúng lúc mapper device đã đóng mà chưa mở lại. Nó thấy một ổ mã hóa không thuộc volume nào, coi đó là volume mới, và giải mã nó dưới tên `DiskN` kế tiếp. Khi remount mở lại, ổ đang được listener dùng. Comment ở chỗ khai báo mutex mô tả đúng chuỗi này ([`MediaManager.h`, dòng 78-82](code/mdd/MediaManager.h#L78-L82)).

**Cách làm.** Bất biến ở đây là danh sách volume khớp với các device thật. Một lần remount phá nó ở bước đầu và chỉ khôi phục ở bước cuối. Vì vậy cả lần remount là một critical section, và mọi lần dựng lại danh sách cũng phải lấy cùng mutex đó, `_topologyMutex` ([`MediaManager.h`, dòng 198-227](code/mdd/MediaManager.h#L198-L227)):

```cpp
void RemountVolumeByMountPoint(std::string mountpoint, std::string &err, bool isReadOnly) {
    std::lock_guard<std::recursive_mutex> remounting(_topologyMutex); // FD-8909
...
    Unmount(vol);
    vol = GetVolumeByDev(vol.GetDevNode());
    if (vol._mediaType == mediaEnum::InTheClear) {
        MountDrive(vol, isReadOnly);
    } else {
        DecryptAndMount(vol);
    }
    vol = GetVolumeByDev(vol.GetDevNode());
    UpdateAddVolume(vol);
...
}
```

Ổ BitLocker đi vào nhánh `else`. Giải mã và mount xong, `DecryptAndMount()` dựng lại danh sách ([`MediaManager.cpp`, dòng 688-701](code/mdd/MediaManager.cpp#L688-L701)):

```cpp
    if (volume._driveState == Volume::driveState::in_clear) {
        MediaManager::I().UpdateObjectModel();
    }
```

`UpdateObjectModel()` lock `_topologyMutex` ngay dòng đầu ([dòng 600-601](code/mdd/MediaManager.cpp#L600-L601)). Trong một lần remount, đó là cấp 2.

- **Cấp 1 hoãn việc dựng lại danh sách.** Khi có uevent `remove`, listener dọn phần của device đã gỡ rồi gọi `UpdateObjectModel()` ([`MediaMonitoring.h`, dòng 157-172](code/mdd/MediaMonitoring.h#L157-L172)). Các bước dọn trước đó, gồm `CleanupVolume()` và `dmsetup remove_all` ([dòng 73-87](code/mdd/MediaMonitoring.h#L73-L87)), không lấy `_topologyMutex`. Lần dựng lại danh sách thì chờ ở dòng lock cho tới khi remount xong. Listener trong mô hình dưới đây chỉ giữ phần dựng lại danh sách.
- **Cấp 2 cho một hàm dùng được ở cả hai phía.** Listener gọi `UpdateObjectModel()` lúc chưa giữ gì. Remount gọi nó lúc đã giữ một cấp. Với `std::mutex`, lần gọi thứ hai là thread chờ chính nó.
- **Lần gọi lồng an toàn theo quy tắc ở mục 11.1.** Khi nó chạy, device đã mở lại và volume đã được ghi vào danh sách ([dòng 695-699](code/mdd/MediaManager.cpp#L695-L699)). Bất biến đã đúng trở lại.
- **Mutex này không bảo vệ bản thân danh sách.** `_volumes` là một vector có `std::mutex` riêng ([`MediaManager.h`, dòng 919-920](code/mdd/MediaManager.h#L919-L920)). `_topologyMutex` bảo vệ quan hệ giữa danh sách và các device, kéo dài qua nhiều bước.

Tách một hàm `_locked` như mục 11.2 cũng giữ được bất biến. Khi đó `DecryptAndMount()`, hàm nằm giữa, cũng phải biết nơi gọi nó đã giữ mutex hay chưa.

Chương trình dưới đây là mô hình của tình huống đó, không phải code sản phẩm. Nó dùng một volume LUKS2 chứa ext4 thay cho BitLocker, vì cả hai đều mở bằng `cryptsetup` và cho một mapper device. Nó chạy bằng root trong một máy ảo 2 CPU. `remount()` làm bốn bước ở trên rồi gọi `rebuild()`. Code sản phẩm thoát ngay nếu volume đã ở chế độ cần chuyển tới (phần `...` đầu tiên trong đoạn trích thứ nhất). Mô hình bỏ bước đó. Một listener nghe uevent thật và cũng gọi `rebuild()`. Mỗi lượt bắt đầu với một volume tên `disk1`, và câu hỏi là sau remount nó còn tên đó không. Có ba chế độ: `none` không có mutex chung, `recursive` giữ `std::recursive_mutex` qua cả `remount()` và `rebuild()`, `plain` thay nó bằng `std::mutex`. Danh sách volume có mutex riêng ở cả ba chế độ, giống sản phẩm.

<details>
<summary>Code (make_volume.sh)</summary>

```bash
#!/bin/bash
# Makes a 32 MiB LUKS volume with ext4 inside, on a loop device. Run as root.
set -e
truncate -s 32M vol.img
head -c 32 /dev/urandom > key
cryptsetup luksFormat -q --pbkdf pbkdf2 --pbkdf-force-iterations 1000 vol.img key
disk=$(losetup -f --show vol.img)
cryptsetup open --key-file key "$disk" fresh
mkfs.ext4 -q /dev/mapper/fresh
cryptsetup close fresh
echo "$disk"
```

</details>

<details>
<summary>Code (remount.cpp)</summary>

```cpp
// A volume is unmounted, closed, opened and mounted again while a uevent
// listener rebuilds the volume list. What does a lock over the whole remount change?
// Build and run as root (disk: a loop device with a LUKS volume, key file: ./key):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread remount.cpp -o remount
//   ./remount <none|plain|recursive> <disk> <runs> <rounds> <listener delay ms> [trace]
#include <linux/netlink.h>
#include <poll.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
using steady = std::chrono::steady_clock;

// ---- trace: one line per step, with the time since the remount began ----
bool tracing = false;
std::atomic<steady::time_point> t0{steady::now()};
thread_local const char *who = "main";

__attribute__((format(printf, 1, 2))) void say(const char *fmt, ...) {
    if (!tracing) return;
    std::chrono::duration<double, std::milli> ms = steady::now() - t0.load();
    char text[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    printf("%7.2f ms  %-8s  %s\n", ms.count(), who, text);
    fflush(stdout);
}

// ---- the topology mutex: held over a whole remount or a whole rebuild ----
struct topology_mutex {
    std::string mode;
    std::mutex plain;
    std::recursive_mutex recursive;
    void lock() {
        if (mode == "plain") plain.lock();
        if (mode == "recursive") recursive.lock();
    }
    void unlock() {
        if (mode == "plain") plain.unlock();
        if (mode == "recursive") recursive.unlock();
    }
} topology;

// ---- the volume list: its own mutex keeps the vector itself intact ----
struct volume {
    std::string disk, name;
};

class volume_list {
public:
    std::string name_of(const std::string &disk) {
        std::lock_guard<std::mutex> lk(mtx);
        for (auto &v : list)
            if (v.disk == disk) return v.name;
        return "";
    }
    void put(const std::string &disk, const std::string &name) {
        std::lock_guard<std::mutex> lk(mtx);
        for (auto &v : list)
            if (v.disk == disk) {
                v.name = name;
                return;
            }
        list.push_back({disk, name});
    }
    void drop(const std::string &disk) {
        std::lock_guard<std::mutex> lk(mtx);
        for (auto it = list.begin(); it != list.end(); ++it)
            if (it->disk == disk) {
                list.erase(it);
                return;
            }
    }

private:
    std::mutex mtx;
    std::vector<volume> list;
} volumes;

std::string disk;                 // the encrypted disk, for example /dev/loop0
std::atomic<int> drive_count{0};  // the last number given to a volume
std::atomic<int> late_opens{0};   // rebuild() found the disk taken

// Names of the mapper devices that are open on the disk now.
std::vector<std::string> open_mappers() {
    std::vector<std::string> names;
    std::error_code ec;
    for (auto &h : fs::directory_iterator("/sys/block/" + disk.substr(5) + "/holders", ec)) {
        std::string name;
        std::ifstream(h.path() / "dm/name") >> name;
        if (!name.empty()) names.push_back(name);
    }
    return names;
}

int cryptsetup(const std::string &args) {
    say("cryptsetup %s", args.c_str());
    FILE *p = popen(("cryptsetup --key-file key " + args + " 2>&1").c_str(), "re");
    char msg[256] = "";
    while (fgets(msg, sizeof msg, p)) {
    }
    msg[strcspn(msg, "\n")] = 0;
    int code = WEXITSTATUS(pclose(p));
    say("  exit status %d%s%s", code, *msg ? ": " : "", msg);
    return code;
}

bool open_and_mount(const std::string &name, unsigned long flags) {
    if (cryptsetup("open " + disk + " " + name) != 0) return false;
    std::string dir = "/media/" + name;
    mkdir(dir.c_str(), 0755);
    if (mount(("/dev/mapper/" + name).c_str(), dir.c_str(), "ext4", flags, nullptr) != 0) {
        perror("mount");
        exit(1);
    }
    volumes.put(disk, name);
    say("mounted %s %s", dir.c_str(), flags & MS_RDONLY ? "read-only" : "read-write");
    return true;
}

// The counterpart of UpdateObjectModel().
void rebuild() {
    say("rebuild() called");
    std::lock_guard<topology_mutex> lk(topology);
    std::string name = volumes.name_of(disk), found;
    bool gone = true;
    for (auto &m : open_mappers()) {
        found += " " + m;
        if (m == name) gone = false;
    }
    say("rebuild() runs: in the list: %s, open mapper:%s", name.empty() ? "none" : name.c_str(),
        found.empty() ? " none" : found.c_str());
    if (!name.empty() && gone) {
        volumes.drop(disk);
        name = "";
    }
    if (name.empty()) {  // an encrypted disk that belongs to nobody: a new volume
        std::string next = "disk" + std::to_string(++drive_count);
        say("new volume, gets the name %s", next.c_str());
        if (!open_and_mount(next, MS_RDONLY)) ++late_opens;
    }
    say("rebuild() returns");
}

// The counterpart of RemountVolumeByMountPoint().
bool remount(const std::string &name) {
    std::lock_guard<topology_mutex> lk(topology);
    say("umount /media/%s", name.c_str());
    if (umount2(("/media/" + name).c_str(), 0) != 0) {
        perror("umount");
        exit(1);
    }
    if (cryptsetup("close " + name) != 0) exit(1);
    if (!open_and_mount(name, 0)) return false;
    rebuild();  // locks the topology mutex a second time
    return true;
}

// ---- the hotplug listener ----
int sock = -1;
int delay_ms = 0;
std::atomic<bool> paused{true}, stop{false};
std::atomic<unsigned> steps{0};  // odd while an event is being handled

void listener() {
    who = "listener";
    pollfd pfd{sock, POLLIN, 0};
    while (!stop) {
        if (poll(&pfd, 1, 100) <= 0) continue;
        ++steps;
        char buf[16 * 1024] = "";
        ssize_t len = recv(sock, buf, sizeof buf - 1, 0);
        std::string action, type, dev;
        bool cookie = false;
        for (ssize_t i = 0; i < len; i += strlen(buf + i) + 1) {
            std::string kv = buf + i;
            if (kv.rfind("ACTION=", 0) == 0) action = kv.substr(7);
            if (kv.rfind("DEVTYPE=", 0) == 0) type = kv.substr(8);
            if (kv.rfind("DEVNAME=", 0) == 0) dev = kv.substr(8);
            if (kv.rfind("DM_COOKIE=", 0) == 0) cookie = true;
        }
        if (!paused && type == "disk" && (action == "add" || action == "remove")) {
            say("uevent: %s %s%s", action.c_str(), dev.c_str(), cookie ? " (has DM_COOKIE)" : "");
            if (delay_ms) std::this_thread::sleep_for(std::chrono::milliseconds(delay_ms));
            rebuild();
        }
        ++steps;
    }
}

// Returns when no event is queued and none is being handled.
void wait_for_listener() {
    pollfd pfd{sock, POLLIN, 0};
    for (;;) {
        unsigned s = steps;
        if (s % 2 == 0 && poll(&pfd, 1, 0) == 0 && steps == s) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

// Start state of every round: disk1 is the only volume, open and mounted read-only.
void start_state() {
    bool keep = tracing;
    tracing = false;
    paused = true;
    for (auto &name : open_mappers()) {
        umount2(("/media/" + name).c_str(), 0);
        if (cryptsetup("close " + name) != 0) exit(1);
    }
    volumes.drop(disk);
    drive_count = 0;
    rebuild();
    wait_for_listener();
    paused = false;
    tracing = keep;
}

int main(int argc, char **argv) {
    if (argc < 6) return 2;
    topology.mode = argv[1];
    disk = argv[2];
    int runs = atoi(argv[3]), rounds = atoi(argv[4]);
    delay_ms = atoi(argv[5]);
    tracing = argc > 6;

    sock = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
    sockaddr_nl addr{AF_NETLINK, 0, 0, 1};
    if (bind(sock, reinterpret_cast<sockaddr *>(&addr), sizeof addr) != 0) return 1;
    std::thread hotplug(listener);
    who = "remount";

    auto print = [&](const char *label, int total, const int *n) {
        printf("%-9s delay %2d ms  %-5s rounds %3d | disk1 %3d  other number %3d  two at once %2d  no entry %d | "
               "remount failed %3d  late open %3d\n",
               argv[1], delay_ms, label, total, n[0], n[1], n[2], n[3], n[4], n[5]);
        fflush(stdout);
    };
    int sum[6] = {};
    for (int run = 1; run <= runs; ++run) {
        int n[6] = {};  // the columns after "|" in print()
        for (int i = 0; i < rounds; ++i) {
            start_state();
            late_opens = 0;
            t0 = steady::now();
            bool ok = remount("disk1");
            say("remount() %s", ok ? "succeeded" : "failed");
            wait_for_listener();
            std::string name = volumes.name_of(disk);
            size_t open = open_mappers().size();
            say("end of round: in the list: %s, open mappers: %zu", name.empty() ? "none" : name.c_str(), open);
            ++n[open > 1 ? 2 : name.empty() ? 3 : name == "disk1" ? 0 : 1];
            n[4] += !ok;
            n[5] += late_opens;
        }
        for (int k = 0; k < 6; ++k) sum[k] += n[k];
        if (!tracing) print(("run " + std::to_string(run)).c_str(), rounds, n);
    }
    if (!tracing && runs > 1) print("total", runs * rounds, sum);
    stop = true;
    hotplug.join();
}
```

</details>

<details>
<summary>Output</summary>

```bash
./make_volume.sh
# -> /dev/loop0
g++ -std=c++17 -O2 -Wall -Wextra -pthread remount.cpp -o remount
./remount none /dev/loop0 5 50 0
# -> none      delay  0 ms  run 1 rounds  50 | disk1   6  other number  40  two at once  4  no entry 0 | remount failed  40  late open  18
# -> none      delay  0 ms  run 2 rounds  50 | disk1   3  other number  45  two at once  2  no entry 0 | remount failed  45  late open   9
# -> none      delay  0 ms  run 3 rounds  50 | disk1   4  other number  44  two at once  2  no entry 0 | remount failed  44  late open  10
# -> none      delay  0 ms  run 4 rounds  50 | disk1   6  other number  42  two at once  2  no entry 0 | remount failed  42  late open  16
# -> none      delay  0 ms  run 5 rounds  50 | disk1   0  other number  48  two at once  2  no entry 0 | remount failed  48  late open   0
# -> none      delay  0 ms  total rounds 250 | disk1  19  other number 219  two at once 12  no entry 0 | remount failed 219  late open  53
./remount recursive /dev/loop0 5 50 0
# -> recursive delay  0 ms  run 1 rounds  50 | disk1  50  other number   0  two at once  0  no entry 0 | remount failed   0  late open   0
# -> recursive delay  0 ms  run 2 rounds  50 | disk1  50  other number   0  two at once  0  no entry 0 | remount failed   0  late open   0
# -> recursive delay  0 ms  run 3 rounds  50 | disk1  50  other number   0  two at once  0  no entry 0 | remount failed   0  late open   0
# -> recursive delay  0 ms  run 4 rounds  50 | disk1  50  other number   0  two at once  0  no entry 0 | remount failed   0  late open   0
# -> recursive delay  0 ms  run 5 rounds  50 | disk1  50  other number   0  two at once  0  no entry 0 | remount failed   0  late open   0
# -> recursive delay  0 ms  total rounds 250 | disk1 250  other number   0  two at once  0  no entry 0 | remount failed   0  late open   0
for d in 5 10 20 40; do ./remount none /dev/loop0 1 250 $d; done
# -> none      delay  5 ms  run 1 rounds 250 | disk1 132  other number  95  two at once 23  no entry 0 | remount failed  95  late open 267
# -> none      delay 10 ms  run 1 rounds 250 | disk1 237  other number   7  two at once  6  no entry 0 | remount failed   7  late open 295
# -> none      delay 20 ms  run 1 rounds 250 | disk1 250  other number   0  two at once  0  no entry 0 | remount failed   0  late open  42
# -> none      delay 40 ms  run 1 rounds 250 | disk1 250  other number   0  two at once  0  no entry 0 | remount failed   0  late open   0
for d in 5 10 20 40; do ./remount recursive /dev/loop0 1 250 $d; done
# -> recursive delay  5 ms  run 1 rounds 250 | disk1 250  other number   0  two at once  0  no entry 0 | remount failed   0  late open   0
# -> recursive delay 10 ms  run 1 rounds 250 | disk1 250  other number   0  two at once  0  no entry 0 | remount failed   0  late open   0
# -> recursive delay 20 ms  run 1 rounds 250 | disk1 250  other number   0  two at once  0  no entry 0 | remount failed   0  late open   0
# -> recursive delay 40 ms  run 1 rounds 250 | disk1 250  other number   0  two at once  0  no entry 0 | remount failed   0  late open   0
```

</details>

<div align="center">

| Cột | Ý nghĩa ở cuối lượt |
|:---|:---|
| `disk1` | Volume mang đúng tên cũ |
| `other number` | Volume mang số khác, do listener mở |
| `two at once` | Hai mapper device cùng mở trên một đĩa |
| `no entry` | Đĩa không có trong danh sách |
| `remount failed` | `cryptsetup open` của remount báo lỗi |
| `late open` | Số lần listener thử mở đĩa và bị từ chối, cộng qua các lượt |

</div>

- **Không có mutex chung, 19 trong 250 lượt đúng.** Ở 219 lượt, listener mở đĩa trước, nên remount thất bại và volume mang số khác. Ở 12 lượt còn lại, hai lệnh `cryptsetup open` chạy chồng nhau và cùng thành công.
- **`O_EXCL` chỉ là phép kiểm lúc mở.** `cryptsetup` mở đĩa với cờ này để biết có ai đang dùng không, rồi đóng ngay ([`utils_device.c`, dòng 756-771](https://gitlab.com/cryptsetup/cryptsetup/-/blob/v2.7.0/lib/utils_device.c#L756-771), [dòng 797-799](https://gitlab.com/cryptsetup/cryptsetup/-/blob/v2.7.0/lib/utils_device.c#L797-799)). Hai lệnh cùng kiểm trước khi lệnh nào tạo mapper device thì đều qua. Kernel cũng cho hai mapper device dùng một đĩa. device-mapper giữ mọi đĩa bằng cùng một holder ([`dm.c`, dòng 720](https://github.com/torvalds/linux/blob/v6.8/drivers/md/dm.c#L720), [dòng 738](https://github.com/torvalds/linux/blob/v6.8/drivers/md/dm.c#L738)), và holder đang giữ một đĩa thì được giữ thêm lần nữa ([`bdev.c`, dòng 473-483](https://github.com/torvalds/linux/blob/v6.8/block/bdev.c#L473-L483)).
- **Có mutex đệ quy, cả 250 lượt đúng.** `other number`, `two at once` và `late open` đều bằng 0: listener không mở được đĩa lần nào, và cũng không lần nào bị từ chối. Vậy nó không thử mở.
- **Làm listener chậm lại không sửa được lỗi.** `delay` là thời gian listener ngủ trước khi gọi `rebuild()`. Với 5, 10, 20 và 40 ms, số lượt đúng ở `none` là 132, 237, 250 và 250. Ở mức 20 ms, listener vẫn thử mở đĩa 42 lần. Race condition còn đó, chỉ là lượt nào remount cũng mở trước. Ở `recursive`, cả bốn mức đều đúng 250 lượt.
- **`late open` có thể lớn hơn số lượt.** Mỗi uevent `add` hay `remove` gọi `rebuild()` một lần, nên một lượt có thể thử mở đĩa nhiều lần. Ở mức 5 và 10 ms, cột này là 267 và 295.
- **Tỉ lệ là của máy ảo này.** Nó phụ thuộc tốc độ mở đĩa và lúc hai thread gặp nhau, không nói gì về sản phẩm.

Hình dưới đây đặt cạnh nhau một lượt hỏng và một lượt có mutex. Các mốc thời gian lấy từ hai trace ngay sau hình. Trace chỉ có lúc listener nhận uevent, nên điểm đầu của mũi tên uevent không theo tỉ lệ.

<p align="center">
  <img src="images/remount_timeline.svg" alt="Hai trục thời gian. Bên trái không có mutex chung: listener mở disk2 trong lúc remount chưa mở lại disk1, nên remount thất bại. Bên phải mutex đệ quy giữ qua cả lần remount: listener chờ tới khi remount xong rồi mới dựng lại danh sách.">
</p>

Trace của lượt hỏng, ở chế độ `none`:

<details>
<summary>Output</summary>

```bash
until ./remount none /dev/loop0 1 1 0 trace > t.txt; grep -q 'remount() failed' t.txt; do :; done; cat t.txt
# ->    0.00 ms  remount   umount /media/disk1
# ->    1.27 ms  remount   cryptsetup close disk1
# ->    7.61 ms  listener  uevent: remove dm-0 (has DM_COOKIE)
# ->    7.62 ms  listener  rebuild() called
# ->    7.93 ms  listener  rebuild() runs: in the list: disk1, open mapper: none
# ->    7.94 ms  listener  new volume, gets the name disk2
# ->    7.94 ms  listener  cryptsetup open /dev/loop0 disk2
# ->   12.05 ms  remount     exit status 0
# ->   12.06 ms  remount   cryptsetup open /dev/loop0 disk1
# ->   21.61 ms  remount     exit status 5: Cannot use device /dev/loop0 which is in use (already mapped or mounted).
# ->   21.63 ms  remount   remount() failed
# ->   28.70 ms  listener    exit status 0
# ->   28.92 ms  listener  mounted /media/disk2 read-only
# ->   28.92 ms  listener  rebuild() returns
# ->   28.93 ms  listener  uevent: remove dm-0
# ->   28.93 ms  listener  rebuild() called
# ->   28.98 ms  listener  rebuild() runs: in the list: disk2, open mapper: disk2
# ->   28.98 ms  listener  rebuild() returns
# ->   28.98 ms  listener  uevent: add dm-0
# ->   28.98 ms  listener  rebuild() called
# ->   28.99 ms  listener  rebuild() runs: in the list: disk2, open mapper: disk2
# ->   28.99 ms  listener  rebuild() returns
# ->   29.78 ms  remount   end of round: in the list: disk2, open mappers: 1
```

</details>

- **7.61 ms: uevent tới khi `cryptsetup close` chưa kết thúc.** Lệnh đó xong ở 12.05 ms. Kernel gửi uevent trước khi hủy device ([`dm-ioctl.c`, dòng 1023-1027](https://github.com/torvalds/linux/blob/v6.8/drivers/md/dm-ioctl.c#L1023-L1027)), nên listener đi trước remount.
- **7.93 ms: `rebuild()` thấy danh sách sai.** `disk1` có tên trong danh sách nhưng không còn mapper device nào. `rebuild()` xóa nó và mở đĩa dưới tên `disk2`.
- **12.06 ms: remount mới mở lại `disk1`.** Listener đã mở từ 7.94 ms, tức sớm hơn 4.12 ms. Mapper device `disk2` có trước phép kiểm `O_EXCL` của remount, nên `cryptsetup` báo đĩa đang bận.
- **29.78 ms: cuối lượt, volume tên là `disk2`.** Danh sách và device vẫn khớp nhau, nhưng remount đã báo thất bại.
- **Một lần đóng sinh hai uevent `remove dm-0`.** Uevent thứ nhất do device-mapper gửi ([`dm-ioctl.c`, dòng 1023](https://github.com/torvalds/linux/blob/v6.8/drivers/md/dm-ioctl.c#L1023)). Nó mang `DM_COOKIE`, một số do nơi gọi ioctl đưa vào ([`dm.c`, dòng 3027-3031](https://github.com/torvalds/linux/blob/v6.8/drivers/md/dm.c#L3027-L3031)). Uevent thứ hai không có cookie, và được gửi khi kernel gỡ block device: `del_gendisk()` ([`dm.c`, dòng 2029](https://github.com/torvalds/linux/blob/v6.8/drivers/md/dm.c#L2029)) gọi `device_del()` ([`genhd.c`, dòng 698](https://github.com/torvalds/linux/blob/v6.8/block/genhd.c#L698)), hàm này gửi nó ([`core.c`, dòng 3846](https://github.com/torvalds/linux/blob/v6.8/drivers/base/core.c#L3846)). Listener đọc nó ở 28.93 ms, sau khi mở xong `disk2`.

Trace của một lượt ở chế độ `recursive`:

<details>
<summary>Output</summary>

```bash
./remount recursive /dev/loop0 1 1 0 trace
# ->    0.00 ms  remount   umount /media/disk1
# ->    0.41 ms  remount   cryptsetup close disk1
# ->    3.72 ms  listener  uevent: remove dm-0 (has DM_COOKIE)
# ->    3.87 ms  listener  rebuild() called
# ->    7.21 ms  remount     exit status 0
# ->    7.21 ms  remount   cryptsetup open /dev/loop0 disk1
# ->   27.43 ms  remount     exit status 0
# ->   32.00 ms  remount   mounted /media/disk1 read-write
# ->   32.01 ms  remount   rebuild() called
# ->   32.06 ms  remount   rebuild() runs: in the list: disk1, open mapper: disk1
# ->   32.06 ms  remount   rebuild() returns
# ->   32.06 ms  remount   remount() succeeded
# ->   32.09 ms  listener  rebuild() runs: in the list: disk1, open mapper: disk1
# ->   32.09 ms  listener  rebuild() returns
# ->   32.10 ms  listener  uevent: remove dm-0
# ->   32.10 ms  listener  rebuild() called
# ->   32.11 ms  listener  rebuild() runs: in the list: disk1, open mapper: disk1
# ->   32.11 ms  listener  rebuild() returns
# ->   32.11 ms  listener  uevent: add dm-0
# ->   32.11 ms  listener  rebuild() called
# ->   32.12 ms  listener  rebuild() runs: in the list: disk1, open mapper: disk1
# ->   32.12 ms  listener  rebuild() returns
# ->   33.14 ms  remount   end of round: in the list: disk1, open mappers: 1
```

</details>

- **3.87 ms: listener gọi `rebuild()` rồi chờ.** Dòng `rebuild() runs` của nó chỉ có ở 32.09 ms, tức nó chờ khoảng 28.2 ms.
- **32.01 ms: remount gọi `rebuild()` và chạy ngay.** Đây là cấp 2. Thread đang giữ mutex không phải chờ.
- **32.09 ms: listener chạy và không còn gì để sửa.** Danh sách có `disk1`, và mapper device `disk1` đang mở.
- **Không uevent nào bị mất.** Hai uevent tới trong lúc chờ (`remove`, `add`) nằm trong socket, rồi được xử lý ngay sau đó. Mutex chỉ dời việc xử lý tới lúc remount xong.

Với `std::mutex`, chương trình treo ngay ở lượt đầu tiên:

<details>
<summary>Output</summary>

```bash
timeout 5 ./remount plain /dev/loop0 1 1 0 trace; echo "exit status $?"
# ->    0.00 ms  remount   umount /media/disk1
# ->    0.28 ms  remount   cryptsetup close disk1
# ->    8.52 ms  listener  uevent: remove dm-0 (has DM_COOKIE)
# ->    8.52 ms  listener  rebuild() called
# ->   13.24 ms  remount     exit status 0
# ->   13.25 ms  remount   cryptsetup open /dev/loop0 disk1
# ->   33.01 ms  remount     exit status 0
# ->   38.79 ms  remount   mounted /media/disk1 read-write
# ->   38.80 ms  remount   rebuild() called
# -> exit status 124
for i in $(seq 20); do timeout 2 ./remount plain /dev/loop0 1 1 0; echo "exit status $?"; done | sort | uniq -c
# ->      20 exit status 124
./remount plain /dev/loop0 1 1 0 & sleep 1; gdb -batch -p $! -ex "thread apply all bt 6" 2> /dev/null | grep "^#[345]"; kill $!
# -> #3  ___pthread_mutex_lock (mutex=0x587dbf3bf100 <topology+32>) at ./nptl/pthread_mutex_lock.c:93
# -> #4  0x0000587dbf3b89f9 in rebuild() ()
# -> #5  0x0000587dbf3b95bb in listener() ()
# -> #3  ___pthread_mutex_lock (mutex=0x587dbf3bf100 <topology+32>) at ./nptl/pthread_mutex_lock.c:93
# -> #4  0x0000587dbf3b89f9 in rebuild() ()
# -> #5  0x0000587dbf3b9d35 in remount(std::__cxx11::basic_string<char, std::char_traits<char>, std::allocator<char> > const&) ()
```

</details>

- **Remount chờ chính nó.** Volume đã mount xong ở 38.79 ms. Dòng cuối là `rebuild() called` của remount, không có dòng `runs` theo sau.
- **Listener chờ theo.** Trong gdb, cả hai thread đứng ở `pthread_mutex_lock` với cùng một địa chỉ mutex. Một thread vào từ `listener()`, thread kia vào từ `remount()`.
- **Cả 20 lần chạy bị `timeout` dừng**, mã thoát 124. Theo chuẩn C++, ca này là undefined behavior (mục 4.2). Treo là hành vi của glibc.

### 15.2. Lock của loader trong `dlopen()`

**Bài toán.** `dlopen()` nạp một thư viện lúc chương trình đang chạy. Phần việc đó thuộc về loader (ld.so). Loader giữ danh sách các object đã nạp cùng các bảng đi kèm, dùng chung cho mọi thread. Hai lần `dlopen()` cùng lúc sẽ sửa chung các bảng này, nên cần một lock toàn cục. Nhưng một bước của `dlopen()` là chạy constructor của thư viện mới. Constructor là code của tác giả thư viện, và nó được phép gọi `dlopen()` để nạp thêm thư viện khác. Lời gọi đó chạy trên chính thread đang giữ lock.

**Cách làm.** glibc khai báo lock này, `_dl_load_lock`, là lock đệ quy. Lý do ghi ngay tại chỗ khai báo: *"This must be a recursive lock since the initializer function of the loaded object might as well require a call to this function"* ([`ldsodefs.h`, dòng 378-385](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/generic/ldsodefs.h#L378-L385)). Bên trong nó là một `pthread_mutex_t` kiểu đệ quy ([`libc-lockP.h`, dòng 38](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/libc-lockP.h#L38), [dòng 70-73](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/libc-lockP.h#L70-L73)). Các bước của một lần `dlopen()` như sau:

<div align="center">

| Bước | Việc | Source | Số cấp |
|---:|:---|:---|---:|
| 1 | Lock `_dl_load_lock` | [`dl-open.c`, dòng 829-830](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-open.c#L829-L830) | 1 |
| 2 | Nạp object mới, sửa các bảng | [dòng 782](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-open.c#L782) | 1 |
| 3 | Chạy constructor của object mới | [dòng 797-809](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-open.c#L797-L809) | 1 |
| 4 | Constructor gọi `dlopen()`: các bước trên chạy lồng | [`dl-init.c`, dòng 69-70](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-init.c#L69-L70) | 2 |
| 5 | Unlock | [`dl-open.c`, dòng 931-932](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-open.c#L931-L932) | 0 |

</div>

- **Bước 2 xong trước bước 3, nên lần gọi lồng an toàn.** Khi constructor chạy, object mới và các thư viện nó cần đã ở trong danh sách ([`dl-open.c`, dòng 534](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-open.c#L534), [dòng 592](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-open.c#L592)). Relocation đã xong ([dòng 702](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-open.c#L702)), và `dlsym()` tìm được symbol của nó ([dòng 730-733](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-open.c#L730-L733)). Đây là quy tắc ở mục 11.1: sửa xong dữ liệu rồi mới gọi code của người khác.
- **Còn một việc sau constructor.** Với cờ `RTLD_GLOBAL`, loader đưa object vào phạm vi tìm symbol chung ở bước cuối ([dòng 811-813](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-open.c#L811-L813)). Khi `dlopen()` lồng nhau, bộ đếm số object đang chờ vào phạm vi này có thể lớn hơn thực tế. Comment của glibc coi điều đó vô hại, vì bộ đếm chỉ là cận trên ([dòng 890-898](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-open.c#L890-L898)).
- **Constructor của một object chỉ chạy một lần.** Loader đặt cờ `l_init_called` trước khi gọi nó ([`dl-init.c`, dòng 33-39](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-init.c#L33-L39)), nên lần gọi lồng gặp lại object đó thì bỏ qua.

Cách tách hàm ở mục 11.2 không dùng được ở đây. Giữa hai lần lock là constructor, tức code mà glibc không sửa được, và lối vào duy nhất của nó là hàm public `dlopen()`.

Chương trình dưới đây nạp `libouter.so`. Constructor của thư viện này nạp tiếp `libinner.so`, theo một trong hai cách. Ở `same`, nó tự gọi `dlopen()`. Ở `thread`, nó tạo một thread mới để gọi `dlopen()` rồi chờ thread đó bằng `join()`. Chương trình in `__owner` và `__count` của `_dl_load_lock` ở từng bước. Vị trí của lock trong `_rtld_global`, biến toàn cục của loader, do gdb đọc từ debug info và chỉ đúng cho bản glibc này.

<details>
<summary>Code (inner.cpp)</summary>

```cpp
// The library that the constructor of libouter.so opens. Its own constructor
// only shows the loader lock.

void show_lock(const char* where);  // in dlopen_ctor.cpp

__attribute__((constructor)) static void inner_init() {
    show_lock("constructor of libinner.so");
}
```

</details>

<details>
<summary>Code (outer.cpp)</summary>

```cpp
// The library that main opens. Its constructor opens libinner.so, either on
// the thread that runs the constructor or on a new thread that it joins.

#include <dlfcn.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <thread>

void show_lock(const char* where);  // in dlopen_ctor.cpp
extern bool use_new_thread;
extern std::atomic<pid_t> opener_tid;

static void open_inner() {
    opener_tid = gettid();
    std::printf("thread %d calls dlopen(\"./libinner.so\")\n", gettid());
    void* handle = dlopen("./libinner.so", RTLD_NOW);
    std::printf("dlopen(\"./libinner.so\") -> %s\n", handle != nullptr ? "ok" : dlerror());
}

__attribute__((constructor)) static void outer_init() {
    show_lock("constructor of libouter.so");
    if (use_new_thread) {
        std::thread opener(open_inner);
        opener.join();
    } else {
        open_inner();
    }
    show_lock("end of that constructor");
}
```

</details>

<details>
<summary>Code (dlopen_ctor.cpp)</summary>

```cpp
// glibc runs the constructors of a new library while dlopen() still holds the
// loader lock, _dl_load_lock. Shows the level of that lock when a constructor
// calls dlopen() itself (same), and the deadlock when the constructor waits
// for another thread that calls dlopen() (thread). Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -fPIC -shared inner.cpp -o libinner.so
//   g++ -std=c++17 -O2 -Wall -Wextra -fPIC -shared -pthread outer.cpp -o libouter.so
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread -rdynamic dlopen_ctor.cpp -o dlopen_ctor
//   ./dlopen_ctor same|thread <offset of _dl_load_lock in _rtld_global, from gdb>

#include <dlfcn.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

// Used by the two libraries, hence -rdynamic.
bool use_new_thread = false;
std::atomic<pid_t> opener_tid{0};

static char* loader_data = nullptr;  // _rtld_global, the global data of ld.so
static pthread_mutex_t* load_lock = nullptr;

void show_lock(const char* where) {
    std::printf("%-27s __kind = %d, __owner = %d, __count = %u\n", where,
            load_lock->__data.__kind, load_lock->__data.__owner, load_lock->__data.__count);
}

// Runs while main is stuck, so it must not call any dl* function.
static void watchdog() {
    std::this_thread::sleep_for(std::chrono::seconds(1));
    std::printf("watchdog: dlopen(\"./libouter.so\") has not returned after 1 s\n");

    pid_t tid = opener_tid;
    std::string name = "/proc/self/task/" + std::to_string(tid) + "/syscall";
    std::FILE* file = std::fopen(name.c_str(), "r");
    long nr = -1;
    void* arg = nullptr;
    if (file != nullptr && std::fscanf(file, "%ld %p", &nr, &arg) == 2 && nr == SYS_futex) {
        std::printf("watchdog: thread %d sleeps in futex() on _rtld_global + 0x%tx\n", tid,
                static_cast<char*>(arg) - loader_data);
    }
    show_lock("watchdog");
    std::_Exit(1);
}

int main(int argc, char** argv) {
    if (argc != 3) {
        return 2;
    }
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    use_new_thread = std::strcmp(argv[1], "thread") == 0;

    // Before the first dlopen(): dlvsym() takes the loader lock too.
    loader_data = static_cast<char*>(dlvsym(RTLD_DEFAULT, "_rtld_global", "GLIBC_PRIVATE"));
    load_lock = reinterpret_cast<pthread_mutex_t*>(loader_data + std::strtoul(argv[2], nullptr, 0));

    std::printf("main thread is %d\n", gettid());
    show_lock("main, before dlopen");
    std::thread(watchdog).detach();
    void* handle = dlopen("./libouter.so", RTLD_NOW);
    std::printf("dlopen(\"./libouter.so\") -> %s\n", handle != nullptr ? "ok" : dlerror());
    show_lock("main, after dlopen");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -fPIC -shared inner.cpp -o libinner.so
g++ -std=c++17 -O2 -Wall -Wextra -fPIC -shared -pthread outer.cpp -o libouter.so
g++ -std=c++17 -O2 -Wall -Wextra -pthread -rdynamic dlopen_ctor.cpp -o dlopen_ctor
gdb -q -batch -ex 'p &((struct rtld_global *) 0)->_dl_load_lock' /lib64/ld-linux-x86-64.so.2
# -> $1 = (__rtld_lock_recursive_t *) 0xa08
timeout 10 ./dlopen_ctor same 0xa08; echo "exit status: $?"
# -> main thread is 382447
# -> main, before dlopen         __kind = 1, __owner = 0, __count = 0
# -> constructor of libouter.so  __kind = 1, __owner = 382447, __count = 1
# -> thread 382447 calls dlopen("./libinner.so")
# -> constructor of libinner.so  __kind = 1, __owner = 382447, __count = 2
# -> dlopen("./libinner.so") -> ok
# -> end of that constructor     __kind = 1, __owner = 382447, __count = 1
# -> dlopen("./libouter.so") -> ok
# -> main, after dlopen          __kind = 1, __owner = 0, __count = 0
# -> exit status: 0
timeout 10 ./dlopen_ctor thread 0xa08; echo "exit status: $?"
# -> main thread is 382452
# -> main, before dlopen         __kind = 1, __owner = 0, __count = 0
# -> constructor of libouter.so  __kind = 1, __owner = 382452, __count = 1
# -> thread 382454 calls dlopen("./libinner.so")
# -> watchdog: dlopen("./libouter.so") has not returned after 1 s
# -> watchdog: thread 382454 sleeps in futex() on _rtld_global + 0xa08
# -> watchdog                    __kind = 1, __owner = 382452, __count = 1
# -> exit status: 1
for i in {1..20}; do timeout 10 ./dlopen_ctor same 0xa08; echo "exit status: $?"; done | grep -E '__count|exit' | sed -E 's/[0-9]{3,}/<tid>/' | sort | uniq -c
# ->      20 constructor of libinner.so  __kind = 1, __owner = <tid>, __count = 2
# ->      20 constructor of libouter.so  __kind = 1, __owner = <tid>, __count = 1
# ->      20 end of that constructor     __kind = 1, __owner = <tid>, __count = 1
# ->      20 exit status: 0
# ->      20 main, after dlopen          __kind = 1, __owner = 0, __count = 0
# ->      20 main, before dlopen         __kind = 1, __owner = 0, __count = 0
for i in {1..20}; do timeout 10 ./dlopen_ctor thread 0xa08; echo "exit status: $?"; done | grep -E '__count|sleeps|exit' | sed -E 's/[0-9]{3,}/<tid>/' | sort | uniq -c
# ->      20 constructor of libouter.so  __kind = 1, __owner = <tid>, __count = 1
# ->      20 exit status: 1
# ->      20 main, before dlopen         __kind = 1, __owner = 0, __count = 0
# ->      20 watchdog                    __kind = 1, __owner = <tid>, __count = 1
# ->      20 watchdog: thread <tid> sleeps in futex() on _rtld_global + 0xa08
```

</details>

- **Cùng một thread: số cấp là 0, 1, 2, 1, 0.** Cấp 2 chỉ có trong constructor của `libinner.so`. Cả 20 lần chạy cho cùng dãy đó.
- **Thread khác: deadlock, cả 20 lần chạy.** Thread chính giữ một cấp và chờ `join()` trong constructor. Thread mới gọi `dlopen()` và ngủ trong `futex()` tại `_rtld_global + 0xa08`, đúng offset của `_dl_load_lock` mà gdb in ra. Mỗi bên chờ bên kia. Sau một giây, thread `watchdog` của chương trình in trạng thái rồi thoát với mã 1.
- **Thread mới vẫn khởi động được.** Tạo thread cần một lock khác của loader, `_dl_load_tls_lock` ([`dl-tls.c`, dòng 538-539](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-tls.c#L538-L539)). Loader đã unlock nó trước bước 3 ([`dl-open.c`, dòng 777-784](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-open.c#L777-L784)).

Tính đệ quy chỉ giúp chính thread đang giữ, không giúp thread mà nó chờ. Từ đó có quy tắc cho người viết thư viện: constructor không chờ một thread có thể gọi `dlopen()`, `dlsym()` hay `dladdr()`. Hai hàm sau cũng lấy `_dl_load_lock` ([`dlsym.c`, dòng 51-56](https://github.com/bminor/glibc/blob/glibc-2.35/dlfcn/dlsym.c#L51-L56), [`dl-addr.c`, dòng 130-131](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-addr.c#L130-L131)).

## 16. Ứng dụng trên Windows

### 16.1. Kết nối lại cổng bộ lọc trong mdproxy

**Bài toán.** mdproxy là process quét file của MDD. Trên Windows, nó làm việc với một minifilter driver, tức driver lọc các thao tác trên file system. Driver này chặn được truy cập vào một ổ đĩa. Hai bên nói chuyện qua một cổng ([filter communication port](https://learn.microsoft.com/en-us/windows/win32/api/fltuser/nf-fltuser-filterconnectcommunicationport)). Cổng này có hai loại thread dùng chung:

- **Thread gửi lệnh.** Nó hỏi một ổ có đang bị chặn không, hay xin cho thread của mình đọc ổ bị chặn ([`WamfImpl.cpp`, dòng 33-61](code/mdd/WamfImpl.cpp#L33-L61)).
- **Thread nhận thông báo.** Nó chờ driver báo ổ vừa cắm, vừa rút hay vừa bị chặn ([dòng 77](code/mdd/WamfImpl.cpp#L77), [dòng 107-134](code/mdd/WamfImpl.cpp#L107-L134)).

Khi lời gọi qua cổng trả `E_HANDLE`, code phải mở kết nối mới rồi gọi lại, để nơi gọi không cần biết. Mỗi kết nối mới còn cần một lệnh bật thông báo, `allowNotifications(true)`. Thread khác mà dùng kết nối mới trước lệnh đó thì làm việc trên một kết nối chưa được bật thông báo. Khi chưa bật, mdproxy chưa nhận được ba loại thông báo ở trên. Vì vậy việc mở kết nối và lệnh bật thông báo phải liền nhau. Mã nguồn driver không có trong [`code/mdd/`](code/mdd/), nên note không nói driver bỏ hay giữ lại các sự kiện xảy ra trong lúc thông báo còn tắt.

**Cách làm.** Mọi lần gửi và nhận qua cổng đi qua `doWithReconnect()`. Hàm này giữ `m_processingMutex`, một `std::recursive_mutex`, trong cả lượt lặp ([`FilterCommunicationPortWithReconnect.cpp`, dòng 69-102](code/mdd/FilterCommunicationPortWithReconnect.cpp#L69-L102)):

```cpp
    for (int i = 0;;++i)
    {
        std::unique_lock<std::recursive_mutex> lock(m_processingMutex);

        hr = method();
...
        if (E_HANDLE == hr)
        {
            hr = reconnect();
...
                m_reconnectCallback();
...
        }
    }
```

Callback do `WamfImpl` đăng ký, và nó gọi `allowNotifications(true)` ([`WamfImpl.cpp`, dòng 78](code/mdd/WamfImpl.cpp#L78)). Hàm đó gửi lệnh qua chính `sendMessage()` của cổng ([dòng 99-105](code/mdd/WamfImpl.cpp#L99-L105)), tức lại vào `doWithReconnect()` và lock lần nữa ([`FilterCommunicationPortWithReconnect.cpp`, dòng 20-23](code/mdd/FilterCommunicationPortWithReconnect.cpp#L20-L23)). Đó là cấp 2.

- **Không thread nào khác dùng được kết nối ở giữa.** Từ `reconnect()` tới lúc callback trả về, thread này giữ ít nhất một cấp. Thread khác chỉ dùng được kết nối mới sau khi callback đã trả về.
- **Lần gọi lồng an toàn.** Khi callback chạy, `m_port` đã là handle của kết nối mới ([dòng 6-18](code/mdd/FilterCommunicationPortWithReconnect.cpp#L6-L18), [dòng 49-56](code/mdd/FilterCommunicationPortWithReconnect.cpp#L49-L56)), nên lệnh gửi lồng đi đúng kết nối đó.
- **Thread nhận thông báo không giữ mutex trong lúc chờ.** Nó gọi `FilterGetMessage()` với một `OVERLAPPED`, nên hàm trả `ERROR_IO_PENDING` ngay ([`FilterGetMessage`](https://learn.microsoft.com/en-us/windows/win32/api/fltuser/nf-fltuser-filtergetmessage)). `doWithReconnect()` coi đó là xong và unlock ([dòng 78-81](code/mdd/FilterCommunicationPortWithReconnect.cpp#L78-L81)). Thread chờ thông báo ở ngoài mutex ([`WamfImpl.cpp`, dòng 126-131](code/mdd/WamfImpl.cpp#L126-L131)).

Chương trình dưới đây là mô hình trên Linux. Nó không chạy code sản phẩm, driver hay Windows. Cổng là một Unix socket. Một thread đóng vai driver: nó đóng kết nối sau 3 tới 20 lệnh, và mỗi kết nối mới bắt đầu với thông báo tắt. Bốn thread gửi query (`Q`), callback gửi lệnh bật thông báo (`N`). Câu hỏi là có bao nhiêu query được phục vụ lúc thông báo còn tắt. Có ba chế độ: `recursive` chạy callback khi đang giữ mutex đệ quy, `outside` dùng `std::mutex` và unlock trước khi gọi callback, `plain` dùng `std::mutex` và vẫn giữ nó khi gọi callback.

<div align="center">

| Mô hình | Code sản phẩm |
|:---|:---|
| `do_with_reconnect()`, `retries = 1` | `doWithReconnect()`, `kRetryRequestsCount = 1` ([dòng 4](code/mdd/FilterCommunicationPortWithReconnect.cpp#L4)) |
| `result::broken` | `E_HANDLE` ([dòng 88](code/mdd/FilterCommunicationPortWithReconnect.cpp#L88)) |
| `close()` rồi `open()` | `reconnect()`, thử tới 60 lần, cách nhau 500 ms ([dòng 35-67](code/mdd/FilterCommunicationPortWithReconnect.cpp#L35-L67)) |
| Callback gọi `send('N')` | Callback gọi `allowNotifications(true)` |
| Không có | `m_callbackMutex`, mutex của biến callback ([dòng 92](code/mdd/FilterCommunicationPortWithReconnect.cpp#L92)) |

</div>

<details>
<summary>Code</summary>

```cpp
// A Linux model of a client port that reopens itself. A "driver" thread closes
// the connection after a few commands. The client reopens it, and a callback
// turns notifications on again for the new connection. Modes:
//   recursive  std::recursive_mutex, callback runs while the mutex is held
//   outside    std::mutex, callback runs after the mutex is released
//   plain      std::mutex, callback runs while the mutex is held
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread port_model.cpp -o port_model
//   ./port_model recursive 20000    (that many reconnects, then one summary line)
//   ./port_model recursive trace    (exactly one reconnect, every step printed)

#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

constexpr int retries = 1;

[[noreturn]] static void die(const char* what) {
    std::perror(what);
    std::exit(1);
}

// Both helpers move one byte, so a transfer is complete or did not happen.
// They return false when the other side has closed the connection.
static bool send_byte(int fd, char c) {
    ssize_t n;
    do {
        n = send(fd, &c, 1, MSG_NOSIGNAL);  // EPIPE instead of SIGPIPE
    } while (n < 0 && errno == EINTR);
    if (n < 0 && errno != EPIPE && errno != ECONNRESET) {
        die("send");
    }
    return n == 1;
}

static bool recv_byte(int fd, char& c) {
    ssize_t n;
    do {
        n = recv(fd, &c, 1, 0);
    } while (n < 0 && errno == EINTR);
    if (n < 0 && errno != ECONNRESET) {
        die("recv");
    }
    return n == 1;
}

struct address {
    sockaddr_un sun{};
    socklen_t len;

    address() {  // abstract name: no file to remove afterwards
        std::string name = "port_model." + std::to_string(getpid());
        sun.sun_family = AF_UNIX;
        std::memcpy(sun.sun_path + 1, name.data(), name.size());
        len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + name.size());
    }
    const sockaddr* ptr() const { return reinterpret_cast<const sockaddr*>(&sun); }
};

struct driver_stats {
    long queries = 0;
    long queries_off = 0;      // served while notifications were off
    long connections_off = 0;  // connections with at least one such query
    long never_on = 0;         // of these, closed before any N arrived
};

static void drive(int listener, bool trace, driver_stats& stats) {
    std::mt19937 rng(std::random_device{}());
    std::uniform_int_distribution<int> random_limit(3, 20);
    for (;;) {
        int fd = accept(listener, nullptr, nullptr);
        if (fd < 0 && errno == EINTR) {
            continue;
        }
        if (fd < 0) {
            return;  // main has shut the listener down
        }
        bool on = false;  // a new connection starts with notifications off
        long off = 0;
        char cmd;
        for (int left = trace ? 3 : random_limit(rng); left > 0 && recv_byte(fd, cmd); --left) {
            if (cmd == 'N') {
                on = true;
            } else {
                ++stats.queries;
                off += on ? 0 : 1;
            }
            send_byte(fd, '+');
        }
        close(fd);
        stats.queries_off += off;
        stats.connections_off += off > 0 ? 1 : 0;
        stats.never_on += off > 0 && !on ? 1 : 0;
    }
}

enum class result { ok, broken };  // broken plays the part of E_HANDLE

static thread_local const char* thread_name = "main";

template <class Mutex>
class port {
public:
    port(const address& a, bool hold, bool print) : addr(a), hold_in_callback(hold), trace(print) {
        open();
    }
    ~port() { close(fd); }

    void register_callback(std::function<void()> f) { callback = std::move(f); }

    result send(char cmd) {
        return do_with_reconnect([this, cmd] {
            char reply;
            bool ok = send_byte(fd, cmd) && recv_byte(fd, reply);
            step(cmd == 'N' ? "send N" : "send Q", ok ? " -> ok" : " -> broken");
            return ok ? result::ok : result::broken;
        });
    }

    std::atomic<int> reconnects{0};

private:
    result do_with_reconnect(const std::function<result()>& method) {
        for (int i = 0;; ++i) {
            std::unique_lock<Mutex> lock(mutex);
            step("mutex locked");
            result r = method();
            if (r == result::ok || i >= retries) {
                return r;
            }
            close(fd);
            open();
            ++reconnects;
            step("reconnected, call the callback");
            if (!hold_in_callback) {
                lock.unlock();
            }
            callback();
            if (hold_in_callback) {
                step("callback returned");
            }
        }
    }

    void open() {
        fd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (fd < 0) {
            die("socket");
        }
        while (connect(fd, addr.ptr(), addr.len) != 0) {
            if (errno != EINTR) {
                die("connect");
            }
        }
    }

    // Called only by the thread that holds the mutex.
    void step(const char* what, const char* outcome = "") {
        if (trace) {
            const auto& data = mutex.native_handle()->__data;
            std::printf("%4d  %-4s  tid %d  __owner %d  __count %u  %s%s\n", ++steps, thread_name,
                        gettid(), data.__owner, data.__count, what, outcome);
        }
    }

    const address& addr;
    const bool hold_in_callback;
    const bool trace;
    int fd = -1;
    int steps = 0;
    Mutex mutex;
    std::function<void()> callback;
};

template <class Mutex>
static void run(const char* mode, bool hold_in_callback, int target) {
    bool trace = target == 0;
    address addr;
    int listener = socket(AF_UNIX, SOCK_STREAM, 0);
    if (listener < 0 || bind(listener, addr.ptr(), addr.len) != 0 || listen(listener, 8) != 0) {
        die("listen");
    }
    driver_stats stats;
    std::thread driver(drive, listener, trace, std::ref(stats));

    std::atomic<long> errors{0};
    int reconnects;
    {
        port<Mutex> p(addr, hold_in_callback, trace);
        p.register_callback([&p] { p.send('N'); });
        p.send('N');

        static const char* const names[] = {"T1", "T2", "T3", "T4"};
        std::vector<std::thread> clients;
        for (const char* name : names) {
            clients.emplace_back([&, name] {
                thread_name = name;
                do {
                    errors += p.send('Q') == result::ok ? 0 : 1;
                } while (p.reconnects < target);
            });
        }
        for (std::thread& t : clients) {
            t.join();
        }
        reconnects = p.reconnects;
    }
    shutdown(listener, SHUT_RDWR);  // accept() in the driver now fails
    driver.join();
    close(listener);
    std::printf("%-9s  reconnects %d  queries %ld  errors %ld  served while off %ld"
                "  on %ld connections, %ld of them never on\n",
                mode, reconnects, stats.queries, errors.load(), stats.queries_off,
                stats.connections_off, stats.never_on);
}

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::string mode = argc > 1 ? argv[1] : "";
    std::string count = argc > 2 ? argv[2] : "";
    int target = std::atoi(count.c_str());  // 0 means trace: each client sends one Q
    if (target <= 0 && count != "trace") {
        mode = "";
    }
    if (mode == "recursive") {
        run<std::recursive_mutex>("recursive", true, target);
    } else if (mode == "outside") {
        run<std::mutex>("outside", false, target);
    } else if (mode == "plain") {
        run<std::mutex>("plain", true, target);
    } else {
        std::fprintf(stderr, "usage: %s recursive|outside|plain COUNT|trace\n", argv[0]);
        return 2;
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread port_model.cpp -o port_model
for i in $(seq 5); do ./port_model recursive 20000; done
# -> recursive  reconnects 20000  queries 210852  errors 1  served while off 0  on 0 connections, 0 of them never on
# -> recursive  reconnects 20000  queries 210809  errors 2  served while off 0  on 0 connections, 0 of them never on
# -> recursive  reconnects 20000  queries 209621  errors 1  served while off 0  on 0 connections, 0 of them never on
# -> recursive  reconnects 20000  queries 209236  errors 0  served while off 0  on 0 connections, 0 of them never on
# -> recursive  reconnects 20000  queries 210085  errors 0  served while off 0  on 0 connections, 0 of them never on
for i in $(seq 5); do ./port_model outside 20000; done
# -> outside    reconnects 20000  queries 209726  errors 6  served while off 400  on 35 connections, 32 of them never on
# -> outside    reconnects 20000  queries 209080  errors 6  served while off 237  on 22 connections, 22 of them never on
# -> outside    reconnects 20000  queries 208846  errors 3  served while off 249  on 21 connections, 21 of them never on
# -> outside    reconnects 20000  queries 208755  errors 4  served while off 269  on 23 connections, 23 of them never on
# -> outside    reconnects 20000  queries 208711  errors 3  served while off 221  on 20 connections, 19 of them never on
for i in $(seq 20); do ./port_model outside 2000; done | awk '{printf "%s ", $11; z += $11 == 0} END {printf "\nruns with 0: %d of %d\n", z, NR}'
# -> 8 0 8 10 0 11 106 6 26 19 6 0 0 34 55 45 25 16 15 14 
# -> runs with 0: 4 of 20
for i in $(seq 20); do timeout 2 ./port_model plain 2000; echo "exit status $?"; done | sort | uniq -c
# ->      20 exit status 124
timeout 2 ./port_model plain trace; echo "exit status $?"
# ->    1  main  tid 394894  __owner 394894  __count 0  mutex locked
# ->    2  main  tid 394894  __owner 394894  __count 0  send N -> ok
# ->    3  T1    tid 394896  __owner 394896  __count 0  mutex locked
# ->    4  T1    tid 394896  __owner 394896  __count 0  send Q -> ok
# ->    5  T2    tid 394897  __owner 394897  __count 0  mutex locked
# ->    6  T2    tid 394897  __owner 394897  __count 0  send Q -> ok
# ->    7  T3    tid 394898  __owner 394898  __count 0  mutex locked
# ->    8  T3    tid 394898  __owner 394898  __count 0  send Q -> broken
# ->    9  T3    tid 394898  __owner 394898  __count 0  reconnected, call the callback
# -> exit status 124
./port_model recursive trace
# ->    1  main  tid 394966  __owner 394966  __count 1  mutex locked
# ->    2  main  tid 394966  __owner 394966  __count 1  send N -> ok
# ->    3  T1    tid 394974  __owner 394974  __count 1  mutex locked
# ->    4  T1    tid 394974  __owner 394974  __count 1  send Q -> ok
# ->    5  T3    tid 394976  __owner 394976  __count 1  mutex locked
# ->    6  T3    tid 394976  __owner 394976  __count 1  send Q -> ok
# ->    7  T4    tid 394977  __owner 394977  __count 1  mutex locked
# ->    8  T4    tid 394977  __owner 394977  __count 1  send Q -> broken
# ->    9  T4    tid 394977  __owner 394977  __count 1  reconnected, call the callback
# ->   10  T4    tid 394977  __owner 394977  __count 2  mutex locked
# ->   11  T4    tid 394977  __owner 394977  __count 2  send N -> ok
# ->   12  T4    tid 394977  __owner 394977  __count 1  callback returned
# ->   13  T4    tid 394977  __owner 394977  __count 1  mutex locked
# ->   14  T4    tid 394977  __owner 394977  __count 1  send Q -> ok
# ->   15  T2    tid 394975  __owner 394975  __count 1  mutex locked
# ->   16  T2    tid 394975  __owner 394975  __count 1  send Q -> ok
# -> recursive  reconnects 1  queries 4  errors 0  served while off 0  on 0 connections, 0 of them never on
```

</details>

- **`recursive`: không query nào được phục vụ lúc thông báo còn tắt.** Cả 5 lần chạy đều vậy, mỗi lần có 20000 lượt kết nối lại. Kết quả này đến từ cấu trúc, không phải ngẫu nhiên. Kết nối chỉ được mở và được dùng trong lúc giữ mutex. Thread vừa mở nó vẫn giữ mutex khi gửi `N`, nên `N` là lệnh đầu tiên trên mỗi kết nối mới.
- **`outside`: 221-400 query mỗi lần chạy.** Cộng cả 5 lần là 1376 query, trên 121 kết nối. 117 kết nối trong số đó đóng khi thông báo vẫn chưa được bật.
- **Đã lỡ thì thường lỡ cả kết nối.** 1376 / 121 là khoảng 11.4 query, gần bằng 11.5 lệnh, mức trung bình của một kết nối (3 tới 20 lệnh). Unlock không chuyển mutex cho thread đang chờ (mục 3.6 của [mutex.md](../../mutex.md)). Suy ra các thread đang chạy lấy lại mutex nhiều lần trước khi thread gửi `N` thức dậy.
- **Chạy ngắn thì khó thấy lỗi.** Với 2000 lần kết nối lại, 4 trong 20 lần chạy của `outside` cho kết quả 0.
- **`plain` treo ở lần kết nối lại đầu tiên.** Trace dừng ở bước 9: thread T3 giữ mutex và sắp gọi callback. Cả 20 lần chạy bị `timeout` dừng với mã 124.
- **`errors` là số query vẫn thất bại sau một lần gửi lại.** Kết nối trong mô hình đóng sau vài lệnh. Vì vậy các thread khác có thể dùng hết kết nối mới trước khi thread này gửi lại.

Trace của `recursive` có đúng một lần kết nối lại:

<div align="center">

| Bước | Việc của thread T4 | Số cấp |
|---:|:---|---:|
| 7-8 | Lock, gửi `Q`, thấy kết nối đã đóng | 1 |
| 9 | Mở kết nối mới, sắp gọi callback | 1 |
| 10-11 | Callback vào `do_with_reconnect()` lần hai, lock, gửi `N` | 2 |
| 12 | Callback trả về | 1 |
| 13-14 | Lượt lặp sau: lock lại, gửi lại `Q` | 1 |

</div>

Giữa bước 12 và 13, mutex tự do: biến `lock` hết phạm vi ở cuối lượt lặp. Lúc đó thông báo đã bật, nên thread khác lấy mutex ở đây cũng không phá quy tắc.

Cách còn lại là một hàm nội bộ gửi lệnh mà không lock, như mục 11.2. Khi đó class của cổng phải đưa hàm này cho callback của lớp ngoài, và hàm chỉ đúng khi mutex đang bị giữ. Đây là suy ra từ cấu trúc code, lab không chạy cách này.

## 17. Sai lầm thường gặp

UB là undefined behavior. Ở những mục có chữ này, hậu quả là của glibc 2.35 và libstdc++ 11.

- **Đổi `std::mutex` thành mutex đệ quy cho hết treo.** Thứ tự khóa ngược vẫn còn, và có thread thứ hai thì deadlock, 20 trên 20 lần (mục 9.1). Tìm lần lock lồng bằng mutex kiểm lỗi, rồi tách hàm `_locked` (mục 11.1, 11.2).
- **Gọi callback khi dữ liệu đang sửa dở.** Trong lab, số dư thành -60 mà không có lỗi nào. Sửa xong dữ liệu, unlock, rồi mới gọi (mục 11.1).
- **Chờ condition variable khi giữ hai cấp.** Chương trình treo, 20 trên 20 lần. Dùng `std::mutex`, hoặc chỉ chờ ở cấp 1 (mục 8.2).
- **Unlock trước việc chậm trong hàm có thể được gọi lồng.** Mutex vẫn bị giữ, nên thread khác chờ 50.15 ms thay vì 0.12 µs. Chỉ unlock giữa chừng ở hàm ngoài cùng (mục 8.1).
- **Gọi `std::lock()` khi đang giữ một trong các mutex.** Với GCC 11.4 là livelock, với GCC 12.1 là deadlock. Lấy mọi mutex cần dùng trong một lời gọi, ở hàm ngoài cùng (mục 9.2).
- **Coi `try_lock()` trả `true` là mutex vừa rảnh.** Chủ cũng nhận `true`, và vào lại critical section của chính nó. Không dùng `try_lock()` để hỏi mutex có rảnh không (mục 4.2).
- **Lock bằng tay rồi `return` sớm.** Còn cấp chưa unlock, nên thread khác treo. Mỗi cấp dùng một `std::lock_guard` (mục 12.1).
- **Unlock từ thread khác.** POSIX trả `EPERM`. Trong C++ đây là UB, và libstdc++ không báo gì. Thread nào lock thì thread đó unlock (mục 4.1, 4.2).
- **Để thread kết thúc khi còn giữ cấp.** Mutex vẫn bị giữ (UB theo C++). Unlock hết các cấp trước khi thread kết thúc (mục 7.1).
- **Dùng mutex đang bị giữ trong process con của `fork()`.** Unlock trả `EPERM`, lock có hạn trả `ETIMEDOUT`. Gọi `exec` ngay sau `fork()` (mục 7.3).
- **Lock mutex đệ quy trong signal handler.** Handler có thể chờ chính thread mà nó ngắt, 20 trên 20 lần chạy bị treo. Handler chỉ đặt cờ, hoặc một thread nhận signal bằng `sigwait()` (mục 7.4).
- **Để constructor chờ thread khác gọi `dlopen()`.** Deadlock trên lock của loader, 20 trên 20 lần. Constructor không chờ thread có thể gọi `dlopen()` (mục 15.2).
- **Tự viết mutex đệ quy và xóa chủ sau khi unlock.** Bản đó hỏng ở cả 100 lần chạy. Xóa chủ trước, unlock sau (mục 5.3).
- **Trong C, khởi tạo bằng `PTHREAD_MUTEX_INITIALIZER`.** Kết quả là một mutex thường. Dùng `PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP` với `_GNU_SOURCE`, hoặc `pthread_mutex_init()` (mục 3).

## 18. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Chủ đề | Tóm tắt | Mục |
|:---|:---|:---|
| Quy tắc | Chủ lock tiếp được, mỗi lần thêm một cấp. Thread khác chỉ lấy được mutex khi số cấp về 0 | 2 |
| Cách tạo | `std::recursive_mutex`, `PTHREAD_MUTEX_RECURSIVE`, `mtx_recursive` | 3 |
| Unlock | Mỗi cấp một lần, do chính chủ gọi. `unlock()` xong chưa chắc mutex đã tự do | 4, 8.1 |
| `try_lock()` | Chủ nhận `true` và thêm một cấp | 4.2 |
| Thuật toán | Một mutex thường, id của chủ, và một bộ đếm. Chỉ ghi chủ khi giữ mutex, và xóa chủ trước khi unlock | 5 |
| glibc 2.35 | 12 byte đầu của mutex: `__lock`, `__count`, `__owner`. Từ cấp 2, lock và unlock không có lệnh atomic, không gọi futex | 6 |
| Số cấp tối đa | 4294967295 trên glibc 2.35. Lần lock kế tiếp trả `EAGAIN`, C++ ném `std::system_error` | 6.5 |
| Danh tính của chủ | glibc dùng TID. Thread kết thúc thì mutex không robust vẫn bị giữ. Process con của `fork()` không phải chủ | 7 |
| Signal handler | Không lock trong handler. Handler đặt cờ, hoặc một thread nhận signal bằng `sigwait()` | 7.4 |
| Condition variable | Chỉ chờ ở cấp 1. Tốt hơn là dùng `std::mutex` | 8.2 |
| Nhiều mutex | Lấy hết ở hàm ngoài cùng, bằng một `std::scoped_lock` | 9.2 |
| Chi phí | Process nhiều thread: cấp 1 là 11.62-12.67 ns, `std::mutex` là 11.18-11.98 ns. Đừng chọn loại mutex theo chênh lệch này | 10.1 |
| Khi nào dùng | Lần gọi lồng thuộc về thiết kế hay hợp đồng API, và dữ liệu đúng bất biến ở mọi chỗ gọi lồng | 11.3 |
| Khi nào tránh | Hai hàm cùng class gọi nhau: tách hàm `_locked` và dùng `std::mutex` | 11.2 |
| Debug | `__owner` là TID của chủ, `__count` là số cấp còn giữ | 12.1 |
| Windows | `CRITICAL_SECTION` và mutex object là đệ quy, `SRWLOCK` thì không | 14 |

</div>

## 19. Nguồn tham khảo

- The Open Group, *POSIX.1-2024 (IEEE Std 1003.1-2024)*, 2024, mutex: [`pthread_mutex_lock`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutex_lock.html) (bảng lock lại và unlock của từng loại), [`pthread_mutex_destroy`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutex_destroy.html) (destroy khi đang bị giữ), [`pthread_mutexattr_getrobust`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutexattr_getrobust.html) (chủ kết thúc khi đang giữ).
- The Open Group, *POSIX.1-2024*, 2024, process và stream: [`fork`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/fork.html) và [`pthread_atfork`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_atfork.html) (handler khi `fork()`, hàm được gọi trong process con), [`flockfile`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/flockfile.html) và [`getc_unlocked`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/getc_unlocked.html) (lock của stream), [`sigwait`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/sigwait.html) (nhận signal trong một thread).
- The Open Group, *POSIX.1-2024*, 2024, các mục chung: [XBD 4.15.2](https://pubs.opengroup.org/onlinepubs/9799919799/basedefs/V1_chap04.html#tag_04_15_02) (cấp lồng không đồng bộ bộ nhớ, wait khi giữ nhiều cấp), [XSH 2.4.3](https://pubs.opengroup.org/onlinepubs/9799919799/functions/V2_chap02.html#tag_16_04_03) (hàm gọi được trong signal handler), [XSH 2.5](https://pubs.opengroup.org/onlinepubs/9799919799/functions/V2_chap02.html#tag_16_05) (lock của stream phải lock lồng được), [XRAT B.2.9](https://pubs.opengroup.org/onlinepubs/9799919799/xrat/V4_xsh_chap01.html#tag_22_02_09_08) (lý do có loại đệ quy, condition variable).
- R. Smith (biên tập), N4861, *Working Draft, Standard for Programming Language C++*, 2020, mutex: [[thread.mutex.recursive]](https://timsong-cpp.github.io/cppwp/n4861/thread.mutex.recursive) (cấp, số cấp tối đa, undefined behavior), [[thread.mutex.requirements.mutex]](https://timsong-cpp.github.io/cppwp/n4861/thread.mutex.requirements.mutex) (điều kiện của `lock()` và `unlock()`), [[thread.mutex.class]](https://timsong-cpp.github.io/cppwp/n4861/thread.mutex.class) (constructor `constexpr`).
- N4861, lock, thread và memory model: [[thread.lock.unique.locking]](https://timsong-cpp.github.io/cppwp/n4861/thread.lock.unique.locking) (`unique_lock::lock()` khi đang sở hữu), [[thread.lock.algorithm]](https://timsong-cpp.github.io/cppwp/n4861/thread.lock.algorithm) (`std::lock`), [[thread.thread.id]](https://timsong-cpp.github.io/cppwp/n4861/thread.thread.id) (id được dùng lại), [[intro.races]](https://timsong-cpp.github.io/cppwp/n4861/intro.races) (write-read coherence, data race).
- GNU C Library, *glibc 2.35*, 2022, các hàm của mutex: [`nptl/pthread_mutex_lock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c), [`nptl/pthread_mutex_trylock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c), [`nptl/pthread_mutex_unlock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c) (ba nhánh của loại đệ quy), [`nptl/pthread_mutex_init.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_init.c) (thuộc tính ghép được), [`nptl/pthread_mutex_destroy.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_destroy.c), [`nptl/pthread_mutex_consistent.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_consistent.c), [`nptl/pthread_cond_wait.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c) (unlock một cấp trước khi ngủ).
- glibc 2.35, kiểu dữ liệu và futex: [`nptl/lowlevellock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/lowlevellock.c) (thread chờ ghi 2 vào futex word), [`sysdeps/nptl/futex-internal.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/futex-internal.h) (hết hạn chờ), [`sysdeps/nptl/pthread.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthread.h) (các macro khởi tạo), [`sysdeps/nptl/pthreadP.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h) (các bit của `__kind`), [`sysdeps/x86/nptl/bits/struct_mutex.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86/nptl/bits/struct_mutex.h) (các trường).
- glibc 2.35, thread và `fork()`: [`nptl/pthread_self.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_self.c), [`nptl/allocatestack.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/allocatestack.c) (stack được dùng lại), [`manual/tunables.texi`](https://github.com/bminor/glibc/blob/glibc-2.35/manual/tunables.texi) (`stack_cache_size`), [`posix/fork.c`](https://github.com/bminor/glibc/blob/glibc-2.35/posix/fork.c) (lock của `FILE` trong process con), [`sysdeps/nptl/_Fork.c`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/_Fork.c), [`sysdeps/unix/sysv/linux/arch-fork.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/arch-fork.h) (TID mới trong process con), [`sysdeps/unix/sysv/linux/x86_64/sysdep.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/unix/sysv/linux/x86_64/sysdep.h) (thanh ghi của syscall).
- glibc 2.35, stdio: [`sysdeps/nptl/stdio-lock.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/stdio-lock.h) (lock đệ quy của `FILE`), [`stdio-common/vfprintf-internal.c`](https://github.com/bminor/glibc/blob/glibc-2.35/stdio-common/vfprintf-internal.c), [`libio/putc.c`](https://github.com/bminor/glibc/blob/glibc-2.35/libio/putc.c) và [`stdio-common/flockfile.c`](https://github.com/bminor/glibc/blob/glibc-2.35/stdio-common/flockfile.c) (cờ `NEED_LOCK`).
- glibc 2.35, loader: [`sysdeps/generic/ldsodefs.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/generic/ldsodefs.h) (lý do `_dl_load_lock` là lock đệ quy), [`sysdeps/nptl/libc-lockP.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/libc-lockP.h) (kiểu của lock đó), [`elf/dl-open.c`](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-open.c) (các bước của `dlopen()`), [`elf/dl-init.c`](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-init.c) (chạy constructor), [`elf/dl-tls.c`](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-tls.c) (`_dl_load_tls_lock`), [`dlfcn/dlsym.c`](https://github.com/bminor/glibc/blob/glibc-2.35/dlfcn/dlsym.c) và [`elf/dl-addr.c`](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-addr.c) (cũng lấy `_dl_load_lock`).
- GCC 11.4, *libstdc++*, 2023: [`include/std/mutex`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex) (`recursive_mutex`, `lock`, `scoped_lock`), [`include/bits/unique_lock.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/unique_lock.h), [`include/std/condition_variable`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable) (`condition_variable_any`), [`include/bits/std_thread.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_thread.h) (`thread::id`).
- GCC 11.4, *ThreadSanitizer*, 2023: [`tsan_rtl_mutex.cpp`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/tsan/tsan_rtl_mutex.cpp) (bỏ qua bước kiểm thứ tự khi lock lồng), [`tsan_flags.inc`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/tsan/tsan_flags.inc) (báo một lần cho mỗi địa chỉ).
- GCC 12.1, *libstdc++*, 2022: [`include/std/mutex`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-12.1.0/libstdc++-v3/include/std/mutex) (vòng lặp mới của `std::lock`).
- GCC, *libstdc++ FAQ*, truy cập 2026: [Predefined Macros](https://gcc.gnu.org/onlinedocs/libstdc++/faq.html#faq.predefined) (`g++` định nghĩa `_GNU_SOURCE`).
- Linux kernel, *Linux v6.8*, 2024: [`kernel/futex/core.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/core.c) (chủ kết thúc khi giữ mutex robust), [`kernel/pid.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/pid.c) (cấp TID theo vòng), [`drivers/md/dm-ioctl.c`](https://github.com/torvalds/linux/blob/v6.8/drivers/md/dm-ioctl.c), [`drivers/md/dm.c`](https://github.com/torvalds/linux/blob/v6.8/drivers/md/dm.c), [`block/genhd.c`](https://github.com/torvalds/linux/blob/v6.8/block/genhd.c) và [`drivers/base/core.c`](https://github.com/torvalds/linux/blob/v6.8/drivers/base/core.c) (hai uevent `remove` khi đóng mapper device), [`block/bdev.c`](https://github.com/torvalds/linux/blob/v6.8/block/bdev.c) (holder của block device), [`arch/x86/entry/syscalls/syscall_64.tbl`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/entry/syscalls/syscall_64.tbl) (số của `futex`), [`Documentation/admin-guide/sysctl/kernel.rst`](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/sysctl/kernel.rst) (`perf_event_paranoid`).
- Linux man-pages project, *Linux man-pages 5.10*, 2020, bản trong Ubuntu 22.04: [prctl(2)](https://manpages.ubuntu.com/manpages/jammy/en/man2/prctl.2.html) (`PR_SET_PTRACER`), [proc(5)](https://manpages.ubuntu.com/manpages/jammy/en/man5/proc.5.html) (`/proc/<pid>/task/<tid>/syscall`).
- Ubuntu manpages, truy cập 2026: [pid_namespaces(7)](https://manpages.ubuntu.com/manpages/noble/man7/pid_namespaces.7.html) của Ubuntu 24.04 (`ns_last_pid`), [nm(1)](https://manpages.ubuntu.com/manpages/jammy/en/man1/nm.1.html) của Ubuntu 22.04 (chữ `D`).
- Intel, *Intel 64 and IA-32 Architectures Optimization Reference Manual, Volume 1*, 248966-051US, 2026: [mục 3.4.2.4](https://cdrdv2-public.intel.com/930021/248966-051-optimization-reference-manual-vol1.pdf#page=110) (LSD).
- cryptsetup, *cryptsetup 2.7.0*, 2024: [`lib/utils_device.c`](https://gitlab.com/cryptsetup/cryptsetup/-/blob/v2.7.0/lib/utils_device.c) (mở đĩa với `O_EXCL`).
- Python Software Foundation, *CPython 3.14.8*, 2026: [`Python/lock.c`](https://github.com/python/cpython/blob/v3.14.8/Python/lock.c) và [`Include/internal/pycore_lock.h`](https://github.com/python/cpython/blob/v3.14.8/Include/internal/pycore_lock.h) (mutex đệ quy của `RLock`), [`Modules/_threadmodule.c`](https://github.com/python/cpython/blob/v3.14.8/Modules/_threadmodule.c) và [`Lib/threading.py`](https://github.com/python/cpython/blob/v3.14.8/Lib/threading.py) (`Condition` unlock hết các cấp).
- Oracle, *The Java Language Specification, Java SE 21 Edition*, 2023: [mục 17.2.1](https://docs.oracle.com/javase/specs/jls/se21/html/jls-17.html#jls-17.2.1) (`wait()` khi giữ nhiều cấp).
- Microsoft, *Win32 documentation*, truy cập 2026: [*Critical Section Objects*](https://learn.microsoft.com/en-us/windows/win32/sync/critical-section-objects), [*EnterCriticalSection*](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-entercriticalsection), [*LeaveCriticalSection*](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-leavecriticalsection), [*Mutex Objects*](https://learn.microsoft.com/en-us/windows/win32/sync/mutex-objects), [*ReleaseMutex*](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-releasemutex), [*WaitForSingleObject*](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-waitforsingleobject), [*Slim Reader/Writer (SRW) Locks*](https://learn.microsoft.com/en-us/windows/win32/sync/slim-reader-writer--srw--locks), [*SleepConditionVariableCS*](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-sleepconditionvariablecs), [*FilterConnectCommunicationPort*](https://learn.microsoft.com/en-us/windows/win32/api/fltuser/nf-fltuser-filterconnectcommunicationport), [*FilterGetMessage*](https://learn.microsoft.com/en-us/windows/win32/api/fltuser/nf-fltuser-filtergetmessage).
- Microsoft, *MSVC STL*, tag vs-2022-17.14, 2025: [`stl/src/mutex.cpp`](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/src/mutex.cpp) (so chủ, thêm cấp, unlock), [`stl/inc/mutex`](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/mutex) (số cấp tối đa), [`stl/inc/__msvc_threads_core.hpp`](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/__msvc_threads_core.hpp) (ba biến trạng thái).
- David Butenhof, [*Re: recursive mutexes*](http://zaval.org/resources/library/butenhof1.html), comp.programming.threads, 17/5/2005, bản chép lại trên một trang cá nhân (ý kiến của một tác giả của POSIX threads).
- OPSWAT, *MetaDefender Drive*, mã nguồn, 2026, chép nguyên file vào [`code/mdd/`](code/mdd/): `mdd-drive-backend` ở commit `92217bd4` (`MediaManager.h`, `MediaManager.cpp`, `media.cpp`, `DiskMonitor.cpp`, `TransferFiles/MediaMonitoring.h`), `xplat` ở commit `c7cc7e93` (`fv-win-driver/src/LibWamfApi/FilterCommunicationPortWithReconnect.h`, `FilterCommunicationPortWithReconnect.cpp`, `WamfImpl.cpp`).
- OPSWAT, *MetaDefender Drive*, SMC, 2026: `mdd-drive-smc` ở commit `8b778e16` (`backend/src/SecurityStorage/SecurityStorage.cpp`), chép vào [`code/mdd/smc/`](code/mdd/smc/).
