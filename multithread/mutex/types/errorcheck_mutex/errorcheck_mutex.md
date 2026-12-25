# Mutex kiểm lỗi (error-checking mutex)

> Note này đọc sau [mutex.md](../../mutex.md), nhất là mục 3.1 (futex word và ba trạng thái 0, 1, 2), mục 3.3 (lock và unlock trong glibc) và mục 5 (deadlock). Mục 4.2 và 6.3 dùng thêm hợp đồng của wait và notify, ở mục 2.2 của [condition_variable.md](../../../condition_variable/condition_variable.md). Mục 6.3 còn dùng các trường của `pthread_cond_t`, ở mục 6.1 tới 6.3 của note đó.
>
> Mutex kiểm lỗi trả mã lỗi khi bị dùng sai. Ví dụ, thread đang giữ nó mà lock lần nữa thì nhận `EDEADLK`. Điều đáng ngạc nhiên nhất là khi không ai đọc mã đó, nó còn hại hơn mutex thường. Lấy ca một hàm đang giữ mutex gọi hàm khác cũng lock mutex đó. Mutex thường treo ngay ở lần lock thứ hai. Mutex kiểm lỗi trả `EDEADLK`. Hàm bên trong bỏ qua mã đó, chạy tiếp, rồi unlock, và lần unlock này thành công. Hàm bên ngoài chạy nốt phần còn lại mà không giữ mutex. Trong lab ở mục 8, mỗi vòng là một lần hai thread cùng gọi `transfer()`, hàm chuyển một đơn vị từ biến này sang biến khác. Cả 20 lần chạy đều có vòng mà một thread thấy tổng sai, trung vị (median) là 231 216 trên 1 000 000 vòng.
>
> Số đo là output thật, trên CPU Intel Core Ultra 7 165H (x86-64) với Ubuntu 22.04.5, kernel `6.8.0-40-generic` và glibc 2.35 (gói `2.35-0ubuntu3.20`). Công cụ là GCC 11.4 với libstdc++ 11, gdb 12.1, strace 5.16, perf 6.8 và Valgrind 3.18.1. Lab nào ghim thread thì ghim vào CPU 6 và CPU 10, là hai P-core khác nhau. Lab ghim bốn thread dùng thêm CPU 0 và CPU 3, là hai P-core khác nữa. Link tới glibc trỏ vào tag `glibc-2.35`, tới libstdc++ và ThreadSanitizer vào tag `releases/gcc-11.4.0`, tới kernel vào tag `v6.8`, tới Valgrind vào tag `VALGRIND_3_18_1`. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Muốn chạy lại thì dùng một thư mục riêng cho mỗi mục lớn, và chạy theo thứ tự của note. Mục 15.1 và 16.1 cần thêm file `checked_mutex.hpp` ở mục 9.1. Code của MetaDefender Drive (MDD) và MetaDefender Drive Toolkit (DTK) được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/) và [`code/dtk/`](code/dtk/), giữ đúng số dòng.

## 1. Ý chính cần nắm

> **Mutex kiểm lỗi là một mutex có thêm một phép so: thread gọi có phải là chủ (owner) không.** Nhờ phép so đó, ba cách dùng sai trả về mã lỗi ngay tại lời gọi, thay vì treo hay hỏng trong im lặng.

- **Là gì.** Tên trong POSIX là `PTHREAD_MUTEX_ERRORCHECK`. Chủ lock lại thì nhận `EDEADLK`. Unlock mutex của thread khác, hay unlock mutex không ai giữ, thì nhận `EPERM` (mục 2, 4.1). glibc 2.35 vốn đã ghi chủ của mutex thường vào trường `__owner`, nên loại này chỉ đọc và so thêm, không thêm lệnh atomic nào (mục 6). Khi không ai tranh mutex, phần thêm đó là 10.5 chu kỳ (cycle) mỗi cặp lock và unlock trong process nhiều thread (mục 11.1).
- **Để làm gì.** Để tìm lỗi lock lúc phát triển và lúc test. Trong C++ thì bọc nó trong một class: `lock()` ném exception, `unlock()` gọi `abort()`, nên không ai bỏ qua được lỗi (mục 9.1). Class đó còn cho một hàm tự kiểm rằng người gọi đang giữ mutex (mục 9.3, 15.1). Với chương trình đã build thì chen loại này vào bằng `LD_PRELOAD` (mục 10).
- **Vì sao phải hiểu cơ chế.** Mutex này chỉ báo, không sửa. Không ai đọc mã trả về thì lần lock hỏng dẫn tới dữ liệu hỏng (mục 8). Phép so cũng chỉ hỏi một câu, "chủ có phải là mình không". Vì vậy nó không thấy deadlock giữa hai thread (mục 7.1). Nó còn trả lời sai khi `__owner` không khớp với chủ thật, như trong process con của `fork()` (mục 7.3) hay trong signal handler (mục 7.4).

## 2. Định nghĩa

Thread đang giữ một mutex là **chủ** (owner) của nó. Mutex không ai giữ là **mutex tự do** (free mutex). Chủ gọi lock lần nữa trên chính mutex đó là **lock lại** (relock). Với mutex thường, lần lock đó chờ một lần unlock mà chỉ chính thread này làm được. Đó là **tự deadlock** (self-deadlock).

Lock lại khó thấy nhất khi nó đi qua hai hàm. Một hàm đang giữ mutex gọi một hàm khác, và hàm kia cũng lock mutex đó. Note này gọi lần lock bên trong là **lock lồng** (nested lock).

**Mutex kiểm lỗi** (error-checking mutex) nhớ chủ, và so thread gọi với chủ. Tên của nó trong POSIX là `PTHREAD_MUTEX_ERRORCHECK`. Tên của mutex thường là `PTHREAD_MUTEX_NORMAL`. Nhờ phép so đó, ba lỗi dùng sai thành mã trả về ([POSIX, `pthread_mutex_lock`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutex_lock.html)):

- **Lock lại** trả `EDEADLK`.
- **Unlock mutex mà thread khác đang giữ** trả `EPERM`.
- **Unlock mutex tự do** trả `EPERM`.

Hình dưới đây đặt hai loại mutex cạnh nhau trong ba ca đó. Mỗi ô cho biết hàm trả về gì, rồi mutex ở trạng thái nào:

<p align="center">
  <img src="images/misuse.svg" alt="Ba lỗi dùng sai. Mutex thường: T lock lại thì chờ chính nó, U unlock mutex của T thì mutex thành tự do, unlock mutex tự do thì __nusers lệch thành -1. Mutex kiểm lỗi: trả EDEADLK, EPERM, EPERM và không đổi gì">
</p>

Chương trình dưới đây chạy đúng ba ca đó, và in mã mà hàm trả về. T là thread giữ mutex, U là thread khác. Ở ca 1, thread chính chờ T tối đa 500 ms. Ở ca 3, chương trình in thêm `__nusers`, trường mà glibc dùng để đếm số thread đang dùng mutex:

<details>
<summary>Code</summary>

```cpp
// Three ways to misuse a mutex, on a NORMAL and on an ERRORCHECK mutex.
// T holds the mutex, U is another thread. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread misuse.cpp -o misuse && ./misuse
#include <pthread.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <future>
#include <thread>

// Never freed: a thread stuck in lock() still uses the mutex at exit.
pthread_mutex_t* make_mutex(int type) {
    auto* mtx = new pthread_mutex_t;
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, type);
    pthread_mutex_init(mtx, &attr);
    pthread_mutexattr_destroy(&attr);
    return mtx;
}

void lock_again(int type) {
    auto* mtx = make_mutex(type);
    auto* code = new std::promise<int>;
    std::thread([=] {
        pthread_mutex_lock(mtx);
        code->set_value(pthread_mutex_lock(mtx));
    }).detach();

    auto second = code->get_future();
    if (second.wait_for(std::chrono::milliseconds(500)) == std::future_status::ready)
        std::printf("  1. T locks again:         %s\n", strerrorname_np(second.get()));
    else
        std::printf("  1. T locks again:         still waiting after 500 ms\n");
}

void unlock_by_other(int type) {
    auto* mtx = make_mutex(type);
    pthread_mutex_lock(mtx);  // the main thread is T and never unlocks
    std::thread([=] {
        int unlock_code = pthread_mutex_unlock(mtx);
        int try_code = pthread_mutex_trylock(mtx);
        std::printf("  2. U unlocks T's mutex:   %s, then U's trylock: %s\n",
                    strerrorname_np(unlock_code), strerrorname_np(try_code));
    }).join();
}

void unlock_free(int type) {
    auto* mtx = make_mutex(type);
    int code = pthread_mutex_unlock(mtx);
    std::printf("  3. unlock a free mutex:   %s, __nusers is now %d\n", strerrorname_np(code),
                static_cast<int>(mtx->__data.__nusers));
}

int main() {
    for (int type : {PTHREAD_MUTEX_NORMAL, PTHREAD_MUTEX_ERRORCHECK}) {
        std::printf("%s\n", type == PTHREAD_MUTEX_NORMAL ? "NORMAL" : "ERRORCHECK");
        lock_again(type);
        unlock_by_other(type);
        unlock_free(type);
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread misuse.cpp -o misuse && ./misuse
# -> NORMAL
# ->   1. T locks again:         still waiting after 500 ms
# ->   2. U unlocks T's mutex:   0, then U's trylock: 0
# ->   3. unlock a free mutex:   0, __nusers is now -1
# -> ERRORCHECK
# ->   1. T locks again:         EDEADLK
# ->   2. U unlocks T's mutex:   EPERM, then U's trylock: EBUSY
# ->   3. unlock a free mutex:   EPERM, __nusers is now 0
for i in $(seq 20); do ./misuse | md5sum; done | sort | uniq -c | awk '{print $1 " runs with the same output"}'
# -> 20 runs with the same output
```

</details>

- **Mutex thường không báo lỗi nào.** Ở ca 1, T vẫn chờ sau 500 ms. Ở ca 2, U unlock được mutex của T, rồi lấy luôn mutex đó. T chưa gọi unlock lần nào, nên cả hai thread đều tin mình đang giữ mutex. Ở ca 3, lần unlock thừa làm `__nusers` lệch thành -1.
- **Mutex kiểm lỗi từ chối cả ba ca, và không đổi gì.** Sau khi U nhận `EPERM`, `trylock` của U trả `EBUSY`, vì T vẫn giữ mutex. Ở ca 3, `__nusers` vẫn là 0.
- **POSIX bắt buộc cả cột phải của hình, và ô lock lại của cột trái.** Ba mã lỗi của mutex kiểm lỗi nằm trong danh sách "shall fail". Mutex thường lock lại thì phải deadlock. Còn hai ô unlock của mutex thường là undefined behavior (UB). Hai số `0` trong Output vì vậy chỉ là hành vi của glibc 2.35.

Lab chỉ cho thấy T chưa thoát ra sau 500 ms. Source thì cho biết nó sẽ chờ mãi: nhánh của mutex thường không so chủ ([`pthread_mutex_lock.c`, dòng 88-95](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L88-L95)), và chỉ một lần unlock mới đánh thức được T. Cả ba ca cho cùng một output ở 20 lần chạy.

## 3. Cách tạo

### 3.1. Attribute của POSIX và initializer của glibc

Loại của mutex được chọn lúc khởi tạo. Có hai cách tạo mutex kiểm lỗi:

<div align="center">

| Cách | Viết | Cần |
|:---|:---|:---|
| POSIX, lúc chạy | `pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK)`, rồi `pthread_mutex_init(&m, &attr)` | `<pthread.h>` |
| glibc, lúc compile | `pthread_mutex_t m = PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP;` | `<pthread.h>` và `_GNU_SOURCE` |

</div>

POSIX chỉ có một initializer tĩnh là `PTHREAD_MUTEX_INITIALIZER`. Nó tương đương với việc khởi tạo bằng attribute mặc định ([POSIX, `pthread_mutex_destroy`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutex_destroy.html)). Loại mặc định, `PTHREAD_MUTEX_DEFAULT`, thì tùy bản cài. Với glibc nó là mutex thường ([`pthread.h`, dòng 47-59](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthread.h#L47-L59)). Với FreeBSD nó là chính mutex kiểm lỗi ([`pthread.h` của FreeBSD 14.5, dòng 131-139](https://github.com/freebsd/freebsd-src/blob/release/14.5.0/include/pthread.h#L131-L139)).

Chương trình dưới đây tạo mutex kiểm lỗi bằng cả hai cách, rồi so hai object từng byte. Nó in `__kind`, trường mà glibc dùng để ghi loại mutex. Nó cũng thử hai giá trị loại không hợp lệ, và đổi attribute sau khi mutex đã được khởi tạo:

<details>
<summary>Code</summary>

```c
/* How an ERRORCHECK mutex is created, and what ends up in __kind. Build and run:
     gcc -D_GNU_SOURCE -O2 -Wall -Wextra -pthread init.c -o init && ./init */
#include <pthread.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    pthread_mutexattr_t attr;
    pthread_mutex_t by_attr, normal;
    pthread_mutex_t by_macro = PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP;
    pthread_mutex_t plain = PTHREAD_MUTEX_INITIALIZER;
    int type;

    pthread_mutexattr_init(&attr);
    pthread_mutexattr_gettype(&attr, &type);
    printf("type of a new attribute:           %d (DEFAULT %d, NORMAL %d, ERRORCHECK %d)\n", type,
           PTHREAD_MUTEX_DEFAULT, PTHREAD_MUTEX_NORMAL, PTHREAD_MUTEX_ERRORCHECK);

    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
    pthread_mutex_init(&by_attr, &attr);
    printf("__kind, settype(ERRORCHECK):       %d\n", by_attr.__data.__kind);
    printf("__kind, ERRORCHECK initializer:    %d\n", by_macro.__data.__kind);
    printf("the two objects, %zu bytes:         %s\n", sizeof by_attr,
           memcmp(&by_attr, &by_macro, sizeof by_attr) == 0 ? "identical" : "different");

    printf("settype(-1):                       %s\n", strerrorname_np(pthread_mutexattr_settype(&attr, -1)));
    printf("settype(4):                        %s\n", strerrorname_np(pthread_mutexattr_settype(&attr, 4)));
    pthread_mutexattr_gettype(&attr, &type);
    printf("type after the two failed calls:   %d\n", type);

    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_NORMAL);
    pthread_mutexattr_gettype(&attr, &type);
    printf("attribute changed to NORMAL:       type %d, __kind of the old mutex still %d\n", type,
           by_attr.__data.__kind);
    printf("the old mutex, locked twice:       %s", strerrorname_np(pthread_mutex_lock(&by_attr)));
    printf(", %s\n", strerrorname_np(pthread_mutex_lock(&by_attr)));

    pthread_mutex_init(&normal, &attr);
    printf("__kind, PTHREAD_MUTEX_INITIALIZER: %d\n", plain.__data.__kind);
    printf("__kind, settype(NORMAL):           %d\n", normal.__data.__kind);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -D_GNU_SOURCE -O2 -Wall -Wextra -pthread init.c -o init && ./init
# -> type of a new attribute:           0 (DEFAULT 0, NORMAL 0, ERRORCHECK 2)
# -> __kind, settype(ERRORCHECK):       2
# -> __kind, ERRORCHECK initializer:    2
# -> the two objects, 40 bytes:         identical
# -> settype(-1):                       EINVAL
# -> settype(4):                        EINVAL
# -> type after the two failed calls:   2
# -> attribute changed to NORMAL:       type 0, __kind of the old mutex still 2
# -> the old mutex, locked twice:       0, EDEADLK
# -> __kind, PTHREAD_MUTEX_INITIALIZER: 0
# -> __kind, settype(NORMAL):           512
for i in $(seq 20); do ./init | md5sum; done | sort | uniq -c | awk '{print $1 " runs with the same output"}'
# -> 20 runs with the same output
```

</details>

- **Hai cách cho hai object giống nhau từng byte.** `__kind` là 2, tức giá trị của `PTHREAD_MUTEX_ERRORCHECK`. Mọi byte khác là 0 ([`pthread_mutex_init.c`, dòng 88-92](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_init.c#L88-L92), [`struct_mutex.h`, dòng 55-57](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86/nptl/bits/struct_mutex.h#L55-L57)).
- **Quên đặt loại thì nhận mutex thường.** Attribute mới có loại 0, tức NORMAL.
- **Loại không hợp lệ bị từ chối.** `settype(-1)` và `settype(4)` trả `EINVAL`, và attribute giữ loại cũ. glibc chỉ nhận giá trị từ 0 tới 3 ([`pthread_mutexattr_settype.c`, dòng 27-28](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutexattr_settype.c#L27-L28)).
- **Mutex chép loại từ attribute lúc khởi tạo.** Đổi attribute sau đó không đổi mutex: `__kind` vẫn là 2, và lock hai lần vẫn cho `0` rồi `EDEADLK`.
- **Mutex thường có hai giá trị `__kind`.** `PTHREAD_MUTEX_INITIALIZER` cho 0, còn `settype(PTHREAD_MUTEX_NORMAL)` cho 512. Số 512 là cờ tắt lock elision, tức cách thử chạy critical section bằng transaction phần cứng ([`pthread_mutexattr_settype.c`, dòng 30-33](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutexattr_settype.c#L30-L33)). glibc bỏ cờ này đi trước khi so loại, nên cả hai giá trị đi cùng một nhánh ([`pthreadP.h`, dòng 122-126](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h#L122-L126)).

Hậu tố `_NP` của initializer nghĩa là không portable (non-portable). Trong C, glibc chỉ khai báo macro này khi có `_GNU_SOURCE` ([`pthread.h`, dòng 92-99](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthread.h#L92-L99)). File dưới đây chỉ có một dòng khai báo mutex, được compile theo ba cách:

<details>
<summary>Code</summary>

```c
/* The static initializer is a GNU extension. Compile only:
     gcc -c macro.c; gcc -D_GNU_SOURCE -c macro.c; g++ -c macro.c */
#include <pthread.h>

pthread_mutex_t mtx = PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP;
```

</details>

<details>
<summary>Output</summary>

```bash
LC_ALL=C gcc -c macro.c; echo "exit status $?"
# -> macro.c:5:23: error: 'PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP' undeclared here (not in a function)
# ->     5 | pthread_mutex_t mtx = PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP;
# ->       |                       ^~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~
# -> exit status 1
gcc -D_GNU_SOURCE -c macro.c; echo "exit status $?"
# -> exit status 0
g++ -c macro.c; echo "exit status $?"
# -> exit status 0
g++ -dM -E -x c++ /dev/null | grep _GNU_SOURCE
# -> #define _GNU_SOURCE 1
```

</details>

`gcc` không có cờ thì báo macro chưa được khai báo. `g++` compile được, vì trên Linux nó tự định nghĩa `_GNU_SOURCE` ([FAQ của libstdc++](https://gcc.gnu.org/onlinedocs/libstdc++/faq.html#faq.predefined)).

Tên loại thì có một cái bẫy khác: trong glibc 2.35, `PTHREAD_MUTEX_ERRORCHECK` là một hằng `enum`, không phải macro ([`pthread.h`, dòng 47-59](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthread.h#L47-L59)). Preprocessor vì vậy không biết tên này. POSIX cũng không hứa rằng các hằng này dùng được trong `#if` ([XBD 3.363](https://pubs.opengroup.org/onlinepubs/9799919799/basedefs/V1_chap03.html#tag_03_363)). Code hỏi `#ifdef PTHREAD_MUTEX_ERRORCHECK` trước khi đặt loại sẽ bỏ qua bước đó. Chương trình dưới đây tạo một mutex theo cách ấy và một mutex đặt loại thẳng. Sau đó nó thử lock lại cả hai, với một hạn chót (deadline) đã qua để không bao giờ phải chờ:

<details>
<summary>Code</summary>

```c
// Which mutex does code get when it asks for the type with #ifdef first?
// Build and run:
//   gcc -O2 -Wall -Wextra -pthread is_macro.c -o is_macro && ./is_macro
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

// Start-up test: the owner locks again with a deadline in 1970, so the call
// returns at once on every non-recursive type.
static const char *second_lock(pthread_mutex_t *mtx) {
    struct timespec past = {0, 0};
    pthread_mutex_lock(mtx);
    int code = pthread_mutex_timedlock(mtx, &past);
    pthread_mutex_unlock(mtx);
    return code == EDEADLK ? "EDEADLK" : code == ETIMEDOUT ? "ETIMEDOUT" : strerror(code);
}

int main(void) {
    pthread_mutexattr_t attr;
    pthread_mutex_t asked_first, set_directly;
    pthread_mutexattr_init(&attr);
#ifdef PTHREAD_MUTEX_ERRORCHECK
    puts("#ifdef is true");
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
#else
    puts("#ifdef is false");
#endif
    pthread_mutex_init(&asked_first, &attr);

    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
    pthread_mutex_init(&set_directly, &attr);
    printf("value of PTHREAD_MUTEX_ERRORCHECK: %d\n", PTHREAD_MUTEX_ERRORCHECK);
    printf("type set inside #ifdef: second lock returns %s\n", second_lock(&asked_first));
    printf("type set directly:      second lock returns %s\n", second_lock(&set_directly));
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -Wextra -pthread is_macro.c -o is_macro && ./is_macro
# -> #ifdef is false
# -> value of PTHREAD_MUTEX_ERRORCHECK: 2
# -> type set inside #ifdef: second lock returns ETIMEDOUT
# -> type set directly:      second lock returns EDEADLK
echo '#include <pthread.h>' | gcc -dM -E - | grep -c 'PTHREAD_MUTEX_ERRORCHECK '
# -> 0
for i in $(seq 20); do ./is_macro | md5sum; done | sort | uniq -c | awk '{print $1 " runs with the same output"}'
# -> 20 runs with the same output
```

</details>

- **Với glibc, `#ifdef` đó bỏ qua phần code bên trong, dù hằng có giá trị 2.** Preprocessor chạy trước khi compiler đọc `enum`. Lệnh thứ hai đếm được 0 macro có tên đó sau khi include `<pthread.h>`.
- **Mutex tạo theo cách ấy là mutex thường, và không có cảnh báo nào.** Lần lock lại trả `ETIMEDOUT` thay cho `EDEADLK`, dù compile với `-Wall -Wextra`.

Vì vậy hãy gọi thẳng `pthread_mutexattr_settype()`. Hàm `second_lock()` trong chương trình cũng là một phép kiểm dùng được trong unit test, hay một lần lúc chương trình khởi động. Nó cho biết mutex có thật sự kiểm lỗi không, và không treo khi câu trả lời là không.

### 3.2. C11 và C++

Thư viện chuẩn của C11 và của C++ đều không có mutex kiểm lỗi. `mtx_init()` của C11 chỉ liệt kê bốn tổ hợp: `mtx_plain`, `mtx_timed`, và mỗi loại đó kèm `mtx_recursive` ([bản nháp N1570, mục 7.26.4.2](https://www.open-std.org/jtc1/sc22/wg14/www/docs/n1570.pdf)). Chương trình dưới đây in `__kind` của ba tổ hợp:

<details>
<summary>Code</summary>

```c
/* The pthread type behind each C11 mutex type. Build and run:
     gcc -std=c11 -O2 -Wall -Wextra -pthread c11.c -o c11 && ./c11 */
#include <pthread.h>
#include <stdio.h>
#include <threads.h>

static void show(const char *name, int type) {
    mtx_t mtx;
    int code = mtx_init(&mtx, type);
    printf("%-26s %s, __kind %d\n", name, code == thrd_success ? "thrd_success" : "thrd_error",
           ((pthread_mutex_t *)&mtx)->__data.__kind);
    mtx_destroy(&mtx);
}

int main(void) {
    show("mtx_plain", mtx_plain);
    show("mtx_timed", mtx_timed);
    show("mtx_plain | mtx_recursive", mtx_plain | mtx_recursive);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -std=c11 -O2 -Wall -Wextra -pthread c11.c -o c11 && ./c11
# -> mtx_plain                  thrd_success, __kind 512
# -> mtx_timed                  thrd_success, __kind 512
# -> mtx_plain | mtx_recursive  thrd_success, __kind 1
for i in $(seq 20); do ./c11 | md5sum; done | sort | uniq -c | awk '{print $1 " runs with the same output"}'
# -> 20 runs with the same output
```

</details>

Không tổ hợp nào có `__kind` là 2. glibc đổi `mtx_plain` và `mtx_timed` thành mutex thường ([`mtx_init.c`, dòng 38-49](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/pthread/mtx_init.c#L38-L49)). Có `mtx_recursive` thì nó thành mutex đệ quy (recursive mutex). C11 cũng không có mã riêng cho lỗi lock lại. Khi `pthread_mutex_lock()` trả một mã lỗi như `EDEADLK`, `mtx_lock()` của glibc chỉ trả `thrd_error` ([`thrd_priv.h`, dòng 27-43](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/pthread/thrd_priv.h#L27-L43)).

Trong C++, `std::mutex` của libstdc++ 11 được khởi tạo bằng `PTHREAD_MUTEX_INITIALIZER`, tức là mutex thường ([`std_mutex.h`, dòng 62-63](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h#L62-L63), [`gthr-posix.h`, dòng 59](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libgcc/gthr-posix.h#L59)). Hai chế độ debug của libstdc++ không đổi điều đó. Chương trình dưới đây lock một `std::mutex` hai lần, ở bản build thường và ở hai bản build debug:

<details>
<summary>Code</summary>

```cpp
// std::mutex locked twice by one thread. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread twice.cpp -o twice && timeout 2 ./twice
#include <cstdio>
#include <mutex>

int main() {
    std::mutex mtx;
    mtx.lock();
    std::fprintf(stderr, "locked once\n");
    mtx.lock();
    std::fprintf(stderr, "locked twice\n");
}
```

</details>

<details>
<summary>Output</summary>

```bash
for flag in "" -D_GLIBCXX_DEBUG -D_GLIBCXX_ASSERTIONS; do
  g++ -std=c++17 -O2 -Wall -Wextra -pthread $flag twice.cpp -o twice
  timeout 2 ./twice; echo "flag '$flag': exit status $?"
done
# -> locked once
# -> flag '': exit status 124
# -> locked once
# -> flag '-D_GLIBCXX_DEBUG': exit status 124
# -> locked once
# -> flag '-D_GLIBCXX_ASSERTIONS': exit status 124
```

</details>

Cả ba bản in `locked once` rồi treo. `timeout` dừng chúng sau 2 giây, và trả mã 124. `lock()` chỉ ném exception khi `pthread_mutex_lock()` trả về mã khác 0 ([`std_mutex.h`, dòng 97-105](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h#L97-L105)). Với mutex thường thì lời gọi đó không trả về, nên không có mã nào để ném. Theo chuẩn C++, lock lại một `std::mutex` là UB ([[thread.mutex.requirements.mutex], đoạn 7](https://timsong-cpp.github.io/cppwp/n4861/thread.mutex.requirements.mutex#7)). Treo là kết quả của libstdc++ 11 trên glibc 2.35.

Muốn dùng mutex kiểm lỗi trong C++ thì phải bọc `pthread_mutex_t` trong một class. Mục 9 làm việc đó.

## 4. Quy tắc lock và unlock

### 4.1. Mã trả về

Chương trình dưới đây gọi từng hàm trong 15 tình huống, trên mutex kiểm lỗi và trên mutex thường. Nó in mã trả về và thời gian chờ, làm tròn tới 10 ms. Phần đầu tên hàng cho biết ai giữ mutex lúc gọi: `owner` là chính thread gọi, `other` là thread khác, `owner exited` là một thread đã kết thúc mà không unlock, `free` là không ai:

<details>
<summary>Code</summary>

```cpp
// What each call returns and how long it takes, on a NORMAL and on an
// ERRORCHECK mutex. Every cell uses a new mutex and a new calling thread.
// Times are rounded to 10 ms. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread codes.cpp -o codes && ./codes
#include <pthread.h>

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <future>
#include <string>
#include <thread>

using call_fn = int (*)(pthread_mutex_t*);

// Who holds the mutex when the calling thread makes the call.
enum class holder { caller, main_thread, dead_thread, nobody };

struct row {
    const char* name;
    holder held_by;
    call_fn call;
};

timespec after_200ms(clockid_t clock) {
    timespec at;
    clock_gettime(clock, &at);
    at.tv_nsec += 200'000'000;
    if (at.tv_nsec >= 1'000'000'000) {
        at.tv_nsec -= 1'000'000'000;
        ++at.tv_sec;
    }
    return at;
}

int timedlock(pthread_mutex_t* mtx) {
    timespec at = after_200ms(CLOCK_REALTIME);
    return pthread_mutex_timedlock(mtx, &at);
}

int clocklock(pthread_mutex_t* mtx) {
    timespec at = after_200ms(CLOCK_MONOTONIC);
    return pthread_mutex_clocklock(mtx, CLOCK_MONOTONIC, &at);
}

int unlock_destroy(pthread_mutex_t* mtx) {
    pthread_mutex_unlock(mtx);
    return pthread_mutex_destroy(mtx);
}

int cond_wait(pthread_mutex_t* mtx) {
    pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
    return pthread_cond_wait(&cond, mtx);
}

int cond_timedwait(pthread_mutex_t* mtx) {
    pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
    timespec at = after_200ms(CLOCK_REALTIME);
    return pthread_cond_timedwait(&cond, mtx, &at);
}

int cond_clockwait(pthread_mutex_t* mtx) {
    pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
    timespec at = after_200ms(CLOCK_MONOTONIC);
    return pthread_cond_clockwait(&cond, mtx, CLOCK_MONOTONIC, &at);
}

std::string cell(int type, const row& r) {
    auto* mtx = new pthread_mutex_t;  // never freed: a stuck thread still uses it
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, type);
    pthread_mutex_init(mtx, &attr);

    if (r.held_by == holder::main_thread) pthread_mutex_lock(mtx);
    if (r.held_by == holder::dead_thread) std::thread(pthread_mutex_lock, mtx).join();

    auto* text = new std::promise<std::string>;
    std::thread([=] {
        if (r.held_by == holder::caller) pthread_mutex_lock(mtx);
        auto start = std::chrono::steady_clock::now();
        int code = r.call(mtx);
        std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - start;
        char line[32];
        std::snprintf(line, sizeof line, "%s after %.0f ms", strerrorname_np(code),
                      std::round(took.count() / 10) * 10);
        text->set_value(line);
    }).detach();

    auto result = text->get_future();
    if (result.wait_for(std::chrono::milliseconds(500)) == std::future_status::timeout) return "waits > 500 ms";
    return result.get();
}

int main() {
    const row rows[] = {
        {"owner: lock", holder::caller, pthread_mutex_lock},
        {"owner: trylock", holder::caller, pthread_mutex_trylock},
        {"owner: timedlock 200 ms", holder::caller, timedlock},
        {"owner: clocklock 200 ms", holder::caller, clocklock},
        {"other: lock", holder::main_thread, pthread_mutex_lock},
        {"other: trylock", holder::main_thread, pthread_mutex_trylock},
        {"other: timedlock 200 ms", holder::main_thread, timedlock},
        {"other: unlock", holder::main_thread, pthread_mutex_unlock},
        {"other: destroy", holder::main_thread, pthread_mutex_destroy},
        {"owner exited: timedlock 200 ms", holder::dead_thread, timedlock},
        {"free: unlock", holder::nobody, pthread_mutex_unlock},
        {"free: destroy after that unlock", holder::nobody, unlock_destroy},
        {"free: cond_wait", holder::nobody, cond_wait},
        {"free: cond_timedwait 200 ms", holder::nobody, cond_timedwait},
        {"free: cond_clockwait 200 ms", holder::nobody, cond_clockwait},
    };
    std::printf("%-33s%-24s%s\n", "", "NORMAL", "ERRORCHECK");
    for (const row& r : rows)
        std::printf("%-33s%-24s%s\n", r.name, cell(PTHREAD_MUTEX_NORMAL, r).c_str(),
                    cell(PTHREAD_MUTEX_ERRORCHECK, r).c_str());
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread codes.cpp -o codes && ./codes
# ->                                  NORMAL                  ERRORCHECK
# -> owner: lock                      waits > 500 ms          EDEADLK after 0 ms
# -> owner: trylock                   EBUSY after 0 ms        EBUSY after 0 ms
# -> owner: timedlock 200 ms          ETIMEDOUT after 200 ms  EDEADLK after 0 ms
# -> owner: clocklock 200 ms          ETIMEDOUT after 200 ms  EDEADLK after 0 ms
# -> other: lock                      waits > 500 ms          waits > 500 ms
# -> other: trylock                   EBUSY after 0 ms        EBUSY after 0 ms
# -> other: timedlock 200 ms          ETIMEDOUT after 200 ms  ETIMEDOUT after 200 ms
# -> other: unlock                    0 after 0 ms            EPERM after 0 ms
# -> other: destroy                   EBUSY after 0 ms        EBUSY after 0 ms
# -> owner exited: timedlock 200 ms   ETIMEDOUT after 200 ms  ETIMEDOUT after 200 ms
# -> free: unlock                     0 after 0 ms            EPERM after 0 ms
# -> free: destroy after that unlock  EBUSY after 0 ms        0 after 0 ms
# -> free: cond_wait                  waits > 500 ms          EPERM after 0 ms
# -> free: cond_timedwait 200 ms      ETIMEDOUT after 200 ms  EPERM after 0 ms
# -> free: cond_clockwait 200 ms      ETIMEDOUT after 200 ms  EPERM after 0 ms
for i in $(seq 20); do ./codes | md5sum; done | sort | uniq -c | awk '{print $1 " runs with the same output"}'
# -> 20 runs with the same output
```

</details>

Bảng dưới đây gom các hàng đó lại. Cột cuối cho biết POSIX nói gì về ô tương ứng:

<div align="center">

| Tình huống | `ERRORCHECK` | `NORMAL` | POSIX |
|:---|:---|:---|:---|
| Chủ gọi `lock` | `EDEADLK` | Còn chờ sau 500 ms | Bắt buộc ở cả hai loại |
| Chủ gọi `trylock` | `EBUSY` | `EBUSY` | Bắt buộc ở cả hai loại |
| Chủ gọi `timedlock` hay `clocklock`, hạn chót 200 ms | `EDEADLK` ngay | `ETIMEDOUT` sau 200 ms | `ERRORCHECK` được trả một trong hai mã |
| Thread khác gọi `lock`, `trylock`, `timedlock` | Chờ, `EBUSY`, `ETIMEDOUT` | Chờ, `EBUSY`, `ETIMEDOUT` | Bắt buộc ở cả hai loại |
| Chủ đã kết thúc, thread khác gọi `timedlock`, hạn chót 200 ms | `ETIMEDOUT` sau 200 ms | `ETIMEDOUT` sau 200 ms | Không có xử lý riêng (`PTHREAD_MUTEX_STALLED`) |
| Thread khác gọi `unlock` | `EPERM` | `0` | `EPERM` là bắt buộc, `NORMAL` là UB |
| Unlock mutex tự do | `EPERM` | `0` | `EPERM` là bắt buộc, `NORMAL` là UB |
| Destroy mutex tự do, sau lần unlock thừa đó | `0` | `EBUSY` | `0` là bắt buộc, `NORMAL` là UB |
| Destroy mutex mà thread khác đang giữ | `EBUSY` | `EBUSY` | UB ở cả hai loại |
| Chờ condition variable khi không giữ mutex | `EPERM` ngay | Chờ như bình thường | `EPERM` là bắt buộc, `NORMAL` là UB |

</div>

- **Mutex kiểm lỗi chỉ thêm hai mã lỗi.** Chủ lock lại thì nhận `EDEADLK`. Unlock mà không phải chủ thì nhận `EPERM`, kể cả khi mutex tự do. `EPERM` của các hàm `cond_*` cũng là lỗi unlock này, vì chúng unlock mutex ở bên trong (mục 4.2).
- **`trylock` của chủ trả `EBUSY`, không phải `EDEADLK`.** POSIX đòi hàm này trả về ngay khi mutex đang bị giữ bởi bất kỳ thread nào, kể cả thread gọi ([POSIX, `pthread_mutex_lock`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutex_lock.html)). Trong glibc, mutex kiểm lỗi và mutex thường đi chung một nhánh, và nhánh đó không so chủ ([`pthread_mutex_trylock.c`, dòng 69-81](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c#L69-L81), [dòng 449](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c#L449)). Vì vậy `EBUSY` không cho biết ai đang giữ mutex.
- **Hai hàm có hạn chót báo ngay, không đợi tới hạn.** glibc so chủ trước khi xét hạn chót ([`pthread_mutex_timedlock.c`, dòng 75-90](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c#L75-L90)). POSIX không đòi điều đó: khi hai lỗi cùng có thể xảy ra, hàm được trả lỗi nào cũng được ([POSIX XSH 2.3](https://pubs.opengroup.org/onlinepubs/9799919799/functions/V2_chap02.html#tag_16_03)). FreeBSD 14.5 chờ tới hết hạn rồi trả `ETIMEDOUT` ([`thr_mutex.c`, dòng 890-901](https://github.com/freebsd/freebsd-src/blob/release/14.5.0/lib/libthr/thread/thr_mutex.c#L890-L901)).
- **Chủ kết thúc mà chưa unlock thì không lỗi nào được báo.** Thread khác vẫn chờ tới hết hạn, như với mutex thường. Attribute robust mặc định là `PTHREAD_MUTEX_STALLED`, và với nó POSIX không xử lý riêng ca này ([POSIX, `pthread_mutexattr_getrobust`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutexattr_getrobust.html)). Báo rằng chủ đã kết thúc là việc của mutex robust (mục 4 của [robust.md](../robust/robust.md)).
- **Lần unlock thừa không đổi gì trong mutex kiểm lỗi.** Với mutex thường, nó giảm `__nusers` từ 0 xuống -1. `pthread_mutex_destroy()` sau đó trả `EBUSY` dù không ai giữ mutex, vì nó thấy `__nusers` khác 0 ([`pthread_mutex_destroy.c`, dòng 29-34](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_destroy.c#L29-L34)). Với mutex kiểm lỗi, `EPERM` được trả trước khi trường nào bị sửa, nên `destroy` trả `0`.

Ô nào POSIX gọi là UB thì kết quả chỉ là của glibc 2.35. Cả bảng giống nhau ở 20 lần chạy.

### 4.2. Condition variable

`pthread_cond_wait()` unlock mutex rồi cho thread ngủ, nên thread gọi phải đang giữ mutex đó (mục 2.2 của [condition_variable.md](../../../condition_variable/condition_variable.md)). Với mutex kiểm lỗi và mutex robust, POSIX bắt hàm này trả `EPERM` khi thread gọi không giữ mutex. Với mutex thường thì đó là UB ([POSIX, `pthread_cond_wait`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_wait.html)).

Chương trình dưới đây cho thread U gọi `pthread_cond_wait()` khi không giữ mutex, trong ba cảnh:

- `free`: không ai giữ mutex.
- `held`: thread T đang giữ mutex.
- `steal`: sau khi U gọi, T chờ đúng cách trên cùng condition variable, với hạn 1 giây. Rồi một thread thứ ba gửi đúng một signal.

Mỗi dòng Output in trạng thái của U và chủ của mutex ngay sau lời gọi. Phần giữa là mã mà U nhận và chủ của mutex lúc đó. Phần cuối là mã mà T nhận:

<details>
<summary>Code</summary>

```cpp
// normal_wait.cpp: U calls pthread_cond_wait() on a mutex that U does not
// hold. One run is one mutex type and one scene. T is the main thread.
//   free:  nobody holds the mutex, T sends one signal
//   held:  T holds the mutex during the bad call, T sends one signal
//   steal: T waits correctly after U (1 s limit), a third thread signals once
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread normal_wait.cpp -o normal_wait
//   ./normal_wait NORMAL|ERRORCHECK free|held|steal
#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <pthread.h>
#include <string>
#include <thread>
#include <unistd.h>

static pthread_cond_t c = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t m;
static std::atomic<int> u_tid{0};
static std::atomic<bool> u_done{false};
static int u_rc, u_owner;

static void u_main() {
  u_tid = gettid();
  u_rc = pthread_cond_wait(&c, &m);  // the bad call
  u_owner = __atomic_load_n(&m.__data.__owner, __ATOMIC_RELAXED);
  if (u_rc == 0) pthread_mutex_unlock(&m);
  u_done = true;
}

// True when U is blocked in a futex call (syscall 202) on __g_signals.
static bool u_blocked() {
  char path[64];
  snprintf(path, sizeof path, "/proc/self/task/%d/syscall", u_tid.load());
  FILE* f = fopen(path, "r");
  long nr = -1;
  void* addr = nullptr;
  if (f == nullptr) return false;
  int n = fscanf(f, "%ld %p", &nr, &addr);
  fclose(f);
  return n == 2 && nr == 202 && addr == &c.__data.__g_signals[0];
}

static const char* who(int tid) {
  return tid == 0 ? "nobody" : tid == gettid() ? "T" : tid == u_tid ? "U" : "?";
}
static const char* name(int rc) { return rc == 0 ? "0" : strerrorname_np(rc); }

int main(int argc, char** argv) {
  if (argc != 3) return 2;
  const std::string kind = argv[1], scene = argv[2];
  pthread_mutexattr_t a;
  pthread_mutexattr_init(&a);
  pthread_mutexattr_settype(&a, kind == "NORMAL" ? PTHREAD_MUTEX_NORMAL
                                                 : PTHREAD_MUTEX_ERRORCHECK);
  pthread_mutex_init(&m, &a);
  if (scene == "held") pthread_mutex_lock(&m);
  std::thread u(u_main);
  while (u_tid == 0 || !(u_done || u_blocked())) {}
  printf("%-10s %-5s | U %-7s owner %-6s |", kind.c_str(), scene.c_str(),
         u_done ? "is back" : "blocked", who(m.__data.__owner));
  const char* t_result = "-";
  if (scene == "steal") {
    timespec end;
    clock_gettime(CLOCK_REALTIME, &end);
    end.tv_sec += 1;
    pthread_mutex_lock(&m);
    std::thread s([] {
      pthread_mutex_lock(&m);  // succeeds only once T is waiting
      pthread_cond_signal(&c);
      pthread_mutex_unlock(&m);
    });
    t_result = name(pthread_cond_timedwait(&c, &m, &end));
    pthread_mutex_unlock(&m);
    s.join();
  } else {
    pthread_cond_signal(&c);
  }
  u.join();
  printf(" U's wait: %-5s owner then: %-6s | T's wait: %s\n", name(u_rc),
         who(u_owner), t_result);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread normal_wait.cpp -o normal_wait
all() { for k in NORMAL ERRORCHECK; do for s in free held steal; do timeout 10 ./normal_wait $k $s; done; done; }
all
# -> NORMAL     free  | U blocked owner nobody | U's wait: 0     owner then: U      | T's wait: -
# -> NORMAL     held  | U blocked owner nobody | U's wait: 0     owner then: U      | T's wait: -
# -> NORMAL     steal | U blocked owner nobody | U's wait: 0     owner then: U      | T's wait: ETIMEDOUT
# -> ERRORCHECK free  | U is back owner nobody | U's wait: EPERM owner then: nobody | T's wait: -
# -> ERRORCHECK held  | U is back owner T      | U's wait: EPERM owner then: T      | T's wait: -
# -> ERRORCHECK steal | U is back owner nobody | U's wait: EPERM owner then: nobody | T's wait: 0
for i in $(seq 20); do all | md5sum; done | sort | uniq -c
# ->      20 84f110aa87c0745be18a17633178fdd1  -
```

</details>

- **Với mutex thường, lời gọi sai trông như một lần chờ đúng.** U ngủ, được đánh thức, nhận `0`, rồi thành chủ. Lý do là wait lock lại mutex trước khi trả về ([`pthread_cond_wait.c`, dòng 605-609](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L605-L609)).
- **Thiệt hại rơi vào thread T, là thread không làm gì sai.** Ở `held`, mutex của T không còn chủ, dù T chưa gọi unlock. Ở `steal`, U lấy mất signal duy nhất, và T hết hạn với `ETIMEDOUT`.
- **Với mutex kiểm lỗi, U nhận `EPERM` ngay và T không bị ảnh hưởng.** Ở `held`, T vẫn là chủ. Ở `steal`, T nhận được signal và wait trả `0`.

Sáu dòng này giống nhau ở 20 lượt chạy. Ở `steal` với mutex thường, U nhận signal vì nó ngủ trước T. POSIX không hứa thứ tự đó. Mục 6.3 cho thấy glibc phải làm gì để U rút lui mà không lấy mất signal của T.

### 4.3. Kết hợp với robust, PI, PP và dùng chung

Loại mutex chỉ là một trong các thuộc tính của attribute. Ba thuộc tính dưới đây đặt được cùng lúc với nó:

- **Robust** báo cho thread kế tiếp khi chủ đã kết thúc.
- **Giao thức ưu tiên** là PI (kế thừa ưu tiên, `PTHREAD_PRIO_INHERIT`) hoặc PP (trần ưu tiên, `PTHREAD_PRIO_PROTECT`).
- **Dùng chung** (process-shared) cho nhiều process cùng dùng một mutex.

Chương trình dưới đây thử hai loại mutex với sáu tổ hợp của ba thuộc tính đó. Ở mỗi hàng, T lock, rồi gọi `trylock` và `timedlock` với hạn đã qua. Sau đó U thử unlock mutex của T. Cột `owner` cho biết T còn là chủ không. Cột cuối là kết quả của việc unlock một mutex tự do cùng loại:

<details>
<summary>Code</summary>

```cpp
// Misuse return codes of NORMAL and ERRORCHECK mutexes combined with other attributes.
// One thread T per row: T locks m, tries it again, then thread U unlocks it.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread combo.cpp -o combo && ./combo
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <initializer_list>
#include <pthread.h>
#include <string>
#include <thread>
#include <unistd.h>

struct extra {
    const char* name;
    int robust, protocol, pshared;
};

const extra extras[] = {
    {"none", PTHREAD_MUTEX_STALLED, PTHREAD_PRIO_NONE, PTHREAD_PROCESS_PRIVATE},
    {"robust", PTHREAD_MUTEX_ROBUST, PTHREAD_PRIO_NONE, PTHREAD_PROCESS_PRIVATE},
    {"PI", PTHREAD_MUTEX_STALLED, PTHREAD_PRIO_INHERIT, PTHREAD_PROCESS_PRIVATE},
    {"robust+PI", PTHREAD_MUTEX_ROBUST, PTHREAD_PRIO_INHERIT, PTHREAD_PROCESS_PRIVATE},
    {"shared", PTHREAD_MUTEX_STALLED, PTHREAD_PRIO_NONE, PTHREAD_PROCESS_SHARED},
    {"PROTECT", PTHREAD_MUTEX_STALLED, PTHREAD_PRIO_PROTECT, PTHREAD_PROCESS_PRIVATE},
};

const char* name(int rc) { return rc == 0 ? "0" : strerrorname_np(rc); }

// 656 -> "512+128+16"
std::string bits(int kind) {
    std::string s;
    for (int b = 1 << 9; b > 0; b >>= 1)
        if (kind & b) s += (s.empty() ? "" : "+") + std::to_string(b);
    return s;
}

void run(int type, const extra& e) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, type);
    pthread_mutexattr_setrobust(&attr, e.robust);
    pthread_mutexattr_setprotocol(&attr, e.protocol);
    pthread_mutexattr_setpshared(&attr, e.pshared);
    pthread_mutex_t m, idle;
    pthread_mutex_init(&m, &attr);
    pthread_mutex_init(&idle, &attr);

    std::string locks = name(pthread_mutex_lock(&m));
    if (locks != "0") locks += std::string(",") + name(pthread_mutex_lock(&m));
    int again = pthread_mutex_trylock(&m);
    timespec past{1, 0};  // 1970-01-01 00:00:01
    int timed = pthread_mutex_timedlock(&m, &past);
    int foreign = 0;
    std::thread([&] { foreign = pthread_mutex_unlock(&m); }).join();
    bool kept = m.__data.__owner == gettid();
    int own = pthread_mutex_unlock(&m);
    int free_unlock = pthread_mutex_unlock(&idle);

    std::printf("%-10s %-9s %-14s %-8s %-8s %-9s %-6s %-6s %-6s %s\n",
                type == PTHREAD_MUTEX_NORMAL ? "NORMAL" : "ERRORCHECK", e.name,
                bits(m.__data.__kind).c_str(), locks.c_str(), name(again), name(timed),
                name(foreign), kept ? "T" : "none", name(own), name(free_unlock));
}

int main() {
    std::printf("%-10s %-9s %-14s %-8s %-8s %-9s %-6s %-6s %-6s %s\n", "type", "extra", "__kind",
                "T:lock", "T:try", "T:timed", "U:unl", "owner", "T:unl", "idle:unl");
    for (int type : {PTHREAD_MUTEX_NORMAL, PTHREAD_MUTEX_ERRORCHECK})
        for (const extra& e : extras) std::thread(run, type, std::cref(e)).join();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread combo.cpp -o combo && ./combo
# -> type       extra     __kind         T:lock   T:try    T:timed   U:unl  owner  T:unl  idle:unl
# -> NORMAL     none      512            0        EBUSY    ETIMEDOUT 0      none   0      0
# -> NORMAL     robust    512+128+16     0        EBUSY    ETIMEDOUT EPERM  T      0      EPERM
# -> NORMAL     PI        512+32         0        EBUSY    ETIMEDOUT EPERM  T      0      EPERM
# -> NORMAL     robust+PI 512+128+32+16  0        EBUSY    ETIMEDOUT EPERM  T      0      EPERM
# -> NORMAL     shared    512+128        0        EBUSY    ETIMEDOUT 0      none   0      0
# -> NORMAL     PROTECT   512+64         EINVAL,0 EBUSY    ETIMEDOUT 0      none   0      0
# -> ERRORCHECK none      2              0        EBUSY    EDEADLK   EPERM  T      0      EPERM
# -> ERRORCHECK robust    128+16+2       0        EDEADLK  EDEADLK   EPERM  T      0      EPERM
# -> ERRORCHECK PI        32+2           0        EDEADLK  EDEADLK   EPERM  T      0      EPERM
# -> ERRORCHECK robust+PI 128+32+16+2    0        EDEADLK  EDEADLK   EPERM  T      0      EPERM
# -> ERRORCHECK shared    128+2          0        EBUSY    EDEADLK   EPERM  T      0      EPERM
# -> ERRORCHECK PROTECT   64+2           EINVAL,0 EDEADLK  EDEADLK   EPERM  T      0      EPERM
for i in $(seq 20); do ./combo | md5sum; done | sort | uniq -c
# ->      20 89eb8a52a348bb9dd0a80729a9175c74  -
strace -f -e trace=futex,sched_setscheduler ./combo 2>&1 | grep -E 'EDEADLK \(|sched_set' | sed 's/^\[pid *[0-9]*\] //'
# -> futex(0x7af2291ffda0, FUTEX_LOCK_PI_PRIVATE, {tv_sec=1, tv_nsec=0}) = -1 EDEADLK (Resource deadlock avoided)
# -> futex(0x7af2291ffda0, FUTEX_LOCK_PI, {tv_sec=1, tv_nsec=0}) = -1 EDEADLK (Resource deadlock avoided)
# -> sched_setscheduler(1326802, SCHED_OTHER, [1]) = -1 EINVAL (Invalid argument)
# -> sched_setscheduler(1326814, SCHED_OTHER, [1]) = -1 EINVAL (Invalid argument)
```

</details>

Cột `__kind` là tổng của các bit dưới đây ([`pthreadP.h`, dòng 68-99](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h#L68-L99), [dòng 116](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h#L116)):

<div align="center">

| Bit | Nghĩa |
|---:|:---|
| 2 | Loại kiểm lỗi. Hai bit thấp là loại của mutex |
| 16 | Robust |
| 32 | PI |
| 64 | PP |
| 128 | Dùng chung |
| 512 | Tắt lock elision (mục 3.1) |

</div>

Hàng `robust` cũng có bit 128 dù không đặt dùng chung. Khi chủ kết thúc, kernel đánh thức waiter của mutex robust bằng `FUTEX_WAKE` không có cờ private. Vì vậy glibc bật bit này, để lời gọi chờ của nó cũng không dùng cờ đó ([`pthread_mutex_init.c`, dòng 132-136](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_init.c#L132-L136)).

So các hàng của hai loại mutex:

- **`trylock` của chủ đổi từ `EBUSY` sang `EDEADLK` khi có robust, PI hay PP.** Các nhánh của robust, PI và PP so chủ trước khi thử lấy mutex ([`pthread_mutex_trylock.c`, dòng 132-143](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c#L132-L143), [240-249](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c#L240-L249), [380-384](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c#L380-L384)). POSIX ghi `EBUSY` cho ca này ([POSIX, `pthread_mutex_lock`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutex_lock.html)), còn `EDEADLK` là hành vi riêng của glibc. Code gọi `trylock` trên mutex kiểm lỗi vì vậy phải chấp nhận cả hai mã.
- **Các mã khác của `ERRORCHECK` giữ nguyên ở cả sáu tổ hợp.** Chủ gọi `timedlock` thì nhận `EDEADLK`. Unlock mutex của T hay unlock mutex tự do thì nhận `EPERM`.
- **Mutex dùng chung cho cùng mã với mutex riêng.** glibc bỏ bit dùng chung ra khỏi `__kind` trước khi chọn nhánh ([`pthread_mutex_lock.c`, dòng 80-86](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L80-L86)).
- **Mutex thường có robust hay PI thì cũng báo `EPERM`.** Với robust, đó là điều POSIX bắt buộc. Với PI, đó là hành vi của glibc, vì futex word của mutex PI chứa TID của chủ (mục 6.4 của [priority.md](../priority/priority.md)). Còn lock lại thì mutex thường không báo ở tổ hợp nào.
- **Với mutex thường có PI, kernel có trả `EDEADLK`, nhưng chương trình không nhận được mã đó.** Hai dòng `EDEADLK` của `strace` là lời gọi `timedlock` ở hai hàng `NORMAL` có PI. glibc nhận mã đó rồi chờ tới hạn chót, và trả `ETIMEDOUT` ([`pthread_mutex_timedlock.c`, dòng 368-384](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c#L368-L384), mục 7.1). Dòng thứ hai không có `_PRIVATE` vì hàng đó có bit 128. Mutex kiểm lỗi không có dòng nào ở đây, vì glibc từ chối nó trước khi gọi kernel.

Hàng `PROTECT` có `EINVAL,0` ở cột `T:lock`. Một thread thường không lên được mức ưu tiên mà mutex PP đòi, nên lần lock đầu bị từ chối. Hai dòng `sched_setscheduler` của `strace` là hai hàng này. Chương trình lock lần thứ hai chỉ để đo tiếp các cột sau. Mục 7.2 của [priority.md](../priority/priority.md) giải thích hai mã này. Cả bảng giống nhau ở 20 lần chạy.

Các nhánh trên cũng đọc chủ từ những chỗ khác nhau. Bảng dưới đây ghi dòng của từng phép so trong `pthread_mutex_lock.c`, `pthread_mutex_trylock.c` và `pthread_mutex_unlock.c`:

<div align="center">

| Mutex kiểm lỗi | Chủ được đọc từ | Lock | Trylock | Unlock |
|:---|:---|:---|:---|:---|
| Không thêm gì, hay dùng chung | `__owner` | [157-165](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L157-L165) | Không so | [95-103](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L95-L103) |
| PP | `__owner` | [524](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L524) | [381](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c#L381) | [317-321](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L317-L321) |
| Robust | 30 bit thấp của futex word | [269](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L269) | [133](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c#L133) | [142-145](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L142-L145) |
| PI, kể cả khi có robust | 30 bit thấp của futex word | [388](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L388) | [241](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c#L241) | [232-235](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L232-L235) |

</div>

Futex word của mutex robust và PI chứa TID của chủ. Phần đó là 30 bit thấp, `FUTEX_TID_MASK`, tức `0x3fffffff` ([`pthreadP.h`, dòng 177](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h#L177)). Thread lấy mutex bằng một phép compare-and-swap từ 0 sang TID của mình ([`pthread_mutex_lock.c`, dòng 213-215](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L213-L215), [419-420](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L419-L420)). Vì vậy lấy mutex và ghi chủ là cùng một bước. `__owner` cũng được ghi, nhưng ở sau đó ([dòng 606](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L606)). Mục 7.4 cho thấy khác biệt này khi signal tới giữa hai lần ghi.

## 5. Thuật toán

Có sẵn một mutex thường, chỉ cần thêm một biến ghi chủ là dựng được mutex kiểm lỗi. Mục này dựng nó bằng C++, rồi xét thứ tự hai lệnh cuối của `unlock()`.

### 5.1. Phép so chủ

Class `owner_lock` dưới đây giữ trạng thái trong bốn biến. Hai biến cuối không có trong glibc, chúng chỉ để thông báo lỗi có ích hơn:

<div align="center">

| Biến | Kiểu | Giữ gì | Ai được ghi |
|:---|:---|:---|:---|
| `base` | `std::mutex` | Loại trừ lẫn nhau giữa các thread | Mọi thread, qua lock và unlock |
| `owner` | `std::atomic<std::thread::id>` | Id của chủ, hay id rỗng khi mutex tự do | Chỉ thread đang giữ `base` |
| `lock_file`, `lock_line` | `const char*`, `int` | Vị trí của lần lock thành công gần nhất | Chỉ thread đang giữ `base` |

</div>

`lock()` làm ba bước:

1. So `owner` với id của mình. Bằng nhau thì trả `EDEADLK`.
2. Khác nhau thì gọi `base.lock()`. Đây là chỗ duy nhất phải chờ.
3. Ghi id của mình vào `owner`, và ghi vị trí của người gọi.

`unlock()` cũng làm ba bước:

1. So `owner` với id của mình. Khác nhau thì trả `EPERM`.
2. Xóa `owner`.
3. Gọi `base.unlock()`.

Vị trí của người gọi đến từ hai tham số mặc định, `__builtin_FILE()` và `__builtin_LINE()`. Compiler thay chúng bằng tên file và số dòng của chỗ gọi hàm. Chương trình dưới đây gọi sai `owner_lock` theo từng kiểu, rồi in mã trả về:

<details>
<summary>Code (owner_lock.hpp)</summary>

```cpp
// The error check of glibc rebuilt on std::mutex: lock() by the owner returns
// EDEADLK, unlock() by any other thread returns EPERM. It also keeps the place
// of the last successful lock and prints it when the owner locks again.
#pragma once

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <mutex>
#include <thread>

class owner_lock {
public:
    int lock(const char* file = __builtin_FILE(), int line = __builtin_LINE()) {
        std::thread::id self = std::this_thread::get_id();
        if (owner.load(std::memory_order_relaxed) == self) {
            printf("second lock at %s:%d, first lock at %s:%d\n", file, line, lock_file, lock_line);
            return EDEADLK;
        }
        base.lock();
        owner.store(self, std::memory_order_relaxed);
        lock_file = file;
        lock_line = line;
        return 0;
    }

    int unlock() {
        if (owner.load(std::memory_order_relaxed) != std::this_thread::get_id()) {
            return EPERM;
        }
#ifdef CLEAR_LAST  // wrong order, on purpose
        base.unlock();
        owner.store(std::thread::id(), std::memory_order_relaxed);
#else
        owner.store(std::thread::id(), std::memory_order_relaxed);
        base.unlock();
#endif
        return 0;
    }

private:
    std::mutex base;
    std::atomic<std::thread::id> owner{};
    const char* lock_file = "";  // both written while holding base,
    int lock_line = 0;           // read only by the owner
};
```

</details>

<details>
<summary>Code (misuse_place.cpp)</summary>

```cpp
// Misuse of owner_lock: what each call returns and which places it prints.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread misuse_place.cpp -o misuse_place && ./misuse_place
#include "owner_lock.hpp"

#include <cstring>
#include <vector>

owner_lock m;
std::vector<int> jobs;

void show(const char* what, int code) {
    printf("%s: %s\n", what, strerrorname_np(code));
}

int print_jobs() {
    int code = m.lock();
    if (code != 0) {
        return code;
    }
    printf("%zu jobs\n", jobs.size());
    return m.unlock();
}

void add_job(int id) {
    m.lock();
    jobs.push_back(id);
    show("T: print_jobs() inside add_job()", print_jobs());
    show("T: unlock() at the end of add_job()", m.unlock());
}

int main() {
    show("T: print_jobs()", print_jobs());
    add_job(7);

    m.lock();
    std::thread([] { show("U: unlock() while T holds the lock", m.unlock()); }).join();
    show("T: unlock()", m.unlock());
    show("T: unlock() again", m.unlock());

    std::lock_guard<owner_lock> guard(m);
    show("T: print_jobs() under a lock_guard", print_jobs());
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread misuse_place.cpp -o misuse_place && ./misuse_place
# -> 0 jobs
# -> T: print_jobs(): 0
# -> second lock at misuse_place.cpp:17, first lock at misuse_place.cpp:26
# -> T: print_jobs() inside add_job(): EDEADLK
# -> T: unlock() at the end of add_job(): 0
# -> U: unlock() while T holds the lock: EPERM
# -> T: unlock(): 0
# -> T: unlock() again: EPERM
# -> second lock at misuse_place.cpp:17, first lock at /usr/include/c++/11/bits/std_mutex.h:229
# -> T: print_jobs() under a lock_guard: EDEADLK
grep -nE 'm\.lock|guard\(m' misuse_place.cpp
# -> 17:    int code = m.lock();
# -> 26:    m.lock();
# -> 36:    m.lock();
# -> 41:    std::lock_guard<owner_lock> guard(m);
sed -n '228,229p' /usr/include/c++/11/bits/std_mutex.h
# ->       explicit lock_guard(mutex_type& __m) : _M_device(__m)
# ->       { _M_device.lock(); }
for i in {1..20}; do ./misuse_place | md5sum; done | sort | uniq -c
# ->      20 71fed6071992f687ee8d7ea65a985f6c  -
sed -n '/^class/,/^};/p' owner_lock.hpp | wc -l
# -> 35
```

</details>

- **Lời gọi sai bị từ chối, và không đổi gì.** `print_jobs()` gọi từ `add_job()` nhận `EDEADLK`. Sau đó `add_job()` vẫn là chủ và unlock được. Lần unlock của U nhận `EPERM`, và T vẫn unlock được sau đó.
- **Thông báo chỉ ra cả hai chỗ lock.** Dòng 17 là lần lock trong `print_jobs()`, dòng 26 là lần lock trong `add_job()`.
- **Lock qua `std::lock_guard` thì mất vị trí thật.** Chỗ gọi `lock()` lúc đó nằm trong constructor của `lock_guard`. Thông báo vì vậy trỏ tới dòng 229 của `std_mutex.h`, không trỏ tới dòng 41 của chương trình.

Lock lồng thì không cần lưu vị trí. Hàm ngoài chưa trả về, nên một stack trace đã có cả hai chỗ lock (mục 9.1). Vị trí đã lưu chỉ có ích khi hàm lock trước đã trả về mà quên unlock.

`lock()` và `unlock()` đọc `owner` khi chưa chắc mình đang giữ `base`. Thread khác có thể đang ghi nó, nên `owner` phải là atomic. Memory order `relaxed` là đủ, vì phép so luôn ra đúng câu trả lời:

- **Thread đang giữ mutex đọc ra id của mình.** Không thread nào khác được ghi `owner` lúc đó.
- **Thread không giữ mutex không đọc ra id của mình.** Chỉ chính nó mới ghi id đó vào `owner`, và lần ghi cuối của nó là lần xóa. Trên cùng một biến atomic, một thread không đọc lại giá trị cũ hơn lần ghi của chính nó, kể cả với `relaxed`.

Mục 5.2 của [recursive_mutex.md](../recursive_mutex/recursive_mutex.md) chứng minh hai câu này từ chuẩn C++. `lock_file` và `lock_line` thì không cần atomic: chúng chỉ được ghi khi đang giữ `base`, và chỉ chủ mới đọc chúng. Cũng vì vậy, `unlock()` không được in vị trí khi báo `EPERM`. Thread nhận `EPERM` không giữ `base`, nên đọc hai biến đó là data race.

glibc làm đúng hai phép so này, với TID thay cho `std::thread::id`. Mục 6 đọc bản cài đó.

### 5.2. Thứ tự xóa chủ

`unlock()` phải xóa `owner` khi còn giữ `base`. Đổi chỗ hai lệnh cuối thì lệnh xóa của thread A có thể tới muộn, khi thread B đã là chủ mới:

<div align="center">

| Bước | Thread | Việc làm | Ai giữ `base` | `owner` |
|---:|:---|:---|:---|:---|
| 1 | A | `base.unlock()` | Không ai | A |
| 2 | B | `base.lock()`, ghi `owner` | B | B |
| 3 | A | Xóa `owner`, đè lên id của B | B | Rỗng |
| 4 | B | `unlock()` thấy `owner` khác mình, trả `EPERM` | B | Rỗng |

</div>

Chương trình dưới đây tìm lịch chạy đó. Bốn thread ghim vào bốn P-core lock và unlock quanh một biến đếm thường, mỗi thread 1 000 000 cặp. Mọi lời gọi ở đây đều hợp lệ, nên mã lỗi nào cũng là báo sai, và chương trình dừng ở mã lỗi đầu tiên. Bản build có `-DCLEAR_LAST` là bản đổi chỗ hai lệnh:

<details>
<summary>Code (stress.cpp)</summary>

```cpp
// Four threads, pinned to four P-cores, lock and unlock around a plain counter.
// The run stops at the first error code. Every call here is legal, so any
// error code is a false one. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread ./stress.cpp -o stress
//   ./stress <pairs per thread>
#include "owner_lock.hpp"

#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <sched.h>
#include <unistd.h>

owner_lock m;
long counter = 0;
std::atomic<int> ready{0};

// The thread that gets a false EPERM still holds base, so it may read counter.
void check(const char* call, int code) {
    if (code != 0) {
        printf("%s %s pair=%ld\n", call, strerrorname_np(code), counter);
        fflush(stdout);
        _exit(1);
    }
}

void worker(int cpu, long pairs) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    check("pin", pthread_setaffinity_np(pthread_self(), sizeof set, &set));
    ++ready;
    while (ready != 4) {
    }
    for (long i = 0; i < pairs; ++i) {
        check("lock", m.lock());
        ++counter;
        check("unlock", m.unlock());
    }
}

int main(int, char** argv) {
    long pairs = atol(argv[1]);
    std::thread a(worker, 6, pairs), b(worker, 10, pairs), c(worker, 0, pairs), d(worker, 3, pairs);
    a.join();
    b.join();
    c.join();
    d.join();
    printf("%s counter=%ld expected=%ld\n", counter == 4 * pairs ? "ok" : "lost", counter, 4 * pairs);
}
```

</details>

<details>
<summary>Code (first_error.sh)</summary>

```bash
#!/bin/bash
# Runs ./clear_last 20 times. Prints the pair in which each run stopped, then
# the median and the range. Usage: ./first_error.sh <pairs per thread>
for i in {1..20}; do timeout 60 ./clear_last "$1" || true; done > runs.txt
cut -d= -f1 runs.txt | sort | uniq -c
sed 's/.*pair=//' runs.txt | paste -sd' '
sed 's/.*pair=//' runs.txt | sort -n | awk '{ v[NR] = $1 } END {
    printf "runs=%d median=%.0f min=%d max=%d\n", NR, (v[NR / 2] + v[NR / 2 + 1]) / 2, v[1], v[NR] }'
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread ./stress.cpp -o stress
for i in {1..20}; do ./stress 1000000; done | sort | uniq -c
# ->      20 ok counter=4000000 expected=4000000
g++ -std=c++17 -O2 -Wall -Wextra -pthread -DCLEAR_LAST ./stress.cpp -o clear_last
./first_error.sh 1000000
# ->      20 unlock EPERM pair
# -> 6549 5634 2029 625 889 2314 2542 5652 1731 813 936 4093 271 1738 233 11874 4123 2782 3934 1797
# -> runs=20 median=2172 min=233 max=11874
```

</details>

- **Bản đúng thứ tự không báo sai lần nào.** Biến đếm là 4 000 000, bằng 4 thread nhân 1 000 000 cặp, ở cả 20 lần chạy.
- **Bản sai thứ tự báo `EPERM` sai ở cả 20 lần chạy.** Lỗi đầu tiên xuất hiện sau 233-11 874 cặp, trung vị là 2 172, tính chung cả bốn thread. Các số này phụ thuộc CPU và độ dài critical section, không phải xác suất cố định.

Trong lịch chạy trên, B nhận `EPERM` mà `base` vẫn bị giữ. Chương trình bỏ qua mã đó thì không ai unlock `base` nữa, và mọi lần lock sau sẽ chờ mãi (suy ra từ code, lab dừng trước chỗ đó).

ThreadSanitizer (TSan) không thấy lỗi này. Output dưới đây build cùng chương trình với TSan, và thêm một bản đối chứng tên `early`, ghi hai biến vị trí trước `base.lock()`. `setarch -R` tắt ASLR cho TSan, vì lý do ở mục 5 của [mutex.md](../../mutex.md):

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O1 -g -fsanitize=thread -Wall -Wextra -pthread ./stress.cpp -o tsan_stress
for i in {1..20}; do setarch -R ./tsan_stress 1000000 2>&1; done | sort | uniq -c
# ->      20 ok counter=4000000 expected=4000000
g++ -std=c++17 -O1 -g -fsanitize=thread -Wall -Wextra -pthread -DCLEAR_LAST ./stress.cpp -o tsan_clear_last
for i in {1..20}; do setarch -R ./tsan_clear_last 1000000 2>&1; done | cut -d= -f1 | sort | uniq -c
# ->      20 unlock EPERM pair
mkdir early && cp stress.cpp early/
sed '/lock_file = file;/d; /lock_line = line;/d; s/^\( *\)base.lock();/\1lock_file = file;\n\1lock_line = line;\n&/' owner_lock.hpp > early/owner_lock.hpp
diff -U1 --label owner_lock.hpp --label early/owner_lock.hpp owner_lock.hpp early/owner_lock.hpp
# -> --- owner_lock.hpp
# -> +++ early/owner_lock.hpp
# -> @@ -19,6 +19,6 @@
# ->          }
# -> -        base.lock();
# -> -        owner.store(self, std::memory_order_relaxed);
# ->          lock_file = file;
# ->          lock_line = line;
# -> +        base.lock();
# -> +        owner.store(self, std::memory_order_relaxed);
# ->          return 0;
g++ -std=c++17 -O1 -g -fsanitize=thread -Wall -Wextra -pthread ./early/stress.cpp -o tsan_early
for i in {1..20}; do setarch -R ./tsan_early 100000 > early.$i 2>&1; done
cat early.* | grep -E '^(SUMMARY|ok|lost|lock|unlock)' | sort | uniq -c
# ->      20 ok counter=400000 expected=400000
# ->      20 SUMMARY: ThreadSanitizer: data race early/owner_lock.hpp:20 in owner_lock::lock(char const*, int)
# ->      20 SUMMARY: ThreadSanitizer: data race early/owner_lock.hpp:21 in owner_lock::lock(char const*, int)
sed -n '20,21p' early/owner_lock.hpp
# ->         lock_file = file;
# ->         lock_line = line;
grep -lE 'ThreadSanitizer: reported' early.* | wc -l
# -> 20
```

</details>

- **Bản sai thứ tự vẫn báo `EPERM` ở cả 20 lần, mà TSan im lặng.** `owner` là atomic, nên không có data race nào. Lỗi nằm ở thứ tự hai lệnh, không ở cách truy cập.
- **Bản đối chứng thì TSan báo ở cả 20 lần, đúng hai dòng ghi vị trí.** Vậy TSan có theo dõi lock này, và sự im lặng ở trên có nghĩa.

glibc xóa `__owner` rồi mới unlock futex word ([`pthread_mutex_unlock.c`, dòng 61-68](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L61-L68)). Mục 5.3 của [recursive_mutex.md](../recursive_mutex/recursive_mutex.md) dựng lại bằng gdb một hậu quả khác của cùng lỗi: thread chờ chính nó mãi.

## 6. Cài đặt trong glibc

### 6.1. Các nhánh của lock và unlock

Mục 6.1 và 6.2 nói về mutex không có robust, PI hay PP. Ba loại đó đi nhánh khác (mục 4.3).

glibc vốn đã ghi TID của chủ vào trường `__owner` của mutex thường, và xóa nó khi unlock ([`pthread_mutex_lock.c`, dòng 167-172](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L167-L172), [`pthread_mutex_unlock.c`, dòng 57-73](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L57-L73)). Mutex kiểm lỗi dùng lại đúng trường đó. Nhánh riêng của nó chỉ so chủ, rồi nhảy sang đoạn code của mutex thường:

<p align="center">
  <img src="images/check_paths.svg" alt="Lock: __owner bằng TID của mình thì trả EDEADLK, không thì sang đoạn lock của mutex thường. Unlock: __owner khác TID hoặc futex word là 0 thì trả EPERM, không thì sang đoạn unlock của mutex thường">
</p>

Bảng dưới đây ghi phép kiểm của từng hàm. `trylock` là hàm duy nhất không so chủ:

<div align="center">

| Hàm | Kiểm gì | Qua được thì | Dòng |
|:---|:---|:---|:---|
| `pthread_mutex_lock` | `__owner` là TID của mình thì trả `EDEADLK` | Lấy futex word như mutex thường | [157-165](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L157-L165) |
| `pthread_mutex_timedlock`, `pthread_mutex_clocklock` | Như trên | Chờ có hạn như mutex thường | [75-90](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c#L75-L90) |
| `pthread_mutex_trylock` | Không kiểm chủ | Thử lấy futex word một lần, như mutex thường | [69-81](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c#L69-L81) |
| `pthread_mutex_unlock` | `__owner` khác TID của mình, hoặc futex word là 0, thì trả `EPERM` | Xóa `__owner`, rồi unlock futex word như mutex thường | [95-103](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L95-L103) |

</div>

- **Mutex kiểm lỗi không có trạng thái riêng.** Nó khác mutex thường ở `__kind` và ở các phép so trên. Futex word, cách chờ và cách đánh thức thì giống nhau. Mục 6.1 của [recursive_mutex.md](../recursive_mutex/recursive_mutex.md) có bảng đủ các trường.
- **Ghi chủ cho cả mutex thường là lựa chọn của glibc.** POSIX không đòi mutex thường nhớ chủ, vì cho rằng ghi TID ở mỗi lần lock có thể tốn quá mức ([POSIX, `pthread_mutex_lock`, RATIONALE](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutex_lock.html)).
- **Phép kiểm futex word ở unlock là một lớp dự phòng.** glibc ghi `__owner` sau khi lấy futex word, và xóa nó trước khi đặt futex word về 0. Suy ra khi `__owner` là TID của mình thì futex word đã khác 0, trừ khi có ai ghi đè lên mutex.

Chương trình dưới đây giả lập một lần ghi đè như vậy. Nó lock mutex, tự ghi 0 vào futex word, rồi unlock:

<details>
<summary>Code</summary>

```cpp
// The owner unlocks an ERRORCHECK mutex whose futex word was set to 0 by a
// stray write. The owner check passes, so only the futex word can refuse.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread overwritten.cpp -o overwritten
#include <pthread.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>

pthread_mutex_t mtx = PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP;

void show(const char* when) {
    printf("%-18s __lock %d, __owner is %s\n", when, mtx.__data.__lock,
           mtx.__data.__owner == gettid() ? "this thread" : "0");
}

int main() {
    pthread_mutex_lock(&mtx);
    show("locked:");
    mtx.__data.__lock = 0;  // stands for a write through a wild pointer
    show("overwritten:");
    int code = pthread_mutex_unlock(&mtx);
    printf("unlock: %s\n", code ? strerrorname_np(code) : "0");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread overwritten.cpp -o overwritten && ./overwritten
# -> locked:            __lock 1, __owner is this thread
# -> overwritten:       __lock 0, __owner is this thread
# -> unlock: EPERM
for i in $(seq 20); do ./overwritten | md5sum; done | sort | uniq -c
# ->      20 4b0d50ba5d343c1d857e460d1c030a61  -
```

</details>

`__owner` vẫn là TID của thread, nên phép so chủ cho qua. Phép kiểm futex word thấy 0 và trả `EPERM`. Kết quả giống nhau ở 20 lần chạy.

### 6.2. Lệnh máy của phép kiểm

Phép kiểm chỉ là vài phép đọc và so. Chương trình dưới đây kiểm điều đó ở mức lệnh máy. Nó dùng `ptrace` chạy từng lệnh của mỗi thao tác trong libc, rồi đếm số lệnh. Cột `locked` đếm riêng lệnh atomic, tức lệnh có tiền tố `lock` hoặc `xchg` với bộ nhớ. Process có thêm một thread chỉ ngủ, để glibc không đi lối tắt của process một thread (mục 3.3 của [mutex.md](../../mutex.md)). Script đi kèm in từng lệnh cùng dòng source:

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
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#define MARK() __asm__ volatile("int3" ::: "memory")
#define TRACED(op) MARK(); op; MARK()

const char* const names[] = {
    "normal lock, free",
    "normal unlock, by owner",
    "errorcheck lock, free",
    "errorcheck lock, by owner",
    "errorcheck trylock, by owner",
    "errorcheck timedlock, by owner",
    "errorcheck unlock, by owner",
    "errorcheck unlock, free",
    "errorcheck trylock, free",
};

pthread_mutex_t n = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t e = PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP;
const timespec past{};  // 1970: a deadline that has already passed

void* sleeper(void*) {
    for (;;) pause();
}

void child() {
    ptrace(PTRACE_TRACEME, 0, nullptr, nullptr);
    pthread_t t;
    pthread_create(&t, nullptr, sleeper, nullptr);  // no single-thread shortcut
    pthread_mutex_lock(&e);  // first calls: lazy binding is done here
    pthread_mutex_trylock(&e);
    pthread_mutex_timedlock(&e, &past);
    pthread_mutex_unlock(&e);

    TRACED(pthread_mutex_lock(&n));
    TRACED(pthread_mutex_unlock(&n));
    TRACED(pthread_mutex_lock(&e));
    TRACED(pthread_mutex_lock(&e));
    TRACED(pthread_mutex_trylock(&e));
    TRACED(pthread_mutex_timedlock(&e, &past));
    TRACED(pthread_mutex_unlock(&e));
    TRACED(pthread_mutex_unlock(&e));
    TRACED(pthread_mutex_trylock(&e));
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
        std::printf("%-32s %-8s %12s %7s  %s\n", "operation", "returns", "instructions",
                    "locked", "offsets of the locked ones");
    int id = 0, st;
    for (const char* name : names) {
        waitpid(pid, &st, 0);  // stopped just after the first int3
        std::vector<unsigned long> path;
        user_regs_struct regs;
        for (;;) {
            ptrace(PTRACE_GETREGS, pid, nullptr, &regs);
            auto* ip = reinterpret_cast<unsigned char*>(regs.rip);
            if (*ip == 0xcc) break;  // the second int3 is next, rax holds the result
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
            std::printf("%d %-30s %-8s %12zu %7d%s\n", id, name,
                        regs.rax ? strerrorname_np(static_cast<int>(regs.rax)) : "0",
                        path.size(), locked, where.c_str());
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
# -> operation                        returns  instructions  locked  offsets of the locked ones
# -> 1 normal lock, free              0                  35       1  97e60
# -> 2 normal unlock, by owner        0                  24       1  999c4
# -> 3 errorcheck lock, free          0                  49       1  97e60
# -> 4 errorcheck lock, by owner      EDEADLK            33       0
# -> 5 errorcheck trylock, by owner   EBUSY              34       1  98de1
# -> 6 errorcheck timedlock, by owner EDEADLK            46       0
# -> 7 errorcheck unlock, by owner    0                  42       1  999c4
# -> 8 errorcheck unlock, free        EPERM              28       0
# -> 9 errorcheck trylock, free       0                  36       1  98de1
for i in $(seq 20); do ./steps | md5sum; done | sort | uniq -c
# ->      20 6e620a82290b04c703d0e9670b48e640  -
for i in $(seq 20); do for op in $(seq 9); do ./steps $op; done | md5sum; done | sort | uniq -c
# ->      20 18135e060b800c97d121700463fa80d9  -
for op in $(seq 9); do ./show.sh $op | grep -E '  (lock|xchg) ' | sed "s/^/$op: /"; done
# -> 1: 97e60  lock cmpxchg %edx,(%rdi)     pthread_mutex_lock.c:48
# -> 2: 999c4  xchg %edx,(%rdi)             pthread_mutex_unlock.c:43
# -> 3: 97e60  lock cmpxchg %edx,(%rdi)     pthread_mutex_lock.c:48
# -> 5: 98de1  lock cmpxchg %edx,0x0(%rbp)  pthread_mutex_trylock.c:74
# -> 7: 999c4  xchg %edx,(%rdi)             pthread_mutex_unlock.c:43
# -> 9: 98de1  lock cmpxchg %edx,0x0(%rbp)  pthread_mutex_trylock.c:74
dpkg-query -W -f='${Package} ${Version}\n' libc6 libc6-dbg
# -> libc6 2.35-0ubuntu3.20
# -> libc6-dbg 2.35-0ubuntu3.20
gdb -q -batch -ex 'p/x (long)&((struct pthread *)0)->tid' \
    -ex 'p/x (long)&((struct pthread *)0)->header.multiple_threads' \
    -ex 'info symbol 0x21ca94' /lib/x86_64-linux-gnu/libc.so.6
# -> $1 = 0x2d0
# -> $2 = 0x18
# -> __pthread_force_elision in section .bss of /usr/lib/x86_64-linux-gnu/libc.so.6
```

</details>

Ghép mỗi lần lock mutex tự do với lần unlock của chủ:

<div align="center">

| Cặp lock và unlock | Số lệnh | Lệnh atomic |
|:---|---:|---:|
| Mutex thường | 35 + 24 = 59 | 2 |
| Mutex kiểm lỗi | 49 + 42 = 91 | 2 |

</div>

Mutex kiểm lỗi chạy thêm 32 lệnh mỗi cặp, và không thêm lệnh atomic nào. Output dưới đây so danh sách lệnh của hai loại, lock trước, unlock sau. Phần cuối đếm các lệnh khác nhau theo dòng source:

<details>
<summary>Output</summary>

```bash
diff <(./show.sh 1) <(./show.sh 3)
# -> 12,14c12,28
# -> < 97e36  mov 0x184c57(%rip),%r9d # 21ca94 pthread_mutex_lock.c:90
# -> < 97e3d  test %r9d,%r9d               pthread_mutex_lock.c:90
# -> < 97e40  jne 97ea0                    pthread_mutex_lock.c:90
# -> ---
# -> > 97ed8  cmp $0x100,%edx              pthread_mutex_lock.c:97
# -> > 97ede  je 97eb6                     pthread_mutex_lock.c:97
# -> > 97ee0  mov 0x10(%rdi),%edx          pthread_mutex_lock.c:108
# -> > 97ee3  and $0x7f,%edx               pthread_mutex_lock.c:108
# -> > 97ee6  cmp $0x1,%edx                pthread_mutex_lock.c:108
# -> > 97ee9  jne 97f84                    pthread_mutex_lock.c:108
# -> > 97f84  mov 0x10(%rdi),%edx          pthread_mutex_lock.c:133
# -> > 97f87  and $0x7f,%edx               pthread_mutex_lock.c:133
# -> > 97f8a  cmp $0x3,%edx                pthread_mutex_lock.c:133
# -> > 97f8d  jne 98041                    pthread_mutex_lock.c:133
# -> > 98041  mov %fs:0x2d0,%edx           pthread_mutex_lock.c:159
# -> > 98049  mov 0x10(%rdi),%eax          pthread_mutex_lock.c:160
# -> > 9804c  and $0x7f,%eax               pthread_mutex_lock.c:160
# -> > 9804f  cmp $0x2,%eax                pthread_mutex_lock.c:160
# -> > 98052  jne 980ad                    pthread_mutex_lock.c:160
# -> > 98054  cmp %edx,0x8(%rdi)           pthread_mutex_lock.c:162
# -> > 98057  jne 97e42                    pthread_mutex_lock.c:162
diff <(./show.sh 2) <(./show.sh 7)
# -> 9a10,27
# -> > 99a00  cmp $0x100,%edx              pthread_mutex_unlock.c:74
# -> > 99a06  jne 99a37                    pthread_mutex_unlock.c:74
# -> > 99a37  mov 0x10(%rdi),%ecx          pthread_mutex_unlock.c:80
# -> > 99a3a  and $0x7f,%ecx               pthread_mutex_unlock.c:80
# -> > 99a3d  cmp $0x1,%ecx                pthread_mutex_unlock.c:80
# -> > 99a40  jne 99a68                    pthread_mutex_unlock.c:80
# -> > 99a68  mov 0x10(%rdi),%ecx          pthread_mutex_unlock.c:92
# -> > 99a6b  and $0x7f,%ecx               pthread_mutex_unlock.c:92
# -> > 99a6e  cmp $0x3,%ecx                pthread_mutex_unlock.c:92
# -> > 99a71  je 999ac                     pthread_mutex_unlock.c:92
# -> > 99a77  cmp $0x2,%edx                pthread_mutex_unlock.c:98
# -> > 99a7a  jne 99a93                    pthread_mutex_unlock.c:98
# -> > 99a7c  mov %fs:0x2d0,%edx           pthread_mutex_unlock.c:99
# -> > 99a84  cmp %edx,0x8(%rdi)           pthread_mutex_unlock.c:99
# -> > 99a87  jne 99a4f                    pthread_mutex_unlock.c:99
# -> > 99a89  cmpl $0x0,(%rdi)             pthread_mutex_unlock.c:100
# -> > 99a8c  je 99a4f                     pthread_mutex_unlock.c:100
# -> > 99a8e  jmp 999ac                    pthread_mutex_unlock.c:100
for pair in '1 3' '2 7'; do
    set -- $pair
    echo "operation $1 -> operation $2"
    diff <(./show.sh $1) <(./show.sh $2) | awk '/^[<>]/ {print $1, $NF}' | uniq -c
done
# -> operation 1 -> operation 3
# ->       3 < pthread_mutex_lock.c:90
# ->       2 > pthread_mutex_lock.c:97
# ->       4 > pthread_mutex_lock.c:108
# ->       4 > pthread_mutex_lock.c:133
# ->       1 > pthread_mutex_lock.c:159
# ->       4 > pthread_mutex_lock.c:160
# ->       2 > pthread_mutex_lock.c:162
# -> operation 2 -> operation 7
# ->       2 > pthread_mutex_unlock.c:74
# ->       4 > pthread_mutex_unlock.c:80
# ->       4 > pthread_mutex_unlock.c:92
# ->       2 > pthread_mutex_unlock.c:98
# ->       3 > pthread_mutex_unlock.c:99
# ->       3 > pthread_mutex_unlock.c:100
```

</details>

Bảng dưới đây gom các lệnh đó theo việc. Số âm là lệnh mà chỉ mutex thường có. `%rdi` là địa chỉ mutex, nên `(%rdi)` là futex word, `0x8(%rdi)` là `__owner`, `0x10(%rdi)` là `__kind`:

<div align="center">

| Việc | Lock, dòng | Lock, số lệnh | Unlock, dòng | Unlock, số lệnh |
|:---|:---|---:|:---|---:|
| Có phải mutex thường có elision không | [97](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L97) | 2 | [74](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L74) | 2 |
| Có phải mutex đệ quy không | [108-109](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L108-L109) | 4 | [80-81](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L80-L81) | 4 |
| Có phải mutex thích nghi (adaptive) không | [133-134](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L133-L134) | 4 | [92-93](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L92-L93) | 4 |
| Assertion: đúng là mutex kiểm lỗi | [160](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L160) | 4 | [98](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L98) | 2 |
| Đọc TID, so với `__owner` | [159](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L159), [162](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L162) | 1 + 2 = 3 | [99](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L99) | 3 |
| Đọc futex word, so với 0 | Không có | 0 | [100](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L100) | 2 |
| Nhảy về đoạn code chung | Không thêm | 0 | [102](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L102) | 1 |
| Có bị ép dùng elision không | [90](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L90) | -3 | Không có | 0 |
| Tổng | | 14 | | 18 |

</div>

- **Phần lớn lệnh thêm vào dùng để nhận ra loại mutex.** glibc hỏi lần lượt từng loại, và mutex kiểm lỗi là loại cuối. Bốn hàng đầu cộng lại là 14 lệnh ở lock và 12 lệnh ở unlock. Phép so chủ chỉ cần 3 lệnh ở mỗi hàm.
- **Phép so chủ không cần syscall.** TID nằm sẵn trong `struct pthread` của thread, và được đọc qua thanh ghi `%fs`.
- **Lệnh nhảy ở `99a8e` là `goto normal` ở dòng 102.** Output ghi nó vào dòng 100, vì bảng dòng (line table) của libc không có mục riêng cho địa chỉ này. `objdump --dwarf=decodedline` in ra bảng đó.

Output dưới đây chỉ giữ các lệnh đọc hay ghi mutex, theo thứ tự chạy. Thao tác 1 và 2 là lock và unlock của mutex thường. Thao tác 3 và 7 là lock và unlock của mutex kiểm lỗi:

<details>
<summary>Output</summary>

```bash
for op in 1 3 2 7; do echo "operation $op"; ./show.sh $op | grep '(%rdi)'; done
# -> operation 1
# -> 97e14  mov 0x10(%rdi),%eax          pthread_mutex_lock.c:80
# -> 97e42  mov 0x10(%rdi),%esi          pthread_mutex_lock.c:44
# -> 97e60  lock cmpxchg %edx,(%rdi)     pthread_mutex_lock.c:48
# -> 97e6a  mov 0x8(%rdi),%ecx           pthread_mutex_lock.c:94
# -> 97e7d  mov %eax,0x8(%rdi)           pthread_mutex_lock.c:170
# -> 97e80  addl $0x1,0xc(%rdi)          pthread_mutex_lock.c:172
# -> operation 3
# -> 97e14  mov 0x10(%rdi),%eax          pthread_mutex_lock.c:80
# -> 97ee0  mov 0x10(%rdi),%edx          pthread_mutex_lock.c:108
# -> 97f84  mov 0x10(%rdi),%edx          pthread_mutex_lock.c:133
# -> 98049  mov 0x10(%rdi),%eax          pthread_mutex_lock.c:160
# -> 98054  cmp %edx,0x8(%rdi)           pthread_mutex_lock.c:162
# -> 97e42  mov 0x10(%rdi),%esi          pthread_mutex_lock.c:44
# -> 97e60  lock cmpxchg %edx,(%rdi)     pthread_mutex_lock.c:48
# -> 97e6a  mov 0x8(%rdi),%ecx           pthread_mutex_lock.c:94
# -> 97e7d  mov %eax,0x8(%rdi)           pthread_mutex_lock.c:170
# -> 97e80  addl $0x1,0xc(%rdi)          pthread_mutex_lock.c:172
# -> operation 2
# -> 99994  mov 0x10(%rdi),%eax          pthread_mutex_unlock.c:51
# -> 999ac  subl $0x1,0xc(%rdi)          pthread_mutex_unlock.c:65
# -> 999b0  movl $0x0,0x8(%rdi)          pthread_mutex_unlock.c:62
# -> 999b7  mov 0x10(%rdi),%esi          pthread_mutex_unlock.c:39
# -> 999c4  xchg %edx,(%rdi)             pthread_mutex_unlock.c:43
# -> operation 7
# -> 99994  mov 0x10(%rdi),%eax          pthread_mutex_unlock.c:51
# -> 99a37  mov 0x10(%rdi),%ecx          pthread_mutex_unlock.c:80
# -> 99a68  mov 0x10(%rdi),%ecx          pthread_mutex_unlock.c:92
# -> 99a84  cmp %edx,0x8(%rdi)           pthread_mutex_unlock.c:99
# -> 99a89  cmpl $0x0,(%rdi)             pthread_mutex_unlock.c:100
# -> 999ac  subl $0x1,0xc(%rdi)          pthread_mutex_unlock.c:65
# -> 999b0  movl $0x0,0x8(%rdi)          pthread_mutex_unlock.c:62
# -> 999b7  mov 0x10(%rdi),%esi          pthread_mutex_unlock.c:39
# -> 999c4  xchg %edx,(%rdi)             pthread_mutex_unlock.c:43
```

</details>

Các lệnh thêm vào đều chỉ đọc mutex. Mọi lệnh ghi đều là lệnh mà mutex thường cũng có. Phép đọc `__owner` ở `98054` chạy trước lệnh atomic, lúc thread chưa giữ mutex, và nó là một phép đọc thường. Mục 6.2 của [recursive_mutex.md](../recursive_mutex/recursive_mutex.md) nói vì sao glibc dùng được phép đọc đó trên x86-64.

Output cuối in phần kết của bốn thao tác bị từ chối: chủ lock lại, unlock mutex tự do, `trylock` của chủ, và `timedlock` của chủ với hạn đã qua:

<details>
<summary>Output</summary>

```bash
./show.sh 4 | sed -n '/fs:0x2d0/,$p'
# -> 98041  mov %fs:0x2d0,%edx           pthread_mutex_lock.c:159
# -> 98049  mov 0x10(%rdi),%eax          pthread_mutex_lock.c:160
# -> 9804c  and $0x7f,%eax               pthread_mutex_lock.c:160
# -> 9804f  cmp $0x2,%eax                pthread_mutex_lock.c:160
# -> 98052  jne 980ad                    pthread_mutex_lock.c:160
# -> 98054  cmp %edx,0x8(%rdi)           pthread_mutex_lock.c:162
# -> 98057  jne 97e42                    pthread_mutex_lock.c:162
# -> 9805d  mov $0x23,%eax               pthread_mutex_lock.c:163
# -> 98062  jmp 97e87                    pthread_mutex_lock.c:163
# -> 97e87  add $0x10,%rsp               pthread_mutex_lock.c:178
# -> 97e8b  pop %rbx                     pthread_mutex_lock.c:178
# -> 97e8c  ret                          pthread_mutex_lock.c:178
./show.sh 8 | sed -n '/fs:0x2d0/,$p'
# -> 99a7c  mov %fs:0x2d0,%edx           pthread_mutex_unlock.c:99
# -> 99a84  cmp %edx,0x8(%rdi)           pthread_mutex_unlock.c:99
# -> 99a87  jne 99a4f                    pthread_mutex_unlock.c:99
# -> 99a4f  mov $0x1,%eax                pthread_mutex_unlock.c:85
# -> 99a54  jmp 999cc                    pthread_mutex_unlock.c:85
# -> 999cc  add $0x18,%rsp               pthread_mutex_unlock.c:369
# -> 999d0  ret                          pthread_mutex_unlock.c:369
./show.sh 5 | grep -E '\((%rdi|%rbp)\)'
# -> 98d8d  mov 0x10(%rdi),%eax          pthread_mutex_trylock.c:33
# -> 98de1  lock cmpxchg %edx,0x0(%rbp)  pthread_mutex_trylock.c:74
./show.sh 6 | grep -vE 'timedlock.c:(35|563)$'
# -> 98d60  endbr64                      pthread_mutex_timedlock.c:607
# -> 98d64  mov %rsi,%rdx                pthread_mutex_timedlock.c:607
# -> 98d67  nop                          pthread_mutex_timedlock.c:608
# -> 98d68  xor %esi,%esi                pthread_mutex_timedlock.c:609
# -> 98d6a  jmp 98310                    pthread_mutex_timedlock.c:609
# -> 9833b  mov %fs:0x2d0,%ebx           pthread_mutex_timedlock.c:37
# -> 98343  mov 0x10(%rdi),%eax          pthread_mutex_timedlock.c:45
# -> 98346  and $0x17f,%eax              pthread_mutex_timedlock.c:45
# -> 9834b  cmp $0x43,%eax               pthread_mutex_timedlock.c:45
# -> 9834e  jg 983d8                     pthread_mutex_timedlock.c:45
# -> 98354  ja 98370                     pthread_mutex_timedlock.c:45
# -> 98356  lea 0x13a783(%rip),%rdx # 1d2ae0 pthread_mutex_timedlock.c:45
# -> 9835d  lea 0x10(%rdi),%r15          pthread_mutex_timedlock.c:45
# -> 98361  movslq (%rdx,%rax,4),%rax    pthread_mutex_timedlock.c:45
# -> 98365  add %rdx,%rax                pthread_mutex_timedlock.c:45
# -> 98368  notrack jmp *%rax            pthread_mutex_timedlock.c:45
# -> 987c0  cmp %ebx,0x8(%rdi)           pthread_mutex_timedlock.c:78
# -> 987c3  jne 983ae                    pthread_mutex_timedlock.c:78
# -> 987c9  mov $0x23,%r10d              pthread_mutex_timedlock.c:198
# -> 987cf  jmp 98376                    pthread_mutex_timedlock.c:198
```

</details>

- **Chủ lock lại nhận `0x23`, tức 35, là `EDEADLK`.** Thao tác xong mà chưa đụng tới futex word.
- **Unlock mutex tự do nhận 1, là `EPERM`.** `__owner` lúc đó là 0, nên phép so chủ đã đủ để từ chối. Phép đọc futex word không chạy.
- **`trylock` của chủ chỉ chạm mutex hai lần.** Nó đọc `__kind`, rồi chạy `lock cmpxchg`. Nó không đọc `__owner`, nên không phân biệt được chủ với thread khác.
- **`timedlock` so chủ ở `987c0`, trước khi đọc hạn chót.** Vì vậy hạn đã qua vẫn cho `EDEADLK`.

Output ghi mã lỗi vào dòng 85 của `pthread_mutex_unlock.c` và dòng 198 của `pthread_mutex_timedlock.c`. Đó là câu `return` cùng nội dung ở nhánh khác, nên suy ra compiler đã gộp chúng lại.

Mọi số lệnh và địa chỉ giống nhau ở 20 lần chạy. Chúng đúng cho gói glibc `2.35-0ubuntu3.20` trên x86-64, khi process có hơn một thread và không ai tranh mutex. Mục 11 đo giá của các lệnh thêm vào.

### 6.3. Hủy lượt chờ của condition variable

Khi trả `EPERM`, `pthread_cond_wait()` phải trông như chưa hề đụng tới mutex hay condition variable ([POSIX, `pthread_cond_wait`, RETURN VALUE](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_wait.html)). Nhưng glibc chỉ biết có lỗi khi đã đi được nửa đường. Nó đăng ký thread làm waiter trước, rồi mới unlock mutex. Nhờ vậy signal tới ngay sau lần unlock đó vẫn thấy waiter ([`pthread_cond_wait.c`, dòng 412-418](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L412-L418)). Unlock trả lỗi thì glibc phải hủy phần đã đăng ký.

Condition variable chia waiter thành hai nhóm. Waiter mới vào nhóm đang mở, còn signal chỉ đánh thức waiter của nhóm kia. Khi mọi waiter của nhóm kia đã được signal, signal kế tiếp làm hai nhóm đổi vai. Bốn trường của `pthread_cond_t` ghi lại việc đó ([`pthread_cond_wait.c`, dòng 278-316](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L278-L316)):

- **`__wseq` đếm vị trí đã cấp cho waiter.** Bit cuối là số của nhóm đang mở, nên mỗi vị trí cộng 2.
- **`__wrefs` đếm waiter.** Ba bit cuối là cờ, nên mỗi waiter cộng 8.
- **`__g_size` đếm waiter chưa được signal của từng nhóm.** Nhóm đang mở thì chưa được đếm. Ở đó trường này chỉ giữ số bù cho waiter đã bỏ đi, nên nó là 0 hay số âm.
- **`__g1_orig_size` giữ kích thước của nhóm lúc đổi vai.** Nó được lưu từ bit 2, nên 3 vị trí thành 12.

Mục 6.1 tới 6.3 của [condition_variable.md](../../../condition_variable/condition_variable.md) giải thích đủ các trường và cách đổi nhóm.

Chương trình dưới đây gọi wait sai hai lần, rồi chờ đúng một lần, và in các trường của condition variable sau mỗi bước. Trường nào có riêng cho từng nhóm thì được in dạng `nhóm 0|nhóm 1`. Script gdb đi kèm dừng ở mỗi lần các trường đó đổi, và mỗi lần `__owner` được đọc, trong lời gọi sai đầu tiên:

<details>
<summary>Code (cond_fields.cpp)</summary>

```cpp
// cond_fields.cpp: the fields of a glibc 2.35 pthread_cond_t around two
// pthread_cond_wait() calls made without holding the ERRORCHECK mutex, then
// around one correct wait that gets one signal.
//   g++ -std=c++17 -O2 -g -Wall -Wextra -pthread cond_fields.cpp -o cond_fields
//   ./cond_fields
#include <cstdio>
#include <cstring>
#include <pthread.h>

static pthread_cond_t c = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t m = PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP;
static bool go = false;

static void dump(const char* what) {
  const auto& d = c.__data;
  printf("%-22s %5llu %10llu %5u|%u %5d|%d %10u %7u %7u|%u\n", what,
         d.__wseq.__value64, d.__g1_start.__value64, d.__g_refs[0],
         d.__g_refs[1], (int)d.__g_size[0], (int)d.__g_size[1],
         d.__g1_orig_size, d.__wrefs, d.__g_signals[0], d.__g_signals[1]);
}

static void bad_wait(const char* what) {
  int rc = pthread_cond_wait(&c, &m);
  dump(what);
  printf("  returned %d %s\n", rc, strerrorname_np(rc));
}

static void* waiter(void*) {
  pthread_mutex_lock(&m);
  while (!go) pthread_cond_wait(&c, &m);
  pthread_mutex_unlock(&m);
  return nullptr;
}

int main() {
  printf("%-22s %5s %10s %7s %7s %10s %7s %9s\n", "", "wseq", "g1_start",
         "g_refs", "g_size", "g1_orig_sz", "wrefs", "g_signals");
  dump("start");
  bad_wait("after bad wait 1");
  bad_wait("after bad wait 2");

  pthread_t t;
  pthread_create(&t, nullptr, waiter, nullptr);
  while (__atomic_load_n(&c.__data.__g_refs[0], __ATOMIC_SEQ_CST) != 2) {}
  dump("correct wait, blocked");
  pthread_mutex_lock(&m);
  go = true;
  pthread_cond_signal(&c);
  pthread_mutex_unlock(&m);
  pthread_join(t, nullptr);
  dump("signaled, returned");
}
```

</details>

<details>
<summary>Code (order.gdb)</summary>

```bash
# order.gdb: every write to three condvar fields, and every read of the mutex
# owner, during the first bad wait of cond_fields, in the order they happen.
# "Line" is the glibc line of the next instruction (needs libc6-dbg).
set debuginfod enabled off
set pagination off
set confirm off
set print frame-info short-location
set print address off
break bad_wait
run > /dev/null
delete 1
watch c.__data.__wseq.__value64
commands
silent
printf "wseq   = %llu   ", c.__data.__wseq.__value64
info line *$pc
continue
end
watch c.__data.__wrefs
commands
silent
printf "wrefs  = %u   ", c.__data.__wrefs
info line *$pc
if c.__data.__wrefs == 0
  quit
end
continue
end
rwatch m.__data.__owner
commands
silent
printf "owner read, = %d   ", m.__data.__owner
info line *$pc
continue
end
watch c.__data.__g_size[0]
commands
silent
printf "g_size[0] = %d   ", (int)c.__data.__g_size[0]
info line *$pc
continue
end
continue
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -g -Wall -Wextra -pthread cond_fields.cpp -o cond_fields
timeout 10 ./cond_fields
# ->                         wseq   g1_start  g_refs  g_size g1_orig_sz   wrefs g_signals
# -> start                      0          0     0|0     0|0          0       0       0|0
# -> after bad wait 1           2          0     0|0    -1|0          0       0       0|0
# ->   returned 1 EPERM
# -> after bad wait 2           4          0     0|0    -2|0          0       0       0|0
# ->   returned 1 EPERM
# -> correct wait, blocked      6          0     2|0    -2|0          0       8       0|0
# -> signaled, returned         7          1     0|0     0|0         12       0       0|0
for i in $(seq 20); do timeout 10 ./cond_fields | md5sum; done | sort | uniq -c
# ->      20 f4d57cd77014f503707a11b83da5213f  -
timeout 60 gdb -q -batch -x order.gdb ./cond_fields 2>&1 | sed -n 's/ starts at.*//p'
# -> wseq   = 2   Line 404 of "./nptl/pthread_cond_wait.c"
# -> wrefs  = 8   Line 186 of "./nptl/pthread_cond_common.c"
# -> owner read, = 0   Line 99 of "./nptl/pthread_mutex_unlock.c"
# -> g_size[0] = -1   Line 151 of "./nptl/pthread_cond_common.c"
# -> wrefs  = 0   Line 53 of "./nptl/pthread_cond_wait.c"
for i in $(seq 20); do timeout 60 gdb -q -batch -x order.gdb ./cond_fields 2>&1 | sed -n 's/ starts at.*//p' | md5sum; done | sort | uniq -c
# ->      20 b6039df71e2fbe7783b78d1ed4d1737e  -
```

</details>

Năm dòng mà gdb in ra là năm bước của một lời gọi sai. gdb in dòng của lệnh kế tiếp, có khi nằm trong hàm được gọi (`pthread_cond_common.c`, `pthread_mutex_unlock.c`). Cột "Dòng" dưới đây thì ghi dòng của `pthread_cond_wait.c` gây ra thay đổi đó:

<div align="center">

| Bước | Thay đổi | Việc của glibc | Dòng |
|---:|:---|:---|:---|
| 1 | `__wseq` từ 0 lên 2 | Lấy một vị trí trong hàng waiter | [401](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L401) |
| 2 | `__wrefs` từ 0 lên 8 | Đếm thêm một waiter | [409](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L409) |
| 3 | Đọc `__owner`, được 0 | Unlock mutex, nhận `EPERM` | [419](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L419) |
| 4 | `__g_size[0]` từ 0 xuống -1 | Bớt một waiter khỏi nhóm | [103](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L103) |
| 5 | `__wrefs` từ 8 về 0 | Thôi đếm waiter đó | [53](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L53) |

</div>

- **Vị trí đã lấy thì không trả lại được, nên glibc ghi một số bù.** Sau hai lời gọi sai, `__wseq` là 4, tức hai vị trí đã cấp. `__g_size[0]` là -2, bù đúng hai vị trí đó.
- **Waiter đúng không bị lẫn với hai lời gọi sai.** Lúc nó đang chờ, nhóm có 3 vị trí và số bù -2, tức một waiter thật. Một signal là đủ để đánh thức nó, và `__g_size[0]` về 0.
- **Signal làm hai nhóm đổi vai.** `__wseq` từ 6 thành 7, và `__g1_orig_size` thành 12.

Có một ca mà ghi số bù thì chưa đủ. Signal có thể tới đúng lúc U, thread gọi sai, đã đăng ký mà chưa kịp hủy. Signal đó dành cho một waiter thật, nên U không được giữ nó. Hàm hủy vì vậy chọn một trong ba nhánh, tùy nhóm của U lúc đó (mục 6.2 của [condition_variable.md](../../../condition_variable/condition_variable.md)):

1. U còn ở nhóm đang mở: chỉ ghi số bù ([`pthread_cond_wait.c`, dòng 96-104](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L96-L104)).
2. Nhóm của U đang nhận signal, và còn waiter chưa được signal: trừ 1 khỏi `__g_size` của nhóm đó ([dòng 129](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L129)).
3. Nhóm của U đã đóng, hay mọi waiter của nó đã được signal: gửi một signal thay thế ([dòng 88-93](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L88-L93), [117-120](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L117-L120), [136-143](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L136-L143)).

Lab trên cho thấy nhánh 1. Chương trình dưới đây tạo ca của nhánh 3 nhiều lần. Ba thread U gọi wait sai liên tục, T chờ đúng cách với hạn 1 giây, và thread chính gửi đúng một signal mỗi vòng. Cột `old group` đếm các vòng mà signal rơi vào một nhóm cũ, không có T:

<details>
<summary>Code</summary>

```cpp
// keep_signal.cpp: do bad waits take a signal away from a correct waiter?
// T waits correctly, main sends exactly one signal per round, and three U
// threads call pthread_cond_wait() without the ERRORCHECK mutex all the time.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread keep_signal.cpp -o keep_signal
//   ./keep_signal
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <ctime>
#include <pthread.h>
#include <thread>

static pthread_cond_t c = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t m = PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP;
static constexpr int rounds = 20000;
static bool waiting = false, ready = false;  // guarded by m
static int missed = 0, early = 0;            // written by T only
static std::atomic<bool> stop{false};
static std::atomic<long> eperm{0}, other{0};

static void bad_waiter() {
  while (!stop) ++(pthread_cond_wait(&c, &m) == EPERM ? eperm : other);
}

static void good_waiter() {
  for (int i = 0; i < rounds; ++i) {
    pthread_mutex_lock(&m);
    waiting = true;
    timespec end;
    clock_gettime(CLOCK_REALTIME, &end);
    end.tv_sec += 1;
    int rc = 0;
    while (!ready && rc == 0) {
      rc = pthread_cond_timedwait(&c, &m, &end);
      if (rc == 0 && !ready) ++early;
    }
    if (rc != 0) ++missed;
    ready = false;
    pthread_mutex_unlock(&m);
  }
}

int main() {
  std::thread u[3];
  for (auto& x : u) x = std::thread(bad_waiter);
  while (eperm == 0) {}
  std::thread t(good_waiter);
  int old_group = 0;
  for (int i = 0; i < rounds; ++i) {
    pthread_mutex_lock(&m);
    while (!waiting) {
      pthread_mutex_unlock(&m);
      std::this_thread::yield();
      pthread_mutex_lock(&m);
    }
    waiting = false;
    ready = true;
    // Bit 0 of __wseq flips when the groups switch, so an unchanged bit means
    // the signal went to an older group, one that T is not in.
    auto* seq = &c.__data.__wseq.__value64;
    auto before = __atomic_load_n(seq, __ATOMIC_SEQ_CST) & 1;
    pthread_cond_signal(&c);
    old_group += (__atomic_load_n(seq, __ATOMIC_SEQ_CST) & 1) == before;
    pthread_mutex_unlock(&m);
  }
  t.join();
  stop = true;
  for (auto& x : u) x.join();
  printf("rounds %d  bad waits %ld  other results %ld  old group %d  "
         "early %d  T not woken %d\n",
         rounds, eperm.load(), other.load(), old_group, early, missed);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread keep_signal.cpp -o keep_signal
for i in $(seq 20); do timeout 60 ./keep_signal; done | tee runs.txt
# -> rounds 20000  bad waits 698617  other results 0  old group 1227  early 0  T not woken 0
# -> rounds 20000  bad waits 583927  other results 0  old group 1404  early 0  T not woken 0
# -> rounds 20000  bad waits 587453  other results 0  old group 1606  early 0  T not woken 0
# -> rounds 20000  bad waits 457512  other results 0  old group 2014  early 0  T not woken 0
# -> rounds 20000  bad waits 484783  other results 0  old group 1834  early 0  T not woken 0
# -> rounds 20000  bad waits 557182  other results 0  old group 1701  early 0  T not woken 0
# -> rounds 20000  bad waits 648679  other results 0  old group 1809  early 0  T not woken 0
# -> rounds 20000  bad waits 702456  other results 0  old group 1989  early 0  T not woken 0
# -> rounds 20000  bad waits 557653  other results 0  old group 1637  early 0  T not woken 0
# -> rounds 20000  bad waits 516968  other results 0  old group 2011  early 0  T not woken 0
# -> rounds 20000  bad waits 537419  other results 0  old group 1706  early 0  T not woken 0
# -> rounds 20000  bad waits 585084  other results 0  old group 1678  early 0  T not woken 0
# -> rounds 20000  bad waits 495509  other results 0  old group 1909  early 0  T not woken 0
# -> rounds 20000  bad waits 564684  other results 0  old group 1730  early 0  T not woken 0
# -> rounds 20000  bad waits 512577  other results 0  old group 1852  early 0  T not woken 0
# -> rounds 20000  bad waits 536114  other results 0  old group 2002  early 0  T not woken 0
# -> rounds 20000  bad waits 761439  other results 0  old group 1558  early 0  T not woken 0
# -> rounds 20000  bad waits 513020  other results 0  old group 1959  early 0  T not woken 0
# -> rounds 20000  bad waits 530542  other results 0  old group 1783  early 0  T not woken 0
# -> rounds 20000  bad waits 526035  other results 0  old group 1501  early 0  T not woken 0
LC_ALL=C awk '{r+=$2; b+=$5; o+=$8; g+=$11; e+=$13; n+=$17}
     END {print NR " runs: rounds", r, " bad waits", b, " other results", o, " old group", g, " early", e, " T not woken", n
          printf "bad waits per round %.1f, rounds with old group %.1f%%\n", b/r, 100*g/r}' runs.txt
# -> 20 runs: rounds 400000  bad waits 11357653  other results 0  old group 34910  early 0  T not woken 0
# -> bad waits per round 28.4, rounds with old group 8.7%
```

</details>

- **T được đánh thức ở cả 400 000 vòng.** Mỗi vòng có trung bình 28.4 lời gọi sai.
- **Ở 8.7% số vòng, signal rơi vào nhóm cũ mà T vẫn thức.** T không thuộc nhóm đó, nên suy ra U đã đi nhánh 3 và gửi signal thay thế. Lab không quan sát trực tiếp lời gọi đó.

Vậy trên mutex kiểm lỗi, một lời gọi wait sai không lấy mất signal của ai. Trên mutex thường thì có, như cảnh `steal` ở mục 4.2.

## 7. Giới hạn của phép so chủ

Phép kiểm chỉ hỏi một câu: chủ của mutex này có phải là thread gọi không. Ở mục 7.1, câu hỏi đó không đủ để thấy lỗi. Ở ba mục sau, `__owner` không khớp với chủ thật: TID được cấp lại cho thread khác (mục 7.2), thread có TID mới sau `fork()` (mục 7.3), hay chủ chưa kịp được ghi hoặc đã bị xóa (mục 7.4).

### 7.1. Deadlock giữa hai thread

T giữ mutex A và cần B, còn U giữ B và cần A (mục 5 của [mutex.md](../../mutex.md)). Mỗi thread hỏi mutex mình cần, và cả hai câu trả lời đều là "chủ là thread kia". Không ai lock lại mutex của chính mình, nên không có `EDEADLK`. Mutex cũng không ghi thread nào đang chờ nó, nên glibc không có dữ liệu để lần theo vòng chờ.

Kernel thì có dữ liệu đó khi mutex có PI. Futex word của mutex PI chứa TID của chủ, và kernel lần theo chuỗi "mutex này của ai, thread đó đang chờ mutex nào" để nâng ưu tiên. Với futex PI, nó đi hết chuỗi để tìm deadlock ([`rtmutex_api.c`, dòng 303-305](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rtmutex_api.c#L303-L305)). Gặp một mutex do chính thread khởi đầu đang giữ thì nó trả `EDEADLK` ([`rtmutex.c`, dòng 847-857](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rtmutex.c#L847-L857)).

Chương trình dưới đây tạo deadlock đó với bốn loại mutex. Barrier bảo đảm mỗi thread đã giữ mutex thứ nhất trước khi ai xin mutex thứ hai. Lần xin thứ hai là `lock`, hoặc `timedlock` với hạn chót 1 giây. Bốn script đi kèm lần lượt đếm cách mỗi ca kết thúc, số thread dừng ở assertion, thread nào nhận `EDEADLK` từ kernel, và hàm của kernel mà mỗi thread đang ngủ:

<details>
<summary>Code (abba.cpp)</summary>

```cpp
// Two threads lock two mutexes in opposite orders: a certain deadlock.
// Usage: ./abba normal|errorcheck none|pi lock|timed [late_T_ms late_U_ms]
//   lock:  the second lock is pthread_mutex_lock()
//   timed: the second lock is pthread_mutex_timedlock() with a 1 s deadline
//   late_X_ms: X waits this long before its second lock
// Build: g++ -std=c++17 -O2 -Wall -Wextra -pthread abba.cpp -o abba
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <pthread.h>
#include <string>
#include <thread>
#include <unistd.h>

pthread_mutex_t a, b;
pthread_barrier_t both;
bool timed;

void work(const char* who, pthread_mutex_t* first, pthread_mutex_t* second, int late_ms) {
    pthread_mutex_lock(first);
    pthread_barrier_wait(&both);  // from here each thread holds what the other wants
    std::this_thread::sleep_for(std::chrono::milliseconds(late_ms));

    timespec start, end;
    clock_gettime(CLOCK_REALTIME, &start);
    timespec deadline{start.tv_sec + 1, start.tv_nsec};
    int rc = timed ? pthread_mutex_timedlock(second, &deadline) : pthread_mutex_lock(second);
    clock_gettime(CLOCK_REALTIME, &end);

    double s = double(end.tv_sec - start.tv_sec) + double(end.tv_nsec - start.tv_nsec) / 1e9;
    std::printf("%s: %s after %.1f s\n", who, rc ? strerrorname_np(rc) : "0", s);
    pthread_barrier_wait(&both);  // keep the first mutex until both calls returned
    pthread_mutex_unlock(first);
}

int main(int argc, char** argv) {
    if (argc != 4 && argc != 6) return 2;
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, std::string(argv[1]) == "normal" ? PTHREAD_MUTEX_NORMAL
                                                                      : PTHREAD_MUTEX_ERRORCHECK);
    pthread_mutexattr_setprotocol(&attr, std::string(argv[2]) == "pi" ? PTHREAD_PRIO_INHERIT
                                                                      : PTHREAD_PRIO_NONE);
    timed = std::string(argv[3]) == "timed";
    pthread_mutex_init(&a, &attr);
    pthread_mutex_init(&b, &attr);
    pthread_barrier_init(&both, nullptr, 2);

    std::thread u([&] {
        std::fprintf(stderr, "U is %d\n", gettid());
        work("U", &b, &a, argc == 6 ? std::atoi(argv[5]) : 0);
    });
    std::fprintf(stderr, "T is %d\n", gettid());
    work("T", &a, &b, argc == 6 ? std::atoi(argv[4]) : 0);
    u.join();
}
```

</details>

<details>
<summary>Code (runs.sh)</summary>

```bash
#!/bin/bash
# 20 runs of every case, 20 at a time: how many end in which way.
# prlimit --core=1 stops the kernel from piping a core dump to a crash handler.
one() {
    local out rc
    out=$(prlimit --core=1 timeout 2 ./abba "$@" 2>&1)
    rc=$?
    case $rc in
        124) echo "hang, killed after 2 s" ;;
        134) echo "SIGABRT, assertion at $(grep -o 'pthread_mutex[a-z_]*\.c:[0-9]*' <<<"$out" | sort -u)" ;;
        *) echo "exit $rc, $(grep after <<<"$out" | sort | paste -sd ' ')" ;;
    esac
}
for call in lock timed; do
    for type in "normal none" "errorcheck none" "normal pi" "errorcheck pi"; do
        for i in $(seq 20); do one $type $call & done | sort | uniq -c | sed "s/^/$type $call:/"
    done
done
```

</details>

<details>
<summary>Code (both.sh)</summary>

```bash
#!/bin/bash
# 100 runs one after another: how many threads of one run hit the assertion.
# Arguments: the delays of T and U in ms, or nothing.
for i in $(seq 100); do
    prlimit --core=1 timeout 2 ./abba errorcheck pi lock "$@" 2>&1 | grep -c Assertion
done | sort | uniq -c | awk '{print $1 " runs: " $2 " thread(s) in the assertion"}'
```

</details>

<details>
<summary>Code (who.sh)</summary>

```bash
#!/bin/bash
# 20 runs under strace per case: which thread gets EDEADLK from the kernel.
one() {
    local log=trace.$BASHPID out tid
    out=$(prlimit --core=1 timeout 1 strace -f -o $log -e trace=futex ./abba "$@" 2>&1)
    for tid in $(awk '/EDEADLK/ {print $1}' $log); do
        awk -v t="$tid" '$2 == "is" && $3 == t {print $1 " gets EDEADLK"}' <<<"$out"
    done
    rm $log
}
for type in normal errorcheck; do
    for late in "100 0" "0 100"; do
        for i in $(seq 20); do one $type pi lock $late & done | sort | uniq -c |
            sed "s/^/$type pi, T and U late by $late ms:/"
    done
done
```

</details>

<details>
<summary>Code (where.sh)</summary>

```bash
#!/bin/bash
# 20 runs per hanging case, U late by 100 ms: the kernel function each thread sleeps in.
one() {
    ./abba "$@" lock 0 100 2>/dev/null &
    local pid=$! task line=""
    sleep 1
    for task in /proc/$pid/task/*; do
        [ "${task##*/}" = $pid ] && line="T in $(<$task/wchan)$line" || line="$line, U in $(<$task/wchan)"
    done
    echo "$line"
    kill $pid
}
for type in "normal none" "errorcheck none" "normal pi"; do
    for i in $(seq 20); do one $type & done 2>/dev/null | sort | uniq -c | sed "s/^/$type:/"
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread abba.cpp -o abba
bash runs.sh
# -> normal none lock:     20 hang, killed after 2 s
# -> errorcheck none lock:     20 hang, killed after 2 s
# -> normal pi lock:     20 hang, killed after 2 s
# -> errorcheck pi lock:     20 SIGABRT, assertion at pthread_mutex_lock.c:433
# -> normal none timed:     20 exit 0, T: ETIMEDOUT after 1.0 s U: ETIMEDOUT after 1.0 s
# -> errorcheck none timed:     20 exit 0, T: ETIMEDOUT after 1.0 s U: ETIMEDOUT after 1.0 s
# -> normal pi timed:     20 exit 0, T: ETIMEDOUT after 1.0 s U: ETIMEDOUT after 1.0 s
# -> errorcheck pi timed:     20 SIGABRT, assertion at pthread_mutex_timedlock.c:370
bash both.sh
# -> 90 runs: 1 thread(s) in the assertion
# -> 10 runs: 2 thread(s) in the assertion
bash both.sh 0 100
# -> 100 runs: 1 thread(s) in the assertion
bash who.sh
# -> normal pi, T and U late by 100 0 ms:     20 T gets EDEADLK
# -> normal pi, T and U late by 0 100 ms:     20 U gets EDEADLK
# -> errorcheck pi, T and U late by 100 0 ms:     20 T gets EDEADLK
# -> errorcheck pi, T and U late by 0 100 ms:     20 U gets EDEADLK
bash where.sh
# -> normal none:     20 T in futex_wait_queue, U in futex_wait_queue
# -> errorcheck none:     20 T in futex_wait_queue, U in futex_wait_queue
# -> normal pi:     20 T in rt_mutex_schedule, U in futex_wait_queue
strace -f -o ec.txt -e trace=futex,tgkill ./abba errorcheck pi lock 0 100 2>&1 | grep -E ' is |Assertion'
grep -E 'FUTEX_LOCK_PI|tgkill' ec.txt
# -> U is 1335735
# -> T is 1335734
# -> abba: pthread_mutex_lock.c:433: __pthread_mutex_lock_full: Assertion `e != EDEADLK || (kind != PTHREAD_MUTEX_ERRORCHECK_NP && kind != PTHREAD_MUTEX_RECURSIVE_NP)' failed.
# -> 1335734 futex(0x5a3cf7768080, FUTEX_LOCK_PI_PRIVATE, NULL <unfinished ...>
# -> 1335735 futex(0x5a3cf77680c0, FUTEX_LOCK_PI_PRIVATE, NULL) = -1 EDEADLK (Resource deadlock avoided)
# -> 1335735 tgkill(1335734, 1335735, SIGABRT) = 0
timeout 2 strace -f -o n.txt -e trace=futex ./abba normal pi lock 0 100 2>&1 | grep ' is '
grep -E 'FUTEX_LOCK_PI|BITSET_PRIVATE' n.txt
# -> T is 1335843
# -> U is 1335845
# -> 1335843 futex(0x5e186bbbb080, FUTEX_LOCK_PI_PRIVATE, NULL <unfinished ...>
# -> 1335845 futex(0x5e186bbbb0c0, FUTEX_LOCK_PI_PRIVATE, NULL) = -1 EDEADLK (Resource deadlock avoided)
# -> 1335845 futex(0x71b5e47ffd74, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
strace -f -o nt.txt -e trace=futex ./abba normal pi timed 0 100
grep -E 'FUTEX_LOCK_PI|BITSET_PRIVATE|resumed.*ETIMEDOUT' nt.txt
# -> T is 1336000
# -> U is 1336001
# -> T: ETIMEDOUT after 1.0 s
# -> U: ETIMEDOUT after 1.0 s
# -> 1336000 futex(0x5a905395c080, FUTEX_LOCK_PI_PRIVATE, {tv_sec=1798183198, tv_nsec=411976804} <unfinished ...>
# -> 1336001 futex(0x5a905395c0c0, FUTEX_LOCK_PI_PRIVATE, {tv_sec=1798183198, tv_nsec=512095252}) = -1 EDEADLK (Resource deadlock avoided)
# -> 1336001 futex(0x7576c73ffd74, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, {tv_sec=1798183198, tv_nsec=512095252}, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> 1336000 <... futex resumed>)            = -1 ETIMEDOUT (Connection timed out)
# -> 1336001 <... futex resumed>)            = -1 ETIMEDOUT (Connection timed out)
```

</details>

Bảng dưới đây gom kết quả của script đầu, mỗi ô 20 lần chạy:

<div align="center">

| Loại mutex | Lần thứ hai là `lock` | Lần thứ hai là `timedlock` |
|:---|:---|:---|
| `NORMAL` | Treo | Cả hai nhận `ETIMEDOUT` sau 1 giây |
| `ERRORCHECK` | Treo | Cả hai nhận `ETIMEDOUT` sau 1 giây |
| `NORMAL` có PI | Treo | Cả hai nhận `ETIMEDOUT` sau 1 giây |
| `ERRORCHECK` có PI | Process dừng bằng assertion | Process dừng bằng assertion |

</div>

- **Mutex kiểm lỗi không báo deadlock này.** Nó treo ở cả 20 lần chạy, như mutex thường. Cả hai thread ngủ trong `futex_wait_queue`, hàm chờ futex thường của kernel.
- **Có thêm PI thì kernel thấy vòng chờ, và process dừng.** glibc đã so chủ trước khi gọi kernel ([`pthread_mutex_lock.c`, dòng 387-396](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L387-L396)). Vì vậy nó coi `EDEADLK` từ kernel là điều không thể xảy ra với mutex kiểm lỗi, và kiểm điều đó bằng assertion ([dòng 431-444](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L431-L444)). Chương trình không nhận được mã nào để xử lý.
- **Mutex thường có PI thì thread chờ mãi, dù kernel đã trả `EDEADLK`.** glibc cho thread đó ngủ trên một futex tạm. POSIX cho phép hàm lock báo một deadlock đã phát hiện được, nhưng không bắt buộc ([POSIX, `pthread_mutex_lock`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutex_lock.html)).
- **Thread xin sau là thread nhận lỗi.** Trong kernel, thread vào hàng chờ của mutex trước, và ghi rằng mình đang chờ mutex đó (`pi_blocked_on`, [`rtmutex.c`, dòng 1236-1238](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rtmutex.c#L1236-L1238)). Sau đó nó mới lần theo chuỗi chờ ([dòng 1293-1294](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rtmutex.c#L1293-L1294)). Thread xin trước thấy chủ của mutex mà nó cần chưa chờ gì, nên đi ngủ. Thread xin sau thấy đủ vòng. Trong lab, thread xin muộn 100 ms nhận `EDEADLK` ở cả 20 lần chạy.
- **Xin gần như cùng lúc thì có lần cả hai cùng nhận lỗi.** Đó là khi hai thread cùng ghi xong trước khi thread nào lần theo, nên cả hai cùng thấy vòng. Lab đếm được 10 trên 100 lần. Cơ chế này lấy từ source, lab chỉ đếm kết quả.

Muốn tránh deadlock này thì lock cả hai mutex một lúc bằng `std::scoped_lock`, hay giữ một thứ tự lock chung. Muốn tìm nó thì cần công cụ ghi lại thứ tự lock (mục 12).

### 7.2. Chủ đã kết thúc

Thread kết thúc mà chưa unlock thì `__owner` vẫn là TID của nó. Thread khác tiếp tục chờ, như khi chủ còn chạy (mục 4.1). Nhưng TID là một con số được cấp lại. Thread nào nhận đúng số đó sẽ được coi là chủ.

Kernel cấp TID tăng dần rồi mới quay vòng ([`pid.c`, dòng 224-237](https://github.com/torvalds/linux/blob/v6.8/kernel/pid.c#L224-L237)), nên ca này phải chờ kernel đi hết một vòng số. Chương trình dưới đây tạo nó ngay lập tức. Nó ghi vào `/proc/sys/kernel/ns_last_pid` để thread kế tiếp nhận đúng TID của thread vừa kết thúc. Việc ghi này cần quyền trong PID namespace, nên lệnh chạy dùng `unshare` để tạo một namespace riêng:

<details>
<summary>Code</summary>

```cpp
// A thread ends while it holds an ERRORCHECK mutex. A thread with another TID
// tries the mutex first. Then the kernel is told, through
// /proc/sys/kernel/ns_last_pid, to give the TID of the dead owner to the next
// new thread, and that thread calls lock and unlock. Writing ns_last_pid needs
// a capability in the user namespace that owns the PID namespace, so the
// program runs in new user and PID namespaces. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread tid_reuse.cpp -o tid_reuse
//   unshare -Urpf --mount-proc ./tid_reuse

#include <pthread.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>

static pthread_mutex_t mutex;

static void report(const char* who, const char* call, int rc) {
    std::printf("%-10s tid %d: %-7s -> %-7s  __lock = %d, __owner = %d\n", who, gettid(), call,
            rc == 0 ? "0" : strerrorname_np(rc), mutex.__data.__lock, mutex.__data.__owner);
}

// pthread_join() can return a moment before the kernel frees the TID.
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
    std::ofstream file("/proc/sys/kernel/ns_last_pid");
    file << pid << std::flush;
    return file.good();
}

int main() {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
    pthread_mutex_init(&mutex, &attr);

    pid_t dead_tid = 0;
    std::thread owner([&dead_tid] {
        dead_tid = gettid();
        report("owner", "lock", pthread_mutex_lock(&mutex));
    });
    owner.join();

    std::thread other([] {
        report("other", "trylock", pthread_mutex_trylock(&mutex));
        report("other", "unlock", pthread_mutex_unlock(&mutex));
    });
    other.join();

    if (!wait_until_gone(dead_tid) || !set_last_pid(dead_tid - 1)) {
        std::printf("cannot give TID %d to a new thread\n", dead_tid);
        return 1;
    }
    std::thread heir([] {
        report("new thread", "lock", pthread_mutex_lock(&mutex));
        report("new thread", "unlock", pthread_mutex_unlock(&mutex));
    });
    heir.join();

    report("main", "trylock", pthread_mutex_trylock(&mutex));
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread tid_reuse.cpp -o tid_reuse
unshare -Urpf --mount-proc ./tid_reuse | tee reuse0.txt
# -> owner      tid 2: lock    -> 0        __lock = 1, __owner = 2
# -> other      tid 3: trylock -> EBUSY    __lock = 1, __owner = 2
# -> other      tid 3: unlock  -> EPERM    __lock = 1, __owner = 2
# -> new thread tid 2: lock    -> EDEADLK  __lock = 1, __owner = 2
# -> new thread tid 2: unlock  -> 0        __lock = 0, __owner = 0
# -> main       tid 1: trylock -> 0        __lock = 1, __owner = 1
for i in $(seq 19); do unshare -Urpf --mount-proc ./tid_reuse > reuse$i.txt; done
for i in $(seq 0 19); do md5sum < reuse$i.txt; done | sort | uniq -c
# ->      20 29e39c1b12601fa807aecac353014e34  -
./tid_reuse | tail -1; echo "exit status: ${PIPESTATUS[0]}"
# -> cannot give TID 1255273 to a new thread
# -> exit status: 1
```

</details>

- **Thread có TID khác thì bị từ chối.** `trylock` trả `EBUSY`, và `unlock` trả `EPERM`.
- **Thread trùng TID thì được coi là chủ.** Nó nhận `EDEADLK` dù chưa lock lần nào. `unlock` của nó trả `0`, và mutex thành tự do, dù thread đã lock chưa unlock lần nào.

Hai dòng `unlock` của `other` và `new thread` chạy trên cùng một trạng thái mutex, chỉ khác TID. Kết quả giống nhau ở 20 lần chạy. Mục 7.2 của [recursive_mutex.md](../recursive_mutex/recursive_mutex.md) đo xem TID và `std::thread::id` quay lại nhanh tới đâu.

Vì vậy thread phải unlock trước khi kết thúc, và loại kiểm lỗi không thay được mutex robust. Lúc test thì Helgrind và DRD, hai công cụ của Valgrind, báo được lỗi này, còn TSan thì không (mục 12.1).

### 7.3. `fork()`

`fork()` chép cả mutex đang bị giữ sang process con. Process con chỉ có một thread, là bản sao của thread đã gọi `fork()`, nhưng thread đó mang TID mới. `__owner` thì vẫn là TID cũ (mục 7.3 của [recursive_mutex.md](../recursive_mutex/recursive_mutex.md)). Vì vậy process con không phải chủ, và lần unlock của nó trả `EPERM`.

QEMU đổi loại mutex vì đúng lý do này. Nó [từng dùng mutex kiểm lỗi](https://github.com/qemu/qemu/commit/89b48b56812a1a2d5b7edc927a7853d952e7fb38) để kiểm chủ. QEMU lock mutex trước `fork()` để các thread khác đứng yên, rồi unlock trong process con, và trên glibc lần unlock đó trả `EPERM`. Sau đó nó [quay về mutex mặc định](https://github.com/qemu/qemu/commit/24fa90499f8b24bcba2960a3316d797f9b80b5e9), và bản 11.2.0 vẫn vậy ([`qemu-thread-posix.c`, dòng 82-90](https://github.com/qemu/qemu/blob/v11.2.0/util/qemu-thread-posix.c#L82-L90)).

Chương trình dưới đây dựng lại tình huống đó. Process cha lock mutex, gọi `fork()`, rồi kết thúc, như một daemon lúc khởi động. Process con làm mutex tự do, rồi làm ba việc, mỗi việc một cặp lock và unlock. Nó thử hai cách làm mutex tự do: unlock, và khởi tạo lại bằng `pthread_mutex_init()`. Lần lock đầu nằm ngay trước `fork()`, hoặc nằm trong handler `prepare` của `pthread_atfork()`. Mã nào khác 0 cũng dẫn tới `abort()`:

<details>
<summary>Code</summary>

```cpp
// A process forks while it holds a mutex and ends, as a daemon start does. The
// child has to make the mutex free, then does three jobs under it. Every return
// code is checked, and any code other than 0 calls abort(). Compares a NORMAL
// and an ERRORCHECK mutex, with the lock taken by the caller of fork() or by a
// pthread_atfork() handler, and with the child unlocking the mutex or calling
// pthread_mutex_init() on it again. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread daemon.cpp -o daemon && ./daemon

#include <pthread.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static pthread_mutex_t mutex;
static int mutex_type;
static bool init_again;

static void check(int rc) {
    if (rc != 0) {
        std::abort();
    }
}

static int init_mutex() {
    pthread_mutexattr_t attr;
    check(pthread_mutexattr_init(&attr));
    check(pthread_mutexattr_settype(&attr, mutex_type));
    return pthread_mutex_init(&mutex, &attr);
}

static void lock_in_parent() {
    check(pthread_mutex_lock(&mutex));
    std::printf("  parent %d: locked, __owner = %d\n", gettid(), mutex.__data.__owner);
}

static void unlock_in_parent() {
    check(pthread_mutex_unlock(&mutex));
}

static void free_in_child() {
    int owner = mutex.__data.__owner;
    int rc = init_again ? init_mutex() : pthread_mutex_unlock(&mutex);
    std::printf("  child  %d: __owner = %d, %s -> %s\n", gettid(), owner,
            init_again ? "init" : "unlock", rc == 0 ? "0" : strerrorname_np(rc));
    check(rc);
}

static void start_daemon(bool atfork) {
    check(init_mutex());
    if (atfork) {
        check(pthread_atfork(lock_in_parent, unlock_in_parent, free_in_child));
    } else {
        lock_in_parent();
    }
    pid_t parent = getpid();
    pid_t child = fork();
    check(child < 0);
    if (child > 0) {
        _exit(0);
    }
    while (getppid() == parent) {
        usleep(1000);
    }
    if (!atfork) {
        free_in_child();
    }
    int jobs = 0;
    while (jobs < 3) {
        check(pthread_mutex_lock(&mutex));
        ++jobs;
        check(pthread_mutex_unlock(&mutex));
    }
    std::printf("  child  %d: %d jobs done\n", gettid(), jobs);
    _exit(0);
}

static std::string ending(int status) {
    return WIFSIGNALED(status) ? std::string("SIG") + sigabbrev_np(WTERMSIG(status))
                               : "exit " + std::to_string(WEXITSTATUS(status));
}

static void run(const char* name, int type, bool atfork, bool again) {
    mutex_type = type;
    init_again = again;
    std::printf("%s, %s, child calls %s\n", name, atfork ? "pthread_atfork()" : "lock before fork()",
            again ? "init" : "unlock");
    pid_t parent = fork();
    check(parent < 0);
    if (parent == 0) {
        start_daemon(atfork);
    }
    int parent_status = 0;
    int child_status = 0;
    waitpid(parent, &parent_status, 0);
    waitpid(-1, &child_status, 0);
    std::printf("  parent ended: %s, child ended: %s\n", ending(parent_status).c_str(), ending(child_status).c_str());
}

int main() {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    // When the forking process ends, its child gets this process as new parent.
    check(prctl(PR_SET_CHILD_SUBREAPER, 1));
    run("NORMAL", PTHREAD_MUTEX_NORMAL, false, false);
    run("ERRORCHECK", PTHREAD_MUTEX_ERRORCHECK, false, false);
    run("ERRORCHECK", PTHREAD_MUTEX_ERRORCHECK, false, true);
    run("NORMAL", PTHREAD_MUTEX_NORMAL, true, false);
    run("ERRORCHECK", PTHREAD_MUTEX_ERRORCHECK, true, false);
    run("ERRORCHECK", PTHREAD_MUTEX_ERRORCHECK, true, true);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread daemon.cpp -o daemon
ulimit -c 0  # no core file for the aborted processes
./daemon | tee run0.txt
# -> NORMAL, lock before fork(), child calls unlock
# ->   parent 1253997: locked, __owner = 1253997
# ->   child  1253998: __owner = 1253997, unlock -> 0
# ->   child  1253998: 3 jobs done
# ->   parent ended: exit 0, child ended: exit 0
# -> ERRORCHECK, lock before fork(), child calls unlock
# ->   parent 1253999: locked, __owner = 1253999
# ->   child  1254000: __owner = 1253999, unlock -> EPERM
# ->   parent ended: exit 0, child ended: SIGABRT
# -> ERRORCHECK, lock before fork(), child calls init
# ->   parent 1254015: locked, __owner = 1254015
# ->   child  1254016: __owner = 1254015, init -> 0
# ->   child  1254016: 3 jobs done
# ->   parent ended: exit 0, child ended: exit 0
# -> NORMAL, pthread_atfork(), child calls unlock
# ->   parent 1254017: locked, __owner = 1254017
# ->   child  1254018: __owner = 1254017, unlock -> 0
# ->   child  1254018: 3 jobs done
# ->   parent ended: exit 0, child ended: exit 0
# -> ERRORCHECK, pthread_atfork(), child calls unlock
# ->   parent 1254019: locked, __owner = 1254019
# ->   child  1254020: __owner = 1254019, unlock -> EPERM
# ->   parent ended: exit 0, child ended: SIGABRT
# -> ERRORCHECK, pthread_atfork(), child calls init
# ->   parent 1254043: locked, __owner = 1254043
# ->   child  1254044: __owner = 1254043, init -> 0
# ->   child  1254044: 3 jobs done
# ->   parent ended: exit 0, child ended: exit 0
for i in $(seq 19); do ./daemon > run$i.txt; done
# In each run, replace every TID by a name: T1 for the first one, T2 for the next...
for i in $(seq 0 19); do
    perl -pe 's/\b\d{4,}\b/$name{$&} \/\/= "T" . ++$n/ge' run$i.txt > same$i.txt
done
for i in $(seq 0 19); do md5sum < same$i.txt; done | sort | uniq -c
# ->      20 62bee598bee91210c8ac0dc0688e6dd2  -
head -8 same0.txt
# -> NORMAL, lock before fork(), child calls unlock
# ->   parent T1: locked, __owner = T1
# ->   child  T2: __owner = T1, unlock -> 0
# ->   child  T2: 3 jobs done
# ->   parent ended: exit 0, child ended: exit 0
# -> ERRORCHECK, lock before fork(), child calls unlock
# ->   parent T3: locked, __owner = T3
# ->   child  T4: __owner = T3, unlock -> EPERM
```

</details>

Bảng dưới đây gom kết quả của process con. Hai chỗ đặt lần lock đầu cho cùng kết quả, nên bảng không tách chúng ra:

<div align="center">

| Loại mutex | Process con gọi | Nhận | Process con |
|:---|:---|:---|:---|
| `NORMAL` | `pthread_mutex_unlock()` | `0` | Làm xong 3 việc |
| `ERRORCHECK` | `pthread_mutex_unlock()` | `EPERM` | `SIGABRT` |
| `ERRORCHECK` | `pthread_mutex_init()` | `0` | Làm xong 3 việc |

</div>

- **Chỗ đặt lần lock đầu không đổi kết quả.** Handler `prepare` chạy trước khi có process con, nên nó lock bằng TID của process cha. Handler phía process con thì unlock bằng TID mới.
- **Khởi tạo lại chạy được trên glibc 2.35.** `pthread_mutex_init()` xóa cả object về 0 mà không hỏi mutex có đang bị giữ không ([`pthread_mutex_init.c`, dòng 88-92](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_init.c#L88-L92)). Nó không sửa được dữ liệu mà process cha đang ghi dở lúc `fork()`.
- **Không cách nào ở đây là portable, kể cả với mutex thường.** POSIX coi mọi thao tác của process con trên một lock mà process cha đang giữ là UB, dù process cha chỉ có một thread. Lock dùng chung giữa các process là ngoại lệ ([POSIX, `fork`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/fork.html)). Khởi tạo lại một mutex đã được khởi tạo cũng là UB ([POSIX, `pthread_mutex_destroy`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutex_destroy.html)).

Kết quả giống nhau ở 20 lần chạy. Thread pool của libuv cũng chọn tạo lại: sau `fork()`, process con dựng mới mutex, condition variable và hàng việc, thay vì unlock cái cũ ([`threadpool.c`, dòng 255-273](https://github.com/libuv/libuv/blob/v1.53.0/src/threadpool.c#L255-L273)). Cách portable là gọi `exec` ngay sau `fork()` và không đụng tới mutex nào (mục 3.3 của [process.md](../../../process/process.md)).

### 7.4. Signal handler

Signal handler chạy trên chính thread mà nó ngắt, nên có cùng TID với thread đó. Vì vậy mutex kiểm lỗi có vẻ xử lý được ca handler lock một mutex mà thread đang giữ: handler sẽ nhận `EDEADLK` thay vì treo. Điều đó chỉ đúng ở một phần các chỗ mà signal có thể tới.

Chương trình dưới đây chạy một cặp lock và unlock nhiều lượt. Mỗi lượt, signal tới muộn hơn lượt trước một lệnh máy. Handler gọi `timedlock` trên cùng mutex, với hạn đã qua để không phải chờ. `ETIMEDOUT` nghĩa là `pthread_mutex_lock()` ở chỗ đó sẽ chờ chính thread đang bị ngắt.

Chương trình chạy với ba loại mutex kiểm lỗi: `plain` không có thuộc tính nào thêm, còn `robust` và `pi` có thêm thuộc tính cùng tên. Trong Output, mỗi hàng gộp các chỗ liền nhau có cùng kết quả. Cột `__lock` ghi `TID` khi futex word chứa TID của thread. Script đi kèm in lệnh cuối của mỗi hàng, tức lệnh làm kết quả đổi:

<details>
<summary>Code (at_signal.cpp)</summary>

```cpp
// Runs one lock+unlock pair of an ERRORCHECK mutex again and again. Each time a
// signal arrives one instruction later, and its handler tries to lock the same
// mutex with a deadline in the past. EDEADLK: the handler is taken for the owner.
// ETIMEDOUT: lock() would wait there for the very thread that it stopped.
// The mutex can be robust or priority-inheriting (pi) as well. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread at_signal.cpp -o at_signal
//   ./at_signal plain|robust|pi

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
#include <map>
#include <string>

#define MARK() __asm__ volatile("int3" ::: "memory")

pthread_mutex_t m;
const timespec past{0, 0};

struct report {
    int lock, owned;        // the fields when the handler starts; lock is 2 when the word holds the TID
    int rc;                 // timedlock in the handler
    int lock_rc, unlock_rc; // the interrupted pair
    int is_free;            // 1 when the mutex is free again after the pair
};
report* shared;

void on_signal(int) {
    int lock = m.__data.__lock, owned = m.__data.__owner != 0;
    if ((lock & 0x3fffffff) == gettid()) lock = 2;  // robust and pi: the word holds the TID of the owner
    int rc = pthread_mutex_timedlock(&m, &past);
    if (rc == 0) pthread_mutex_unlock(&m);
    *shared = {lock, owned, rc, -1, -1, 0};
}

void child() {
    ptrace(PTRACE_TRACEME, 0, nullptr, nullptr);
    signal(SIGUSR1, on_signal);
    pthread_t t;  // a second thread: no single-thread shortcut in glibc
    pthread_create(&t, nullptr, [](void*) -> void* { for (;;) pause(); }, nullptr);
    pthread_mutex_lock(&m);  // first calls: lazy binding is done here
    pthread_mutex_timedlock(&m, &past);
    pthread_mutex_unlock(&m);
    MARK();
    int lock_rc = pthread_mutex_lock(&m);
    int unlock_rc = pthread_mutex_unlock(&m);
    MARK();
    shared->lock_rc = lock_rc;
    shared->unlock_rc = unlock_rc;
    shared->is_free = m.__data.__lock == 0 && m.__data.__owner == 0 && m.__data.__nusers == 0;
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

const char* name(int rc) { return rc ? strerrorname_np(rc) : "0"; }

int main(int argc, char** argv) {
    std::string mode = argc > 1 ? argv[1] : "plain";
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
    if (mode == "robust") pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
    if (mode == "pi") pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
    pthread_mutex_init(&m, &attr);

    shared = static_cast<report*>(mmap(nullptr, sizeof(report), PROT_READ | PROT_WRITE,
                                       MAP_SHARED | MAP_ANONYMOUS, -1, 0));
    std::printf("%-19s %6s  %6s %7s  %-9s  %-11s  %s\n", "stopped before", "places", "__lock",
                "__owner", "handler", "lock/unlock", "mutex after the pair");
    report last{};
    std::string from, to;
    std::map<std::string, int> total;
    int places = 0;
    auto print = [&] {
        if (!places) return;
        std::string pair = std::string(name(last.lock_rc)) + "/" + name(last.unlock_rc);
        std::printf("%-8s - %-8s %6d  %6s %7s  %-9s  %-11s  %s\n", from.c_str(), to.c_str(), places,
                    last.lock == 2 ? "TID" : last.lock ? "1" : "0", last.owned ? "self" : "0", name(last.rc),
                    pair.c_str(), last.is_free ? "free" : "NOT FREE");
        total[name(last.rc)] += places;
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
    int all = 0;
    for (auto& [code, n] : total) {
        std::printf("handler got %-9s at %2d places\n", code.c_str(), n);
        all += n;
    }
    std::printf("all places: %d\n", all);
}
```

</details>

<details>
<summary>Code (last.sh)</summary>

```bash
#!/bin/bash
# For every row of ./at_signal MODE but the final one, prints the last instruction
# of the row: the one that changes the result. Needs the package libc6-dbg.
#   ./last.sh plain|robust|pi
libc=$(ldd ./at_signal | awk '/libc\.so/ {print $3}')
id=$(readelf -n "$libc" | awk '/Build ID/ {print $3}')
debug=/usr/lib/debug/.build-id/${id:0:2}/${id:2}.debug
for a in $(./at_signal "$1" | awk '$2 == "-" && $3 != "program" {print $3}'); do
    ins=$(objdump -d --no-show-raw-insn --start-address=0x$a --stop-address=$((0x$a + 16)) "$libc" |
          sed -n "s/^ *$a:[[:space:]]*//p" | tr -s ' ' | sed 's/ <.*>//')
    line=$(addr2line -s -e "$debug" 0x$a)
    printf '%s  %-26s %s\n' "$a" "$ins" "${line%% *}"
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread at_signal.cpp -o at_signal && ./at_signal plain
# -> stopped before      places  __lock __owner  handler    lock/unlock  mutex after the pair
# -> program  - 97e60        41       0       0  0          0/0          free
# -> 97e64    - 97e7d         6       1       0  ETIMEDOUT  0/0          free
# -> 97e80    - 999b0        40       1    self  EDEADLK    0/0          free
# -> 999b7    - 999c4         8       1       0  ETIMEDOUT  0/0          free
# -> 999c6    - program       6       0       0  0          0/0          free
# -> handler got 0         at 47 places
# -> handler got EDEADLK   at 40 places
# -> handler got ETIMEDOUT at 14 places
# -> all places: 101
./last.sh plain
# -> 97e60  lock cmpxchg %edx,(%rdi)   pthread_mutex_lock.c:48
# -> 97e7d  mov %eax,0x8(%rdi)         pthread_mutex_lock.c:170
# -> 999b0  movl $0x0,0x8(%rdi)        pthread_mutex_unlock.c:62
# -> 999c4  xchg %edx,(%rdi)           pthread_mutex_unlock.c:43
for mode in robust pi; do echo "$mode:"; ./at_signal $mode; ./last.sh $mode; done
# -> robust:
# -> stopped before      places  __lock __owner  handler    lock/unlock  mutex after the pair
# -> program  - 97749        49       0       0  0          0/0          free
# -> 9774e    - 977bb        19     TID       0  EDEADLK    0/0          free
# -> 977be    - 99613        63     TID    self  EDEADLK    0/0          free
# -> 99617    - 99626         7     TID       0  EDEADLK    0/0          free
# -> 99629    - program       8       0       0  0          0/0          free
# -> handler got 0         at 57 places
# -> handler got EDEADLK   at 89 places
# -> all places: 146
# -> 97749  lock cmpxchg %ecx,0x0(%rbp) pthread_mutex_lock.c:214
# -> 977bb  mov %eax,0x8(%rbp)         pthread_mutex_lock.c:606
# -> 99613  mov %edx,0x8(%r8)          pthread_mutex_unlock.c:164
# -> 99626  xchg %eax,(%r8)            pthread_mutex_unlock.c:174
# -> pi:
# -> stopped before      places  __lock __owner  handler    lock/unlock  mutex after the pair
# -> program  - 9782d        51       0       0  0          0/0          free
# -> 97832    - 977bb         9     TID       0  EDEADLK    0/0          free
# -> 977be    - 9955c        54     TID    self  EDEADLK    0/0          free
# -> 99560    - 99596        19     TID       0  EDEADLK    0/0          free
# -> 9959b    - program       6       0       0  0          0/0          free
# -> handler got 0         at 57 places
# -> handler got EDEADLK   at 82 places
# -> all places: 139
# -> 9782d  lock cmpxchg %ebx,0x0(%rbp) pthread_mutex_lock.c:419
# -> 977bb  mov %eax,0x8(%rbp)         pthread_mutex_lock.c:606
# -> 9955c  mov %eax,0x8(%r8)          pthread_mutex_unlock.c:267
# -> 99596  lock cmpxchg %edx,(%r8)    pthread_mutex_unlock.c:297
for mode in plain robust pi; do echo "$mode: $(for i in $(seq 20); do ./at_signal $mode | md5sum; done | sort | uniq -c)"; done
# -> plain:      20 343223f1c20c3984fbe33023088222ae  -
# -> robust:      20 e46013ba42a3356028fbc9a4da098ce7  -
# -> pi:      20 d7bfdd75659a71b7a98a8ee8dced9d28  -
```

</details>

Bảng dưới đây gom các hàng của Output theo trạng thái của mutex lúc signal tới. Ba cột giữa là số chỗ:

<div align="center">

| Futex word | `__owner` | `plain` | `robust` | `pi` | Handler nhận |
|:---|:---|---:|---:|---:|:---|
| 0 | 0 | 41 + 6 = 47 | 49 + 8 = 57 | 51 + 6 = 57 | `0`, như một thread bất kỳ |
| Khác 0 | 0 | 6 + 8 = 14 | 19 + 7 = 26 | 9 + 19 = 28 | `plain`: `ETIMEDOUT`. Hai loại kia: `EDEADLK` |
| Khác 0 | Thread này | 40 | 63 | 54 | `EDEADLK` |
| Tổng | | 101 | 146 | 139 | |

</div>

- **Ở 14 chỗ của `plain`, mutex đã bị giữ mà không ghi ai là chủ.** Sáu chỗ nằm giữa lúc lock lấy futex word và lúc nó ghi `__owner` ([`pthread_mutex_lock.c`, dòng 170](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L170)). Tám chỗ nằm giữa lúc unlock xóa `__owner` ([`pthread_mutex_unlock.c`, dòng 62](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L62)) và lúc nó đặt futex word về 0. Phép so chủ ra "không phải mình", nên `pthread_mutex_lock()` sẽ đi ngủ.
- **Mutex robust và PI không có những chỗ như vậy.** Chúng ghi TID vào futex word ngay ở lệnh lấy mutex, và phép so đọc chủ từ đó (mục 4.3). Vì vậy handler nhận `EDEADLK` cả ở 26 và 28 chỗ mà `__owner` là 0. Loại `plain` thì đọc chủ từ `__owner`, mà trường này và futex word đổi ở hai lệnh khác nhau.
- **Nhận `EDEADLK` thì vẫn không được dùng dữ liệu mà mutex bảo vệ.** Handler biết thread đang giữ mutex, nhưng thread có thể đang sửa dở dữ liệu đó. Điều này đúng với cả ba loại.
- **Lời gọi bị từ chối không làm hỏng mutex.** Ở mọi chỗ, cặp lock và unlock bị ngắt vẫn trả `0/0`, và sau đó mutex tự do.

Mỗi loại cho cùng một output ở 20 lần chạy. Tổng số chỗ gồm cả vài lệnh của chương trình quanh hai lời gọi.

Chương trình thứ hai gọi `pthread_mutex_lock()` thật trong handler, với mutex loại `plain`. Một thread lock và unlock trong vòng lặp, và một timer gửi `SIGALRM` mỗi 20 µs. Khi vòng lặp không tiến thêm trong một giây, thread thứ hai in các trường của mutex rồi dừng chương trình:

<details>
<summary>Code (alarm_lock.cpp)</summary>

```cpp
// One thread locks and unlocks an ERRORCHECK mutex in a loop. A timer sends
// SIGALRM every 20 us, and the handler locks the same mutex. A second thread
// prints the mutex fields when the loop has made no progress for one second.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread alarm_lock.cpp -o alarm_lock && ./alarm_lock

#include <pthread.h>
#include <signal.h>
#include <sys/time.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <thread>

pthread_mutex_t m = PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP;
std::atomic<long> loops{0}, entered{0}, got_lock{0}, got_edeadlk{0};

void on_alarm(int) {
    ++entered;
    int rc = pthread_mutex_lock(&m);
    if (rc == 0) {
        ++got_lock;
        pthread_mutex_unlock(&m);
    } else if (rc == EDEADLK) {
        ++got_edeadlk;
    }
}

void watch() {
    for (long seen = -1; seen != loops; std::this_thread::sleep_for(std::chrono::seconds(1))) seen = loops;
    auto& d = m.__data;
    std::printf("stuck after %6ld loops, %3ld handler runs: 0 x %-3ld EDEADLK x %-3ld no return x %ld"
                "  __lock %d  __owner %d\n",
                loops.load(), entered.load(), got_lock.load(), got_edeadlk.load(),
                entered - got_lock - got_edeadlk, d.__lock, d.__owner);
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
        pthread_mutex_lock(&m);
        ++loops;
        pthread_mutex_unlock(&m);
    }
    std::puts("finished");
    _exit(0);
}
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# Sums up the lines of ./alarm_lock read from stdin. Run: python3 sum.py < runs.txt
import re
import statistics
import sys

pattern = r"stuck after +(\d+) loops, +(\d+) handler runs: 0 x (\d+) +EDEADLK x (\d+) +no return x (\d+)"
rows = [[int(x) for x in found] for found in re.findall(pattern, sys.stdin.read())]
print(f"{len(rows)} stuck runs")
for name, column in zip(["loops", "handler runs", "got 0", "got EDEADLK", "no return"], zip(*rows)):
    print(f"{name:12}  sum {sum(column):6}  median {statistics.median(column):7.1f}  range {min(column)}-{max(column)}")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread alarm_lock.cpp -o alarm_lock
for i in $(seq 20); do ./alarm_lock; done | tee runs.txt
# -> stuck after    851 loops,   2 handler runs: 0 x 0   EDEADLK x 1   no return x 1  __lock 2  __owner 0
# -> stuck after   1214 loops,   2 handler runs: 0 x 1   EDEADLK x 0   no return x 1  __lock 2  __owner 0
# -> stuck after   1827 loops,   4 handler runs: 0 x 0   EDEADLK x 3   no return x 1  __lock 2  __owner 0
# -> stuck after   4307 loops,   8 handler runs: 0 x 2   EDEADLK x 5   no return x 1  __lock 2  __owner 0
# -> stuck after   2031 loops,   4 handler runs: 0 x 0   EDEADLK x 3   no return x 1  __lock 2  __owner 0
# -> stuck after   3672 loops,   7 handler runs: 0 x 3   EDEADLK x 3   no return x 1  __lock 2  __owner 0
# -> stuck after    433 loops,   1 handler runs: 0 x 0   EDEADLK x 0   no return x 1  __lock 2  __owner 0
# -> stuck after   2465 loops,   7 handler runs: 0 x 2   EDEADLK x 4   no return x 1  __lock 2  __owner 0
# -> stuck after    838 loops,   1 handler runs: 0 x 0   EDEADLK x 0   no return x 1  __lock 2  __owner 0
# -> stuck after    834 loops,   1 handler runs: 0 x 0   EDEADLK x 0   no return x 1  __lock 2  __owner 0
# -> stuck after   3584 loops,   7 handler runs: 0 x 3   EDEADLK x 3   no return x 1  __lock 2  __owner 0
# -> stuck after   1521 loops,   3 handler runs: 0 x 1   EDEADLK x 1   no return x 1  __lock 2  __owner 0
# -> stuck after   4743 loops,   9 handler runs: 0 x 0   EDEADLK x 8   no return x 1  __lock 2  __owner 0
# -> stuck after   4919 loops,   6 handler runs: 0 x 1   EDEADLK x 4   no return x 1  __lock 2  __owner 0
# -> stuck after   4704 loops,   7 handler runs: 0 x 4   EDEADLK x 2   no return x 1  __lock 2  __owner 0
# -> stuck after   1313 loops,   4 handler runs: 0 x 1   EDEADLK x 2   no return x 1  __lock 2  __owner 0
# -> stuck after    835 loops,   1 handler runs: 0 x 0   EDEADLK x 0   no return x 1  __lock 2  __owner 0
# -> stuck after   3203 loops,   9 handler runs: 0 x 0   EDEADLK x 8   no return x 1  __lock 2  __owner 0
# -> stuck after    415 loops,   1 handler runs: 0 x 0   EDEADLK x 0   no return x 1  __lock 2  __owner 0
# -> stuck after   1023 loops,   3 handler runs: 0 x 0   EDEADLK x 2   no return x 1  __lock 2  __owner 0
python3 sum.py < runs.txt
# -> 20 stuck runs
# -> loops         sum  44732  median  1674.0  range 415-4919
# -> handler runs  sum     87  median     4.0  range 1-9
# -> got 0         sum     18  median     0.0  range 0-4
# -> got EDEADLK   sum     49  median     2.0  range 0-8
# -> no return     sum     20  median     1.0  range 1-1
```

</details>

- **Cả 20 lần chạy đều kẹt, sau 415 tới 4919 vòng.** Handler chạy tổng cộng 87 lần. Nó nhận `0` 18 lần, nhận `EDEADLK` 49 lần, và không trả về 20 lần, tức mỗi lần chạy đúng một lần.
- **Trạng thái lúc kẹt là của nhóm 14 chỗ ở trên.** `__owner` là 0. `__lock` là 2 thay vì 1, vì hàm chờ ghi 2 trước khi ngủ (mục 3.1 của [mutex.md](../../mutex.md)). Handler chờ thread, còn thread chỉ chạy tiếp khi handler trả về.

Vậy đừng lock trong handler, dù mutex thuộc loại nào. Bảng các hàm async-signal-safe của POSIX, tức các hàm gọi được an toàn từ handler, cũng không có hàm nào của mutex ([POSIX XSH 2.4.3](https://pubs.opengroup.org/onlinepubs/9799919799/functions/V2_chap02.html#tag_16_04_03)). Handler nên chỉ đặt một cờ, hoặc để một thread nhận signal bằng `sigwait()` (mục 7.4 của [recursive_mutex.md](../recursive_mutex/recursive_mutex.md)). Mục 15.2 xét một chương trình cố ý dùng `EDEADLK` trong handler, và những điều kiện làm cách đó chấp nhận được.

## 8. Mã trả về bị bỏ qua

Mã lỗi chỉ có ích khi có code đọc nó. Trong ca lock lồng, bỏ qua mã trả về còn hại hơn dùng mutex thường. Hình dưới đây cho thấy vì sao. Hàm ngoài `transfer()` giữ mutex rồi gọi `write_log()`, và hàm này lock lại cùng mutex:

<p align="center">
  <img src="images/ignored_codes.svg" alt="write_log lock lại và nhận EDEADLK, chạy tiếp, rồi unlock thành công. Từ đó mutex tự do trong khi transfer chưa xong, và thread U lấy được mutex giữa hai bước của transfer">
</p>

Chương trình dưới đây chạy đúng tình huống đó. `transfer()` chuyển một đơn vị từ `from` sang `to`, và ghi log giữa hai bước. Nó có bốn bản:

<div align="center">

| Bản | Mutex | Trong `write_log()` | Mã trả về |
|:---|:---|:---|:---|
| `normal` | `NORMAL` | Lock lại | Bỏ qua |
| `ignored` | `ERRORCHECK` | Lock lại | Bỏ qua |
| `checked` | `ERRORCHECK` | Lock lại | Khác `0` thì dừng chương trình |
| `split` | `ERRORCHECK` | Không lock, gọi thẳng `write_log_locked()` | Bỏ qua |

</div>

Mỗi bản chạy theo hai cách. Cách thứ nhất gọi `transfer()` một lần và in mọi mã trả về. Cách thứ hai cho hai thread, ghim vào CPU 6 và CPU 10, cùng gọi `transfer()` trong 1 000 000 vòng. `wrong_sums` đếm số vòng mà một thread vừa lock xong đã thấy tổng `from + to` sai. Ba hàng `lost_from`, `lost_log` và `lost_to` đếm số lần cập nhật bị mất của từng biến:

<details>
<summary>Code (ledger.cpp)</summary>

```cpp
// transfer() holds a mutex and calls write_log(), which locks the same mutex.
// Four versions: a NORMAL mutex, an ERRORCHECK mutex whose codes are ignored,
// an ERRORCHECK mutex whose codes are checked, and a write_log() without the lock.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread ledger.cpp -o ledger
//   ./ledger normal|ignored|checked|split          one call, every code is printed
//   ./ledger normal|ignored|checked|split 100000   two threads, 100000 rounds
#include <pthread.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

constexpr long total = 1000;
pthread_mutex_t mtx;
long from = total, to = 0, log_lines = 0;  // all protected by mtx
long wrong_sums = 0;
bool trace, checked, split;

// The ignoring versions do nothing with the code, except print it in a trace.
void result(const char* call, int code) {
    if (trace)
        std::printf("%-17s  %-7s   mutex is %s\n", call, code ? strerrorname_np(code) : "0",
                    mtx.__data.__owner == gettid() ? "held" : "free");
    if (checked && code != 0) {
        std::printf("stop: %s: %s\n", call, std::strerror(code));
        std::exit(1);
    }
}

void write_log_locked() { ++log_lines; }

void write_log() {
    result("write_log: lock", pthread_mutex_lock(&mtx));
    write_log_locked();
    result("write_log: unlock", pthread_mutex_unlock(&mtx));
}

void transfer() {
    result("transfer: lock", pthread_mutex_lock(&mtx));
    if (from + to != total) ++wrong_sums;  // the other thread is halfway
    from -= 1;
    if (split) write_log_locked();
    else write_log();
    to += 1;
    result("transfer: unlock", pthread_mutex_unlock(&mtx));
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    std::string version = argc > 1 ? argv[1] : "";
    long rounds = argc > 2 ? std::atol(argv[2]) : 0;
    checked = version == "checked";
    split = version == "split";
    trace = rounds == 0;

    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, version == "normal" ? PTHREAD_MUTEX_NORMAL
                                                         : PTHREAD_MUTEX_ERRORCHECK);
    pthread_mutex_init(&mtx, &attr);
    if (trace) {
        transfer();
        return 0;
    }

    // Each round starts from a fresh ledger, and each thread makes one transfer.
    long lost_from = 0, lost_log = 0, lost_to = 0;
    std::atomic<long> arrived{0};
    auto meet = [&](long target) {
        ++arrived;
        while (arrived < target) {}
    };
    auto work = [&](int cpu, bool first) {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(cpu, &set);
        pthread_setaffinity_np(pthread_self(), sizeof set, &set);
        for (long i = 0; i < rounds; ++i) {
            meet(4 * i + 2);
            transfer();
            meet(4 * i + 4);
            if (!first) continue;
            lost_from += 2 - (total - from);
            lost_log += 2 - log_lines;
            lost_to += 2 - to;
            from = total;
            to = log_lines = 0;
        }
    };
    std::thread other(work, 10, false);
    work(6, true);
    other.join();
    std::printf("wrong_sums %ld lost_from %ld lost_log %ld lost_to %ld\n", wrong_sums, lost_from,
                lost_log, lost_to);
}
```

</details>

<details>
<summary>Code (summary.py)</summary>

```python
# Reads the lines of many runs: "name value name value ...". Prints, for each name,
# the number of runs with a value above 0, then the minimum, median and maximum.
import statistics
import sys

runs = [line.split() for line in sys.stdin]
print(f"{len(runs)} runs     runs > 0      min   median      max")
for i in range(0, len(runs[0]), 2):
    values = [int(run[i + 1]) for run in runs]
    print(f"{runs[0][i]:<11} {sum(v > 0 for v in values):>9} {min(values):>8} "
          f"{statistics.median(values):>8.0f} {max(values):>8}")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread ledger.cpp -o ledger
timeout 2 ./ledger normal; echo "exit status $?"
# -> transfer: lock     0         mutex is held
# -> exit status 124
./ledger ignored; echo "exit status $?"
# -> transfer: lock     0         mutex is held
# -> write_log: lock    EDEADLK   mutex is held
# -> write_log: unlock  0         mutex is free
# -> transfer: unlock   EPERM     mutex is free
# -> exit status 0
./ledger checked; echo "exit status $?"
# -> transfer: lock     0         mutex is held
# -> write_log: lock    EDEADLK   mutex is held
# -> stop: write_log: lock: Resource deadlock avoided
# -> exit status 1
./ledger split; echo "exit status $?"
# -> transfer: lock     0         mutex is held
# -> transfer: unlock   0         mutex is free
# -> exit status 0
for v in normal ignored checked split; do
  for i in $(seq 20); do timeout 0.5 ./ledger $v | md5sum | cut -c 1-8; done | sort | uniq -c
done
# ->      20 33cb73e7
# ->      20 464aaeb0
# ->      20 69ecd64a
# ->      20 b015d2e3
timeout 2 ./ledger normal 1000000; echo "exit status $?"
# -> exit status 124
./ledger checked 1000000; echo "exit status $?"
# -> stop: write_log: lock: Resource deadlock avoided
# -> exit status 1
for i in $(seq 20); do ./ledger ignored 1000000; done | python3 summary.py
# -> 20 runs     runs > 0      min   median      max
# -> wrong_sums         20    84020   231216   471807
# -> lost_from           0        0        0        0
# -> lost_log            0        0        0        0
# -> lost_to            20       21      159     3923
for i in $(seq 20); do ./ledger split 1000000; done | python3 summary.py
# -> 20 runs     runs > 0      min   median      max
# -> wrong_sums          0        0        0        0
# -> lost_from           0        0        0        0
# -> lost_log            0        0        0        0
# -> lost_to             0        0        0        0
objdump -d --no-show-raw-insn ledger | sed -n '/<_Z8transferv>:/,/^$/p' | grep -E '<to>|add +.0x1,%rax|mutex_unlock|jmp +2ac1'
# ->     2a89:	mov    0x25c8(%rip),%rax        # 5058 <to>
# ->     2ac4:	add    $0x1,%rax
# ->     2ac8:	mov    %rax,0x2589(%rip)        # 5058 <to>
# ->     2acf:	call   22a0 <pthread_mutex_unlock@plt>
# ->     2b09:	call   22a0 <pthread_mutex_unlock@plt>
# ->     2b1c:	mov    0x2535(%rip),%rax        # 5058 <to>
# ->     2b23:	jmp    2ac1 <_Z8transferv+0x61>
```

</details>

Bốn mã trả về của bản `ignored` cho thấy từng bước:

<div align="center">

| Bước | Lời gọi | Mã | Mutex sau đó |
|---:|:---|:---|:---|
| 1 | `transfer()` lock | `0` | T giữ |
| 2 | `write_log()` lock | `EDEADLK` | T giữ, và không trường nào nhớ lần lock này |
| 3 | `write_log()` unlock | `0` | Tự do |
| 4 | `transfer()` unlock | `EPERM` | Tự do |

</div>

- **Bước 3 là chỗ hỏng.** Lần lock của `write_log()` đã thất bại, nên thứ nó unlock là lần lock của `transfer()`. Phép kiểm cho qua, vì thread đúng là chủ.
- **`EPERM` ở bước 4 tới quá muộn.** Lúc đó `transfer()` đã chạy xong bước hai mà không giữ mutex.
- **Mutex thường treo ngay ở bước 2.** Không dữ liệu nào bị ghi sai, và stack của thread bị treo cho thấy đúng chỗ lỗi.
- **Bản `checked` dừng ở bước 2, với tên lời gọi và lý do.** Đây là cách dùng đúng.

Với hai thread, hậu quả của bản `ignored` hiện ra trong dữ liệu:

- **Bản `ignored` sai ở cả 20 lần chạy, bản `split` không sai lần nào.** Trên 1 000 000 vòng, trung vị là 231 216 vòng thấy tổng sai, và 159 lần cộng vào `to` bị mất.
- **Thread kia làm đúng mọi quy tắc mà vẫn đọc phải dữ liệu dở dang.** Nó lock với mã `0`, đúng lúc `from` đã trừ mà `to` chưa cộng.
- **Chỉ phần code sau `write_log()` mất bảo vệ.** `from` và số dòng log không mất lần nào, vì chúng được sửa trước bước 3. `to += 1` thì nằm sau bước 3.
- **`to += 1` là ba lệnh, nên hai thread làm mất được lần cộng của nhau.** Trong phần `objdump`, lần unlock của bước 3 là lệnh ở `2b09`. Sau nó là lệnh đọc ở `2b1c`, lệnh cộng ở `2ac4` và lệnh ghi ở `2ac8`, rồi tới lần unlock của bước 4 ở `2acf`. Hai thread cùng đọc một giá trị cũ thì mất một lần cộng. Lệnh đọc ở `2a89` là của phép kiểm tổng ở đầu `transfer()`, khi thread còn giữ mutex.

Các số này dao động mạnh. Ví dụ, số lần cộng bị mất nằm trong khoảng 21-3923. Chúng phụ thuộc cách lab cho hai thread xuất phát cùng lúc ở mỗi vòng, nên không phải xác suất trong một chương trình thật.

Dù mã trả về bị bỏ qua, mutex kiểm lỗi vẫn chặn được một phần thiệt hại. Chương trình dưới đây ép U lock mutex đúng vào khoảng mà T tưởng mình còn giữ. Sau đó T gọi lần unlock ở bước 4. Bản `NORMAL` bỏ qua lần lock lồng, vì lời gọi đó sẽ treo:

<details>
<summary>Code</summary>

```cpp
// The last unlock of transfer() runs while thread U holds the mutex.
// Thread T makes the calls of transfer() and write_log() in the same order.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread late_unlock.cpp -o late_unlock
//   ./late_unlock
#include <pthread.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <future>
#include <thread>

pthread_mutex_t mtx;
pid_t tid_of_t;

void show(const char* call, int code) {
    pid_t owner = mtx.__data.__owner;
    std::printf("  %-34s %-8s lock word %d, owner %s\n", call, code ? strerrorname_np(code) : "0",
                mtx.__data.__lock, owner == 0 ? "none" : owner == tid_of_t ? "T" : "U");
}

void run(const char* name, int type) {
    std::printf("%s\n", name);
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, type);
    pthread_mutex_init(&mtx, &attr);
    tid_of_t = gettid();

    show("T: transfer: lock", pthread_mutex_lock(&mtx));
    if (type == PTHREAD_MUTEX_ERRORCHECK)  // a NORMAL mutex would hang here
        show("T: write_log: lock", pthread_mutex_lock(&mtx));
    show("T: write_log: unlock", pthread_mutex_unlock(&mtx));

    std::promise<void> locked, finish;
    std::thread u([&] {
        show("U: transfer: lock", pthread_mutex_lock(&mtx));
        locked.set_value();
        finish.get_future().wait();  // U is inside its critical section
        show("U: unlock", pthread_mutex_unlock(&mtx));
    });
    locked.get_future().wait();
    show("T: transfer: unlock", pthread_mutex_unlock(&mtx));
    int code = pthread_mutex_trylock(&mtx);
    show("T: trylock, U has not unlocked", code);
    finish.set_value();
    u.join();
}

int main() {
    run("NORMAL", PTHREAD_MUTEX_NORMAL);
    run("ERRORCHECK", PTHREAD_MUTEX_ERRORCHECK);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread late_unlock.cpp -o late_unlock
./late_unlock
# -> NORMAL
# ->   T: transfer: lock                  0        lock word 1, owner T
# ->   T: write_log: unlock               0        lock word 0, owner none
# ->   U: transfer: lock                  0        lock word 1, owner U
# ->   T: transfer: unlock                0        lock word 0, owner none
# ->   T: trylock, U has not unlocked     0        lock word 1, owner T
# ->   U: unlock                          0        lock word 0, owner none
# -> ERRORCHECK
# ->   T: transfer: lock                  0        lock word 1, owner T
# ->   T: write_log: lock                 EDEADLK  lock word 1, owner T
# ->   T: write_log: unlock               0        lock word 0, owner none
# ->   U: transfer: lock                  0        lock word 1, owner U
# ->   T: transfer: unlock                EPERM    lock word 1, owner U
# ->   T: trylock, U has not unlocked     EBUSY    lock word 1, owner U
# ->   U: unlock                          0        lock word 0, owner none
for i in $(seq 20); do ./late_unlock | md5sum; done | sort | uniq -c
# ->      20 d2eae46a6c00c067bd46b3d23c190364  -
```

</details>

Bảng dưới đây so kết quả của hai loại mutex:

<div align="center">

| Khi U đang giữ mutex | `NORMAL` | `ERRORCHECK` |
|:---|:---|:---|
| T gọi unlock | `0`, và mutex của U thành tự do | `EPERM`, U vẫn là chủ |
| T gọi `trylock` ngay sau đó | `0`, hai thread cùng ở trong critical section | `EBUSY` |

</div>

Với mutex kiểm lỗi, lần unlock thừa không đụng tới mutex của U. Với mutex thường, nó unlock luôn mutex của U, và POSIX gọi đó là UB. Thứ tự các bước do chương trình ép, nên 20 lần chạy cho cùng một output.

> Kiểm mã của mọi lời gọi lock và unlock. Gặp mã khác `0` thì không chạy tiếp.

Đó là quy tắc rút ra từ hai lab trên. Còn cách sửa tận gốc cho lock lồng là bản `split`: tách phần không lock ra một hàm riêng (mục 11.2 của [recursive_mutex.md](../recursive_mutex/recursive_mutex.md)).

## 9. Class bọc trong C++

Mục 8 cho thấy một mã trả về không ai đọc thì vô ích. C++ có cách để người gọi không bỏ qua được lỗi: bọc `pthread_mutex_t` trong một class, và kiểm mã ngay trong class đó.

### 9.1. Class `checked_mutex`

Class dưới đây có `lock()`, `try_lock()` và `unlock()`, nên dùng được với `std::lock_guard`, `std::unique_lock` và `std::scoped_lock`:

<details>
<summary>Code (checked_mutex.hpp)</summary>

```cpp
// A mutex that reports misuse at the wrong call. lock() and try_lock() throw,
// because C++ allows them to. unlock() runs inside destructors, so it aborts.
#pragma once

#include <pthread.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <system_error>

class checked_mutex {
public:
    checked_mutex() {
        pthread_mutexattr_t attr;
        require(pthread_mutexattr_init(&attr), "mutexattr_init");
        require(pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK), "settype");
        require(pthread_mutex_init(&mtx, &attr), "init");
        require(pthread_mutexattr_destroy(&attr), "mutexattr_destroy");
    }
    ~checked_mutex() { require(pthread_mutex_destroy(&mtx), "destroy"); }
    checked_mutex(const checked_mutex&) = delete;
    checked_mutex& operator=(const checked_mutex&) = delete;

    void lock() {
        int code = pthread_mutex_lock(&mtx);
        if (code != 0) throw std::system_error(code, std::generic_category(), "lock");
    }

    // The mutex type alone gives EBUSY to the owner too, so ask who holds it.
    bool try_lock() {
        int code = pthread_mutex_trylock(&mtx);
        if (code == EBUSY && held_by_me()) code = EDEADLK;
        if (code != 0 && code != EBUSY)
            throw std::system_error(code, std::generic_category(), "try_lock");
        return code == 0;
    }

    void unlock() { require(pthread_mutex_unlock(&mtx), "unlock"); }

    // A deadline in the past: the call never waits. EDEADLK means "it is mine".
    bool held_by_me() {
        timespec past{};
        int code = pthread_mutex_timedlock(&mtx, &past);
        if (code == 0) unlock();
        return code == EDEADLK;
    }

    void assert_held(const char* caller = __builtin_FUNCTION()) {
        if (!held_by_me()) fail("not held by the calling thread in", caller);
    }

private:
    static void require(int code, const char* call) {
        if (code != 0) fail(call, std::strerror(code));
    }

    [[noreturn]] static void fail(const char* what, const char* why) {
        std::fprintf(stderr, "checked_mutex: %s: %s\n", what, why);
        std::abort();
    }

    pthread_mutex_t mtx;
};
```

</details>

Mỗi hàm báo lỗi theo cách hợp với chỗ nó được gọi:

<div align="center">

| Hàm | Khi gặp lỗi | Lý do |
|:---|:---|:---|
| `lock()` | Ném `std::system_error` | Thread chưa lấy được gì, nên người gọi còn xử lý được |
| `try_lock()` | Thread khác đang giữ thì trả `false`, chính thread gọi đang giữ thì ném | `trylock` trả `EBUSY` cho cả hai ca (mục 4.1), nên class hỏi thêm `held_by_me()` |
| `unlock()` | In lời gọi và lý do, rồi `abort()` | Nó chạy trong destructor của guard, nơi exception không thoát ra được |
| `held_by_me()` | Không báo gì | Hạn đã qua nên lời gọi không chờ, và `EDEADLK` nghĩa là "của mình" |
| `assert_held()` | In tên hàm đã gọi nó, rồi `abort()` | Dành cho các hàm đòi người gọi đang giữ mutex (mục 9.3) |
| Constructor | In lời gọi và lý do, rồi `abort()` | Không đặt được loại thì mutex này là mutex thường (mục 3.1) |
| Destructor | In lời gọi và lý do, rồi `abort()` | glibc trả `EBUSY` khi hủy mutex đang bị giữ (mục 4.1) |

</div>

`lock()` ném còn `unlock()` thì không, và chuẩn C++ cũng chia như vậy. `lock()` của một kiểu tự viết được phép ném exception, miễn là lúc đó nó chưa lấy được mutex. `unlock()` thì không được ném gì ([[thread.req.lockable.basic], đoạn 2](https://timsong-cpp.github.io/cppwp/n4861/thread.req.lockable.basic#2), [đoạn 5](https://timsong-cpp.github.io/cppwp/n4861/thread.req.lockable.basic#5)).

Lý do nằm ở destructor. `~lock_guard()` gọi `unlock()` ([`std_mutex.h`, dòng 234-235](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h#L234-L235)). Destructor này mặc nhiên là `noexcept`, vì không thành viên nào của `lock_guard` có destructor ném được ([[except.spec], đoạn 8](https://timsong-cpp.github.io/cppwp/n4861/except.spec#8)). Exception nào ra tới đó cũng chỉ dẫn tới `std::terminate()` ([đoạn 5](https://timsong-cpp.github.io/cppwp/n4861/except.spec#5)). Gọi thẳng `abort()` thì chương trình dừng như nhau ở mọi chỗ gọi, và còn in được tên lời gọi sai.

Chương trình dưới đây dùng sai class này theo hai cách:

- `add_order()` giữ mutex rồi gọi `add_item()`, và hàm này lock lại. Chế độ `caught` bắt exception, chế độ `nested` thì không.
- Ở chế độ `foreign`, một thread khác gọi `unlock()` trên mutex mà thread chính đang giữ.

Với `nested` và `foreign`, script chạy chương trình trong gdb và in stack lúc nó dừng:

<details>
<summary>Code (use.cpp)</summary>

```cpp
// What a misused checked_mutex does behind std::lock_guard. Build and run:
//   g++ -std=c++17 -O2 -g -Wall -Wextra -pthread use.cpp -o use && ./use caught
// Modes: caught (nested lock, exception handled), nested (same, not handled),
//        foreign (another thread unlocks).
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>

#include "checked_mutex.hpp"

// Counts successful lock() calls and attempted unlock() calls.
struct counted_mutex : checked_mutex {
    int locks = 0, unlocks = 0;
    void lock() { checked_mutex::lock(); ++locks; }
    void unlock() { ++unlocks; checked_mutex::unlock(); }
};

counted_mutex mtx;
long total = 0;

void add_item(long price) {
    std::lock_guard<counted_mutex> guard(mtx);  // the second lock
    total += price;
}

void add_order(long price) {
    std::lock_guard<counted_mutex> guard(mtx);  // the first lock
    add_item(price);
    total += 1;
}

void unlock_by_mistake() {
    mtx.unlock();
    total = 0;
}

int main(int argc, char** argv) {
    std::string mode = argc > 1 ? argv[1] : "caught";
    if (mode == "nested") add_order(5);
    if (mode == "foreign") {
        std::lock_guard<counted_mutex> guard(mtx);
        std::thread(unlock_by_mistake).join();
    }

    try {
        add_order(5);
    } catch (const std::system_error& e) {
        bool same = e.code() == std::errc::resource_deadlock_would_occur;
        std::printf("caught: code %d, resource_deadlock_would_occur %d, what \"%s\"\n",
                    e.code().value(), same, e.what());
        std::printf("in the handler: locks %d, unlocks %d, total %ld\n", mtx.locks,
                    mtx.unlocks, total);
    }
    std::thread([] {
        bool got = mtx.try_lock();
        std::printf("another thread: try_lock() = %d\n", got);
        if (got) mtx.unlock();
    }).join();
    std::printf("noexcept: unlock() %d, ~lock_guard() %d\n", noexcept(mtx.unlock()),
                std::is_nothrow_destructible_v<std::lock_guard<counted_mutex>>);
}
```

</details>

<details>
<summary>Code (trace.sh)</summary>

```bash
# Backtrace of ./use <mode> at the abort, without gdb's own messages.
gdb -q -batch -ex 'set filename-display basename' -ex run -ex bt "${@:2}" --args ./use "$1" 2>&1 |
    grep -E '^(Program|Thread [0-9]|terminate|  what|checked_mutex|#|\$|[ *] +[0-9I])'
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -g -Wall -Wextra -pthread use.cpp -o use
./use caught
# -> caught: code 35, resource_deadlock_would_occur 1, what "lock: Resource deadlock avoided"
# -> in the handler: locks 1, unlocks 1, total 0
# -> another thread: try_lock() = 1
# -> noexcept: unlock() 0, ~lock_guard() 1
bash trace.sh nested -ex 'print mtx.unlocks'
# -> terminate called after throwing an instance of 'std::system_error'
# ->   what():  lock: Resource deadlock avoided
# -> Program received signal SIGABRT, Aborted.
# -> #0  __pthread_kill_implementation (no_tid=0, signo=6, threadid=140737348150208) at pthread_kill.c:44
# -> #1  __pthread_kill_internal (signo=6, threadid=140737348150208) at pthread_kill.c:78
# -> #2  __GI___pthread_kill (threadid=140737348150208, signo=signo@entry=6) at pthread_kill.c:89
# -> #3  0x00007ffff7b74436 in __GI_raise (sig=sig@entry=6) at raise.c:26
# -> #4  0x00007ffff7b5a7f3 in __GI_abort () at abort.c:79
# -> #5  0x00007ffff7e1db9e in ?? () from /lib/x86_64-linux-gnu/libstdc++.so.6
# -> #6  0x00007ffff7e2920c in ?? () from /lib/x86_64-linux-gnu/libstdc++.so.6
# -> #7  0x00007ffff7e29277 in std::terminate() () from /lib/x86_64-linux-gnu/libstdc++.so.6
# -> #8  0x00007ffff7e294d8 in __cxa_throw () from /lib/x86_64-linux-gnu/libstdc++.so.6
# -> #9  0x0000555555556551 in checked_mutex::lock (this=0x55555555a060 <mtx>) at checked_mutex.hpp:29
# -> #10 counted_mutex::lock (this=0x55555555a060 <mtx>) at use.cpp:15
# -> #11 std::lock_guard<counted_mutex>::lock_guard (__m=..., this=<synthetic pointer>) at std_mutex.h:229
# -> #12 add_item (price=<optimized out>) at use.cpp:23
# -> #13 0x0000555555556da9 in add_order (price=5) at use.cpp:29
# -> #14 0x0000555555556811 in main (argc=<optimized out>, argv=<optimized out>) at use.cpp:40
# -> $1 = 0
bash trace.sh foreign -ex 'print mtx.mtx.__data.__owner' -ex 'info threads'
# -> checked_mutex: unlock: Operation not permitted
# -> Thread 2 "use" received signal SIGABRT, Aborted.
# -> #0  __pthread_kill_implementation (no_tid=0, signo=6, threadid=140737347847744) at pthread_kill.c:44
# -> #1  __pthread_kill_internal (signo=6, threadid=140737347847744) at pthread_kill.c:78
# -> #2  __GI___pthread_kill (threadid=140737347847744, signo=signo@entry=6) at pthread_kill.c:89
# -> #3  0x00007ffff7b74436 in __GI_raise (sig=sig@entry=6) at raise.c:26
# -> #4  0x00007ffff7b5a7f3 in __GI_abort () at abort.c:79
# -> #5  0x0000555555556bbf in checked_mutex::fail (why=<optimized out>, what=0x55555555801b "unlock") at checked_mutex.hpp:62
# -> #6  checked_mutex::require (code=<optimized out>, call=call@entry=0x55555555801b "unlock") at checked_mutex.hpp:57
# -> #7  0x0000555555556bfd in checked_mutex::require (call=0x55555555801b "unlock", code=<optimized out>) at use.cpp:36
# -> #8  checked_mutex::unlock (this=0x55555555a060 <mtx>) at checked_mutex.hpp:41
# -> #9  counted_mutex::unlock (this=0x55555555a060 <mtx>) at use.cpp:16
# -> #10 unlock_by_mistake () at use.cpp:34
# -> #11 0x00007ffff7e57283 in ?? () from /lib/x86_64-linux-gnu/libstdc++.so.6
# -> #12 0x00007ffff7bc69e3 in start_thread (arg=<optimized out>) at pthread_create.c:442
# -> #13 0x00007ffff7c58760 in clone3 () at clone3.S:81
# -> $1 = 1382582
# ->   Id   Target Id                                 Frame
# ->   1    Thread 0x7ffff7a4a3c0 (LWP 1382582) "use" __futex_abstimed_wait_common64 (private=128, cancel=true, abstime=0x0, op=265, expected=1382631, futex_word=0x7ffff7a00910) at futex-internal.c:57
# -> * 2    Thread 0x7ffff7a00640 (LWP 1382631) "use" __pthread_kill_implementation (no_tid=0, signo=6, threadid=140737347847744) at pthread_kill.c:44
# 20 runs each; only the frames are compared, because thread ids change
for i in $(seq 20); do ./use caught | md5sum; done | sort | uniq -c
# ->      20 e5f0aa9b338d950b2cacb00b90bf2d83  -
for i in $(seq 20); do bash trace.sh nested | grep '^#' | md5sum; done | sort | uniq -c
# ->      20 1928fb45a41e05d53792540ae3588947  -
for i in $(seq 20); do bash trace.sh foreign | grep '^#' | md5sum; done | sort | uniq -c
# ->      20 f3ea4834dc2c7cfb4b6ae2c9363163d6  -
```

</details>

- **Lock lồng thành một exception ở đúng chỗ sai.** Mã 35 là `EDEADLK`, và so được với `std::errc::resource_deadlock_would_occur`. `total` vẫn là 0: không dòng nào sau lần lock hỏng được chạy.
- **Guard ngoài vẫn unlock.** `locks 1, unlocks 1` được in từ trong khối `catch`, khi stack đã được gỡ (unwind). Guard trong chưa tạo xong nên không có destructor nào chạy cho nó. Sau đó thread khác lấy được mutex.
- **Khi không ai bắt exception, một stack trace có cả hai chỗ lock.** Frame 12 là `add_item()`, đang lock lại ở dòng 23. Frame 13 là `add_order()` ở dòng 29, và guard của nó nằm ngay dòng trên.
- **Unlock sai thread dừng ngay ở lời gọi sai.** Frame 10 là `unlock_by_mistake()`, trên thread 2. Stack này không cho biết ai đang giữ mutex, nhưng `__owner` thì có: nó bằng số LWP của thread 1.

Stack của `nested` còn nguyên vì chưa ai gỡ nó: `unlocks` lúc đó là 0. Khi không khối `catch` nào nhận exception, chuẩn để bản cài quyết định có gỡ stack trước `std::terminate()` hay không ([[except.terminate], đoạn 2](https://timsong-cpp.github.io/cppwp/n4861/except.terminate#2)). GCC tìm khối `catch` trước rồi mới gỡ stack, nên không tìm thấy thì không gỡ gì ([`unwind.inc`, dòng 96-128](https://github.com/gcc-mirror/gcc/blob/releases/gcc-12.3.0/libgcc/unwind.inc#L96-L128)). Link này trỏ vào GCC 12.3, vì Ubuntu 22.04 chạy `libstdc++.so.6` và `libgcc_s.so.1` của bản đó. Mỗi chế độ cho cùng kết quả ở 20 lần chạy.

Lock lại không phải lúc nào cũng đi qua hai hàm lồng nhau. `transfer(a, a)` đưa cùng một mutex vào `std::scoped_lock` hai lần. Chương trình dưới đây chạy ca đó trên ba loại mutex. `busy_mutex` cũng là mutex kiểm lỗi, nhưng `try_lock()` của nó trả `false` cho mọi mã khác `0`. Ca nào chưa xong sau 1 giây thì chương trình in thời gian CPU đã dùng rồi thoát:

<details>
<summary>Code (same_account.cpp)</summary>

```cpp
// transfer(a, a): std::scoped_lock gets the same mutex twice. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread same_account.cpp -o same_account
//   ./same_account std | busy | checked
#include <atomic>
#include <chrono>
#include <future>
#include <mutex>
#include <string>
#include <thread>

#include "checked_mutex.hpp"

// Error-checking type, but try_lock() reports every EBUSY as "false".
class busy_mutex {
public:
    busy_mutex() {
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
        pthread_mutex_init(&mtx, &attr);
        pthread_mutexattr_destroy(&attr);
    }
    void lock() {
        int code = pthread_mutex_lock(&mtx);
        if (code != 0) throw std::system_error(code, std::generic_category(), "lock");
    }
    bool try_lock() { return pthread_mutex_trylock(&mtx) == 0; }
    void unlock() { pthread_mutex_unlock(&mtx); }

private:
    pthread_mutex_t mtx;
};

std::atomic<long> tries{0};

template <class base>
struct counted : base {
    bool try_lock() {
        tries.fetch_add(1, std::memory_order_relaxed);
        return base::try_lock();
    }
};

template <class mutex_type>
struct account {
    counted<mutex_type> m;
    long balance = 100;
};

template <class mutex_type>
void transfer(account<mutex_type>& from, account<mutex_type>& to, long amount) {
    std::scoped_lock guard(from.m, to.m);
    from.balance -= amount;
    to.balance += amount;
}

double cpu_ms() {
    timespec ts;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

template <class mutex_type>
void run(const char* name) {
    using clock = std::chrono::steady_clock;
    static account<mutex_type> a;
    std::promise<std::string> result;
    auto done = result.get_future();
    double cpu = cpu_ms();
    auto start = clock::now();
    std::thread worker([&] {
        try {
            transfer(a, a, 10);
            result.set_value("returned");
        } catch (const std::system_error& e) {
            std::string calls = std::to_string(tries);
            bool free = a.m.try_lock();
            if (free) a.m.unlock();
            result.set_value(std::string("threw \"") + e.what() + "\" after " + calls +
                             " try_lock call, mutex free: " + (free ? "yes" : "no"));
        }
    });
    bool ended = done.wait_for(std::chrono::seconds(1)) == std::future_status::ready;
    double wall = std::chrono::duration<double, std::milli>(clock::now() - start).count();
    cpu = cpu_ms() - cpu;
    if (ended) {
        std::printf("%s: %s\n", name, done.get().c_str());
        worker.join();
    } else {
        std::printf("%s: still running after %.0f ms, cpu %.0f ms, %ld try_lock calls\n", name,
                    wall, cpu, tries.load());
        std::fflush(stdout);
        std::_Exit(0);  // the worker never ends
    }
}

int main(int argc, char** argv) {
    std::string kind = argc > 1 ? argv[1] : "checked";
    if (kind == "std") run<std::mutex>("std::mutex");
    if (kind == "busy") run<busy_mutex>("busy_mutex");
    if (kind == "checked") run<checked_mutex>("checked_mutex");
}
```

</details>

<details>
<summary>Code (runs.py)</summary>

```python
# Runs the two endless cases 10 times each on CPU 6: median (min-max).
import re
import statistics
import subprocess

for kind in ("std", "busy"):
    share, rate = [], []
    for _ in range(10):
        text = subprocess.run(["taskset", "-c", "6", "./same_account", kind],
                              capture_output=True, text=True, check=True).stdout
        wall, cpu, calls = map(int, re.search(
            r"still running after (\d+) ms, cpu (\d+) ms, (\d+) try_lock", text).groups())
        share.append(100 * cpu / wall)
        rate.append(calls / wall / 1000)
    for name, unit, v in (("cpu/wall", "%", share), ("try_lock", "million/s", rate)):
        print(f"{kind:5} {name}: {statistics.median(v):.1f} ({min(v):.1f}-{max(v):.1f}) {unit}")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread same_account.cpp -o same_account
taskset -c 6 ./same_account std
# -> std::mutex: still running after 1000 ms, cpu 1000 ms, 21011518 try_lock calls
taskset -c 6 ./same_account busy
# -> busy_mutex: still running after 1002 ms, cpu 1002 ms, 21498556 try_lock calls
./same_account checked
# -> checked_mutex: threw "try_lock: Resource deadlock avoided" after 1 try_lock call, mutex free: yes
python3 runs.py
# -> std   cpu/wall: 100.0 (99.6-100.0) %
# -> std   try_lock: 20.1 (16.2-24.5) million/s
# -> busy  cpu/wall: 100.0 (99.9-100.0) %
# -> busy  try_lock: 12.8 (9.0-15.6) million/s
for i in $(seq 20); do ./same_account checked | md5sum; done | sort | uniq -c
# ->      20 a32dc4e5ca98b4145af3c06e0688a378  -
```

</details>

- **Với `std::mutex`, thread chạy mãi mà không tiến được.** Đó là livelock. Thời gian CPU bằng thời gian thật: trung vị 100.0%, thấp nhất 99.6% qua 10 lần chạy. Deadlock trong futex thì ngược lại, thread ngủ và gần như không tốn CPU.
- **Vòng lặp đó nằm trong `std::lock()`.** Hàm này lock mutex thứ nhất rồi thử mutex thứ hai. Thử không được thì nó unlock và làm lại từ đầu ([`mutex`, dòng 589-606](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L589-L606)). Hai mutex ở đây là một, nên lần thử nào cũng hỏng.
- **Chỉ đổi loại mutex thì chưa đủ.** `busy_mutex` cũng quay vòng, vì `trylock` trả cho chủ đúng mã mà nó trả cho thread khác, là `EBUSY` (mục 4.1).
- **`checked_mutex` ném exception ngay ở lần thử đầu tiên.** `held_by_me()` tách được hai ca. Mutex tự do sau đó, vì `std::lock()` phải unlock những gì đã lock trước khi để exception đi ra ([[thread.lock.algorithm], đoạn 5](https://timsong-cpp.github.io/cppwp/n4861/thread.lock.algorithm#5)).

Exception chỉ ra lỗi, nhưng không làm chương trình đúng trở lại. `transfer()` vẫn phải xét ca hai tài khoản trùng nhau trước khi lock.

`std::condition_variable` chỉ nhận `std::unique_lock<std::mutex>` ([`condition_variable`, dòng 96](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L96)). `checked_mutex` thì đi với `std::condition_variable_any`. Lớp này gọi `unlock()` và `lock()` của chính class ([dòng 256](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L256), [dòng 272](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L272)), nên các phép kiểm vẫn có tác dụng trong lúc chờ. Chương trình dưới đây chạy một lượt chờ và báo:

<details>
<summary>Code</summary>

```cpp
// checked_mutex with std::unique_lock and std::condition_variable_any.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread cv_any.cpp -o cv_any && ./cv_any
#include <condition_variable>
#include <mutex>
#include <thread>

#include "checked_mutex.hpp"

checked_mutex mtx;
std::condition_variable_any cv;
bool waiting = false, ready = false;

int main() {
    std::thread waiter([] {
        std::unique_lock<checked_mutex> lk(mtx);
        waiting = true;
        cv.wait(lk, [] { return ready; });
        std::printf("waiter: woke up, ready %d, held_by_me() %d\n", ready, mtx.held_by_me());
    });
    // Seeing waiting == true under the mutex means wait() has released it.
    for (bool seen = false; !seen; std::this_thread::yield()) {
        std::lock_guard<checked_mutex> guard(mtx);
        seen = ready = waiting;
        if (seen) std::printf("main: the waiter is in wait(), I hold the mutex\n");
    }
    cv.notify_one();
    waiter.join();
    std::printf("main: held_by_me() %d after both sides are done\n", mtx.held_by_me());
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread cv_any.cpp -o cv_any
./cv_any
# -> main: the waiter is in wait(), I hold the mutex
# -> waiter: woke up, ready 1, held_by_me() 1
# -> main: held_by_me() 0 after both sides are done
for i in $(seq 20); do ./cv_any | md5sum; done | sort | uniq -c
# ->      20 e11d983ddd5f5e616e3719df59592db4  -
```

</details>

Waiter là chủ khi `wait()` trả về, và không ai giữ mutex sau khi hai bên xong.

### 9.2. `std::mutex` qua `native_handle()`

Code đã dùng `std::mutex` ở nhiều chỗ thì đổi được loại của chính mutex đó, không cần đổi kiểu C++. Trong libstdc++, `native_handle()` trả con trỏ tới `pthread_mutex_t` bên trong ([`std_mutex.h`, dòng 121-123](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h#L121-L123)). Chương trình dưới đây hủy mutex đó, rồi khởi tạo lại nó bằng attribute kiểm lỗi:

<details>
<summary>Code</summary>

```cpp
// Turns a std::mutex into an error-checking one through native_handle().
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread native.cpp -o native && ./native
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <system_error>
#include <thread>

// Call it before any thread uses the mutex.
void make_errorcheck(std::mutex& m) {
    pthread_mutexattr_t attr;
    if (pthread_mutex_destroy(m.native_handle()) != 0 || pthread_mutexattr_init(&attr) != 0 ||
        pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK) != 0 ||
        pthread_mutex_init(m.native_handle(), &attr) != 0)
        std::abort();
    pthread_mutexattr_destroy(&attr);
}

std::mutex mtx;
std::condition_variable cv;
bool waiting = false, ready = false;

int main() {
    auto& raw = mtx.native_handle()->__data;
    std::printf("kind before: %d\n", raw.__kind);
    make_errorcheck(mtx);
    std::printf("kind after: %d\n", raw.__kind);

    std::thread waiter([] {
        std::unique_lock<std::mutex> lk(mtx);
        waiting = true;
        cv.wait(lk, [] { return ready; });
        std::printf("condition_variable: woke up, ready %d\n", ready);
    });
    // Seeing waiting == true under the mutex means wait() has released it.
    for (bool seen = false; !seen; std::this_thread::yield()) {
        std::lock_guard<std::mutex> guard(mtx);
        seen = ready = waiting;
    }
    cv.notify_one();
    waiter.join();

    mtx.lock();
    int me = raw.__owner;
    try {
        mtx.lock();
    } catch (const std::system_error& e) {
        std::printf("second lock(): threw code %d, \"%s\"\n", e.code().value(), e.what());
    }
    std::thread([&raw, me] {
        mtx.unlock();
        std::printf("unlock() by another thread: returned, owner unchanged %d\n",
                    raw.__owner == me);
        std::printf("its pthread_mutex_unlock(): %d\n",
                    pthread_mutex_unlock(mtx.native_handle()));
        std::printf("its try_lock(): %d\n", mtx.try_lock());
    }).join();
    mtx.unlock();
    std::printf("after the owner's unlock(): owner %d, lock word %d\n", raw.__owner, raw.__lock);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread native.cpp -o native
./native
# -> kind before: 0
# -> kind after: 2
# -> condition_variable: woke up, ready 1
# -> second lock(): threw code 35, "Resource deadlock avoided"
# -> unlock() by another thread: returned, owner unchanged 1
# -> its pthread_mutex_unlock(): 1
# -> its try_lock(): 0
# -> after the owner's unlock(): owner 0, lock word 0
for i in $(seq 20); do ./native | md5sum; done | sort | uniq -c
# ->      20 d3fa75ef3f0fe4ee4a8a24b7f2a7c177  -
```

</details>

- **Lock lại thành exception.** `std::mutex::lock()` của libstdc++ vốn đã ném cho mọi mã khác `0` (mục 3.2). Trước đây nó chỉ không nhận được mã nào.
- **`std::condition_variable` vẫn dùng được.** Kiểu C++ của mutex không đổi.
- **Unlock sai thread bị chặn, nhưng không ai được báo.** `std::mutex::unlock()` trả về bình thường, vì libstdc++ bỏ qua mã trả về ([`std_mutex.h`, dòng 114-119](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h#L114-L119)). Gọi thẳng `pthread_mutex_unlock()` thì mới thấy mã 1, tức `EPERM`. Thread chính vẫn là chủ.
- **`transfer(a, a)` thì vẫn quay vòng.** Đó là điều suy ra từ source, lab không chạy ca này. `try_lock()` của libstdc++ chỉ cho biết mã có bằng `0` hay không ([dòng 107-112](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h#L107-L112)), giống `busy_mutex`.

Cách này có hai điều kiện. Phải đổi trước khi thread nào dùng mutex, vì hủy một mutex đang bị giữ là UB ([POSIX, `pthread_mutex_destroy`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutex_destroy.html)). Và nó chỉ đúng với bản cài đã thử: chuẩn C++ để ý nghĩa của `native_handle()` cho từng bản cài định nghĩa ([[thread.req.native]](https://timsong-cpp.github.io/cppwp/n4861/thread.req.native)).

### 9.3. Kiểm điều kiện đang giữ mutex

Nhiều class có những hàm đòi người gọi đang giữ mutex, thường mang tên `*_locked()` (mục 11.2 của [recursive_mutex.md](../recursive_mutex/recursive_mutex.md)). Điều kiện đó thường chỉ nằm trong tên hàm và comment. Với mutex kiểm lỗi thì hàm tự kiểm được. Chương trình dưới đây gọi `clear_jobs_locked()` ở bốn trạng thái: thread này đang giữ mutex (`mine`), chưa ai lock (`free`), vừa unlock xong (`unlocked`), và thread khác đang giữ (`other`):

<details>
<summary>Code</summary>

```cpp
// assert_held() at the top of a function that needs the mutex, called in four
// states. Three of them abort and name the function. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread queue.cpp -o queue && ./queue mine
#include <future>
#include <string>
#include <thread>
#include <vector>

#include "checked_mutex.hpp"

checked_mutex mtx;
std::vector<int> jobs{1, 2, 3};

// The caller must hold mtx.
void clear_jobs_locked() {
    mtx.assert_held();
    jobs.clear();
}

int main(int argc, char** argv) {
    std::string state = argc > 1 ? argv[1] : "mine";
    if (state == "mine" || state == "unlocked") mtx.lock();
    if (state == "unlocked") mtx.unlock();
    if (state == "other") {
        std::promise<void> locked;
        std::thread([&locked] {
            mtx.lock();
            locked.set_value();
            std::this_thread::sleep_for(std::chrono::seconds(5));
        }).detach();
        locked.get_future().wait();
    }
    clear_jobs_locked();
    std::printf("cleared, %zu jobs left\n", jobs.size());
    if (state == "mine") mtx.unlock();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread queue.cpp -o queue
ulimit -c 0; ask() { ./queue $1 2>&1 | cat; echo "$1: exit status ${PIPESTATUS[0]}"; }
for state in mine free unlocked other; do ask $state; done
# -> cleared, 0 jobs left
# -> mine: exit status 0
# -> checked_mutex: not held by the calling thread in: clear_jobs_locked
# -> free: exit status 134
# -> checked_mutex: not held by the calling thread in: clear_jobs_locked
# -> unlocked: exit status 134
# -> checked_mutex: not held by the calling thread in: clear_jobs_locked
# -> other: exit status 134
for i in $(seq 20); do for state in mine free unlocked other; do ask $state; done | md5sum; done | sort | uniq -c
# ->      20 f8365d3266e8a19ea1169c7a47ea380a  -
```

</details>

- **Chỉ `mine` được chạy tiếp.** Ba ca kia dừng trước khi dữ liệu bị đụng tới. Thông báo nêu đúng tên hàm bị gọi sai, vì tham số mặc định `__builtin_FUNCTION()` được tính ở chỗ gọi `assert_held()`.
- **`other` cho thấy phải kiểm chủ.** Mutex lúc đó đang bị giữ, nhưng bởi thread khác. Nếu chỉ kiểm "mutex có đang bị giữ không" thì ca này được cho qua.

`assert_held()` dựa vào `held_by_me()`, tức là gọi `timedlock` với hạn đã qua. glibc trả `EDEADLK` cho chủ trước khi xét hạn, còn POSIX không hứa thứ tự đó (mục 4.1). Chương trình dưới đây đọc futex word và chủ ngay trước và ngay sau mỗi lời gọi `held_by_me()`. `strace` cho thấy thêm các system call:

<details>
<summary>Code</summary>

```cpp
// held_by_me() in five states, with the futex word and the owner field read
// before and after each call. The other thread waits with sched_yield, so the
// only futex calls in the process are the ones made on the mutex. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread held.cpp -o held && ./held
#include <unistd.h>

#include <atomic>
#include <thread>

#include "checked_mutex.hpp"

checked_mutex mtx;
std::atomic<int> step{0};

// checked_mutex is standard-layout, so its address is that of its first member.
const __pthread_mutex_s& raw = reinterpret_cast<const pthread_mutex_t&>(mtx).__data;

const char* who(int tid) { return tid == 0 ? "none" : tid == gettid() ? "me" : "other"; }

void show(const char* state) {
    int lock = raw.__lock, owner = raw.__owner;
    bool mine = mtx.held_by_me();
    char line[128];
    int len = std::snprintf(line, sizeof line, "%-26s %-5s  __lock %d -> %d  __owner %s -> %s\n",
                            state, mine ? "true" : "false", lock, raw.__lock, who(owner),
                            who(raw.__owner));
    if (write(STDOUT_FILENO, line, len) != len) std::abort();
}

void wait_for(int value) {
    while (step != value) sched_yield();
}

int main() {
    std::thread other([] {
        wait_for(1);
        mtx.lock();
        step = 2;
        wait_for(3);
        mtx.unlock();
        step = 4;
    });

    show("never locked");
    mtx.lock();
    show("held by this thread");
    mtx.unlock();
    show("just unlocked");

    step = 1;
    wait_for(2);
    show("held by the other thread");
    show("same, second call");
    step = 3;
    wait_for(4);
    show("unlocked by the other");
    other.join();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread held.cpp -o held
timeout 10 ./held
# -> never locked               false  __lock 0 -> 0  __owner none -> none
# -> held by this thread        true   __lock 1 -> 1  __owner me -> me
# -> just unlocked              false  __lock 0 -> 0  __owner none -> none
# -> held by the other thread   false  __lock 1 -> 2  __owner other -> other
# -> same, second call          false  __lock 2 -> 2  __owner other -> other
# -> unlocked by the other      false  __lock 0 -> 0  __owner none -> none
for i in $(seq 20); do timeout 10 ./held | md5sum; done | sort | uniq -c
# ->      20 ac517e3be3cb3782c06418a24984969e  -
# The same run under strace: each futex call comes just before the line of its state.
strace -f -qq -e trace=futex,write -s 24 -o trace.txt ./held > held.txt; cat trace.txt
# -> 1327333 write(1, "never locked            "..., 70) = 70
# -> 1327333 write(1, "held by this thread     "..., 66) = 66
# -> 1327333 write(1, "just unlocked           "..., 70) = 70
# -> 1327333 futex(0x64df829fa060, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 2, {tv_sec=0, tv_nsec=0}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> 1327333 write(1, "held by the other thread"..., 72) = 72
# -> 1327333 futex(0x64df829fa060, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 2, {tv_sec=0, tv_nsec=0}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> 1327333 write(1, "same, second call       "..., 72) = 72
# -> 1327334 futex(0x64df829fa060, FUTEX_WAKE_PRIVATE, 1) = 0
# -> 1327333 write(1, "unlocked by the other   "..., 70) = 70
```

</details>

- **Khi thread này đang giữ, `held_by_me()` không đổi gì và không có system call.** glibc so chủ trước khi ghi bất cứ gì vào mutex ([`pthread_mutex_timedlock.c`, dòng 75-79](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c#L75-L79)).
- **Khi mutex tự do, `held_by_me()` lấy mutex rồi unlock ngay.** Trạng thái trước và sau giống nhau. Ở giữa thì mutex bị giữ trong chốc lát, nên suy ra `try_lock()` của thread khác có thể thất bại đúng lúc đó.
- **Khi thread khác đang giữ, futex word đổi từ 1 sang 2.** Số 2 nghĩa là có thể có thread đang chờ ([`futex-internal.h`, dòng 320-325](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/futex-internal.h#L320-L325)). Chủ vì vậy gọi thêm một `FUTEX_WAKE` lúc unlock, và không đánh thức ai.

Khi hàm `*_locked()` được gọi đúng, `held_by_me()` luôn trả `true`. Vì vậy ca này đáng đo nhất. Chương trình dưới đây chạy nó 100 triệu lần. `type` gọi `held_by_me()`. `atomic` là cách tự làm: ghi id của chủ vào một biến atomic rồi so. `empty` là một hàm rỗng, để trừ đi phần của vòng lặp và lời gọi hàm:

<details>
<summary>Code (cost.cpp)</summary>

```cpp
// The cost of asking "do I hold this mutex?" while the answer is yes. Each way
// is behind a noinline function, and "empty" is that call alone. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread cost.cpp -o cost && ./cost type
#include <atomic>
#include <chrono>
#include <string>
#include <thread>

#include "checked_mutex.hpp"

checked_mutex mtx;
std::atomic<std::thread::id> owner;

[[gnu::noinline]] bool empty() {
    asm volatile("");
    return true;
}
[[gnu::noinline]] bool by_atomic() {
    return owner.load(std::memory_order_relaxed) == std::this_thread::get_id();
}
[[gnu::noinline]] bool by_type() { return mtx.held_by_me(); }

int main(int argc, char** argv) {
    constexpr int calls = 100'000'000;
    std::string way = argc > 1 ? argv[1] : "type";
    auto* ask = way == "type" ? by_type : way == "atomic" ? by_atomic : empty;

    mtx.lock();
    owner = std::this_thread::get_id();
    int yes = 0;
    auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < calls; ++i) yes += ask();
    std::chrono::duration<double, std::nano> spent = std::chrono::steady_clock::now() - start;
    mtx.unlock();
    if (yes != calls) return 1;
    std::printf("%.3f\n", spent.count() / calls);
}
```

</details>

<details>
<summary>Code (cost.py)</summary>

```python
# Runs each way 30 times on CPU 6, one process at a time under the lab lock,
# and prints the median and the min-max range per call.
import statistics
import subprocess

CALLS = 100_000_000
EVENTS = "cpu_core/instructions/u,cpu_core/cycles/u"
CMD = ["flock", "/tmp/lab.lock", "taskset", "-c", "6", "perf", "stat", "-x,", "-e", EVENTS, "./cost"]

runs = {"empty": [], "atomic": [], "type": []}
for _ in range(30):
    for way, samples in runs.items():
        run = subprocess.run(CMD + [way], capture_output=True, text=True, check=True)
        counts = [int(line.split(",")[0]) / CALLS for line in run.stderr.splitlines()]
        samples.append((float(run.stdout), *counts))

print(f"{'way':<8}{'ns per call':>22}{'cycles':>22}{'instructions':>14}")
for way, samples in runs.items():
    ns, instructions, cycles = zip(*samples)
    cells = [f"{statistics.median(x):.1f} ({min(x):.1f}-{max(x):.1f})" for x in (ns, cycles)]
    print(f"{way:<8}{cells[0]:>22}{cells[1]:>22}{statistics.median(instructions):>14.1f}")
```

</details>

<details>
<summary>Code (steps.py)</summary>

```python
# gdb script: single-steps one call of each way, counts the instructions per
# function, and writes to steps.txt the ones that decide the answer in glibc:
#   gdb -q -batch -x steps.py ./cost > gdb.log 2>&1; cat steps.txt
import collections

import gdb

report = open("steps.txt", "w")

for line in ("pagination off", "debuginfod enabled off", "print inferior-events off"):
    gdb.execute("set " + line)

for way in ("atomic", "type"):
    stop = gdb.Breakpoint(f"by_{way}")
    gdb.execute(f"run {way}", to_string=True)
    stop.delete()
    top = int(gdb.parse_and_eval("$rsp"))
    count, decide = collections.Counter(), []
    while int(gdb.parse_and_eval("$rsp")) <= top:
        pc = int(gdb.parse_and_eval("$pc"))
        text = gdb.execute("x/i $pc", to_string=True).split(":\t")[1].strip()
        name = gdb.execute(f"info symbol {pc}", to_string=True).split(" ")[0].split("(")[0]
        count[name] += 1
        line = gdb.find_pc_line(pc).line
        if name == "__pthread_mutex_clocklock_common" and line in (37, 78):
            decide.append(f"  line {line}: {' '.join(text.split())}")
        gdb.execute("stepi", to_string=True)
    print(f"by_{way}: {sum(count.values())} instructions", dict(count), file=report)
    for item in decide:
        print(item, file=report)
    gdb.execute("kill", to_string=True)
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread cost.cpp -o cost
python3 -I cost.py
# -> way                ns per call                cycles  instructions
# -> empty            2.3 (1.6-4.2)         4.1 (4.0-4.4)           8.0
# -> atomic          5.3 (3.8-11.8)        9.2 (9.1-10.6)          18.0
# -> type           11.6 (8.3-25.3)      15.8 (15.4-21.4)          78.0
gdb -q -batch -x steps.py ./cost > gdb.log 2>&1; cat steps.txt
# -> by_atomic: 13 instructions {'by_atomic': 8, 'pthread_self@plt': 2, 'pthread_self': 3}
# -> by_type: 73 instructions {'by_type': 25, 'pthread_mutex_timedlock@plt': 2, 'pthread_mutex_timedlock': 5, '__pthread_mutex_clocklock_common': 41}
# ->   line 37: mov %fs:0x2d0,%ebx
# ->   line 78: cmp %ebx,0x8(%rdi)
# ->   line 78: jne 0x7ffff7bca3ae <__pthread_mutex_clocklock_common+158>
```

</details>

Bảng dưới đây trừ phần của `empty` ra khỏi hai cách kia. Mỗi số lấy từ trung vị của 30 lần chạy:

<div align="center">

| Cách kiểm | Số lệnh mỗi lần | Số chu kỳ mỗi lần |
|:---|---:|---:|
| `held_by_me()` | 78 - 8 = 70 | 15.8 - 4.1 = 11.7 |
| So id trong biến atomic | 18 - 8 = 10 | 9.2 - 4.1 = 5.1 |

</div>

- **`held_by_me()` tốn 11.7 chu kỳ, gấp 11.7 / 5.1 = 2.3 lần cách tự làm.** Cách tự làm còn phải ghi id lúc lock và xóa nó lúc unlock. Lab này không đo phần đó.
- **Chỉ ba lệnh trong số đó so chủ, và không có system call nào.** Đó là ba lệnh ở cuối Output: đọc TID từ vùng nhớ riêng của thread, so nó với `__owner`, rồi rẽ nhánh. Số 78 trong bảng gồm 73 lệnh của lời gọi hàm, do gdb đếm, và 5 lệnh của vòng lặp. Bảng trừ đi 8 lệnh của `empty` nên còn 70.
- **So bằng chu kỳ, đừng so bằng ns.** Cột ns dao động tới khoảng ba lần, vì xung nhịp và tải của máy đổi trong lúc đo.

> `held_by_me()` chỉ nên dùng để kiểm lỗi. Đừng rẽ nhánh kiểu "chưa giữ thì lock": đó là một mutex đệ quy viết bằng tay, và nó giấu đi đúng lỗi mà loại mutex này cần báo.

Clang kiểm được cùng điều kiện đó ngay lúc compile. Hàm nào mang `REQUIRES(mtx)` mà bị gọi khi chưa lock thì `-Wthread-safety` cảnh báo ([Thread Safety Analysis, `REQUIRES`](https://github.com/llvm/llvm-project/blob/llvmorg-23.1.3/clang/docs/ThreadSafetyAnalysis.md?plain=1#L198-L202)). Phân tích này xét từng hàm một, nên chỉ thấy những điều kiện đã được ghi ra ([dòng 64-65](https://github.com/llvm/llvm-project/blob/llvmorg-23.1.3/clang/docs/ThreadSafetyAnalysis.md?plain=1#L64-L65)). `ASSERT_CAPABILITY` nối hai cách lại: gắn nó vào `assert_held()` thì Clang coi như mutex đang được giữ từ sau lời gọi đó ([dòng 501-505](https://github.com/llvm/llvm-project/blob/llvmorg-23.1.3/clang/docs/ThreadSafetyAnalysis.md?plain=1#L501-L505)).

### 9.4. Chọn loại theo bản build

Một cách dùng thường gặp là mutex kiểm lỗi ở bản debug và mutex thường ở bản release. Class `app_mutex` dưới đây làm vậy, và chỉ file chứa constructor xét `NDEBUG`. Script build file đó và file chứa `main()`, mỗi file một bản debug và một bản release, rồi link đủ bốn cặp:

<details>
<summary>Code (app_mutex.hpp)</summary>

```cpp
// The header has no #ifdef: every .cpp file sees the same class.
#pragma once

#include <pthread.h>

class app_mutex {
public:
    app_mutex();
    ~app_mutex();
    app_mutex(const app_mutex&) = delete;
    app_mutex& operator=(const app_mutex&) = delete;

    void lock();
    void unlock();
    pthread_mutex_t* native_handle() { return &mtx; }

private:
    pthread_mutex_t mtx;
};
```

</details>

<details>
<summary>Code (app_mutex.cpp)</summary>

```cpp
// The only file that looks at NDEBUG. A debug build checks for misuse, a
// release build uses the normal type.
#include "app_mutex.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef NDEBUG
constexpr int type = PTHREAD_MUTEX_NORMAL;
#else
constexpr int type = PTHREAD_MUTEX_ERRORCHECK;
#endif

static void require(int code, const char* call) {
    if (code == 0) return;
    std::fprintf(stderr, "app_mutex: %s: %s\n", call, std::strerror(code));
    std::abort();
}

app_mutex::app_mutex() {
    pthread_mutexattr_t attr;
    require(pthread_mutexattr_init(&attr), "mutexattr_init");
    require(pthread_mutexattr_settype(&attr, type), "settype");
    require(pthread_mutex_init(&mtx, &attr), "init");
    require(pthread_mutexattr_destroy(&attr), "mutexattr_destroy");
}

app_mutex::~app_mutex() { require(pthread_mutex_destroy(&mtx), "destroy"); }
void app_mutex::lock() { require(pthread_mutex_lock(&mtx), "lock"); }
void app_mutex::unlock() { require(pthread_mutex_unlock(&mtx), "unlock"); }
```

</details>

<details>
<summary>Code (app.cpp)</summary>

```cpp
// Prints the flag this file was built with, and the type the mutex really has.
#include <cstdio>

#include "app_mutex.hpp"

#ifdef NDEBUG
constexpr const char* build = "release";
#else
constexpr const char* build = "debug";
#endif

int main() {
    app_mutex mtx;
    mtx.lock();
    int kind = mtx.native_handle()->__data.__kind;
    mtx.unlock();
    std::printf("app.cpp %-7s  __kind %3d  type %s\n", build, kind,
                (kind & 3) == PTHREAD_MUTEX_ERRORCHECK ? "ERRORCHECK" : "NORMAL");
}
```

</details>

<details>
<summary>Code (combos.sh)</summary>

```bash
# Builds each .cpp file with and without -DNDEBUG, then links the four pairs.
flags="-std=c++17 -O2 -Wall -Wextra -pthread"
for file in app app_mutex; do
    g++ $flags -c $file.cpp -o ${file}_debug.o
    g++ $flags -DNDEBUG -c $file.cpp -o ${file}_release.o
done
for lib in debug release; do
    for app in debug release; do
        g++ -pthread app_$app.o app_mutex_$lib.o -o pair
        printf 'app_mutex.cpp %-7s  ' $lib
        ./pair
    done
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash combos.sh
# -> app_mutex.cpp debug    app.cpp debug    __kind   2  type ERRORCHECK
# -> app_mutex.cpp debug    app.cpp release  __kind   2  type ERRORCHECK
# -> app_mutex.cpp release  app.cpp debug    __kind 512  type NORMAL
# -> app_mutex.cpp release  app.cpp release  __kind 512  type NORMAL
for i in $(seq 20); do bash combos.sh | md5sum; done | sort | uniq -c
# ->      20 029fde2ad518a174747d9dab365eaaf4  -
```

</details>

- **Loại mutex chỉ theo cờ build của file chứa constructor.** `__kind` là 2 ở bản debug và 512 ở bản release, dù file chứa `main()` build theo cờ nào. 512 cũng là mutex thường (mục 3.1).
- **Đừng đặt `#ifdef NDEBUG` vào header.** Hai file `.cpp` build khác cờ khi đó thấy hai định nghĩa khác nhau của cùng một class hay một hàm inline. Quy tắc một định nghĩa (one-definition rule, ODR) của C++ cấm điều đó: mọi định nghĩa phải gồm cùng một chuỗi token ([[basic.def.odr], đoạn 13](https://timsong-cpp.github.io/cppwp/n4861/basic.def.odr#13)). Với code không dùng module, compiler và linker không bắt buộc phải báo ([đoạn 15](https://timsong-cpp.github.io/cppwp/n4861/basic.def.odr#15)).

Hai dự án mã nguồn mở đi theo hai hướng:

- **Chromium đổi loại mutex.** `base::Lock` đặt `PTHREAD_MUTEX_ERRORCHECK` khi không có `NDEBUG` ([`lock_impl_posix.cc`, dòng 122](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/synchronization/lock_impl_posix.cc#122)), và kiểm mã trả về của lock bằng `DCHECK` ([dòng 145](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/synchronization/lock_impl_posix.cc#145)). Riêng `AssertAcquired()` thì dùng một trường tự ghi, `owning_thread_ref_` ([`lock.cc`, dòng 111](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/synchronization/lock.cc#111)).
- **MariaDB tự ghi chủ, kèm vị trí của lần lock.** `safe_mutex` so thread gọi với thread đã lưu, và in vị trí của cả hai lần lock ([`thr_mutex.c`, dòng 247-264](https://github.com/MariaDB/server/blob/mariadb-10.11.6/mysys/thr_mutex.c#L247-L264), [299-310](https://github.com/MariaDB/server/blob/mariadb-10.11.6/mysys/thr_mutex.c#L299-L310)). Đó là cách ở mục 5.1. Nó chỉ có trong bản Debug ([`CMakeLists.txt`, dòng 312-318](https://github.com/MariaDB/server/blob/mariadb-10.11.6/CMakeLists.txt#L312-L318)).

Bản release của `app_mutex` không còn phép kiểm nào: lock lại thì treo. Mục 11 đo cái giá nếu giữ loại kiểm lỗi ở cả bản release.

## 10. Kiểm lỗi cho chương trình có sẵn

Một chương trình đã build xong cũng dùng được mutex kiểm lỗi, không cần sửa hay build lại. Hai điều làm được việc đó:

- **Dynamic linker cho chen một thư viện vào giữa.** Thư viện nêu trong `LD_PRELOAD` được nạp trước mọi thư viện khác, nên hàm của nó che hàm cùng tên của glibc ([`ld.so(8)`](https://manpages.ubuntu.com/manpages/jammy/en/man8/ld.so.8.html)).
- **glibc đọc lại `__kind` ở mỗi lời gọi.** Đổi trường này từ 0 sang 2 thì mutex thường thành mutex kiểm lỗi.

### 10.1. Thư viện chặn lời gọi

Thư viện dưới đây chặn năm hàm: `pthread_mutex_lock()`, `pthread_mutex_unlock()`, và ba hàm chờ `pthread_cond_wait()`, `pthread_cond_timedwait()`, `pthread_cond_clockwait()`. Mỗi hàm đổi mutex thường thành mutex kiểm lỗi, rồi gọi hàm thật của glibc. Thư viện tìm hàm thật bằng `dlvsym()`, hàm nhận cả tên lẫn phiên bản của symbol. Gặp `EDEADLK` hay `EPERM`, thư viện in mã lỗi, chủ của mutex và stack, rồi gọi `abort()`.

Chương trình đi kèm dùng sai `std::mutex` theo năm cách. Output chạy bốn cách, mỗi cách một lần không có thư viện và một lần có. Cách thứ năm, `last`, được chạy riêng ở dưới. `addr2line` đổi địa chỉ trong báo lỗi ra tên hàm và số dòng:

<details>
<summary>Code (checklock.cpp)</summary>

```cpp
// LD_PRELOAD library: turns NORMAL mutexes into ERRORCHECK ones, and stops the program at the first EDEADLK or EPERM.
// Build and use:
//   g++ -std=c++17 -O2 -Wall -Wextra -fno-exceptions -shared -fPIC checklock.cpp -o checklock.so
//   LD_PRELOAD=./checklock.so ./program
#include <dlfcn.h>
#include <execinfo.h>
#include <fcntl.h>
#include <link.h>
#include <pthread.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

namespace {

using mutex_fn = int (*)(pthread_mutex_t*);
using wait_fn = int (*)(pthread_cond_t*, pthread_mutex_t*);
using timedwait_fn = int (*)(pthread_cond_t*, pthread_mutex_t*, const timespec*);
using clockwait_fn = int (*)(pthread_cond_t*, pthread_mutex_t*, clockid_t, const timespec*);

std::atomic<long> switches{0};
std::atomic<long> locks{0};
int log_fd = 2;

// Some programs close stderr before they exit, so the library writes to its own copy.
[[gnu::constructor]] void copy_stderr() {
    log_fd = fcntl(2, F_DUPFD_CLOEXEC, 100);
}

// A plain dlsym(RTLD_NEXT) can return an old version of a symbol, so the version is explicit.
template <class F>
F next(std::atomic<F>& slot, const char* name, const char* version) {
    F f = slot.load(std::memory_order_relaxed);
    if (f == nullptr) {
        f = reinterpret_cast<F>(dlvsym(RTLD_NEXT, name, version));
        slot.store(f, std::memory_order_relaxed);
    }
    return f;
}

// Leaves recursive, adaptive, robust, PI, priority-protected and process-shared mutexes alone.
void use_errorcheck(pthread_mutex_t* m) {
    constexpr int elision_flags = 256 | 512;
    int kind = __atomic_load_n(&m->__data.__kind, __ATOMIC_RELAXED);
    if ((kind & ~elision_flags) != PTHREAD_MUTEX_NORMAL) return;
    if (__atomic_compare_exchange_n(&m->__data.__kind, &kind, PTHREAD_MUTEX_ERRORCHECK, false, __ATOMIC_RELAXED,
                                    __ATOMIC_RELAXED))
        ++switches;
}

[[gnu::noinline]] int check(int rc, const char* call, pthread_mutex_t* m) {
    if (rc != EDEADLK && rc != EPERM) return rc;
    dprintf(log_fd, "checklock: %s returned %s\n", call, strerrorname_np(rc));
    dprintf(log_fd, "  thread %d, mutex %p, __owner %d\n", gettid(), static_cast<void*>(m),
            __atomic_load_n(&m->__data.__owner, __ATOMIC_RELAXED));
    void* pc[32];
    int n = backtrace(pc, 32);
    for (int i = 0; i < n; ++i) {
        // A return address is one past the call, so step back to land on the line of the call.
        char* at = static_cast<char*>(pc[i]) - 1;
        Dl_info info;
        link_map* map = nullptr;
        if (dladdr1(at, &info, reinterpret_cast<void**>(&map), RTLD_DL_LINKMAP) == 0) continue;
        const char* slash = strrchr(info.dli_fname, '/');
        dprintf(log_fd, "  %s+0x%lx\n", slash ? slash + 1 : info.dli_fname,
                reinterpret_cast<ElfW(Addr)>(at) - map->l_addr);
    }
    abort();
}

[[gnu::destructor]] void print_totals() {
    dprintf(log_fd, "checklock: %ld type switches, %ld pthread_mutex_lock calls\n", switches.load(), locks.load());
}

}  // namespace

extern "C" int pthread_mutex_lock(pthread_mutex_t* m) noexcept {
    static std::atomic<mutex_fn> slot{nullptr};
    use_errorcheck(m);
    locks.fetch_add(1, std::memory_order_relaxed);
    return check(next(slot, "pthread_mutex_lock", "GLIBC_2.2.5")(m), "pthread_mutex_lock", m);
}

extern "C" int pthread_mutex_unlock(pthread_mutex_t* m) noexcept {
    static std::atomic<mutex_fn> slot{nullptr};
    use_errorcheck(m);
    return check(next(slot, "pthread_mutex_unlock", "GLIBC_2.2.5")(m), "pthread_mutex_unlock", m);
}

extern "C" int pthread_cond_wait(pthread_cond_t* c, pthread_mutex_t* m) {
    static std::atomic<wait_fn> slot{nullptr};
    use_errorcheck(m);
    return check(next(slot, "pthread_cond_wait", "GLIBC_2.3.2")(c, m), "pthread_cond_wait", m);
}

extern "C" int pthread_cond_timedwait(pthread_cond_t* c, pthread_mutex_t* m, const timespec* t) {
    static std::atomic<timedwait_fn> slot{nullptr};
    use_errorcheck(m);
    return check(next(slot, "pthread_cond_timedwait", "GLIBC_2.3.2")(c, m, t), "pthread_cond_timedwait", m);
}

// std::condition_variable::wait_for() ends up here.
extern "C" int pthread_cond_clockwait(pthread_cond_t* c, pthread_mutex_t* m, clockid_t clock, const timespec* t) {
    static std::atomic<clockwait_fn> slot{nullptr};
    use_errorcheck(m);
    return check(next(slot, "pthread_cond_clockwait", "GLIBC_2.34")(c, m, clock, t), "pthread_cond_clockwait", m);
}
```

</details>

<details>
<summary>Code (buggy.cpp)</summary>

```cpp
// Misuses of std::mutex that libstdc++ does not report. Build and run:
//   g++ -std=c++17 -O2 -g -Wall -Wextra -pthread buggy.cpp -o buggy
//   ./buggy nested | other | last | wait | wait_for
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

struct account {
    std::mutex m;
    std::condition_variable paid;
    long cents = 0;

    long balance() {
        std::lock_guard<std::mutex> hold(m);
        return cents;
    }

    void deposit(long n) {
        std::lock_guard<std::mutex> hold(m);
        cents += n;
        printf("balance: %ld cents\n", balance());
    }

    void wait_paid() {
        std::unique_lock<std::mutex> hold(m);
        hold.unlock();
        while (cents == 0) paid.wait(hold);
    }

    void wait_paid_for(std::chrono::seconds limit) {
        std::unique_lock<std::mutex> hold(m);
        hold.unlock();
        while (cents == 0) paid.wait_for(hold, limit);
    }
};

void settle(account& a) {
    a.cents = 500;
    a.m.unlock();
    puts("settled");
}

void settle_last(account& a) {
    a.cents = 500;
    a.m.unlock();
}

int main(int, char** argv) {
    account a;
    if (strcmp(argv[1], "nested") == 0) {
        a.deposit(500);
    } else if (strcmp(argv[1], "other") == 0) {
        a.m.lock();
        std::thread(settle, std::ref(a)).join();
    } else if (strcmp(argv[1], "last") == 0) {
        a.m.lock();
        std::thread(settle_last, std::ref(a)).join();
    } else {
        std::thread payer([&a] {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            std::lock_guard<std::mutex> hold(a.m);
            a.cents = 500;
            a.paid.notify_one();
        });
        if (strcmp(argv[1], "wait") == 0) a.wait_paid();
        else a.wait_paid_for(std::chrono::seconds(1));
        payer.join();
    }
    puts("finished");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -fno-exceptions -shared -fPIC checklock.cpp -o checklock.so
g++ -std=c++17 -O2 -Wall -Wextra -g -pthread buggy.cpp -o buggy
timeout 2 ./buggy nested; echo "exit status $?"
# -> exit status 124
LD_PRELOAD=./checklock.so ./buggy nested 2>&1 | tee nested.txt; echo "exit status ${PIPESTATUS[0]}"
# -> checklock: pthread_mutex_lock returned EDEADLK
# ->   thread 1900711, mutex 0x7ffd450bf540, __owner 1900711
# ->   checklock.so+0x1373
# ->   buggy+0x14c8
# ->   libc.so.6+0x29d8f
# ->   libc.so.6+0x29e3f
# ->   buggy+0x1614
# -> exit status 134
sed -n 's/^  buggy+//p' nested.txt | xargs addr2line -s -f -C -e buggy
# -> main
# -> gthr-default.h:749
# -> _start
# -> ??:?
sed -n 's/^  buggy+//p' nested.txt | xargs addr2line -s -f -C -i -p -e buggy
# -> main at gthr-default.h:749
# ->  (inlined by) std::mutex::lock() at std_mutex.h:100
# ->  (inlined by) std::lock_guard<std::mutex>::lock_guard(std::mutex&) at std_mutex.h:229
# ->  (inlined by) account::balance() at buggy.cpp:17
# ->  (inlined by) account::deposit(long) at buggy.cpp:24
# ->  (inlined by) main at buggy.cpp:54
# -> _start at ??:?
timeout 2 ./buggy other; echo "exit status $?"
# -> settled
# -> finished
# -> exit status 0
LD_PRELOAD=./checklock.so ./buggy other 2>&1 | tee other.txt; echo "exit status ${PIPESTATUS[0]}"
# -> checklock: pthread_mutex_unlock returned EPERM
# ->   thread 1900733, mutex 0x7ffdff0bbca0, __owner 1900731
# ->   checklock.so+0x1373
# ->   buggy+0x16f4
# ->   libstdc++.so.6+0xdc282
# ->   libc.so.6+0x949e2
# ->   libc.so.6+0x12675f
# -> exit status 134
sed -n 's/^  buggy+//p' other.txt | xargs addr2line -s -f -C -i -p -e buggy
# -> settle(account&) at gthr-default.h:779
# ->  (inlined by) std::mutex::unlock() at std_mutex.h:118
# ->  (inlined by) settle(account&) at buggy.cpp:42
timeout 2 ./buggy wait; echo "exit status $?"
# -> finished
# -> exit status 0
LD_PRELOAD=./checklock.so ./buggy wait 2>&1 | tee wait.txt; echo "exit status ${PIPESTATUS[0]}"
# -> checklock: pthread_cond_wait returned EPERM
# ->   thread 1900758, mutex 0x7ffc30d17ba0, __owner 0
# ->   checklock.so+0x1373
# ->   buggy+0x195a
# ->   buggy+0x158a
# ->   libc.so.6+0x29d8f
# ->   libc.so.6+0x29e3f
# ->   buggy+0x1614
# -> exit status 134
sed -n 's/^  buggy+//p' wait.txt | xargs addr2line -s -f -C -i -p -e buggy
# -> account::wait_paid() at buggy.cpp:30 (discriminator 2)
# -> main at buggy.cpp:68 (discriminator 1)
# -> _start at ??:?
timeout 2 ./buggy wait_for; echo "exit status $?"
# -> finished
# -> exit status 0
LD_PRELOAD=./checklock.so ./buggy wait_for 2>&1 | tee wait_for.txt; echo "exit status ${PIPESTATUS[0]}"
# -> checklock: pthread_cond_clockwait returned EPERM
# ->   thread 1900773, mutex 0x7ffe984dba70, __owner 0
# ->   checklock.so+0x1373
# ->   buggy+0x1a52
# ->   buggy+0x1569
# ->   libc.so.6+0x29d8f
# ->   libc.so.6+0x29e3f
# ->   buggy+0x1614
# -> exit status 134
sed -n 's/^  buggy+//p' wait_for.txt | xargs addr2line -s -f -C -i -p -e buggy | grep buggy.cpp
# ->  (inlined by) account::wait_paid_for(std::chrono::duration<long, std::ratio<1l, 1l> >) at buggy.cpp:36 (discriminator 2)
# -> main at buggy.cpp:69
# Twenty runs of each case, without the line that has the thread id and the address:
for mode in nested other wait wait_for; do
  echo "$mode: $(for i in $(seq 20); do (env LD_PRELOAD=./checklock.so ./buggy $mode 2>&1 | grep -v thread | md5sum) & done | sort | uniq -c)"
done
# -> nested:      20 0988c51e69b667127ff54005159eda35  -
# -> other:      20 751562fee3525788b6e9da825de8190a  -
# -> wait:      20 7b80d0dc1ec6922619cadd4529593d79  -
# -> wait_for:      20 446e19ca08dc51a05edd4c160080908c  -
```

</details>

Bảng dưới đây so hai lần chạy của từng cách:

<div align="center">

| Cách dùng sai | Không có thư viện | Có thư viện |
|:---|:---|:---|
| `nested`: `deposit()` gọi `balance()`, cả hai cùng lock | Treo, `timeout` dừng nó | `EDEADLK`, stack có `balance()` ở dòng 17 và `deposit()` ở dòng 24 |
| `other`: thread khác unlock | Chạy hết, trả 0 | `EPERM`, stack có `settle()` ở dòng 42 |
| `wait`: chờ condition variable sau khi đã unlock | Chạy hết, trả 0 | `EPERM`, stack có `wait_paid()` ở dòng 30 |
| `wait_for`: chờ có hạn sau khi đã unlock | Chạy hết, trả 0 | `EPERM`, stack có `wait_paid_for()` ở dòng 36 |

</div>

- **Ba trong bốn lỗi không để lại dấu vết gì khi thiếu thư viện.** Chương trình chạy hết và trả 0. libstdc++ nhận được mã trả về của unlock rồi bỏ qua (mục 9.2). Thư viện đứng giữa libstdc++ và glibc nên thấy mã đó.
- **Cả ba hàm chờ phải được chặn riêng.** Chúng unlock mutex bằng một hàm nội bộ của glibc ([`pthread_cond_wait.c`, dòng 419](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L419)), nên bản `pthread_mutex_unlock()` của thư viện không thấy lần unlock đó.
- **Thiếu một hàm chờ thì `EPERM` của nó biến mất.** libstdc++ 11 gọi `pthread_cond_clockwait()` cho `wait_for()`, và bỏ qua mã trả về của nó ([`std_mutex.h`, dòng 165-172](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h#L165-L172)). Thư viện đã đổi loại mutex thì phải chặn đủ các hàm chờ.

Báo lỗi có thể thiếu tên của hàm gọi. Khi unlock là việc cuối cùng của một hàm, GCC dịch nó thành `jmp` thay cho `call`, nên hàm đó không còn trên stack. `last` là ca như vậy:

<details>
<summary>Output</summary>

```bash
timeout 2 ./buggy last; echo "exit status $?"
# -> finished
# -> exit status 0
LD_PRELOAD=./checklock.so ./buggy last 2>&1 | tee last.txt; echo "exit status ${PIPESTATUS[0]}"
# -> checklock: pthread_mutex_unlock returned EPERM
# ->   thread 1901255, mutex 0x7ffc57a3fa80, __owner 1901253
# ->   checklock.so+0x1373
# ->   libstdc++.so.6+0xdc282
# ->   libc.so.6+0x949e2
# ->   libc.so.6+0x12675f
# -> exit status 134
objdump -dC --no-show-raw-insn buggy | grep -A3 '<settle_last(account&)>:'
# -> 0000000000001710 <settle_last(account&)>:
# ->     1710:	endbr64
# ->     1714:	movq   $0x1f4,0x58(%rdi)
# ->     171c:	jmp    1230 <pthread_mutex_unlock@plt>
# The same case, compiled without tail calls:
g++ -std=c++17 -O2 -Wall -Wextra -g -pthread -fno-optimize-sibling-calls buggy.cpp -o buggy_calls
LD_PRELOAD=./checklock.so ./buggy_calls last 2>&1 | sed -n 's/^  buggy_calls+//p' | xargs addr2line -s -f -C -i -p -e buggy_calls | grep buggy.cpp
# ->  (inlined by) settle_last(account&) at buggy.cpp:48
# A program that is not position independent:
g++ -std=c++17 -O2 -Wall -Wextra -g -pthread -no-pie buggy.cpp -o buggy_fixed
LD_PRELOAD=./checklock.so ./buggy_fixed other 2>&1 | tee fixed.txt | grep buggy_fixed; sed -n 's/^  buggy_fixed+//p' fixed.txt | xargs addr2line -s -f -C -i -p -e buggy_fixed
# ->   buggy_fixed+0x4016e4
# -> settle(account&) at gthr-default.h:779
# ->  (inlined by) std::mutex::unlock() at std_mutex.h:118
# ->  (inlined by) settle(account&) at buggy.cpp:42
for i in $(seq 20); do LD_PRELOAD=./checklock.so ./buggy last 2>&1 | grep -v thread | md5sum; done | sort | uniq -c
# ->      20 ec4e7bc1ca0ca09c47698996c74910f3  -
```

</details>

Mã lỗi, thread và chủ vẫn đúng, chỉ không có frame nào của `buggy`. Build với `-fno-optimize-sibling-calls` thì `settle_last()` hiện lại.

Thư viện gọi `dlvsym()` mà không gọi `dlsym()`, vì glibc 2.35 trên x86-64 có hai bản `pthread_cond_wait()`. Chương trình dưới đây tìm hàm đó theo cả hai cách, rồi dùng nó trong một lượt chờ và báo không có lỗi nào:

<details>
<summary>Code</summary>

```cpp
// Two ways to look up pthread_cond_wait, tried on a program without a bug:
// one thread waits, the main thread signals it 200 ms later. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread version.cpp -o version
//   ./version dlvsym | ./version dlsym
#include <dlfcn.h>
#include <pthread.h>
#include <unistd.h>

#include <cstdio>
#include <string>

using wait_fn = int (*)(pthread_cond_t*, pthread_mutex_t*);

pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
bool ready = false;
wait_fn wait_for;

void* waiter(void*) {
    pthread_mutex_lock(&mtx);
    while (!ready) wait_for(&cond, &mtx);
    pthread_mutex_unlock(&mtx);
    puts("woken");
    return nullptr;
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    void* found = std::string(argv[1]) == "dlsym" ? dlsym(RTLD_NEXT, "pthread_cond_wait")
                                                  : dlvsym(RTLD_NEXT, "pthread_cond_wait", "GLIBC_2.3.2");
    wait_for = reinterpret_cast<wait_fn>(found);
    Dl_info info;
    dladdr(found, &info);
    printf("%s: libc.so.6+0x%lx\n", argv[1], static_cast<char*>(found) - static_cast<char*>(info.dli_fbase));
    fflush(stdout);

    pthread_t t;
    pthread_create(&t, nullptr, waiter, nullptr);
    usleep(200000);
    pthread_mutex_lock(&mtx);
    ready = true;
    pthread_cond_signal(&cond);
    pthread_mutex_unlock(&mtx);
    pthread_join(t, nullptr);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread version.cpp -o version
timeout 2 ./version dlvsym; echo "exit status $?"
# -> dlvsym: libc.so.6+0x93750
# -> woken
# -> exit status 0
timeout 2 ./version dlsym; echo "exit status $?"
# -> dlsym: libc.so.6+0x91ea0
# -> exit status 124
objdump -T /lib/x86_64-linux-gnu/libc.so.6 | grep ' pthread_cond_wait$'
# -> 0000000000093750 g    DF .text	000000000000042a  GLIBC_2.3.2 pthread_cond_wait
# -> 0000000000091ea0 g    DF .text	000000000000006f (GLIBC_2.2.5) pthread_cond_wait
# Twenty runs of each way, five at a time:
for way in dlvsym dlsym; do echo "$way: $(seq 20 | xargs -P 5 -I{} sh -c "timeout 2 ./version $way > /dev/null; echo exit \$?" | sort | uniq -c)"; done
# -> dlvsym:      20 exit 0
# -> dlsym:      20 exit 124
```

</details>

- **`dlsym()` trả về bản cũ.** Địa chỉ `0x91ea0` là của bản `GLIBC_2.2.5`. `dlvsym()` thì trả về đúng bản `GLIBC_2.3.2`, ở `0x93750`.
- **Với bản cũ, thread không được đánh thức, ở cả 20 lần chạy.** Bản này coi 8 byte đầu của object là con trỏ tới một condition variable khác, do nó tự cấp phát ([`old_pthread_cond_wait.c`, dòng 26-43](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/old_pthread_cond_wait.c#L26-L43)). Thread ngủ trên object đó, còn `pthread_cond_signal()` của chương trình signal vào object ban đầu.

### 10.2. Đổi loại khi mutex đang bị giữ

Thư viện chỉ thấy mutex khi có thread gọi một trong năm hàm trên. Lúc đó mutex có thể đang bị một thread khác giữ. Đổi loại vào lúc ấy vẫn đúng với glibc 2.35, vì ba điều đọc được trong source:

- **Mutex thường cũng ghi chủ.** Sau phép so chủ, nhánh của mutex kiểm lỗi nhảy vào đúng đoạn lock của mutex thường, và cả hai cùng ghi `__owner` ([`pthread_mutex_lock.c`, dòng 157-170](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L157-L170)).
- **Futex word có cùng ý nghĩa ở hai loại.** Unlock của mutex kiểm lỗi cũng quay về đoạn của mutex thường ([`pthread_mutex_unlock.c`, dòng 96-103](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L96-L103)).
- **glibc cũng đổi `__kind` khi mutex đang được dùng.** Nó làm vậy để bật lock elision, ngay trong các hàm lock ([`struct_mutex.h`, dòng 53-57](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/bits/struct_mutex.h#L53-L57)).

Chương trình dưới đây dựng đúng ca đó. T lấy mutex bằng `pthread_mutex_timedlock()`, hàm mà thư viện không chặn. Sau đó U gọi vào thư viện, để lock hoặc để unlock:

<details>
<summary>Code (held.cpp)</summary>

```cpp
// The library changes the type of a mutex while a thread holds it and another thread waits for it. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread held.cpp -o held
//   LD_PRELOAD=./checklock.so ./held lock      (or: unlock)
#include <pthread.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <ctime>
#include <thread>

pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;

void show(const char* when) {
    printf("%-26s __kind %d, __lock %d, held by T: %s\n", when, m.__data.__kind, m.__data.__lock,
           m.__data.__owner == getpid() ? "yes" : "no");
    fflush(stdout);
}

int main(int, char** argv) {
    timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    // The library has no hook for timedlock, so T gets the mutex while its type is still NORMAL.
    pthread_mutex_timedlock(&m, &now);
    show("T locked:");
    int u_rc = 0;
    std::thread u([argv, &u_rc] {
        if (strcmp(argv[1], "lock") == 0) pthread_mutex_lock(&m);
        u_rc = pthread_mutex_unlock(&m);
    });
    usleep(200000);
    show("U called the library:");
    int rc = pthread_mutex_unlock(&m);
    u.join();
    printf("unlock returned %d to T, %d to U\n", rc, u_rc);
    show("both threads are done:");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread held.cpp -o held
./held lock
# -> T locked:                  __kind 0, __lock 1, held by T: yes
# -> U called the library:      __kind 0, __lock 2, held by T: yes
# -> unlock returned 0 to T, 0 to U
# -> both threads are done:     __kind 0, __lock 0, held by T: no
LD_PRELOAD=./checklock.so ./held lock
# -> T locked:                  __kind 0, __lock 1, held by T: yes
# -> U called the library:      __kind 2, __lock 2, held by T: yes
# -> unlock returned 0 to T, 0 to U
# -> both threads are done:     __kind 2, __lock 0, held by T: no
# -> checklock: 1 type switches, 1 pthread_mutex_lock calls
./held unlock
# -> T locked:                  __kind 0, __lock 1, held by T: yes
# -> U called the library:      __kind 0, __lock 0, held by T: no
# -> unlock returned 0 to T, 0 to U
# -> both threads are done:     __kind 0, __lock 0, held by T: no
LD_PRELOAD=./checklock.so ./held unlock 2>&1 | cat
# -> T locked:                  __kind 0, __lock 1, held by T: yes
# -> checklock: pthread_mutex_unlock returned EPERM
# ->   thread 1901507, mutex 0x622f10ab0040, __owner 1901505
# ->   checklock.so+0x1373
# ->   held+0x1547
# ->   libstdc++.so.6+0xdc282
# ->   libc.so.6+0x949e2
# ->   libc.so.6+0x12675f
for mode in lock unlock; do
  echo "$mode: $(for i in $(seq 20); do LD_PRELOAD=./checklock.so ./held $mode 2>&1 | grep -v thread | md5sum; done | sort | uniq -c)"
done
# -> lock:      20 d098d6f3abfafd5add5fd91c5fb9b0ee  -
# -> unlock:      20 ef61f0f7c8a3c3ee455b25fc10e4d416  -
```

</details>

- **`lock`: loại đổi từ 0 sang 2 trong lúc T giữ mutex và U chờ.** T vẫn là chủ. T unlock được `0`, rồi U lấy được mutex.
- **`unlock`: lời gọi vừa đổi loại cũng là lời gọi bị bắt lỗi.** `__owner` trong báo lỗi là T. Không có thư viện thì lần unlock đó trả `0`, và mutex thành tự do trong lúc T tưởng mình còn giữ.

POSIX không có hàm nào đổi loại của một mutex đã khởi tạo, và `__kind` là trường riêng của glibc. Vì vậy kết luận này chỉ đúng với bản glibc đã đọc và đã chạy. Nó cũng có một ngoại lệ: mutex đang được giữ bằng lock elision thì không ghi chủ ([`pthread_mutex_lock.c`, dòng 97-106](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L97-L106)). Đổi loại lúc đó sẽ làm lần unlock đúng bị báo `EPERM`.

### 10.3. Chạy thử trên năm chương trình

Công cụ kiểm lỗi chỉ dùng được khi nó không báo nhầm. Script dưới đây kiểm điều đó trên năm chương trình nhiều thread. `xz`, `zstd`, `pigz` và Python là gói của Ubuntu, còn Node.js là gói của NodeSource. Mỗi chương trình chạy một lần không có thư viện, rồi 20 lần có. Script so stdout, mã thoát và số báo lỗi:

<details>
<summary>Code (threads.py)</summary>

```python
# Four threads take blocks from a queue and hash them. Run: python3 threads.py FILE
import hashlib
import queue
import sys
import threading

blocks = queue.Queue()
digests = {}
lock = threading.Lock()


def worker():
    while (item := blocks.get()) is not None:
        number, data = item
        digest = hashlib.sha256(data).hexdigest()
        with lock:
            digests[number] = digest


threads = [threading.Thread(target=worker) for _ in range(4)]
for t in threads:
    t.start()
with open(sys.argv[1], "rb") as f:
    number = 0
    while data := f.read(64 * 1024):
        blocks.put((number, data))
        number += 1
for t in threads:
    blocks.put(None)
for t in threads:
    t.join()
for number in sorted(digests):
    print(number, digests[number])
```

</details>

<details>
<summary>Code (control.py)</summary>

```python
# Runs five threaded programs without the library, then 20 times with it, and compares their output. Run: python3 control.py
import os
import random
import re
import subprocess

RUNS = 20
# Eight password hashes on the thread pool of node.
NODE = """
const crypto = require("crypto"), out = [];
for (let i = 0; i < 8; ++i)
    crypto.pbkdf2("password", "salt" + i, 100000, 32, "sha256", (err, key) => { out[i] = key.toString("hex"); });
process.on("exit", () => console.log(out.join("\\n")));
"""
COMMANDS = [command.split() for command in (
    "xz -T4 -1 --block-size=1MiB -c input.txt",
    "zstd -q -T4 -B1M -c input.txt",
    "pigz -p4 -n -c input.txt",
    "python3 threads.py input.txt",
)] + [["node", "-e", NODE]]

rnd = random.Random(1)
with open("input.txt", "w") as f:
    for i in range(500000):
        f.write(f"{i} {rnd.getrandbits(64):x} request served in {rnd.randrange(900)} ms\n")
print(f"input.txt: {os.path.getsize('input.txt') / 2**20:.1f} MiB, {RUNS} runs with the library")


def span(values):
    low, high = min(values), max(values)
    return str(low) if low == high else f"{low}-{high}"


print(f"{'program':8} {'same output':>11} {'exit 0':>6} {'reports':>7} {'type switches':>14} {'lock calls':>14}")
for args in COMMANDS:
    plain = subprocess.run(args, capture_output=True, check=True).stdout
    assert plain
    same = clean = reports = 0
    switches, locks = [], []
    for _ in range(RUNS):
        r = subprocess.run(args, capture_output=True, env={**os.environ, "LD_PRELOAD": "./checklock.so"})
        text = r.stderr.decode()
        same += r.stdout == plain
        clean += r.returncode == 0
        reports += text.count("returned E")
        for a, b in re.findall(r"checklock: (\d+) type switches, (\d+) pthread_mutex_lock calls", text):
            switches.append(int(a))
            locks.append(int(b))
    assert len(locks) == RUNS
    print(f"{args[0]:8} {same:>8}/{RUNS} {clean:>3}/{RUNS} {reports:>7} {span(switches):>14} {span(locks):>14}")
```

</details>

<details>
<summary>Output</summary>

```bash
xz --version | head -1; zstd --version | grep -o 'v[0-9.]*'; pigz --version 2>&1; python3 --version; node --version
# -> xz (XZ Utils) 5.2.5
# -> v1.4.8
# -> pigz 2.6
# -> Python 3.10.12
# -> v22.24.0
python3 control.py
# -> input.txt: 23.2 MiB, 20 runs with the library
# -> program  same output exit 0 reports  type switches     lock calls
# -> xz             20/20  20/20       0              5      7747-7853
# -> zstd           20/20  20/20       0             13        759-792
# -> pigz           20/20  20/20       0        210-213      3353-3356
# -> python3        20/20  20/20       0              2      5756-6503
# -> node           20/20  20/20       0             91      2712-2723
strace -e trace=close xz -T4 -1 -c input.txt 2>&1 > /dev/null | grep -a 'close(2)'
# -> close(2)                                = 0
```

</details>

- **Không có báo lỗi nào trong 100 lần chạy.** Stdout giống từng byte với lần chạy không có thư viện, và mã thoát là 0.
- **Thư viện thật sự đứng giữa các lời gọi.** Cột `lock calls` cho thấy hàng trăm tới hàng nghìn lời gọi `pthread_mutex_lock()` mỗi lần chạy, và cột `type switches` là số lần nó đổi loại.
- **`xz` đóng stderr trước khi kết thúc.** Dòng `strace` cho thấy điều đó. Vì vậy thư viện ghi báo lỗi vào một bản sao của stderr, tạo ngay lúc nó được nạp.

Kết quả này chỉ nói về những đường code mà năm lệnh đó đã đi qua. Nó không chứng minh năm chương trình đó không có lỗi nào khác.

### 10.4. Giới hạn

Chương trình dưới đây lock lại theo những cách mà thư viện không báo. Riêng chế độ cuối, `fork`, thì ngược lại: thư viện dừng một chương trình vốn chạy được:

<details>
<summary>Code (limits.cpp)</summary>

```cpp
// Locks that the library cannot check, and a fork handler that it stops. Build and run:
//   g++ -std=c++17 -O2 -g -Wall -Wextra -pthread limits.cpp -o limits
//   timeout 1 env LD_PRELOAD=./checklock.so ./limits robust | pi | c11 | spin | timed | fork
#include <pthread.h>
#include <sys/wait.h>
#include <threads.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>

pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;

void lock_twice(int robust, int protocol) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_setrobust(&a, robust);
    pthread_mutexattr_setprotocol(&a, protocol);
    pthread_mutex_init(&m, &a);
    pthread_mutex_lock(&m);
    printf("first lock is done, __kind %d\n", m.__data.__kind);
    fflush(stdout);
    pthread_mutex_lock(&m);
}

void unlock_in_child() {
    pthread_mutex_unlock(&m);
    puts("child: mutex is unlocked");
    fflush(stdout);
}

int main(int, char** argv) {
    std::string mode = argv[1];
    if (mode == "robust") lock_twice(PTHREAD_MUTEX_ROBUST, PTHREAD_PRIO_NONE);
    if (mode == "pi") lock_twice(PTHREAD_MUTEX_STALLED, PTHREAD_PRIO_INHERIT);
    if (mode == "c11") {
        mtx_t c;
        mtx_init(&c, mtx_plain);
        mtx_lock(&c);
        printf("first lock is done, __kind %d\n", reinterpret_cast<pthread_mutex_t*>(&c)->__data.__kind);
        fflush(stdout);
        mtx_lock(&c);
    }
    if (mode == "spin") {
        std::atomic_flag busy = ATOMIC_FLAG_INIT;
        for (int i = 0; i < 2; ++i) {
            while (busy.test_and_set()) {
            }
            printf("lock %d is done\n", i + 1);
            fflush(stdout);
        }
    }
    if (mode == "timed") {
        timespec limit;
        clock_gettime(CLOCK_REALTIME, &limit);
        limit.tv_sec += 1;
        pthread_mutex_lock(&m);
        printf("second lock: %s\n", strerrorname_np(pthread_mutex_timedlock(&m, &limit)));
    }
    if (mode == "fork") {
        pthread_atfork([] { pthread_mutex_lock(&m); }, [] { pthread_mutex_unlock(&m); }, unlock_in_child);
        if (fork() == 0) _exit(0);
        int status;
        wait(&status);
        printf("child: exit status %d, signal %d\n", WEXITSTATUS(status), WTERMSIG(status));
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -g -pthread limits.cpp -o limits
for mode in robust pi c11 spin; do
  echo "$mode:"; timeout 1 env LD_PRELOAD=./checklock.so ./limits $mode; echo "exit status $?"
done
# -> robust:
# -> first lock is done, __kind 144
# -> exit status 124
# -> pi:
# -> first lock is done, __kind 32
# -> exit status 124
# -> c11:
# -> first lock is done, __kind 512
# -> exit status 124
# -> spin:
# -> lock 1 is done
# -> exit status 124
timeout 1 strace -o robust.txt -e trace=futex -E LD_PRELOAD=./checklock.so ./limits robust > /dev/null 2>&1; grep futex robust.txt
# -> futex(0x595adfd07040, FUTEX_WAIT, 2149387299, NULL) = ? ERESTARTSYS (To be restarted if SA_RESTART is set)
timeout 1 strace -o pi.txt -e trace=futex -E LD_PRELOAD=./checklock.so ./limits pi > /dev/null 2>&1; grep futex pi.txt
# -> futex(0x7fff1a8685f4, FUTEX_UNLOCK_PI_PRIVATE) = -1 EPERM (Operation not permitted)
# -> futex(0x632a7ca3c040, FUTEX_LOCK_PI_PRIVATE, NULL) = -1 EDEADLK (Resource deadlock avoided)
# -> futex(0x7fff1a8685c4, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, NULL, FUTEX_BITSET_MATCH_ANY) = ? ERESTARTSYS (To be restarted if SA_RESTART is set)
g++ -std=c++17 -O2 -Wall -Wextra -pthread -static buggy.cpp -o buggy_static
timeout 1 env LD_PRELOAD=./checklock.so ./buggy_static nested; echo "exit status $?"
# -> exit status 124
./limits timed
# -> second lock: ETIMEDOUT
LD_PRELOAD=./checklock.so ./limits timed
# -> checklock: 1 type switches, 1 pthread_mutex_lock calls
# -> second lock: EDEADLK
./limits fork
# -> child: mutex is unlocked
# -> child: exit status 0, signal 0
LD_PRELOAD=./checklock.so ./limits fork 2>&1 | tee fork.txt
# -> checklock: pthread_mutex_unlock returned EPERM
# ->   thread 1903914, mutex 0x57bdd3e9c040, __owner 1903912
# ->   checklock.so+0x1373
# ->   limits+0x1783
# ->   libc.so.6+0xeaf00
# ->   libc.so.6+0xea812
# ->   limits+0x15ac
# ->   libc.so.6+0x29d8f
# ->   libc.so.6+0x29e3f
# ->   limits+0x1684
# -> checklock: 1 type switches, 1 pthread_mutex_lock calls
# -> child: exit status 0, signal 6
sed -n 's/^  limits+//p' fork.txt | xargs addr2line -s -f -C -i -p -e limits
# -> unlock_in_child() at limits.cpp:30
# -> main at limits.cpp:65
# -> _start at ??:?
for mode in robust pi c11 spin timed fork; do
  echo "$mode: $(for i in $(seq 20); do (timeout 1 env LD_PRELOAD=./checklock.so ./limits $mode 2>&1 | grep -v thread | md5sum) & done | sort | uniq -c)"
done
# -> robust:      20 4070cc170b92eb1ecf8d9ba07cbfa5c8  -
# -> pi:      20 68652edc2b1aba68d3b2d62b979e2910  -
# -> c11:      20 d0d3c62cb24e869c88ad110940b55157  -
# -> spin:      20 d42092375c1c4a6e290337085d52cf02  -
# -> timed:      20 c4b21b54fa567622a856b702cde02761  -
# -> fork:      20 fa16721a4afab9758f67536752c79918  -
```

</details>

Bảng dưới đây gom kết quả của từng ca:

<div align="center">

| Ca | Kết quả khi có thư viện | Vì sao |
|:---|:---|:---|
| `robust`, `pi` | Vẫn treo | Thư viện chỉ đổi mutex thường, các loại khác giữ nguyên (mục 4.3) |
| `c11` | Vẫn treo | `mtx_lock()` gọi thẳng hàm nội bộ của glibc, không qua dynamic linker ([`mtx_lock.c`, dòng 25](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/pthread/mtx_lock.c#L25)) |
| `spin` | Vẫn treo | Lock tự viết bằng atomic, không gọi pthread |
| Chương trình link tĩnh | Vẫn treo | Không có dynamic linker, nên không có ai đọc `LD_PRELOAD` |
| `timed` | Nhận `EDEADLK`, không có báo lỗi | Thư viện không chặn `pthread_mutex_timedlock()` |
| `fork` | Process con bị `SIGABRT` | Process con unlock mutex mà process cha đã lock (mục 7.3) |

</div>

Các con số và mã lỗi trong Output có nghĩa như sau:

- **`__kind` là tổng của các bit ở mục 4.3.** 144 là 128 + 16, tức robust. 32 là PI. 512 là mutex thường tạo bằng `settype` (mục 3.1).
- **2149387299 trong `FUTEX_WAIT` là TID của chủ, kèm bit 31.** Bit đó báo rằng có thread đang chờ. 2149387299 - 2147483648 = 1903651, là TID của chính thread đang chờ.
- **`FUTEX_UNLOCK_PI_PRIVATE` trả `EPERM` là một phép thử của glibc.** Lúc khởi tạo mutex PI đầu tiên, glibc gọi nó trên một futex tạm để xem kernel có hỗ trợ PI không ([`pthread_mutex_init.c`, dòng 38-48](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_init.c#L38-L48)).
- **`FUTEX_LOCK_PI_PRIVATE` trả `EDEADLK`, rồi thread vẫn ngủ.** Đây là mutex thường có PI: glibc cho thread ngủ trên một futex tạm (mục 7.1).

Năm hàng đầu của bảng là lỗi bị bỏ sót. Ở `timed`, lời gọi nhận `ETIMEDOUT` khi không có thư viện, và nhận `EDEADLK` ngay khi có. Thư viện không coi mã đó là lỗi, vì `held_by_me()` cũng dựa vào nó (mục 9.3). Hàng `fork` khác hẳn: với mutex thường, process con unlock được và thoát với mã 0. Chương trình nào dựa vào điều đó thì không chạy được với thư viện này, dù POSIX gọi nó là UB.

Vì vậy, một báo lỗi của thư viện chỉ ra một lời gọi sai có thật, trừ ca elision ở mục 10.2. Còn không có báo lỗi thì chưa nói lên điều gì về những chỗ nó không thấy. Nên bật nó trong môi trường kiểm thử, không bật trên máy của khách hàng: nó gọi `abort()` ở những chỗ mà chương trình trước đó vẫn chạy tiếp.

## 11. Chi phí

Mục 6.2 đếm được 32 lệnh thêm cho mỗi cặp lock và unlock, và không có lệnh atomic nào trong đó. Mục này đo giá của phần thêm. Với glibc 2.35, khi không có tranh chấp (contention) trên mutex, nó là 10.5 chu kỳ mỗi cặp trong process nhiều thread. Tài liệu lý giải của POSIX (XRAT) thì đoán rằng mutex kiểm lỗi "will almost always be much slower than normal mutexes", vì phải kiểm thêm trạng thái ([XRAT B.2.9](https://pubs.opengroup.org/onlinepubs/9799919799/xrat/V4_xsh_chap01.html#tag_22_02_09_08)).

### 11.1. Giá khi không tranh chấp

Chương trình dưới đây chạy các cặp lock và unlock trên một thread ghim vào CPU 6, với critical section rỗng. Nó so mutex thường, mutex kiểm lỗi và mutex đệ quy. Cột `ERRORCHECK+if` là mutex kiểm lỗi có thêm hai lệnh `if` đọc mã trả về. Script đọc số chu kỳ và số lệnh ở user mode bằng `perf stat`.

Output dùng ba tên sau:

- `alone` là process chưa từng có thread thứ hai. glibc có lối tắt cho process như vậy (mục 3.3 của [mutex.md](../../mutex.md)).
- `threads` là process có thêm một thread đang ngủ.
- `shift` là số byte mà code bị dời. Script build chương trình tám lần, mỗi lần dời thêm 8 byte, để thấy kết quả nào phụ thuộc vào địa chỉ của code.

Bảng thứ hai của Output thêm vài lệnh vào mutex thường, để tìm xem lệnh nào gây ra phần chênh. `flock` giữ cho không có hai phép đo nào chạy cùng lúc:

<details>
<summary>Code (pair.hpp)</summary>

```cpp
// The code under test: one lock+unlock pair, straight on the pthread functions.
// The first three columns run the same machine code outside libc and differ only
// in the mutex type. The last column also tests both return codes. The empty asm
// stands for the critical section.
#pragma once

#include <pthread.h>

#include <cstdlib>

// Extra code around the lock call. Only the second table of counters.py sets it.
#define NOPS(n) asm volatile(".rept %c0; nop; .endr" :: "i"(n) : "memory")
#define READ(field) asm volatile("cmpl $0, %0" :: "m"(m->__data.field) : "cc", "memory")
#ifndef BEFORE_LOCK
#define BEFORE_LOCK
#endif
#ifndef AFTER_LOCK
#define AFTER_LOCK
#endif

constexpr int columns = 4;
inline const char* const names[columns] = {"NORMAL", "ERRORCHECK", "RECURSIVE", "ERRORCHECK+if"};
constexpr int types[columns] = {PTHREAD_MUTEX_NORMAL, PTHREAD_MUTEX_ERRORCHECK, PTHREAD_MUTEX_RECURSIVE,
                                PTHREAD_MUTEX_ERRORCHECK};

struct alignas(64) typed_mutex {
    pthread_mutex_t m;
    explicit typed_mutex(int type) {
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        if (pthread_mutexattr_settype(&attr, type) != 0) std::abort();
        pthread_mutex_init(&m, &attr);
        pthread_mutexattr_destroy(&attr);
    }
};

template <bool Test>
[[gnu::noinline]] void pair(pthread_mutex_t* m) {
    BEFORE_LOCK;
    int code = pthread_mutex_lock(m);
    if (Test && code != 0) std::abort();
    AFTER_LOCK;
    asm volatile("" ::: "memory");
    code = pthread_mutex_unlock(m);
    if (Test && code != 0) std::abort();
}

template <bool Test>
[[gnu::noinline]] void loop(pthread_mutex_t* m, long pairs) {
    for (long i = 0; i < pairs; ++i) pair<Test>(m);
}

// Runs `pairs` pairs of column c.
inline void run_column(int c, pthread_mutex_t* m, long pairs) {
    if (c == 3) loop<true>(m, pairs);
    else loop<false>(m, pairs);
}
```

</details>

<details>
<summary>Code (cell.cpp)</summary>

```cpp
// Runs lock+unlock in one column of pair.hpp, on CPU 6, so that "perf stat"
// counts that column alone. Usage: ./cell COLUMN alone|threads PAIRS

#include <sched.h>
#include <unistd.h>

#include <cstring>
#include <thread>

#include "pair.hpp"

int main(int argc, char** argv) {
    if (argc != 4) return 1;
    int c = std::atoi(argv[1]);
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(6, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof set, &set) != 0) return 1;
    if (std::strcmp(argv[2], "threads") == 0) std::thread([] { for (;;) pause(); }).detach();
    static typed_mutex mtx(types[c]);
    run_column(c, &mtx.m, std::atol(argv[3]));
}
```

</details>

<details>
<summary>Code (counters.py)</summary>

```python
# Cycles and instructions of one lock+unlock pair in user mode, from the hardware
# counters of CPU 6. "%" is the share of the uops that came from the loop stream
# detector (LSD). "blocked" counts the loads that had to wait for an earlier store
# (LD_BLOCKS.STORE_FORWARD). Every run is ./cell with 20 million pairs. "shift"
# moves the start address of every function of the program: 0, 8, ... 56 bytes
# past a multiple of 64.
#   python3 counters.py columns   the columns of pair.hpp: 5 runs per shift
#   python3 counters.py extra     NORMAL plus extra code: 3 runs x 8 shifts
import os
import subprocess
import sys
from statistics import median

os.environ["LC_ALL"] = "C"
PAIRS = 20000000
MODES = ["alone", "threads"]
EVENTS = ",".join(f"cpu_core/{e}/u" for e in ["cycles", "instructions", "ld_blocks.store_forward", "lsd.uops",
                                              "idq.dsb_uops", "idq.mite_uops"])


def build(shift, *extra):
    subprocess.run(["g++", "-std=c++17", "-O2", "-Wall", "-Wextra", "-pthread", "-falign-functions=64",
                    f"-fpatchable-function-entry={shift},{shift}", *extra, "cell.cpp", "-o", "cell"], check=True)


def measure(column, mode):
    r = subprocess.run(["taskset", "-c", "6", "perf", "stat", "-x;", "-e", EVENTS, "./cell", str(column), mode,
                        str(PAIRS)], capture_output=True, text=True, check=True)
    return [float(line.split(";")[0]) / PAIRS for line in r.stderr.splitlines() if "cpu_core/" in line]


def cell(runs):
    cycles, _, _, lsd, dsb, mite = zip(*runs)
    share = 100 * median(lsd) / (median(lsd) + median(dsb) + median(mite))
    return f"{f'{median(cycles):.1f} ({min(cycles):.1f}-{max(cycles):.1f}) {share:3.0f}%':>24}"


def spread(runs, event):
    v = [r[event] for r in runs]
    return f"{median(v):.1f} ({min(v):.1f}-{max(v):.1f})"


cpu = "/sys/devices/system/cpu/cpu6/"
print("CPU 6, SMT siblings", open(cpu + "topology/thread_siblings_list").read().strip() +
      ", governor", open(cpu + "cpufreq/scaling_governor").read().strip() +
      ", load average", *open("/proc/loadavg").read().split()[:3])
runs = {}
if sys.argv[1] == "columns":
    names = ["NORMAL", "ERRORCHECK", "RECURSIVE", "ERRORCHECK+if"]
    for shift in range(0, 64, 8):
        build(shift)
        for mode in MODES:
            for c in range(4):
                runs[mode, shift, c] = [measure(c, mode) for _ in range(5)]
    print(f"{'cycles':8}{'shift':5}" + "".join(f"{n:>24}" for n in names))
    for mode in MODES:
        for shift in range(0, 64, 8):
            print(f"{mode:8}{shift:5}" + "".join(cell(runs[mode, shift, c]) for c in range(4)))
    for event, title in [(1, "instructions, 40 runs"), (2, "blocked, 40 runs")]:
        print(title)
        for mode in MODES:
            alls = [sum((runs[mode, s, c] for s in range(0, 64, 8)), []) for c in range(4)]
            print(f"{mode:13}" + "".join(f"{spread(a, event):>24}" for a in alls))
else:
    rows = [("NORMAL", 0, []), ("ERRORCHECK", 1, []),
            ("NORMAL, 14+18 nop", 0, ["-DBEFORE_LOCK=NOPS(14)", "-DAFTER_LOCK=NOPS(18)"]),
            ("NORMAL, read __lock", 0, ["-DAFTER_LOCK=READ(__lock)"]),
            ("NORMAL, read __owner", 0, ["-DAFTER_LOCK=READ(__owner)"]),
            ("NORMAL, read __kind", 0, ["-DAFTER_LOCK=READ(__kind)"])]
    for shift in range(0, 64, 8):
        for name, c, extra in rows:
            build(shift, *extra)
            for mode in MODES:
                runs.setdefault((mode, name), []).extend(measure(c, mode) for _ in range(3))
    print(f"{'':22}" + "".join(f"{m + ': cycles':>24}{'instructions':>20}{'blocked':>15}" for m in MODES))
    for name, _, _ in rows:
        print(f"{name:22}" + "".join(f"{cell(runs[m, name])}{spread(runs[m, name], 1):>20}"
                                     f"{spread(runs[m, name], 2):>15}" for m in MODES))
```

</details>

<details>
<summary>Output</summary>

```bash
flock /tmp/lab.lock python3 counters.py columns
# -> CPU 6, SMT siblings 6-7, governor powersave, load average 7.51 7.73 8.43
# -> cycles  shift                  NORMAL              ERRORCHECK               RECURSIVE           ERRORCHECK+if
# -> alone       0   12.2 (12.2-12.3)  99%   28.6 (28.5-29.2)   0%   26.3 (26.2-26.7)   0%   27.0 (26.6-27.2)   0%
# -> alone       8   13.0 (12.5-14.8)  94%   28.1 (27.8-29.3)   0%   26.8 (26.4-29.9)   0%   27.6 (26.8-28.6)   0%
# -> alone      16   15.2 (14.8-15.7)  78%   29.5 (28.8-31.0)   0%   26.7 (26.5-27.4)   0%   27.3 (26.8-27.6)   0%
# -> alone      24   13.5 (12.3-22.5)  89%   29.2 (28.6-30.1)   0%   27.2 (26.5-31.3)   0%   28.0 (27.6-29.0)   0%
# -> alone      32   12.2 (12.2-12.3)  99%   29.3 (29.1-30.3)   0%   27.2 (27.1-27.6)   0%   27.9 (27.7-28.0)   0%
# -> alone      40   12.6 (12.4-13.8)  96%   28.8 (28.4-29.0)   0%   26.5 (26.3-26.8)   0%   28.6 (28.1-29.1)   0%
# -> alone      48   12.6 (12.3-13.3)  97%   30.9 (30.3-31.3)   0%   28.5 (28.3-28.7)   0%   28.9 (28.4-29.0)   0%
# -> alone      56   12.6 (12.3-23.9)  97%   30.4 (30.1-31.5)   0%   31.3 (29.9-31.5)   0%   28.4 (27.6-29.8)   0%
# -> threads     0   49.3 (49.3-49.7)   0%   60.2 (59.8-61.2)   0%   53.8 (50.6-56.6)   0%   61.8 (59.9-65.8)   0%
# -> threads     8   49.4 (49.4-50.2)   0%   60.3 (59.9-60.8)   0%   50.6 (50.5-51.1)   0%   61.1 (60.7-61.5)   0%
# -> threads    16   49.9 (49.6-50.3)   0%   61.6 (60.3-63.5)   0%   51.2 (50.7-53.1)   0%   60.5 (60.0-62.0)   0%
# -> threads    24   49.7 (49.4-50.4)   0%   60.5 (59.7-61.8)   0%   51.0 (50.7-51.2)   0%   59.9 (59.9-60.1)   0%
# -> threads    32   49.3 (49.3-49.5)   0%   60.3 (59.8-60.6)   0%   52.0 (51.3-59.4)   0%   61.7 (60.1-64.9)   0%
# -> threads    40   50.1 (49.5-50.5)   0%   60.2 (60.0-62.6)   0%   51.2 (50.6-51.7)   0%   60.4 (60.1-61.0)   0%
# -> threads    48   50.4 (49.8-55.5)   0%   60.8 (60.1-61.0)   0%   51.2 (51.0-51.5)   0%   60.2 (59.9-61.0)   0%
# -> threads    56   53.3 (50.9-63.2)   0%   65.9 (61.6-68.3)   0%   51.2 (50.3-53.4)   0%   60.3 (60.0-71.6)   0%
# -> instructions, 40 runs
# -> alone                74.1 (74.1-74.1)     106.1 (106.1-106.1)        93.1 (93.1-93.1)     111.1 (111.1-111.1)
# -> threads              75.1 (75.1-75.1)     107.1 (107.1-107.1)        95.1 (95.1-95.1)     112.1 (112.1-112.1)
# -> blocked, 40 runs
# -> alone                   0.0 (0.0-0.0)           0.0 (0.0-0.0)           0.0 (0.0-0.0)           0.0 (0.0-0.0)
# -> threads                 2.0 (1.0-2.0)           3.0 (2.9-3.0)           2.0 (1.9-2.0)           3.0 (2.9-3.0)
flock /tmp/lab.lock python3 counters.py extra
# -> CPU 6, SMT siblings 6-7, governor powersave, load average 14.11 10.53 9.36
# ->                                  alone: cycles        instructions        blocked         threads: cycles        instructions        blocked
# -> NORMAL                   12.4 (12.2-18.6)  98%    74.1 (74.1-74.1)  0.0 (0.0-0.0)   49.4 (49.3-51.8)   0%    75.1 (75.1-75.1)  2.0 (2.0-2.0)
# -> ERRORCHECK               28.9 (27.8-32.0)   0% 106.1 (106.1-106.1)  0.0 (0.0-0.0)   59.9 (59.7-61.5)   0% 107.1 (107.1-107.1)  3.0 (3.0-3.0)
# -> NORMAL, 14+18 nop        20.8 (17.4-22.5)   0% 106.1 (106.1-106.1)  0.0 (0.0-0.0)   49.5 (49.3-51.8)   0% 107.1 (107.1-107.1)  2.0 (2.0-2.0)
# -> NORMAL, read __lock      12.3 (12.1-14.9)  99%    75.1 (75.1-75.1)  0.0 (0.0-0.0)   59.9 (59.3-63.3)   0%    76.1 (76.1-76.1)  3.0 (3.0-3.0)
# -> NORMAL, read __owner     12.4 (12.1-14.1)  99%    75.1 (75.1-75.1)  0.0 (0.0-0.0)   49.4 (49.3-51.0)   0%    76.1 (76.1-76.1)  2.0 (2.0-2.0)
# -> NORMAL, read __kind      12.3 (12.1-12.8)  99%    75.1 (75.1-75.1)  0.0 (0.0-0.0)   49.5 (49.3-52.2)   0%    76.1 (76.1-76.1)  2.0 (2.0-2.0)
```

</details>

Bảng dưới đây lấy hai hàng đầu của bảng thứ hai. Mỗi số là trung vị của 24 lần chạy:

<div align="center">

| Process | Mutex thường (chu kỳ) | Mutex kiểm lỗi (chu kỳ) | Phần thêm (chu kỳ) | Tỉ lệ |
|:---|---:|---:|---:|---:|
| Nhiều thread | 49.4 | 59.9 | 59.9 - 49.4 = 10.5 | 59.9 / 49.4 = 1.21 |
| Một thread | 12.4 | 28.9 | 28.9 - 12.4 = 16.5 | 28.9 / 12.4 = 2.33 |

</div>

Trong process nhiều thread, phần thêm là 21%, không phải "much slower" như XRAT đoán. glibc vốn đã ghi chủ cho cả mutex thường (mục 6.1), nên loại kiểm lỗi chỉ phải đọc và so thêm. Địa chỉ của code không đổi kết quả này: ở bảng đầu của Output, hiệu hai trung vị ở cùng `shift` là 10.1-12.6 chu kỳ với `threads`, và 14.3-18.3 chu kỳ với `alone`.

- **Trong process nhiều thread, số lệnh không giải thích được phần thêm.** Mutex kiểm lỗi chạy thêm 107.1 - 75.1 = 32 lệnh, đúng như mục 6.2. Nhưng thêm 32 lệnh `nop` vào mutex thường thì giá vẫn là 49.5 chu kỳ.
- **Phần thêm đến từ một phép đọc.** Lúc unlock, mutex kiểm lỗi đọc lại futex word để biết mutex có đang bị giữ không ([`pthread_mutex_unlock.c`, dòng 100](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L100)). Cho mutex thường đọc futex word ngay sau lock thì giá của nó cũng thành 59.9 chu kỳ. Đọc `__owner` hay `__kind` ở cùng chỗ thì giá không tăng.
- **Phép đọc đó phải chờ lệnh atomic vừa ghi futex word.** Cột `blocked` đếm các phép đọc phải chờ một lần ghi trước đó. Nó tăng từ 2.0 lên 3.0 ở đúng hai hàng tốn 59.9 chu kỳ. Intel ghi mức phạt trung bình của một lần chờ như vậy là 13 chu kỳ ([tài liệu tối ưu, mục 22.5.4.4](https://cdrdv2-public.intel.com/930021/248966-051-optimization-reference-manual-vol1.pdf#page=798)). Tài liệu đó không nói riêng về lệnh atomic, nên chỉ so được bậc độ lớn.
- **Trong process một thread, mutex thường rẻ hơn hẳn, nên tỉ lệ lớn hơn.** glibc lúc đó lock và unlock bằng lệnh ghi thường ([`pthread_mutex_lock.c`, dòng 44-48](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L44-L48), [`pthread_mutex_unlock.c`, dòng 39-43](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L39-L43)).
- **Ở đó, CPU còn phát lại vòng lặp của mutex thường từ hàng đợi LSD (Loop Stream Detector).** Cột phần trăm trong Output đo việc này (mục 10.1 của [recursive_mutex.md](../recursive_mutex/recursive_mutex.md)). Cột đó ghi tỉ lệ uop đến từ hàng đợi, với uop là thao tác nhỏ mà CPU tách ra từ lệnh máy. Tỉ lệ này là 98% với mutex thường, 0% với mutex kiểm lỗi. Khi thêm 32 lệnh `nop` vào mutex thường, tỉ lệ cũng về 0%, và giá tăng từ 12.4 lên 20.8 chu kỳ. Từ đó tới 28.9 chu kỳ của mutex kiểm lỗi còn 28.9 - 20.8 = 8.1 chu kỳ mà lab chưa giải thích.
- **Đọc mã trả về không làm giá tăng thấy được.** Với `threads`, khoảng min-max của `ERRORCHECK+if` và `ERRORCHECK` chồng nhau ở cả tám `shift`.

Lab không sửa glibc để bỏ phép đọc ở dòng 100. Kết luận về nó là suy ra từ việc thêm cùng phép đọc vào mutex thường.

Critical section ở trên là rỗng. Chương trình dưới đây cho nó làm việc, là một chuỗi phép nhân mà phép sau cần kết quả của phép trước (cột `imul` là số phép nhân). Ở `free`, chuỗi chỉ dùng thanh ghi. Ở `data`, chuỗi đọc một biến mà mutex bảo vệ, tính, rồi ghi lại, nên mỗi critical section phải đợi kết quả của critical section trước:

<details>
<summary>Code (work.py)</summary>

```python
# Cycles of one lock+unlock pair when the critical section does some work: a
# chain of N imul, where every imul needs the result of the one before.
#   free: the chain works on a register only.
#   data: the chain loads a variable that the mutex protects and stores it back,
#         so every critical section needs the result of the previous one.
# Runs ./cell on CPU 6, in a process with two threads. Each cell of the table is
# the median (min-max) of 24 runs: 3 runs x 8 shifts, as in counters.py.
#   python3 work.py
import os
import subprocess
from statistics import median

os.environ["LC_ALL"] = "C"
PAIRS = 5000000
CHAIN = ".rept %d; imul %%%%rax, %%%%rax; .endr"
WORK = {
    "free": f'asm volatile("{CHAIN}" ::: "rax", "cc", "memory")',
    "data": f'static long data = 3; asm volatile("mov %%0, %%%%rax; {CHAIN}; mov %%%%rax, %%0"'
            ' : "+m"(data) :: "rax", "cc", "memory")',
}


def build(shift, work):
    subprocess.run(["g++", "-std=c++17", "-O2", "-Wall", "-Wextra", "-pthread", "-falign-functions=64",
                    f"-fpatchable-function-entry={shift},{shift}", "-DAFTER_LOCK=" + work, "cell.cpp", "-o", "cell"],
                   check=True)


def cycles(column):
    r = subprocess.run(["taskset", "-c", "6", "perf", "stat", "-x;", "-e", "cpu_core/cycles/u", "./cell",
                        str(column), "threads", str(PAIRS)], capture_output=True, text=True, check=True)
    return float(r.stderr.split(";")[0]) / PAIRS


print("load average", *open("/proc/loadavg").read().split()[:3])
print(f"{'work':4}{'imul':>6}{'NORMAL':>24}{'ERRORCHECK':>24}{'difference':>12}")
for kind, text in WORK.items():
    for n in [0, 8, 16, 24, 32, 64, 128]:
        runs = [[], []]
        for shift in range(0, 64, 8):
            build(shift, text % n)
            for _ in range(3):
                for column in (0, 1):
                    runs[column].append(cycles(column))
        mid = [median(r) for r in runs]
        cells = [f"{m:.1f} ({min(r):.1f}-{max(r):.1f})" for m, r in zip(mid, runs)]
        gap = round(mid[1] - mid[0], 1) + 0.0  # no "-0.0"
        print(f"{kind:4}{n:6}{cells[0]:>24}{cells[1]:>24}{gap:12.1f}")
```

</details>

<details>
<summary>Output</summary>

```bash
flock /tmp/lab.lock python3 work.py
# -> load average 6.70 6.87 7.99
# -> work  imul                  NORMAL              ERRORCHECK  difference
# -> free     0        49.4 (49.3-49.8)        60.0 (59.6-61.4)        10.6
# -> free     8        49.5 (49.2-50.6)        59.8 (59.4-62.3)        10.2
# -> free    16        49.6 (49.3-50.2)        59.8 (59.4-60.5)        10.3
# -> free    24        49.7 (49.3-59.8)        60.1 (59.5-62.7)        10.4
# -> free    32        50.7 (50.3-53.1)        59.8 (59.3-60.4)         9.1
# -> free    64        69.6 (68.6-71.2)        84.0 (82.0-86.3)        14.4
# -> free   128     179.9 (179.3-187.3)     191.4 (187.8-200.1)        11.5
# -> data     0        51.0 (50.7-52.9)        59.9 (59.5-64.7)         8.9
# -> data     8        50.5 (50.3-53.3)        59.8 (59.4-60.4)         9.3
# -> data    16        53.4 (53.3-56.4)        59.8 (59.4-60.6)         6.4
# -> data    24        77.5 (77.3-77.8)        77.5 (77.3-78.0)         0.1
# -> data    32     101.5 (101.3-102.2)     101.5 (101.4-103.2)         0.0
# -> data    64     197.8 (197.3-198.5)     197.9 (197.3-198.4)         0.1
# -> data   128     390.6 (389.5-393.4)     390.6 (389.5-392.3)         0.0
```

</details>

Ở `data`, chuỗi dài thêm 64 phép nhân, từ 64 lên 128, thì một vòng tốn thêm 390.6 - 197.8 = 192.8 chu kỳ. Vậy mỗi phép nhân cộng thêm 192.8 / 64 = 3.0 chu kỳ. Hai chế độ khác nhau ở chỗ vòng sau có phải đợi vòng trước không:

- **Ở `free`, phần thêm không lớn lên theo critical section.** Chuỗi dài từ 0 tới 128 phép nhân mà hiệu vẫn chỉ là 9.1-14.4 chu kỳ. Chuỗi của các vòng không phụ thuộc nhau, nên suy ra CPU chạy chúng chồng lên nhau. Vì vậy một vòng với 128 phép nhân chỉ tốn 179.9 chu kỳ ở mutex thường, ít hơn 128 x 3 = 384.
- **Ở `data`, phần thêm biến mất khi chuỗi đủ dài.** Vòng sau phải đợi kết quả của vòng trước, nên một vòng tốn gần bằng số phép nhân nhân 3: 128 x 3 = 384, đo được 390.6. Từ 24 phép nhân trở lên, hiệu giữa hai loại mutex không quá 0.1 chu kỳ. Suy ra cặp lock và unlock chạy chồng lên chuỗi, nên giá của một vòng là phần dài hơn.

Trên một CPU chạy 4.5 GHz, 10.5 chu kỳ là 10.5 / 4.5 = 2.3 ns. Một thread lock một triệu lần mỗi giây tốn thêm 10.5 triệu chu kỳ mỗi giây, tức 10.5 / 4500 = 0.23% của CPU đó. Đây là phép đổi, không phải số đo.

### 11.2. Giá khi có tranh chấp

Chương trình dưới đây cho hai thread, rồi bốn thread, cùng tranh một mutex trong 300 ms. Mỗi thread ghim vào một P-core, và lặp ba việc: lock, tăng một biến, unlock. Giá của một cặp là thời gian thực chia cho tổng số cặp của mọi thread. Cột `sleeps` đếm số lần thread ngủ trong kernel. Script chạy mỗi bản build 10 lần, với tám cách dời code như ở mục 11.1:

<details>
<summary>Code (bench.sh)</summary>

```bash
#!/bin/bash
# Usage: ./bench.sh PROGRAM CPUS [ARG...]
# Prints the measuring conditions, then builds and runs PROGRAM.cpp eight times.
# The source and the options that choose instructions stay the same. Only the
# start address of every function of the program moves: 0, 8, ... 56 bytes past a
# multiple of 64. Prints every run for shift 0, then one line per shift: median
# (min-max) of the 10 runs.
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
    if [ $s = 0 ]; then grep -v '^all' out.txt; echo "shift"; fi
    grep '^all' out.txt | sed "s/^all   /$(printf '%-6d' $s)/"
done
```

</details>

<details>
<summary>Code (contended.cpp)</summary>

```cpp
// Threads pinned to the CPUs of argv[1] fight over one mutex: lock, increment,
// unlock, for 300 ms per cell. Compares PTHREAD_MUTEX_NORMAL with
// PTHREAD_MUTEX_ERRORCHECK; both run the same machine code outside libc.
// "sleeps" counts voluntary context switches, that is how often a thread slept in
// the kernel. Build and run:
//   ./bench.sh contended 6,10 6,10; ./bench.sh contended 0,3,6,10 0,3,6,10

#include <sched.h>
#include <sys/resource.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "pair.hpp"

constexpr int runs = 10;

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

result cell(int type, const std::vector<int>& cpus) {
    struct {
        typed_mutex t;
        alignas(64) long counter;
    } shared{typed_mutex(type), 0};
    std::atomic<size_t> ready{0};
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
                pthread_mutex_lock(&shared.t.m);
                ++shared.counter;
                pthread_mutex_unlock(&shared.t.m);
            }
            total += mine;
        });
    while (ready != cpus.size()) std::this_thread::yield();
    long before = sleeps();
    auto t0 = std::chrono::steady_clock::now();
    go = true;
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    stop = true;
    for (auto& t : pool) t.join();
    std::chrono::duration<double, std::nano> d = std::chrono::steady_clock::now() - t0;
    return {d.count() / shared.counter, sleeps() - before, shared.counter == total};
}

int main(int argc, char** argv) {
    if (argc != 2) return 1;
    std::vector<int> cpus;
    std::istringstream list(argv[1]);
    for (std::string cpu; std::getline(list, cpu, ',');) cpus.push_back(std::stoi(cpu));

    double ns[2][runs];
    int exact = 0;
    std::printf("%zu threads, ns per pair\n", cpus.size());
    std::printf("%-6s%22s%10s%22s%10s\n", "run", "NORMAL", "sleeps", "ERRORCHECK", "sleeps");
    for (int r = 0; r < runs; ++r) {
        result res[2];
        for (int k = 0; k < 2; ++k) {
            int c = (r + k) % 2;  // alternating order
            res[c] = cell(types[c], cpus);
            ns[c][r] = res[c].ns;
            exact += res[c].exact;
        }
        std::printf("%-6d%22.1f%10ld%22.1f%10ld\n", r + 1, res[0].ns, res[0].sleeps, res[1].ns, res[1].sleeps);
    }
    std::printf("all   ");
    for (auto& col : ns) {
        std::sort(col, col + runs);
        char text[64];
        std::snprintf(text, sizeof text, "%.1f (%.1f-%.1f)", (col[runs / 2 - 1] + col[runs / 2]) / 2, col[0],
                      col[runs - 1]);
        std::printf("%22s%10s", text, "");
    }
    std::printf(" counter exact %d/%d\n", exact, 2 * runs);
}
```

</details>

<details>
<summary>Output</summary>

```bash
flock /tmp/lab.lock ./bench.sh contended 6,10 6,10
# -> CPU 6, SMT siblings 6-7, governor powersave
# -> CPU 10, SMT siblings 10-11, governor powersave
# -> load average 6.95 8.70 9.18
# -> 2 threads, ns per pair
# -> run                   NORMAL    sleeps            ERRORCHECK    sleeps
# -> 1                       85.8      1475                 104.1      1707
# -> 2                       83.5      1011                  97.9      1824
# -> 3                       77.8       820                  93.6      2032
# -> 4                       77.7      1011                  95.6      1727
# -> 5                       82.3      1176                  97.6      1652
# -> 6                       78.2       940                  91.4      1491
# -> 7                       77.3      1030                  90.5      1585
# -> 8                       78.6      1073                  93.7      1525
# -> 9                       81.4      1119                  96.2      1983
# -> 10                      79.7      1180                  87.3      1406
# -> shift
# -> 0           79.2 (77.3-85.8)               94.7 (87.3-104.1)           counter exact 20/20
# -> 8           85.4 (77.8-95.0)              103.5 (83.5-108.6)           counter exact 20/20
# -> 16         94.2 (81.2-104.3)              114.9 (93.1-125.3)           counter exact 20/20
# -> 24          89.9 (82.1-98.3)              111.2 (94.1-118.9)           counter exact 20/20
# -> 32         78.7 (75.3-100.5)               93.1 (90.1-136.3)           counter exact 20/20
# -> 40         91.4 (83.5-105.1)              110.5 (97.0-128.1)           counter exact 20/20
# -> 48         98.4 (71.9-111.1)              120.7 (86.2-127.0)           counter exact 20/20
# -> 56         86.6 (78.2-124.0)              110.9 (94.7-131.2)           counter exact 20/20
flock /tmp/lab.lock ./bench.sh contended 0,3,6,10 0,3,6,10
# -> CPU 0, SMT siblings 0,5, governor powersave
# -> CPU 3, SMT siblings 3-4, governor powersave
# -> CPU 6, SMT siblings 6-7, governor powersave
# -> CPU 10, SMT siblings 10-11, governor powersave
# -> load average 7.82 8.63 9.12
# -> 4 threads, ns per pair
# -> run                   NORMAL    sleeps            ERRORCHECK    sleeps
# -> 1                      107.3     90604                 155.8     98443
# -> 2                      131.8    101051                 149.2    109143
# -> 3                      117.8     96554                 152.7    106019
# -> 4                      136.0     94806                 152.8     93037
# -> 5                      132.6    100079                 151.5    106576
# -> 6                      135.1     98712                 147.9     94826
# -> 7                      177.9     65293                 209.1     63396
# -> 8                      137.0     92681                 210.3     63711
# -> 9                      134.0    100111                 146.6     92943
# -> 10                     157.5     56223                 149.0     90815
# -> shift
# -> 0        134.6 (107.3-177.9)             152.1 (146.6-210.3)           counter exact 20/20
# -> 8        160.3 (126.6-193.0)             190.4 (138.4-232.3)           counter exact 20/20
# -> 16       170.8 (139.2-215.4)             184.4 (165.6-220.5)           counter exact 20/20
# -> 24       130.5 (123.0-136.3)             152.8 (146.0-170.1)           counter exact 20/20
# -> 32       138.1 (126.3-152.5)             146.5 (141.7-165.1)           counter exact 20/20
# -> 40       124.6 (118.8-166.6)             145.8 (140.9-206.9)           counter exact 20/20
# -> 48       154.7 (149.9-179.6)             178.8 (166.0-213.8)           counter exact 20/20
# -> 56       131.2 (122.4-165.9)             168.7 (144.7-204.3)           counter exact 20/20
```

</details>

Mỗi ô của bảng dưới đây là khoảng của tám trung vị, mỗi trung vị của một bản build:

<div align="center">

| Số thread | Mutex thường (ns) | Mutex kiểm lỗi (ns) | Hiệu ở cùng `shift` (ns) |
|---:|---:|---:|---:|
| 2 | 78.7-98.4 | 93.1-120.7 | 14.4-24.3 |
| 4 | 124.6-170.8 | 145.8-190.4 | 8.4-37.5 |

</div>

- **Mutex kiểm lỗi đắt hơn, nhưng chưa rõ đắt hơn bao nhiêu.** Trung vị của nó cao hơn ở cả 16 bản build. Nhưng ở 14 trong 16 bản, khoảng min-max của hai loại chồng nhau, và máy còn chạy việc khác trong lúc đo.
- **Lab không tìm nguyên nhân của phần thêm này.** Ở cả 16 bản build, khoảng min-max của ít nhất một loại rộng hơn chính hiệu cần đo, nên khó tách riêng từng nguyên nhân. Ở cả 10 lần chạy của `shift` 0 với hai thread, mutex kiểm lỗi cũng ngủ nhiều hơn: 1406-2032 lần, so với 820-1475 lần của mutex thường.
- **Số thread tranh nhau ảnh hưởng nhiều hơn loại mutex.** Từ hai lên bốn thread, trung vị của mutex thường tăng 33.2-76.6 ns ở cùng `shift`.
- **Không lần tăng nào bị mất.** Biến đếm bằng đúng tổng số cặp ở mọi lần chạy (`counter exact`).

Vậy giá không phải lý do để tắt mutex kiểm lỗi ở bản debug hay lúc test. Với bản release thì hãy đo ở chỗ lock nhiều nhất của chương trình. Phép kiểm cũng chỉ đáng giữ khi có code đọc mã lỗi (mục 8), như class ở mục 9.1.

## 12. So sánh với công cụ kiểm lỗi

Ba công cụ sau cũng tìm lỗi lock lúc chương trình chạy. ThreadSanitizer (TSan) là một chế độ build của compiler, bật bằng `-fsanitize=thread`. Helgrind và DRD là hai công cụ của Valgrind, chạy được trên chương trình đã build. Cả ba theo dõi lời gọi lock và cả truy cập bộ nhớ, nên thấy được những lỗi mà mutex kiểm lỗi không thấy. Đổi lại, chúng làm chương trình chậm đi nhiều lần (mục 12.3), và TSan bỏ sót một lỗi mà mutex kiểm lỗi bắt được.

### 12.1. Phạm vi phát hiện

Chương trình thứ nhất dưới đây có bảy lỗi, mỗi chế độ một lỗi. Chế độ `none` không có lỗi nào, để làm đối chứng. Chương trình thứ hai là code đúng, dùng cho mục 12.2. Script chạy mỗi chế độ 20 lần theo từng cách, rồi đếm số lần có báo lỗi:

- `NORMAL` và `ERRORCHECK` là chương trình chạy thường, với loại mutex đó. "Có báo lỗi" ở đây là có lời gọi trả về mã khác `0`, không kể `ETIMEDOUT` của lời gọi có hạn.
- `TSan`, `Helgrind` và `DRD` là chương trình dùng mutex thường, chạy dưới công cụ đó. "Có báo lỗi" là công cụ in ra một báo lỗi.
- `hang` là số lần chương trình bị `timeout` dừng sau 5 giây.

<details>
<summary>Code (bugs.cpp)</summary>

```cpp
// One locking bug per mode, to see which tool notices it. "none" has no bug.
//   g++ -std=c++17 -O2 -g -Wall -Wextra -pthread bugs.cpp -o bugs
//   ./bugs none|relock|wrong_thread|free|cond|dead_owner|abba|race normal|errorcheck
#include <pthread.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <thread>

pthread_mutex_t a, b;
pthread_cond_t ready = PTHREAD_COND_INITIALIZER;
long jobs = 0;

void check(const char* call, int code) {
    if (code != 0) std::printf("%s: %s\n", call, strerrorname_np(code));
}

void init(pthread_mutex_t* mtx, int type) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, type);
    pthread_mutex_init(mtx, &attr);
    pthread_mutexattr_destroy(&attr);
}

void add_locked() {
    check("lock", pthread_mutex_lock(&a));
    ++jobs;
    check("unlock", pthread_mutex_unlock(&a));
}

void lock_both(pthread_mutex_t* first, pthread_mutex_t* second) {
    check("lock", pthread_mutex_lock(first));
    check("lock", pthread_mutex_lock(second));
    check("unlock", pthread_mutex_unlock(second));
    check("unlock", pthread_mutex_unlock(first));
}

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    std::string mode = argv[1];
    int type = std::string(argv[2]) == "normal" ? PTHREAD_MUTEX_NORMAL
                                                : PTHREAD_MUTEX_ERRORCHECK;
    init(&a, type);
    init(&b, type);

    if (mode == "none") {
        std::thread owner(add_locked), other(add_locked);
        owner.join();
        other.join();
    } else if (mode == "relock") {
        check("lock", pthread_mutex_lock(&a));
        check("lock again", pthread_mutex_lock(&a));
    } else if (mode == "wrong_thread") {
        check("lock", pthread_mutex_lock(&a));
        std::thread other([] { check("unlock", pthread_mutex_unlock(&a)); });
        other.join();
    } else if (mode == "free") {
        check("unlock", pthread_mutex_unlock(&a));
    } else if (mode == "cond") {
        timespec past{};  // nobody signals, so an accepted wait times out at once
        int code = pthread_cond_timedwait(&ready, &a, &past);
        if (code != ETIMEDOUT) check("cond_timedwait", code);
    } else if (mode == "dead_owner") {
        std::thread owner([] { check("lock", pthread_mutex_lock(&a)); });
        owner.join();     // the thread is gone, the mutex stays locked
        timespec past{};  // nobody will unlock, so the call times out at once
        int code = pthread_mutex_timedlock(&a, &past);
        if (code != ETIMEDOUT) check("timedlock", code);
    } else if (mode == "abba") {
        std::thread owner(lock_both, &a, &b);
        owner.join();  // one after the other: this run cannot deadlock
        std::thread other(lock_both, &b, &a);
        other.join();
    } else if (mode == "race") {
        std::thread owner(add_locked), other([] { ++jobs; });
        owner.join();
        other.join();
    }
}
```

</details>

<details>
<summary>Code (probe.cpp)</summary>

```cpp
// Correct code that relies on the return codes of an ERRORCHECK mutex.
// Each way asks "do I hold it?", first while it is free, then while it is held.
//   g++ -std=c++17 -O2 -g -Wall -Wextra -pthread probe.cpp -o probe
//   ./probe unlock|lock|timedlock
#include <pthread.h>

#include <cerrno>
#include <cstdio>
#include <ctime>
#include <string>

pthread_mutex_t mtx;

// Leaves the mutex as it was.
bool held_by_me(const std::string& way) {
    if (way == "unlock") {
        if (pthread_mutex_unlock(&mtx) == EPERM) return false;
        pthread_mutex_lock(&mtx);
        return true;
    }
    timespec past{};
    int code = way == "lock" ? pthread_mutex_lock(&mtx)
                             : pthread_mutex_timedlock(&mtx, &past);
    if (code == EDEADLK) return true;
    if (code == 0) pthread_mutex_unlock(&mtx);
    return false;
}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_ERRORCHECK);
    pthread_mutex_init(&mtx, &attr);

    bool before = held_by_me(argv[1]);
    pthread_mutex_lock(&mtx);
    bool inside = held_by_me(argv[1]);
    pthread_mutex_unlock(&mtx);
    std::printf("answers: %d %d\n", before, inside);
}
```

</details>

<details>
<summary>Code (matrix.py)</summary>

```python
# Runs every bug under every tool RUNS times and counts the runs with a report.
#   python3 matrix.py bugs|probe
import re
import subprocess
import sys
from collections import Counter
from concurrent.futures import ThreadPoolExecutor

RUNS = 20
TSAN = ["setarch", "-R"]
HELGRIND = ["valgrind", "--tool=helgrind"]
DRD = ["valgrind", "--tool=drd"]
CODE = r"^[\w ]+: E[A-Z]+$"
RACE = r"WARNING: ThreadSanitizer: .*(?= \(pid)"
GRIND = (r"^(?:Possible data race|Conflicting|Mutex|Recursive"
         r"|Thread #\d+(?! is the program| was created)).*")

if sys.argv[1] == "bugs":
    rows = ["none", "relock", "wrong_thread", "free", "cond", "dead_owner", "abba", "race"]
    cols = {
        "NORMAL": (["./bugs"], ["normal"], CODE),
        "ERRORCHECK": (["./bugs"], ["errorcheck"], CODE),
        "TSan": (TSAN + ["./bugs_tsan"], ["normal"], RACE),
        "Helgrind": (HELGRIND + ["./bugs"], ["normal"], GRIND),
        "DRD": (DRD + ["./bugs"], ["normal"], GRIND),
    }
else:
    rows = ["unlock", "lock", "timedlock"]
    quiet = ["env", "TSAN_OPTIONS=report_mutex_bugs=0"]
    cols = {
        "TSan": (TSAN + ["./probe_tsan"], [], RACE),
        "TSan-quiet": (quiet + TSAN + ["./probe_tsan"], [], RACE),
        "Helgrind": (HELGRIND + ["./probe"], [], GRIND),
        "DRD": (DRD + ["./probe"], [], GRIND),
    }


def run(job):
    (head, tail, pattern), row = job
    r = subprocess.run(["timeout", "5", *head, row, *tail], text=True,
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    text = re.sub(r"^==\d+== ?", "", r.stdout, flags=re.M)
    found = re.search(pattern, text, re.M)
    if head[0] == "valgrind":  # its own count must agree with the pattern
        errors = int(re.search(r"ERROR SUMMARY: (\d+)", text)[1])
        assert (errors > 0) == bool(found), text
    answers = re.search(r"^answers: .*", text, re.M)
    first = found and re.sub("0x[0-9a-fA-F]+", "ADDR", found[0])
    return first, r.returncode == 124, answers and answers[0]


print(f"{'':14}" + "".join(f"{c:>18}" for c in cols))
samples, answers = [], Counter()
with ThreadPoolExecutor(4) as pool:
    for row in rows:
        line = f"{row:14}"
        for name, col in cols.items():
            done = list(pool.map(run, [(col, row)] * RUNS))
            seen = Counter(d[0] for d in done if d[0])
            hung = sum(d[1] for d in done)
            answers.update(d[2] for d in done if d[2])
            cell = f"{sum(seen.values())}/{RUNS}" + (f" hang {hung}" if hung else "")
            line += f"{cell:>18}"
            if seen:
                text, count = seen.most_common(1)[0]
                samples.append((row, name, count, text))
        print(line, flush=True)
print()
print("most common first report, and in how many runs:")
for row, name, count, text in samples:
    print(f"{row:13} {name:11} {count:2}x  {text}")
for text, count in answers.items():
    print(f"{text} in {count} runs")
```

</details>

<details>
<summary>Output</summary>

```bash
for p in bugs probe; do
    g++ -std=c++17 -O2 -g -Wall -Wextra -pthread $p.cpp -o $p
    g++ -std=c++17 -O2 -g -fsanitize=thread -Wall -Wextra -pthread ./$p.cpp -o ${p}_tsan
done
python3 matrix.py bugs
# ->                           NORMAL        ERRORCHECK              TSan          Helgrind               DRD
# -> none                        0/20              0/20              0/20              0/20              0/20
# -> relock              0/20 hang 20             20/20      0/20 hang 20     20/20 hang 20     20/20 hang 20
# -> wrong_thread                0/20             20/20             20/20             20/20             20/20
# -> free                        0/20             20/20             20/20             20/20             20/20
# -> cond                        0/20             20/20             20/20             20/20             20/20
# -> dead_owner                  0/20              0/20              0/20             20/20             20/20
# -> abba                        0/20              0/20             20/20             20/20              0/20
# -> race                        0/20              0/20             20/20             20/20             20/20
# ->
# -> most common first report, and in how many runs:
# -> relock        ERRORCHECK  20x  lock again: EDEADLK
# -> relock        Helgrind    20x  Thread #1: Attempt to re-lock a non-recursive lock I already hold
# -> relock        DRD         20x  Recursive locking not allowed: mutex ADDR, recursion count 1, owner 1.
# -> wrong_thread  ERRORCHECK  20x  unlock: EPERM
# -> wrong_thread  TSan        20x  WARNING: ThreadSanitizer: unlock of an unlocked mutex (or by a wrong thread)
# -> wrong_thread  Helgrind    20x  Thread #2 unlocked lock at ADDR currently held by thread #1
# -> wrong_thread  DRD         20x  Mutex not locked by calling thread: mutex ADDR, recursion count 1, owner 1.
# -> free          ERRORCHECK  20x  unlock: EPERM
# -> free          TSan        20x  WARNING: ThreadSanitizer: unlock of an unlocked mutex (or by a wrong thread)
# -> free          Helgrind    20x  Thread #1 unlocked a not-locked lock at ADDR
# -> free          DRD         20x  Mutex not locked: mutex ADDR, recursion count 0, owner 0.
# -> cond          ERRORCHECK  20x  cond_timedwait: EPERM
# -> cond          TSan        20x  WARNING: ThreadSanitizer: unlock of an unlocked mutex (or by a wrong thread)
# -> cond          Helgrind    20x  Thread #1: pthread_cond_{timed}wait called with un-held mutex
# -> cond          DRD         20x  Mutex not locked: mutex ADDR, recursion count 0, owner 0.
# -> dead_owner    Helgrind    20x  Thread #2: Exiting thread still holds 1 lock
# -> dead_owner    DRD         20x  Mutex still locked at thread exit: mutex ADDR, recursion count 1, owner 2.
# -> abba          TSan        20x  WARNING: ThreadSanitizer: lock-order-inversion (potential deadlock)
# -> abba          Helgrind    20x  Thread #3: lock order "ADDR before ADDR" violated
# -> race          TSan        20x  WARNING: ThreadSanitizer: data race
# -> race          Helgrind    20x  Possible data race during read of size 8 at ADDR by thread #3
# -> race          DRD         20x  Conflicting load by thread 3 at ADDR size 8
python3 matrix.py probe
# ->                             TSan        TSan-quiet          Helgrind               DRD
# -> unlock                     20/20              0/20             20/20             20/20
# -> lock                        0/20              0/20             20/20             20/20
# -> timedlock                   0/20              0/20             20/20             20/20
# ->
# -> most common first report, and in how many runs:
# -> unlock        TSan        20x  WARNING: ThreadSanitizer: unlock of an unlocked mutex (or by a wrong thread)
# -> unlock        Helgrind    20x  Thread #1 unlocked a not-locked lock at ADDR
# -> unlock        DRD         20x  Mutex not locked: mutex ADDR, recursion count 0, owner 0.
# -> lock          Helgrind    20x  Thread #1: Attempt to re-lock a non-recursive lock I already hold
# -> lock          DRD         20x  Recursive locking not allowed: mutex ADDR, recursion count 1, owner 1.
# -> timedlock     Helgrind    20x  Thread #1's call to pthread_mutex_timedlock failed
# -> timedlock     DRD         20x  Recursive locking not allowed: mutex ADDR, recursion count 1, owner 1.
# -> answers: 0 1 in 240 runs
valgrind -q --tool=helgrind ./probe timedlock 2>&1 | grep -A1 'call to' | cut -d' ' -f2-
# -> Thread #1's call to pthread_mutex_timedlock failed
# ->    with error code 35 (EDEADLK: Resource deadlock would occur)
```

</details>

Mọi ô của bảng đầu trong Output đều là 0/20 hoặc 20/20, nên bảng dưới đây ghi gọn lại:

<div align="center">

| Lỗi | Chế độ | `NORMAL` | `ERRORCHECK` | TSan | Helgrind | DRD |
|:---|:---|:---|:---|:---|:---|:---|
| Lock lại | `relock` | Treo | Báo | Treo, không báo | Báo, rồi treo | Báo, rồi treo |
| Unlock mutex của thread khác | `wrong_thread` | Không báo | Báo | Báo | Báo | Báo |
| Unlock mutex tự do | `free` | Không báo | Báo | Báo | Báo | Báo |
| Chờ condition variable khi không giữ mutex | `cond` | Không báo | Báo | Báo | Báo | Báo |
| Thread kết thúc khi còn giữ mutex | `dead_owner` | Không báo | Không báo | Không báo | Báo | Báo |
| Hai thread lock hai mutex ngược thứ tự | `abba` | Không báo | Không báo | Báo | Báo | Không báo |
| Sửa dữ liệu mà không lock | `race` | Không báo | Không báo | Báo | Báo | Báo |

</div>

- **Mutex kiểm lỗi thấy bốn lỗi đầu, vì ở đó có một lời gọi sai.** Ba lỗi cuối thì không có lời gọi nào sai. Ở `dead_owner`, thread thiếu một lần unlock. Ở `abba`, hai thread chạy lần lượt nên mọi lần lock đều hợp lệ. Ở `race`, thread quên lock không gọi hàm mutex nào.
- **TSan của GCC 11.4 không báo lock lại: chương trình treo mà TSan không in gì.** Trước mỗi lần lock, TSan chạy bộ dò deadlock, trừ khi chủ là chính thread gọi ([`tsan_rtl_mutex.cpp`, dòng 147-154](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/tsan/tsan_rtl_mutex.cpp#L147-L154)). Ở ca này nó bỏ qua, rồi gọi hàm lock thật, và hàm đó chờ mãi.
- **Mutex kiểm lỗi bù được đúng chỗ đó.** Dưới TSan, chủ lock lại một mutex kiểm lỗi vẫn nhận `EDEADLK` (dòng `lock` ở mục 12.2). Vì vậy bản build với TSan cũng nên dùng loại kiểm lỗi.
- **Chỉ Helgrind và DRD thấy `dead_owner`.** Cả hai báo lúc thread kết thúc: nó còn giữ một lock.
- **TSan và Helgrind thấy `abba` dù lần chạy đó không deadlock.** Cả hai lưu thứ tự lock vào một đồ thị, và báo khi đồ thị có chu trình ([`sanitizer_deadlock_detector.h`, dòng 199-206](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/sanitizer_common/sanitizer_deadlock_detector.h#L199-L206), [manual của Helgrind, dòng 214-218](https://sourceware.org/git/?p=valgrind.git;a=blob;f=helgrind/docs/hg-manual.xml;hb=VALGRIND_3_18_1#l214)). DRD thì không báo, và danh sách lỗi trong manual của nó cũng không có lỗi này ([manual của DRD, từ dòng 863](https://sourceware.org/git/?p=valgrind.git;a=blob;f=drd/docs/drd-manual.xml;hb=VALGRIND_3_18_1#l863)).

### 12.2. Báo lỗi trên code đúng

Code đúng mà dựa vào mã trả về của mutex kiểm lỗi thì vẫn có thể bị công cụ báo lỗi. Chương trình thứ hai ở mục 12.1 hỏi "mình có đang giữ mutex không" theo ba cách. Lời gọi nào thành công thì chương trình làm thao tác ngược lại ngay, để mutex về trạng thái cũ. Mỗi cách hỏi hai lần: lúc mutex tự do, và lúc thread đang giữ nó. Cả 240 lần chạy đều trả lời đúng, là dòng `answers: 0 1` trong Output. Các công cụ thì phản ứng khác nhau:

<div align="center">

| Hỏi bằng | Dấu hiệu | TSan | Helgrind | DRD |
|:---|:---|:---|:---|:---|
| `unlock` | `EPERM` khi không giữ | Báo | Báo | Báo |
| `lock` | `EDEADLK` khi đang giữ | Không báo | Báo | Báo |
| `timedlock`, hạn đã qua | `EDEADLK` khi đang giữ | Không báo | Báo | Báo |

</div>

- **TSan kiểm lần unlock trước khi gọi glibc.** Lúc báo lỗi, nó chưa biết lời gọi sẽ bị từ chối với `EPERM` ([`sanitizer_common_interceptors.inc`, dòng 4252-4260](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/sanitizer_common/sanitizer_common_interceptors.inc#L4252-L4260)). Với `lock` và `timedlock` thì nó đợi lời gọi thành công rồi mới ghi nhận chủ mới ([dòng 4238-4250](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/sanitizer_common/sanitizer_common_interceptors.inc#L4238-L4250), [`tsan_interceptors_posix.cpp`, dòng 1263-1270](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/tsan/tsan_interceptors_posix.cpp#L1263-L1270)).
- **Helgrind báo cả khi một hàm pthread trả về mã lỗi.** Nó làm vậy kể cả khi tự nó không thấy gì sai ([manual của Helgrind, dòng 134-138](https://sourceware.org/git/?p=valgrind.git;a=blob;f=helgrind/docs/hg-manual.xml;hb=VALGRIND_3_18_1#l134)). Với `timedlock`, nó chỉ bỏ qua `ETIMEDOUT` ([`hg_intercepts.c`, dòng 1089-1092](https://sourceware.org/git/?p=valgrind.git;a=blob;f=helgrind/hg_intercepts.c;hb=VALGRIND_3_18_1#l1089)).
- **DRD coi `timedlock` của chủ là lock lại.** Nó kiểm lời gọi này như kiểm `lock` ([`drd_pthread_intercepts.c`, dòng 1001-1002](https://sourceware.org/git/?p=valgrind.git;a=blob;f=drd/drd_pthread_intercepts.c;hb=VALGRIND_3_18_1#l1001), [`drd_mutex.c`, dòng 280-292](https://sourceware.org/git/?p=valgrind.git;a=blob;f=drd/drd_mutex.c;hb=VALGRIND_3_18_1#l280)).

`held_by_me()` ở mục 9.1 cũng gọi `timedlock` với hạn đã qua. Suy ra TSan không báo nó, còn Helgrind và DRD sẽ báo mỗi khi thread gọi nó lúc đang giữ mutex. Lab chỉ chạy chương trình ở trên, không chạy chính class đó.

`TSAN_OPTIONS=report_mutex_bugs=0` tắt được báo lỗi của TSan ở hàng `unlock` (cột `TSan-quiet` trong Output của mục 12.1). Nhưng cờ này tắt luôn báo lỗi cho lần unlock sai thật ([`tsan_rtl_mutex.cpp`, dòng 222-226](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/tsan/tsan_rtl_mutex.cpp#L222-L226)). Vì vậy nên hỏi bằng `timedlock`, đừng hỏi bằng `unlock`.

### 12.3. Thời gian chạy

Chương trình dưới đây lock, tăng một biến đếm, rồi unlock, lặp lại trên một thread ghim vào CPU 6. Script chạy nó 10 lần theo từng cách, và in thời gian của một cặp lock và unlock. Dưới TSan, Helgrind và DRD, chương trình dùng mutex thường:

<details>
<summary>Code (cost.cpp)</summary>

```cpp
// Price of one lock/unlock pair around a counter, on one thread pinned to CPU 6.
// Prints ns per pair. Build and run:
//   g++ -std=c++17 -O2 -g -Wall -Wextra -pthread cost.cpp -o cost
//   ./cost normal|errorcheck PAIRS
#include <pthread.h>
#include <sched.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

pthread_mutex_t mtx;
long counter = 0;

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    int type = std::string(argv[1]) == "normal" ? PTHREAD_MUTEX_NORMAL
                                                : PTHREAD_MUTEX_ERRORCHECK;
    long pairs = std::atol(argv[2]);
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, type);
    pthread_mutex_init(&mtx, &attr);

    std::thread worker([pairs] {
        cpu_set_t set;
        CPU_ZERO(&set);
        CPU_SET(6, &set);
        pthread_setaffinity_np(pthread_self(), sizeof set, &set);
        auto start = std::chrono::steady_clock::now();
        for (long i = 0; i < pairs; ++i) {
            pthread_mutex_lock(&mtx);
            ++counter;
            pthread_mutex_unlock(&mtx);
        }
        std::chrono::duration<double, std::nano> spent =
            std::chrono::steady_clock::now() - start;
        std::printf("%.1f\n", spent.count() / pairs);
    });
    worker.join();
    return counter == pairs ? 0 : 1;
}
```

</details>

<details>
<summary>Code (cost.py)</summary>

```python
# Times ./cost under every tool: 10 separate runs each, one at a time.
#   python3 cost.py
import statistics
import subprocess

RUNS = 10
TOOLS = {  # command, mutex type, pairs per run
    "NORMAL": (["./cost"], "normal", 10_000_000),
    "ERRORCHECK": (["./cost"], "errorcheck", 10_000_000),
    "TSan": (["setarch", "-R", "./cost_tsan"], "normal", 1_000_000),
    "Helgrind": (["valgrind", "-q", "--tool=helgrind", "./cost"], "normal", 100_000),
    "DRD": (["valgrind", "-q", "--tool=drd", "./cost"], "normal", 100_000),
}

times = {name: [] for name in TOOLS}
for _ in range(RUNS):  # interleaved, so a busy moment hits every tool
    for name, (head, kind, pairs) in TOOLS.items():
        cmd = ["flock", "/tmp/lab.lock", *head, kind, str(pairs)]
        r = subprocess.run(cmd, text=True, capture_output=True, check=True)
        assert not r.stderr, r.stderr
        times[name].append(float(r.stdout))

base = statistics.median(times["NORMAL"])
print(f"{'ns per pair':11}{'median':>9}{'min':>9}{'max':>9}{'ratio':>7}")
for name, ns in times.items():
    mid = statistics.median(ns)
    ratio = mid / base
    print(f"{name:11}{mid:9.0f}{min(ns):9.0f}{max(ns):9.0f}"
          f"{ratio:7.{1 if ratio < 10 else 0}f}")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -g -Wall -Wextra -pthread cost.cpp -o cost
g++ -std=c++17 -O2 -g -fsanitize=thread -Wall -Wextra -pthread ./cost.cpp -o cost_tsan
python3 cost.py
# -> ns per pair   median      min      max  ratio
# -> NORMAL            19       17       26    1.0
# -> ERRORCHECK        22       20       28    1.2
# -> TSan             258      217      341     13
# -> Helgrind        8876     7680    12146    461
# -> DRD            13759    10136    15615    715
```

</details>

- **Cạnh ba công cụ, giá của mutex kiểm lỗi gần như không đáng kể.** Trung vị của một cặp là 22 ns, so với 19 ns của mutex thường. Hai khoảng min-max chồng lên nhau, nên khoảng chênh thật phải đo bằng cách khác (mục 11).
- **TSan làm một cặp chậm đi cỡ 10 lần.** Mỗi lời gọi lock và unlock đi qua một hàm chen vào (interceptor) của TSan. Ngoài việc gọi glibc, hàm đó cập nhật trạng thái mà TSan tự giữ cho mutex ([`sanitizer_common_interceptors.inc`, dòng 4238-4260](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/sanitizer_common/sanitizer_common_interceptors.inc#L4238-L4260), [`tsan_rtl_mutex.cpp`, dòng 158-211](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/tsan/tsan_rtl_mutex.cpp#L158-L211)).
- **Helgrind làm nó chậm đi cỡ 500 lần, DRD cỡ 700 lần.** Valgrind không cho CPU chạy thẳng chương trình. Nó chạy chương trình trên một CPU giả lập, và mỗi công cụ chèn thêm code kiểm của mình vào đó ([manual của Valgrind, dòng 52-57](https://sourceware.org/git/?p=valgrind.git;a=blob;f=docs/xml/manual-core.xml;hb=VALGRIND_3_18_1#l52)).
- **Đây là ca xấu của cả ba công cụ.** Chương trình đo gần như chỉ có lock và unlock. Manual của DRD ghi rằng phần lớn chương trình chậm đi từ 20 tới 50 lần, và chậm rõ nhất khi lock và unlock thường xuyên ([manual của DRD, dòng 1586-1589](https://sourceware.org/git/?p=valgrind.git;a=blob;f=drd/docs/drd-manual.xml;hb=VALGRIND_3_18_1#l1586)).

Máy còn chạy việc khác trong lúc đo, nên chỉ đọc các tỉ lệ này theo bậc độ lớn. Các nguyên nhân thì lấy từ source và tài liệu, lab không đo riêng từng phần.

Từ phạm vi phát hiện và thời gian chạy, mỗi cách có một chỗ dùng:

<div align="center">

| Cách | Nên dùng khi |
|:---|:---|
| Mutex kiểm lỗi | Mọi bản debug và mọi lần test, kể cả bản build với TSan |
| TSan | Một bản build riêng để chạy test, tìm data race và lock ngược thứ tự |
| Helgrind, DRD | Không build lại được chương trình |

</div>

Cả bốn đều chỉ thấy những đường code được chạy tới.

## 13. Quan hệ với các loại mutex khác

`PTHREAD_MUTEX_ERRORCHECK` là một giá trị của `pthread_mutexattr_settype()`, nên nó loại trừ các loại khác cũng đặt bằng hàm này. Các thuộc tính còn lại của attribute thì ghép được. Mục 7 của [mutex.md](../../mutex.md) so sánh các loại nói chung.

Bảng dưới đây cho biết loại hay tính năng nào đi cùng được với mutex kiểm lỗi:

<div align="center">

| Loại hoặc tính năng | Đi cùng mutex kiểm lỗi | Note |
|:---|:---|:---|
| Đệ quy | Không, là một loại khác | [recursive_mutex.md](../recursive_mutex/recursive_mutex.md) |
| Thích nghi | Không, là một loại khác | [adaptive.md](../adaptive/adaptive.md) |
| Có hẹn giờ | Được | [timed_mutex.md](../timed_mutex/timed_mutex.md) |
| Robust | Được | [robust.md](../robust/robust.md) |
| PI, PP | Được | [priority.md](../priority/priority.md) |
| Dùng chung giữa process | Được | [process_shared_mutex.md](../process_shared_mutex/process_shared_mutex.md) |
| Đọc-ghi | Không có loại này | [shared_mutex.md](../shared_mutex/shared_mutex.md) |
| Spinlock | Không | [spinlock.md](../spinlock/spinlock.md) |

</div>

- **Mutex có hẹn giờ báo ngay.** Chủ nhận `EDEADLK`, không đợi tới hạn chót (mục 4.1).
- **Robust, PI và PP làm `trylock` của chủ đổi mã.** Chủ nhận `EDEADLK` thay cho `EBUSY` (mục 4.3). Với PI, deadlock giữa hai thread làm process dừng bằng assertion (mục 7.1).
- **Mutex dùng chung cần các process ở cùng PID namespace.** Lý do là phép so dựa vào TID (mục 8 của [process_shared_mutex.md](../process_shared_mutex/process_shared_mutex.md)).
- **Lock đọc-ghi của glibc tự kiểm một phần.** Thread đang giữ lock ghi mà lock lại thì nhận `EDEADLK`. Thread đang giữ lock đọc mà xin lock ghi thì treo (mục 4.1 của [shared_mutex.md](../shared_mutex/shared_mutex.md)).
- **Spinlock không ghi chủ.** Với `pthread_spinlock_t` của glibc, lock lại thì quay mãi (mục 4.2 của [spinlock.md](../spinlock/spinlock.md)).

## 14. Đối chiếu trên Windows

Mục này lấy từ tài liệu của Microsoft và source của MSVC STL. Note này không chạy thử gì trên Windows.

Windows không có mutex nào tên là kiểm lỗi. Phép so chủ nằm ở hai chỗ khác: trong `std::mutex` của MSVC, và trong công cụ Application Verifier. Bảng dưới đây cho biết ba lỗi dùng sai ở mục 2 ra sao với ba loại lock của Windows:

<div align="center">

| Lỗi | `std::mutex` của MSVC | `SRWLOCK`, chế độ exclusive | `CRITICAL_SECTION` |
|:---|:---|:---|:---|
| Lock lại | `lock()` ném `resource_deadlock_would_occur`, `try_lock()` trả `false` ([`mutex`, dòng 51-55](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/mutex#L51-L55), [65-68](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/mutex#L65-L68)) | Deadlock ([tài liệu](https://learn.microsoft.com/en-us/windows/win32/sync/slim-reader-writer--srw--locks)) | Vào tiếp, vì loại này đệ quy (mục 14 của [recursive_mutex.md](../recursive_mutex/recursive_mutex.md)) |
| Unlock khi thread khác đang giữ | Bản debug dừng bằng assertion, bản release không kiểm ([`mutex.cpp`, dòng 149-152](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/src/mutex.cpp#L149-L152), [22-28](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/src/mutex.cpp#L22-L28)) | Khi chạy với Application Verifier thì dừng với `INVALID_OWNER` | Lỗi, có thể làm thread khác chờ mãi ([tài liệu](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-leavecriticalsection)) |
| Unlock khi không ai giữ | Như ô trên | [Trang tài liệu về `SRWLOCK`](https://learn.microsoft.com/en-us/windows/win32/sync/slim-reader-writer--srw--locks) không nói riêng | Khi chạy với Application Verifier thì dừng với `LOCK_OVER_RELEASED` |

</div>

- **`std::mutex` của MSVC so chủ khi lock, kể cả ở bản release.** Nó ghi TID của chủ và một bộ đếm. Chủ lock lại thì bộ đếm lên 2, bị trừ lại, và lời gọi trả về mã bận ([`mutex.cpp`, dòng 91-96](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/src/mutex.cpp#L91-L96), [124-142](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/src/mutex.cpp#L124-L142)). Chuẩn C++ gọi ca này là UB, và tài liệu của Microsoft cũng chỉ nói vậy ([tài liệu](https://learn.microsoft.com/en-us/cpp/standard-library/mutex-class-stl#lock)). Exception đó vì vậy là lựa chọn của bản cài.
- **Cùng một lỗi cho hai hậu quả trên hai hệ điều hành.** Lock lại một `std::mutex` thì ném exception với MSVC, và treo với libstdc++ (mục 3.2). Code dùng chung cho hai hệ điều hành cần được test trên cả hai.
- **`std::mutex` của MSVC không cho hỏi ai đang giữ nó.** `native_handle()` đã bị bỏ khỏi bản này ([`mutex`, dòng 74](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/mutex#L74)). Muốn có `assert_held()` như ở mục 9 thì class bọc phải tự ghi chủ, theo thuật toán ở mục 5.1.
- **Application Verifier kiểm lock của một chương trình đã build.** Đó cũng là việc của thư viện ở mục 10. Ngoài hai mã trong bảng, công cụ này còn dừng khi `SRWLOCK` bị lock lại (`RECURSIVE_ACQUIRE`), và khi thread gọi `LeaveCriticalSection` mà không giữ critical section nào (`THREAD_NOT_LOCK_OWNER`) ([danh sách mã dừng](https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/application-verifier-stop-codes-basics)).

Mục 9 của [mutex.md](../../mutex.md) đối chiếu `std::mutex` và các lock còn lại của Windows.

## 15. Ứng dụng trên Linux

### 15.1. Hàm `*Locked()` trong SMC của MDD

**Bài toán.** SMC (SmartTouch Console) là một thiết bị của MetaDefender Drive. Nó cắm vào PC và đóng vai một ổ USB. Kernel Linux gọi mỗi vai như vậy là một USB gadget. Muốn đổi vai, hay muốn ghi vào image mà ổ USB đó đang đưa ra, SMC chạy các script gỡ và gắn gadget. Code gọi các thao tác này là OTG (USB On-The-Go). Hai script không được chạy xen nhau, nên class `OtgManager` giữ một mutex quanh mọi thao tác này ([`OtgManager.h`, dòng 32-36](code/mdd/smc/OtgManager.h#L32-L36)):

```cpp
    // Serializes all OTG operations so each method's check-then-act is atomic and the underlying
    // scripts never interleave. Not held across MddOtgPauseGuard, so SS can still switch mid-write.
    // Plain (non-recursive) std::mutex: methods that call another OTG op internally use the *Locked()
    // helpers below instead of re-locking.
    mutable std::mutex otgMutex_;
```

Quanh `otgMutex_` có hai điều kiện ngược nhau:

- **Hàm `*Locked()` đòi người gọi đang giữ mutex.** `OtgManager` có bốn hàm như vậy ([dòng 52](code/mdd/smc/OtgManager.h#L52), [57-61](code/mdd/smc/OtgManager.h#L57-L61)). Ba hàm trong số đó chạy script, nên gọi chúng mà không giữ mutex thì hai script có thể chồng lên nhau.
- **`updateReadyToScan()` đòi người gọi không giữ mutex.** Hàm này dựng lại màn hình chính, nên nó hỏi ngược `isMddOtgRunning()` ([`systemInfo.cpp`, dòng 1286](code/mdd/smc/systemInfo.cpp#L1286)). Mà `isMddOtgRunning()` thì tự lock ([`OtgManager.cpp`, dòng 269-272](code/mdd/smc/OtgManager.cpp#L269-L272)). Gọi nó khi đang giữ mutex là lock lại.

`pauseMddOtg()` chạm cả hai điều kiện. Nó tạm ngừng ổ USB trước khi image bị ghi ([dòng 422-439](code/mdd/smc/OtgManager.cpp#L422-L439)):

```cpp
    {
        std::lock_guard lock(otgMutex_);
        if (mddOtgPauseDepth_++ == 0) {
            // ...
            if (OtgUtils::getConfiguredOtg() == OtgDevice::MetaDefenderDrive) {
                parkOtgOnBusyLocked();
            }
            becamePaused = true;
        }
    }
    // Outside the lock (updateReadyToScan re-locks via isMddOtgRunning): the image is now being
    // ...
    if (becamePaused) {
        SystemInfo::getInstance().updateReadyToScan();
    }
```

Hình dưới đây vẽ hai đường gọi đó. Đường thứ hai đi vòng qua một class khác rồi quay về chính mutex này:

<p align="center">
  <img src="images/otg_calls.svg" alt="pauseMddOtg lock mutex rồi gọi parkOtgOnBusyLocked bên trong critical section. Sau khi unlock, nó gọi updateReadyToScan của SystemInfo, hàm này gọi ngược isMddOtgRunning, và isMddOtgRunning tự lock mutex">
</p>

Trong `OtgManager.cpp`, 12 lời gọi hàm `*Locked()` đều nằm dưới lock (dòng 55, 56, 143, 153, 167, 172, 200, 233, 248, 413, 429 và 496). Cả 5 lời gọi `updateReadyToScan()` thì nằm ngoài (dòng 68, 222, 265, 438 và 461). Hai điều kiện đó được ghi trong tên hàm và trong comment. Người viết lời gọi thứ 13 cần biết mình có gọi đúng chỗ không, trước khi chương trình tới tay người dùng.

**Cách làm.** Với `checked_mutex` ở mục 9.1, cả hai điều kiện thành phép kiểm lúc chạy:

- Hàm `*Locked()` gọi `assert_held()` ở dòng đầu.
- `updateReadyToScan()` không cần sửa gì. Ai gọi nó khi đang giữ mutex thì `lock()` ném exception.

Chương trình dưới đây là một mô hình thu gọn của `OtgManager` và màn hình chính:

- `run_script()` đứng thay cho script, và ghi lại lúc bắt đầu, lúc kết thúc.
- `pause()` tăng bộ đếm `pauses`, `resume()` giảm nó. Khi `pauses` khác 0, `switch_to_ncm()`, hàm đổi sang vai card mạng, trả về ngay mà không chạy script.
- Lỗi `inside` gọi `update_ready()` khi còn giữ mutex.
- Lỗi `nolock` gọi `park_locked()` mà không lock.

Mỗi bản chạy với `std::mutex` và với `checked_mutex`, một lần với một thread và 20 lần với bốn thread:

<details>
<summary>Code (otg.cpp)</summary>

```cpp
// A small model of two opposite rules around one mutex: park_locked() needs the
// caller to hold it, update_ready() needs the caller not to hold it. Shows what
// breaking each rule does with std::mutex and with checked_mutex.
//   g++ -std=c++17 -O2 -g -Wall -Wextra -pthread otg.cpp -o otg
//   ./otg <std|checked> <correct|inside|nolock> <threads>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "checked_mutex.hpp"

using steady = std::chrono::steady_clock;
using namespace std::chrono_literals;

enum class mistake { none, inside, nolock };

std::mutex log_mtx;  // guards the two logs below, not the scripts
std::vector<std::pair<steady::time_point, steady::time_point>> scripts;
std::vector<std::string> errors;

// Stands for a shell script that must never run next to another one.
void run_script() {
    auto begin = steady::now();
    std::this_thread::sleep_for(2ms);
    auto end = steady::now();
    std::lock_guard guard(log_mtx);
    scripts.emplace_back(begin, end);
}

template <class mutex_type>
class otg_manager;

template <class mutex_type>
class home_screen {
public:
    explicit home_screen(otg_manager<mutex_type>& o) : otg(o) {}
    // The caller must not hold the mutex of otg: is_running() locks it.
    void update_ready() { ready = otg.is_running(); }

private:
    otg_manager<mutex_type>& otg;
    std::atomic<bool> ready{false};
};

template <class mutex_type>
class otg_manager {
public:
    explicit otg_manager(mistake m) : bug(m) {}

    bool is_running() {
        std::lock_guard guard(mtx);
        return running;
    }
    void park() {
        std::lock_guard guard(mtx);
        park_locked();
    }
    void switch_to_ncm() {
        {
            std::lock_guard guard(mtx);
            if (pauses > 0) return;
            park_locked();
            run_script();
            running = true;
        }
        screen.update_ready();
    }
    void pause() {
        std::unique_lock guard(mtx);
        if (pauses++ == 0) park_locked();
        if (bug != mistake::inside) guard.unlock();  // mistake 1: still locked below
        screen.update_ready();
    }
    void resume() {
        {
            std::lock_guard guard(mtx);
            if (--pauses == 0) {
                run_script();
                running = true;
            }
        }
        screen.update_ready();
    }
    void unplug() {
        std::unique_lock guard(mtx, std::defer_lock);
        if (bug != mistake::nolock) guard.lock();  // mistake 2: not locked below
        park_locked();
    }

private:
    // The caller must hold mtx.
    void park_locked() {
        if constexpr (std::is_same_v<mutex_type, checked_mutex>) mtx.assert_held();
        run_script();
        running = false;
    }

    mutex_type mtx;
    int pauses = 0;
    bool running = false;
    const mistake bug;
    home_screen<mutex_type> screen{*this};
};

template <class mutex_type>
int run(mistake bug, int count) {
    otg_manager<mutex_type> otg(bug);
    std::atomic<int> finished{0};
    const char* names[] = {"unplug", "switch_to_ncm", "pause/resume", "park"};
    auto work = [&](int id) {
        for (int i = 0; i < 20; ++i) {
            int step = (id + i) % 4;
            try {
                switch (step) {
                    case 0: otg.unplug(); break;
                    case 1: otg.switch_to_ncm(); break;
                    case 2: otg.pause(); otg.resume(); break;
                    case 3: otg.park(); break;
                }
            } catch (const std::system_error& e) {
                std::lock_guard guard(log_mtx);
                errors.push_back(std::string(names[step]) + ": " + e.what());
            }
        }
        ++finished;
    };
    std::vector<std::thread> threads;
    for (int id = 0; id < count; ++id) threads.emplace_back(work, id);

    auto deadline = steady::now() + 3s;
    while (finished < count && steady::now() < deadline) std::this_thread::sleep_for(5ms);
    if (finished < count) {
        std::printf("after 3 s: %d of %d threads still blocked\n", count - finished, count);
        std::fflush(stdout);
        std::_Exit(1);
    }
    for (auto& t : threads) t.join();

    std::sort(scripts.begin(), scripts.end());
    int overlaps = 0;
    auto last_end = steady::time_point::min();
    for (auto [begin, end] : scripts) {
        if (begin < last_end) ++overlaps;
        last_end = std::max(last_end, end);
    }
    std::printf("scripts %zu overlaps %d exceptions %zu\n", scripts.size(), overlaps, errors.size());
    if (!errors.empty()) std::printf("first exception: %s\n", errors[0].c_str());
    return 0;
}

int main(int argc, char** argv) {
    if (argc != 4) return 2;
    std::string name = argv[2];
    mistake bug = name == "inside" ? mistake::inside : name == "nolock" ? mistake::nolock : mistake::none;
    int count = std::atoi(argv[3]);
    return std::string(argv[1]) == "std" ? run<std::mutex>(bug, count) : run<checked_mutex>(bug, count);
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
# Runs one case 20 times with 4 threads and counts the outcomes.
#   bash run.sh <std|checked> <correct|inside|nolock>
for i in $(seq 20); do
    text=$(./otg "$1" "$2" 4 2>&1)
    echo "exit $? $(echo "$text" | tr '\n' ' ')"
done | awk -v name="$1 $2" '
    { runs[$2]++ }
    /overlaps/ { n++; o = $6; if (n == 1 || o < min) min = o; if (o > max) max = o; if (o > 0) bad++; exc[$8]++ }
    /still blocked/ { split($0, part, ": "); sub(/ $/, "", part[2]); blocked[part[2]]++ }
    /not held/ { sub(/^exit [0-9]+ /, ""); sub(/ $/, ""); held[$0]++ }
    END {
        print name ":"
        for (c in runs) print "  exit status " c ": " runs[c] " runs"
        if (n) print "  runs with overlapping scripts: " bad + 0 ", overlaps per run: " min "-" max + 0
        for (e in exc) print "  exceptions per run: " e " (" exc[e] " runs)"
        for (b in blocked) print "  " b ": " blocked[b] " runs"
        for (h in held) print "  " h ": " held[h] " runs"
    }'
```

</details>

<details>
<summary>Code (bt.sh)</summary>

```bash
# Runs one case with one thread under gdb and prints the call chain that ends in
# checked_mutex, then the scripts that ran before the stop.
#   bash bt.sh <inside|nolock>
gdb -batch -ex 'set debuginfod enabled off' -ex 'catch throw' -ex run \
    -ex 'bt -frame-arguments none' -ex 'print scripts' \
    --args ./otg checked "$1" 1 2>&1 |
    grep -E '^#.*(checked_mutex|otg_manager|home_screen)|^checked_mutex:|^\$1' |
    sed -E 's/0x[0-9a-f]+ in //; s| at .*/| at |; s/(length [0-9]+),.*/\1/'
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -g -Wall -Wextra -pthread otg.cpp -o otg
ulimit -c 0
./otg std correct 1; echo "exit status $?"
# -> scripts 30 overlaps 0 exceptions 0
# -> exit status 0
./otg std inside 1; echo "exit status $?"
# -> after 3 s: 1 of 1 threads still blocked
# -> exit status 1
./otg std nolock 1; echo "exit status $?"
# -> scripts 30 overlaps 0 exceptions 0
# -> exit status 0
./otg checked correct 1; echo "exit status $?"
# -> scripts 30 overlaps 0 exceptions 0
# -> exit status 0
./otg checked inside 1; echo "exit status $?"
# -> scripts 13 overlaps 0 exceptions 5
# -> first exception: pause/resume: lock: Resource deadlock avoided
# -> exit status 0
./otg checked nolock 1; echo "exit status $?"
# -> checked_mutex: not held by the calling thread in: park_locked
# -> bash: line 15: 1292096 Aborted                 (core dumped) ./otg checked nolock 1
# -> exit status 134
for c in correct inside nolock; do bash run.sh std $c; done
# -> std correct:
# ->   exit status 0: 20 runs
# ->   runs with overlapping scripts: 0, overlaps per run: 0-0
# ->   exceptions per run: 0 (20 runs)
# -> std inside:
# ->   exit status 1: 20 runs
# ->   4 of 4 threads still blocked: 20 runs
# -> std nolock:
# ->   exit status 0: 20 runs
# ->   runs with overlapping scripts: 20, overlaps per run: 19-25
# ->   exceptions per run: 0 (20 runs)
for c in correct inside nolock; do bash run.sh checked $c; done
# -> checked correct:
# ->   exit status 0: 20 runs
# ->   runs with overlapping scripts: 0, overlaps per run: 0-0
# ->   exceptions per run: 0 (20 runs)
# -> checked inside:
# ->   exit status 0: 20 runs
# ->   runs with overlapping scripts: 0, overlaps per run: 0-0
# ->   exceptions per run: 20 (20 runs)
# -> checked nolock:
# ->   exit status 134: 20 runs
# ->   checked_mutex: not held by the calling thread in: park_locked: 20 runs
bash bt.sh inside
# -> #1  checked_mutex::lock (this=...) at checked_mutex.hpp:29
# -> #2  std::lock_guard<checked_mutex>::lock_guard (__m=..., this=...) at std_mutex.h:229
# -> #3  otg_manager<checked_mutex>::is_running (this=...) at otg.cpp:60
# -> #4  home_screen<checked_mutex>::update_ready (this=...) at otg.cpp:47
# -> #5  otg_manager<checked_mutex>::pause (this=...) at otg.cpp:81
# -> #6  run<checked_mutex>(mistake, int)::{lambda(int)#1}::operator()(int) const (__closure=..., id=...) at otg.cpp:126
# -> $1 = std::vector of length 4
bash bt.sh nolock
# -> checked_mutex: not held by the calling thread in: park_locked
# -> #5  checked_mutex::fail (what=..., why=...) at checked_mutex.hpp:62
# -> #6  checked_mutex::assert_held (caller=..., this=...) at checked_mutex.hpp:52
# -> #7  otg_manager<checked_mutex>::park_locked (this=...) at otg.cpp:102
# -> #8  otg_manager<checked_mutex>::unplug (this=...) at otg.cpp:96
# -> #9  run<checked_mutex>(mistake, int)::{lambda(int)#1}::operator()(int) const (__closure=..., id=...) at otg.cpp:124
# -> $1 = std::vector of length 0
```

</details>

Bảng dưới đây gom các ca đó. Mã 134 là 128 + 6, tức process bị dừng bằng `SIGABRT`:

<div align="center">

| Ca | `std::mutex` | `checked_mutex` |
|:---|:---|:---|
| Bản đúng | 0 lần script chồng nhau | 0 lần script chồng nhau, 0 exception |
| `inside`, một thread | Treo, không có thông báo | 5 exception, chương trình chạy hết |
| `inside`, bốn thread | Cả bốn thread treo, ở cả 20 lần chạy | 20 exception mỗi lần chạy |
| `nolock`, một thread | Output giống hệt bản đúng | Dừng ở `assert_held()`, mã 134 |
| `nolock`, bốn thread | 19-25 lần script chồng nhau, ở cả 20 lần chạy | Dừng ở `assert_held()`, ở cả 20 lần chạy |

</div>

- **Thiếu lock là lỗi khó thấy hơn.** Với `std::mutex`, test một thread cho output giống hệt bản đúng, còn test bốn thread thì không có thông báo nào. `assert_held()` thấy nó ngay ở lần gọi đầu tiên, kể cả khi chỉ có một thread, vì nó hỏi về mutex chứ không chờ hậu quả.
- **Stack của `inside` cho thấy cả đường vòng.** `pause()` gọi `update_ready()`, hàm này gọi `is_running()`, rồi tới `lock()`. Đọc riêng class `otg_manager` thì không thấy lần lock lại này, vì nó đi qua class `home_screen`.
- **Exception chỉ ra lỗi, không làm chương trình đúng trở lại.** Bản `inside` với một thread chỉ chạy 13 script thay vì 30. Exception thoát khỏi `pause()` sau khi `pauses` đã tăng, và `resume()` bị bỏ qua. `pauses` không về 0, nên `switch_to_ncm()` từ đó trả về sớm.

Phép kiểm chỉ thấy những đường code được chạy tới. Vì vậy nó đi cùng với test, không thay cho test. Mục 9.4 nói cách chỉ bật nó ở bản debug.

### 15.2. Báo cáo crash của Redis

**Bài toán.** Khi Redis crash, handler của `SIGSEGV` ghi một báo cáo vào log rồi để process kết thúc. Báo cáo có thanh ghi, stack và trạng thái của server. Handler chạy trong một process đã hỏng, nên nó phải phân biệt ba ca:

- **Lần crash đầu tiên.** Handler in báo cáo đầy đủ.
- **Báo cáo tự nó crash.** Nó có thể đọc phải vùng nhớ đã hỏng, và in lại từ đầu thì sẽ crash ở đúng chỗ cũ. Handler phải chuyển sang một bản rút gọn.
- **Thread khác crash trong lúc báo cáo đang in.** Thread đó phải chờ, để hai báo cáo không xen vào nhau.

**Cách làm.** Redis lock một mutex kiểm lỗi ở đầu handler. Một lời gọi `pthread_mutex_lock()` trả lời được cả ba ca ([`debug.c`, dòng 2782-2797](https://github.com/redis/redis/blob/8.12.2/src/debug.c#L2782-L2797), [2864-2871](https://github.com/redis/redis/blob/8.12.2/src/debug.c#L2864-L2871)):

<div align="center">

| `pthread_mutex_lock()` | Nghĩa là | Handler làm gì |
|:---|:---|:---|
| Trả `0` | Lần crash đầu tiên | In báo cáo đầy đủ |
| Trả `EDEADLK` | Chính thread này đang in báo cáo thì crash | In bản rút gọn |
| Không trả về | Thread khác đang in báo cáo | Chờ, cho tới khi process kết thúc |

</div>

Handler không unlock. In xong thì nó đặt lại hành động mặc định của signal và gửi lại signal đó cho process ([dòng 2957-2964](https://github.com/redis/redis/blob/8.12.2/src/debug.c#L2957-L2964)). Hình dưới đây vẽ ca khó nhất, khi cả hai việc xảy ra cùng lúc. Thread T crash, in báo cáo, rồi crash lần nữa. Thread U crash trong lúc T đang in:

<p align="center">
  <img src="images/crash_report.svg" alt="Thread T crash, lock trả 0, in báo cáo, crash lần nữa, lock trả EDEADLK, in bản rút gọn rồi kết thúc process. Thread U crash sau T, chờ ở lời gọi lock và kết thúc cùng process">
</p>

Chương trình dưới đây dựng lại bước lock ở đầu handler, và so mutex kiểm lỗi với bốn cách khác. Báo cáo có bốn bước, và bước 4 crash được. `nested` là khi báo cáo tự crash. `two` là khi hai thread crash cùng lúc. `both` là cả hai. Ba script đi kèm làm ba việc, theo thứ tự: chạy từng ca nhiều lần rồi đếm kết quả, đếm số báo cáo lồng nhau mà stack chứa được, và cho thấy thread đang chờ kết thúc ra sao:

<details>
<summary>Code (crash_report.cpp)</summary>

```cpp
// A SIGSEGV handler prints a report in four steps, and a step of the report can
// crash too. The guard at the top of the handler has three cases to tell apart:
// the first crash, a crash inside the report, and a crash in another thread.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread crash_report.cpp -o crash_report
//   ./crash_report none|normal|recursive|errorcheck|atomic nested|two|both [bad step, 1-4]

#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <thread>

pthread_mutex_t normal = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t recursive = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
pthread_mutex_t errorcheck = PTHREAD_ERRORCHECK_MUTEX_INITIALIZER_NP;
pthread_mutex_t* door = nullptr;  // the mutex chosen by the first argument

bool use_atomic = false;
std::atomic<pid_t> reporter{0};  // TID of the thread that crashed first
static_assert(std::atomic<pid_t>::is_always_lock_free);

volatile char* read_only;  // writing here raises SIGSEGV
int bad_step = 0;          // this step of the full report crashes, 0: none does
std::atomic<int> waiting{0};
thread_local const char* name = "?";

// 0: first crash. EDEADLK: this thread is already reporting. Another thread waits.
int enter() {
    if (door) return pthread_mutex_lock(door);
    if (use_atomic) {
        pid_t self = gettid(), first = 0;
        if (reporter.compare_exchange_strong(first, self)) return 0;
        if (first == self) return EDEADLK;
        for (;;) pause();
    }
    return 0;
}

void say(const char* text, const char* more = "") {
    char line[80];
    strcpy(line, name);
    strcat(line, "  ");
    strcat(line, text);
    strcat(line, more);
    strcat(line, "\n");
    if (write(STDOUT_FILENO, line, strlen(line)) < 0) _exit(1);
}

void on_crash(int sig, siginfo_t*, void*) {
    int rc = enter();
    say("report starts, guard returned ", strerrorname_np(rc));
    if (rc == EDEADLK) {
        say("short report: crashed while reporting");
    } else {
        const char* steps[] = {"1 registers", "2 stack", "3 server info", "4 plugins"};
        for (int i = 1; i <= 4; ++i) {
            if (i == bad_step) *read_only = 1;
            say(steps[i - 1]);
        }
    }
    say("report ends");
    signal(sig, SIG_DFL);  // no unlock: the process ends here
    kill(getpid(), sig);
}

void crash(const char* who, int threads) {
    name = who;
    ++waiting;
    while (waiting < threads) {}  // both threads crash together
    *read_only = 1;
}

int main(int argc, char** argv) {
    if (argc < 3) return 2;
    std::string guard = argv[1], scene = argv[2];
    std::map<std::string, pthread_mutex_t*> mutexes{
        {"normal", &normal}, {"recursive", &recursive}, {"errorcheck", &errorcheck}};
    if (mutexes.count(guard)) door = mutexes[guard];
    use_atomic = guard == "atomic";
    if (scene != "two") bad_step = argc > 3 ? atoi(argv[3]) : 4;
    int threads = scene == "nested" ? 1 : 2;
    read_only = static_cast<char*>(mmap(nullptr, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));

    struct sigaction act{};
    act.sa_sigaction = on_crash;
    act.sa_flags = SA_SIGINFO | SA_NODEFER;  // SIGSEGV may arrive inside its own handler
    sigaction(SIGSEGV, &act, nullptr);

    std::thread t(crash, "T", threads);
    if (threads == 2) std::thread(crash, "U", threads).detach();
    t.join();
}
```

</details>

<details>
<summary>Code (tally.py)</summary>

```python
# Runs ./crash_report many times for every guard and scene, and sorts the outputs.
# clean:      only one thread printed, and its last line is "report ends"
# mixed:      the lines switch between T and U more than once
# unfinished: a thread printed something, and its last line is not "report ends"
# Run: python3 tally.py
import collections
import subprocess

print("guard       scene   runs  exit      reports started  got EDEADLK  clean  mixed  unfinished")
for scene, runs in ("nested", 20), ("two", 100), ("both", 20):
    for guard in "none", "normal", "recursive", "errorcheck", "atomic":
        exits, started, count = collections.Counter(), [], collections.Counter()
        for _ in range(runs):
            r = subprocess.run(["timeout", "1", "./crash_report", guard, scene], stdout=subprocess.PIPE, text=True)
            lines = r.stdout.splitlines()
            last = {line[0]: line[3:] for line in lines}  # the last line of each thread
            finished = all(text == "report ends" for text in last.values())
            exits[r.returncode if r.returncode >= 0 else 128 - r.returncode] += 1
            started.append(sum("report starts" in line for line in lines))
            count["edeadlk"] += "EDEADLK" in r.stdout
            count["clean"] += len(last) == 1 and finished
            switches = sum(a[0] != b[0] for a, b in zip(lines, lines[1:]))
            count["mixed"] += switches > 1
            count["unfinished"] += not finished
        codes = " ".join(f"{code} x{n}" for code, n in exits.items())
        low, high = min(started), max(started)
        span = f"{low}" if low == high else f"{low}-{high}"
        print(f"{guard:11} {scene:6} {runs:5}  {codes:8}  {span:>15}  {count['edeadlk']:11}  {count['clean']:5}"
              f"  {count['mixed']:5}  {count['unfinished']:10}")
```

</details>

<details>
<summary>Code (stack.sh)</summary>

```bash
#!/bin/bash
# Counts the reports that fit in the thread stack before the kernel cannot push one
# more signal frame. Run: ./stack.sh
for kib in 8192 4096 2048; do
    ulimit -S -s $kib  # std::thread takes this size for its stack
    n=$(for i in $(seq 5); do ./crash_report recursive nested | grep -c "report starts"; done | sort -u | paste -sd,)
    echo "stack $kib KiB: $n reports"
    [ "$last_n" ] && echo "  $(( (last_kib - kib) * 1024 / (last_n - n) )) bytes per report"
    last_kib=$kib last_n=$n
done
```

</details>

<details>
<summary>Code (waiter.sh)</summary>

```bash
#!/bin/bash
# T and U crash together, traced. Shows how the thread that waits at the guard ends.
# The PID column becomes the role of the thread. Run: ./waiter.sh
# "; true" keeps strace itself from ending with the same signal.
strace -f -qq -e trace=futex,kill -o trace.txt sh -c './crash_report errorcheck two > /dev/null; true' 2> /dev/null
awk 'NR == FNR { if (/FUTEX_WAIT_PRIVATE/) role[$1] = "waiter"; if (/kill\(/) role[$1] = "reporter"; next }
     /FUTEX_WAIT_PRIVATE|kill\(|killed by/ {
         who = $1 in role ? role[$1] : "main"
         sub(/^[0-9]+ +/, ""); sub(/0x[0-9a-f]+/, "ADDR"); sub(/kill\([0-9]+/, "kill(PID")
         printf "%-9s %s\n", who, $0 }' trace.txt trace.txt
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread crash_report.cpp -o crash_report
prlimit --core=1:1 --pid $$  # the kernel does not start a core dump helper at this limit
./crash_report errorcheck nested | cat
# -> T  report starts, guard returned 0
# -> T  1 registers
# -> T  2 stack
# -> T  3 server info
# -> T  report starts, guard returned EDEADLK
# -> T  short report: crashed while reporting
# -> T  report ends
./crash_report recursive nested | sed -n '1,9p'
# -> T  report starts, guard returned 0
# -> T  1 registers
# -> T  2 stack
# -> T  3 server info
# -> T  report starts, guard returned 0
# -> T  1 registers
# -> T  2 stack
# -> T  3 server info
# -> T  report starts, guard returned 0
./crash_report none two | cat
# -> T  report starts, guard returned 0
# -> T  1 registers
# -> U  report starts, guard returned 0
# -> T  2 stack
# -> T  3 server info
# -> T  4 plugins
# -> U  1 registers
# -> T  report ends
# -> U  2 stack
# -> U  3 server info
# -> U  4 plugins
# -> U  report ends
python3 tally.py
# -> guard       scene   runs  exit      reports started  got EDEADLK  clean  mixed  unfinished
# -> none        nested    20  139 x20              2471            0      0      0          20
# -> normal      nested    20  124 x20                 1            0      0      0          20
# -> recursive   nested    20  139 x20              2471            0      0      0          20
# -> errorcheck  nested    20  139 x20                 2           20     20      0           0
# -> atomic      nested    20  139 x20                 2           20     20      0           0
# -> none        two      100  139 x100              1-2            0      1     94           1
# -> normal      two      100  139 x100                1            0    100      0           0
# -> recursive   two      100  139 x100                1            0    100      0           0
# -> errorcheck  two      100  139 x100                1            0    100      0           0
# -> atomic      two      100  139 x100                1            0    100      0           0
# -> none        both      20  139 x20         4045-4920            0      0     20          20
# -> normal      both      20  124 x20                 1            0      0      0          20
# -> recursive   both      20  139 x20              2471            0      0      0          20
# -> errorcheck  both      20  139 x20                 2           20     20      0           0
# -> atomic      both      20  139 x20                 2           20     20      0           0
for step in 1 2 3 4; do
    for i in $(seq 20); do ./crash_report errorcheck nested $step | sed -n 's/.*guard returned //p' | paste -sd' '; done |
        sort | uniq -c | sed "s/^/bad step $step:/"
done
# -> bad step 1:     20 0 EDEADLK
# -> bad step 2:     20 0 EDEADLK
# -> bad step 3:     20 0 EDEADLK
# -> bad step 4:     20 0 EDEADLK
for i in $(seq 20); do ./crash_report errorcheck nested | md5sum; done | sort | uniq -c
# ->      20 4b3938ff08509e3554975bbfa1e1a299  -
./stack.sh
# -> stack 8192 KiB: 2471 reports
# -> stack 4096 KiB: 1235 reports
# ->   3393 bytes per report
# -> stack 2048 KiB: 616 reports
# ->   3387 bytes per report
./waiter.sh
# -> waiter    futex(ADDR, FUTEX_WAIT_PRIVATE, 2, NULL <unfinished ...>
# -> reporter  kill(PID, SIGSEGV)          = 0
# -> reporter  +++ killed by SIGSEGV +++
# -> waiter    +++ killed by SIGSEGV +++
# -> main      +++ killed by SIGSEGV +++
```

</details>

Bảng dưới đây gom kết quả của script đếm. "Đúng" nghĩa là chỉ một thread in, và báo cáo có dòng kết thúc:

<div align="center">

| Cách chặn | `nested`, 20 lần | `two`, 100 lần | `both`, 20 lần |
|:---|:---|:---|:---|
| Không có gì | 2471 báo cáo dở dang mỗi lần | 94 lần hai báo cáo xen nhau | Hai thread cùng lặp |
| Mutex thường | Treo | Đúng | Treo |
| Mutex đệ quy | 2471 báo cáo dở dang mỗi lần | Đúng | 2471 báo cáo dở dang mỗi lần |
| Mutex kiểm lỗi | Đúng | Đúng | Đúng |
| Biến atomic giữ TID | Đúng | Đúng | Đúng |

</div>

- **Mutex thường không trả lời được ca thứ hai.** T chờ chính nó, và báo cáo dừng ở bước 3.
- **Mutex đệ quy trả `0` cho cả hai lần crash.** Handler vì vậy không biết mình đang lồng. Nó in lại báo cáo đầy đủ, crash ở đúng bước cũ, và cứ thế cho tới khi hết stack. Redis có dùng một mutex đệ quy ngay cạnh, nhưng cho một câu hỏi khác: chỉ để không treo khi signal tới giữa lúc in dòng mở đầu ([dòng 2873-2876](https://github.com/redis/redis/blob/8.12.2/src/debug.c#L2873-L2876)).
- **2471 là số báo cáo vừa một stack 8 MiB.** Mỗi báo cáo lồng nhau để lại trên stack một khung của handler và một khung signal do kernel ghi, tổng cộng 3393 byte. Stack mặc định là 8192 KiB, và 8 388 608 / 3393 = 2472, gần bằng số đo được. Stack nhỏ đi một nửa thì số báo cáo cũng còn một nửa: 1235, rồi 616. Hết chỗ cho khung kế tiếp thì kernel kết thúc process bằng `SIGSEGV`, nên mã thoát là 139, tức 128 + 11.
- **Thread đang chờ kết thúc cùng process.** `FUTEX_WAIT` của nó không trả về, và mọi thread đều dừng vì `SIGSEGV`.
- **Biến atomic làm được cùng việc đó.** `compare_exchange` ghi TID của thread crash đầu tiên. Đọc thấy TID của chính mình là ca thứ hai, thấy TID khác là ca thứ ba.

Lab thứ hai chạy chính Redis 8.12.2, không sửa dòng nào. Source là [tarball của tag `8.12.2`](https://github.com/redis/redis/archive/refs/tags/8.12.2.tar.gz), build bằng `make -j4 MALLOC=libc`, rồi `make -C tests/modules crash.so`. Muốn chạy lại thì chép `redis-server`, `redis-cli` và `crash.so` vào thư mục lab.

Lệnh `DEBUG SEGFAULT` gây lần crash đầu. Module test `crash.so` có sẵn trong source của Redis, và nó gây lần crash thứ hai ở bước in thông tin module. Khối code thứ nhất dưới đây là một thư viện `LD_PRELOAD` chỉ dùng cho lab này. Nó đổi đúng một đầu vào, là loại của mutex ở đầu handler. Script chạy server, gây crash, rồi đếm các dòng chính trong log. Tham số thứ hai của nó là hạn chót của cả báo cáo, tính bằng giây:

<details>
<summary>Code (as_type.cpp)</summary>

```cpp
// For this lab only: an LD_PRELOAD library that turns PTHREAD_MUTEX_ERRORCHECK into
// the type named by LAB_TYPE. Every other type passes through unchanged.
// Build:
//   g++ -std=c++17 -O2 -Wall -Wextra -shared -fPIC as_type.cpp -o as_type.so

#include <dlfcn.h>
#include <pthread.h>

#include <cstdlib>
#include <cstring>

extern "C" int pthread_mutexattr_settype(pthread_mutexattr_t* attr, int type) noexcept {
    using function = int (*)(pthread_mutexattr_t*, int);
    static auto real = reinterpret_cast<function>(dlsym(RTLD_NEXT, "pthread_mutexattr_settype"));
    const char* want = getenv("LAB_TYPE");
    if (type == PTHREAD_MUTEX_ERRORCHECK && want) {
        if (strcmp(want, "normal") == 0) type = PTHREAD_MUTEX_NORMAL;
        if (strcmp(want, "recursive") == 0) type = PTHREAD_MUTEX_RECURSIVE;
    }
    return real(attr, type);
}
```

</details>

<details>
<summary>Code (crash_redis.sh)</summary>

```bash
#!/bin/bash
# Crashes one real redis-server. DEBUG SEGFAULT is the first crash. The module crash.so
# (Redis' own test module) crashes again in the module step of the bug report.
# Run: ./crash_redis.sh LOG DEADLINE_SECONDS [VAR=value ...]   (variables for the server)
# Prints the exit status, the time from the first crash to the end, and how often
# each line is in the log.
export LC_ALL=C
log=$1 deadline=$2
shift 2
rm -f "$log"
env "$@" ./redis-server --bind 127.0.0.1 --port 7391 --save "" --logfile "$log" \
    --enable-debug-command yes --loadmodule ./crash.so segfault &
until ./redis-cli -p 7391 ping; do sleep 0.1; done > /dev/null 2>&1
./redis-cli -p 7391 debug set-crash-watchdog-timeout "$deadline" > /dev/null
start=$EPOCHREALTIME
./redis-cli -p 7391 debug segfault > /dev/null 2>&1
wait $!
status=$? end=$EPOCHREALTIME
count() { grep -c "$1" "$log"; }
awk -v a="$start" -v b="$end" -v s=$status 'BEGIN { printf "exit %d after %5.2f s: ", s, b - a }'
echo "START $(count 'BUG REPORT START'), crashed by signal $(count 'crashed by signal')," \
     "in handler $(count 'Crashed running signal handler'), END $(count 'BUG REPORT END')," \
     "watchdog $(count 'CRASH WATCHDOG')"
```

</details>

<details>
<summary>Output</summary>

```bash
sha256sum redis-8.12.2.tar.gz
# -> b38d5d37bd6de9310070efa6575af9198b3cbbe89c1f4ebd38661767f0654d55  redis-8.12.2.tar.gz
./redis-server --version | grep -o -E 'v=[0-9.]+|malloc=[a-z]+' | paste -sd' '
# -> v=8.12.2 malloc=libc
g++ -std=c++17 -O2 -Wall -Wextra -shared -fPIC as_type.cpp -o as_type.so
prlimit --core=1:1 --pid $$
for i in $(seq 5); do ./crash_redis.sh plain.log 2 2> /dev/null; done
# -> exit 139 after  0.01 s: START 1, crashed by signal 2, in handler 1, END 1, watchdog 0
# -> exit 139 after  0.01 s: START 1, crashed by signal 2, in handler 1, END 1, watchdog 0
# -> exit 139 after  0.01 s: START 1, crashed by signal 2, in handler 1, END 1, watchdog 0
# -> exit 139 after  0.01 s: START 1, crashed by signal 2, in handler 1, END 1, watchdog 0
# -> exit 139 after  0.01 s: START 1, crashed by signal 2, in handler 1, END 1, watchdog 0
grep -o -E 'BUG REPORT START|crashed by signal: [0-9]+, si_code: [0-9]+|Crashed running signal.*|MODULES INFO OUTPUT|BUG REPORT END' plain.log
# -> BUG REPORT START
# -> crashed by signal: 11, si_code: 2
# -> MODULES INFO OUTPUT
# -> Crashed running signal handler. Providing reduced version of recursive crash report.
# -> crashed by signal: 11, si_code: 2
# -> BUG REPORT END
for i in $(seq 5); do ./crash_redis.sh same.log 2 LD_PRELOAD=./as_type.so LAB_TYPE=errorcheck 2> /dev/null; done
# -> exit 139 after  0.01 s: START 1, crashed by signal 2, in handler 1, END 1, watchdog 0
# -> exit 139 after  0.05 s: START 1, crashed by signal 2, in handler 1, END 1, watchdog 0
# -> exit 139 after  0.02 s: START 1, crashed by signal 2, in handler 1, END 1, watchdog 0
# -> exit 139 after  0.02 s: START 1, crashed by signal 2, in handler 1, END 1, watchdog 0
# -> exit 139 after  0.01 s: START 1, crashed by signal 2, in handler 1, END 1, watchdog 0
for i in $(seq 5); do ./crash_redis.sh normal.log 2 LD_PRELOAD=./as_type.so LAB_TYPE=normal 2> /dev/null; done
# -> exit 134 after  2.00 s: START 1, crashed by signal 1, in handler 0, END 0, watchdog 1
# -> exit 134 after  2.00 s: START 1, crashed by signal 1, in handler 0, END 0, watchdog 1
# -> exit 134 after  2.00 s: START 1, crashed by signal 1, in handler 0, END 0, watchdog 1
# -> exit 134 after  2.00 s: START 1, crashed by signal 1, in handler 0, END 0, watchdog 1
# -> exit 134 after  2.00 s: START 1, crashed by signal 1, in handler 0, END 0, watchdog 1
grep -o -E 'BUG REPORT START|crashed by signal: [0-9]+, si_code: [0-9]+|Crashed running signal.*|MODULES INFO OUTPUT|BUG REPORT END|CRASH WATCHDOG.*timeout' normal.log
# -> BUG REPORT START
# -> crashed by signal: 11, si_code: 2
# -> MODULES INFO OUTPUT
# -> CRASH WATCHDOG: crash report exceeded its timeout
(sleep 1.5; echo "main thread sleeps in: $(cat /proc/$(pgrep -n -x redis-server)/wchan)") & ./crash_redis.sh normal.log 2 LD_PRELOAD=./as_type.so LAB_TYPE=normal 2> /dev/null
# -> main thread sleeps in: futex_wait_queue
# -> exit 134 after  2.00 s: START 1, crashed by signal 1, in handler 0, END 0, watchdog 1
for i in $(seq 5); do ./crash_redis.sh recursive.log 2 LD_PRELOAD=./as_type.so LAB_TYPE=recursive 2> /dev/null; done
# -> exit 134 after  2.00 s: START 1, crashed by signal 203, in handler 0, END 0, watchdog 1
# -> exit 134 after  2.00 s: START 1, crashed by signal 177, in handler 0, END 0, watchdog 1
# -> exit 134 after  2.01 s: START 1, crashed by signal 193, in handler 0, END 0, watchdog 1
# -> exit 134 after  2.00 s: START 1, crashed by signal 176, in handler 0, END 0, watchdog 1
# -> exit 134 after  2.00 s: START 1, crashed by signal 182, in handler 0, END 0, watchdog 1
for i in $(seq 5); do ./crash_redis.sh recursive.log 30 LD_PRELOAD=./as_type.so LAB_TYPE=recursive 2> /dev/null; done
# -> exit 139 after 29.58 s: START 1, crashed by signal 2290, in handler 0, END 0, watchdog 0
# -> exit 134 after 30.02 s: START 1, crashed by signal 2178, in handler 0, END 0, watchdog 1
# -> exit 134 after 30.00 s: START 1, crashed by signal 2044, in handler 0, END 0, watchdog 1
# -> exit 139 after 27.93 s: START 1, crashed by signal 2290, in handler 0, END 0, watchdog 0
# -> exit 139 after 23.80 s: START 1, crashed by signal 2288, in handler 0, END 0, watchdog 0
```

</details>

Bảng dưới đây gom các lần chạy, mỗi hàng 5 lần. Mã 139 nghĩa là process dừng vì `SIGSEGV`, còn mã 134 nghĩa là nó dừng vì `SIGABRT` của `abort()`:

<div align="center">

| Loại mutex | Hạn chót | Số lần crash | Bản rút gọn | Dòng kết thúc báo cáo | Process kết thúc |
|:---|---:|---:|:---|:---|:---|
| Kiểm lỗi, Redis nguyên bản | 2 s | 2 | Có | Có | Mã 139, sau 0.01 s |
| Kiểm lỗi, đặt qua thư viện | 2 s | 2 | Có | Có | Mã 139, sau 0.01-0.05 s |
| Thường | 2 s | 1 | Không | Không | Mã 134, lúc hết hạn |
| Đệ quy | 2 s | 176-203 | Không | Không | Mã 134, lúc hết hạn |
| Đệ quy | 30 s | 2044-2290 | Không | Không | 3 lần mã 139, 2 lần mã 134 |

</div>

Cùng một chương trình và cùng một lần crash, chỉ mutex kiểm lỗi cho báo cáo có bản rút gọn và có dòng kết thúc. Hạn chót là lớp bảo vệ thứ hai: hết hạn thì Redis gọi `abort()`, nên hai loại kia cũng không treo mãi ([dòng 66-70](https://github.com/redis/redis/blob/8.12.2/src/debug.c#L66-L70), [77-106](https://github.com/redis/redis/blob/8.12.2/src/debug.c#L77-L106)). Ở hàng cuối, ba lần có mã 139 dừng ở gần cùng một số lần crash, 2288-2290. Suy ra đó là lúc stack hết trước hạn chót, như ở mô hình.

Mục 7.4 cho thấy lock trong signal handler không an toàn, và `pthread_mutex_lock()` cũng không nằm trong bảng async-signal-safe của POSIX. Cách làm này chấp nhận được nhờ bốn điều kiện cùng đúng:

- **Process đằng nào cũng kết thúc.** Không có code nào phải chạy tiếp sau handler.
- **Mutex chỉ được lock trong handler, và không ai unlock.** Handler vì vậy không ngắt một đoạn code thường đang giữ mutex này.
- **Lần crash lồng tới sau khi lock đã trả về.** Một lệnh của báo cáo gây ra nó, và lúc đó chủ đã được ghi. Ở mục 7.4 thì signal tới được cả lúc mutex đã bị lấy mà chủ chưa được ghi.
- **Cả báo cáo có hạn chót.** Mặc định là 30 giây.

Thiếu một trong bốn điều kiện thì đừng làm theo. Code mới nên dùng bản biến atomic. Thao tác trên biến atomic lock-free và `pause()` đều được POSIX cho phép trong handler ([POSIX XSH 2.4.3](https://pubs.opengroup.org/onlinepubs/9799919799/functions/V2_chap02.html#tag_16_04_03)). TID thì lấy bằng `gettid()`, một system call riêng của Linux.

Lab chỉ thử những lần crash do chính lệnh của process gây ra. Nó không thử `SIGSEGV` do process khác gửi tới, và không thử hai thread của Redis cùng crash.

## 16. Ứng dụng trên Windows

### 16.1. Hai nửa của một lần cập nhật trong DTK

**Bài toán.** DTK (MetaDefender Drive Toolkit) là chương trình Windows để tạo và cập nhật ổ MetaDefender Drive. Một lần cập nhật có hai nửa: chính toolkit, và image của ổ. Mỗi nửa có một trạng thái riêng, như "checking" hay "completed". Màn hình hỏi trạng thái chung bằng `UnifiedStatusJson()`. Hàm này đọc cả hai nửa ([`FlashManager.cpp`, dòng 5542-5559](code/dtk/FlashManager.cpp#L5542-L5559)):

- Còn nửa nào bận thì trả "running".
- Không nửa nào bận hay lỗi, và có nửa đã xong, thì trả "completed".
- Khi không còn nửa nào bận, hàm xóa cờ `_unified_running`, để người dùng được bắt đầu lần cập nhật khác.

Khi toolkit không có gì để cập nhật, worker phải ghi hai việc: nửa toolkit đã xong, và nửa image bắt đầu. Nếu worker ghi nửa toolkit trước, một lần đọc trạng thái có thể rơi vào giữa hai lần ghi. Lúc ấy toolkit đã xong còn image chưa bắt đầu, nên không nửa nào bận. Màn hình sẽ báo "completed" khi image chưa chạy bước nào.

**Cách làm.** Worker ghi cả hai nửa trong một critical section ([dòng 5224-5232](code/dtk/FlashManager.cpp#L5224-L5232)):

```cpp
			std::lock_guard<std::mutex> lock(_unified_mtx);
			if (_unified_generation.load() == generation) {
				if (image_install) {
					SetHalfStageLocked(_unified_image, "image_install", 100, "");
				} else if (image_download || image_extract) {
					SetHalfStageLocked(_unified_image, "image_verify_package", 0, "");
				}
			}
			SetHalfStageLocked(_unified_toolkit, "completed", 100, "");
```

Code vừa ghi trong một critical section, vừa ghi nửa image trước. Lab ở cuối mục này xét riêng tác dụng của từng điều. Mỗi lần bắt đầu hay hủy một lần cập nhật thì `_unified_generation` tăng. Phép so với `generation` vì vậy cho worker biết nó còn thuộc lần cập nhật đang chạy không ([`FlashManager.h`, dòng 407-410](code/dtk/FlashManager.h#L407-L410)).

Hình dưới đây so hai cách ghi, với một lần đọc trạng thái tới giữa chừng:

<p align="center">
  <img src="images/update_halves.svg" alt="Ghi bằng hai critical section: lần đọc trạng thái xen vào giữa, thấy toolkit xong và image chưa bắt đầu, nên trả completed sai. Ghi bằng một critical section: lần đọc phải chờ, rồi thấy cả hai lần ghi và trả running">
</p>

Ghi hai lần dưới một lock thì cần một hàm không tự lock. `FlashManager` có cả hai bản. `SetHalfStage()` lock rồi gọi `SetHalfStageLocked()` ([dòng 5005-5009](code/dtk/FlashManager.cpp#L5005-L5009)). Bản `Locked` đòi người gọi đang giữ mutex, như comment của nó ghi ([`FlashManager.h`, dòng 389-390](code/dtk/FlashManager.h#L389-L390)). Cả 10 lời gọi hàm đó đều nằm dưới lock (dòng 5008, 5018, 5164, 5195, 5197, 5227, 5229, 5232, 5434 và 5455). Gọi nhầm bản tự lock ở trong critical section thì thành lock lại.

Chương trình dưới đây là mô hình thu gọn của hai nửa đó, chạy trên Linux. Một thread đọc trạng thái liên tục, còn worker ghi hai nửa trong 100 000 vòng, theo ba cách:

- `two`: hai critical section, toolkit trước.
- `swap`: hai critical section, image trước.
- `one`: một critical section cho cả hai.

Trong mô hình, image không bao giờ xong, nên mọi câu trả lời "completed" đều sai. `wrong_rounds` đếm số vòng mà cờ `running` bị xóa nhầm. Hai chế độ `nested` gọi nhầm bản tự lock trong critical section:

<details>
<summary>Code (halves.cpp)</summary>

```cpp
// An update has two halves, toolkit and image. A reader that finds no busy half reports
// "completed" and clears the running flag. When the toolkit has nothing to do, the worker
// makes two writes: toolkit done, image started. Can the reader get in between them?
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread halves.cpp -o halves
//   ./halves two | swap | one | nested_std | nested_checked
#include <atomic>
#include <cstdio>
#include <future>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>

#include "checked_mutex.hpp"

enum half { toolkit, image };

template <class mutex_type>
class update_state {
public:
    void start() {
        std::lock_guard<mutex_type> lock(mtx);
        set_half_locked(toolkit, "checking");
        set_half_locked(image, "idle");
        running = true;
    }
    void set_half(half which, const std::string& stage) {
        std::lock_guard<mutex_type> lock(mtx);
        set_half_locked(which, stage);
    }
    // One critical section for both writes.
    void hand_over() {
        std::lock_guard<mutex_type> lock(mtx);
        set_half_locked(toolkit, "completed");
        set_half_locked(image, "image_verify");
    }
    // The mistake: set_half() locks the mutex that this function already holds.
    void hand_over_nested() {
        std::lock_guard<mutex_type> lock(mtx);
        set_half(toolkit, "completed");
        set_half(image, "image_verify");
    }
    std::string status() {
        std::lock_guard<mutex_type> lock(mtx);
        if (!settled(toolkit) || !settled(image)) return "running";
        running = false;
        return "completed";
    }
    bool is_running() {
        std::lock_guard<mutex_type> lock(mtx);
        return running;
    }

private:
    // The caller holds mtx.
    void set_half_locked(half which, const std::string& stage) { stages[which] = stage; }
    bool settled(half which) { return stages[which] == "idle" || stages[which] == "completed"; }

    mutex_type mtx;
    std::string stages[2];
    bool running = false;
};

// The image never finishes here, so every "completed" answer is wrong.
void race(const std::string& mode) {
    const int rounds = 100000;
    update_state<std::mutex> state;
    std::atomic<bool> done{false};
    long reads = 0, wrong_reads = 0, wrong_rounds = 0;
    state.start();
    std::thread reader([&] {
        while (!done) {
            ++reads;
            if (state.status() == "completed") ++wrong_reads;
        }
    });
    for (int i = 0; i < rounds; ++i) {
        state.start();
        if (mode == "two") {
            state.set_half(toolkit, "completed");
            state.set_half(image, "image_verify");
        } else if (mode == "swap") {
            state.set_half(image, "image_verify");
            state.set_half(toolkit, "completed");
        } else {
            state.hand_over();
        }
        if (!state.is_running()) ++wrong_rounds;
    }
    done = true;
    reader.join();
    std::printf("%s rounds %d reads %ld wrong_reads %ld wrong_rounds %ld\n", mode.c_str(), rounds,
                reads, wrong_reads, wrong_rounds);
}

template <class mutex_type>
void nested() {
    update_state<mutex_type> state;
    state.start();
    try {
        state.hand_over_nested();
    } catch (const std::system_error& e) {
        bool same = e.code() == std::errc::resource_deadlock_would_occur;
        std::printf("caught: %s\n", e.what());
        std::printf("code %d, resource_deadlock_would_occur: %s\n", e.code().value(), same ? "yes" : "no");
    }
    auto other = std::async(std::launch::async, [&] { return state.status(); });
    std::printf("status() from another thread: %s\n", other.get().c_str());
}

int main(int argc, char** argv) {
    std::string mode = argc > 1 ? argv[1] : "two";
    if (mode == "nested_std") nested<std::mutex>();
    else if (mode == "nested_checked") nested<checked_mutex>();
    else race(mode);
}
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# Reads the lines of "halves two|swap|one" on stdin and prints median (min-max) over the runs.
import statistics
import sys

runs = [line.split() for line in sys.stdin]
line = f"{runs[0][0]}: {len(runs)} runs, {runs[0][2]} rounds each"
for column in (4, 6, 8):
    values = [int(run[column]) for run in runs]
    line += f"; {runs[0][column - 1]} {statistics.median(values):.0f} ({min(values)}-{max(values)})"
print(line)
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread halves.cpp -o halves
for i in 1 2 3; do ./halves two; done
# -> two rounds 100000 reads 379834 wrong_reads 102957 wrong_rounds 42589
# -> two rounds 100000 reads 280278 wrong_reads 71331 wrong_rounds 26827
# -> two rounds 100000 reads 325900 wrong_reads 91318 wrong_rounds 40645
for mode in two swap one; do for i in $(seq 20); do ./halves $mode; done | python3 sum.py; done
# -> two: 20 runs, 100000 rounds each; reads 305396 (211145-375643); wrong_reads 73503 (42459-103391); wrong_rounds 31596 (14255-42117)
# -> swap: 20 runs, 100000 rounds each; reads 345738 (221604-456928); wrong_reads 0 (0-0); wrong_rounds 0 (0-0)
# -> one: 20 runs, 100000 rounds each; reads 234558 (154922-348126); wrong_reads 0 (0-0); wrong_rounds 0 (0-0)
timeout 2 strace -qq -e trace=futex ./halves nested_std; echo "exit $?"
# -> futex(0x7fff1e810640, FUTEX_WAIT_PRIVATE, 2, NULL <detached ...>
# -> exit 124
for i in $(seq 20); do timeout 1 ./halves nested_std; echo "exit $?"; done | sort | uniq -c
# ->      20 exit 124
./halves nested_checked; echo "exit $?"
# -> caught: lock: Resource deadlock avoided
# -> code 35, resource_deadlock_would_occur: yes
# -> status() from another thread: running
# -> exit 0
for i in $(seq 20); do ./halves nested_checked | md5sum; done | sort | uniq -c
# ->      20 500d83fe77216cb5c90806aaa1334a2c  -
```

</details>

- **Hai critical section, toolkit trước: báo xong nhầm ở cả 20 lần chạy.** Trung vị là 31 596 trên 100 000 vòng. Thread đọc trong lab chạy không nghỉ, nên đừng đọc tỉ lệ này như xác suất trên một màn hình hỏi định kỳ.
- **Một critical section: 0 vòng.** Lần đọc trạng thái cần cùng mutex đó, nên nó không chạy được giữa hai lần ghi.
- **Đổi thứ tự ghi cũng cho 0 vòng ở phép kiểm này.** Trạng thái ở giữa khi đó là cả hai nửa cùng bận, nên câu trả lời vẫn là "running". Nhưng cách này chỉ đúng khi trạng thái ở giữa vô hại với mọi hàm đọc. Với một critical section thì không hàm đọc nào thấy trạng thái ở giữa, dù ghi theo thứ tự nào.
- **Gọi nhầm bản tự lock: `std::mutex` treo ở cả 20 lần chạy.** `strace` thấy đúng một lời gọi `FUTEX_WAIT` không có hạn chót. `checked_mutex` thì ném exception ở chỗ gọi sai. Guard ngoài unlock khi exception đi qua, nên thread khác vẫn đọc được trạng thái.

DTK build bằng MSVC, và `std::mutex` của MSVC tự ném exception khi bị lock lại (mục 14). Suy ra lỗi gọi nhầm bản tự lock sẽ hiện ra thành exception, không thành một thread treo. Chiều ngược lại thì thư viện không thấy được: gọi `SetHalfStageLocked()` mà không giữ mutex thì không đi qua hàm nào của mutex. Muốn kiểm chiều đó thì hàm phải tự hỏi, như `assert_held()` ở mục 9.3.

## 17. Sai lầm thường gặp

Các hậu quả dưới đây là của glibc 2.35 và libstdc++ 11. Chỗ nào ghi UB (undefined behavior) thì bản cài khác có thể cho kết quả khác.

- **Bỏ qua mã trả về của lock và unlock.** Khi có lock lồng, hàm ngoài chạy tiếp mà không giữ mutex, và dữ liệu sai ở cả 20 lần chạy. Kiểm mã của mọi lời gọi, hoặc dùng class bọc (mục 8, 9.1).
- **Viết `#ifdef PTHREAD_MUTEX_ERRORCHECK` quanh bước đặt loại.** Với glibc, bước đó bị bỏ qua, và ta có một mutex thường mà không cảnh báo nào. Gọi thẳng `pthread_mutexattr_settype()` (mục 3.1).
- **Tin rằng `std::mutex` biết báo lỗi ở bản debug.** Lock hai lần thì treo ở cả ba bản build, kể cả hai bản có cờ debug của libstdc++ (UB theo C++). Dùng class bọc, hoặc đổi loại qua `native_handle()` (mục 3.2, 9.2).
- **Đọc `EBUSY` của `trylock` là "thread khác đang giữ".** Chính chủ cũng nhận `EBUSY`. Muốn biết mình có đang giữ mutex không thì gọi `timedlock` với hạn đã qua (mục 4.1, 9.3).
- **Cho `try_lock()` của class bọc trả `false` với mọi mã lỗi.** `std::scoped_lock` nhận cùng một mutex hai lần thì chạy mãi và tốn trọn một CPU. `try_lock()` phải tách ca "chính mình đang giữ" ra và ném exception (mục 9.1).
- **Ném exception từ `unlock()`.** Nó chạy trong destructor của guard, nơi exception chỉ dẫn tới `std::terminate()`. In lời gọi và lý do, rồi gọi `abort()` (mục 9.1).
- **Bắt exception của `lock()` rồi chạy tiếp như thường.** Exception chỉ ra chỗ sai, còn dữ liệu sửa dở thì vẫn dở. Sửa lời gọi sai (mục 9.1, 15.1).
- **Trông chờ nó báo deadlock giữa hai thread.** Chương trình treo ở cả 20 lần chạy, như với mutex thường. Lock cả hai mutex bằng `std::scoped_lock`, và tìm lỗi này bằng TSan hay Helgrind (mục 7.1, 12.1).
- **Để thread kết thúc khi còn giữ mutex.** Không lời gọi nào trả `EDEADLK` hay `EPERM`, và thread khác chờ mãi. Unlock trước khi thread kết thúc. Lúc test thì Helgrind và DRD báo được lỗi này. Cần biết chủ đã kết thúc thì dùng mutex robust (mục 4.1, 7.2, 12.1).
- **Unlock trong process con của `fork()`.** Lời gọi trả `EPERM`, và mutex vẫn bị giữ (UB theo POSIX). Gọi `exec` ngay sau `fork()` (mục 7.3).
- **Lock trong signal handler vì nghĩ rằng sẽ nhận `EDEADLK`.** Không có robust hay PI thì chương trình treo ở cả 20 lần chạy. Có một trong hai thì handler nhận `EDEADLK`, nhưng dữ liệu có thể đang được sửa dở. Handler chỉ đặt cờ, hoặc một thread nhận signal bằng `sigwait()` (mục 7.4).
- **Rẽ nhánh theo `held_by_me()`.** "Chưa giữ thì lock" là một mutex đệ quy viết bằng tay, và nó giấu đi lỗi cần tìm. Chỉ dùng nó để dừng chương trình (mục 9.3).
- **Chọn loại mutex bằng `#ifdef NDEBUG` trong header.** Hai file build khác cờ thì thấy hai class khác nhau, trái quy tắc ODR của C++. Chỉ xét cờ ở file chứa constructor (mục 9.4).
- **Tự viết mutex kiểm lỗi và xóa chủ sau khi unlock.** Bản đó báo `EPERM` sai ở cả 20 lần chạy, và TSan không thấy gì. Xóa chủ trước, unlock sau (mục 5.2).

## 18. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Chủ đề | Tóm tắt | Mục |
|:---|:---|:---|
| Quy tắc | Chủ lock lại thì nhận `EDEADLK`. Unlock khi không phải chủ, hay unlock mutex tự do, thì nhận `EPERM` | 2, 4.1 |
| Cách tạo | `pthread_mutexattr_settype()` với `PTHREAD_MUTEX_ERRORCHECK`. C11 và C++ không có loại này | 3 |
| `trylock` của chủ | Trả `EBUSY`, giống khi thread khác đang giữ. Có thêm robust, PI hay PP thì glibc trả `EDEADLK` | 4.1, 4.3 |
| Chủ được đọc từ đâu | `__owner`. Có robust hay PI thì từ futex word | 4.3 |
| Condition variable | Wait khi không giữ mutex thì nhận `EPERM`, và không lấy mất signal của ai | 4.2, 6.3 |
| Thuật toán | Một mutex thường và id của chủ. So trước khi lock và trước khi unlock. Xóa chủ rồi mới unlock | 5 |
| glibc 2.35 | Đọc lại `__owner` mà mutex thường cũng ghi. Mỗi cặp lock và unlock thêm 32 lệnh, không thêm lệnh atomic | 6 |
| Không thấy được | Deadlock giữa hai thread, chủ đã kết thúc, dữ liệu bị sửa mà không lock | 7.1, 7.2, 12.1 |
| `fork()` | Process con không phải chủ, nên unlock trả `EPERM` | 7.3 |
| Signal handler | Không lock trong handler. Có lúc mutex đã bị lấy mà chủ chưa được ghi (loại không có robust hay PI), và phép so ra sai | 7.4 |
| Mã trả về | Kiểm ở mọi lời gọi. Bỏ qua thì lock lồng làm hỏng dữ liệu | 8 |
| Class bọc | `lock()` ném exception, `unlock()` gọi `abort()`, `try_lock()` tách chủ ra khỏi thread khác | 9.1 |
| Hàm `*_locked()` | Gọi `assert_held()` ở dòng đầu | 9.3, 15.1 |
| Bản debug và release | Chọn loại ở file chứa constructor, không ở header | 9.4 |
| Chương trình đã build | Một thư viện `LD_PRELOAD` đổi loại mutex và kiểm mã trả về | 10 |
| Chi phí | Khi không có tranh chấp, mỗi cặp lock và unlock thêm 10.5 chu kỳ trong process nhiều thread, 16.5 chu kỳ trong process một thread | 11 |
| Công cụ khác | TSan thấy lock ngược thứ tự và data race, nhưng không báo lock lại, nên dùng nó cùng mutex kiểm lỗi. Helgrind và DRD còn báo thread kết thúc khi đang giữ mutex | 12 |
| Windows | `std::mutex` của MSVC tự ném exception khi bị lock lại. Application Verifier kiểm lock của chương trình đã build | 14 |

</div>

## 19. Nguồn tham khảo

- The Open Group, *POSIX.1-2024 (IEEE Std 1003.1-2024)*, 2024, mutex: [`pthread_mutex_lock`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutex_lock.html) (bảng lock lại và unlock của từng loại, các mã lỗi), [`pthread_mutex_destroy`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutex_destroy.html) (khởi tạo và hủy), [`pthread_mutexattr_getrobust`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_mutexattr_getrobust.html) (chủ kết thúc khi còn giữ mutex), [`pthread_cond_wait`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_wait.html) (`EPERM` khi không giữ mutex).
- The Open Group, *POSIX.1-2024*, 2024, các mục chung: [`fork`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/fork.html) (lock trong process con), [XBD 3.363](https://pubs.opengroup.org/onlinepubs/9799919799/basedefs/V1_chap03.html#tag_03_363) (hằng trong header), [XSH 2.3](https://pubs.opengroup.org/onlinepubs/9799919799/functions/V2_chap02.html#tag_16_03) (hai lỗi cùng xảy ra), [XSH 2.4.3](https://pubs.opengroup.org/onlinepubs/9799919799/functions/V2_chap02.html#tag_16_04_03) (hàm gọi được trong signal handler), [XRAT B.2.9](https://pubs.opengroup.org/onlinepubs/9799919799/xrat/V4_xsh_chap01.html#tag_22_02_09_08) (lý do có loại kiểm lỗi, dự đoán về tốc độ).
- ISO/IEC JTC1/SC22/WG14, N1570, *Committee Draft, C11*, 2011: [mục 7.26.4.2](https://www.open-std.org/jtc1/sc22/wg14/www/docs/n1570.pdf) (các loại của `mtx_init()`).
- R. Smith (biên tập), N4861, *Working Draft, Standard for Programming Language C++*, 2020, mutex: [[thread.mutex.requirements.mutex]](https://timsong-cpp.github.io/cppwp/n4861/thread.mutex.requirements.mutex) (lock lại là undefined behavior), [[thread.req.lockable.basic]](https://timsong-cpp.github.io/cppwp/n4861/thread.req.lockable.basic) (`lock()` được ném, `unlock()` thì không), [[thread.lock.algorithm]](https://timsong-cpp.github.io/cppwp/n4861/thread.lock.algorithm) (`std::lock`), [[thread.req.native]](https://timsong-cpp.github.io/cppwp/n4861/thread.req.native) (`native_handle()`).
- N4861, định nghĩa và exception: [[basic.def.odr]](https://timsong-cpp.github.io/cppwp/n4861/basic.def.odr) (quy tắc một định nghĩa), [[except.spec]](https://timsong-cpp.github.io/cppwp/n4861/except.spec) (destructor mặc nhiên là `noexcept`), [[except.terminate]](https://timsong-cpp.github.io/cppwp/n4861/except.terminate) (gỡ stack trước `std::terminate()`).
- GNU C Library, *glibc 2.35*, 2022, các hàm của mutex: [`nptl/pthread_mutex_lock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c), [`nptl/pthread_mutex_trylock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c), [`nptl/pthread_mutex_timedlock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_timedlock.c), [`nptl/pthread_mutex_unlock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c) (nhánh của loại kiểm lỗi), [`nptl/pthread_mutex_init.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_init.c), [`nptl/pthread_mutex_destroy.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_destroy.c), [`nptl/pthread_mutexattr_settype.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutexattr_settype.c) (giá trị loại hợp lệ).
- glibc 2.35, condition variable: [`nptl/pthread_cond_wait.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c) (hủy lượt chờ khi unlock trả lỗi), [`nptl/old_pthread_cond_wait.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/old_pthread_cond_wait.c) (bản cũ của hàm chờ).
- glibc 2.35, kiểu dữ liệu và C11: [`sysdeps/nptl/pthread.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthread.h) (các loại, initializer), [`sysdeps/nptl/pthreadP.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthreadP.h) (các bit của `__kind`, phần TID của futex word), [`sysdeps/x86/nptl/bits/struct_mutex.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86/nptl/bits/struct_mutex.h) và [`sysdeps/nptl/bits/struct_mutex.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/bits/struct_mutex.h) (các trường, bật lock elision), [`sysdeps/nptl/futex-internal.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/futex-internal.h) (ba trạng thái của futex word), [`sysdeps/pthread/mtx_init.c`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/pthread/mtx_init.c), [`sysdeps/pthread/mtx_lock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/pthread/mtx_lock.c), [`sysdeps/pthread/thrd_priv.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/pthread/thrd_priv.h) (mutex của C11).
- GCC 11.4, *libstdc++* và *libgcc*, 2023: [`include/bits/std_mutex.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h) (`std::mutex`, `lock_guard`, hàm chờ có hạn), [`include/std/mutex`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex) (`std::lock`), [`include/std/condition_variable`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable) (`condition_variable_any`), [`libgcc/gthr-posix.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libgcc/gthr-posix.h) (initializer của `std::mutex`).
- GCC 12.3, *libgcc*, 2023: [`libgcc/unwind.inc`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-12.3.0/libgcc/unwind.inc) (tìm khối `catch` trước khi gỡ stack).
- GCC 11.4, *ThreadSanitizer*, 2023: [`tsan_rtl_mutex.cpp`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/tsan/tsan_rtl_mutex.cpp) (kiểm trước khi lock và khi unlock), [`tsan_interceptors_posix.cpp`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/tsan/tsan_interceptors_posix.cpp) và [`sanitizer_common_interceptors.inc`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/sanitizer_common/sanitizer_common_interceptors.inc) (các hàm chen vào pthread), [`sanitizer_deadlock_detector.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/sanitizer_common/sanitizer_deadlock_detector.h) (đồ thị thứ tự lock).
- GCC, *libstdc++ FAQ*, truy cập 2026: [Predefined Macros](https://gcc.gnu.org/onlinedocs/libstdc++/faq.html#faq.predefined) (`g++` định nghĩa `_GNU_SOURCE`).
- Valgrind, *Valgrind 3.18.1*, 2021: [manual chung](https://sourceware.org/git/?p=valgrind.git;a=blob;f=docs/xml/manual-core.xml;hb=VALGRIND_3_18_1) (chương trình chạy trên CPU giả lập), [manual của Helgrind](https://sourceware.org/git/?p=valgrind.git;a=blob;f=helgrind/docs/hg-manual.xml;hb=VALGRIND_3_18_1) và [manual của DRD](https://sourceware.org/git/?p=valgrind.git;a=blob;f=drd/docs/drd-manual.xml;hb=VALGRIND_3_18_1) (các lỗi phát hiện được), [`helgrind/hg_intercepts.c`](https://sourceware.org/git/?p=valgrind.git;a=blob;f=helgrind/hg_intercepts.c;hb=VALGRIND_3_18_1), [`drd/drd_pthread_intercepts.c`](https://sourceware.org/git/?p=valgrind.git;a=blob;f=drd/drd_pthread_intercepts.c;hb=VALGRIND_3_18_1), [`drd/drd_mutex.c`](https://sourceware.org/git/?p=valgrind.git;a=blob;f=drd/drd_mutex.c;hb=VALGRIND_3_18_1) (cách kiểm `timedlock`).
- Intel, *Intel 64 and IA-32 Architectures Optimization Reference Manual, Volume 1*, 248966-051US, 2026: [mục 22.5.4.4](https://cdrdv2-public.intel.com/930021/248966-051-optimization-reference-manual-vol1.pdf#page=798) (phép đọc phải chờ một lần ghi trước đó).
- Linux kernel, *Linux v6.8*, 2024: [`kernel/locking/rtmutex.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rtmutex.c) và [`kernel/locking/rtmutex_api.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/rtmutex_api.c) (tìm deadlock của futex PI), [`kernel/pid.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/pid.c) (cấp TID theo vòng).
- Linux man-pages project, *Linux man-pages 5.10*, 2020, bản trong Ubuntu 22.04: [ld.so(8)](https://manpages.ubuntu.com/manpages/jammy/en/man8/ld.so.8.html) (`LD_PRELOAD`).
- LLVM, *Clang 23.1.3*, 2026: [Thread Safety Analysis](https://github.com/llvm/llvm-project/blob/llvmorg-23.1.3/clang/docs/ThreadSafetyAnalysis.md?plain=1) (`REQUIRES`, `ASSERT_CAPABILITY`).
- FreeBSD, *FreeBSD 14.5*, 2026: [`include/pthread.h`](https://github.com/freebsd/freebsd-src/blob/release/14.5.0/include/pthread.h) (loại mặc định), [`lib/libthr/thread/thr_mutex.c`](https://github.com/freebsd/freebsd-src/blob/release/14.5.0/lib/libthr/thread/thr_mutex.c) (chủ lock lại khi có hạn chót).
- QEMU, *QEMU 11.2.0*, 2026: [`util/qemu-thread-posix.c`](https://github.com/qemu/qemu/blob/v11.2.0/util/qemu-thread-posix.c), [commit `89b48b56812a`](https://github.com/qemu/qemu/commit/89b48b56812a1a2d5b7edc927a7853d952e7fb38) (2011) và [commit `24fa90499f8b`](https://github.com/qemu/qemu/commit/24fa90499f8b24bcba2960a3316d797f9b80b5e9) (2015) (bật rồi bỏ mutex kiểm lỗi).
- libuv, *libuv 1.53.0*, 2026: [`src/threadpool.c`](https://github.com/libuv/libuv/blob/v1.53.0/src/threadpool.c) (tạo lại thread pool sau `fork()`).
- The Chromium Authors, *Chromium 155.0.8059.39*, 2026: [`base/synchronization/lock_impl_posix.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/synchronization/lock_impl_posix.cc) và [`base/synchronization/lock.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/synchronization/lock.cc) (`base::Lock` ở bản debug).
- MariaDB, *MariaDB Server 10.11.6*, 2023: [`mysys/thr_mutex.c`](https://github.com/MariaDB/server/blob/mariadb-10.11.6/mysys/thr_mutex.c) và [`CMakeLists.txt`](https://github.com/MariaDB/server/blob/mariadb-10.11.6/CMakeLists.txt) (`safe_mutex`).
- Redis, *Redis 8.12.2*, 2026: [`src/debug.c`](https://github.com/redis/redis/blob/8.12.2/src/debug.c) (báo cáo crash).
- Microsoft, *MSVC STL*, tag vs-2022-17.14, 2025: [`stl/src/mutex.cpp`](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/src/mutex.cpp) và [`stl/inc/mutex`](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/mutex) (so chủ khi lock, assertion khi unlock).
- Microsoft, *Win32 và MSVC documentation*, truy cập 2026: [*mutex Class (C++ Standard Library)*](https://learn.microsoft.com/en-us/cpp/standard-library/mutex-class-stl#lock), [*Slim Reader/Writer (SRW) Locks*](https://learn.microsoft.com/en-us/windows/win32/sync/slim-reader-writer--srw--locks), [*LeaveCriticalSection*](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-leavecriticalsection), [*Application Verifier - Stop Codes - Basics*](https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/application-verifier-stop-codes-basics).
- OPSWAT, *MetaDefender Drive*, SMC, 2026: `mdd-drive-smc` ở commit `8b778e16` (`OtgManager.h`, `OtgManager.cpp`, `systemInfo.cpp`), chép vào [`code/mdd/smc/`](code/mdd/smc/).
- OPSWAT, *MetaDefender Drive Toolkit*, 2026: `mdd-drive-toolkit` ở commit `315f1d30` (`FlashManager.h`, `FlashManager.cpp`), chép vào [`code/dtk/`](code/dtk/).
