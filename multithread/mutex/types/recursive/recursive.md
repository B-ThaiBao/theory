# Mutex đệ quy (recursive mutex)

> Note này đọc sau [mutex.md](../../mutex.md): mutex bảo đảm gì (mục 2), futex word bên dưới (mục 3), RAII (mục 4) và bảng các loại mutex (mục 7). Ở đây là loại mutex cho phép thread đang giữ nó lock thêm nhiều lần. Điều đáng ngạc nhiên nhất: glibc nhận ra chủ của mutex đệ quy chỉ bằng con số TID. Thread chết khi còn giữ mutex, rồi kernel cấp lại đúng TID đó cho một thread mới, thì thread mới lock thêm và unlock được mutex mà nó chưa từng lock (mục 6.2).
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35` (bản `2.35-0ubuntu3.15`), GCC `11.4` (x86-64), CPU Intel Core Ultra 7 165H với 22 CPU. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Code MDD được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/), giữ đúng số dòng.

## 1. Ý chính cần nắm

**Mutex đệ quy** (recursive mutex) là mutex mà thread đang giữ nó được lock thêm mà không tự deadlock. Nó nhớ thread nào là chủ (owner) và đếm số lần chủ đã lock. Mỗi lần lock cần đúng một lần unlock, và thread khác chỉ lấy được mutex khi bộ đếm về 0.

> Mutex đệ quy không làm code an toàn hơn. Nó đổi một lỗi ồn ào thành một lỗi im lặng. Lỗi ồn ào là thread tự deadlock ngay chỗ gọi lồng. Lỗi im lặng là hàm bên trong chạy trên dữ liệu mà hàm bên ngoài đang sửa dở.

Ba điều quan trọng nhất:

- **Là gì**: `std::recursive_mutex` trong C++, `PTHREAD_MUTEX_RECURSIVE` trong POSIX. Trên glibc cả hai là cùng một `pthread_mutex_t` kiểu `1`. Chủ là TID lưu trong field `__owner`, bộ đếm là field `__count` (mục 5).
- **Để làm gì**: cho một hàm đang giữ khóa gọi sang hàm khác cũng lock chính khóa đó. Chỗ dùng đúng là nơi gọi lồng có chủ đích: khóa của mỗi `FILE*` trong stdio (mục 10.1), khóa của `dlopen()` trong glibc (mục 13.1), file cấu hình của backend MDD (mục 12.1).
- **Vì sao nên tránh**: lock được mutex không còn nghĩa là dữ liệu đang đúng (mục 9). `wait()` của condition variable chỉ unlock một cấp, nên dễ deadlock (mục 8). Thread chết khi còn giữ thì mutex bị giữ mãi (mục 6). Thường chỉ cần tách phần thân ra một hàm nội bộ `..._locked()` là hết cần đệ quy (mục 9).

## 2. Định nghĩa

POSIX mô tả mutex đệ quy bằng một bộ đếm khóa (lock count). Thread lấy được mutex lần đầu thì bộ đếm là 1. Mỗi lần thread đó lock lại, bộ đếm tăng 1. Mỗi lần nó unlock, bộ đếm giảm 1. Bộ đếm về 0 thì thread khác mới lấy được mutex. Chuẩn C++ nói cùng ý đó bằng chữ cấp sở hữu (level of ownership): mỗi lần lock thêm là thêm một cấp.

Hình dưới đây là các trạng thái của một mutex đệ quy khi thread T lock lồng hai cấp, trong lúc thread U chờ:

<p align="center">
  <img src="images/lock_count.svg" alt="Bộ đếm khóa tăng khi chủ lock thêm, giảm khi chủ unlock, và thread khác chờ tới khi bộ đếm về 0">
</p>

Chương trình dưới đây cho `increment_twice()` giữ mutex rồi gọi `increment()` hai lần, và hàm này lock lại chính mutex đó. Nó chạy một lần với `std::recursive_mutex`, một lần với `std::mutex`. Exit status `124` nghĩa là `timeout` đã phải giết chương trình:

<details>
<summary>Code</summary>

```cpp
// A function that holds a mutex calls another function that locks the same
// mutex. std::recursive_mutex adds a level and goes on; std::mutex makes the
// thread wait for itself. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread nested.cpp -o /tmp/nested
//   /tmp/nested recursive
//   timeout 2 /tmp/nested plain; echo "exit status: $?"

#include <cstdio>
#include <cstring>
#include <mutex>

template <typename mutex_type>
struct counter {
    mutex_type mutex;
    int value = 0;

    void increment() {
        std::lock_guard<mutex_type> lock(mutex);
        ++value;
        std::printf("increment(): lock count = %u\n", mutex.native_handle()->__data.__count);
    }

    void increment_twice() {
        std::lock_guard<mutex_type> lock(mutex);
        increment();
        increment();
    }
};

template <typename mutex_type>
static void run(const char* label) {
    counter<mutex_type> c;
    std::printf("%s: calling increment_twice()\n", label);
    c.increment_twice();
    std::printf("value = %d, lock count after return = %u\n", c.value, c.mutex.native_handle()->__data.__count);
}

int main(int argc, char** argv) {
    // Line-buffer stdout so the output survives being killed by timeout.
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc > 1 && std::strcmp(argv[1], "plain") == 0) {
        run<std::mutex>("std::mutex");
    } else {
        run<std::recursive_mutex>("std::recursive_mutex");
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread nested.cpp -o /tmp/nested
/tmp/nested recursive
# -> std::recursive_mutex: calling increment_twice()
# -> increment(): lock count = 2
# -> increment(): lock count = 2
# -> value = 2, lock count after return = 0
timeout 2 /tmp/nested plain; echo "exit status: $?"
# -> std::mutex: calling increment_twice()
# -> exit status: 124
```

</details>

- **Với `std::recursive_mutex`**, bên trong `increment()` bộ đếm là 2: một cấp của `increment_twice()`, một cấp của chính nó. Ra khỏi `increment_twice()` thì bộ đếm về 0.
- **Với `std::mutex`**, lần lock thứ hai treo mãi. Thread chờ chính nó unlock, tức tự deadlock (self-deadlock). Chuẩn C++ coi việc lock lại `std::mutex` mình đang giữ là undefined behavior, còn glibc thì treo (mục 3.3 của [mutex.md](../../mutex.md)).

Ngoài chuyện cho phép lock lại, mutex đệ quy bảo đảm đúng những gì mutex thường bảo đảm. Mỗi lúc chỉ một thread giữ nó. Unlock của chủ đồng bộ hóa với (synchronizes-with) lần lock kế tiếp của thread khác, nên thread sau thấy mọi thứ chủ đã ghi (mục 2 của [mutex.md](../../mutex.md)).

## 3. API

### 3.1. C++

`std::recursive_mutex` nằm trong `<mutex>` từ C++11. Nó có cùng bộ hàm với `std::mutex`, nên dùng được với `std::lock_guard`, `std::unique_lock` và `std::scoped_lock` (mục 4 của [mutex.md](../../mutex.md)). Hai hàm lấy mutex xử lý ba tình huống như sau:

<div align="center">

| Hàm | Mutex tự do, hoặc thread gọi là chủ | Thread khác đang giữ | Đã hết cấp |
|:---|:---|:---|:---|
| `lock()` | Thêm một cấp | Chờ | Ném `std::system_error` |
| `try_lock()` | Thêm một cấp, trả `true` | Trả `false` | Trả `false` |

</div>

`unlock()` bớt một cấp. Điều kiện tiên quyết (precondition) của nó là thread gọi đang là chủ, và vi phạm là undefined behavior (mục 4). Với libstdc++ trên Linux, `native_handle()` trả `pthread_mutex_t*`.

Chuẩn khai báo constructor của `std::mutex` là `constexpr`, nhưng constructor của `std::recursive_mutex` thì không. Code portable vì vậy không nên dựa vào chuyện một `std::recursive_mutex` toàn cục được khởi tạo hằng (constant initialization), tức có sẵn trước khi bất kỳ constructor nào chạy. Với libstdc++ thì được, vì constructor mặc định chỉ gán sẵn `PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP` ([`include/std/mutex`, dòng 66-91](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L66-L91)). `constinit` của C++20 bắt compiler kiểm đúng điều đó:

<details>
<summary>Output</summary>

```bash
printf '#include <mutex>\nconstinit std::recursive_mutex m;\n' | g++ -std=c++20 -x c++ -c - -o /dev/null && echo OK
# -> OK
```

</details>

`std::recursive_timed_mutex` thêm `try_lock_for()` và `try_lock_until()`. Trong libstdc++ 11 nó dùng chung lớp nền `__recursive_mutex_base` với `std::recursive_mutex` ([dòng 277-279](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L277-L279)), tức cùng một `pthread_mutex_t` kiểu 1. Phần chờ có hạn nằm ở [timed_mutex.md](../timed_mutex/timed_mutex.md).

### 3.2. POSIX

Trong POSIX, đệ quy là một giá trị của thuộc tính kiểu (type attribute). Đặt nó bằng `pthread_mutexattr_settype()` trước khi gọi `pthread_mutex_init()`:

```cpp
#include <pthread.h>

int main() {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_t mutex;
    pthread_mutex_init(&mutex, &attr);
    pthread_mutexattr_destroy(&attr);

    pthread_mutex_lock(&mutex);
    pthread_mutex_lock(&mutex);  // the owner locks again: the count is 2
    pthread_mutex_unlock(&mutex);
    pthread_mutex_unlock(&mutex);
    pthread_mutex_destroy(&mutex);
}
```

Bảng trong trang [`pthread_mutex_lock()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutex_lock.html) của POSIX ghi cho kiểu `RECURSIVE`: lock lại thì đệ quy, thread không phải chủ unlock thì nhận lỗi. Kiểu này có hai mã lỗi cần nhớ:

- `EAGAIN` từ `pthread_mutex_lock()` hay `pthread_mutex_trylock()` khi vượt số cấp tối đa. Chỉ kiểu đệ quy mới có lỗi này.
- `EPERM` từ `pthread_mutex_unlock()` khi thread gọi không phải chủ. Kiểu errorcheck và mutex robust cũng trả lỗi này.

Trong `<pthread.h>` của glibc, `PTHREAD_MUTEX_RECURSIVE` chính là `PTHREAD_MUTEX_RECURSIVE_NP`, giá trị `1` ([`sysdeps/nptl/pthread.h`, dòng 46-58](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthread.h#L46-L58)).

### 3.3. glibc

glibc có thêm một initializer tĩnh, khỏi phải tạo attribute:

```cpp
#include <pthread.h>

pthread_mutex_t mutex = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;

int main() {
    pthread_mutex_lock(&mutex);
    pthread_mutex_lock(&mutex);
    pthread_mutex_unlock(&mutex);
    pthread_mutex_unlock(&mutex);
}
```

Hậu tố `_NP` nghĩa là non-portable. Macro chỉ được khai báo khi có `__USE_GNU` ([`sysdeps/nptl/pthread.h`, dòng 92-94](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthread.h#L92-L94)), tức khi định nghĩa `_GNU_SOURCE`. Code C phải tự định nghĩa nó. `g++` thì luôn định nghĩa sẵn `_GNU_SOURCE` trên GNU/Linux, vì libstdc++ cần nó ([libstdc++ FAQ, mục 4.3](https://gcc.gnu.org/onlinedocs/libstdc++/faq.html#faq.predefined)):

<details>
<summary>Output</summary>

```bash
printf '#include <pthread.h>\npthread_mutex_t m = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;\n' | LC_ALL=C gcc -x c -c - -o /dev/null
# -> <stdin>:2:21: error: 'PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP' undeclared here (not in a function); did you mean 'PTHREAD_MUTEX_INITIALIZER'?
printf '#include <pthread.h>\npthread_mutex_t m = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;\n' | gcc -D_GNU_SOURCE -x c -c - -o /dev/null && echo OK
# -> OK
g++ -dM -E -x c++ /dev/null | grep _GNU_SOURCE
# -> #define _GNU_SOURCE 1
```

</details>

Chính libstdc++ dùng macro này để khởi tạo `std::recursive_mutex` (mục 5.1).

## 4. Ngữ nghĩa chính xác

Chương trình dưới đây chạy cùng một chuỗi tình huống trên `PTHREAD_MUTEX_RECURSIVE` và trên `std::recursive_mutex`. Bộ đếm in ra là field `__count` của glibc (mục 5.2):

<details>
<summary>Code</summary>

```cpp
// The exact behavior of a recursive mutex on glibc, once through the POSIX
// API and once through std::recursive_mutex. The lock count printed is
// glibc's internal field __data.__count. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread semantics.cpp -o /tmp/semantics && /tmp/semantics

#include <pthread.h>

#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

static const char* err_name(int rc) {
    if (rc == 0) {
        return "0";
    }
    return strerrorname_np(rc);
}

static const char* yes_no(bool value) {
    if (value) {
        return "true";
    }
    return "false";
}

static void posix_recursive() {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_t m;
    pthread_mutex_init(&m, &attr);
    pthread_mutexattr_destroy(&attr);

    std::printf("[pthread] kind = %d, sizeof = %zu\n", m.__data.__kind, sizeof(m));
    std::printf("unlock while free        -> %s\n", err_name(pthread_mutex_unlock(&m)));
    int rc = pthread_mutex_lock(&m);
    std::printf("lock #1 by owner         -> %s, count = %u\n", err_name(rc), m.__data.__count);
    rc = pthread_mutex_lock(&m);
    std::printf("lock #2 by owner         -> %s, count = %u\n", err_name(rc), m.__data.__count);
    rc = pthread_mutex_trylock(&m);
    std::printf("trylock #3 by owner      -> %s, count = %u\n", err_name(rc), m.__data.__count);

    std::thread other([&m] {
        std::printf("trylock by other thread  -> %s\n", err_name(pthread_mutex_trylock(&m)));
        std::printf("unlock by other thread   -> %s\n", err_name(pthread_mutex_unlock(&m)));
    });
    other.join();

    std::printf("destroy while held       -> %s\n", err_name(pthread_mutex_destroy(&m)));
    for (int i = 1; i <= 3; ++i) {
        rc = pthread_mutex_unlock(&m);
        std::printf("unlock #%d by owner       -> %s, count = %u\n", i, err_name(rc), m.__data.__count);
    }

    std::thread after([&m] {
        int result = pthread_mutex_trylock(&m);
        std::printf("trylock by other thread  -> %s\n", err_name(result));
        pthread_mutex_unlock(&m);
    });
    after.join();
    std::printf("destroy when free        -> %s\n", err_name(pthread_mutex_destroy(&m)));
}

static void std_recursive() {
    std::recursive_mutex m;
    pthread_mutex_t* native = m.native_handle();

    std::printf("[std] kind = %d, sizeof = %zu\n", native->__data.__kind, sizeof(m));
    m.unlock();  // breaks the precondition on purpose: nobody owns m
    std::printf("unlock while free        -> returned, count = %u\n", native->__data.__count);
    m.lock();
    m.lock();
    bool third = m.try_lock();
    std::printf("lock, lock, try_lock     -> try_lock %s, count = %u\n", yes_no(third), native->__data.__count);

    std::thread other([&m, native] {
        std::printf("try_lock by other thread -> %s\n", yes_no(m.try_lock()));
        m.unlock();  // breaks the precondition on purpose: this thread is not the owner
        std::printf("unlock by other thread   -> returned, count = %u\n", native->__data.__count);
        std::printf("try_lock by other thread -> %s\n", yes_no(m.try_lock()));
    });
    other.join();

    m.unlock();
    m.unlock();
    m.unlock();
    std::thread after([&m] {
        bool locked = m.try_lock();
        std::printf("after 3 unlocks, other   -> try_lock %s\n", yes_no(locked));
        if (locked) {
            m.unlock();
        }
    });
    after.join();
}

int main() {
    posix_recursive();
    std_recursive();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread semantics.cpp -o /tmp/semantics && /tmp/semantics
# -> [pthread] kind = 1, sizeof = 40
# -> unlock while free        -> EPERM
# -> lock #1 by owner         -> 0, count = 1
# -> lock #2 by owner         -> 0, count = 2
# -> trylock #3 by owner      -> 0, count = 3
# -> trylock by other thread  -> EBUSY
# -> unlock by other thread   -> EPERM
# -> destroy while held       -> EBUSY
# -> unlock #1 by owner       -> 0, count = 2
# -> unlock #2 by owner       -> 0, count = 1
# -> unlock #3 by owner       -> 0, count = 0
# -> trylock by other thread  -> 0
# -> destroy when free        -> 0
# -> [std] kind = 1, sizeof = 40
# -> unlock while free        -> returned, count = 0
# -> lock, lock, try_lock     -> try_lock true, count = 3
# -> try_lock by other thread -> false
# -> unlock by other thread   -> returned, count = 3
# -> try_lock by other thread -> false
# -> after 3 unlocks, other   -> try_lock true
```

</details>

Gộp với chuẩn POSIX và chuẩn C++:

<div align="center">

| Tình huống | POSIX | glibc 2.35 (đo) | `std::recursive_mutex` (đo) |
|:---|:---|:---|:---|
| Chủ lock thêm | Bộ đếm tăng 1 | `0`, `__count` tăng 1 | Trả về bình thường |
| Chủ `trylock` thêm | Bộ đếm tăng 1 | `0` | `true` |
| Thread khác `trylock` | `EBUSY` | `EBUSY` | `false` |
| Thread khác `lock` | Chờ tới khi mutex tự do | Chờ | Chờ |
| Thread khác `unlock` | Trả lỗi | `EPERM`, mutex giữ nguyên | Undefined behavior, đo được: không làm gì |
| `unlock` khi mutex tự do | Trả lỗi | `EPERM` | Undefined behavior, đo được: không làm gì |
| Vượt số cấp tối đa | `EAGAIN` | `EAGAIN` sau 4294967295 cấp (mục 7.1) | `lock()` ném `std::system_error` |
| Hủy khi đang bị giữ | Undefined behavior | `EBUSY` | Undefined behavior |
| Chủ kết thúc khi còn giữ | Không xử lý gì | Mutex bị giữ mãi (mục 6) | Undefined behavior |

</div>

Ba điều đáng để ý:

- **`unlock()` sai thread của `std::recursive_mutex` không báo gì.** Gọi nó từ thread không phải chủ, hay khi mutex đang tự do, là vi phạm điều kiện tiên quyết *"The calling thread owns the mutex"*. glibc có trả `EPERM`, nhưng libstdc++ bỏ qua giá trị đó (mục 5.1). Không exception, không log, nên bug kiểu này chỉ lộ ra khi một thread khác chờ mãi.
- **Hủy mutex đang bị giữ thì glibc trả `EBUSY`.** Đó là lựa chọn của glibc, dựa vào field `__nusers` ([`pthread_mutex_destroy.c`, dòng 31-34](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_destroy.c#L31-L34)). POSIX để trường hợp này là undefined behavior.
- **Hai bên là một.** `kind = 1` và `sizeof = 40` giống hệt nhau: `std::recursive_mutex` chính là một `pthread_mutex_t` kiểu `PTHREAD_MUTEX_RECURSIVE_NP`.

## 5. Cài đặt trên Linux

`std::recursive_mutex` chỉ là lớp vỏ mỏng (thin wrapper) quanh `pthread_mutex_t` của glibc. Mọi logic đệ quy nằm trong glibc, còn kernel chỉ thấy futex word.

### 5.1. libstdc++

Trong libstdc++ 11, kiểu bên dưới của `std::recursive_mutex` là `pthread_mutex_t` ([`gthr-posix.h`, dòng 51](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libgcc/gthr-posix.h#L51)). Nó được khởi tạo bằng đúng macro ở mục 3.3 ([dòng 62-65](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libgcc/gthr-posix.h#L62-L65)), vì glibc không định nghĩa bản `PTHREAD_RECURSIVE_MUTEX_INITIALIZER` không có `_NP`. Mỗi hàm thành viên gọi thẳng xuống glibc, và chỉ khác nhau ở cách xử lý mã lỗi:

<div align="center">

| Hàm C++ | Gọi xuống glibc | Khi glibc trả mã lỗi |
|:---|:---|:---|
| [`lock()`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L105-L113) | `pthread_mutex_lock()` | Ném `std::system_error` |
| [`try_lock()`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L115-L120) | `pthread_mutex_trylock()` | Trả `false` |
| [`unlock()`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L122-L127) | `pthread_mutex_unlock()` | Bỏ qua |

</div>

Dòng cuối là lý do `unlock()` sai thread ở mục 4 không báo gì: `EPERM` có được trả về, nhưng không ai đọc.

### 5.2. glibc

Trong glibc, chủ là TID lưu trong `__owner`, còn bộ đếm là `unsigned int` `__count`. `pthread_mutex_t` trên x86-64 dài 40 byte, bên trong là `struct __pthread_mutex_s` ([`struct_mutex.h`, dòng 22-36](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86/nptl/bits/struct_mutex.h#L22-L36)). Năm field dính tới mutex đệ quy:

<div align="center">

| Field | Kiểu | Vai trò |
|:---|:---|:---|
| `__lock` | `int` | Futex word `0`, `1` hoặc `2` (mục 3.1 của [mutex.md](../../mutex.md)), phần duy nhất kernel thấy |
| `__count` | `unsigned int` | Bộ đếm khóa |
| `__owner` | `int` | TID của chủ, `0` khi mutex tự do |
| `__nusers` | `unsigned int` | Tăng khi mutex được lấy từ trạng thái tự do, giảm khi chủ trả hẳn mutex |
| `__kind` | `int` | Kiểu mutex, `1` là `PTHREAD_MUTEX_RECURSIVE_NP` |

</div>

Hình dưới đây là đường đi của lock và unlock với kiểu `1`:

<p align="center">
  <img src="images/glibc_paths.svg" alt="Đường lock và unlock của mutex đệ quy trong glibc 2.35: so __owner với TID, rồi tăng giảm __count hoặc đổi futex word">
</p>

- **Lấy TID không cần syscall.** `id` là TID mà glibc đã cất trong `struct pthread` của thread. `THREAD_GETMEM` đọc nó bằng một lệnh `mov` qua thanh ghi `%fs` ([`tcb-access.h`, dòng 20-41](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86_64/nptl/tcb-access.h#L20-L41)), không gọi `gettid()`.
- **Lock thêm chỉ là một lệnh ghi thường.** Khi đã là chủ, glibc chỉ `++__count` rồi trả về ([`pthread_mutex_lock.c`, dòng 108-125](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L108-L125)). Không cần lệnh atomic, vì trong lúc mutex bị giữ, chỉ chủ mới ghi vào `__count`. Lệnh atomic chỉ có ở lần lock đầu, khi đổi futex word từ 0 thành 1 ([dòng 128](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L128)).
- **Kiểm tràn trước khi tăng.** `__count + 1 == 0` thì trả `EAGAIN` ([dòng 118-120](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L118-L120)), nên bộ đếm không bao giờ quay vòng về 0 (mục 7.1).
- **Lần lock đầu ghi sổ sách.** glibc đặt `__count = 1` ([dòng 131](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L131)), rồi `__owner = id` và `++__nusers` ([dòng 167-173](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L167-L173)). `pthread_mutex_trylock()` đi cùng đường, chỉ thay phần chờ bằng một lần thử ([`pthread_mutex_trylock.c`, dòng 37-59](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c#L37-L59)).
- **Unlock kiểm chủ trước.** Thread gọi không phải chủ thì nhận `EPERM`, mutex không đổi ([`pthread_mutex_unlock.c`, dòng 80-91](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L80-L91)). `--__count` còn khác 0 thì trả `0`, và chủ vẫn giữ mutex. Về 0 thì nhảy tới nhãn `normal` ([dòng 57-72](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L57-L72)): `__owner = 0`, `--__nusers`, rồi đổi futex word về 0 như mutex thường (mục 3.3 của [mutex.md](../../mutex.md)).

`pthread_cond_wait()` unlock mutex bằng đúng hàm này ([`pthread_cond_wait.c`, dòng 419](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L419)). Với mutex đệ quy, nó vì vậy chỉ giảm `__count` đi một (mục 8.2).

### 5.3. Kernel

Kernel chỉ thấy `__lock`, và chỉ khi có tranh chấp. Thread không lock được thì gọi `futex(FUTEX_WAIT_PRIVATE)` trên địa chỉ của `__lock`. Thread unlock thấy có thread chờ thì gọi `futex(FUTEX_WAKE_PRIVATE)` (mục 3 của [mutex.md](../../mutex.md)). `__owner` và `__count` là bộ nhớ thường của process. Hệ quả:

- **Lock lại không bao giờ vào kernel.** 4294967295 lần lock liên tiếp chỉ sinh một syscall `futex`, và syscall đó đến từ cơ chế ném exception sau vòng lặp (mục 7.1).
- **Kernel không biết ai là chủ.** Vì vậy không ai phát hiện khi chủ chết (mục 6.1). Mutex robust thì khác: glibc ghi TID vào chính futex word và báo cho kernel qua robust list, nên kernel đánh dấu được `FUTEX_OWNER_DIED` ([robust.md](../robust/robust.md)).
- **Mutex của chính kernel Linux cấm đệ quy.** Tài liệu thiết kế của `struct mutex` liệt kê *"Recursive locking/unlocking is not permitted."* trong các quy tắc nó bắt buộc ([`mutex-design.rst`, dòng 83](https://github.com/torvalds/linux/blob/v6.8/Documentation/locking/mutex-design.rst?plain=1#L83)).

## 6. Chủ chết khi đang giữ mutex

### 6.1. Hành vi mặc định

Mặc định, chủ chết khi còn giữ thì mutex đệ quy bị giữ mãi. Chương trình dưới đây cho một thread lock mutex đệ quy hai lần, rồi kết thúc mà không unlock. Phần hai làm lại đúng việc đó với mutex vừa đệ quy vừa robust:

<details>
<summary>Code</summary>

```cpp
// A thread locks a recursive mutex twice and exits without unlocking it.
// Shows what the rest of the process sees afterwards, first for a plain
// recursive mutex, then for one that is also PTHREAD_MUTEX_ROBUST. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread owner_exit.cpp -o /tmp/owner_exit && /tmp/owner_exit

#include <pthread.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <thread>

static const char* err_name(int rc) {
    if (rc == 0) {
        return "0";
    }
    return strerrorname_np(rc);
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

static pid_t die_holding_twice(pthread_mutex_t* m) {
    pid_t tid = 0;
    std::thread owner([m, &tid] {
        tid = gettid();
        pthread_mutex_lock(m);
        pthread_mutex_lock(m);
    });
    owner.join();
    if (!wait_until_gone(tid)) {
        std::printf("thread %d still listed in /proc/self/task\n", tid);
    }
    return tid;
}

static void plain_recursive() {
    pthread_mutex_t m = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
    pid_t dead = die_holding_twice(&m);
    std::printf("[recursive] thread %d is gone; __owner = %d, __count = %u\n",
            dead, m.__data.__owner, m.__data.__count);
    std::printf("main %d: trylock   -> %s\n", gettid(), err_name(pthread_mutex_trylock(&m)));
    std::printf("main %d: unlock    -> %s\n", gettid(), err_name(pthread_mutex_unlock(&m)));

    timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_sec += 1;
    std::printf("main %d: timedlock -> %s after 1 s\n", gettid(), err_name(pthread_mutex_timedlock(&m, &deadline)));
}

static void robust_recursive() {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
    pthread_mutex_t m;
    pthread_mutex_init(&m, &attr);
    pthread_mutexattr_destroy(&attr);

    pid_t dead = die_holding_twice(&m);
    std::printf("[recursive + robust] thread %d is gone; __lock = 0x%x\n", dead, static_cast<unsigned>(m.__data.__lock));
    int rc = pthread_mutex_lock(&m);
    std::printf("main %d: lock       -> %s, __count = %u\n", gettid(), err_name(rc), m.__data.__count);
    int consistent = pthread_mutex_consistent(&m);
    int unlock = pthread_mutex_unlock(&m);
    std::printf("main %d: consistent -> %s, unlock -> %s\n", gettid(), err_name(consistent), err_name(unlock));
    pthread_mutex_destroy(&m);
}

int main() {
    plain_recursive();
    robust_recursive();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread owner_exit.cpp -o /tmp/owner_exit && /tmp/owner_exit
# -> [recursive] thread 494892 is gone; __owner = 494892, __count = 2
# -> main 494886: trylock   -> EBUSY
# -> main 494886: unlock    -> EPERM
# -> main 494886: timedlock -> ETIMEDOUT after 1 s
# -> [recursive + robust] thread 494894 is gone; __lock = 0x40000000
# -> main 494886: lock       -> EOWNERDEAD, __count = 1
# -> main 494886: consistent -> 0, unlock -> 0
```

</details>

- **Không ai gỡ được mutex.** Thread chủ đã biến mất khỏi `/proc/self/task`, nhưng `__owner` vẫn là TID của nó, và `__count` vẫn là `2`. Main không phải chủ nên `unlock` trả `EPERM`, `trylock` trả `EBUSY`, `timedlock` chờ hết 1 giây rồi trả `ETIMEDOUT`. `pthread_mutex_lock()` thì chờ mãi.
- **Đây là hành vi mặc định của POSIX.** POSIX gọi nó là `PTHREAD_MUTEX_STALLED`: *"No special actions are taken if the owner of the mutex is terminated while holding the mutex lock."* Với `std::recursive_mutex`, thread kết thúc khi còn giữ mutex là undefined behavior.
- **Robust thì thread sau được báo.** Kernel đặt bit `FUTEX_OWNER_DIED` (`0x40000000`) vào `__lock` khi thread chết. Lần lock kế tiếp trả `EOWNERDEAD`, và `__count` được đặt lại về `1`: hai cấp của thread đã chết bị bỏ, thread mới chỉ giữ một cấp. Thread mới phải gọi `pthread_mutex_consistent()` trước khi unlock ([robust.md](../robust/robust.md)).

### 6.2. Cấp lại TID

Khi TID của chủ đã chết được cấp cho một thread mới, thread mới thành chủ. Lý do là chủ của mutex đệ quy chỉ là con số trong `__owner`. Kernel cấp PID và TID theo vòng: số mới lớn hơn số vừa cấp, tới `pid_max` thì quay lại từ số nhỏ ([`kernel/pid.c`, dòng 236-237](https://github.com/torvalds/linux/blob/v6.8/kernel/pid.c#L236-L237)). Trong một process chạy lâu, sau đủ nhiều lần tạo process và thread, TID của một thread đã chết sẽ được cấp lại.

Để không phải chờ hàng triệu lần cấp, chương trình dưới đây chạy trong một user namespace và PID namespace mới (`unshare -Urpf`). Ở đó process có `CAP_SYS_ADMIN` để ghi `/proc/sys/kernel/ns_last_pid`, và PID kế tiếp là số nhỏ nhất chưa dùng lớn hơn giá trị ghi vào ([`pid_namespaces(7)`](https://man7.org/linux/man-pages/man7/pid_namespaces.7.html)). Trên máy đo, `kernel.unprivileged_userns_clone` là 1, nên user thường chạy được lệnh này. Thread A lock `std::recursive_mutex` hai lần rồi kết thúc. Main chờ tới khi TID của A biến mất khỏi `/proc/self/task`, ghi `TID - 1` vào `ns_last_pid`, rồi tạo thread B:

<details>
<summary>Code</summary>

```cpp
// A thread dies while holding a std::recursive_mutex. The kernel is then told,
// through /proc/sys/kernel/ns_last_pid, to give the dead thread's TID to the
// next new thread, and that thread uses the mutex it never locked.
// Writing ns_last_pid needs CAP_SYS_ADMIN in the owning user namespace, so the
// program runs inside a fresh user and PID namespace. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread tid_reuse.cpp -o /tmp/tid_reuse
//   unshare -Urpf --mount-proc /tmp/tid_reuse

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
    std::FILE* file = std::fopen("/proc/sys/kernel/ns_last_pid", "w");
    if (file == nullptr) {
        return false;
    }
    bool ok = std::fprintf(file, "%d", pid) > 0;
    if (std::fclose(file) != 0) {
        ok = false;
    }
    return ok;
}

int main() {
    std::recursive_mutex m;
    pthread_mutex_t* native = m.native_handle();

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
    std::printf("thread %d died holding the mutex: __owner = %d, __count = %u\n",
            dead_tid, native->__data.__owner, native->__data.__count);

    if (!set_last_pid(dead_tid - 1)) {
        std::printf("cannot write /proc/sys/kernel/ns_last_pid; run under unshare -Urpf --mount-proc\n");
        return 1;
    }

    std::thread heir([&m, native] {
        std::printf("new thread got tid %d\n", gettid());
        bool locked = m.try_lock();
        std::printf("new thread: try_lock -> %s, __count = %u\n", locked ? "true" : "false", native->__data.__count);
        if (!locked) {
            return;
        }
        for (int i = 0; i < 3; ++i) {
            m.unlock();
        }
        std::printf("new thread: 3 x unlock -> __owner = %d, __count = %u\n",
                native->__data.__owner, native->__data.__count);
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
g++ -std=c++17 -O2 -Wall -Wextra -pthread tid_reuse.cpp -o /tmp/tid_reuse
unshare -Urpf --mount-proc /tmp/tid_reuse
# -> thread 2 died holding the mutex: __owner = 2, __count = 2
# -> new thread got tid 2
# -> new thread: try_lock -> true, __count = 3
# -> new thread: 3 x unlock -> __owner = 0, __count = 0
# -> main thread 1: try_lock -> true
/tmp/tid_reuse; echo "exit status: $?"
# -> thread 494921 died holding the mutex: __owner = 494921, __count = 2
# -> cannot write /proc/sys/kernel/ns_last_pid; run under unshare -Urpf --mount-proc
# -> exit status: 1
```

</details>

Trong PID namespace mới, main là PID 1, nên thread đầu tiên nhận TID 2. Từng bước:

<div align="center">

| Bước | Thread | Việc | `__owner` | `__count` |
|---:|:---|:---|---:|---:|
| 1 | A, TID 2 | `lock()` hai lần | 2 | 2 |
| 2 | A | Kết thúc mà không unlock | 2 | 2 |
| 3 | B, cũng TID 2 | `try_lock()` thấy `__owner` bằng TID của mình, chỉ tăng `__count` | 2 | 3 |
| 4 | B | `unlock()` ba lần, đều qua phép kiểm chủ | 0 | 0 |

</div>

Thread B chưa từng gọi `lock()`, nhưng `try_lock()` của nó đi vào nhánh "đã là chủ" ở mục 5.2. Sau ba lần unlock, mutex về tự do, và main lấy được nó. Chạy không có `unshare` thì chương trình dừng ở bước ghi `ns_last_pid`.

> Thread chết khi còn giữ mutex đệ quy không chỉ làm mutex bị giữ mãi. Nó còn để lại một "chủ" có thể sống lại bất kỳ lúc nào, và một thread không liên quan vượt qua được mutex. Đừng để thread kết thúc khi còn giữ mutex. Cần sống sót qua tình huống đó thì dùng mutex robust (mục 6.1).

## 7. Số cấp và chi phí

### 7.1. Số cấp tối đa

`__count` là `unsigned int`, và glibc kiểm tràn trước khi tăng (mục 5.2). Một thread vì vậy giữ được tối đa $2^{32} - 1 = 4294967295$ cấp. Chương trình dưới đây gọi `lock()` cho tới khi nó ném:

<details>
<summary>Code</summary>

```cpp
// How many levels can one thread take on a std::recursive_mutex?
// Keep calling lock() until it throws. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread depth_limit.cpp -o /tmp/depth_limit && /tmp/depth_limit

#include <pthread.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <system_error>

int main() {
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
        std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
        std::printf("lock() threw after %llu levels in %.1f s\n", levels, elapsed.count());
        std::printf("system_error: code %d (%s), what() = \"%s\"\n",
                e.code().value(), strerrorname_np(e.code().value()), e.what());
    }
    std::printf("try_lock()          -> %s\n", m->try_lock() ? "true" : "false");
    std::printf("pthread_mutex_lock  -> %s\n", strerrorname_np(pthread_mutex_lock(m->native_handle())));
    std::printf("__count             =  %u\n", m->native_handle()->__data.__count);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread depth_limit.cpp -o /tmp/depth_limit && /tmp/depth_limit
# -> lock() threw after 4294967295 levels in 5.9 s
# -> system_error: code 11 (EAGAIN), what() = "Resource temporarily unavailable"
# -> try_lock()          -> false
# -> pthread_mutex_lock  -> EAGAIN
# -> __count             =  4294967295
```

</details>

Kết quả đúng như chuẩn C++ quy định khi hết cấp: `lock()` ném `std::system_error`, `try_lock()` trả `false`. Qua bảy lần chạy, vòng lặp mất 5.6-6.0 s, tức khoảng 1.3-1.4 ns cho mỗi lần lock lại.

Trong suốt vòng lặp, process không gọi syscall nào. `strace -k` in kèm stack của mỗi syscall được theo dõi:

<details>
<summary>Output</summary>

```bash
strace -k -e trace=futex,gettid /tmp/depth_limit 2>&1 | grep -E '^futex|^gettid|__cxa_throw|__throw_system_error|threw'
# -> futex(0x75bba840b210, FUTEX_WAKE_PRIVATE, 2147483647) = 0
# ->  > /usr/lib/x86_64-linux-gnu/libstdc++.so.6.0.30(__cxa_throw+0x3b) [0xae4cb]
# ->  > /usr/lib/x86_64-linux-gnu/libstdc++.so.6.0.30(std::__throw_system_error(int)+0x96) [0xa583c]
# -> lock() threw after 4294967295 levels in 5.9 s
```

</details>

Không có `gettid` nào, vì TID được đọc từ `struct pthread` (mục 5.2). `futex` duy nhất nằm dưới `__cxa_throw`, tức lúc `lock()` ném exception ở lần gọi cuối, không phải trong `pthread_mutex_lock()`.

### 7.2. Chi phí so với `std::mutex`

Chương trình dưới đây đo một cặp `lock()` và `unlock()`. Mỗi số là giá trị tốt nhất của ba vòng. Trước khi đo, chương trình tạo và join một thread rỗng. Lý do là trong process chưa từng có thread thứ hai, glibc bỏ qua lệnh atomic, và số đo không còn đúng cho chương trình thật (mục 3.4 của [mutex.md](../../mutex.md)):

<details>
<summary>Code</summary>

```cpp
// Cost of one lock()+unlock() pair: std::mutex vs std::recursive_mutex.
// Uncontended: the first level, and one more level while the mutex is
// already held. Contended: four threads incrementing one counter.
// Each number is the best of three rounds. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread bench.cpp -o /tmp/bench && /tmp/bench

#include <chrono>
#include <cstdio>
#include <mutex>
#include <thread>
#include <vector>

constexpr int iterations = 10000000;
constexpr int rounds = 3;
constexpr int threads = 4;
constexpr int contended_iterations = 1000000;

template <typename mutex_type>
static double uncontended_once(mutex_type& m) {
    auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < iterations; ++i) {
        m.lock();
        m.unlock();
    }
    std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
    return elapsed.count() / iterations;
}

template <typename mutex_type>
static double contended_once() {
    mutex_type m;
    long counter = 0;
    std::vector<std::thread> workers;
    auto start = std::chrono::steady_clock::now();
    for (int t = 0; t < threads; ++t) {
        workers.emplace_back([&m, &counter] {
            for (int i = 0; i < contended_iterations; ++i) {
                std::lock_guard<mutex_type> lock(m);
                ++counter;
            }
        });
    }
    for (std::thread& worker : workers) {
        worker.join();
    }
    std::chrono::duration<double, std::nano> elapsed = std::chrono::steady_clock::now() - start;
    if (counter != static_cast<long>(threads) * contended_iterations) {
        std::printf("lost updates: %ld\n", counter);
    }
    return elapsed.count() / (static_cast<double>(threads) * contended_iterations);
}

template <typename measure_type>
static double best(measure_type measure) {
    double result = measure();
    for (int round = 1; round < rounds; ++round) {
        double ns = measure();
        if (ns < result) {
            result = ns;
        }
    }
    return result;
}

int main() {
    // glibc skips atomics while the process has only ever had one thread.
    std::thread([] {}).join();

    std::mutex plain;
    std::recursive_mutex recursive;
    std::recursive_mutex nested;
    nested.lock();

    std::printf("uncontended, ns per lock+unlock pair\n");
    std::printf("  std::mutex                    %6.2f\n", best([&plain] { return uncontended_once(plain); }));
    std::printf("  std::recursive_mutex          %6.2f\n", best([&recursive] { return uncontended_once(recursive); }));
    std::printf("  std::recursive_mutex, nested  %6.2f\n", best([&nested] { return uncontended_once(nested); }));
    nested.unlock();

    std::printf("%d threads on one mutex, ns per lock+unlock pair\n", threads);
    std::printf("  std::mutex                    %6.2f\n", best(contended_once<std::mutex>));
    std::printf("  std::recursive_mutex          %6.2f\n", best(contended_once<std::recursive_mutex>));
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread bench.cpp -o /tmp/bench && /tmp/bench
# -> uncontended, ns per lock+unlock pair
# ->   std::mutex                     11.51
# ->   std::recursive_mutex           11.51
# ->   std::recursive_mutex, nested    4.38
# -> 4 threads on one mutex, ns per lock+unlock pair
# ->   std::mutex                     85.10
# ->   std::recursive_mutex           84.26
```

</details>

Chạy thêm 10 lần, đơn vị là ns cho một cặp lock và unlock:

<div align="center">

| Phép đo | `std::mutex` | `std::recursive_mutex` | Lock lồng thêm một cấp |
|:---|---:|---:|---:|
| Không tranh chấp | 11.44-12.26 | 11.48-12.65 | 4.22-4.73 |
| 4 thread tranh một mutex | 67.35-89.71 | 72.37-95.28 | Không đo |

</div>

- **Lần lock đầu ngang `std::mutex`.** Trong cùng một lần chạy, `std::recursive_mutex` chậm hơn tối đa 4%. Cả hai dùng cùng một lệnh CAS lúc lock và một lệnh exchange lúc unlock. Phần kiểm chủ và ghi `__count` không đáng kể.
- **Lock lồng chỉ tốn 37-39% lần lock đầu.** Nó không có lệnh atomic nào, chỉ so TID và tăng giảm `__count` (mục 5.2). Hai lệnh có tiền tố `lock` gần như là toàn bộ giá của một cặp lock và unlock (mục 3.4 của [mutex.md](../../mutex.md)).
- **Có tranh chấp thì mỗi cặp đắt lên 6-8 lần.** `std::recursive_mutex` chậm hơn `std::mutex` 3-9% ở 10 lần chạy của bảng, nhưng nhanh hơn 1% ở lần chạy trong khối Output. Chênh lệch đó nhỏ so với chính cái giá của tranh chấp (mục 6 của [mutex.md](../../mutex.md)).

Đệ quy không làm mutex chậm đi. Cái giá thật nằm ở thiết kế (mục 9).

## 8. Mutex đệ quy và condition variable

### 8.1. `std::condition_variable`

`std::condition_variable::wait()` chỉ nhận `std::unique_lock<std::mutex>&` ([`condition_variable`, dòng 96-101](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L96-L101)). Nhờ vậy libstdc++ đưa thẳng `pthread_mutex_t` bên trong cho `pthread_cond_wait()` ([`bits/std_mutex.h`, dòng 150-157](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h#L150-L157)). Chương trình ở mục 8.2, build với `-DUSE_CONDITION_VARIABLE`, đổi `std::condition_variable_any` thành `std::condition_variable` và không compile được:

<details>
<summary>Output</summary>

```bash
LC_ALL=C g++ -std=c++17 -O2 -Wall -Wextra -pthread -DUSE_CONDITION_VARIABLE cv_any_depth.cpp -o /tmp/cv_cv 2>&1 | grep -E 'error|cannot convert'
# -> cv_any_depth.cpp:31:15: error: no matching function for call to 'std::condition_variable::wait(std::unique_lock<std::recursive_mutex>&, wait_until_done()::<lambda()>)'
# -> cv_any_depth.cpp:31:16: note:   cannot convert 'lock' (type 'std::unique_lock<std::recursive_mutex>') to type 'std::unique_lock<std::mutex>&'
```

</details>

### 8.2. `std::condition_variable_any`

Với mutex đệ quy, `wait()` của `std::condition_variable_any` chỉ unlock một cấp. Nó nhận mọi kiểu lock, nên compile được với `std::unique_lock<std::recursive_mutex>`. Nhưng trong libstdc++ 11, `wait()` gọi `unlock()` đúng một lần trên lock được đưa vào, rồi gọi `lock()` một lần khi thức dậy ([`condition_variable`, dòng 252-280 và 303-314](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L252-L314)). Thread đang giữ mutex ở cấp 2 thì sau `unlock()` mutex vẫn còn một cấp. Thread báo hiệu (notifier) không bao giờ lock được để đổi cờ mà điều kiện chờ kiểm tra.

Trong chương trình dưới đây, `hold_then_wait(depth)` lock lồng `depth - 1` cấp rồi gọi `wait_until_done()`. Hàm này lock thêm một cấp và chờ `done`. Sau 200 ms, main làm notifier: in `__owner` và `__count`, rồi lock để đặt `done = true`:

<details>
<summary>Code</summary>

```cpp
// condition_variable_any::wait() calls unlock() once on the lock it gets.
// With the recursive mutex held at depth 2, one level stays held while the
// waiter sleeps, so the notifier can never lock the mutex to set the flag.
// Build with -DUSE_CONDITION_VARIABLE to see that std::condition_variable
// does not accept a recursive mutex at all. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread cv_any_depth.cpp -o /tmp/cv_any_depth
//   /tmp/cv_any_depth 1
//   timeout 3 /tmp/cv_any_depth 2; echo "exit status: $?"

#include <pthread.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>

static std::recursive_mutex state_mutex;
#ifdef USE_CONDITION_VARIABLE
static std::condition_variable ready;
#else
static std::condition_variable_any ready;
#endif
static bool done = false;

static void wait_until_done() {
    std::unique_lock<std::recursive_mutex> lock(state_mutex);
    std::printf("waiter %d: wait() at depth %u\n", gettid(), state_mutex.native_handle()->__data.__count);
    ready.wait(lock, [] { return done; });
    std::printf("waiter: woke up, done = true\n");
}

static void hold_then_wait(int depth) {
    if (depth <= 1) {
        wait_until_done();
        return;
    }
    std::lock_guard<std::recursive_mutex> lock(state_mutex);
    hold_then_wait(depth - 1);
}

int main(int argc, char** argv) {
    // Line-buffer stdout so the output survives being killed by timeout.
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    int depth = 1;
    if (argc > 1) {
        depth = std::atoi(argv[1]);
    }

    std::thread waiter(hold_then_wait, depth);
    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    pthread_mutex_t* native = state_mutex.native_handle();
    std::printf("notifier: __owner = %d, __count = %u, locking...\n", native->__data.__owner, native->__data.__count);
    {
        std::lock_guard<std::recursive_mutex> lock(state_mutex);
        done = true;
    }
    std::printf("notifier: done = true, notify_one()\n");
    ready.notify_one();
    waiter.join();
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread cv_any_depth.cpp -o /tmp/cv_any_depth
/tmp/cv_any_depth 1
# -> waiter 495302: wait() at depth 1
# -> notifier: __owner = 0, __count = 0, locking...
# -> notifier: done = true, notify_one()
# -> waiter: woke up, done = true
timeout 3 /tmp/cv_any_depth 2; echo "exit status: $?"
# -> waiter 495313: wait() at depth 2
# -> notifier: __owner = 495313, __count = 1, locking...
# -> exit status: 124
```

</details>

Ở độ sâu 1, `wait()` unlock cấp duy nhất, notifier lock được và đánh thức waiter. Ở độ sâu 2 thì hai thread chờ nhau mãi:

<div align="center">

| Bước | Waiter | Notifier | `__count` |
|---:|:---|:---|---:|
| 1 | Lock hai cấp, gọi `wait()` | | 2 |
| 2 | `wait()` unlock một cấp rồi ngủ | | 1 |
| 3 | | Lock, nhưng mutex vẫn thuộc waiter, nên chờ | 1 |
| 4 | Chờ `done`, mà không ai đặt được | Chờ mutex, mà không ai unlock | 1 |

</div>

`timeout` giết process sau 3 giây. `pthread_cond_wait()` của glibc cũng chỉ unlock một cấp (mục 5.2). POSIX nói thẳng trong phần APPLICATION USAGE của [`pthread_mutexattr_settype()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutexattr_settype.html): không nên dùng mutex `PTHREAD_MUTEX_RECURSIVE` với condition variable, vì lần unlock ngầm trong `pthread_cond_wait()` *"may not actually release the mutex"*.

Muốn chờ an toàn thì lúc gọi `wait()` thread phải giữ đúng một cấp. Cả C++ lẫn POSIX đều không có hàm nào cho biết thread đang giữ mấy cấp. Trong thực tế, cách an toàn là dùng `std::mutex` với `std::condition_variable`. CPython giải được bài này vì nó tự cài mutex đệ quy, nên đọc được bộ đếm của chính mình (mục 13.2).

## 9. Mutex đệ quy và thiết kế

Mutex đệ quy thường là dấu hiệu thiết kế có vấn đề. Với mutex thường, lock được mutex nghĩa là không ai đang sửa dở dữ liệu, và mọi bất biến (invariant) đang đúng. Với mutex đệ quy, lock được chỉ có nghĩa là không thread *khác* đang sửa. Chính thread này có thể đang ở giữa một thao tác, ở một tầng gọi bên ngoài, với bất biến đang bị phá tạm thời.

Chương trình dưới đây có lớp `account` với bất biến số dư không âm. `withdraw()` kiểm số dư, gọi callback báo có giao dịch, rồi mới trừ tiền. Callback, ví dụ một quy tắc tự trích thêm, gọi `withdraw(80)` lần nữa. Đó là tái nhập (re-entry) `withdraw()` trong khi lần gọi ngoài chưa xong. Chương trình chạy ba lần: với `std::recursive_mutex`, với `std::mutex`, và với lớp `fixed_account` đã sửa:

<details>
<summary>Code</summary>

```cpp
// A callback re-enters withdraw() while the outer call is half done.
// With std::recursive_mutex the re-entry succeeds and breaks the invariant
// balance >= 0. With std::mutex the same re-entry hangs on the spot.
// fixed_account updates the balance first and calls the callback after the
// unlock, so the re-entry is just a second, separate withdrawal. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread withdraw.cpp -o /tmp/withdraw
//   /tmp/withdraw recursive
//   timeout 2 /tmp/withdraw plain; echo "exit status: $?"
//   /tmp/withdraw fixed

#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <utility>

template <typename mutex_type>
class account {
public:
    explicit account(int balance) : balance_(balance) {}

    void on_withdraw(std::function<void(int)> callback) {
        std::lock_guard<mutex_type> lock(mutex_);
        callback_ = std::move(callback);
    }

    bool withdraw(int amount) {
        std::lock_guard<mutex_type> lock(mutex_);
        if (balance_ < amount) {
            return false;
        }
        if (callback_) {
            callback_(amount);
        }
        balance_ -= amount;
        return true;
    }

    int balance() {
        std::lock_guard<mutex_type> lock(mutex_);
        return balance_;
    }

private:
    mutex_type mutex_;
    int balance_;
    std::function<void(int)> callback_;
};

class fixed_account {
public:
    explicit fixed_account(int balance) : balance_(balance) {}

    void on_withdraw(std::function<void(int)> callback) {
        std::lock_guard<std::mutex> lock(mutex_);
        callback_ = std::move(callback);
    }

    bool withdraw(int amount) {
        std::function<void(int)> callback;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!withdraw_locked(amount)) {
                return false;
            }
            callback = callback_;
        }
        if (callback) {
            callback(amount);
        }
        return true;
    }

    int balance() {
        std::lock_guard<std::mutex> lock(mutex_);
        return balance_;
    }

private:
    // Caller must hold mutex_.
    bool withdraw_locked(int amount) {
        if (balance_ < amount) {
            return false;
        }
        balance_ -= amount;
        return true;
    }

    std::mutex mutex_;
    int balance_;
    std::function<void(int)> callback_;
};

template <typename account_type>
static void run() {
    account_type acc(100);
    bool reentered = false;
    acc.on_withdraw([&acc, &reentered](int amount) {
        if (reentered) {
            return;
        }
        reentered = true;
        std::printf("callback for %d: calling withdraw(80) again\n", amount);
        bool inner = acc.withdraw(80);
        std::printf("inner withdraw(80) -> %s\n", inner ? "true" : "false");
    });
    bool outer = acc.withdraw(80);
    std::printf("outer withdraw(80) -> %s\n", outer ? "true" : "false");
    std::printf("balance = %d\n", acc.balance());
}

int main(int argc, char** argv) {
    // Line-buffer stdout so the output survives being killed by timeout.
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    const char* mode = "recursive";
    if (argc > 1) {
        mode = argv[1];
    }
    if (std::strcmp(mode, "plain") == 0) {
        run<account<std::mutex>>();
    } else if (std::strcmp(mode, "fixed") == 0) {
        run<fixed_account>();
    } else {
        run<account<std::recursive_mutex>>();
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread withdraw.cpp -o /tmp/withdraw
/tmp/withdraw recursive
# -> callback for 80: calling withdraw(80) again
# -> inner withdraw(80) -> true
# -> outer withdraw(80) -> true
# -> balance = -60
timeout 2 /tmp/withdraw plain; echo "exit status: $?"
# -> callback for 80: calling withdraw(80) again
# -> exit status: 124
/tmp/withdraw fixed
# -> callback for 80: calling withdraw(80) again
# -> inner withdraw(80) -> false
# -> outer withdraw(80) -> true
# -> balance = 20
```

</details>

Với `std::recursive_mutex`, lần gọi trong thấy số dư cũ:

<div align="center">

| Bước | Lần gọi | Việc | `balance_` |
|---:|:---|:---|---:|
| 1 | Ngoài | Kiểm 100 ≥ 80, gọi callback | 100 |
| 2 | Trong | Lock thêm một cấp, kiểm 100 ≥ 80 | 100 |
| 3 | Trong | Trừ 80 | 20 |
| 4 | Ngoài | Trừ 80 mà không kiểm lại | -60 |

</div>

Không treo, không lỗi, không cảnh báo, chỉ có dữ liệu sai. Với `std::mutex`, cùng code treo ngay ở lần lock lồng. Ồn ào hơn, nhưng debugger chỉ đúng chỗ tái nhập, và mutex errorcheck còn trả thẳng `EDEADLK` (mục 11).

David Butenhof, tác giả *Programming with POSIX Threads* và là người trong nhóm soạn chuẩn POSIX threads, kể năm 2005 vì sao POSIX có mutex đệ quy: *"Because of a dare."* ([bài trên comp.programming.threads](http://zaval.org/resources/library/butenhof1.html)). Nhóm của ông muốn chứng minh thuộc tính mutex làm được những hành vi đặc biệt mà không làm chậm đường lock chính. Ông tổng quát hóa khóa toàn cục của DCE threads thành một thuộc tính để chứng minh điều đó, và *"nobody was supposed to use recursive mutexes"*. Ông nêu hai lý do để tránh:

- **Mất dấu phạm vi khóa.** Gọi sang hàm khác trong lúc giữ khóa chỉ vì không biết khóa đang được giữ là giữ khóa lâu hơn cần, và giết khả năng chạy song song.
- **Hàm bên trong không biết bất biến.** Hàm được gọi khi mutex đã bị giữ không thể biết bất biến của hàm gọi đang ở trạng thái nào. Muốn chờ thì phải unlock hết mọi cấp, và khi đó bất biến dở dang của các tầng ngoài bị bỏ ngỏ (mục 8.2).

Cách sửa không cần đệ quy gồm ba việc. Tách phần thân ra một hàm nội bộ chỉ chạy khi khóa đã được giữ, theo quy ước đặt tên `..._locked()`. Hàm public lock đúng một lần rồi gọi nó. Code lạ như callback thì gọi sau khi unlock. `withdraw()` của `fixed_account` trong chương trình trên làm đúng như vậy:

```cpp
bool withdraw(int amount) {
    std::function<void(int)> callback;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!withdraw_locked(amount)) {
            return false;
        }
        callback = callback_;
    }
    if (callback) {
        callback(amount);
    }
    return true;
}
```

Callback giờ chạy sau khi bất biến đã đúng trở lại và mutex đã được unlock. Lần gọi lồng chỉ là một giao dịch riêng: nó thấy số dư 20 và bị từ chối, như bốn dòng cuối của Output. `withdraw_locked()` cũng là chỗ để các hàm public khác dùng lại logic mà không phải lock lần hai.

## 10. Phạm vi áp dụng

Dùng mutex đệ quy khi việc gọi lồng là thiết kế có chủ đích, như stdio, chứ không phải để chữa một deadlock vừa gặp. Cách chọn giữa các loại mutex nói chung ở mục 8 của [mutex.md](../../mutex.md).

### 10.1. Khóa của `FILE*` trong stdio

POSIX định nghĩa [`flockfile()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/flockfile.html) theo một bộ đếm khóa: chủ gọi lại thì bộ đếm tăng, thread khác phải chờ bộ đếm về 0. Nhờ vậy có thể gom nhiều lệnh in thành một khối liền bằng `flockfile()` và `funlockfile()`. Trong khi đó, mỗi `fprintf()` bên trong vẫn tự lock `FILE` thêm một lần. glibc cài khóa này bằng `_IO_lock_t` gồm `lock`, `cnt` và `owner` ([`stdio-lock.h`, dòng 26-46](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/stdio-lock.h#L26-L46)). `owner` là con trỏ tới `struct pthread` của thread, thay vì TID.

Chương trình dưới đây lock `FILE` hai cấp, gọi `fprintf()`, rồi cho thread khác thử lấy `FILE` sau mỗi lần unlock:

<details>
<summary>Code</summary>

```cpp
// The lock inside every stdio FILE is recursive: flockfile() nests, fprintf()
// locks the FILE again inside a flockfile() section, and another thread gets
// the FILE only after the owner has called funlockfile() as many times.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread stdio_lock.cpp -o /tmp/stdio_lock && /tmp/stdio_lock

#include <cstdio>
#include <cstring>
#include <thread>

static void try_from_other_thread(std::FILE* file, const char* when) {
    std::thread other([file, when] {
        int rc = ftrylockfile(file);
        if (rc == 0) {
            std::printf("%-24s other thread ftrylockfile -> 0\n", when);
            funlockfile(file);
            return;
        }
        std::printf("%-24s other thread ftrylockfile -> %s\n", when, strerrorname_np(rc));
    });
    other.join();
}

int main() {
    std::FILE* file = std::fopen("/dev/null", "w");
    if (file == nullptr) {
        return 1;
    }

    flockfile(file);
    flockfile(file);
    int written = std::fprintf(file, "fprintf locks the FILE a third time\n");
    std::printf("owner holds 2 levels, fprintf -> %d bytes\n", written);
    try_from_other_thread(file, "after 2 x flockfile:");
    funlockfile(file);
    try_from_other_thread(file, "after 1 x funlockfile:");
    funlockfile(file);
    try_from_other_thread(file, "after 2 x funlockfile:");

    std::fclose(file);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread stdio_lock.cpp -o /tmp/stdio_lock && /tmp/stdio_lock
# -> owner holds 2 levels, fprintf -> 36 bytes
# -> after 2 x flockfile:     other thread ftrylockfile -> EBUSY
# -> after 1 x funlockfile:   other thread ftrylockfile -> EBUSY
# -> after 2 x funlockfile:   other thread ftrylockfile -> 0
```

</details>

Đây là đệ quy đúng nghĩa thiết kế. Lời gọi lồng, tức `fprintf()` bên trong `flockfile()`, là có chủ đích. Lúc `fprintf()` lock lại, không có bất biến nào của `FILE` đang bị sửa dở.

### 10.2. Các trường hợp khác

- **Bọc thread safety quanh code cũ chưa phân tích hết đồ thị gọi (call graph).** Theo Butenhof, đây chính là nguồn gốc của mutex đệ quy: một khóa toàn cục bọc một thư viện không thread-safe, mà thư viện đó có thể gọi ngược vào chính nó. Chấp nhận được như một bước tạm, kèm kế hoạch tách khóa đúng chỗ.
- **Callback gọi ngược vào object**, khi không đổi được nơi gọi callback ra ngoài khóa. Điều kiện là ở mọi điểm gọi callback, bất biến của object đang đúng, không như `withdraw()` ở mục 9. Vùng đó cũng không được có `wait()` trên condition variable (mục 8.2). mdproxy trên Windows có một chỗ như vậy (mục 12.2).

## 11. Quan hệ với các loại khác

Ba kiểu mutex của POSIX khác nhau đúng ở hai tình huống: chủ lock lại, và thread không phải chủ unlock. Chương trình dưới đây thử cả ba. Lần lock thứ hai dùng `pthread_mutex_timedlock()` với hạn 200 ms, để tự deadlock hiện ra thành `ETIMEDOUT` thay vì treo:

<details>
<summary>Code</summary>

```cpp
// The two cases where the POSIX mutex types differ: the owner locks again,
// and a thread that is not the owner unlocks. The second lock uses
// pthread_mutex_timedlock so a self-deadlock ends as ETIMEDOUT, not a hang.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread relock_types.cpp -o /tmp/relock_types && /tmp/relock_types

#include <pthread.h>

#include <cstdio>
#include <cstring>
#include <ctime>
#include <thread>

static const char* err_name(int rc) {
    if (rc == 0) {
        return "0";
    }
    return strerrorname_np(rc);
}

static void probe(const char* label, int type) {
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, type);
    pthread_mutex_t m;
    pthread_mutex_init(&m, &attr);
    pthread_mutexattr_destroy(&attr);

    pthread_mutex_lock(&m);
    timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    deadline.tv_nsec += 200 * 1000 * 1000;
    if (deadline.tv_nsec >= 1000 * 1000 * 1000) {
        deadline.tv_sec += 1;
        deadline.tv_nsec -= 1000 * 1000 * 1000;
    }
    int relock = pthread_mutex_timedlock(&m, &deadline);

    int unlock = 0;
    int trylock = 0;
    std::thread other([&m, &unlock, &trylock] {
        unlock = pthread_mutex_unlock(&m);
        trylock = pthread_mutex_trylock(&m);
    });
    other.join();

    std::printf("%-11s relock: %-10s unlock by other: %-6s then trylock by other: %s\n",
            label, err_name(relock), err_name(unlock), err_name(trylock));
}

int main() {
    probe("NORMAL", PTHREAD_MUTEX_NORMAL);
    probe("ERRORCHECK", PTHREAD_MUTEX_ERRORCHECK);
    probe("RECURSIVE", PTHREAD_MUTEX_RECURSIVE);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread relock_types.cpp -o /tmp/relock_types && /tmp/relock_types
# -> NORMAL      relock: ETIMEDOUT  unlock by other: 0      then trylock by other: 0
# -> ERRORCHECK  relock: EDEADLK    unlock by other: EPERM  then trylock by other: EBUSY
# -> RECURSIVE   relock: 0          unlock by other: EPERM  then trylock by other: EBUSY
```

</details>

Kiểu normal không kiểm chủ khi unlock: thread không phải chủ unlock được, rồi lấy luôn mutex. Errorcheck và recursive cùng so `__owner`, và chỉ khác nhau khi chủ lock lại: errorcheck trả `EDEADLK`, recursive tăng `__count`. Errorcheck vì vậy là công cụ tìm lời gọi lồng ngoài ý muốn, còn recursive là để cho phép nó. Bảng đầy đủ mọi loại ở mục 7 của [mutex.md](../../mutex.md).

<div align="center">

| Loại | Quan hệ với mutex đệ quy |
|:---|:---|
| [Thường](../../mutex.md) | Lock lại thì tự deadlock, thread khác unlock thì mutex bị unlock thật |
| [Kiểm lỗi](../errorcheck/errorcheck.md) | Cùng kiểm chủ, nhưng lock lại thì trả `EDEADLK`. Dùng để bắt lời gọi lồng |
| [Có hẹn giờ](../timed_mutex/timed_mutex.md) | `std::recursive_timed_mutex` là cùng `pthread_mutex_t` kiểu 1, thêm chờ có hạn |
| [Đọc-ghi](../shared_mutex/shared_mutex.md) | C++ không có bản đệ quy: `lock_shared()` khi đang giữ là undefined behavior |
| [Bền vững](../robust/robust.md) | Kết hợp được: chủ chết thì thread sau nhận `EOWNERDEAD`, bộ đếm về 1 |
| [Dùng chung giữa process](../process_shared_mutex/process_shared_mutex.md) | Kết hợp được: pshared là một bit riêng, không phụ thuộc kiểu |
| [Giao thức ưu tiên](../priority/priority.md) | Kết hợp được: `PTHREAD_MUTEX_PI_RECURSIVE_NP`, `PTHREAD_MUTEX_PP_RECURSIVE_NP` |
| [Thích nghi](../adaptive/adaptive.md) | Không kết hợp được: thích nghi (`3`) và đệ quy (`1`) dùng chung hai bit kiểu |
| [Spinlock](../spinlock/spinlock.md) | Không có bản đệ quy: lock lại spinlock mình đang giữ là undefined behavior |

</div>

## 12. Ứng dụng trong MDD

### 12.1. File cấu hình của backend

**Bài toán.** Backend MDD giữ cấu hình chung trong `configuration.json`, qua một object `Configuration` duy nhất. Nhiều thread cùng đọc và sửa nó. Thread Central Management áp dụng setting, một handler WebSocket trả lời UI, và session thread ghi dấu của lần import allowlist lúc boot. Mỗi lần sửa đều ghi lại cả file. Không có khóa thì các lần sửa xen nhau: một setting bị mất, hoặc file bị một thread truncate trong lúc thread khác đang ghi dở. Comment ở chỗ khai báo khóa ghi đúng hai hậu quả đó ([`configuration.h`, dòng 169-174](code/mdd/configuration.h#L169-L174)).

**Cách làm.** Mọi hàm public của `Configuration` mở đầu bằng một `std::lock_guard<std::recursive_mutex>` trên cùng một `_mutex`, tổng cộng 63 chỗ trong [`configuration.cpp`](code/mdd/configuration.cpp). Khóa phải đệ quy vì các hàm public gọi nhau trong lúc giữ khóa:

<div align="center">

| Hàm lock trước | Gọi tiếp, cũng lock `_mutex` | Số cấp sâu nhất |
|:---|:---|---:|
| [`Init()`](code/mdd/configuration.cpp#L8-L15) | [`LoadConfig()`](code/mdd/configuration.cpp#L25-L39), hàm này gọi [`SaveToFile()`](code/mdd/configuration.cpp#L17-L23) | 3 |
| [`ReplaceVaultServers()`](code/mdd/configuration.cpp#L212-L240) | [`GetVaultServers()`](code/mdd/configuration.cpp#L321-L327), rồi `SaveToFile()` | 2 |

</div>

Comment ở chỗ khai báo giải thích lựa chọn đó, và khoanh luôn vùng rủi ro ([`configuration.h`, dòng 176-180](code/mdd/configuration.h#L176-L180)):

```cpp
     * RECURSIVE because the public methods call each other freely (a setter's last act is
     * SaveToFile, and several read through a getter on the way), and re-entering a plain mutex from
     * the same thread is undefined. Nothing here calls out to another subsystem while holding it,
     * so it cannot take part in a lock-order inversion. */
    mutable std::recursive_mutex _mutex;
```

Ba điều giữ cho đệ quy ở đây an toàn:

- **Không gọi ra ngoài trong lúc giữ khóa.** Trong khóa chỉ có thao tác trên `_configuration` và việc ghi file. Khóa vì vậy không thể nằm trong một vòng chờ với khóa khác (lock-order inversion, mục 5 của [mutex.md](../../mutex.md)).
- **Code lạ chạy sau khi unlock.** `ReplaceVaultServers()` báo cho một listener khi có server Vault mới. Nó chép listener ra dưới một mutex riêng, `_vault_listener_mutex`, rồi mới gọi, sau khi scope của `_mutex` đã đóng ([dòng 242-251](code/mdd/configuration.cpp#L242-L251)). Đó đúng là cách `fixed_account` gọi callback ở mục 9. Listener vì vậy đọc lại được `Configuration` mà không lock lồng ([`configuration.h`, dòng 181](code/mdd/configuration.h#L181)).
- **Mỗi lần ghi file nằm trọn trong khóa.** `SaveToFile()` ghi bằng `Utils::WriteFileDurably()` trong lúc giữ `_mutex` ([dòng 17-23](code/mdd/configuration.cpp#L17-L23)). Hai thread không bao giờ ghi file cùng lúc, nên không còn chuyện một thread truncate file trong lúc thread khác ghi dở.

### 12.2. Cổng minifilter của mdproxy

**Bài toán.** Trên Windows, mdproxy làm việc với minifilter driver WAMF qua một filter communication port. Driver chặn được truy cập vào một ổ đĩa. mdproxy hỏi ổ có đang bị chặn không, và xin cho thread của mình đọc ổ bị chặn ([`WamfImpl.cpp`, dòng 33-61](code/mdd/WamfImpl.cpp#L33-L61)). Một thread riêng nhận thông báo ổ được cắm, rút hay bị chặn từ driver ([dòng 107-186](code/mdd/WamfImpl.cpp#L107-L186)). Khi kết nối tới driver bị đứt, handle cũ không dùng được nữa, và mọi lời gọi trả `E_HANDLE`. Thư viện phải tự kết nối lại, rồi bật lại thông báo trên kết nối mới, mà nơi gọi không cần biết.

**Cách làm.** Mọi lời gọi tới port đi qua `doWithReconnect()` ([`FilterCommunicationPortWithReconnect.cpp`, dòng 69-102](code/mdd/FilterCommunicationPortWithReconnect.cpp#L69-L102)). Hàm này gọi `FilterSendMessage()` hay `FilterGetMessage()` trong lúc giữ `m_processingMutex`, một `std::recursive_mutex` ([`FilterCommunicationPortWithReconnect.h`, dòng 35](code/mdd/FilterCommunicationPortWithReconnect.h#L35)). Gặp `E_HANDLE`, nó kết nối lại, thử tối đa 60 lần, mỗi lần cách 500 ms ([dòng 35-67](code/mdd/FilterCommunicationPortWithReconnect.cpp#L35-L67)). Rồi, vẫn trong lúc giữ khóa, nó gọi callback mà `WamfImpl` đã đăng ký ([dòng 88-97](code/mdd/FilterCommunicationPortWithReconnect.cpp#L88-L97)). Callback đó là `allowNotifications(true)` ([`WamfImpl.cpp`, dòng 78](code/mdd/WamfImpl.cpp#L78)), và nó gửi lệnh xuống driver qua chính `sendMessage()` ([dòng 99-105](code/mdd/WamfImpl.cpp#L99-L105)):

<div align="center">

| Bước | Việc | Cấp đang giữ `m_processingMutex` |
|---:|:---|---:|
| 1 | Lệnh `sendMessage()` vào `doWithReconnect()` và lock | 1 |
| 2 | `FilterSendMessage()` trả `E_HANDLE`, `reconnect()` mở port mới | 1 |
| 3 | Callback gọi `allowNotifications(true)`, tức `sendMessage()` lần hai, và lock lại | 2 |
| 4 | Lệnh bật thông báo thành công, `doWithReconnect()` trong unlock | 1 |
| 5 | Hết vòng lặp đầu, vòng sau lock lại và gửi lại lệnh ban đầu trên port mới | 1 |

</div>

Với `std::mutex`, bước 3 là tự deadlock: thread chờ chính nó unlock. Mutex đệ quy cho callback dùng lại đúng đường gửi lệnh bình thường. Hai chi tiết nữa làm cách này chạy được:

- **Không ai dùng handle cũ trong lúc đổi handle.** Thread khác muốn gửi lệnh phải chờ `m_processingMutex` cho tới khi việc kết nối lại xong.
- **Thread nhận thông báo không chặn thread gửi lệnh.** `FilterGetMessage()` chạy kiểu overlapped, nên trả `ERROR_IO_PENDING` ngay mà không chờ thông báo đến. `doWithReconnect()` coi đó là thành công và unlock ([dòng 78-81](code/mdd/FilterCommunicationPortWithReconnect.cpp#L78-L81)). Thread nhận chờ thông báo ngoài khóa ([`WamfImpl.cpp`, dòng 124-131](code/mdd/WamfImpl.cpp#L124-L131)).

## 13. Ứng dụng trong mã nguồn mở

### 13.1. Khóa `dlopen` của glibc

**Bài toán.** `dlopen()` và `dlclose()` sửa dữ liệu toàn cục của dynamic loader: danh sách shared object đã nạp, scope tìm symbol, các bảng TLS. Hai thread không được sửa chúng cùng lúc. Nhưng `dlopen()` còn chạy constructor của thư viện vừa nạp, và constructor là code của thư viện đó. Nó được phép gọi `dlopen()` để nạp tiếp một thư viện khác, ngay trên thread đang chạy nó.

**Cách làm.** glibc bảo vệ cả hai hàm bằng một khóa, `_dl_load_lock`, và cố ý cho nó đệ quy. Comment ở chỗ khai báo nói thẳng lý do ([`ldsodefs.h`, dòng 378-385](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/generic/ldsodefs.h#L378-L385)):

```c
  /* During the program run we must not modify the global data of
     loaded shared object simultanously in two threads.  Therefore we
     protect `_dl_open' and `_dl_close' in dl-close.c.

     This must be a recursive lock since the initializer function of
     the loaded object might as well require a call to this function.
     At this time it is not anymore a problem to modify the tables.  */
  __rtld_lock_define_recursive (EXTERN, _dl_load_lock)
```

`_dl_open()` lock khóa này ngay đầu ([`dl-open.c`, dòng 829-830](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-open.c#L829-L830)) và chỉ unlock ở cuối ([dòng 931-932](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-open.c#L931-L932)). Ở giữa, constructor của các object vừa nạp chạy qua `call_dl_init` ([dòng 797-809](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-open.c#L797-L809)). Bên dưới, `_dl_load_lock` là một `pthread_mutex_t` khởi tạo bằng `PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP` ([`libc-lockP.h`, dòng 70-73](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/libc-lockP.h#L70-L73)), đúng macro ở mục 3.3.

Câu cuối của comment là điều kiện mà mục 10.2 đòi. Lúc gọi constructor, các bảng của loader đã ở trạng thái đúng, nên lời gọi lồng không thấy dữ liệu sửa dở. `dl-open.c` còn có comment riêng cho *"a recursive dlopen"* ([dòng 890-898](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-open.c#L890-L898)).

Chương trình dưới đây build cùng một file thành hai thư viện và một chương trình. Constructor của `libouter.so` nạp `libinner.so` theo hai cách: ngay trên thread đang chạy constructor, hoặc trên một thread mới rồi join thread đó. Một watchdog đọc `/proc/self/task/<tid>/syscall` của thread còn đang chờ, rồi đọc futex word nó ngủ trên đó như một `pthread_mutex_t`. Lệnh gdb cuối cùng đọc offset của `_dl_load_lock` từ debug info của ld.so, trong gói `libc6-dbg`:

<details>
<summary>Code</summary>

```cpp
// glibc runs a library's constructor while dlopen() holds the loader lock.
// A constructor that calls dlopen() on its own thread only adds a level to
// that lock. A constructor that waits for another thread that calls dlopen()
// deadlocks, and the program prints the mutex that thread sleeps on.
// The same file builds two libraries and the program. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -fPIC -shared -DINNER dlopen_ctor.cpp -o /tmp/libinner.so
//   g++ -std=c++17 -O2 -Wall -Wextra -fPIC -shared -pthread -DOUTER dlopen_ctor.cpp -o /tmp/libouter.so
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread dlopen_ctor.cpp -o /tmp/dlopen_ctor -ldl
//   /tmp/dlopen_ctor same
//   /tmp/dlopen_ctor thread

#if defined(INNER)

extern "C" int inner_value() { return 42; }

#elif defined(OUTER)

#include <dlfcn.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

static void open_inner(const char* who) {
    std::printf("%s (tid %d): dlopen(libinner.so)...\n", who, gettid());
    void* handle = dlopen("/tmp/libinner.so", RTLD_NOW);
    std::printf("%s: dlopen(libinner.so) -> %s\n", who, handle != nullptr ? "ok" : dlerror());
}

__attribute__((constructor)) static void outer_init() {
    const char* mode = std::getenv("CTOR_MODE");
    if (mode != nullptr && std::strcmp(mode, "thread") == 0) {
        std::thread worker(open_inner, "new thread");
        worker.join();
        return;
    }
    open_inner("constructor");
}

#else

#include <dirent.h>
#include <dlfcn.h>
#include <pthread.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

// Address of the loader's global data in ld.so. It is looked up before any
// dlopen(): the dl* functions take the loader lock themselves, so the watchdog
// cannot call them while main holds that lock.
static unsigned long loader_data = 0;

// Every thread other than main and the watchdog: print the futex it sleeps on,
// read as a pthread_mutex_t.
static void report_waiters(pid_t main_tid) {
    DIR* dir = opendir("/proc/self/task");
    if (dir == nullptr) {
        return;
    }
    while (dirent* entry = readdir(dir)) {
        pid_t tid = std::atoi(entry->d_name);
        if (tid <= 0 || tid == main_tid || tid == gettid()) {
            continue;
        }
        std::string path = "/proc/self/task/" + std::to_string(tid) + "/syscall";
        std::FILE* file = std::fopen(path.c_str(), "r");
        if (file == nullptr) {
            continue;
        }
        long nr = 0;
        unsigned long address = 0;
        if (std::fscanf(file, "%ld %lx", &nr, &address) == 2 && nr == 202) {
            std::printf("watchdog: tid %d sleeps in futex() on _rtld_global+%lu, the loader's data\n",
                    tid, address - loader_data);
            auto* m = reinterpret_cast<pthread_mutex_t*>(address);
            std::printf("watchdog: as a pthread_mutex_t: __kind = %d, __owner = %d (main is %d), __count = %u\n",
                    m->__data.__kind, m->__data.__owner, main_tid, m->__data.__count);
        }
        std::fclose(file);
    }
    closedir(dir);
}

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    const char* mode = "same";
    if (argc > 1) {
        mode = argv[1];
    }
    setenv("CTOR_MODE", mode, 1);
    loader_data = reinterpret_cast<unsigned long>(dlvsym(RTLD_DEFAULT, "_rtld_global", "GLIBC_PRIVATE"));

    pid_t main_tid = gettid();
    std::thread watchdog([main_tid] {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        std::printf("watchdog: main is still inside dlopen(libouter.so) after 1 s\n");
        report_waiters(main_tid);
        std::_Exit(1);
    });
    watchdog.detach();

    void* outer = dlopen("/tmp/libouter.so", RTLD_NOW);
    std::printf("main: dlopen(libouter.so) -> %s\n", outer != nullptr ? "ok" : dlerror());
}

#endif
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -fPIC -shared -DINNER dlopen_ctor.cpp -o /tmp/libinner.so
g++ -std=c++17 -O2 -Wall -Wextra -fPIC -shared -pthread -DOUTER dlopen_ctor.cpp -o /tmp/libouter.so
g++ -std=c++17 -O2 -Wall -Wextra -pthread dlopen_ctor.cpp -o /tmp/dlopen_ctor -ldl
/tmp/dlopen_ctor same
# -> constructor (tid 495490): dlopen(libinner.so)...
# -> constructor: dlopen(libinner.so) -> ok
# -> main: dlopen(libouter.so) -> ok
/tmp/dlopen_ctor thread; echo "exit status: $?"
# -> new thread (tid 495495): dlopen(libinner.so)...
# -> watchdog: main is still inside dlopen(libouter.so) after 1 s
# -> watchdog: tid 495495 sleeps in futex() on _rtld_global+2568, the loader's data
# -> watchdog: as a pthread_mutex_t: __kind = 1, __owner = 495493 (main is 495493), __count = 1
# -> exit status: 1
gdb -q -batch -ex 'p &((struct rtld_global *) 0)->_dl_load_lock' /lib64/ld-linux-x86-64.so.2
# -> $1 = (__rtld_lock_recursive_t *) 0xa08
```

</details>

- **Cùng thread thì nạp được.** Constructor gọi `dlopen()` trong lúc chính thread của nó đang giữ `_dl_load_lock`. Lần lock thứ hai chỉ tăng bộ đếm, nên `libinner.so` nạp xong, và `dlopen()` của main trả về bình thường.
- **Thread khác thì deadlock.** Thread mới ngủ trên `_rtld_global+2568`, mà `0xa08` trong output của gdb chính là 2568, tức `_dl_load_lock`. Mutex đó có `__kind = 1`, chủ là main, `__count = 1`. Main thì đang chờ join thread mới bên trong constructor. Hai thread chờ nhau mãi, nên watchdog phải kết thúc process.

Watchdog lấy địa chỉ `_rtld_global` trước khi gọi `dlopen()`, vì chính `dlsym()`, `dlvsym()` và `dladdr()` cũng lock `_dl_load_lock` ([`dlfcn/dlsym.c`, dòng 52](https://github.com/bminor/glibc/blob/glibc-2.35/dlfcn/dlsym.c#L52), [`elf/dl-addr.c`, dòng 131](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-addr.c#L131)). Gọi chúng trong watchdog thì watchdog cũng chờ mãi.

> Đệ quy chỉ cứu lời gọi lồng trên cùng thread. Constructor mà chờ một thread khác gọi `dlopen()` thì vẫn deadlock.

### 13.2. `RLock` và `Condition` của CPython

**Bài toán.** `threading.Condition` của Python mặc định dùng một `RLock`, tức một mutex đệ quy ([`Lib/threading.py`, dòng 290-306](https://github.com/python/cpython/blob/v3.14.8/Lib/threading.py#L290-L306)). `wait()` phải unlock để thread khác vào đổi điều kiện. Mục 8.2 cho thấy chỉ unlock một cấp là deadlock, mà cả C++ lẫn POSIX đều không có hàm nào cho biết thread đang giữ mấy cấp.

**Cách làm.** `RLock` là khóa CPython tự cài: một thread chủ `thread` và một bộ đếm `level`, trên một `PyMutex` không đệ quy ([`Python/lock.c`, dòng 380-433](https://github.com/python/cpython/blob/v3.14.8/Python/lock.c#L380-L433)). Vì tự cài, nó đọc và ghi được chính bộ đếm của mình. `Condition.wait()` gọi `_release_save()` thay cho `release()` ([dòng 365](https://github.com/python/cpython/blob/v3.14.8/Lib/threading.py#L365)), và gọi `_acquire_restore()` khi thức dậy ([dòng 378](https://github.com/python/cpython/blob/v3.14.8/Lib/threading.py#L378)). Phần chính của `_release_save()` bản C ([`Modules/_threadmodule.c`, dòng 1160-1164](https://github.com/python/cpython/blob/v3.14.8/Modules/_threadmodule.c#L1160-L1164)):

```c
    PyThread_ident_t owner = self->lock.thread;
    Py_ssize_t count = self->lock.level + 1;
    self->lock.level = 0;  // ensure the unlock releases the lock
    _PyRecursiveMutex_Unlock(&self->lock);
    return Py_BuildValue("n" Py_PARSE_THREAD_IDENT_T, count, owner);
```

`level` chỉ đếm các cấp thêm, nên số cấp thật là `level + 1`. Hàm ghi lại số cấp và chủ, ép `level` về 0 để một lần unlock trả hẳn mutex, rồi đưa cặp đó cho `Condition` giữ trong lúc chờ. `_acquire_restore()` lock lại và đặt `level = count - 1` ([dòng 1126-1141](https://github.com/python/cpython/blob/v3.14.8/Modules/_threadmodule.c#L1126-L1141)). Trong lúc chờ, mutex thật sự tự do, nên notifier lấy được khóa, và deadlock ở mục 8.2 không xảy ra.

> Unlock hết mọi cấp chữa được deadlock, không chữa được bất biến. Các tầng gọi bên ngoài vẫn tưởng mình đang giữ khóa, trong khi thread khác đã vào và sửa dữ liệu. Đó đúng là lý do thứ hai của Butenhof ở mục 9.

`RLock` còn kiểm chủ khi unlock: `release()` từ thread không phải chủ ném `RuntimeError` *"cannot release un-acquired lock"* ([dòng 1086-1088](https://github.com/python/cpython/blob/v3.14.8/Modules/_threadmodule.c#L1086-L1088)). `unlock()` sai thread của `std::recursive_mutex` trên libstdc++ thì không báo gì (mục 5.1).

## 14. Sai lầm thường gặp

- **Dùng mutex đệ quy để chữa deadlock khi hàm public gọi hàm public.** Deadlock biến mất, nhưng hàm bên trong chạy trên bất biến đang dở: số dư thành `-60`. Tách hàm `..._locked()` (mục 9).
- **Tin rằng `unlock()` sai thread của `std::recursive_mutex` sẽ báo lỗi.** Đó là undefined behavior. libstdc++ bỏ qua `EPERM` của glibc, nên lời gọi không làm gì (mục 4, mục 5.1).
- **Unlock thiếu một lần.** Mutex còn một cấp, và thread khác chờ mãi. Dùng một `std::lock_guard` cho mỗi cấp thay vì gọi tay (mục 2).
- **Chờ condition variable khi đang giữ hơn một cấp.** `wait()` chỉ unlock một cấp, nên notifier không bao giờ lock được (mục 8.2).
- **Tưởng `std::condition_variable` dùng được với `std::recursive_mutex`.** Code không compile. `std::condition_variable_any` thì compile, nhưng vẫn dính lỗi ở trên (mục 8.1).
- **Để thread kết thúc khi còn giữ mutex.** Mutex bị giữ mãi, và thread mới nhận lại TID cũ trở thành chủ (mục 6).
- **Nghĩ đệ quy cứu được mọi lời gọi lồng.** Nó chỉ cứu lời gọi trên cùng thread. Constructor chờ một thread khác gọi `dlopen()` vẫn deadlock (mục 13.1).
- **Nghĩ mutex đệ quy chậm hơn hẳn `std::mutex`.** Lần lock đầu ngang nhau, còn lock lồng rẻ hơn. Cái giá nằm ở thiết kế (mục 7.2).
- **Dùng `PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP` trong code C mà không định nghĩa `_GNU_SOURCE`.** Compile báo `undeclared`. Hậu tố `_NP` cũng nhắc rằng macro này không portable (mục 3.3).
- **Hủy mutex đệ quy khi còn giữ.** glibc trả `EBUSY`, mà mã này thường không ai kiểm. Với `std::recursive_mutex` thì đó là undefined behavior (mục 4).

## 15. Tóm tắt nhanh (cheat sheet)

- **Mutex đệ quy là mutex cộng chủ cộng bộ đếm khóa.** Chủ lock thêm thì bộ đếm tăng, unlock thì giảm, về 0 mới tới lượt thread khác.
- **Cách tạo**: `std::recursive_mutex` trong `<mutex>`, `std::recursive_timed_mutex` nếu cần chờ có hạn. POSIX dùng `pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE)`. glibc có `PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP`, cần `_GNU_SOURCE` trong C.
- **Trên Linux cả ba là một**: `pthread_mutex_t` 40 byte, `__kind = 1`, chủ là TID trong `__owner`, bộ đếm là `unsigned int` `__count`.
- **Mã lỗi của glibc**: thread khác unlock, hay unlock khi tự do, nhận `EPERM`. Thread khác trylock nhận `EBUSY`. Quá 4294967295 cấp thì `EAGAIN`. Hủy khi đang giữ thì `EBUSY`.
- **libstdc++**: `lock()` ném `std::system_error` khi lỗi, `try_lock()` trả `false`, `unlock()` bỏ qua lỗi. Unlock sai thread vì vậy không báo gì.
- **Chi phí**: lần lock đầu ngang `std::mutex`. Lock lồng chỉ tốn khoảng 37% lần lock đầu, vì không có lệnh atomic và không vào kernel.
- **Kernel không biết gì về đệ quy.** Nó chỉ thấy futex word khi có tranh chấp. Chủ chết thì mutex bị giữ mãi, TID được cấp lại thì thread mới thành chủ. Cần sống sót qua chuyện đó thì thêm robust.
- **Condition variable**: `std::condition_variable` không nhận mutex đệ quy. `std::condition_variable_any` và `pthread_cond_wait()` chỉ unlock một cấp, nên từ cấp 2 trở lên là deadlock.
- **Thiết kế**: đệ quy che lỗi tái nhập khi bất biến đang dở. Thay bằng hàm `..._locked()` và gọi callback ngoài khóa. Dùng errorcheck để bắt lời gọi lồng ngoài ý muốn.
- **Chỗ dùng đúng có sẵn**: khóa của `FILE*` trong stdio, `_dl_load_lock` của glibc, `Configuration` của backend MDD.

## 16. Nguồn tham khảo

- Bản nháp chuẩn C++: [[thread.mutex.recursive]](https://eel.is/c++draft/thread.mutex.recursive) (cấp sở hữu, hết cấp thì `try_lock()` thất bại và `lock()` ném `system_error`, hủy khi còn bị giữ hay thread kết thúc khi còn giữ là undefined behavior), [[thread.mutex.requirements.mutex.general]](https://eel.is/c++draft/thread.mutex.requirements.mutex.general) (điều kiện tiên quyết của `unlock()`), [[thread.condition.condvar]](https://eel.is/c++draft/thread.condition.condvar) (`wait()` chỉ nhận `unique_lock<mutex>`), [[thread.sharedmutex.requirements.general]](https://eel.is/c++draft/thread.sharedmutex.requirements.general) (`lock_shared()` khi đang giữ).
- cppreference: [`std::recursive_mutex`](https://en.cppreference.com/w/cpp/thread/recursive_mutex), [`std::recursive_timed_mutex`](https://en.cppreference.com/w/cpp/thread/recursive_timed_mutex), [`std::condition_variable_any`](https://en.cppreference.com/w/cpp/thread/condition_variable_any).
- POSIX: [`pthread_mutex_lock()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutex_lock.html) (bảng lock lại theo từng kiểu, bộ đếm khóa, `EAGAIN`), [`pthread_mutexattr_settype()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutexattr_settype.html) (APPLICATION USAGE về condition variable), [`pthread_mutexattr_getrobust()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutexattr_getrobust.html) (`PTHREAD_MUTEX_STALLED`), [`pthread_mutex_destroy()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutex_destroy.html), [`flockfile()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/flockfile.html) (bộ đếm khóa của `FILE`), [`pthread_spin_lock()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_spin_lock.html).
- glibc 2.35: [`nptl/pthread_mutex_lock.c`, dòng 108-173](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_lock.c#L108-L173) (nhánh đệ quy), [`nptl/pthread_mutex_unlock.c`, dòng 57-91](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L57-L91), [`nptl/pthread_mutex_trylock.c`, dòng 37-59](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_trylock.c#L37-L59), [`nptl/pthread_mutex_destroy.c`, dòng 31-34](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_destroy.c#L31-L34), [`nptl/pthread_cond_wait.c`, dòng 419](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L419), [`sysdeps/nptl/pthread.h`, dòng 46-58 và 92-94](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/pthread.h#L46-L94), [`sysdeps/x86/nptl/bits/struct_mutex.h`, dòng 22-36](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86/nptl/bits/struct_mutex.h#L22-L36), [`sysdeps/x86_64/nptl/tcb-access.h`, dòng 20-41](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/x86_64/nptl/tcb-access.h#L20-L41), [`sysdeps/nptl/stdio-lock.h`, dòng 26-46](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/stdio-lock.h#L26-L46).
- glibc 2.35, cho mục 13.1: [`sysdeps/generic/ldsodefs.h`, dòng 378-385](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/generic/ldsodefs.h#L378-L385), [`elf/dl-open.c`, dòng 797-932](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-open.c#L797-L932), [`sysdeps/nptl/libc-lockP.h`, dòng 70-73](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/libc-lockP.h#L70-L73), [`dlfcn/dlsym.c`, dòng 52](https://github.com/bminor/glibc/blob/glibc-2.35/dlfcn/dlsym.c#L52) và [`elf/dl-addr.c`, dòng 131](https://github.com/bminor/glibc/blob/glibc-2.35/elf/dl-addr.c#L131) (hai hàm này cũng lock `_dl_load_lock`).
- GCC 11.4: [`libstdc++-v3/include/std/mutex`, dòng 66-127 và 277-279](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/mutex#L66-L279), [`libstdc++-v3/include/std/condition_variable`, dòng 96-101 và 252-314](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L96-L314), [`libstdc++-v3/include/bits/std_mutex.h`, dòng 150-157](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h#L150-L157), [`libgcc/gthr-posix.h`, dòng 51-65](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libgcc/gthr-posix.h#L51-L65), [libstdc++ FAQ, mục 4.3](https://gcc.gnu.org/onlinedocs/libstdc++/faq.html#faq.predefined) (`g++` luôn định nghĩa `_GNU_SOURCE` trên GNU/Linux).
- Linux v6.8: [`Documentation/locking/mutex-design.rst`, dòng 83](https://github.com/torvalds/linux/blob/v6.8/Documentation/locking/mutex-design.rst?plain=1#L83) (mutex của kernel cấm đệ quy), [`kernel/pid.c`, dòng 236-237](https://github.com/torvalds/linux/blob/v6.8/kernel/pid.c#L236-L237) (cấp PID theo vòng). Linux man-pages: [`pid_namespaces(7)`](https://man7.org/linux/man-pages/man7/pid_namespaces.7.html) (`ns_last_pid`), [`unshare(1)`](https://man7.org/linux/man-pages/man1/unshare.1.html), [`pthread_mutexattr_setrobust(3)`](https://man7.org/linux/man-pages/man3/pthread_mutexattr_setrobust.3.html).
- David Butenhof, [*Re: recursive mutexes*](http://zaval.org/resources/library/butenhof1.html), comp.programming.threads, 17/5/2005 (vì sao POSIX có mutex đệ quy và vì sao nên tránh). Sách [*Programming with POSIX Threads*](https://www.informit.com/store/programming-with-posix-threads-9780201633924), Addison-Wesley, 1997.
- CPython 3.14.8, cho mục 13.2: [`Modules/_threadmodule.c`, dòng 1083-1165](https://github.com/python/cpython/blob/v3.14.8/Modules/_threadmodule.c#L1083-L1165) (`release`, `_acquire_restore`, `_release_save` của `RLock`), [`Python/lock.c`, dòng 380-433](https://github.com/python/cpython/blob/v3.14.8/Python/lock.c#L380-L433) (`_PyRecursiveMutex`), [`Lib/threading.py`, dòng 290-378](https://github.com/python/cpython/blob/v3.14.8/Lib/threading.py#L290-L378) (`Condition`).
- MDD: submodule `mdd-drive-backend` commit `40d78b2f`: `settings/configuration.h`, `settings/configuration.cpp`. Submodule `xplat` commit `1e9aa9eb`: `fv-win-driver/src/LibWamfApi/FilterCommunicationPortWithReconnect.h`, `FilterCommunicationPortWithReconnect.cpp`, `WamfImpl.cpp`. Tất cả chép ở [`code/mdd/`](code/mdd/).
