# Condition variable

> Note này đọc sau [mutex.md](../mutex/mutex.md), nhất là mục 3.1 (futex word), mục 3.3 (lock và unlock trong glibc) và mục 4 (`std::unique_lock`), cùng mục 3 của [producer-consumer.md](../producer-consumer/producer-consumer.md). Mutex cho mỗi lúc một thread vào critical section. Condition variable cho một thread ngủ tới khi dữ liệu do mutex bảo vệ đổi sang trạng thái nó cần. Futex chưa có note riêng, note đó sẽ nằm ở `multithread/futex/`. Ở đây chỉ dùng hai thao tác của futex: wait (so giá trị rồi ngủ) và wake.
>
> Điều đáng ngạc nhiên nhất: vòng `while` quanh `wait` không phải để đề phòng signal của POSIX. Trong lab ở mục 7.1, 1000 lần `SIGUSR1` không làm `pthread_cond_wait` trả về lần nào. Nhưng khi có thêm một thread lấy việc bằng cách lock và kiểm hàng đợi liên tục, 99.93-100% số lần consumer chờ trên condvar thức dậy thì hàng đợi đã rỗng (mục 7.2).
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc 2.35 (bản `2.35-0ubuntu3.19`), GCC 11.4 với libstdc++ 11 (x86-64), strace 5.16, CPU Intel Core Ultra 7 165H với 22 CPU. Lab đo thời gian ghim thread vào P-core (CPU 0-11), máy cắm sạc, governor `powersave`, EPP `balance_performance`, turbo bật, và in các điều kiện này trong Output. Các lab đo thời gian giữ một file khóa chung bằng `flock` để không chạy chồng lên nhau. Lab chỉnh giờ hệ thống (mục 9.3) chạy trong máy ảo Ubuntu 24.04.5, kernel `6.8.0-147-generic`, glibc 2.39, GCC 13.3. Link tới glibc trỏ vào tag upstream `glibc-2.35`. Ubuntu thêm đúng một bản vá vào condvar (mục 6.5). Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Code MDD và DTK được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/) và [`code/dtk/`](code/dtk/), giữ đúng số dòng.

## 1. Ý chính cần nắm

**Condition variable** (condvar) là hàng chờ cho các thread đợi một điều kiện trên dữ liệu chung. Thread làm đổi dữ liệu dùng nó để đánh thức thread đang chờ. Bản thân condvar không chứa điều kiện và không nhớ đã có ai báo. Điều kiện nằm trong dữ liệu, và dữ liệu do một mutex bảo vệ.

> Đổi dữ liệu khi đang giữ mutex, rồi mới `notify`. Bên chờ kiểm điều kiện trong vòng `while`, cũng khi giữ mutex. Thiếu vế đầu thì có lúc thread chờ ngủ mãi (mục 4). Thiếu vế sau thì có lúc thread chạy tiếp khi điều kiện đang sai (mục 7).

Bốn điều quan trọng nhất:

- **Là gì**: một hàng chờ không có bộ nhớ. `wait` unlock mutex và vào hàng chờ trong một bước, rồi lock lại mutex trước khi trả về. `notify` chỉ đánh thức thread đang nằm trong hàng. Không ai chờ thì `notify` không để lại gì (mục 2.2).
- **Để làm gì**: chờ một trạng thái của dữ liệu, như "hàng có phần tử", "còn chỗ cho lượt tải mới" hay "đã tới hạn hoặc có lệnh dừng", mà không tốn CPU khi chờ (mục 2.1).
- **Vì sao phải có mutex và vòng `while`**: mutex khép khoảng hở giữa lúc kiểm điều kiện và lúc ngủ, nên tín hiệu không rơi vào khoảng đó (mục 4). Vòng `while` cần vì thức dậy không có nghĩa điều kiện đang đúng. Thread khác có thể đã lấy mất phần việc, và chuẩn cho phép thức giả (spurious wakeup) (mục 2.3, mục 7).
- **Dùng đúng thế nào**: `notify_one` chỉ khi mọi waiter chờ cùng một điều kiện (mục 8). Hạn chót đo bằng `steady_clock` (mục 9). Unlock rồi mới notify, trừ khi waiter có thể hủy condvar ngay khi `wait` trả về (mục 10.2, mục 11).

## 2. Định nghĩa

### 2.1. Chờ một điều kiện

Nhiều bài toán đa luồng có một thread phải đợi dữ liệu chung đạt một trạng thái: hàng đợi có phần tử, số lượt tải đang chạy giảm dưới giới hạn, hay có lệnh dừng. Trạng thái đó viết được thành một biểu thức đọc dữ liệu chung, gọi là vị từ (predicate), ví dụ `!q.empty()`. Dữ liệu chung có mutex bảo vệ, nên vị từ cũng chỉ được đọc khi giữ mutex.

Thread chờ có ba cách. Cách thứ nhất là đọc vị từ liên tục (spin), tốn trọn một core. Cách thứ hai là `sleep` một khoảng rồi đọc lại (polling): chu kỳ ngắn thì tốn CPU, chu kỳ dài thì trễ. Mục 7.1 của [producer-consumer.md](../producer-consumer/producer-consumer.md) đo cả hai cách này. Cách thứ ba là condition variable: thread chờ ngủ hẳn, và thread làm đổi dữ liệu đánh thức nó. Note gọi thread chờ là waiter, và thread đổi dữ liệu rồi gọi notify là notifier.

Đoạn code dưới đây là khuôn chuẩn. Producer đổi hàng đợi khi giữ `m`, rồi gọi `notify_one`. Consumer giữ `m`, kiểm vị từ trong vòng `while`, và chỉ gọi `wait` khi vị từ sai:

```cpp
std::mutex m;
std::condition_variable cv;
std::queue<int> q;

void produce(int x) {
    { std::lock_guard<std::mutex> lock(m); q.push(x); }  // change the data under m
    cv.notify_one();                                      // then wake one waiter
}

int consume() {
    std::unique_lock<std::mutex> lock(m);
    while (q.empty())     // check again after every wakeup
        cv.wait(lock);    // unlock m, sleep, lock m again
    int x = q.front();
    q.pop();
    return x;
}
```

`cv.wait(lock)` nhận một `unique_lock` đang giữ `m`. Nó unlock `m`, ngủ, và khi thức thì lock lại `m` rồi mới trả về. Vì vậy `q.front()` luôn chạy khi giữ `m`. Hàm `cv.wait(lock, pred)` của C++ chính là vòng `while` này (mục 3.1).

### 2.2. Hợp đồng của wait và notify

POSIX và chuẩn C++ quy định condvar bằng các luật dưới đây. Mọi mục sau của note đều quay về bảng này:

<div align="center">

| Luật | Nguồn |
|:---|:---|
| `wait` unlock mutex và chặn thread một cách nguyên tử: thread nào lock được mutex sau đó thì `signal` của nó có tác dụng như gọi sau khi thread chờ đã chặn | POSIX [`pthread_cond_wait`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_wait.html#tag_17_422_03) |
| Khi `wait` trả về thành công, thread gọi đang giữ mutex | POSIX [`pthread_cond_wait`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_wait.html#tag_17_422_03) |
| `wait` có thể trả về khi không ai `notify` (spurious wakeup), nên phải kiểm lại vị từ | POSIX [`pthread_cond_wait`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_wait.html#tag_17_422_03), C++ [[thread.condition.condvar] p8](https://timsong-cpp.github.io/cppwp/n4861/thread.condition#condvar-8) |
| `signal` (`notify_one`) đánh thức ít nhất một thread đang chặn, `broadcast` (`notify_all`) đánh thức tất cả | POSIX [`pthread_cond_broadcast`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_broadcast.html#tag_17_421_03) |
| Không thread nào đang chặn thì `signal` và `broadcast` không có tác dụng gì | POSIX [`pthread_cond_broadcast`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_broadcast.html#tag_17_421_03) |
| Gọi `signal` hay `broadcast` khi giữ hay không giữ mutex đều được | POSIX [`pthread_cond_broadcast`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_broadcast.html#tag_17_421_03) |
| Các thread cùng chờ trên một condvar phải dùng cùng một mutex | POSIX [`pthread_cond_wait`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_wait.html#tag_17_422_03), C++ [p7](https://timsong-cpp.github.io/cppwp/n4861/thread.condition#condvar-7) |
| Mỗi lần `wait` gồm ba phần nguyên tử: unlock và vào hàng chờ, được bỏ chặn, lock lại. Các phần này và mọi lần `notify` nằm trong một thứ tự toàn phần | C++ [[thread.condition] p3, p4](https://timsong-cpp.github.io/cppwp/n4861/thread.condition#3) |

</div>

Hình dưới đây vẽ vòng chờ `while (!pred()) cv.wait(lock)` theo các luật trên. Thread thức dậy vì có `notify` hay vì thức giả đều phải lock lại `m` rồi kiểm lại vị từ:

<p align="center">
  <img src="images/wait_notify.svg" alt="Vòng chờ: giữ m và kiểm vị từ, wait đăng ký chờ và unlock m trong một bước, ngủ, thức do notify hay thức giả, lock lại m rồi kiểm lại vị từ">
</p>

Chữ "nguyên tử" ở dòng đầu bảng không có nghĩa là một lệnh CPU. Nó có nghĩa là: thread nào lock được `m` sau khi `wait` unlock `m`, thì `notify` của thread đó được tính là đến sau khi thread chờ đã vào hàng. glibc làm điều này bằng cách ghi thread chờ vào condvar trước, rồi mới unlock mutex (mục 6.2).

Condvar không nhớ tín hiệu. `notify` khi chưa ai chờ là mất hẳn, và thread gọi `wait` sau đó vẫn ngủ. Vì thế điều kiện phải nằm trong dữ liệu, không nằm trong condvar. Thread đến muộn đọc vị từ, thấy đúng, và không gọi `wait` nữa.

### 2.3. Ngữ nghĩa Mesa và Hoare

Có hai cách hiểu một lần signal. Hoare (1974) quy định waiter chạy ngay sau signal, trước mọi thread khác. Notifier tạm dừng tới khi waiter cho nó chạy tiếp ([Hoare, CACM trang 550-551](https://pages.cs.wisc.edu/~remzi/Classes/736/Spring2000/Papers/hoare-monitors.pdf)). Với cách này, thread chờ thức dậy là chắc chắn điều kiện vẫn đúng, nên `if` là đủ.

Lampson và Redell (1980) làm khác trong ngôn ngữ Mesa. NOTIFY chỉ là gợi ý (hint): thread chờ chạy lại "vào một lúc thuận tiện sau đó", và có thể có thread khác chạy trước nó. Vì vậy thread chờ phải kiểm lại mỗi lần thức, theo khuôn `WHILE NOT <OK to proceed> DO WAIT c ENDLOOP` ([Lampson và Redell, mục 4](https://www.bwlampson.site/23-ProcessesInMesa/Acrobat.pdf)).

Cả hai bài đặt condvar trong một monitor: một module mà mọi hàm của nó chạy khi giữ một mutex chung. Invariant của monitor là điều kiện trên dữ liệu luôn đúng mỗi khi không ai giữ mutex ([Lampson và Redell, mục 3.1](https://www.bwlampson.site/23-ProcessesInMesa/Acrobat.pdf)), ví dụ `0 <= count <= capacity` của một hàng đợi có giới hạn.

<div align="center">

| Khía cạnh | Hoare (1974) | Mesa (1980) |
|:---|:---|:---|
| Sau signal, ai chạy | Waiter chạy ngay, notifier tạm dừng | Notifier chạy tiếp, waiter chạy sau |
| Waiter được giả định gì | Điều kiện đang đúng | Chỉ invariant của monitor |
| Code chờ | `if (!ok) wait(c)` | `while (!ok) wait(c)` |
| Thay signal bằng broadcast | Không bàn tới | Luôn đúng, vì signal chỉ là gợi ý |

</div>

POSIX và C++ theo Mesa. `pthread_cond_signal` trả về cho thread gọi nó, và thread được đánh thức còn phải tranh mutex với các thread khác. Chuẩn nói thẳng là phải kiểm lại vị từ sau khi `wait` trả về (mục 2.2). OSTEP tóm lại thành một quy tắc: luôn dùng vòng `while` ([OSTEP chương 30, mục 30.2](https://pages.cs.wisc.edu/~remzi/OSTEP/threads-cv.pdf)). Mục 7 đo được chuyện thread thức dậy khi điều kiện đã sai: nó xảy ra thật, và rất thường.

Mesa có thêm một hệ quả. Vì signal chỉ là gợi ý, thay nó bằng broadcast luôn đúng, chỉ tốn thêm. Lampson và Redell dùng điều này cho covering condition: một condvar chung cho nhiều điều kiện khác nhau, và mỗi lần dữ liệu đổi thì đánh thức tất cả (mục 8).

## 3. API

### 3.1. C++

`std::condition_variable` chỉ nhận `std::unique_lock<std::mutex>`. Các hàm của nó:

<div align="center">

| Hàm | Làm gì | Trả về |
|:---|:---|:---|
| `wait(lock)` | Unlock, ngủ, lock lại | `void` |
| `wait(lock, pred)` | Đúng bằng `while (!pred()) wait(lock);` | `void` |
| `wait_until(lock, t)` | Như `wait(lock)`, thêm hạn chót `t` | `cv_status::timeout` hay `no_timeout` |
| `wait_until(lock, t, pred)` | Vòng `while` như trên, hết hạn thì thôi chờ | `pred()` lúc trả về |
| `wait_for(lock, d)`, `wait_for(lock, d, pred)` | Đúng bằng `wait_until(lock, steady_clock::now() + d, ...)` | Như `wait_until` |
| `notify_one()`, `notify_all()` | Đánh thức một, hay tất cả | `void` |
| `std::notify_all_at_thread_exit(cv, lk)` | Khi thread kết thúc: unlock và `notify_all`, sau khi biến `thread_local` đã hủy | `void` |

</div>

Nguồn của bảng: [[thread.condition.condvar] p13, p21, p30, p33, p36](https://timsong-cpp.github.io/cppwp/n4861/thread.condition#condvar-13) và [[thread.condition.nonmember] p2](https://timsong-cpp.github.io/cppwp/n4861/thread.condition#nonmember-2). Bản có vị từ nên là bản mặc định. Nó gói sẵn vòng `while`, và bản có hạn trả về `pred()` nên phân biệt được "hết hạn mà điều kiện vẫn sai" với "điều kiện vừa thành đúng ngay lúc hết hạn".

Mọi lần `wait` phải truyền vào một `unique_lock` đang giữ mutex, và các thread chờ cùng lúc phải dùng cùng một mutex ([p7](https://timsong-cpp.github.io/cppwp/n4861/thread.condition#condvar-7)). Nếu `wait` không lock lại được mutex thì chương trình gọi `std::terminate` ([p9](https://timsong-cpp.github.io/cppwp/n4861/thread.condition#condvar-9)).

Trong libstdc++ 11, `std::condition_variable` chỉ chứa một `pthread_cond_t`, và mỗi hàm gọi thẳng một hàm pthread:

<div align="center">

| Hàm C++ | Hàm glibc | Code libstdc++ 11 |
|:---|:---|:---|
| `wait(lock)` | `pthread_cond_wait` | [`bits/std_mutex.h`, dòng 150-157](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h#L150-L157) |
| `wait(lock, pred)` | Vòng `while` quanh `wait(lock)` | [`condition_variable`, dòng 98-104](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L98-L104) |
| `wait_until` với `steady_clock`, mọi `wait_for` | `pthread_cond_clockwait(..., CLOCK_MONOTONIC, ...)` | [`condition_variable`, dòng 186-205](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L186-L205), [`std_mutex.h`, dòng 165-171](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h#L165-L171) |
| `wait_until` với `system_clock` | `pthread_cond_timedwait` (clock mặc định là `CLOCK_REALTIME`) | [`condition_variable`, dòng 208-226](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L208-L226), [`std_mutex.h`, dòng 159-163](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h#L159-L163) |
| `wait_until` với clock khác | Đổi hạn chót sang `steady_clock`, khi trả về thì đọc lại clock của người gọi | [`condition_variable`, dòng 120-143](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L120-L143) |
| `notify_one()`, `notify_all()` | `pthread_cond_signal`, `pthread_cond_broadcast` | [`std_mutex.h`, dòng 174-184](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h#L174-L184) |
| Destructor | `pthread_cond_destroy` | [`std_mutex.h`, dòng 139-143](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h#L139-L143) |

</div>

Bản `wait_until` có hạn không lấy mã lỗi của glibc làm kết quả. Nó đọc lại clock rồi so với hạn chót để trả `timeout` hay `no_timeout` ([dòng 203-204](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L203-L204)). Mục 9.1 xem clock nào đi xuống kernel.

`notify_all_at_thread_exit(cv, lk)` dùng khi thread cần báo "tôi đã xong hẳn", kể cả phần hủy biến `thread_local`. Hàm nhận quyền giữ mutex từ `lk`. Khi thread kết thúc, libstdc++ unlock mutex rồi gọi `notify_all` ([`condition_variable.cc`, dòng 81-128](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/src/c%2B%2B11/condition_variable.cc#L81-L128)). Mutex bị giữ suốt từ lúc gọi tới lúc thread kết thúc, nên thread chờ chỉ thấy vị từ đúng khi mọi thứ đã hủy xong.

### 3.2. POSIX

Phía C có các hàm sau:

<div align="center">

| Hàm | Ý nghĩa |
|:---|:---|
| `pthread_cond_init(&c, &attr)`, `PTHREAD_COND_INITIALIZER` | Tạo condvar. `attr` chọn clock cho hạn chót và cho phép dùng giữa các process |
| `pthread_cond_destroy(&c)` | Hủy condvar. Chỉ an toàn khi không thread nào đang chặn trên nó (mục 11) |
| `pthread_cond_wait(&c, &m)` | Chờ không hạn |
| `pthread_cond_timedwait(&c, &m, &abs)` | Hạn chót tuyệt đối, theo clock trong attr của condvar |
| `pthread_cond_clockwait(&c, &m, clk, &abs)` | Hạn chót theo clock truyền vào. Có từ glibc 2.30, vào POSIX từ bản 2024 |
| `pthread_cond_signal(&c)`, `pthread_cond_broadcast(&c)` | Đánh thức ít nhất một, hay tất cả |
| `pthread_condattr_setclock`, `pthread_condattr_setpshared` | Chọn clock cho `timedwait`, cho phép dùng giữa các process (mục 12) |

</div>

Ba hàm chờ đều là cancellation point. Khi thread bị cancel lúc đang chờ, mutex được lock lại trước khi các cleanup handler chạy ([POSIX, DESCRIPTION](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_wait.html#tag_17_422_03)). Nguồn của dòng `clockwait`: [glibc 2.30 NEWS](https://github.com/bminor/glibc/blob/glibc-2.30/NEWS#L43-L50) và [CHANGE HISTORY Issue 8](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_wait.html#tag_17_422_14).

Chương trình dưới đây gọi từng hàm với một đầu vào sai hay một tình huống biên, rồi in mã trả về. Mỗi ca có hạn chờ được gọi 7 lần. Chương trình in trung vị và khoảng min-max thời gian của riêng lời gọi đó, số lần thread thật sự ngủ, và mutex có còn bị giữ sau khi hàm trả về không. "Ngủ" đo bằng số context switch tự nguyện (`ru_nvcsw` của `getrusage(RUSAGE_THREAD)`) quanh lời gọi. Mutex còn bị giữ thì người gọi lock lại một mutex ERRORCHECK sẽ nhận `EDEADLK`, và `trylock` từ thread khác nhận `EBUSY`. Hai ca `wait` với mutex mặc định chạy trong process con, vì một ca chặn mãi và phải bị kill. Với lời gọi chậm nhất trong 7 lần, chương trình in thêm run delay đọc quanh lời gọi: thời gian thread đã sẵn sàng chạy nhưng phải đợi CPU (trường 2 của `/proc/thread-self/schedstat`). Chương trình chạy 6 lần, và một script Python tổng hợp thời gian của cả 6 lần:

<details>
<summary>Code (api_errors.cpp)</summary>

```cpp
// api_errors.cpp: return values of the pthread condvar API on glibc 2.35.
// Each case changes one input and prints the call, the input, the return
// value as an errno name and, for the timed calls, the time taken
// (7 repetitions: median and min-max). The caller runs on CPU 2, the
// helper that probes the mutex with trylock runs on CPU 3. For the slowest
// of the 7 calls it also prints the run delay (time runnable but waiting
// for a CPU, field 2 of /proc/thread-self/schedstat) read around the call.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread api_errors.cpp -o api_errors
//   ./api_errors
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <pthread.h>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

static const int reps = 7;

static const char* ename(int e) {
  if (e == 0) return "0";
  const char* n = strerrorname_np(e);
  return n ? n : "?";
}

static const char* cname(clockid_t c) {
  switch (c) {
    case CLOCK_REALTIME: return "CLOCK_REALTIME";
    case CLOCK_MONOTONIC: return "CLOCK_MONOTONIC";
    case CLOCK_PROCESS_CPUTIME_ID: return "CLOCK_PROCESS_CPUTIME_ID";
    case CLOCK_BOOTTIME: return "CLOCK_BOOTTIME";
  }
  return "?";
}

static long long now_ns() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1000000000LL + t.tv_nsec;
}

// voluntary context switches of the calling thread
static long vcsw() {
  rusage u;
  getrusage(RUSAGE_THREAD, &u);
  return u.ru_nvcsw;
}

// run delay of the calling thread in ns
static long long run_delay() {
  long long d = -1;
  FILE* f = fopen("/proc/thread-self/schedstat", "r");
  if (f) {
    if (fscanf(f, "%*s %lld", &d) != 1) d = -1;
    fclose(f);
  }
  return d;
}

static void pin(int cpu) {
  cpu_set_t s;
  CPU_ZERO(&s);
  CPU_SET(cpu, &s);
  pthread_setaffinity_np(pthread_self(), sizeof s, &s);
}

static timespec after(clockid_t c, long ns) {
  timespec t;
  clock_gettime(c, &t);
  t.tv_nsec += ns;
  while (t.tv_nsec >= 1000000000) {
    t.tv_nsec -= 1000000000;
    t.tv_sec += 1;
  }
  while (t.tv_nsec < 0) {
    t.tv_nsec += 1000000000;
    t.tv_sec -= 1;
  }
  return t;
}

struct probe_arg {
  pthread_mutex_t* m;
  int ret;
  int cpu;
};

static void* probe_fn(void* p) {
  probe_arg* a = static_cast<probe_arg*>(p);
  pin(3);
  a->cpu = sched_getcpu();
  a->ret = pthread_mutex_trylock(a->m);
  if (a->ret == 0) pthread_mutex_unlock(a->m);
  return nullptr;
}

// trylock from another thread: EBUSY means somebody holds the mutex.
static int trylock_other(pthread_mutex_t* m, int* cpu) {
  probe_arg a{m, -1, -1};
  pthread_t t;
  pthread_create(&t, nullptr, probe_fn, &a);
  pthread_join(t, nullptr);
  *cpu = a.cpu;
  return a.ret;
}

static void init_mutex(pthread_mutex_t* m, int type) {
  pthread_mutexattr_t ma;
  pthread_mutexattr_init(&ma);
  pthread_mutexattr_settype(&ma, type);
  pthread_mutex_init(m, &ma);
  pthread_mutexattr_destroy(&ma);
}

struct stats {
  double med, lo, hi;
};

static stats summarize(std::vector<long long> v) {
  std::sort(v.begin(), v.end());
  return {v[v.size() / 2] / 1000.0, v.front() / 1000.0, v.back() / 1000.0};
}

// kind 0 = pthread_cond_timedwait, 1 = pthread_cond_clockwait.
// make() builds a fresh abstime for each repetition.
template <class F>
static void timed_case(const char* call, const char* input, int kind,
                       clockid_t clk, F make) {
  pthread_mutex_t m;
  init_mutex(&m, PTHREAD_MUTEX_ERRORCHECK);
  pthread_cond_t c = PTHREAD_COND_INITIALIZER;
  std::vector<long long> t, rd;
  int ret = -1, held = 0, busy = 0, cpu = -1, probe_cpu = -1;
  long sw = 0;
  for (int i = 0; i < reps; i++) {
    pthread_mutex_lock(&m);
    long long d0 = run_delay();
    timespec abs = make();
    long v0 = vcsw();
    long long t0 = now_ns();
    if (kind == 0)
      ret = pthread_cond_timedwait(&c, &m, &abs);
    else
      ret = pthread_cond_clockwait(&c, &m, clk, &abs);
    t.push_back(now_ns() - t0);
    sw += vcsw() - v0;
    rd.push_back(run_delay() - d0);
    cpu = sched_getcpu();
    if (trylock_other(&m, &probe_cpu) == EBUSY) busy++;
    if (pthread_mutex_lock(&m) == EDEADLK) held++;
    pthread_mutex_unlock(&m);
  }
  stats s = summarize(t);
  printf("%-22s %-36s -> %-9s %7.2f us [%.2f-%.2f] sleeps %ld/%d cpu%d,"
         " then relock EDEADLK %d/%d, trylock on cpu%d EBUSY %d/%d\n",
         call, input, ename(ret), s.med, s.lo, s.hi, sw, reps, cpu, held,
         reps, probe_cpu, busy, reps);
  size_t k = std::max_element(t.begin(), t.end()) - t.begin();
  printf("%-22s %-36s -> slowest %.2f us, run delay around it %.2f us\n",
         call, input, t[k] / 1000.0, rd[k] / 1000.0);
  pthread_cond_destroy(&c);
  pthread_mutex_destroy(&m);
}

static void setclock_case(pthread_condattr_t* a, clockid_t c) {
  int r = pthread_condattr_setclock(a, c);
  clockid_t back = -1;
  pthread_condattr_getclock(a, &back);
  printf("pthread_condattr_setclock %-24s -> %-6s getclock -> %s\n",
         cname(c), ename(r), cname(back));
}

static const char* pname(int p) {
  if (p == PTHREAD_PROCESS_PRIVATE) return "PTHREAD_PROCESS_PRIVATE";
  if (p == PTHREAD_PROCESS_SHARED) return "PTHREAD_PROCESS_SHARED";
  return "2 (invalid)";
}

static void setpshared_case(pthread_condattr_t* a, int p) {
  int r = pthread_condattr_setpshared(a, p);
  int back = -1;
  pthread_condattr_getpshared(a, &back);
  printf("pthread_condattr_setpshared %-23s -> %-6s getpshared -> %s\n",
         pname(p), ename(r), pname(back));
}

// pthread_cond_wait on a mutex the caller does not hold.
static void unowned_wait(const char* input, int type) {
  pthread_mutex_t m;
  init_mutex(&m, type);
  pthread_cond_t c = PTHREAD_COND_INITIALIZER;
  long long t0 = now_ns();
  int r = pthread_cond_wait(&c, &m);
  long long dt = now_ns() - t0;
  int relock = pthread_mutex_lock(&m);
  printf("%-22s %-36s -> %-9s %7.2f us, then lock -> %s (was not held)\n",
         "pthread_cond_wait", input, ename(r), dt / 1000.0, ename(relock));
  pthread_mutex_unlock(&m);
}

struct sig_arg {
  pthread_cond_t* c;
  pthread_mutex_t* m;
  int busy;
};

static void* late_signal(void* p) {
  sig_arg* a = static_cast<sig_arg*>(p);
  usleep(100000);
  pthread_cond_signal(a->c);
  usleep(100000);
  a->busy = pthread_mutex_trylock(a->m);
  return nullptr;
}

// Default mutex, not held, in a forked child. with_signal = a thread in
// the child signals after 100 ms. The parent kills the child after 1 s.
static void unowned_default(bool with_signal) {
  int fd[2];
  if (pipe(fd) != 0) return;
  long long t0 = now_ns();
  pid_t pid = fork();
  if (pid == 0) {
    close(fd[0]);
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    static pthread_cond_t c = PTHREAD_COND_INITIALIZER;
    sig_arg a{&c, &m, -1};
    pthread_t t;
    if (with_signal) pthread_create(&t, nullptr, late_signal, &a);
    long long w0 = now_ns();
    int r = pthread_cond_wait(&c, &m);
    int ms = (int)((now_ns() - w0) / 1000000);
    if (with_signal) pthread_join(t, nullptr);
    int msg[3] = {r, a.busy, ms};
    if (write(fd[1], msg, sizeof msg) < 0) _exit(1);
    _exit(0);
  }
  close(fd[1]);
  int st = 0;
  pid_t done = 0;
  while ((done = waitpid(pid, &st, WNOHANG)) == 0 &&
         now_ns() - t0 < 1000000000LL)
    usleep(1000);
  const char* input = with_signal ? "default, not held, signal at 100 ms"
                                  : "default, not held, no signaler";
  if (done == 0) {
    char path[64], wchan[64] = "?";
    snprintf(path, sizeof path, "/proc/%d/wchan", (int)pid);
    FILE* f = fopen(path, "r");
    if (f) {
      if (!fgets(wchan, sizeof wchan, f)) strcpy(wchan, "?");
      fclose(f);
    }
    double ms = (now_ns() - t0) / 1e6;
    kill(pid, SIGKILL);
    waitpid(pid, &st, 0);
    printf("%-22s %-36s -> blocked: alive after %.0f ms in %s, killed\n",
           "pthread_cond_wait", input, ms, wchan);
  } else if (WIFSIGNALED(st)) {
    printf("%-22s %-36s -> child died with signal %d\n", "pthread_cond_wait",
           input, WTERMSIG(st));
  } else {
    int msg[3] = {-1, -1, -1};
    if (read(fd[0], msg, sizeof msg) != sizeof msg) msg[0] = -1;
    printf("%-22s %-36s -> %-9s after %d ms, then trylock in the signaler"
           " -> %s\n",
           "pthread_cond_wait", input, ename(msg[0]), msg[2], ename(msg[1]));
  }
  close(fd[0]);
}

static void line(const char* call, const char* input, int r) {
  printf("%-22s %-36s -> %s\n", call, input, ename(r));
}

int main() {
  pin(2);
  printf("main on cpu%d (P-core), probe thread on cpu3 (P-core), %d reps per"
         " timed case, timer slack %d ns\n",
         sched_getcpu(), reps, prctl(PR_GET_TIMERSLACK));

  timed_case("pthread_cond_timedwait", "tv_nsec = 1000000000", 0, 0, [] {
    timespec t = after(CLOCK_REALTIME, 0);
    t.tv_nsec = 1000000000;
    return t;
  });
  timed_case("pthread_cond_timedwait", "tv_nsec = -1", 0, 0, [] {
    timespec t = after(CLOCK_REALTIME, 0);
    t.tv_nsec = -1;
    return t;
  });
  timed_case("pthread_cond_timedwait", "abstime = now - 1 s", 0, 0,
             [] { return after(CLOCK_REALTIME, -1000000000L); });
  timed_case("pthread_cond_timedwait", "abstime = {-1, 0}", 0, 0,
             [] { return timespec{-1, 0}; });
  const clockid_t clocks[] = {CLOCK_MONOTONIC, CLOCK_REALTIME,
                              CLOCK_PROCESS_CPUTIME_ID, CLOCK_BOOTTIME};
  for (clockid_t ck : clocks) {
    char in[64];
    snprintf(in, sizeof in, "%s, now + 2 ms", cname(ck));
    timed_case("pthread_cond_clockwait", in, 1, ck,
               [ck] { return after(ck, 2000000); });
  }

  pthread_condattr_t ca;
  pthread_condattr_init(&ca);
  setclock_case(&ca, CLOCK_REALTIME);
  setclock_case(&ca, CLOCK_MONOTONIC);
  setclock_case(&ca, CLOCK_PROCESS_CPUTIME_ID);
  setclock_case(&ca, CLOCK_BOOTTIME);
  pthread_condattr_destroy(&ca);

  pthread_condattr_init(&ca);
  setpshared_case(&ca, PTHREAD_PROCESS_PRIVATE);
  setpshared_case(&ca, PTHREAD_PROCESS_SHARED);
  setpshared_case(&ca, 2);
  pthread_condattr_destroy(&ca);

  unowned_wait("ERRORCHECK, not held", PTHREAD_MUTEX_ERRORCHECK);
  unowned_wait("RECURSIVE, not held", PTHREAD_MUTEX_RECURSIVE);
  fflush(stdout);
  unowned_default(false);
  unowned_default(true);

  pthread_cond_t c = PTHREAD_COND_INITIALIZER;
  const char* in = "initialized, no waiter";
  line("pthread_cond_signal", in, pthread_cond_signal(&c));
  line("pthread_cond_broadcast", in, pthread_cond_broadcast(&c));
  line("pthread_cond_destroy", in, pthread_cond_destroy(&c));
  pthread_cond_t z;
  memset(&z, 0, sizeof z);
  const pthread_cond_t init = PTHREAD_COND_INITIALIZER;
  printf("zero-filled pthread_cond_t == PTHREAD_COND_INITIALIZER bytes: %s\n",
         memcmp(&z, &init, sizeof z) == 0 ? "yes" : "no");
  in = "zero-filled, never init";
  line("pthread_cond_signal", in, pthread_cond_signal(&z));
  line("pthread_cond_broadcast", in, pthread_cond_broadcast(&z));
  line("pthread_cond_destroy", in, pthread_cond_destroy(&z));
  return 0;
}
```

</details>

<details>
<summary>Code (summary.py)</summary>

```python
# summary.py: summary of the timed cases of api_errors over several runs.
# For each case: the per-run medians, then the result, the median and the
# min-max of the per-run medians, the min-max of all calls (min of the
# per-run minima, max of the per-run maxima), and the slowest call with the
# run delay measured around it.
#   python3 summary.py run1.txt run2.txt ...
import re
import statistics
import sys

case_re = re.compile(r"^pthread_cond_(\w+) (.+?) +-> (\w+) +([\d.]+) us"
                     r" \[([\d.]+)-([\d.]+)\] sleeps")
slow_re = re.compile(r"^pthread_cond_(\w+) (.+?) +-> slowest ([\d.]+) us,"
                     r" run delay around it ([\d.]+) us")

cases = {}
for run, path in enumerate(sys.argv[1:], 1):
    for line in open(path):
        m = case_re.match(line)
        if m:
            key = m.group(1) + " " + m.group(2).replace(", now + 2 ms", "")
            c = cases.setdefault(key, {"res": set(), "med": [], "lo": [],
                                       "hi": [], "slow": []})
            c["res"].add(m.group(3))
            c["med"].append(float(m.group(4)))
            c["lo"].append(float(m.group(5)))
            c["hi"].append(float(m.group(6)))
        m = slow_re.match(line)
        if m:
            key = m.group(1) + " " + m.group(2).replace(", now + 2 ms", "")
            cases[key]["slow"].append((float(m.group(3)), run,
                                       float(m.group(4))))

runs = len(sys.argv) - 1
print("per-run medians (us), runs 1-%d" % runs)
for key, c in cases.items():
    print("%-36s %s" % (key, " ".join("%7.2f" % v for v in c["med"])))
print()
print("%-36s %-9s %8s %17s %17s  %s" % (
    "case", "result", "median", "medians min-max", "all calls min-max",
    "slowest call: us, run, run delay us"))
for key, c in cases.items():
    res = "/".join(sorted(c["res"]))
    t, run, rd = max(c["slow"])
    print("%-36s %-9s %8.2f %17s %17s  %.2f, run %d, %.2f" % (
        key, res, statistics.median(c["med"]),
        "%.2f-%.2f" % (min(c["med"]), max(c["med"])),
        "%.2f-%.2f" % (min(c["lo"]), max(c["hi"])), t, run, rd))
```

</details>

<details>
<summary>Output</summary>

```bash
grep . /sys/class/power_supply/AC/online /sys/devices/system/cpu/intel_pstate/no_turbo /sys/devices/system/cpu/cpu[23]/cpufreq/scaling_governor /sys/devices/system/cpu/cpu[23]/cpufreq/energy_performance_preference
# -> /sys/class/power_supply/AC/online:1
# -> /sys/devices/system/cpu/intel_pstate/no_turbo:0
# -> /sys/devices/system/cpu/cpu2/cpufreq/scaling_governor:powersave
# -> /sys/devices/system/cpu/cpu3/cpufreq/scaling_governor:powersave
# -> /sys/devices/system/cpu/cpu2/cpufreq/energy_performance_preference:balance_performance
# -> /sys/devices/system/cpu/cpu3/cpufreq/energy_performance_preference:balance_performance
cut -d' ' -f1-3 /proc/loadavg
# -> 2.51 2.64 2.54
g++ -std=c++17 -O2 -Wall -Wextra -pthread api_errors.cpp -o api_errors
./api_errors | tee run1.txt
# -> main on cpu2 (P-core), probe thread on cpu3 (P-core), 7 reps per timed case, timer slack 50000 ns
# -> pthread_cond_timedwait tv_nsec = 1000000000                 -> EINVAL       0.06 us [0.05-0.16] sleeps 0/7 cpu2, then relock EDEADLK 7/7, trylock on cpu3 EBUSY 7/7
# -> pthread_cond_timedwait tv_nsec = 1000000000                 -> slowest 0.16 us, run delay around it 0.00 us
# -> pthread_cond_timedwait tv_nsec = -1                         -> EINVAL       0.11 us [0.05-0.14] sleeps 0/7 cpu2, then relock EDEADLK 7/7, trylock on cpu3 EBUSY 7/7
# -> pthread_cond_timedwait tv_nsec = -1                         -> slowest 0.14 us, run delay around it 0.00 us
# -> pthread_cond_timedwait abstime = now - 1 s                  -> ETIMEDOUT    6.29 us [5.11-2929.74] sleeps 7/7 cpu2, then relock EDEADLK 7/7, trylock on cpu3 EBUSY 7/7
# -> pthread_cond_timedwait abstime = now - 1 s                  -> slowest 2929.74 us, run delay around it 2919.20 us
# -> pthread_cond_timedwait abstime = {-1, 0}                    -> ETIMEDOUT    0.22 us [0.14-0.39] sleeps 0/7 cpu2, then relock EDEADLK 7/7, trylock on cpu3 EBUSY 7/7
# -> pthread_cond_timedwait abstime = {-1, 0}                    -> slowest 0.39 us, run delay around it 0.00 us
# -> pthread_cond_clockwait CLOCK_MONOTONIC, now + 2 ms          -> ETIMEDOUT 2054.46 us [2053.61-2066.41] sleeps 7/7 cpu2, then relock EDEADLK 7/7, trylock on cpu3 EBUSY 7/7
# -> pthread_cond_clockwait CLOCK_MONOTONIC, now + 2 ms          -> slowest 2066.41 us, run delay around it 0.00 us
# -> pthread_cond_clockwait CLOCK_REALTIME, now + 2 ms           -> ETIMEDOUT 2054.74 us [2054.58-2059.68] sleeps 7/7 cpu2, then relock EDEADLK 7/7, trylock on cpu3 EBUSY 7/7
# -> pthread_cond_clockwait CLOCK_REALTIME, now + 2 ms           -> slowest 2059.68 us, run delay around it 0.00 us
# -> pthread_cond_clockwait CLOCK_PROCESS_CPUTIME_ID, now + 2 ms -> EINVAL       0.04 us [0.03-0.11] sleeps 0/7 cpu2, then relock EDEADLK 7/7, trylock on cpu3 EBUSY 7/7
# -> pthread_cond_clockwait CLOCK_PROCESS_CPUTIME_ID, now + 2 ms -> slowest 0.11 us, run delay around it 0.00 us
# -> pthread_cond_clockwait CLOCK_BOOTTIME, now + 2 ms           -> EINVAL       0.04 us [0.03-0.07] sleeps 0/7 cpu2, then relock EDEADLK 7/7, trylock on cpu3 EBUSY 7/7
# -> pthread_cond_clockwait CLOCK_BOOTTIME, now + 2 ms           -> slowest 0.07 us, run delay around it 0.00 us
# -> pthread_condattr_setclock CLOCK_REALTIME           -> 0      getclock -> CLOCK_REALTIME
# -> pthread_condattr_setclock CLOCK_MONOTONIC          -> 0      getclock -> CLOCK_MONOTONIC
# -> pthread_condattr_setclock CLOCK_PROCESS_CPUTIME_ID -> EINVAL getclock -> CLOCK_MONOTONIC
# -> pthread_condattr_setclock CLOCK_BOOTTIME           -> EINVAL getclock -> CLOCK_MONOTONIC
# -> pthread_condattr_setpshared PTHREAD_PROCESS_PRIVATE -> 0      getpshared -> PTHREAD_PROCESS_PRIVATE
# -> pthread_condattr_setpshared PTHREAD_PROCESS_SHARED  -> 0      getpshared -> PTHREAD_PROCESS_SHARED
# -> pthread_condattr_setpshared 2 (invalid)             -> EINVAL getpshared -> PTHREAD_PROCESS_SHARED
# -> pthread_cond_wait      ERRORCHECK, not held                 -> EPERM        0.24 us, then lock -> 0 (was not held)
# -> pthread_cond_wait      RECURSIVE, not held                  -> EPERM        0.09 us, then lock -> 0 (was not held)
# -> pthread_cond_wait      default, not held, no signaler       -> blocked: alive after 1001 ms in futex_wait_queue, killed
# -> pthread_cond_wait      default, not held, signal at 100 ms  -> 0         after 100 ms, then trylock in the signaler -> EBUSY
# -> pthread_cond_signal    initialized, no waiter               -> 0
# -> pthread_cond_broadcast initialized, no waiter               -> 0
# -> pthread_cond_destroy   initialized, no waiter               -> 0
# -> zero-filled pthread_cond_t == PTHREAD_COND_INITIALIZER bytes: yes
# -> pthread_cond_signal    zero-filled, never init              -> 0
# -> pthread_cond_broadcast zero-filled, never init              -> 0
# -> pthread_cond_destroy   zero-filled, never init              -> 0
for i in 2 3 4 5 6; do ./api_errors > run$i.txt; done
sed -E '/slowest/d; s/ +[0-9.]+ us( \[[0-9.-]+\])?//' run[1-6].txt | LC_ALL=C sort | uniq -c
# ->       6 main on cpu2 (P-core), probe thread on cpu3 (P-core), 7 reps per timed case, timer slack 50000 ns
# ->       6 pthread_cond_broadcast initialized, no waiter               -> 0
# ->       6 pthread_cond_broadcast zero-filled, never init              -> 0
# ->       6 pthread_cond_clockwait CLOCK_BOOTTIME, now + 2 ms           -> EINVAL sleeps 0/7 cpu2, then relock EDEADLK 7/7, trylock on cpu3 EBUSY 7/7
# ->       6 pthread_cond_clockwait CLOCK_MONOTONIC, now + 2 ms          -> ETIMEDOUT sleeps 7/7 cpu2, then relock EDEADLK 7/7, trylock on cpu3 EBUSY 7/7
# ->       6 pthread_cond_clockwait CLOCK_PROCESS_CPUTIME_ID, now + 2 ms -> EINVAL sleeps 0/7 cpu2, then relock EDEADLK 7/7, trylock on cpu3 EBUSY 7/7
# ->       6 pthread_cond_clockwait CLOCK_REALTIME, now + 2 ms           -> ETIMEDOUT sleeps 7/7 cpu2, then relock EDEADLK 7/7, trylock on cpu3 EBUSY 7/7
# ->       6 pthread_cond_destroy   initialized, no waiter               -> 0
# ->       6 pthread_cond_destroy   zero-filled, never init              -> 0
# ->       6 pthread_cond_signal    initialized, no waiter               -> 0
# ->       6 pthread_cond_signal    zero-filled, never init              -> 0
# ->       6 pthread_cond_timedwait abstime = now - 1 s                  -> ETIMEDOUT sleeps 7/7 cpu2, then relock EDEADLK 7/7, trylock on cpu3 EBUSY 7/7
# ->       6 pthread_cond_timedwait abstime = {-1, 0}                    -> ETIMEDOUT sleeps 0/7 cpu2, then relock EDEADLK 7/7, trylock on cpu3 EBUSY 7/7
# ->       6 pthread_cond_timedwait tv_nsec = -1                         -> EINVAL sleeps 0/7 cpu2, then relock EDEADLK 7/7, trylock on cpu3 EBUSY 7/7
# ->       6 pthread_cond_timedwait tv_nsec = 1000000000                 -> EINVAL sleeps 0/7 cpu2, then relock EDEADLK 7/7, trylock on cpu3 EBUSY 7/7
# ->       6 pthread_cond_wait      ERRORCHECK, not held                 -> EPERM, then lock -> 0 (was not held)
# ->       6 pthread_cond_wait      RECURSIVE, not held                  -> EPERM, then lock -> 0 (was not held)
# ->       3 pthread_cond_wait      default, not held, no signaler       -> blocked: alive after 1000 ms in futex_wait_queue, killed
# ->       3 pthread_cond_wait      default, not held, no signaler       -> blocked: alive after 1001 ms in futex_wait_queue, killed
# ->       6 pthread_cond_wait      default, not held, signal at 100 ms  -> 0         after 100 ms, then trylock in the signaler -> EBUSY
# ->       6 pthread_condattr_setclock CLOCK_BOOTTIME           -> EINVAL getclock -> CLOCK_MONOTONIC
# ->       6 pthread_condattr_setclock CLOCK_MONOTONIC          -> 0      getclock -> CLOCK_MONOTONIC
# ->       6 pthread_condattr_setclock CLOCK_PROCESS_CPUTIME_ID -> EINVAL getclock -> CLOCK_MONOTONIC
# ->       6 pthread_condattr_setclock CLOCK_REALTIME           -> 0      getclock -> CLOCK_REALTIME
# ->       6 pthread_condattr_setpshared 2 (invalid)             -> EINVAL getpshared -> PTHREAD_PROCESS_SHARED
# ->       6 pthread_condattr_setpshared PTHREAD_PROCESS_PRIVATE -> 0      getpshared -> PTHREAD_PROCESS_PRIVATE
# ->       6 pthread_condattr_setpshared PTHREAD_PROCESS_SHARED  -> 0      getpshared -> PTHREAD_PROCESS_SHARED
# ->       6 zero-filled pthread_cond_t == PTHREAD_COND_INITIALIZER bytes: yes
python3 summary.py run[1-6].txt
# -> per-run medians (us), runs 1-6
# -> timedwait tv_nsec = 1000000000          0.06    0.07    0.07    0.04    0.05    0.05
# -> timedwait tv_nsec = -1                  0.11    0.08    0.03    0.03    0.05    0.06
# -> timedwait abstime = now - 1 s           6.29    6.79    4.18    6.37    6.05    5.57
# -> timedwait abstime = {-1, 0}             0.22    0.18    0.06    0.22    0.23    0.16
# -> clockwait CLOCK_MONOTONIC            2054.46 2053.83 2054.30 2053.58 2059.98 2057.96
# -> clockwait CLOCK_REALTIME             2054.74 2054.17 2053.88 2054.61 2058.13 2054.55
# -> clockwait CLOCK_PROCESS_CPUTIME_ID      0.04    0.03    0.05    0.07    0.04    0.03
# -> clockwait CLOCK_BOOTTIME                0.04    0.04    0.05    0.09    0.04    0.04
# ->
# -> case                                 result      median   medians min-max all calls min-max  slowest call: us, run, run delay us
# -> timedwait tv_nsec = 1000000000       EINVAL        0.06         0.04-0.07         0.02-0.24  0.24, run 4, 0.00
# -> timedwait tv_nsec = -1               EINVAL        0.06         0.03-0.11         0.02-0.15  0.15, run 4, 0.00
# -> timedwait abstime = now - 1 s        ETIMEDOUT     6.17         4.18-6.79      3.28-2929.74  2929.74, run 1, 2919.20
# -> timedwait abstime = {-1, 0}          ETIMEDOUT     0.20         0.06-0.23         0.06-0.41  0.41, run 4, 0.00
# -> clockwait CLOCK_MONOTONIC            ETIMEDOUT  2054.38   2053.58-2059.98   2027.32-4667.08  4667.08, run 6, 2609.71
# -> clockwait CLOCK_REALTIME             ETIMEDOUT  2054.58   2053.88-2058.13   2037.54-4659.27  4659.27, run 5, 2601.61
# -> clockwait CLOCK_PROCESS_CPUTIME_ID   EINVAL        0.04         0.03-0.07         0.02-0.11  0.11, run 5, 0.00
# -> clockwait CLOCK_BOOTTIME             EINVAL        0.04         0.04-0.09         0.03-0.67  0.67, run 5, 0.00
cut -d' ' -f1-3 /proc/loadavg
# -> 2.43 2.62 2.54
```

</details>

Từng dòng của Output, kèm dòng code glibc giải thích nó. Cột lý do dùng cơ chế ở mục 6.2 (waiter đăng ký vào condvar) và mục 9.2 (timer slack):

<div align="center">

| Lời gọi | Kết quả | Mutex sau khi trả về | Lý do trong glibc 2.35 |
|:---|:---|:---|:---|
| `timedwait`, `tv_nsec` = 10⁹ hay -1 | `EINVAL`, không ngủ | Vẫn giữ | Kiểm `tv_nsec` ngay dòng đầu, trước khi đụng tới mutex ([`pthread_cond_wait.c`, dòng 635-636](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L635-L636)) |
| `timedwait`, hạn chót đã qua 1 s | `ETIMEDOUT`, thread vẫn ngủ một lần | Giữ (lock lại) | Không so hạn chót ở user space. Kernel đặt timer đã quá hạn rồi vẫn gọi `schedule()` |
| `timedwait`, hạn chót `{-1, 0}` | `ETIMEDOUT`, không ngủ | Giữ (lock lại) | `tv_sec` âm thì glibc trả `ETIMEDOUT` thay cho kernel, không gọi syscall ([`futex-internal.c`, dòng 75-78](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/futex-internal.c#L75-L78)) |
| `clockwait` với `CLOCK_MONOTONIC` hay `CLOCK_REALTIME`, hạn 2 ms | `ETIMEDOUT`, trung vị 2054 µs | Giữ (lock lại) | Hạn 2 ms cộng 50 µs timer slack và vài µs đánh thức (mục 9.2) |
| `clockwait` với `CLOCK_PROCESS_CPUTIME_ID` hay `CLOCK_BOOTTIME` | `EINVAL` | Vẫn giữ | Chỉ nhận hai clock mà futex hỗ trợ ([dòng 679-680](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L679-L680)) |
| `condattr_setclock` với hai clock trên | `EINVAL`, attr giữ nguyên | - | Chỉ nhận `CLOCK_MONOTONIC` và `CLOCK_REALTIME` ([`pthread_condattr_setclock.c`, dòng 29-33](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_condattr_setclock.c#L29-L33)) |
| `condattr_setpshared(2)` | `EINVAL`, attr giữ nguyên | - | Chỉ nhận `PRIVATE` và `SHARED` ([`pthread_condattr_setpshared.c`, dòng 26-28](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_condattr_setpshared.c#L26-L28), [`futex-internal.h`, dòng 102-110](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/futex-internal.h#L102-L110)) |
| `wait`, mutex ERRORCHECK hay RECURSIVE mà người gọi không giữ | `EPERM` | Không ai giữ | Unlock trả `EPERM`, condvar hủy phần đã đăng ký ([dòng 419-424](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L419-L424)) |
| `wait`, mutex mặc định mà người gọi không giữ | Không ai signal thì chặn mãi. Có signal thì trả 0 | Người gọi giữ mutex dù chưa từng lock | Unlock của mutex mặc định không kiểm chủ ([`pthread_mutex_unlock.c`, dòng 57-73](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c#L57-L73)) |
| `signal`, `broadcast`, `destroy` khi không ai chờ, kể cả condvar toàn byte 0 chưa từng `init` | 0 | - | Không có waiter thì trả về ngay (mục 6.3) |

</div>

Ba dòng cần nói thêm:

- **Hạn chót đã qua vẫn ngủ một lần.** glibc đưa hạn chót xuống kernel nguyên vẹn. Kernel xếp thread vào hàng chờ của futex, đặt hrtimer với thời điểm đã qua ([`waitwake.c`, dòng 356-357](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L356-L357)), rồi gọi `schedule()` vì timer chưa kịp chạy ([dòng 369-370](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L369-L370)). Ngắt timer chạy `hrtimer_wakeup` và đánh thức thread ([`hrtimer.c`, dòng 1941](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c#L1941)). Cột `sleeps 7/7` là bằng chứng: hạn chót đã qua tốn một syscall, một lần ngủ và một lần thức, trung vị từng lần chạy 4.18-6.79 µs, không trả về ngay.
- **Mutex mặc định không báo lỗi.** POSIX chỉ bắt trả `EPERM` với mutex ERRORCHECK và robust. Với loại khác, gọi `wait` khi không giữ mutex là undefined ([POSIX, ERRORS](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_wait.html#tag_17_422_05)). Trong glibc 2.35, unlock một mutex mặc định đang không bị giữ là thao tác rỗng trả 0. Vì vậy condvar ngủ như một waiter đúng luật. Khi có signal, `wait` lock lại mutex và trả 0, và người gọi giữ một mutex nó chưa từng lock. Ca `trylock ... EBUSY` ở cuối dòng đó cho thấy điều này. Mutex ERRORCHECK ([errorcheck_mutex.md](../mutex/types/errorcheck_mutex/errorcheck_mutex.md)) bắt được lỗi này.
- **Condvar toàn byte 0.** `PTHREAD_COND_INITIALIZER` toàn byte 0 ([`pthread_cond_wait.c`, dòng 318-319](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L318-L319)). Nên một condvar `static`, hay một vùng nhớ vừa được xóa về 0, dùng được ngay với attr mặc định. Đây là hành vi của glibc 2.35. POSIX chỉ hứa điều này cho `PTHREAD_COND_INITIALIZER`.

Lệnh `sed` trong Output bỏ các cột thời gian rồi đếm số lần mỗi dòng xuất hiện. Mã trả về, số lần ngủ và trạng thái mutex giống nhau ở cả 6 lần chạy. Chỉ dòng `alive after 1000 ms` hay `1001 ms` tách làm hai, và đó là thời gian process cha chờ trước khi kill, không phải kết quả. Script tổng hợp in thời gian của các ca có hạn chờ, mỗi lần chạy 7 lời gọi, tổng 42 lời gọi mỗi ca:

<div align="center">

| Ca | Kết quả | Trung vị của 6 trung vị (µs) | Khoảng trung vị từng lần (µs) | Min-max của 42 lời gọi (µs) | Run delay quanh lời gọi chậm nhất (µs) |
|:---|:---|---:|---:|---:|---:|
| `timedwait`, `tv_nsec` = 10⁹ | `EINVAL` | 0.06 | 0.04-0.07 | 0.02-0.24 | 0.00 |
| `timedwait`, `tv_nsec` = -1 | `EINVAL` | 0.06 | 0.03-0.11 | 0.02-0.15 | 0.00 |
| `timedwait`, hạn đã qua 1 s | `ETIMEDOUT` | 6.17 | 4.18-6.79 | 3.28-2929.74 | 2919.20 |
| `timedwait`, `{-1, 0}` | `ETIMEDOUT` | 0.20 | 0.06-0.23 | 0.06-0.41 | 0.00 |
| `clockwait` `MONOTONIC`, hạn 2 ms | `ETIMEDOUT` | 2054.38 | 2053.58-2059.98 | 2027.32-4667.08 | 2609.71 |
| `clockwait` `REALTIME`, hạn 2 ms | `ETIMEDOUT` | 2054.58 | 2053.88-2058.13 | 2037.54-4659.27 | 2601.61 |
| `clockwait` `PROCESS_CPUTIME_ID` | `EINVAL` | 0.04 | 0.03-0.07 | 0.02-0.11 | 0.00 |
| `clockwait` `BOOTTIME` | `EINVAL` | 0.04 | 0.04-0.09 | 0.03-0.67 | 0.00 |

</div>

Các ca `EINVAL` trả về ở lệnh kiểm đầu tiên, nên trung vị 0.03-0.11 µs chủ yếu là hai lần đọc clock quanh lời gọi. Ca `{-1, 0}` lâu hơn, 0.20 µs, vì condvar vẫn đăng ký waiter, unlock, hủy đăng ký và lock lại, chỉ không gọi syscall.

Ở ba ca có ngủ (`sleeps 7/7`), lời gọi chậm nhất có run delay gần bằng phần chậm thêm. Trong lúc gọi, thread đã sẵn sàng chạy nhưng phải đợi CPU 2.6-2.9 ms, vì nó bị ghim vào CPU 2 và CPU 2 đang chạy task khác. Trừ phần đợi đó, ba lời gọi còn 2929.74 - 2919.20 = 10.54 µs, 4667.08 - 2609.71 = 2057.37 µs và 4659.27 - 2601.61 = 2057.66 µs, như các lời gọi thường. Load average lúc đo là 2.43-2.64.

Hai điều Output chưa giải thích. Ba trung vị ở lần chạy 5 và 6 cao hơn vài µs (2057.96-2059.98 µs), và nguyên nhân không được đo. Vài lời gọi xong trước 2050 µs, như 2027.32 µs. Timer slack cho kernel chạy timer ở bất kỳ ngắt nào sau hạn chót mềm ([`hrtimer.c`, dòng 1750](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c#L1750)), nên có thể một ngắt khác trên CPU 2 đã tới trong khoảng 50 µs đó. Lab không trace điều này.

### 3.3. condition_variable_any và stop_token

`std::condition_variable_any` nhận mọi loại khóa có `lock()` và `unlock()` (BasicLockable): `std::shared_lock`, `std::unique_lock<std::recursive_mutex>` hay một kiểu khóa tự viết ([[thread.condition.condvarany] p1](https://timsong-cpp.github.io/cppwp/n4861/thread.condition#condvarany-1)). Mục 8.2 của [recursive_mutex.md](../mutex/types/recursive_mutex/recursive_mutex.md) dùng nó với mutex đệ quy.

Muốn nhận khóa bất kỳ thì `condition_variable_any` phải tự giữ một mutex riêng. Trong libstdc++ 11 nó gồm một `condition_variable` và một `shared_ptr<mutex>` trỏ tới mutex nội bộ cấp phát trên heap ([`condition_variable`, dòng 249-250 và 283](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L249-L250)). Vì vậy nó dài 64 byte, so với 48 byte của `condition_variable` (Output ở mục 6.1). Hai thao tác đều đi qua mutex nội bộ:

- `wait(lock)` lock mutex nội bộ, unlock khóa của người gọi, rồi chờ trên condvar bên trong với mutex nội bộ. Khi thức, nó lock lại khóa của người gọi ([dòng 253-280, 303-314](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L303-L314)).
- `notify_one()` và `notify_all()` lock mutex nội bộ quanh lời gọi `pthread_cond_signal` hay `broadcast` ([dòng 289-301](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L289-L301)).

Mutex nội bộ giữ cho `notify` không lọt vào giữa lúc waiter unlock khóa của người gọi và lúc waiter vào hàng chờ. Khoảng hở kiểu này là chủ đề của mục 4. Waiter unlock khóa của người gọi khi đã giữ mutex nội bộ, còn notifier phải lock mutex nội bộ trước khi signal. Giá của nó là mỗi lần `notify` đều lock và unlock một mutex, kể cả khi không ai chờ: 6.17-6.46 ns so với 1.45-1.51 ns của `std::condition_variable` (mục 10.1). Mục 4.1 của [priority.md](../mutex/types/priority/priority.md) bàn thêm về mutex nội bộ này.

C++20 thêm cho `condition_variable_any` các bản chờ nhận `std::stop_token`, chỉ ở dạng có vị từ. `wait(lock, stoken, pred)` trả về khi vị từ đúng hay khi có yêu cầu dừng. Theo chuẩn, thân hàm tương đương ([[thread.condvarany.intwait] p2](https://timsong-cpp.github.io/cppwp/n4861/thread.condition#thread.condvarany.intwait-2)):

```cpp
while (!stoken.stop_requested()) {
    if (pred())
        return true;
    wait(lock);
}
return pred();
```

libstdc++ 11 đăng ký một `std::stop_callback` gọi `notify_all()`, nên `request_stop()` từ thread khác đánh thức được waiter. Khác chuẩn ở chỗ: khi thấy yêu cầu dừng bên trong vòng lặp, GCC 11.4 trả `false` mà không gọi lại vị từ ([dòng 375-383](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L375-L383)). Chương trình dưới đây cho một waiter chờ với vị từ luôn sai. Sau 100 ms main gọi `request_stop()`. Waiter đếm số lần vị từ được gọi trước và sau khi dừng:

<details>
<summary>Code</summary>

```cpp
// Shows condition_variable_any::wait(lock, stop_token, pred) in GCC 11:
// request_stop() wakes the waiter through a stop_callback that calls
// notify_all, wait returns false, and the predicate calls are counted.
//   g++ -std=c++20 -O2 -Wall -Wextra -pthread stop_wait.cpp -o /tmp/stop_wait && /tmp/stop_wait
#include <pthread.h>
#include <sched.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <stop_token>
#include <thread>

using clk = std::chrono::steady_clock;

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

int main() {
    const int runs = 5;
    double late_us[runs];
    pin(2);
    for (int r = 0; r < runs; ++r) {
        std::mutex m;
        std::condition_variable_any cv_any;
        std::stop_source src;
        std::atomic<int> calls{0};
        std::atomic<bool> stopped{false};
        int calls_after_stop = 0;
        int waiter_cpu = -1;
        bool ret = true;
        clk::time_point t_ret;
        std::thread waiter([&] {
            pin(4);
            waiter_cpu = sched_getcpu();
            std::unique_lock<std::mutex> lock(m);
            ret = cv_any.wait(lock, src.get_token(), [&] {
                calls.fetch_add(1);
                if (stopped.load()) ++calls_after_stop;
                return false;
            });
            t_ret = clk::now();
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        int calls_before = calls.load();
        stopped.store(true);
        auto t_stop = clk::now();
        src.request_stop();
        waiter.join();
        late_us[r] = std::chrono::duration<double, std::micro>(t_ret - t_stop).count();
        std::printf("run %d: cpus %d,%d wait returned %s, pred calls before stop %d, after stop %d,"
                    " returned %.1f us after request_stop\n",
                    r + 1, sched_getcpu(), waiter_cpu, ret ? "true" : "false", calls_before,
                    calls_after_stop, late_us[r]);
    }
    std::sort(late_us, late_us + runs);
    std::printf("%d runs: return after request_stop median %.1f us (min %.1f, max %.1f)\n", runs,
                late_us[runs / 2], late_us[0], late_us[runs - 1]);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++20 -O2 -Wall -Wextra -pthread stop_wait.cpp -o /tmp/stop_wait
cat /sys/class/power_supply/AC/online /sys/devices/system/cpu/intel_pstate/no_turbo /proc/loadavg /sys/devices/system/cpu/cpu{2,4}/cpufreq/{scaling_governor,energy_performance_preference}; /tmp/stop_wait
# -> 1
# -> 0
# -> 3.03 3.38 3.33 4/2293 316899
# -> powersave
# -> balance_performance
# -> powersave
# -> balance_performance
# -> run 1: cpus 2,4 wait returned false, pred calls before stop 1, after stop 1, returned 24.2 us after request_stop
# -> run 2: cpus 2,4 wait returned false, pred calls before stop 1, after stop 1, returned 118.7 us after request_stop
# -> run 3: cpus 2,4 wait returned false, pred calls before stop 1, after stop 1, returned 20.7 us after request_stop
# -> run 4: cpus 2,4 wait returned false, pred calls before stop 1, after stop 1, returned 16.9 us after request_stop
# -> run 5: cpus 2,4 wait returned false, pred calls before stop 1, after stop 1, returned 83.5 us after request_stop
# -> 5 runs: return after request_stop median 24.2 us (min 16.9, max 118.7)
```

</details>

Cả 5 lần, `wait` trả `false`, và vị từ được gọi một lần lúc vào hàm, một lần sau khi thức. Lần gọi thứ hai đến từ vòng `while (!__p())` ở dòng 377, trước khi GCC kiểm yêu cầu dừng ở dòng 380. Chuẩn gọi vị từ sau khi kiểm yêu cầu dừng, trong `return pred();`. Với vị từ chỉ đọc dữ liệu do khóa bảo vệ, hai thứ tự cho cùng kết quả: cả hai bước chạy khi đang giữ khóa, nên vị từ không đổi giữa chúng. Kết quả chỉ khác khi vị từ đọc dữ liệu ngoài khóa và đổi từ sai sang đúng ngay sau lần GCC gọi nó. Khi đó chuẩn trả `true`, còn GCC 11.4 trả `false`. Ca đó không được chạy ở đây.

Thời gian từ `request_stop()` tới khi `wait` trả về chia thành hai cụm: 3 lần ở 16.9-24.2 µs và 2 lần ở 83.5-118.7 µs. Vì vậy trung vị 24.2 µs đổi theo số lần rơi vào mỗi cụm. Thời gian này gồm callback, `notify_all`, việc đánh thức waiter đã ngủ 100 ms trên CPU 4, và hai lần lock lại. Nguyên nhân của cụm chậm không được đo.

## 4. Mất tín hiệu đánh thức (lost wakeup)

Mất tín hiệu đánh thức (lost wakeup) là khi tín hiệu dành cho thread chờ được gửi đi trước lúc thread đó ngủ. Condvar không nhớ tín hiệu (mục 2.2). Vì vậy thread chờ ngủ mãi, dù điều kiện đã đúng.

### 4.1. Kiểm tra rồi ngủ

Mọi cách chờ đều có hai bước: kiểm điều kiện, rồi ngủ. Giữa hai bước có một khoảng hở. Giả sử thread khác đổi điều kiện và gửi tín hiệu đúng trong khoảng hở đó. Thread chờ đã kiểm xong và thấy điều kiện sai, nhưng chưa ngủ, nên tín hiệu không đánh thức ai. Sau đó nó ngủ, và không còn tín hiệu nào tới nữa. Kernel cũng gặp đúng bài toán này khi một task chờ sự kiện. Mục 6 của [seq_cst.md](../memory-order/types/seq_cst/seq_cst.md) cho thấy cách kernel khép khoảng hở bằng `set_current_state()`.

Condvar khép khoảng hở bằng mutex. Waiter giữ `m` từ lúc kiểm vị từ tới lúc đã vào hàng chờ của condvar. Notifier phải lock `m` để đổi dữ liệu. Vậy lần lock đó chỉ có thể rơi vào trước lúc kiểm, khi đó waiter thấy điều kiện đúng và không ngủ. Hoặc nó rơi vào sau lúc waiter đã vào hàng, khi đó tín hiệu tìm thấy waiter.

Trong glibc 2.35, `pthread_cond_wait` ghi thread chờ vào hai bộ đếm trước, rồi mới unlock mutex. Nó lấy một vị trí trong `__wseq` ([`pthread_cond_wait.c`, dòng 401](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L401)), tăng số waiter trong `__wrefs` ([dòng 409](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L409)), rồi mới unlock ([dòng 412-419](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L412-L419)). Comment ở đó nói thứ tự này là cố ý: "we release the mutex after registering as waiter".

Hình dưới đây đặt hai cách đổi cờ `ready` cạnh nhau, với cùng một waiter. Ở hình A, notifier không lock `m`, nên chạy song song với đoạn waiter giữ `m`, và `notify` rơi vào khoảng hở. Ở hình B, `lock(m)` của notifier bị chặn tới khi `wait` unlock `m`. Lúc đó waiter đã vào hàng:

<p align="center">
  <img src="images/lost_wakeup.svg" alt="Hai dòng thời gian: A, cờ đổi ngoài mutex, notify đến khi waiter chưa đăng ký nên waiter ngủ mãi; B, cờ đổi dưới mutex, notifier đợi wait unlock m rồi mới đổi cờ và notify, waiter được đánh thức">
</p>

### 4.2. Đổi điều kiện ngoài mutex

Lỗi hay gặp nhất là đổi biến điều kiện mà không lock mutex, thường vì biến đó là `std::atomic` nên tưởng không cần khóa. cppreference nói rõ: dù biến chung là atomic, vẫn phải sửa nó khi giữ mutex thì thread chờ mới thấy đúng ([`std::condition_variable`](https://en.cppreference.com/w/cpp/thread/condition_variable.html)).

Chương trình dưới đây chạy nhiều vòng. Mỗi vòng, waiter (CPU 2) gọi `cv.wait(lock, pred)` với vị từ đọc cờ `std::atomic<bool> flag`. Notifier (CPU 4) chạy một trong ba biến thể, chỉ khác ở chỗ đổi cờ:

<div align="center">

| Biến thể | Code của notifier |
|:---|:---|
| `outside` | `flag.store(true); cv.notify_one();` |
| `empty_lock` | `flag.store(true); { lock_guard g(m); } cv.notify_one();` |
| `inside` | `{ lock_guard g(m); flag.store(true); } cv.notify_one();` |

</div>

Hai thread xuất phát cùng lúc ở đầu mỗi vòng. Thread điều phối (CPU 6) coi vòng nào chưa xong sau 100 ms là `lost`. Khi đó nó đọc trạng thái bên trong condvar qua `native_handle()`, rồi đánh thức waiter để chạy tiếp. Cột `waited` đếm số vòng waiter thật sự gọi `pthread_cond_wait`, tức số vòng khoảng hở thật sự được thử. Cột `asleep_flag_true` đếm các vòng mất mà lúc 100 ms có đủ bốn điều: notifier đã xong, `flag` là `true`, condvar có đúng một waiter, và không có lần signal nào đang chờ waiter lấy (các trường của glibc ở mục 6.1):

<details>
<summary>Code (lost_wakeup.cpp)</summary>

```cpp
// Shows that a notifier which sets the predicate without the mutex can lose
// the wake-up of std::condition_variable (glibc 2.35) even with an atomic
// flag, and that an empty lock or a lock around the store loses nothing.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread lost_wakeup.cpp -o /tmp/lost_wakeup
//   /tmp/lost_wakeup <outside|empty_lock|inside> <rounds>
#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

using clk = std::chrono::steady_clock;

// Each shared object on its own cache line: the loss rate depends on layout.
alignas(64) static std::mutex m;
alignas(64) static std::condition_variable cv;
alignas(64) static std::atomic<bool> flag{false};
alignas(64) static std::atomic<long> go{0};
alignas(64) static std::atomic<long> w_done{0};
alignas(64) static std::atomic<long> n_done{0};
static int w_cpu = -1;
static int n_cpu = -1;
static long waited = 0;

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

static void waiter(long rounds) {
    pin(2);
    w_cpu = sched_getcpu();
    long n = 0;
    for (long r = 1; r <= rounds; ++r) {
        while (go.load() != r) __builtin_ia32_pause();
        std::unique_lock<std::mutex> lock(m);
        int checks = 0;
        cv.wait(lock, [&] { ++checks; return flag.load(); });
        lock.unlock();
        if (checks > 1) ++n;
        w_done.store(r);
    }
    waited = n;
}

static void notifier(long rounds, int variant) {
    pin(4);
    n_cpu = sched_getcpu();
    for (long r = 1; r <= rounds; ++r) {
        while (go.load() != r) __builtin_ia32_pause();
        if (variant == 0) {
            flag.store(true);
            cv.notify_one();
        } else if (variant == 1) {
            flag.store(true);
            { std::lock_guard<std::mutex> g(m); }
            cv.notify_one();
        } else {
            { std::lock_guard<std::mutex> g(m); flag.store(true); }
            cv.notify_one();
        }
        n_done.store(r);
    }
}

static bool round_done(long r, clk::time_point end) {
    while (w_done.load() != r || n_done.load() != r) {
        if (clk::now() > end) return false;
        std::this_thread::sleep_for(std::chrono::microseconds(20));
    }
    return true;
}

static unsigned peek(unsigned* p) { return __atomic_load_n(p, __ATOMIC_RELAXED); }

int main(int argc, char** argv) {
    if (argc != 3) return 2;
    int variant = 0;
    if (std::strcmp(argv[1], "empty_lock") == 0) variant = 1;
    if (std::strcmp(argv[1], "inside") == 0) variant = 2;
    long rounds = std::atol(argv[2]);
    pin(6);

    std::thread tw(waiter, rounds);
    std::thread tn(notifier, rounds, variant);
    auto* c = &cv.native_handle()->__data;
    long lost = 0;
    long asleep = 0;
    auto start = clk::now();
    for (long r = 1; r <= rounds; ++r) {
        flag.store(false);
        go.store(r);
        if (round_done(r, clk::now() + std::chrono::milliseconds(100))) continue;
        ++lost;
        unsigned waiters = peek(&c->__wrefs) >> 3;
        unsigned signals = (peek(&c->__g_signals[0]) >> 1) + (peek(&c->__g_signals[1]) >> 1);
        if (n_done.load() == r && flag.load() && waiters == 1 && signals == 0) ++asleep;
        { std::lock_guard<std::mutex> g(m); }
        cv.notify_one();
        while (w_done.load() != r) std::this_thread::sleep_for(std::chrono::microseconds(20));
    }
    double sec = std::chrono::duration<double>(clk::now() - start).count();
    tw.join();
    tn.join();
    std::printf("%-10s rounds=%ld waited=%ld lost=%ld asleep_flag_true=%ld cpu w=%d n=%d time=%.1fs\n",
                argv[1], rounds, waited, lost, asleep, w_cpu, n_cpu, sec);
    return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# Runs /tmp/lost_wakeup 5 times per variant with 2000 rounds, then 5 times
# with 200000 rounds for the two locked variants. Each run holds $LOCK.
lock=${LOCK:-/tmp/lab.lock}
echo "AC=$(cat /sys/class/power_supply/AC/online) no_turbo=$(cat /sys/devices/system/cpu/intel_pstate/no_turbo)"
for c in 2 4 6; do
  f=/sys/devices/system/cpu/cpu$c/cpufreq
  echo "cpu$c $(cat $f/scaling_governor) $(cat $f/energy_performance_preference)"
done
echo "loadavg $(cat /proc/loadavg)"
for v in outside empty_lock inside; do
  for i in 1 2 3 4 5; do flock "$lock" /tmp/lost_wakeup "$v" 2000; done
done
for v in empty_lock inside; do
  for i in 1 2 3 4 5; do flock "$lock" /tmp/lost_wakeup "$v" 200000; done
done
echo "loadavg $(cat /proc/loadavg)"
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread lost_wakeup.cpp -o /tmp/lost_wakeup
./run.sh
# -> AC=1 no_turbo=0
# -> cpu2 powersave balance_performance
# -> cpu4 powersave balance_performance
# -> cpu6 powersave balance_performance
# -> loadavg 2.99 3.38 3.42 5/2220 276408
# -> outside    rounds=2000 waited=1887 lost=309 asleep_flag_true=309 cpu w=2 n=4 time=31.1s
# -> outside    rounds=2000 waited=1894 lost=288 asleep_flag_true=288 cpu w=2 n=4 time=29.0s
# -> outside    rounds=2000 waited=1904 lost=224 asleep_flag_true=224 cpu w=2 n=4 time=22.6s
# -> outside    rounds=2000 waited=1906 lost=267 asleep_flag_true=267 cpu w=2 n=4 time=26.9s
# -> outside    rounds=2000 waited=1875 lost=343 asleep_flag_true=343 cpu w=2 n=4 time=34.5s
# -> empty_lock rounds=2000 waited=924 lost=0 asleep_flag_true=0 cpu w=2 n=4 time=0.1s
# -> empty_lock rounds=2000 waited=956 lost=0 asleep_flag_true=0 cpu w=2 n=4 time=0.1s
# -> empty_lock rounds=2000 waited=888 lost=0 asleep_flag_true=0 cpu w=2 n=4 time=0.1s
# -> empty_lock rounds=2000 waited=938 lost=0 asleep_flag_true=0 cpu w=2 n=4 time=0.1s
# -> empty_lock rounds=2000 waited=892 lost=0 asleep_flag_true=0 cpu w=2 n=4 time=0.1s
# -> inside     rounds=2000 waited=993 lost=0 asleep_flag_true=0 cpu w=2 n=4 time=0.1s
# -> inside     rounds=2000 waited=915 lost=0 asleep_flag_true=0 cpu w=2 n=4 time=0.1s
# -> inside     rounds=2000 waited=985 lost=0 asleep_flag_true=0 cpu w=2 n=4 time=0.1s
# -> inside     rounds=2000 waited=1055 lost=0 asleep_flag_true=0 cpu w=2 n=4 time=0.1s
# -> inside     rounds=2000 waited=976 lost=0 asleep_flag_true=0 cpu w=2 n=4 time=0.1s
# -> empty_lock rounds=200000 waited=92896 lost=0 asleep_flag_true=0 cpu w=2 n=4 time=14.4s
# -> empty_lock rounds=200000 waited=93248 lost=0 asleep_flag_true=0 cpu w=2 n=4 time=14.4s
# -> empty_lock rounds=200000 waited=93135 lost=0 asleep_flag_true=0 cpu w=2 n=4 time=14.4s
# -> empty_lock rounds=200000 waited=90834 lost=0 asleep_flag_true=0 cpu w=2 n=4 time=14.4s
# -> empty_lock rounds=200000 waited=94091 lost=0 asleep_flag_true=0 cpu w=2 n=4 time=14.4s
# -> inside     rounds=200000 waited=95849 lost=0 asleep_flag_true=0 cpu w=2 n=4 time=14.4s
# -> inside     rounds=200000 waited=96866 lost=0 asleep_flag_true=0 cpu w=2 n=4 time=14.4s
# -> inside     rounds=200000 waited=104573 lost=0 asleep_flag_true=0 cpu w=2 n=4 time=14.4s
# -> inside     rounds=200000 waited=105624 lost=0 asleep_flag_true=0 cpu w=2 n=4 time=14.4s
# -> inside     rounds=200000 waited=100364 lost=0 asleep_flag_true=0 cpu w=2 n=4 time=14.4s
# -> loadavg 4.05 3.64 3.50 4/2214 282077
```

</details>

Kết quả của 5 lần chạy mỗi biến thể:

<div align="center">

| Biến thể | Vòng mỗi lần chạy | `waited`, trung vị (min-max) | `lost`, trung vị (min-max) | `lost` / vòng |
|:---|---:|---:|---:|---:|
| `outside` | 2000 | 1894 (1875-1906) | 288 (224-343) | 14.4% (11.2-17.2%) |
| `empty_lock` | 2000 | 924 (888-956) | 0 | 0 |
| `inside` | 2000 | 985 (915-1055) | 0 | 0 |
| `empty_lock` | 200000 | 93135 (90834-94091) | 0 | 0 |
| `inside` | 200000 | 100364 (95849-105624) | 0 | 0 |

</div>

Mỗi lần chạy `outside` có 224-343 vòng bị mất trong 2000 vòng. Cột cuối của bảng chia cho số vòng, ví dụ 288 / 2000 = 14.4% ở lần chạy trung vị. Tính trên các vòng waiter thật sự ngủ, lần chạy đó mất 288 / 1894 = 15.2%. Ở mọi lần chạy, `asleep_flag_true` bằng `lost`: vòng nào bị mất cũng là một waiter đang ngủ trong khi cờ đã bật và không có signal nào gửi cho nó. `empty_lock` và `inside` chạy 1010000 vòng mỗi biến thể. Waiter thật sự ngủ ở 468802 và 508200 vòng trong số đó, và không vòng nào bị mất. Tỉ lệ 14.4% là của cách sắp đặt trong lab, với ba thread trên ba P-core và mỗi biến nằm trên một cache line riêng. Nó không phải một hằng số của glibc.

Thứ tự gây mất ở `outside` như sau. Waiter đọc `flag` = false khi giữ `m`. Trước khi nó tới dòng 409, notifier ghi `flag = true` rồi gọi `notify_one`. `pthread_cond_signal` đọc `__wrefs`, thấy không có waiter, và trả về ngay ([`pthread_cond_signal.c`, dòng 41-43](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L41-L43)). Sau đó waiter mới đăng ký, unlock `m` và ngủ trên futex. Không còn ai gửi signal cho nó.

`std::atomic` không giúp gì ở đây. Ở mức C, glibc tăng `__wseq` với acquire ([dòng 401](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L401)), tăng `__wrefs` với relaxed ([dòng 409](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L409)), và signal đọc `__wrefs` với relaxed ([`pthread_cond_signal.c`, dòng 41](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L41)). Nhưng thứ tự bộ nhớ yếu không phải nguyên nhân. Thứ tự gây mất gồm bốn bước: waiter đọc `flag` = false, notifier ghi `flag = true`, notifier đọc `__wrefs` = 0, rồi waiter tăng `__wrefs`. Bốn bước này là một thứ tự toàn phần giữ đúng thứ tự trong code của từng thread, nên chúng vẫn xảy ra được khi cả bốn truy cập đều seq_cst. Lỗi đến từ cách xen kẽ, không từ một giá trị cũ hay việc sắp lại thứ tự. Atomic chỉ bỏ được data race của một `bool` thường.

Một lần lock rỗng giữa lệnh ghi và `notify` là đủ (`empty_lock`). Waiter giữ `m` từ trước lúc kiểm tới dòng 419, và hai lần tăng bộ đếm nằm trước dòng 419. Notifier lock `m` sau lệnh ghi cờ. Các lần lock cùng một mutex có thứ tự toàn phần, nên đoạn lock rỗng chỉ rơi vào một trong hai chỗ:

1. Trước khi waiter lock `m`. Lệnh ghi cờ xảy ra trước lần unlock của notifier, nên waiter kiểm thấy `true` và không ngủ.
2. Sau khi waiter unlock `m` ở dòng 419. Hai lần tăng bộ đếm xảy ra trước lần unlock đó, nên `notify_one` thấy một waiter và gửi signal cho nó.

Comment của glibc nêu đúng luật này: signal chỉ chắc chắn thấy waiter khi đoạn giữ mutex của notifier xảy ra sau waiter ([`pthread_cond_signal.c`, dòng 48-56](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L48-L56)). Điều cần là notifier lock `m` sau khi đổi dữ liệu. Gọi `notify` trong hay sau đoạn giữ `m` đều được (mục 10.2). `inside` theo cùng lập luận, với lệnh ghi nằm trong đoạn giữ `m`. Khi đó `flag` có thể là `bool` thường.

Cột `time` cũng giải thích được. Ở lần chạy `outside` đầu tiên trong Output, 309 vòng bị mất, mỗi vòng tốn 100 ms chờ phát hiện, nên lần chạy kéo dài khoảng 31 s. Ở hai biến thể kia, 200000 vòng chạy hết 14.4 s, tức 72 µs mỗi vòng. Thread điều phối ngủ `sleep_for(20us)` giữa các lần kiểm. Nếu mỗi vòng có đúng một lần ngủ, 72 µs khớp với 20 µs cộng timer slack 50 µs (mục 9.2). Lab không đếm số lần ngủ, nên đây chỉ là ước lượng.

## 5. Tự dựng condition variable từ futex

Trước khi đọc glibc, dựng thử một condvar đơn giản nhất từ futex. Futex wait đọc một word 32 bit, so với giá trị mong đợi, và chỉ ngủ khi hai giá trị bằng nhau. Việc đọc, so và ngủ là nguyên tử với mọi thao tác futex khác trên cùng word ([`waitwake.c`, dòng 598-614](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L598-L614)). Nhờ vậy, một bộ đếm tăng mỗi lần notify là đủ làm condvar:

```cpp
struct own_cv {
    std::atomic<uint32_t> seq{0};

    void wait(std::mutex& m) {
        uint32_t v = seq.load();               // read while m is held
        m.unlock();
        futex(&seq, FUTEX_WAIT_PRIVATE, v);    // sleeps only if seq == v
        m.lock();
    }
    void notify_one() { seq.fetch_add(1); futex(&seq, FUTEX_WAKE_PRIVATE, 1); }
    void notify_all() { seq.fetch_add(1); futex(&seq, FUTEX_WAKE_PRIVATE, INT_MAX); }
};
```

Điểm mấu chốt là `seq` được đọc khi còn giữ `m`. Mọi `notify` có thể làm lần chờ này thành thừa đều do thread khác gọi sau khi đổi dữ liệu dưới `m`. Thread đó phải lock được `m`, tức là sau lần unlock ở đây, nên `v` cũ hơn mọi `notify` như vậy. Nếu `notify` tăng `seq` trước khi kernel so, futex wait trả `EAGAIN` ngay ([`waitwake.c`, dòng 639-642](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L639-L642)). Nếu sau, kernel đã xếp thread vào hàng chờ, và futex wake tìm thấy nó. Không có trường hợp thứ ba.

Đổi thứ tự hai dòng đầu của `wait`, unlock rồi mới đọc `seq`, là mở lại khoảng hở của mục 4.1. Chương trình dưới đây so hai biến thể: `good` đọc rồi unlock, `late_read` unlock rồi đọc. Hai thread trên CPU 2 và CPU 4 chuyền lượt cho nhau, mỗi thread 1000000 lượt, qua một `std::mutex`, một biến `turn` và một `own_cv`. Watchdog thấy lượt không đổi trong 200 ms thì đếm một `stall`. Nó ghi lại thread giữ lượt có đang ngủ với giá trị mong đợi bằng `seq` hiện tại không (`lost`), rồi đánh thức tất cả để chạy tiếp. Biến thể `idle` đo giá của một lần `notify_one` khi không ai chờ, so với `std::condition_variable`:

<details>
<summary>Code (own_cv.cpp)</summary>

```cpp
// own_cv: a condition variable built from one 32-bit futex word used as a
// sequence counter, and what happens when wait() reads the counter after
// unlocking the mutex (late_read) instead of before (good).
// Ping-pong: two threads pinned to two CPUs pass a turn through one
// std::mutex, one int and one own_cv. A watchdog counts a stall when no turn
// passes for 200 ms, then rescues the run with FUTEX_WAKE(INT_MAX) so it
// goes on. Idle: cost of notify_one with nobody waiting, own_cv vs
// std::condition_variable.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread own_cv.cpp -o /tmp/own_cv
//   /tmp/own_cv good 1000000 2 4
//   /tmp/own_cv late_read 1000000 2 4
//   /tmp/own_cv idle 1000000 2 4
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <linux/futex.h>
#include <mutex>
#include <pthread.h>
#include <sched.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>

using clk = std::chrono::steady_clock;

static bool g_late;

struct counts {
    uint64_t no_wait = 0;
    uint64_t wait_calls = 0;
    uint64_t wait_ok = 0;
    uint64_t wait_eagain = 0;
    uint64_t wake_calls = 0;
    uint64_t wake_none = 0;
    uint64_t woken = 0;
};

static thread_local counts* t_cnt;
static thread_local std::atomic<uint32_t>* t_expect;

static long futex(std::atomic<uint32_t>* w, int op, uint32_t val)
{
    return syscall(SYS_futex, reinterpret_cast<uint32_t*>(w), op, val,
                   nullptr, nullptr, 0);
}

struct own_cv {
    std::atomic<uint32_t> seq{0};

    void wait(std::mutex& m)
    {
        uint32_t v;
        if (!g_late) {
            v = seq.load(std::memory_order_relaxed);
            m.unlock();
        } else {
            m.unlock();
            v = seq.load(std::memory_order_relaxed);
        }
        t_expect->store(v, std::memory_order_relaxed);
        t_cnt->wait_calls++;
        if (futex(&seq, FUTEX_WAIT_PRIVATE, v) == 0)
            t_cnt->wait_ok++;
        else if (errno == EAGAIN)
            t_cnt->wait_eagain++;
        m.lock();
    }

    void wake(int n)
    {
        seq.fetch_add(1, std::memory_order_relaxed);
        t_cnt->wake_calls++;
        long r = futex(&seq, FUTEX_WAKE_PRIVATE, n);
        t_cnt->woken += r;
        if (r == 0)
            t_cnt->wake_none++;
    }

    void notify_one() { wake(1); }
    void notify_all() { wake(INT_MAX); }
};

static std::mutex g_m;
static own_cv g_cv;
static int g_turn = 0;
static std::atomic<uint64_t> g_turns{0};
static std::atomic<bool> g_done{false};
static counts g_cnt[2];
static std::atomic<uint32_t> g_expect[2];
static int g_cpu[2];
static int g_ran_on[2];

static void pin(int cpu)
{
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

static void player(int me, uint64_t turns)
{
    t_cnt = &g_cnt[me];
    t_expect = &g_expect[me];
    pin(g_cpu[me]);
    g_ran_on[me] = sched_getcpu();
    for (uint64_t i = 0; i < turns; i++) {
        g_m.lock();
        if (g_turn == me)
            t_cnt->no_wait++;
        while (g_turn != me)
            g_cv.wait(g_m);
        g_turn = 1 - me;
        g_turns.fetch_add(1, std::memory_order_relaxed);
        g_m.unlock();
        g_cv.notify_one();
    }
}

static void idle(uint64_t n, int cpu)
{
    counts c;
    t_cnt = &c;
    pin(cpu);
    own_cv own;
    std::condition_variable std_cv;
    auto t0 = clk::now();
    for (uint64_t i = 0; i < n; i++)
        own.notify_one();
    auto t1 = clk::now();
    for (uint64_t i = 0; i < n; i++)
        std_cv.notify_one();
    auto t2 = clk::now();
    double own_ns = std::chrono::duration<double, std::nano>(t1 - t0).count() / n;
    double std_ns = std::chrono::duration<double, std::nano>(t2 - t1).count() / n;
    std::printf("idle on_cpu=%d n=%llu own_wake=%llu own_wake_none=%llu "
                "own_ns=%.1f std_ns=%.1f 2^32_own_notifies_s=%.0f\n",
                sched_getcpu(), (unsigned long long)n,
                (unsigned long long)c.wake_calls,
                (unsigned long long)c.wake_none, own_ns, std_ns,
                4294967296.0 * own_ns / 1e9);
}

int main(int argc, char** argv)
{
    if (argc != 5) {
        std::fprintf(stderr, "usage: %s good|late_read|idle n cpu0 cpu1\n", argv[0]);
        return 2;
    }
    uint64_t n = std::strtoull(argv[2], nullptr, 10);
    g_cpu[0] = std::atoi(argv[3]);
    g_cpu[1] = std::atoi(argv[4]);
    if (!std::strcmp(argv[1], "idle")) {
        idle(n, g_cpu[0]);
        return 0;
    }
    g_late = !std::strcmp(argv[1], "late_read");

    counts rescue;
    uint64_t stalls = 0, lost = 0;
    auto t0 = clk::now();
    std::thread a(player, 0, n);
    std::thread b(player, 1, n);
    std::thread dog([&] {
        t_cnt = &rescue;
        uint64_t last = 0;
        auto since = clk::now();
        while (!g_done.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            uint64_t now_t = g_turns.load();
            auto now = clk::now();
            if (now_t != last) {
                last = now_t;
                since = now;
            } else if (now - since >= std::chrono::milliseconds(200)) {
                stalls++;
                g_m.lock();
                if (g_expect[g_turn].load() == g_cv.seq.load())
                    lost++;
                g_m.unlock();
                g_cv.notify_all();
                since = now;
            }
        }
    });
    a.join();
    b.join();
    auto t1 = clk::now();
    g_done = true;
    dog.join();

    counts s;
    for (auto& c : g_cnt) {
        s.no_wait += c.no_wait;
        s.wait_calls += c.wait_calls;
        s.wait_ok += c.wait_ok;
        s.wait_eagain += c.wait_eagain;
        s.wake_calls += c.wake_calls;
        s.wake_none += c.wake_none;
    }
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    std::printf("%-9s on_cpu=%d,%d turns=%llu ms=%.0f stalls=%llu lost=%llu "
                "no_wait=%llu wait=%llu ok=%llu eagain=%llu wake=%llu "
                "wake_none=%llu rescue_woken=%llu\n",
                argv[1], g_ran_on[0], g_ran_on[1],
                (unsigned long long)g_turns.load(), ms,
                (unsigned long long)stalls, (unsigned long long)lost,
                (unsigned long long)s.no_wait,
                (unsigned long long)s.wait_calls,
                (unsigned long long)s.wait_ok,
                (unsigned long long)s.wait_eagain,
                (unsigned long long)s.wake_calls,
                (unsigned long long)s.wake_none,
                (unsigned long long)rescue.woken);
    return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# Prints the conditions, then 5 runs of each ping-pong variant (interleaved)
# and 5 idle-notify runs. Each run takes the shared lab lock.
lock=${LOCK:-/tmp/lab.lock}
echo "ac_online=$(cat /sys/class/power_supply/AC/online)" \
     "no_turbo=$(cat /sys/devices/system/cpu/intel_pstate/no_turbo)"
for c in 2 4; do
  d=/sys/devices/system/cpu/cpu$c
  echo "cpu$c core=$(cat $d/topology/thread_siblings_list)" \
       "gov=$(cat $d/cpufreq/scaling_governor)" \
       "epp=$(cat $d/cpufreq/energy_performance_preference)" \
       "p_cores=$(cat /sys/devices/cpu_core/cpus)"
done
echo "loadavg=$(cat /proc/loadavg)"
for i in 1 2 3 4 5; do
  for v in good late_read; do
    flock "$lock" /tmp/own_cv "$v" 1000000 2 4
  done
done
for i in 1 2 3 4 5; do
  flock "$lock" /tmp/own_cv idle 1000000 2 4
done
echo "loadavg=$(cat /proc/loadavg)"
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread own_cv.cpp -o /tmp/own_cv
bash run.sh
# -> ac_online=1 no_turbo=0
# -> cpu2 core=1-2 gov=powersave epp=balance_performance p_cores=0-11
# -> cpu4 core=3-4 gov=powersave epp=balance_performance p_cores=0-11
# -> loadavg=3.89 3.36 2.85 5/2312 161267
# -> good      on_cpu=2,4 turns=2000000 ms=3689 stalls=0 lost=0 no_wait=136486 wait=1863517 ok=1863178 eagain=339 wake=2000000 wake_none=136822 rescue_woken=0
# -> late_read on_cpu=2,4 turns=2000000 ms=4795 stalls=5 lost=5 no_wait=93323 wait=1906682 ok=1906378 eagain=304 wake=2000000 wake_none=93632 rescue_woken=10
# -> good      on_cpu=2,4 turns=2000000 ms=3760 stalls=0 lost=0 no_wait=60839 wait=1939163 ok=1938866 eagain=297 wake=2000000 wake_none=61134 rescue_woken=0
# -> late_read on_cpu=2,4 turns=2000000 ms=4269 stalls=3 lost=3 no_wait=115121 wait=1884881 ok=1884457 eagain=424 wake=2000000 wake_none=115549 rescue_woken=6
# -> good      on_cpu=2,4 turns=2000000 ms=3702 stalls=0 lost=0 no_wait=45818 wait=1954183 ok=1953588 eagain=595 wake=2000000 wake_none=46412 rescue_woken=0
# -> late_read on_cpu=2,4 turns=2000000 ms=5458 stalls=8 lost=8 no_wait=54467 wait=1945540 ok=1944968 eagain=572 wake=2000000 wake_none=55048 rescue_woken=16
# -> good      on_cpu=2,4 turns=2000000 ms=3563 stalls=0 lost=0 no_wait=148572 wait=1851430 ok=1851116 eagain=314 wake=2000000 wake_none=148884 rescue_woken=0
# -> late_read on_cpu=2,4 turns=2000000 ms=4872 stalls=5 lost=5 no_wait=121816 wait=1878188 ok=1877967 eagain=221 wake=2000000 wake_none=122043 rescue_woken=10
# -> good      on_cpu=2,4 turns=2000000 ms=3793 stalls=0 lost=0 no_wait=66728 wait=1933291 ok=1932552 eagain=739 wake=2000000 wake_none=67448 rescue_woken=0
# -> late_read on_cpu=2,4 turns=2000000 ms=4289 stalls=3 lost=3 no_wait=141980 wait=1858023 ok=1857522 eagain=501 wake=2000000 wake_none=142484 rescue_woken=6
# -> idle on_cpu=2 n=1000000 own_wake=1000000 own_wake_none=1000000 own_ns=96.5 std_ns=1.7 2^32_own_notifies_s=415
# -> idle on_cpu=2 n=1000000 own_wake=1000000 own_wake_none=1000000 own_ns=96.7 std_ns=1.6 2^32_own_notifies_s=415
# -> idle on_cpu=2 n=1000000 own_wake=1000000 own_wake_none=1000000 own_ns=97.4 std_ns=1.6 2^32_own_notifies_s=418
# -> idle on_cpu=2 n=1000000 own_wake=1000000 own_wake_none=1000000 own_ns=106.0 std_ns=1.6 2^32_own_notifies_s=455
# -> idle on_cpu=2 n=1000000 own_wake=1000000 own_wake_none=1000000 own_ns=95.1 std_ns=1.6 2^32_own_notifies_s=408
# -> loadavg=3.82 3.75 3.25 6/2254 256206
```

</details>

Các cột của Output:

<div align="center">

| Cột | Ý nghĩa |
|:---|:---|
| `no_wait` | Lượt mà thread thấy tới lượt mình ngay lần kiểm đầu, không gọi `wait` |
| `wait`, `ok`, `eagain` | Số lần futex wait, số lần trả 0 vì được wake, số lần trả `EAGAIN` |
| `wake`, `wake_none` | Số lần futex wake, số lần không đánh thức ai |
| `stalls`, `lost` | Số lần kẹt, số lần kẹt mà thread giữ lượt đang ngủ với `v` bằng `seq` |
| `rescue_woken` | Số thread mà watchdog đánh thức khi gỡ kẹt |

</div>

Kết quả của 5 lần chạy mỗi biến thể:

- **`good` không kẹt lần nào** trong 10 triệu lượt. `eagain` là 297-739 mỗi lần chạy. Đó là các lần `notify` của thread kia rơi vào giữa lúc đọc `seq` và lúc kernel so. Thread nhận `EAGAIN`, lock lại `m`, và thấy đã tới lượt mình.
- **`late_read` kẹt 5, 3, 8, 5, 3 lần**, tổng 24 lần trong 10 triệu lượt. Ở mọi lần chạy, `lost` bằng `stalls`, và `rescue_woken` gấp đôi `stalls`: cả hai thread đều đang ngủ. Thread X unlock `m`. Thread Y lock `m`, chuyển lượt cho X, unlock, tăng `seq`, và gọi futex wake khi X chưa vào hàng chờ. Lời gọi đó trả 0 ở nhánh "không có waiter" ([`waitwake.c`, dòng 176-177](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L176-L177)). X đọc `seq` đã tăng, kernel so thấy bằng, và X ngủ dù đang giữ lượt. Y quay lại chờ lượt của mình và cũng ngủ.
- **Các bộ đếm khớp nhau ở cả 10 lần chạy**: `ok = wake - wake_none + rescue_woken` và `wait = ok + eagain`. Ví dụ lần chạy `good` đầu tiên: 2000000 - 136822 + 0 = 1863178 = `ok`, và 1863178 + 339 = 1863517 = `wait`. Đẳng thức đầu nói mỗi futex wait trả 0 đều do đúng một futex wake. Đẳng thức sau nói không có lỗi nào khác ngoài `EAGAIN`.
- **Vài lượt phải chờ hai lần.** `wait - (2000000 - no_wait)` là số lần chờ thêm cho cùng một lượt: 3, 2, 1, 2, 19 ở `good`. Thread bị đánh thức, hay nhận `EAGAIN`, vì `notify` của lượt trước đến muộn. Nó kiểm lại `turn`, thấy chưa tới lượt, và chờ tiếp. Đây là lần thức khi vị từ còn sai, và vòng `while` xử lý đúng ca này.
- **Thời gian.** `good` mất 3563-3793 ms cho 2000000 lượt, khoảng 1.8-1.9 µs mỗi lượt. Tổng thời gian của 5 lần `late_read` dài hơn của 5 lần `good` là 23683 - 18507 = 5176 ms, tức 5176 / 24 = 216 ms mỗi lần kẹt. Watchdog kiểm mỗi 10 ms và báo kẹt khi lượt đứng yên ít nhất 200 ms, nên mỗi lần kẹt tốn 200 ms cộng phần lẻ của một bước kiểm.

Condvar tự dựng này đúng, nhưng bỏ qua ba thứ mà glibc phải lo:

- **Mỗi lần notify là một syscall, kể cả khi không ai chờ.** Ở `idle`, `own_cv::notify_one` tốn 96.7 ns (95.1-106.0), còn `std::condition_variable::notify_one` tốn 1.6 ns (1.6-1.7). glibc giữ số waiter ở user space, trong `__wrefs`, và trả về ngay khi số đó bằng 0 ([`pthread_cond_signal.c`, dòng 41-43](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L41-L43)).
- **Không biết ai được quyền nhận tín hiệu.** Futex wake đánh thức theo thứ tự của hàng chờ trong kernel: thread realtime trước, các thread thường theo thứ tự vào hàng ([`core.c`, dòng 556-573](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/core.c#L556-L573)). `own_cv` không phân biệt thread vào hàng trước hay sau lần tăng `seq`. Một `notify_one` có thể đánh thức thread đến sau, trong khi thread đến trước nhận `EAGAIN` và cũng chạy tiếp. Lab này mỗi lúc chỉ có một waiter nên không đo thứ tự. glibc giải bài toán này bằng vị trí trong `__wseq` và hai nhóm waiter (mục 6).
- **Bộ đếm 32 bit có thể quay vòng (ABA).** Futex chỉ so 32 bit. Nếu đúng `2^32` lần notify xảy ra giữa lúc đọc `seq` và lúc kernel so, kernel thấy lại giá trị cũ và cho thread ngủ: tín hiệu bị mất. Với 96.7 ns mỗi lần notify, `2^32` lần mất khoảng 415 s (cột `2^32_own_notifies_s`), nên thread phải bị dừng giữa hai bước đó cỡ vài phút. Lab không tái hiện ca này. glibc dùng bộ đếm 64 bit và đếm số thread đang dùng futex của mỗi nhóm để tránh ABA ([`pthread_cond_wait.c`, dòng 210-243](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L210-L243)).

## 6. Cài đặt trong glibc 2.35

Condvar của glibc 2.35 là thuật toán của Torvald Riegel, có từ glibc 2.25 ([commit `ed19993b5b`](https://github.com/bminor/glibc/commit/ed19993b5b0d05d62cc883571519a67dae481a14), [NEWS 2.25](https://github.com/bminor/glibc/blob/glibc-2.25/NEWS#L192-L194)). Bản cũ để một waiter bắt đầu chờ sau một signal vẫn lấy được signal đó (BZ 13165, [NEWS 2.25](https://github.com/bminor/glibc/blob/glibc-2.25/NEWS#L220-L221)). Bản mới đặt mọi lần signal, broadcast và ba phần của mỗi lần wait (unlock mutex và chặn, thôi chặn, lock lại mutex) vào một thứ tự toàn phần khớp với quan hệ happens-before của chương trình ([`pthread_cond_wait.c`, dòng 192-198](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L192-L198)). Cụ thể, signal chỉ được đánh thức waiter đã vào hàng trước nó.

### 6.1. Trạng thái trong pthread_cond_t

Để biết waiter nào vào hàng trước signal nào, mỗi waiter lấy một vị trí trong một bộ đếm 64 bit là `__wseq`. Signal đọc `__wseq`, và chỉ waiter có vị trí nhỏ hơn giá trị đọc được mới được lấy signal đó ([dòng 200-208](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L200-L208)). Nếu waiter chỉ spin thì thế là đủ. Nhưng waiter phải ngủ trên futex, và futex có hai giới hạn ([dòng 210-221](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L210-L221)):

- Hợp đồng của futex không hứa thứ tự FIFO. Kernel 6.8 có đánh thức các thread cùng mức ưu tiên theo thứ tự vào hàng (mục 5, mục 8), nhưng glibc không được dựa vào điều đó. Thứ tự vào hàng futex cũng không trùng với thứ tự vào `wait`. Vì vậy một futex word duy nhất không chọn được đúng các waiter có quyền nhận signal.
- Futex word chỉ có 32 bit, trong khi thứ tự cần nhiều hơn `2^32` trạng thái. ABA trên 32 bit hiếm, nhưng glibc không bỏ qua nó.

Lời giải là hai nhóm waiter, mỗi nhóm một futex word riêng ([dòng 223-243](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L223-L243)). Waiter mới luôn vào G2. Nhóm G1 gồm các waiter có quyền nhận signal, và signal luôn vào G1 cho tới khi mọi waiter của G1 đã được signal. Khi G1 không còn waiter chưa nhận signal mà có signal mới, notifier đóng G1 cũ: waiter nào của nhóm đó còn chưa ra thì được coi như đã nhận signal. Rồi G2 trở thành G1 mới, và một G2 rỗng mở ra. Không cấp phát được bộ nhớ, vì condvar có thể nằm trong bộ nhớ chia sẻ giữa các process, nên chỉ có hai slot, 0 và 1, đổi vai cho nhau.

Chương trình dưới đây in kích thước và offset từng trường của `pthread_cond_t`, rồi giá trị `__wrefs` ngay sau `pthread_cond_init` với bốn tổ hợp attr:

<details>
<summary>Code</summary>

```cpp
// cv_layout.cpp: size and alignment of the condvar types on glibc 2.35 /
// libstdc++ 11, and the offset and size of every field of
// struct __pthread_cond_s (the __data member of pthread_cond_t). Last, the
// value pthread_cond_init writes into __wrefs for each condattr setting.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread cv_layout.cpp -o /tmp/cv_layout
//   /tmp/cv_layout
#include <condition_variable>
#include <cstddef>
#include <cstdio>
#include <memory>
#include <mutex>
#include <pthread.h>

#define TYPE(t) \
  printf("%-32s sizeof %3zu alignof %2zu\n", #t, sizeof(t), alignof(t))
#define FIELD(f)                                                        \
  printf("%-16s offset %2zu size %2zu\n", #f,                           \
         offsetof(struct __pthread_cond_s, f),                          \
         sizeof(((struct __pthread_cond_s*)nullptr)->f))

static void wrefs_of(clockid_t clk, int pshared, const char* what) {
  pthread_condattr_t a;
  pthread_condattr_init(&a);
  pthread_condattr_setclock(&a, clk);
  pthread_condattr_setpshared(&a, pshared);
  pthread_cond_t c;
  pthread_cond_init(&c, &a);
  printf("init with %-28s __wrefs = %u\n", what, c.__data.__wrefs);
  pthread_cond_destroy(&c);
  pthread_condattr_destroy(&a);
}

int main() {
  TYPE(pthread_cond_t);
  TYPE(struct __pthread_cond_s);
  TYPE(pthread_condattr_t);
  TYPE(pthread_mutex_t);
  TYPE(std::condition_variable);
  TYPE(std::condition_variable_any);
  TYPE(std::shared_ptr<std::mutex>);
  FIELD(__wseq);
  FIELD(__g1_start);
  FIELD(__g_refs);
  FIELD(__g_size);
  FIELD(__g1_orig_size);
  FIELD(__wrefs);
  FIELD(__g_signals);
  pthread_cond_t c = PTHREAD_COND_INITIALIZER;
  printf("offsetof(pthread_cond_t, __data) %zu\n",
         offsetof(pthread_cond_t, __data));
  printf("__g_signals ends at %zu of %zu\n",
         offsetof(struct __pthread_cond_s, __g_signals) +
             sizeof c.__data.__g_signals,
         sizeof c);
  wrefs_of(CLOCK_REALTIME, PTHREAD_PROCESS_PRIVATE, "REALTIME, PRIVATE");
  wrefs_of(CLOCK_REALTIME, PTHREAD_PROCESS_SHARED, "REALTIME, SHARED");
  wrefs_of(CLOCK_MONOTONIC, PTHREAD_PROCESS_PRIVATE, "MONOTONIC, PRIVATE");
  wrefs_of(CLOCK_MONOTONIC, PTHREAD_PROCESS_SHARED, "MONOTONIC, SHARED");
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread cv_layout.cpp -o /tmp/cv_layout
/tmp/cv_layout
# -> pthread_cond_t                   sizeof  48 alignof  8
# -> struct __pthread_cond_s          sizeof  48 alignof  8
# -> pthread_condattr_t               sizeof   4 alignof  4
# -> pthread_mutex_t                  sizeof  40 alignof  8
# -> std::condition_variable          sizeof  48 alignof  8
# -> std::condition_variable_any      sizeof  64 alignof  8
# -> std::shared_ptr<std::mutex>      sizeof  16 alignof  8
# -> __wseq           offset  0 size  8
# -> __g1_start       offset  8 size  8
# -> __g_refs         offset 16 size  8
# -> __g_size         offset 24 size  8
# -> __g1_orig_size   offset 32 size  4
# -> __wrefs          offset 36 size  4
# -> __g_signals      offset 40 size  8
# -> offsetof(pthread_cond_t, __data) 0
# -> __g_signals ends at 48 of 48
# -> init with REALTIME, PRIVATE            __wrefs = 0
# -> init with REALTIME, SHARED             __wrefs = 1
# -> init with MONOTONIC, PRIVATE           __wrefs = 2
# -> init with MONOTONIC, SHARED            __wrefs = 3
```

</details>

`pthread_cond_t` dài 48 byte, và `struct __pthread_cond_s` lấp kín 48 byte đó. Khai báo nằm ở [`thread-shared-types.h`, dòng 94-103](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/bits/thread-shared-types.h#L94-L103), ý nghĩa từng trường ở comment [`pthread_cond_wait.c`, dòng 273-316](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L273-L316):

<div align="center">

| Trường | Offset | Byte | Ý nghĩa |
|:---|---:|---:|:---|
| `__wseq` | 0 | 8 | Bộ đếm vị trí. Mỗi waiter cộng 2: các bit từ 1 trở lên là vị trí của waiter, bit 0 là slot đang làm G2 |
| `__g1_start` | 8 | 8 | Vị trí đầu tiên của G1. Bit 0 cũng là slot đang làm G2 |
| `__g_refs[2]` | 16 | 2 × 4 | Mỗi slot: số waiter đang hay sắp ngủ trên futex của slot (mỗi waiter cộng 2). Bit 0: nhờ waiter cuối đánh thức notifier đang đợi |
| `__g_size[2]` | 24 | 2 × 4 | Mỗi slot: số waiter chưa nhận signal. Của G2 là 0, hay âm khi waiter của G2 hủy chờ (mục 6.2). Kích thước nhóm được cộng vào khi G2 thành G1 |
| `__g1_orig_size` | 32 | 4 | Kích thước của G1 lúc mới lập, ở các bit từ 2 trở lên. Hai bit thấp là khóa nội bộ của condvar |
| `__wrefs` | 36 | 4 | Các bit từ 3 trở lên: số waiter chưa xác nhận đã thức (mỗi waiter cộng 8). Bit 2: `destroy` đang đợi. Bit 1: clock. Bit 0: dùng giữa các process |
| `__g_signals[2]` | 40 | 2 × 4 | Mỗi slot: số signal còn chờ được lấy, nhân 2. Bit 0: nhóm đã đóng. Đây là futex word mà waiter ngủ trên đó |

</div>

Vài điểm từ Output:

- **Cờ được cài sẵn vào bit thấp.** Các bộ đếm có cờ ở bit thấp luôn đổi theo bội của độ rộng phần cờ: `__wseq` và `__g_refs` cộng 2, `__wrefs` cộng 8, `__g_signals` cộng 2 cho mỗi signal. Vì vậy giá trị thô trong lab ở mục 6.4 là 2, 4, 6, 16, 24, còn giá trị đã tách là 1, 2, 3.
- **Bốn dòng `__wrefs` cuối Output** là bit 0 và bit 1 do `pthread_cond_init` ghi. Hàm này xóa cả object về 0 ([`pthread_cond_init.c`, dòng 32](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_init.c#L32)), bật bit 0 nếu attr là `SHARED` và bit 1 nếu clock là `MONOTONIC` ([dòng 38-45](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_init.c#L38-L45)). `pthread_cond_timedwait` đọc bit 1 để chọn clock ([`pthread_cond_wait.c`, dòng 640-642](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L640-L642)).
- **Khóa nội bộ nằm trong `__g1_orig_size`.** Signal và broadcast lock condvar bằng một khóa ba trạng thái (0 rảnh, 1 bị giữ, 2 bị giữ và có người chờ) ở hai bit thấp của trường này ([`pthread_cond_common.c`, dòng 108-145](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_common.c#L108-L145)). Comment ở đầu file đó còn ghi khóa nằm trong `__g1_start` ([dòng 24-28](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_common.c#L24-L28)), nhưng code dùng `__g1_orig_size`.
- **`std::condition_variable` dài đúng 48 byte**, vì nó chỉ chứa một `pthread_cond_t`. `std::condition_variable_any` dài 64 byte, gồm 48 byte đó cộng 16 byte của `shared_ptr<mutex>` (mục 3.3). `pthread_condattr_t` chỉ có 4 byte.

Hình dưới đây vẽ trạng thái ở bước [6] của lab ở mục 6.4. Bốn thread A, B, C, D lần lượt vào `wait`. A đã nhận signal và trả về. B và C đang ngủ trong G1 là slot 0. D đến sau lần signal đầu nên nằm trong G2 là slot 1:

<p align="center">
  <img src="images/groups.svg" alt="Vị trí 0 đến 4 trong __wseq: A đã trả về, B và C ngủ trong G1 là slot 0 gồm vị trí 0 đến 2, D ngủ trong G2 là slot 1 từ vị trí 3; bên dưới là giá trị __g_signals, __g_refs và __g_size của từng slot">
</p>

### 6.2. Đường đi của wait

`pthread_cond_wait` và hai bản có hạn đều đi qua `__pthread_cond_wait_common`. Các bước theo thứ tự, mỗi bước link tới dòng code của nó:

1. **Lấy vị trí.** Cộng 2 vào `__wseq`. Giá trị cũ cho slot `g = wseq & 1`, tức slot đang làm G2, và vị trí `seq = wseq >> 1` ([dòng 401-405](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L401-L405)). Waiter luôn vào G2.
2. **Đếm mình là waiter.** Cộng 8 vào `__wrefs` ([dòng 409](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L409)). Từ đây signal và broadcast thấy có waiter.
3. **Unlock mutex** ([dòng 419](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L419)). Unlock lỗi thì hủy hai bước trên rồi trả lỗi ([dòng 420-424](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L420-L424)).
4. **Đọc `__g_signals[g]`** ([dòng 432](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L432)). Vòng spin có sẵn nhưng `maxspin = 0` nên không chạy ([dòng 382](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L382)). Bit 0 bật nghĩa là nhóm đã đóng, và waiter coi như đã được signal, đi thẳng tới bước 9. Có signal thì đi lấy ở bước 7 ([dòng 465-470](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L465-L470)).
5. **Báo mình sắp dùng futex của slot.** Cộng 2 vào `__g_refs[g]`, rồi kiểm lại: nhóm đã đóng, hay `seq` nhỏ hơn `__g1_start >> 1`, tức vị trí của waiter nằm trước G1 hiện tại và nhóm của nó đã được signal hết, thì trả phần tham chiếu và đi tới bước 9 ([dòng 484-492](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L484-L492)).
6. **Ngủ** bằng futex wait trên `__g_signals[g]` với giá trị mong đợi 0 ([dòng 503-504](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L503-L504)). Khi thức, nếu kết quả là `ETIMEDOUT` hay `EOVERFLOW` thì trả tham chiếu, hủy chờ (xem dưới danh sách), và đi tới bước 9 với kết quả đó ([dòng 508-519](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L508-L519)). Mọi kết quả khác, kể cả `EINTR` và `EAGAIN`, chỉ trả tham chiếu, đọc lại `__g_signals[g]` và quay lại bước 4 ([dòng 520-524](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L520-L524)).
7. **Lấy một signal** bằng CAS trừ 2 khỏi `__g_signals[g]` ([dòng 532-533](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L532-L533)).
8. **Kiểm xem có lấy nhầm của nhóm mới hơn không** ([dòng 539-595](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L539-L595)), xem mục 6.5.
9. **Xác nhận đã thức.** Trừ 8 khỏi `__wrefs`, và đánh thức `pthread_cond_destroy` nếu nó đang đợi waiter cuối ([dòng 45-55](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L45-L55), gọi ở [dòng 603](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L603)). Bước này nằm trước khi lock lại mutex, để chương trình được hủy condvar trong khi giữ mutex ([dòng 600-602](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L600-L602)).
10. **Lock lại mutex** bằng `__pthread_mutex_cond_lock` ([dòng 607](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L607)). Hàm này luôn ghi giá trị 2 ("bị giữ, có thể có người chờ") vào futex word của mutex ([`lowlevellock.h`, dòng 114-124](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock.h#L114-L124)). Vì vậy lần unlock ngay sau một `wait` luôn gọi futex wake, dù không ai chờ mutex (mục 10.2).

Bước 2 và 3 là chỗ glibc thực hiện luật "nguyên tử" của mục 2.2: waiter đã được đếm trước khi mutex được unlock. Bước 5 tồn tại vì một slot sẽ được dùng lại cho nhóm khác. Trước khi đổi vai một slot, notifier phải chờ mọi waiter rời futex của slot đó, để tránh ABA trên futex word.

Waiter hết hạn ở bước 6 gỡ mình khỏi nhóm bằng `__condvar_cancel_waiting`, khi giữ khóa nội bộ ([dòng 78-143](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L78-L143)). Hàm có ba nhánh:

- **Waiter còn ở G2.** Chưa signal nào dành cho nó, nên hàm chỉ trừ 1 khỏi `__g_size` của G2. Nếu phép trừ vượt giới hạn kích thước nhóm, hàm broadcast cho mọi waiter để đưa condvar về trạng thái sạch.
- **Waiter ở G1 và `__g_size` của G1 còn lớn hơn 0.** Hàm trừ 1, như thể waiter nhận một signal dành riêng cho nó rồi lấy ngay. Không signal nào của notifier bị lấy.
- **Nhóm của waiter đã đóng, hay waiter ở G1 mà `__g_size` đã về 0.** Đã có một signal được gửi cho nhóm mà chỉ còn waiter này lấy được. Waiter coi như đã lấy signal đó, nên sau khi unlock khóa nội bộ nó gọi `__pthread_cond_signal` để gửi một signal thay thế.

Vì vậy khi `notify_one` tới đúng lúc waiter duy nhất của G1 hết hạn, signal không mất. Nếu waiter trừ `__g_size` trước, signal thấy G1 đã hết người và đổi nhóm sang waiter của G2. Nếu signal tới trước, waiter gửi signal thay thế. Waiter hết hạn vẫn trả `ETIMEDOUT`, và `wait_until` của C++ đọc lại clock nên trả `timeout` (mục 3.1). Thread bị cancel đi cùng hàm này qua cleanup handler, gọi thêm một futex wake trên `__g_signals[g]` cho chắc, rồi lock lại mutex ([dòng 163-186](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L163-L186)). Không lab nào trong note chạy vào nhánh signal thay thế: signal phải tới sau lúc timer của waiter hết hạn và trước lúc waiter lấy được khóa nội bộ.

`pthread_cond_wait` truyền clock 0, tức `CLOCK_REALTIME`, xuống hàm chung ([dòng 618](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L618)). Vì thế strace luôn in `FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME` cho lần chờ không hạn, dù không có timeout nào ([`futex-internal.c`, dòng 83-84](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/futex-internal.c#L83-L84)).

### 6.3. Signal và broadcast

`pthread_cond_signal` làm như sau ([`pthread_cond_signal.c`, dòng 41-93](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L41-L93)):

1. Đọc `__wrefs`. Không có waiter thì trả 0 ngay: không khóa, không syscall ([dòng 41-43](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L41-L43)). Đây là lý do `notify` khi không ai chờ chỉ tốn khoảng 1.5 ns (mục 10.1).
2. Lock khóa nội bộ ([dòng 46](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L46)). Khóa đang bị một notifier khác, hay một waiter đang hủy chờ, giữ thì signal futex wait trên `__g1_orig_size` ([`pthread_cond_common.c`, dòng 108-145](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_common.c#L108-L145)).
3. Đọc `__wseq` để biết slot nào là G1: `g1 = (wseq & 1) ^ 1` ([dòng 66-68](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L66-L68)).
4. Nếu G1 còn waiter chưa nhận signal (`__g_size[g1] != 0`), hoặc đổi nhóm thành công, thì cộng 2 vào `__g_signals[g1]`, trừ 1 khỏi `__g_size[g1]`, và ghi nhớ sẽ gọi futex wake ([dòng 76-88](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L76-L88)). Comment "TODO Only set it if there are indeed futex waiters" nói rõ là futex wake được gọi cả khi waiter chưa kịp ngủ.
5. Unlock khóa nội bộ, rồi futex wake một thread trên `__g_signals[g1]` ([dòng 90-93](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L90-L93)).

Đổi nhóm là việc của `__condvar_quiesce_and_switch_g1` ([`pthread_cond_common.c`, dòng 192-329](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_common.c#L192-L329)):

1. G2 không có waiter thì không đổi, vì đổi sẽ tạo ra một G1 rỗng ([dòng 197-216](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_common.c#L197-L216)).
2. Đóng G1 cũ bằng cách bật bit 0 của `__g_signals[g1]` ([dòng 241](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_common.c#L241)). Waiter của nhóm đã đóng coi như đã nhận signal.
3. Chờ `__g_refs[g1]` về 0, tức mọi waiter cũ đã rời futex của slot. Nếu còn, bật cờ nhờ đánh thức rồi futex wait trên chính `__g_refs[g1]` ([dòng 256-281](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_common.c#L256-L281)). Waiter cuối rời đi sẽ đánh thức notifier ([`pthread_cond_wait.c`, dòng 152-159](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L152-L159)). Signal chỉ có thể ngủ ở hai chỗ: ở đây, và lúc lock khóa nội bộ đang bị giữ (bước 2 của signal).
4. Dời `__g1_start` qua hết G1 cũ, mở lại slot cũ thành G2 mới, và đảo bit 0 của `__wseq` để waiter mới vào slot kia ([dòng 294-312](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_common.c#L294-L312)).
5. Kích thước G1 mới là số vị trí từ cuối G1 cũ tới `__wseq` hiện tại. Nó được ghi vào `__g1_orig_size` và cộng vào `__g_size` của slot mới ([dòng 316-320](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_common.c#L316-L320)).

`pthread_cond_broadcast` làm ba bước của signal trong cùng một lần giữ khóa nội bộ ([`pthread_cond_broadcast.c`, dòng 32-36](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_broadcast.c#L32-L36)). Bước 1 cộng đủ signal cho mọi waiter còn lại của G1 và futex wake tất cả, ngay trong lúc giữ khóa. Bước 2 đổi nhóm. Bước 3 cộng đủ signal cho G1 mới, unlock, rồi futex wake tất cả ([dòng 55-85](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_broadcast.c#L55-L85)). Broadcast không chuyển waiter sang hàng chờ của mutex: mọi waiter cùng thức rồi tự tranh mutex (mục 10.3).

### 6.4. Lab trạng thái

Chương trình dưới đây đọc mọi trường của một `pthread_cond_t` qua `native_handle()` sau từng bước. A, B, C lần lượt chờ. Main signal hai lần, trong lúc giữ mutex, rồi broadcast. D đến chờ giữa hai lần signal. Trước mỗi lần in, main đợi tới khi mỗi waiter đang ở đúng chỗ. Nó đọc `/proc/self/task/<tid>/syscall` của waiter: syscall 202 là futex, và tham số đầu là địa chỉ futex word. So địa chỉ đó với `__g_signals[0]`, `__g_signals[1]` và futex word của mutex, chương trình in `cv0`, `cv1` hay `mx`. Waiter đã trả về thì in `ret`. Mỗi trường in dạng `x(a|b)`: giá trị thô, rồi hai phần đã tách theo dòng đầu của Output:

<details>
<summary>Code</summary>

```cpp
// cv_state.cpp: dumps every field of a glibc 2.35 pthread_cond_t after each
// step of wait / signal / broadcast, so the waiter sequence and the two
// groups G1 and G2 can be followed. Before each dump every waiter that
// should sleep is checked in /proc: state S and the futex word it sleeps on.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread cv_state.cpp -o /tmp/cv_state && /tmp/cv_state
#include <pthread.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

static pthread_mutex_t m;
static pthread_cond_t cv;

struct waiter {
  char name;
  std::atomic<int> tid{0};
  std::atomic<bool> ret{false};  // written under m
  pthread_t th;
};
static waiter ws[4];
static char order[5];  // guarded by m
static int n_ret = 0;  // guarded by m

// A single wait without a predicate loop on purpose: an unexpected
// (spurious) return would make a later check fail.
static void* run(void* p) {
  waiter* w = static_cast<waiter*>(p);
  w->tid.store(gettid());
  pthread_mutex_lock(&m);
  pthread_cond_wait(&cv, &m);
  order[n_ret++] = w->name;
  w->ret.store(true);
  pthread_mutex_unlock(&m);
  return nullptr;
}

template <class T> static T ld(const T& x) { return __atomic_load_n(&x, __ATOMIC_RELAXED); }

static bool read_file(const char* path, char* buf, size_t n) {
  FILE* f = fopen(path, "r");
  if (!f) return false;
  size_t k = fread(buf, 1, n - 1, f);
  fclose(f);
  buf[k] = 0;
  return true;
}

struct probe_t {
  char st = '?';
  long nr = -2;
  unsigned long a[3] = {0, 0, 0};
};

static probe_t probe(int tid) {
  probe_t r;
  char path[64], buf[512];
  snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
  if (read_file(path, buf, sizeof buf)) {
    const char* q = strrchr(buf, ')');
    if (q && q[1] && q[2]) r.st = q[2];
  }
  snprintf(path, sizeof path, "/proc/self/task/%d/syscall", tid);
  if (read_file(path, buf, sizeof buf))
    sscanf(buf, "%ld %lx %lx %lx", &r.nr, &r.a[0], &r.a[1], &r.a[2]);
  return r;
}

static unsigned long addr(const void* p) { return reinterpret_cast<unsigned long>(p); }

// "-" not started, "ret" returned, "cv0"/"cv1" asleep on __g_signals[0/1],
// "mx" asleep on the mutex futex word, "?" anything else (running, ...).
static const char* where(int i) {
  waiter& w = ws[i];
  int tid = w.tid.load();
  if (tid == 0) return "-";
  if (w.ret.load()) return "ret";
  probe_t s = probe(tid);
  if (s.st != 'S' || s.nr != SYS_futex) return "?";
  if (s.a[0] == addr(&cv.__data.__g_signals[0])) return "cv0";
  if (s.a[0] == addr(&cv.__data.__g_signals[1])) return "cv1";
  if (s.a[0] == addr(&m.__data.__lock)) return "mx";
  return "?";
}

static void pause_1ms() {
  timespec t{0, 1000000};
  nanosleep(&t, nullptr);
}

// Poll until the states of all waiters equal want[]; give up after 5 s.
static void wait_states(const char* const* want) {
  for (int k = 0; k < 5000; k++) {
    bool ok = true;
    for (int i = 0; i < 4; i++)
      if (strcmp(where(i), want[i]) != 0) ok = false;
    if (ok) return;
    pause_1ms();
  }
  printf("TIMEOUT: want");
  for (int i = 0; i < 4; i++) printf(" %c=%s", ws[i].name, want[i]);
  printf(", got");
  for (int i = 0; i < 4; i++) printf(" %c=%s", ws[i].name, where(i));
  printf("\n");
  exit(1);
}

// Poll until exactly one of the waiters in [lo, hi] sleeps on the mutex.
static int wait_one_on_mutex(int lo, int hi) {
  for (int k = 0; k < 5000; k++) {
    int n = 0, who = -1;
    for (int i = lo; i <= hi; i++)
      if (strcmp(where(i), "mx") == 0) n++, who = i;
    if (n == 1) return who;
    pause_1ms();
  }
  printf("TIMEOUT: no single waiter on the mutex\n");
  exit(1);
}

static void wait_returned(int i) {
  for (int k = 0; k < 5000 && !ws[i].ret.load(); k++) pause_1ms();
  if (!ws[i].ret.load()) {
    printf("TIMEOUT: %c did not return\n", ws[i].name);
    exit(1);
  }
}

static void show_sleep(int i) {
  char path[64], wchan[64] = "";
  snprintf(path, sizeof path, "/proc/self/task/%d/wchan", ws[i].tid.load());
  read_file(path, wchan, sizeof wchan);
  probe_t s = probe(ws[i].tid.load());
  const char* word = "?";
  if (s.a[0] == addr(&cv.__data.__g_signals[0])) word = "&cv.__g_signals[0]";
  if (s.a[0] == addr(&cv.__data.__g_signals[1])) word = "&cv.__g_signals[1]";
  if (s.a[0] == addr(&m.__data.__lock)) word = "&m.__lock";
  printf("     %c: state %c, wchan %s, syscall %ld = futex(%s, 0x%lx, %lu)\n",
         ws[i].name, s.st, wchan, s.nr, word, s.a[1], s.a[2]);
}

static void dump(const char* step) {
  const __pthread_cond_s& d = cv.__data;
  unsigned long long wseq = ld(d.__wseq.__value64);
  unsigned long long g1s = ld(d.__g1_start.__value64);
  unsigned r0 = ld(d.__g_refs[0]), r1 = ld(d.__g_refs[1]);
  unsigned s0 = ld(d.__g_signals[0]), s1 = ld(d.__g_signals[1]);
  unsigned orig = ld(d.__g1_orig_size), wrefs = ld(d.__wrefs);
  printf("%s\n", step);
  printf("     wseq=%llu(%llu|%llu) g1s=%llu(%llu|%llu) ref=%u(%u|%u),%u(%u|%u)"
         " size=%u,%u orig=%u(%u|%u) wrefs=%u(%u|%u) sig=%u(%u|%u),%u(%u|%u) m=%d\n",
         wseq, wseq >> 1, wseq & 1, g1s, g1s >> 1, g1s & 1,
         r0, r0 >> 1, r0 & 1, r1, r1 >> 1, r1 & 1,
         ld(d.__g_size[0]), ld(d.__g_size[1]),
         orig, orig >> 2, orig & 3, wrefs, wrefs >> 3, wrefs & 7,
         s0, s0 >> 1, s0 & 1, s1, s1 >> 1, s1 & 1, ld(m.__data.__lock));
  printf("     A=%s B=%s C=%s D=%s\n", where(0), where(1), where(2), where(3));
}

static void start(int i) {
  pthread_create(&ws[i].th, nullptr, run, &ws[i]);
}

static long nvcsw() {
  rusage u;
  getrusage(RUSAGE_THREAD, &u);
  return u.ru_nvcsw;
}

int main() {
  for (int i = 0; i < 4; i++) ws[i].name = static_cast<char>('A' + i);
  pthread_mutex_init(&m, nullptr);
  pthread_cond_init(&cv, nullptr);
  printf("x(a|b): wseq,g1s,ref,sig a=x>>1 b=x&1; orig a=x>>2 b=x&3; wrefs a=x>>3 b=x&7\n");
  dump("[0] pthread_cond_init");

  const char* const s1[4] = {"cv0", "-", "-", "-"};
  start(0);
  wait_states(s1);
  dump("[1] A waits");
  show_sleep(0);

  const char* const s2[4] = {"cv0", "cv0", "-", "-"};
  start(1);
  wait_states(s2);
  dump("[2] B waits");

  const char* const s3[4] = {"cv0", "cv0", "cv0", "-"};
  start(2);
  wait_states(s3);
  dump("[3] C waits");

  pthread_mutex_lock(&m);
  long c = nvcsw();
  pthread_cond_signal(&cv);
  c = nvcsw() - c;
  int w1 = wait_one_on_mutex(0, 2);
  char buf[96];
  snprintf(buf, sizeof buf, "[4] signal, main holds m (main nvcsw +%ld); woken: %c", c, ws[w1].name);
  dump(buf);
  show_sleep(w1);

  pthread_mutex_unlock(&m);
  wait_returned(w1);
  dump("[5] main unlocks m");

  const char* s6[4] = {"cv0", "cv0", "cv0", "cv1"};
  s6[w1] = "ret";
  start(3);
  wait_states(s6);
  dump("[6] D waits");

  pthread_mutex_lock(&m);
  c = nvcsw();
  pthread_cond_signal(&cv);
  c = nvcsw() - c;
  int w2 = wait_one_on_mutex(1, 2);
  snprintf(buf, sizeof buf, "[7] signal, main holds m (main nvcsw +%ld); woken: %c", c, ws[w2].name);
  dump(buf);

  pthread_mutex_unlock(&m);
  wait_returned(w2);
  dump("[8] main unlocks m");

  pthread_mutex_lock(&m);
  c = nvcsw();
  pthread_cond_broadcast(&cv);
  c = nvcsw() - c;
  const char* s9[4] = {"mx", "mx", "mx", "mx"};
  s9[w1] = "ret";
  s9[w2] = "ret";
  wait_states(s9);
  snprintf(buf, sizeof buf, "[9] broadcast, main holds m (main nvcsw +%ld)", c);
  dump(buf);

  pthread_mutex_unlock(&m);
  for (int i = 0; i < 4; i++) wait_returned(i);
  dump("[10] main unlocks m");

  for (int i = 0; i < 4; i++) pthread_join(ws[i].th, nullptr);
  order[n_ret] = 0;
  printf("return order: %s\n", order);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
uname -r
# -> 6.8.0-40-generic
ldd --version | head -1
# -> ldd (Ubuntu GLIBC 2.35-0ubuntu3.19) 2.35
cut -d' ' -f1-3 /proc/loadavg
# -> 2.36 2.38 2.36
g++ -std=c++17 -O2 -Wall -Wextra -pthread cv_state.cpp -o /tmp/cv_state && /tmp/cv_state
# -> x(a|b): wseq,g1s,ref,sig a=x>>1 b=x&1; orig a=x>>2 b=x&3; wrefs a=x>>3 b=x&7
# -> [0] pthread_cond_init
# ->      wseq=0(0|0) g1s=0(0|0) ref=0(0|0),0(0|0) size=0,0 orig=0(0|0) wrefs=0(0|0) sig=0(0|0),0(0|0) m=0
# ->      A=- B=- C=- D=-
# -> [1] A waits
# ->      wseq=2(1|0) g1s=0(0|0) ref=2(1|0),0(0|0) size=0,0 orig=0(0|0) wrefs=8(1|0) sig=0(0|0),0(0|0) m=0
# ->      A=cv0 B=- C=- D=-
# ->      A: state S, wchan futex_wait_queue, syscall 202 = futex(&cv.__g_signals[0], 0x189, 0)
# -> [2] B waits
# ->      wseq=4(2|0) g1s=0(0|0) ref=4(2|0),0(0|0) size=0,0 orig=0(0|0) wrefs=16(2|0) sig=0(0|0),0(0|0) m=0
# ->      A=cv0 B=cv0 C=- D=-
# -> [3] C waits
# ->      wseq=6(3|0) g1s=0(0|0) ref=6(3|0),0(0|0) size=0,0 orig=0(0|0) wrefs=24(3|0) sig=0(0|0),0(0|0) m=0
# ->      A=cv0 B=cv0 C=cv0 D=-
# -> [4] signal, main holds m (main nvcsw +0); woken: A
# ->      wseq=7(3|1) g1s=1(0|1) ref=4(2|0),0(0|0) size=2,0 orig=12(3|0) wrefs=16(2|0) sig=0(0|0),0(0|0) m=2
# ->      A=mx B=cv0 C=cv0 D=-
# ->      A: state S, wchan futex_wait_queue, syscall 202 = futex(&m.__lock, 0x80, 2)
# -> [5] main unlocks m
# ->      wseq=7(3|1) g1s=1(0|1) ref=4(2|0),0(0|0) size=2,0 orig=12(3|0) wrefs=16(2|0) sig=0(0|0),0(0|0) m=0
# ->      A=ret B=cv0 C=cv0 D=-
# -> [6] D waits
# ->      wseq=9(4|1) g1s=1(0|1) ref=4(2|0),2(1|0) size=2,0 orig=12(3|0) wrefs=24(3|0) sig=0(0|0),0(0|0) m=0
# ->      A=ret B=cv0 C=cv0 D=cv1
# -> [7] signal, main holds m (main nvcsw +0); woken: B
# ->      wseq=9(4|1) g1s=1(0|1) ref=2(1|0),2(1|0) size=1,0 orig=12(3|0) wrefs=16(2|0) sig=0(0|0),0(0|0) m=2
# ->      A=ret B=mx C=cv0 D=cv1
# -> [8] main unlocks m
# ->      wseq=9(4|1) g1s=1(0|1) ref=2(1|0),2(1|0) size=1,0 orig=12(3|0) wrefs=16(2|0) sig=0(0|0),0(0|0) m=0
# ->      A=ret B=ret C=cv0 D=cv1
# -> [9] broadcast, main holds m (main nvcsw +1)
# ->      wseq=8(4|0) g1s=6(3|0) ref=0(0|0),0(0|0) size=0,0 orig=4(1|0) wrefs=0(0|0) sig=0(0|0),0(0|0) m=2
# ->      A=ret B=ret C=mx D=mx
# -> [10] main unlocks m
# ->      wseq=8(4|0) g1s=6(3|0) ref=0(0|0),0(0|0) size=0,0 orig=4(1|0) wrefs=0(0|0) sig=0(0|0),0(0|0) m=0
# ->      A=ret B=ret C=ret D=ret
# -> return order: ABCD
mkdir -p out && for i in $(seq 1 3000); do /tmp/cv_state > out/$i.txt; done
cut -d' ' -f1-3 /proc/loadavg
# -> 2.68 2.46 2.38
ls out | wc -l
# -> 3000
md5sum out/*.txt | cut -d' ' -f1 | sort | uniq -c | sort -rn
# ->    2993 4fc9e2bb8ba8d2ded7858b166af0e80a
# ->       6 888f4480141f99ec840a2d0313bc6801
# ->       1 1e41df19442a2ca576aa10f550ed3c00
grep -h 'return order' out/*.txt | sort | uniq -c | sort -rn
# ->    2994 return order: ABCD
# ->       6 return order: ABDC
md5sum out/*.txt | awk '!seen[$1]++'
# -> 4fc9e2bb8ba8d2ded7858b166af0e80a  out/1000.txt
# -> 888f4480141f99ec840a2d0313bc6801  out/1301.txt
# -> 1e41df19442a2ca576aa10f550ed3c00  out/2414.txt
diff out/1000.txt out/1301.txt
# -> 37c37
# -> < return order: ABCD
# -> ---
# -> > return order: ABDC
diff out/1000.txt out/2414.txt
# -> 31c31
# -> < [9] broadcast, main holds m (main nvcsw +1)
# -> ---
# -> > [9] broadcast, main holds m (main nvcsw +0)
```

</details>

Từng bước, đối chiếu với code ở mục 6.2 và 6.3:

<div align="center">

| Bước | Việc xảy ra | Giá trị đổi | Giải thích |
|:---|:---|:---|:---|
| [1]-[3] | A, B, C vào `wait` | `wseq` 2, 4, 6; `wrefs` 8, 16, 24; `ref[0]` 2, 4, 6 | Mỗi waiter lấy vị trí 0, 1, 2 trong slot 0 (đang là G2) và ngủ trên `__g_signals[0]` với giá trị mong đợi 0. `size` vẫn 0, vì waiter không đụng tới `__g_size` |
| [4] | Signal khi main giữ `m` | `wseq` 7, `g1s` 1, `orig` 12, `size[0]` 2, `ref[0]` 4, `wrefs` 16 | G1 rỗng nên đổi nhóm: slot 0 thành G1 với 3 waiter, slot 1 thành G2. Một signal vào slot 0. A thức, lấy signal, trừ `__wrefs`, rồi ngủ trên mutex vì main đang giữ (`m=2`) |
| [5] | Main unlock `m` | Chỉ `m` đổi | A trả về. Lock lại mutex không đụng tới condvar |
| [6] | D vào `wait` | `wseq` 9, `ref[1]` 2, `wrefs` 24 | D lấy vị trí 3 trong slot 1, tức G2 |
| [7] | Signal khi main giữ `m` | `size[0]` 1, `ref[0]` 2, `wrefs` 16 | G1 còn waiter nên không đổi nhóm. B thức, vì B vào hàng futex trước C |
| [8] | Main unlock `m` | Chỉ `m` đổi | B trả về |
| [9] | Broadcast khi main giữ `m` | `wseq` 8, `g1s` 6, `orig` 4, các trường khác về 0, `main nvcsw +1` | Bước 1 của broadcast (mục 6.3) signal C. Bước 2 đổi nhóm: main ngủ một lần để đợi C rời futex của slot 0. Bước 3 signal D trong slot 1, nay là G1 |
| [10] | Main unlock `m` | Chỉ `m` đổi | C và D trả về |

</div>

Ba con số cần giải thích kỹ hơn:

- **`g1s=1` ở bước [4].** Lần đổi nhóm đầu tiên, G1 cũ rỗng (`orig` là 0), nên vị trí bắt đầu không đổi. Phép cộng 1 chỉ lật bit 0, báo slot 1 là G2 ([`pthread_cond_common.c`, dòng 287-295](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_common.c#L287-L295)).
- **`wrefs=16` khi A còn ngủ trên mutex.** A đã trừ phần của mình ở bước 9 của wait (mục 6.2), trước khi lock lại mutex. Dòng `A: ... futex(&m.__lock, 0x80, 2)` cho thấy A đang ngủ trên futex word của mutex với giá trị mong đợi 2, đúng như `__pthread_mutex_cond_lock` để lại.
- **`main nvcsw +1` ở bước [9].** Main ngủ đúng một lần trong `pthread_cond_broadcast`. Broadcast có hai chỗ có thể ngủ: lúc lock khóa nội bộ, và lúc đợi `__g_refs[0]` về 0 khi đổi nhóm. Chỉ main gọi signal và broadcast, và không waiter nào hủy chờ, nên khóa nội bộ không bao giờ bị tranh. Vậy main ngủ ở chỗ thứ hai: C vừa được đánh thức ở bước 1 của broadcast nhưng chưa kịp rời futex. Sau khi đổi nhóm, `g1s=6` là vị trí 3 với bit 0 bằng 0: G1 mới bắt đầu ở D, và G2 lại là slot 0.

Op `0x189` ở bước [1] là `FUTEX_WAIT_BITSET` (9) cộng `FUTEX_PRIVATE_FLAG` (`0x80`) cộng `FUTEX_CLOCK_REALTIME` (`0x100`). Op `0x80` trên mutex là `FUTEX_WAIT` (0) cộng `FUTEX_PRIVATE_FLAG`.

Vòng lặp cuối Output chạy chương trình 3000 lần và giữ output của từng lần. Mọi dòng trạng thái của condvar giống hệt nhau ở cả 3000 lần. Chỉ hai dòng có lúc khác. Dòng cuối là `ABDC` thay cho `ABCD` ở 6 lần (0.2%), và dòng tiêu đề của bước [9] ghi `main nvcsw +0` ở 1 lần. Hai cách giải thích dưới đây là suy luận từ code, lab không đo:

- **`ABDC`.** Lúc đó C và D cùng chờ mutex, và mutex đánh thức theo thứ tự vào hàng futex. C phải đánh thức main trước khi xếp hàng ở mutex. D chỉ được đánh thức sau khi main chạy lại và đổi nhóm xong. Vậy D vào hàng trước chỉ khi C bị dừng trên đoạn đường ngắn còn lại của nó lâu hơn hai lần đánh thức đó.
- **`nvcsw +0`.** Main không phải ngủ ở bước 3 của đổi nhóm (mục 6.3), vì C đã trả tham chiếu trước khi main kịp ngủ trên `__g_refs[0]`. Trạng thái condvar ở lần đó giống hệt các lần khác.

### 6.5. Lấy mất signal và BZ 25847

Ở bước 7 của wait (mục 6.2), waiter lấy signal mà không giữ tham chiếu `__g_refs`. Nhóm của nó có thể đã đóng, và slot đã được dùng lại cho một nhóm mới hơn. Khi đó waiter lấy mất (steal) một signal dành cho nhóm mới ([`pthread_cond_wait.c`, dòng 331-341](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L331-L341)). Waiter không biết chắc mình có lấy mất không. Nó thấy `seq < __g1_start >> 1` và G1 hiện tại cùng slot với nó thì trả lại một signal và futex wake một thread ([dòng 539-595](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L539-L595)). Trả thừa thì chỉ sinh ra một lần thức giả.

Phần trả lại này có lỗi: signal có thể được trả cho một G1 khác với nhóm nó bị lấy từ đó, và `pthread_cond_signal` không đánh thức được waiter đang chờ. Lỗi là BZ 25847, "pthread_cond_signal failed to wake up pthread_cond_wait due to a bug in undoing stealing" ([NEWS 2.41](https://github.com/bminor/glibc/blob/glibc-2.41/NEWS#L166-L167)). Nó chỉ được sửa trong glibc 2.41. Commit [`1db84775`](https://github.com/bminor/glibc/commit/1db84775f831a1494993ce9c118deaf9537cc50a) của Frank Barrus bỏ hẳn cơ chế lấy mất signal. Loạt commit sau của Malte Skarupke bỏ luôn `__g_refs` ([`c36fc507`](https://github.com/bminor/glibc/commit/c36fc50781995e6758cae2b6927839d0157f213c)). Từ 2.41, `struct __pthread_cond_s` không còn `__g_refs`, và `__g_size` lùi về offset 16 ([`thread-shared-types.h` ở glibc 2.41, dòng 94-102](https://github.com/bminor/glibc/blob/glibc-2.41/sysdeps/nptl/bits/thread-shared-types.h#L94-L102)). Nhánh `release/2.35/master` không có commit nào cho các file `nptl/pthread_cond*` sau bản 2.35, tính tới commit [`bb59339d02`](https://github.com/bminor/glibc/commit/bb59339d02faebac534a87eea50c83c948f35b77) ngày 2026-01-20. Lệnh `git log glibc-2.35..bb59339d02 -- 'nptl/pthread_cond*'` không in dòng nào.

Ubuntu xử lý tạm từ bản 2.32-0ubuntu5 (2020), với dòng changelog "Prevent rare deadlock in pthread_cond_signal (LP: #1899800)" ([changelog của glibc 2.35-0ubuntu3.19](https://changelogs.ubuntu.com/changelogs/pool/main/g/glibc/glibc_2.35-0ubuntu3.19/changelog)). Bản vá `submitted-broadcast-to-prevent-deadlock.diff` thêm một lời gọi `__pthread_cond_broadcast(cond)` ngay sau futex wake ở dòng 590. Comment trong bản vá mô tả cách làm: broadcast cả G1 và G2, để mọi waiter thức giả ([Ubuntu bug 1899800](https://bugs.launchpad.net/ubuntu/+source/glibc/+bug/1899800), [nguồn glibc 2.35-0ubuntu3.19](https://launchpad.net/ubuntu/+archive/primary/+sourcefiles/glibc/2.35-0ubuntu3.19/glibc_2.35-0ubuntu3.19.debian.tar.xz)). Bản vá vẫn nằm trong danh sách vá của 2.35-0ubuntu3.19, bản chạy trong lab, và là bản vá duy nhất trong danh sách đó sửa condvar của Linux. Bản vá này cũng làm mọi dòng sau dòng 590 của `pthread_cond_wait.c` trong bản Ubuntu dời xuống 9 dòng so với link upstream trong note.

Hệ quả cho người dùng glibc 2.35: trên Ubuntu, nhánh trả lại signal hiếm khi chạy, nhưng khi chạy thì đánh thức mọi waiter. Với glibc 2.35 upstream, không có bản vá, nhánh đó có thể làm mất một lần đánh thức. Không lab nào trong note kích hoạt được nhánh này. Nó chỉ thêm một lý do để vòng `while` là bắt buộc.

## 7. Spurious wakeup

Thức giả (spurious wakeup) theo nghĩa của chuẩn là `wait` trả về khi không có `signal` hay `broadcast` nào dành cho nó. POSIX cho phép điều này. Phần rationale của POSIX giải thích: trên máy nhiều CPU, có khi không tránh được việc một lần signal đánh thức nhiều hơn một thread. Chặn hẳn chuyện đó thì quá tốn, trong khi người dùng đằng nào cũng phải kiểm lại vị từ ([POSIX, RATIONALE](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_broadcast.html#tag_17_421_08_01)). Với người viết code, câu hỏi thực tế rộng hơn: khi `wait` trả về, vị từ có đang đúng không. Mục này đo hai nguồn hay được nhắc tới: signal của POSIX, và thread khác lấy mất phần việc.

### 7.1. Signal của POSIX

POSIX cho phép hai cách xử lý khi một signal của POSIX tới thread đang chờ condvar. Thread chạy xong handler rồi chờ tiếp như chưa bị ngắt, hoặc `wait` trả 0 như một lần thức giả. Hàm chờ không bao giờ được trả `EINTR` ([POSIX, DESCRIPTION và ERRORS](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_wait.html#tag_17_422_05)).

Chương trình dưới đây đo glibc 2.35 chọn cách nào. Waiter (CPU 4) chặn theo một trong bốn cách: `pthread_cond_wait`, `pthread_cond_timedwait` với hạn chót sau 3600 s, và hai lời gọi futex wait trần, không có và có timeout. Không ai gọi `pthread_cond_signal`. Main gửi `SIGUSR1` 1000 lần. Trước mỗi lần, main đọc `/proc/self/task/<tid>/stat` và `/proc/self/task/<tid>/syscall` để chắc waiter đang ngủ trong syscall futex. Mỗi cách chạy hai lần: handler cài với `sa_flags = 0` và với `SA_RESTART`. Cột `returns` đếm số lần hàm chờ trả về. Chế độ `4` không cài handler nào. Hai waiter chờ bằng `pthread_cond_wait` và `pthread_cond_timedwait` (hạn sau 1 giờ), và một process con gửi `SIGSTOP` rồi `SIGCONT` cho cả process 1000 lần. Trước mỗi lần dừng, main kiểm cả hai waiter đang ngủ trong futex:

<details>
<summary>Code</summary>

```cpp
// Shows whether a POSIX signal delivered to a thread blocked in
// pthread_cond_wait / pthread_cond_timedwait makes the wait return.
// Nobody ever signals the condvar, so every return would be spurious.
// For comparison, the same signals are sent to a thread blocked in a raw
// FUTEX_WAIT_BITSET syscall (the call glibc makes inside the condvar wait).
// Main sends n SIGUSR1 with pthread_kill, each only after
// /proc/self/task/<tid>/stat says S and /proc/self/task/<tid>/syscall says
// the thread is inside futex (202).
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread sig_wait.cpp -o /tmp/sig_wait
//   /tmp/sig_wait              (all 8 variants, n = 1000)
//   /tmp/sig_wait mode flag n  (one variant, e.g. for strace)
//   /tmp/sig_wait 4 n          (stop_cont, n SIGSTOP/SIGCONT pairs)
// mode: 0 cond_wait, 1 cond_timedwait, 2 futex_no_timeout, 3 futex_timeout;
// flag: 0 = sa_flags 0, 1 = SA_RESTART.
// Mode 4 (stop_cont) runs no handler at all: two waiters, one in
// pthread_cond_wait (cpu 4) and one in pthread_cond_timedwait with a
// deadline 1 hour away (cpu 2). Before each pair, main checks that both
// are in state S with wchan futex_wait_queue and counts the syscall
// number seen (202 futex or 219 restart_syscall); then a forked child
// sends SIGSTOP to the process, waits until both waiters show state T,
// sends SIGCONT and waits until neither shows T.
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

static const char* mode_name[] = {"cond_wait", "cond_timedwait",
                                  "futex_no_timeout", "futex_timeout"};

static std::atomic<int> handler_runs{0};
static std::atomic<int> waiter_tid{0};
static std::atomic<int> waiter_cpu{-1};
static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static bool stop = false;
static unsigned word = 0;
static int mode = 0;
static long returns = 0;
static long eintr = 0;

static void on_usr1(int) { handler_runs.fetch_add(1); }

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

static timespec far_deadline() {
    timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += 3600;
    return ts;
}

static void* waiter(void*) {
    pin(4);
    waiter_cpu = sched_getcpu();
    waiter_tid = (int)syscall(SYS_gettid);
    if (mode <= 1) {
        timespec dl = far_deadline();
        pthread_mutex_lock(&mtx);
        while (true) {
            int rc = mode == 0 ? pthread_cond_wait(&cv, &mtx)
                               : pthread_cond_timedwait(&cv, &mtx, &dl);
            if (stop) break;
            ++returns;
            if (rc != 0) printf("wait rc %d\n", rc);
        }
        pthread_mutex_unlock(&mtx);
        return nullptr;
    }
    while (true) {
        timespec dl = far_deadline();
        int op = FUTEX_WAIT_BITSET_PRIVATE;
        if (mode == 3) op |= FUTEX_CLOCK_REALTIME;
        long r = syscall(SYS_futex, &word, op, 0, mode == 3 ? &dl : nullptr,
                         nullptr, FUTEX_BITSET_MATCH_ANY);
        if (__atomic_load_n(&word, __ATOMIC_ACQUIRE) == 1) break;
        ++returns;
        if (r == -1 && errno == EINTR) ++eintr;
    }
    return nullptr;
}

// Syscall number of a thread in state S, -1 if not in state S.
static long sleep_nr(int tid) {
    char path[64], buf[512];
    snprintf(path, sizeof path, "/proc/self/task/%d/stat", tid);
    FILE* f = fopen(path, "r");
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    const char* p = strrchr(buf, ')');
    if (!p || p[2] != 'S') return -1;
    snprintf(path, sizeof path, "/proc/self/task/%d/syscall", tid);
    f = fopen(path, "r");
    long nr = -1;
    if (fscanf(f, "%ld", &nr) != 1) nr = -1;
    fclose(f);
    return nr;
}

static bool blocked_in_futex(int tid) { return sleep_nr(tid) == SYS_futex; }

static void wait_blocked(int tid) {
    while (!blocked_in_futex(tid)) usleep(20);
}

static void run(int m, int flag, int n) {
    mode = m;
    stop = false;
    word = 0;
    returns = eintr = 0;
    handler_runs = 0;
    waiter_tid = 0;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_usr1;
    sa.sa_flags = flag;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR1, &sa, nullptr);

    pthread_t th;
    pthread_create(&th, nullptr, waiter, nullptr);
    while (waiter_tid == 0) usleep(100);
    int tid = waiter_tid;
    int checks = 0;
    for (int i = 0; i < n; ++i) {
        while (handler_runs < i) usleep(20);
        wait_blocked(tid);
        ++checks;
        pthread_kill(th, SIGUSR1);
    }
    while (handler_runs < n) usleep(20);
    wait_blocked(tid);

    if (m <= 1) {
        pthread_mutex_lock(&mtx);
        stop = true;
        pthread_cond_broadcast(&cv);
        pthread_mutex_unlock(&mtx);
    } else {
        __atomic_store_n(&word, 1, __ATOMIC_RELEASE);
        syscall(SYS_futex, &word, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
    }
    pthread_join(th, nullptr);
    printf("%-16s %-10s cpu=%d sent=%d blocked_checks=%d handler=%d "
           "returns=%ld eintr=%ld\n",
           mode_name[m], flag ? "SA_RESTART" : "flags=0", waiter_cpu.load(),
           n, checks, handler_runs.load(), returns, eintr);
}

struct shared {
    int req, ack;
    int stop_sent, stop_seen, cont_sent, cont_seen;
};

static long sc_returns[2];
static std::atomic<int> sc_tid[2];
static std::atomic<int> sc_cpu[2];

static void* sc_waiter(void* arg) {
    int k = (int)(long)arg;
    pin(k == 0 ? 4 : 2);
    sc_cpu[k] = sched_getcpu();
    sc_tid[k] = (int)syscall(SYS_gettid);
    timespec dl = far_deadline();
    pthread_mutex_lock(&mtx);
    while (true) {
        int rc = k == 0 ? pthread_cond_wait(&cv, &mtx)
                        : pthread_cond_timedwait(&cv, &mtx, &dl);
        if (stop) break;
        ++sc_returns[k];
        if (rc != 0) printf("wait rc %d\n", rc);
    }
    pthread_mutex_unlock(&mtx);
    return nullptr;
}

static bool in_futex_wait(int tid) {
    char path[64], buf[64];
    snprintf(path, sizeof path, "/proc/self/task/%d/wchan", tid);
    FILE* f = fopen(path, "r");
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    return strcmp(buf, "futex_wait_queue") == 0;
}

// Wait until the waiter sleeps in a futex wait; return its syscall number.
static long wait_asleep(int tid) {
    while (true) {
        long nr = sleep_nr(tid);
        bool in_call = nr == SYS_futex || nr == SYS_restart_syscall;
        if (in_call && in_futex_wait(tid)) return nr;
        usleep(20);
    }
}

// Child side: state letter of a task of the parent (open/read only).
static char task_state(const char* path) {
    char buf[512];
    int fd = open(path, O_RDONLY);
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return '?';
    buf[n] = 0;
    const char* p = strrchr(buf, ')');
    return p ? p[2] : '?';
}

static void wait_stopped(char path[2][64], bool want) {
    while ((task_state(path[0]) == 'T') != want ||
           (task_state(path[1]) == 'T') != want)
        usleep(20);
}

static void run_stop_cont(int n) {
    pthread_t th[2];
    for (long k = 0; k < 2; ++k)
        pthread_create(&th[k], nullptr, sc_waiter, (void*)k);
    while (sc_tid[0] == 0 || sc_tid[1] == 0) usleep(100);
    pid_t parent = getpid();
    char path[2][64];
    for (int k = 0; k < 2; ++k)
        snprintf(path[k], sizeof path[k], "/proc/%d/task/%d/stat", (int)parent,
                 sc_tid[k].load());
    shared* sh = (shared*)mmap(nullptr, sizeof(shared), PROT_READ | PROT_WRITE,
                               MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    memset(sh, 0, sizeof *sh);

    pid_t child = fork();
    if (child == 0) {
        int last = 0;
        while (true) {
            int r = __atomic_load_n(&sh->req, __ATOMIC_ACQUIRE);
            if (r == last) {
                usleep(20);
                continue;
            }
            if (r < 0) _exit(0);
            kill(parent, SIGSTOP);
            ++sh->stop_sent;
            wait_stopped(path, true);
            ++sh->stop_seen;
            kill(parent, SIGCONT);
            ++sh->cont_sent;
            wait_stopped(path, false);
            ++sh->cont_seen;
            last = r;
            __atomic_store_n(&sh->ack, r, __ATOMIC_RELEASE);
        }
    }

    int checks = 0, nr_futex[2] = {0, 0}, nr_restart[2] = {0, 0};
    for (int i = 1; i <= n + 1; ++i) {
        for (int k = 0; k < 2; ++k) {
            if (wait_asleep(sc_tid[k]) == SYS_futex) ++nr_futex[k];
            else ++nr_restart[k];
        }
        ++checks;
        if (i > n) break;
        __atomic_store_n(&sh->req, i, __ATOMIC_RELEASE);
        while (__atomic_load_n(&sh->ack, __ATOMIC_ACQUIRE) < i) usleep(20);
    }
    __atomic_store_n(&sh->req, -1, __ATOMIC_RELEASE);
    int status = 0;
    waitpid(child, &status, 0);

    pthread_mutex_lock(&mtx);
    stop = true;
    pthread_cond_broadcast(&cv);
    pthread_mutex_unlock(&mtx);
    for (int k = 0; k < 2; ++k) pthread_join(th[k], nullptr);
    printf("stop_cont pairs=%d stop_sent=%d stop_seen=%d cont_sent=%d "
           "cont_seen=%d checks=%d\n",
           n, sh->stop_sent, sh->stop_seen, sh->cont_sent, sh->cont_seen,
           checks);
    for (int k = 0; k < 2; ++k)
        printf("stop_cont %-14s cpu=%d asleep_in_futex(202)=%d "
               "asleep_in_restart_syscall(219)=%d returns=%ld\n",
               k == 0 ? "cond_wait" : "cond_timedwait", sc_cpu[k].load(),
               nr_futex[k], nr_restart[k], sc_returns[k]);
}

int main(int argc, char** argv) {
    pin(6);
    if (argc == 3 && atoi(argv[1]) == 4) {
        printf("main cpu=%d (P-core), waiters pinned to cpu 4 and 2 "
               "(P-cores)\n", sched_getcpu());
        run_stop_cont(atoi(argv[2]));
        return 0;
    }
    printf("main cpu=%d (P-core), waiter pinned to cpu 4 (P-core)\n",
           sched_getcpu());
    if (argc == 4) {
        run(atoi(argv[1]), atoi(argv[2]) ? SA_RESTART : 0, atoi(argv[3]));
        return 0;
    }
    for (int m = 0; m < 4; ++m)
        for (int r = 0; r < 2; ++r) run(m, r ? SA_RESTART : 0, 1000);
}
```

</details>

<details>
<summary>Output</summary>

```bash
cut -d' ' -f1-3 /proc/loadavg
# -> 2.95 2.73 2.58
g++ -std=c++17 -O2 -Wall -Wextra -pthread sig_wait.cpp -o /tmp/sig_wait
/tmp/sig_wait
# -> main cpu=6 (P-core), waiter pinned to cpu 4 (P-core)
# -> cond_wait        flags=0    cpu=4 sent=1000 blocked_checks=1000 handler=1000 returns=0 eintr=0
# -> cond_wait        SA_RESTART cpu=4 sent=1000 blocked_checks=1000 handler=1000 returns=0 eintr=0
# -> cond_timedwait   flags=0    cpu=4 sent=1000 blocked_checks=1000 handler=1000 returns=0 eintr=0
# -> cond_timedwait   SA_RESTART cpu=4 sent=1000 blocked_checks=1000 handler=1000 returns=0 eintr=0
# -> futex_no_timeout flags=0    cpu=4 sent=1000 blocked_checks=1000 handler=1000 returns=1000 eintr=1000
# -> futex_no_timeout SA_RESTART cpu=4 sent=1000 blocked_checks=1000 handler=1000 returns=0 eintr=0
# -> futex_timeout    flags=0    cpu=4 sent=1000 blocked_checks=1000 handler=1000 returns=1000 eintr=1000
# -> futex_timeout    SA_RESTART cpu=4 sent=1000 blocked_checks=1000 handler=1000 returns=1000 eintr=1000
/tmp/sig_wait
# -> main cpu=6 (P-core), waiter pinned to cpu 4 (P-core)
# -> cond_wait        flags=0    cpu=4 sent=1000 blocked_checks=1000 handler=1000 returns=0 eintr=0
# -> cond_wait        SA_RESTART cpu=4 sent=1000 blocked_checks=1000 handler=1000 returns=0 eintr=0
# -> cond_timedwait   flags=0    cpu=4 sent=1000 blocked_checks=1000 handler=1000 returns=0 eintr=0
# -> cond_timedwait   SA_RESTART cpu=4 sent=1000 blocked_checks=1000 handler=1000 returns=0 eintr=0
# -> futex_no_timeout flags=0    cpu=4 sent=1000 blocked_checks=1000 handler=1000 returns=1000 eintr=1000
# -> futex_no_timeout SA_RESTART cpu=4 sent=1000 blocked_checks=1000 handler=1000 returns=0 eintr=0
# -> futex_timeout    flags=0    cpu=4 sent=1000 blocked_checks=1000 handler=1000 returns=1000 eintr=1000
# -> futex_timeout    SA_RESTART cpu=4 sent=1000 blocked_checks=1000 handler=1000 returns=1000 eintr=1000
strace -f -e trace=futex -o /tmp/sig_wait.trace /tmp/sig_wait 0 0 2 && head -n 4 /tmp/sig_wait.trace | sed 's/, si_uid=[0-9]*//'
# -> main cpu=6 (P-core), waiter pinned to cpu 4 (P-core)
# -> cond_wait        flags=0    cpu=4 sent=2 blocked_checks=2 handler=2 returns=0 eintr=0
# -> 506783 futex(0x64ac470690a8, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, NULL, FUTEX_BITSET_MATCH_ANY) = ? ERESTARTSYS (To be restarted if SA_RESTART is set)
# -> 506783 --- SIGUSR1 {si_signo=SIGUSR1, si_code=SI_TKILL, si_pid=506782} ---
# -> 506783 futex(0x64ac470690a8, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, NULL, FUTEX_BITSET_MATCH_ANY) = ? ERESTARTSYS (To be restarted if SA_RESTART is set)
# -> 506783 --- SIGUSR1 {si_signo=SIGUSR1, si_code=SI_TKILL, si_pid=506782} ---
strace -f -e trace=futex -o /tmp/sig_wait.trace /tmp/sig_wait 1 1 2 && head -n 4 /tmp/sig_wait.trace | sed 's/, si_uid=[0-9]*//'
# -> main cpu=6 (P-core), waiter pinned to cpu 4 (P-core)
# -> cond_timedwait   SA_RESTART cpu=4 sent=2 blocked_checks=2 handler=2 returns=0 eintr=0
# -> 506792 futex(0x5bc56f8910a8, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, {tv_sec=1797873445, tv_nsec=844574033}, FUTEX_BITSET_MATCH_ANY) = ? ERESTART_RESTARTBLOCK (Interrupted by signal)
# -> 506792 --- SIGUSR1 {si_signo=SIGUSR1, si_code=SI_TKILL, si_pid=506791} ---
# -> 506792 futex(0x5bc56f8910a8, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, {tv_sec=1797873445, tv_nsec=844574033}, FUTEX_BITSET_MATCH_ANY) = ? ERESTART_RESTARTBLOCK (Interrupted by signal)
# -> 506792 --- SIGUSR1 {si_signo=SIGUSR1, si_code=SI_TKILL, si_pid=506791} ---
strace -f -e trace=futex -o /tmp/sig_wait.trace /tmp/sig_wait 2 1 2 && head -n 4 /tmp/sig_wait.trace | sed 's/, si_uid=[0-9]*//'
# -> main cpu=6 (P-core), waiter pinned to cpu 4 (P-core)
# -> futex_no_timeout SA_RESTART cpu=4 sent=2 blocked_checks=2 handler=2 returns=0 eintr=0
# -> 506801 futex(0x65433d401074, FUTEX_WAIT_BITSET_PRIVATE, 0, NULL, FUTEX_BITSET_MATCH_ANY) = ? ERESTARTSYS (To be restarted if SA_RESTART is set)
# -> 506801 --- SIGUSR1 {si_signo=SIGUSR1, si_code=SI_TKILL, si_pid=506800} ---
# -> 506801 futex(0x65433d401074, FUTEX_WAIT_BITSET_PRIVATE, 0, NULL, FUTEX_BITSET_MATCH_ANY) = ? ERESTARTSYS (To be restarted if SA_RESTART is set)
# -> 506801 --- SIGUSR1 {si_signo=SIGUSR1, si_code=SI_TKILL, si_pid=506800} ---
/tmp/sig_wait 4 1000
# -> main cpu=6 (P-core), waiters pinned to cpu 4 and 2 (P-cores)
# -> stop_cont pairs=1000 stop_sent=1000 stop_seen=1000 cont_sent=1000 cont_seen=1000 checks=1001
# -> stop_cont cond_wait      cpu=4 asleep_in_futex(202)=1001 asleep_in_restart_syscall(219)=0 returns=0
# -> stop_cont cond_timedwait cpu=2 asleep_in_futex(202)=1 asleep_in_restart_syscall(219)=1000 returns=0
```

</details>

Kết quả giống hệt nhau ở hai lần chạy:

<div align="center">

| Cách chờ | `sa_flags = 0` | `SA_RESTART` |
|:---|:---|:---|
| `pthread_cond_wait` | 0 lần trả về | 0 lần trả về |
| `pthread_cond_timedwait` | 0 lần trả về | 0 lần trả về |
| futex wait, không timeout | 1000 lần `EINTR` | 0 lần trả về |
| futex wait, có timeout | 1000 lần `EINTR` | 1000 lần `EINTR` |

</div>

Handler chạy đủ 1000 lần ở mọi dòng. Bên dưới, syscall futex bị `SIGUSR1` ngắt thật, nhưng glibc giấu điều đó:

- **Kernel.** Thread đang ngủ trong futex bị signal của POSIX đánh thức thì `__futex_wait` trả `-ERESTARTSYS` ([`waitwake.c`, dòng 678-685](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L678-L685)). Có timeout thì kernel đổi kết quả đó thành `-ERESTART_RESTARTBLOCK` để có thể chạy lại với hạn chót cũ ([dòng 699-715](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L699-L715)). Khi handler chạy, `-ERESTART_RESTARTBLOCK` luôn thành `EINTR`. Còn `-ERESTARTSYS` thành `EINTR` khi không có `SA_RESTART`, và được chạy lại ngay trong kernel khi có ([`arch/x86/kernel/signal.c`, dòng 236-255](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/signal.c#L236-L255)). Ba dòng futex trần trong bảng đúng như vậy.
- **glibc.** Sau khi futex trả về, chỉ `ETIMEDOUT` và `EOVERFLOW` làm vòng chờ kết thúc. `EINTR` cũng như mọi kết quả khác chỉ làm waiter đọc lại `__g_signals[g]` ([`pthread_cond_wait.c`, dòng 508-524](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L508-L524)). Không ai gọi `pthread_cond_signal`, nên giá trị vẫn là 0, và waiter ngủ lại.
- **strace** cho thấy điều này. Với `cond_wait`, lời gọi futex kết thúc bằng `ERESTARTSYS`, handler chạy, rồi một lời gọi futex giống hệt bắt đầu trên cùng địa chỉ, cùng giá trị mong đợi 0. Với `cond_timedwait`, lời gọi mới mang đúng hạn chót tuyệt đối cũ: glibc gọi lại với `abstime` của người gọi, không tính lại thời gian còn lại.

Vậy trên glibc 2.35 và Linux 6.8, signal của POSIX có handler không làm `pthread_cond_wait` thức giả. Ca không có handler nào chạy cũng vậy. Ba dòng `stop_cont` cuối Output cho thấy process con đã dừng rồi cho chạy lại cả hai waiter 1000 lần, và cả hai hàm chờ trả về 0 lần. Không có handler thì kernel tự chạy lại lời gọi futex mà không quay về user space ([`arch/x86/kernel/signal.c`, dòng 315-330](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/signal.c#L315-L330)). Lời gọi không hạn chạy lại đúng syscall 202. Lời gọi có hạn quay lại qua `restart_syscall` (219), chờ tiếp với hạn chót cũ ([`waitwake.c`, dòng 720-733](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L720-L733)). Vì thế waiter của `pthread_cond_timedwait` ngủ trong syscall 219 ở cả 1000 lần kiểm sau lần dừng đầu, và glibc không thấy lỗi nào.

### 7.2. Stolen wakeup

Stolen wakeup là khi waiter vừa được đánh thức, nhưng một thread khác lock được mutex trước và lấy mất phần việc. Chương trình dưới đây có ba thread. Producer P (CPU 2) cứ 50 µs đẩy một phần tử: lock, tăng `items`, unlock, rồi `notify_one`. Consumer W (CPU 4) chờ đúng khuôn: `while (items == 0) cv.wait(lk);`. Ở biến thể `with_t` có thêm thread T (CPU 6) chạy vòng: lock, có phần tử thì lấy, unlock. T không bao giờ chờ trên condvar. Biến thể thứ ba cho T spin 20 µs ngoài khóa giữa hai lần thử, không ngủ. W đếm số lần `wait` trả về (`w_wakeups`) và số lần trả về mà hàng đã rỗng (`w_empty`):

<details>
<summary>Code</summary>

```cpp
// Shows why the predicate must be re-checked after cv.wait returns:
// a third thread T that never waits can take the mutex and the item
// between notify_one and the moment the woken consumer W re-locks.
// P pushes one item every gap_us under the lock, unlocks, calls notify_one.
// W: while (items == 0) cv.wait(lock); then takes one item.
// T (barger): loop { lock; take an item if any; unlock; spin t_pause_us; }.
// W also counts, per wait, how many pushes happened while it was inside
// cv.wait: merged = pushes beyond the first in one wait (one wait returns
// once, however many notify_one calls hit it), zero = returns with no push
// during the wait. w_runnable_wait_ms = time W spent runnable but not
// running (field 2 of /proc/thread-self/schedstat).
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread steal.cpp -o /tmp/steal
//   /tmp/steal no_t|with_t rounds gap_us [t_pause_us]
#include <pthread.h>
#include <sched.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

using clk = std::chrono::steady_clock;

static std::mutex m;
static std::condition_variable cv;
static long items = 0;
static bool done = false;
static long notifies = 0, w_wakeups = 0, w_empty = 0, w_taken = 0, t_taken = 0;
static long merged = 0, zero = 0;
static long t_pause_us = 0;
static int cpu_of[3];
static long w_rq_ns = 0;

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

static long rq_wait_ns() {
    long run = 0, wait = 0;
    FILE* f = fopen("/proc/thread-self/schedstat", "r");
    if (fscanf(f, "%ld %ld", &run, &wait) != 2) wait = -1;
    fclose(f);
    return wait;
}

static void consumer() {
    pin(4);
    cpu_of[1] = sched_getcpu();
    long rq0 = rq_wait_ns();
    std::unique_lock<std::mutex> lk(m);
    while (true) {
        while (items == 0 && !done) {
            long n0 = notifies;
            cv.wait(lk);
            if (done) break;
            ++w_wakeups;
            if (items == 0) ++w_empty;
            long delta = notifies - n0;
            if (delta == 0) ++zero;
            if (delta > 1) merged += delta - 1;
        }
        if (items == 0) break;
        --items;
        ++w_taken;
    }
    w_rq_ns = rq_wait_ns() - rq0;
}

static void barger() {
    pin(6);
    cpu_of[2] = sched_getcpu();
    while (true) {
        {
            std::lock_guard<std::mutex> lk(m);
            if (done) break;
            if (items > 0) {
                --items;
                ++t_taken;
            }
        }
        auto end = clk::now() + std::chrono::microseconds(t_pause_us);
        while (clk::now() < end) {
        }
    }
}

int main(int argc, char** argv) {
    bool with_t = argc > 1 && strcmp(argv[1], "with_t") == 0;
    long rounds = argc > 2 ? atol(argv[2]) : 20000;
    long gap_us = argc > 3 ? atol(argv[3]) : 50;
    t_pause_us = argc > 4 ? atol(argv[4]) : 0;
    pin(2);
    cpu_of[0] = sched_getcpu();
    std::thread w(consumer);
    std::thread t;
    if (with_t) t = std::thread(barger);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    auto next = clk::now();
    for (long i = 0; i < rounds; ++i) {
        next += std::chrono::microseconds(gap_us);
        while (clk::now() < next) {
        }
        {
            std::lock_guard<std::mutex> lk(m);
            ++items;
            ++notifies;
        }
        cv.notify_one();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    {
        std::lock_guard<std::mutex> lk(m);
        done = true;
    }
    cv.notify_all();
    w.join();
    if (t.joinable()) t.join();
    printf("%-6s cpu P=%d W=%d T=%d notifies=%ld w_wakeups=%ld w_empty=%ld "
           "w_taken=%ld t_taken=%ld left=%ld merged=%ld zero=%ld "
           "w_runnable_wait_ms=%.1f\n",
           with_t ? "with_t" : "no_t", cpu_of[0], cpu_of[1],
           with_t ? cpu_of[2] : -1, notifies, w_wakeups, w_empty, w_taken,
           t_taken, items, merged, zero, w_rq_ns / 1e6);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread steal.cpp -o /tmp/steal
cat /sys/class/power_supply/AC/online /sys/devices/system/cpu/intel_pstate/no_turbo /proc/loadavg
# -> 1
# -> 0
# -> 4.35 4.00 3.42 6/2224 261018
cat /sys/devices/system/cpu/cpu{2,4,6}/cpufreq/{scaling_governor,energy_performance_preference} | paste -sd" "
# -> powersave balance_performance powersave balance_performance powersave balance_performance
for i in 1 2 3 4 5; do /tmp/steal no_t 20000 50; done
# -> no_t   cpu P=2 W=4 T=-1 notifies=20000 w_wakeups=17018 w_empty=0 w_taken=20000 t_taken=0 left=0 merged=2982 zero=0 w_runnable_wait_ms=155.4
# -> no_t   cpu P=2 W=4 T=-1 notifies=20000 w_wakeups=19676 w_empty=0 w_taken=20000 t_taken=0 left=0 merged=324 zero=0 w_runnable_wait_ms=16.1
# -> no_t   cpu P=2 W=4 T=-1 notifies=20000 w_wakeups=19627 w_empty=0 w_taken=20000 t_taken=0 left=0 merged=373 zero=0 w_runnable_wait_ms=19.6
# -> no_t   cpu P=2 W=4 T=-1 notifies=20000 w_wakeups=19671 w_empty=0 w_taken=20000 t_taken=0 left=0 merged=329 zero=0 w_runnable_wait_ms=17.1
# -> no_t   cpu P=2 W=4 T=-1 notifies=20000 w_wakeups=19770 w_empty=0 w_taken=20000 t_taken=0 left=0 merged=230 zero=0 w_runnable_wait_ms=12.7
for i in 1 2 3 4 5; do /tmp/steal with_t 20000 50; done
# -> with_t cpu P=2 W=4 T=6 notifies=20000 w_wakeups=19951 w_empty=19938 w_taken=13 t_taken=19987 left=0 merged=49 zero=0 w_runnable_wait_ms=2.6
# -> with_t cpu P=2 W=4 T=6 notifies=20000 w_wakeups=19659 w_empty=19657 w_taken=2 t_taken=19998 left=0 merged=341 zero=0 w_runnable_wait_ms=17.8
# -> with_t cpu P=2 W=4 T=6 notifies=20000 w_wakeups=19781 w_empty=19781 w_taken=0 t_taken=20000 left=0 merged=219 zero=0 w_runnable_wait_ms=11.8
# -> with_t cpu P=2 W=4 T=6 notifies=20000 w_wakeups=19856 w_empty=19851 w_taken=5 t_taken=19995 left=0 merged=144 zero=0 w_runnable_wait_ms=7.1
# -> with_t cpu P=2 W=4 T=6 notifies=20000 w_wakeups=19416 w_empty=19406 w_taken=10 t_taken=19990 left=0 merged=584 zero=0 w_runnable_wait_ms=30.4
for i in 1 2 3 4 5; do /tmp/steal with_t 20000 50 20; done
# -> with_t cpu P=2 W=4 T=6 notifies=20000 w_wakeups=19471 w_empty=3039 w_taken=16440 t_taken=3560 left=0 merged=529 zero=0 w_runnable_wait_ms=27.7
# -> with_t cpu P=2 W=4 T=6 notifies=20000 w_wakeups=19608 w_empty=2883 w_taken=16725 t_taken=3275 left=0 merged=392 zero=0 w_runnable_wait_ms=20.9
# -> with_t cpu P=2 W=4 T=6 notifies=20000 w_wakeups=19606 w_empty=2983 w_taken=16631 t_taken=3369 left=0 merged=394 zero=0 w_runnable_wait_ms=19.8
# -> with_t cpu P=2 W=4 T=6 notifies=20000 w_wakeups=19456 w_empty=3037 w_taken=16419 t_taken=3581 left=0 merged=544 zero=0 w_runnable_wait_ms=28.9
# -> with_t cpu P=2 W=4 T=6 notifies=20000 w_wakeups=19769 w_empty=2888 w_taken=16890 t_taken=3110 left=0 merged=231 zero=0 w_runnable_wait_ms=12.3
cat /proc/loadavg
# -> 4.53 4.09 3.47 6/2219 265195
```

</details>

Kết quả của 5 lần chạy, mỗi lần 20000 phần tử:

<div align="center">

| Biến thể | Lần W thức | Lần thức gặp hàng rỗng | Tỉ lệ rỗng | W lấy | T lấy |
|:---|---:|---:|---:|---:|---:|
| `no_t` | 19671 (17018-19770) | 0 | 0% | 20000 | 0 |
| `with_t` | 19781 (19416-19951) | 19781 (19406-19938) | 99.97% (99.93-100%) | 5 (0-13) | 19995 (19987-20000) |
| `with_t`, T spin 20 µs | 19606 (19456-19769) | 2983 (2883-3039) | 15.2% (14.6-15.6%) | 16631 (16419-16890) | 3369 (3110-3581) |

</div>

`notify_one` chỉ làm W chạy được. Nó không chuyển mutex hay phần tử cho W. W còn phải được kernel cho chạy, rồi lock lại mutex ở bước 10 của wait (mục 6.2). Trong khoảng đó, thread nào gọi `lock()` trước thì lấy được mutex, vì mutex của glibc không chuyển quyền cho thread đang chờ ([mutex.md](../mutex/mutex.md) mục 3.6). T thử lại liên tục nên gần như lần nào cũng thắng. W thức dậy, giữ mutex, và thấy `items == 0` ở 99.93-100% số lần. Không có vòng `while`, W sẽ lấy phần tử từ một hàng rỗng.

Khi T spin 20 µs giữa hai lần thử, T chỉ thắng khi lần thử của nó rơi vào khoảng từ lúc P unlock tới lúc W lock lại. Tỉ lệ W thức gặp hàng rỗng giảm còn 15.2%.

Hai cột còn lại:

- **W thức ít hơn 20000 lần** cả khi không có T. Khi W chậm được chạy lại, vài lần push rơi vào cùng một lần chờ, và một lần chờ chỉ trả về một lần. Cột `merged` đếm số lần push thừa như vậy, và `notifies = w_wakeups + merged - zero` đúng ở cả 15 lần chạy, ví dụ 17018 + 2982 - 0 = 20000. Cột `w_runnable_wait_ms` là thời gian W sẵn sàng chạy mà phải đợi CPU. Lần chạy có `merged` lớn nhất cũng là lần W đợi lâu nhất, 155.4 ms.
- **`zero` bằng 0** ở mọi lần chạy. Cột này đếm số lần `wait` trả về mà không có lần push nào trong lúc chờ, tức thức giả đúng nghĩa của chuẩn. Trong 95762 lần trả về của `no_t`, không có lần nào như vậy.

### 7.3. Lần thức khi vị từ còn sai

Từ code ở mục 6 và các lab, `wait` của glibc 2.35 trả về khi điều kiện đang sai trong các trường hợp sau:

<div align="center">

| Nguồn | Có đúng nghĩa thức giả của chuẩn | Thấy trong lab |
|:---|:---:|:---|
| Thread khác lock được mutex trước và đổi dữ liệu | Không, đã có signal | 99.93-100% số lần thức ở mục 7.2 |
| `notify_all`, hay một condvar chung cho nhiều điều kiện | Không, đã có signal | Mục 8 |
| Waiter nghi đã lấy mất signal của nhóm mới hơn, trả lại một signal | Có | Không kích hoạt được (mục 6.5) |
| Bản vá Ubuntu broadcast mọi waiter trên nhánh trên | Có | Không kích hoạt được (mục 6.5) |
| Waiter hết hạn hay bị cancel đã nhận signal, nên gửi signal thay thế | Không, signal thật được chuyển cho waiter khác | Không lab nào chạy vào (mục 6.2) |
| Waiter của G2 hủy chờ làm tràn kích thước nhóm, nên broadcast mọi waiter | Có | Không lab nào chạy vào (mục 6.2) |
| Signal của POSIX tới thread đang chờ | Không xảy ra trên glibc 2.35 | 0 lần trả về sau 2 × 2 × 1000 × 2 = 8000 `SIGUSR1` (2 hàm, 2 cách cài handler, 1000 lần, 2 lần chạy) và 1000 cặp `SIGSTOP`/`SIGCONT` (mục 7.1) |

</div>

Vòng `while` vì thế không phải để phòng một hiện tượng hiếm. Lý do chính là hai dòng đầu: thread được đánh thức không giữ mutex, nên giữa lúc được đánh thức và lúc kiểm vị từ, dữ liệu có thể đã đổi.

## 8. Chọn notify_one hay notify_all

`notify_one` chỉ đúng khi có đủ hai điều. Một là mọi waiter trên condvar chờ cùng một điều kiện. Hai là mỗi lần đổi dữ liệu chỉ cho đúng một waiter đi tiếp, như mỗi lần push cho một consumer lấy một phần tử. Thiếu điều thứ nhất thì `notify_one` có thể đánh thức một waiter mà điều kiện của nó vẫn sai. Waiter đó ngủ lại, còn waiter có điều kiện đúng thì không ai đánh thức.

Chương trình dưới đây dựng một cổng cho phép (admission gate) giống `TransferGate` của MDD ở mục 15.2. Cổng có một chỗ. Mỗi thread vào hàng với cặp (ưu tiên, số thứ tự), và cặp nhỏ nhất được vào trước. `enter()` chờ tới khi còn chỗ và cặp của mình nhỏ nhất. `leave()` trả chỗ, unlock, rồi notify. Mỗi vòng, main giữ chỗ. Thread L (ưu tiên 1) đến chờ trước. Chỉ khi main thấy L đã ngủ trong futex thì thread H (ưu tiên 0) mới được tạo, và cũng phải ngủ hẳn. Sau đó main gọi `leave()`. Ba biến thể khác nhau ở cách notify: `one` dùng `notify_one` trên condvar chung, `all` dùng `notify_all`, còn `own` cho mỗi waiter một condvar riêng và `leave()` đánh thức condvar của waiter đứng đầu. Mỗi biến thể chạy chi tiết một lần, rồi chạy thêm 5 lần chỉ in dòng tổng kết, và một script Python cộng các dòng đó:

<details>
<summary>Code (wrong_waiter.cpp)</summary>

```cpp
// Shows that notify_one can wake the wrong waiter when the waiters of one
// condition variable wait for different conditions: L (priority 1) gets the
// signal, sees that H (priority 0) is first and sleeps again; H never wakes.
// notify_all, or one condition variable per waiter, does not stall.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread wrong_waiter.cpp -o /tmp/wrong_waiter
//   /tmp/wrong_waiter one 20 && /tmp/wrong_waiter all 20 && /tmp/wrong_waiter own 20
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace std::chrono_literals;
using ticket_t = std::pair<int, long>;

struct waiter {
  waiter(const char* n, int p) : name(n), prio(p) {}
  const char* name;
  int prio;
  std::atomic<int> tid{0};
  std::atomic<int> evals{0};
  std::condition_variable cv;  // used by variant own only
};

using entry_t = std::pair<ticket_t, waiter*>;

struct gate {
  std::mutex m;
  std::condition_variable cv;  // shared by variants one and all
  int cap = 1;
  int in_use = 0;
  long next = 0;
  std::vector<entry_t> waiting;
  std::vector<std::string> events;
  std::string mode;
};

static std::condition_variable& cv_of(gate& g, waiter* w) {
  return g.mode == "own" ? w->cv : g.cv;
}

static void enter(gate& g, waiter* w) {
  std::unique_lock<std::mutex> lk(g.m);
  entry_t me{{w->prio, g.next++}, w};
  g.waiting.push_back(me);
  cv_of(g, w).wait(lk, [&] {
    w->evals++;
    return g.in_use < g.cap &&
           *std::min_element(g.waiting.begin(), g.waiting.end()) == me;
  });
  g.waiting.erase(std::find(g.waiting.begin(), g.waiting.end(), me));
  ++g.in_use;
  g.events.push_back(std::string(w->name) + " enters");
}

static void leave(gate& g, const char* name) {
  std::unique_lock<std::mutex> lk(g.m);
  --g.in_use;
  g.events.push_back(std::string(name) + " leaves");
  if (g.mode == "own") {
    // wake exactly the first waiter; notify under the lock because its
    // cv lives only as long as that waiter
    if (!g.waiting.empty())
      std::min_element(g.waiting.begin(), g.waiting.end())->second->cv.notify_one();
    return;
  }
  lk.unlock();
  if (g.mode == "all")
    g.cv.notify_all();
  else
    g.cv.notify_one();
}

// state, wchan and futex word of a thread, read from /proc
struct kstate {
  char state = '?';
  std::string wchan;
  std::string word;
};

static std::string slurp(const std::string& path) {
  std::ifstream f(path);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

static kstate probe(int tid, pthread_cond_t* c) {
  kstate k;
  std::string base = "/proc/self/task/" + std::to_string(tid) + "/";
  std::string st = slurp(base + "stat");
  size_t p = st.rfind(") ");
  if (p != std::string::npos) k.state = st[p + 2];
  k.wchan = slurp(base + "wchan");
  long nr = -1;
  unsigned long a0 = 0;
  std::string sc = slurp(base + "syscall");
  if (std::sscanf(sc.c_str(), "%ld %lx", &nr, &a0) != 2) nr = -1;
  uintptr_t s0 = reinterpret_cast<uintptr_t>(&c->__data.__g_signals[0]);
  if (nr != 202)
    k.word = "syscall " + std::to_string(nr);
  else if (a0 == s0 || a0 == s0 + 4)
    k.word = "g_signals[" + std::to_string((a0 - s0) / 4) + "]";
  else
    k.word = "other futex";
  return k;
}

static bool asleep(const kstate& k) {
  return k.state == 'S' && k.wchan == "futex_wait_queue" &&
         k.word.rfind("g_signals", 0) == 0;
}

static void wait_asleep(gate& g, waiter& w, bool show) {
  while (w.tid.load() == 0) std::this_thread::sleep_for(1ms);
  kstate k;
  do {
    std::this_thread::sleep_for(1ms);
    k = probe(w.tid.load(), cv_of(g, &w).native_handle());
  } while (!asleep(k));
  if (show)
    std::printf("  %s asleep: state %c wchan %s word %s\n", w.name, k.state,
                k.wchan.c_str(), k.word.c_str());
}

static std::string join(const std::vector<std::string>& v) {
  std::string s;
  for (size_t i = 0; i < v.size(); ++i) s += (i ? ", " : "") + v[i];
  return s;
}

int main(int argc, char** argv) {
  std::string mode = argc == 3 ? argv[1] : "";
  if (mode != "one" && mode != "all" && mode != "own") {
    std::fprintf(stderr, "usage: %s one|all|own rounds\n", argv[0]);
    return 2;
  }
  int rounds = std::atoi(argv[2]);
  int stalls = 0, l_first = 0, h_first = 0, rescued = 0;
  std::vector<std::pair<std::string, int>> orders;

  for (int r = 1; r <= rounds; ++r) {
    bool show = r == 1;
    gate g;
    g.mode = mode;
    waiter wm{"main", 0}, wl{"L", 1}, wh{"H", 0};
    std::atomic<int> done{0};
    auto body = [&](waiter* w) {
      w->tid = static_cast<int>(gettid());
      enter(g, w);
      leave(g, w->name);
      done++;
    };
    if (show) std::printf("variant %s, round 1:\n", mode.c_str());
    enter(g, &wm);
    std::thread tl(body, &wl);
    wait_asleep(g, wl, show);
    std::thread th(body, &wh);
    wait_asleep(g, wh, show);
    leave(g, "main");
    if (show) {
      std::string how = "notify_one";
      if (mode == "all")
        how = "notify_all";
      else if (mode == "own")
        how = "notify_one on the cv of the first waiter";
      std::printf("  main leaves -> %s\n", how.c_str());
    }

    auto until = std::chrono::steady_clock::now() + 1s;
    while (done.load() < 2 && std::chrono::steady_clock::now() < until)
      std::this_thread::sleep_for(1ms);
    bool stalled = done.load() < 2;
    if (stalled) {
      ++stalls;
      pthread_cond_t* c = g.cv.native_handle();
      kstate kl = probe(wl.tid, cv_of(g, &wl).native_handle());
      kstate kh = probe(wh.tid, cv_of(g, &wh).native_handle());
      int l_wake = wl.evals - 1, h_wake = wh.evals - 1;
      if (l_wake > 0 && h_wake == 0) ++l_first;
      if (h_wake > 0 && l_wake == 0) ++h_first;
      if (show) {
        std::lock_guard<std::mutex> lk(g.m);
        std::printf("  stall after 1 s: done %d, in_use %d, waiting", done.load(),
                    g.in_use);
        for (auto& e : g.waiting)
          std::printf(" (%d,%ld)", e.first.first, e.first.second);
        std::printf("\n");
        std::printf("  L: state %c wchan %s word %s wakeups %d\n", kl.state,
                    kl.wchan.c_str(), kl.word.c_str(), l_wake);
        std::printf("  H: state %c wchan %s word %s wakeups %d\n", kh.state,
                    kh.wchan.c_str(), kh.word.c_str(), h_wake);
        std::printf("  cv: wseq %llu g1_start %llu g_size [%u %u] g_signals [%u %u]\n",
                    c->__data.__wseq.__value64, c->__data.__g1_start.__value64,
                    c->__data.__g_size[0], c->__data.__g_size[1],
                    c->__data.__g_signals[0], c->__data.__g_signals[1]);
        std::printf("  rescue -> notify_all\n");
      }
      {
        std::lock_guard<std::mutex> lk(g.m);
        wl.cv.notify_all();
        wh.cv.notify_all();
      }
      g.cv.notify_all();
    }
    tl.join();
    th.join();
    if (stalled) ++rescued;
    std::string order = join(g.events);
    if (show) std::printf("  events: %s\n", order.c_str());
    if (show) std::printf("  wakeups in total: L %d, H %d\n",
                          wl.evals - 1, wh.evals - 1);
    std::string key = order + " | L wakeups " + std::to_string(wl.evals - 1) +
                      ", H wakeups " + std::to_string(wh.evals - 1);
    auto it = std::find_if(orders.begin(), orders.end(),
                           [&](auto& o) { return o.first == key; });
    if (it == orders.end())
      orders.push_back({key, 1});
    else
      it->second++;
  }
  std::printf("variant %s: rounds %d, stalls %d (only L woken %d, only H woken %d), "
              "rescued %d\n",
              mode.c_str(), rounds, stalls, l_first, h_first, rescued);
  for (auto& o : orders) std::printf("  %2d x %s\n", o.second, o.first.c_str());
  return 0;
}
```

</details>

<details>
<summary>Code (sum_ww.py)</summary>

```python
# Sums the summary lines of several wrong_waiter runs: rounds and stalls
# per variant, and for variant all the rounds in which L woke only once.
#   python3 sum_ww.py run1.txt runs.txt
import re
import sys

runs = {}
for path in sys.argv[1:]:
    for line in open(path):
        m = re.search(r"variant (\w+): rounds (\d+), stalls (\d+)", line)
        if m:
            cur = {"rounds": int(m[2]), "stalls": int(m[3]), "l_once": 0}
            runs.setdefault(m[1], []).append(cur)
            continue
        m = re.match(r" +(\d+) x .*\| L wakeups 1,", line)
        if m:
            cur["l_once"] += int(m[1])

for v, rs in runs.items():
    print(f"{v}: runs {len(rs)}, rounds {sum(r['rounds'] for r in rs)}, "
          f"stalls {sum(r['stalls'] for r in rs)}")
once = [r["l_once"] for r in runs["all"]]
print(f"all: rounds with L wakeups 1 per run: {' '.join(map(str, once))}, "
      f"min-max {min(once)}-{max(once)}")
```

</details>

<details>
<summary>Output</summary>

```bash
uname -r; ldd --version | head -1
# -> 6.8.0-40-generic
# -> ldd (Ubuntu GLIBC 2.35-0ubuntu3.19) 2.35
cut -d' ' -f1-3 /proc/loadavg
# -> 2.95 2.73 2.58
g++ -std=c++17 -O2 -Wall -Wextra -pthread wrong_waiter.cpp -o /tmp/wrong_waiter
{ /tmp/wrong_waiter one 20 && /tmp/wrong_waiter all 20 && /tmp/wrong_waiter own 20; } | tee run1.txt
# -> variant one, round 1:
# ->   L asleep: state S wchan futex_wait_queue word g_signals[0]
# ->   H asleep: state S wchan futex_wait_queue word g_signals[0]
# ->   main leaves -> notify_one
# ->   stall after 1 s: done 0, in_use 0, waiting (1,1) (0,2)
# ->   L: state S wchan futex_wait_queue word g_signals[1] wakeups 1
# ->   H: state S wchan futex_wait_queue word g_signals[0] wakeups 0
# ->   cv: wseq 7 g1_start 1 g_size [1 0] g_signals [0 0]
# ->   rescue -> notify_all
# ->   events: main enters, main leaves, H enters, H leaves, L enters, L leaves
# ->   wakeups in total: L 2, H 1
# -> variant one: rounds 20, stalls 20 (only L woken 20, only H woken 0), rescued 20
# ->   20 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 2, H wakeups 1
# -> variant all, round 1:
# ->   L asleep: state S wchan futex_wait_queue word g_signals[0]
# ->   H asleep: state S wchan futex_wait_queue word g_signals[0]
# ->   main leaves -> notify_all
# ->   events: main enters, main leaves, H enters, H leaves, L enters, L leaves
# ->   wakeups in total: L 2, H 1
# -> variant all: rounds 20, stalls 0 (only L woken 0, only H woken 0), rescued 0
# ->   16 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 2, H wakeups 1
# ->    4 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 1, H wakeups 1
# -> variant own, round 1:
# ->   L asleep: state S wchan futex_wait_queue word g_signals[0]
# ->   H asleep: state S wchan futex_wait_queue word g_signals[0]
# ->   main leaves -> notify_one on the cv of the first waiter
# ->   events: main enters, main leaves, H enters, H leaves, L enters, L leaves
# ->   wakeups in total: L 1, H 1
# -> variant own: rounds 20, stalls 0 (only L woken 0, only H woken 0), rescued 0
# ->   20 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 1, H wakeups 1
for v in one all own; do for i in 2 3 4 5 6; do echo -n "run $i: "; /tmp/wrong_waiter $v 20 | grep -E '^variant [a-z]+:|^ +[0-9]+ x '; done; done | tee runs.txt
# -> run 2: variant one: rounds 20, stalls 20 (only L woken 20, only H woken 0), rescued 20
# ->   20 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 2, H wakeups 1
# -> run 3: variant one: rounds 20, stalls 20 (only L woken 20, only H woken 0), rescued 20
# ->   20 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 2, H wakeups 1
# -> run 4: variant one: rounds 20, stalls 20 (only L woken 20, only H woken 0), rescued 20
# ->   20 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 2, H wakeups 1
# -> run 5: variant one: rounds 20, stalls 20 (only L woken 20, only H woken 0), rescued 20
# ->   20 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 2, H wakeups 1
# -> run 6: variant one: rounds 20, stalls 20 (only L woken 20, only H woken 0), rescued 20
# ->   20 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 2, H wakeups 1
# -> run 2: variant all: rounds 20, stalls 0 (only L woken 0, only H woken 0), rescued 0
# ->   16 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 2, H wakeups 1
# ->    4 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 1, H wakeups 1
# -> run 3: variant all: rounds 20, stalls 0 (only L woken 0, only H woken 0), rescued 0
# ->    4 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 1, H wakeups 1
# ->   16 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 2, H wakeups 1
# -> run 4: variant all: rounds 20, stalls 0 (only L woken 0, only H woken 0), rescued 0
# ->   18 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 2, H wakeups 1
# ->    2 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 1, H wakeups 1
# -> run 5: variant all: rounds 20, stalls 0 (only L woken 0, only H woken 0), rescued 0
# ->    9 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 1, H wakeups 1
# ->   11 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 2, H wakeups 1
# -> run 6: variant all: rounds 20, stalls 0 (only L woken 0, only H woken 0), rescued 0
# ->    3 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 1, H wakeups 1
# ->   17 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 2, H wakeups 1
# -> run 2: variant own: rounds 20, stalls 0 (only L woken 0, only H woken 0), rescued 0
# ->   20 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 1, H wakeups 1
# -> run 3: variant own: rounds 20, stalls 0 (only L woken 0, only H woken 0), rescued 0
# ->   20 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 1, H wakeups 1
# -> run 4: variant own: rounds 20, stalls 0 (only L woken 0, only H woken 0), rescued 0
# ->   20 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 1, H wakeups 1
# -> run 5: variant own: rounds 20, stalls 0 (only L woken 0, only H woken 0), rescued 0
# ->   20 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 1, H wakeups 1
# -> run 6: variant own: rounds 20, stalls 0 (only L woken 0, only H woken 0), rescued 0
# ->   20 x main enters, main leaves, H enters, H leaves, L enters, L leaves | L wakeups 1, H wakeups 1
python3 sum_ww.py run1.txt runs.txt
# -> one: runs 6, rounds 120, stalls 120
# -> all: runs 6, rounds 120, stalls 0
# -> own: runs 6, rounds 120, stalls 0
# -> all: rounds with L wakeups 1 per run: 4 4 4 2 9 3, min-max 2-9
```

</details>

Với `one`, cả 20 vòng của lần chạy chi tiết đều kẹt. Script tổng hợp cộng lần chạy đó với 5 lần chạy thêm, mỗi biến thể 120 vòng: `one` kẹt cả 120 vòng, `all` và `own` không kẹt vòng nào. Diễn biến của một vòng kẹt:

1. L và H cùng ngủ trên `__g_signals[0]`. `notify_one` của main đổi nhóm, nên cả hai thuộc G1, rồi futex wake một thread.
2. Kernel chọn L. Hai thread đều là thread thường, cùng mức ưu tiên trong hàng chờ futex, và hàng chờ giữ thứ tự vào trước ra trước giữa các thread cùng mức ([`core.c`, dòng 556-573](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/core.c#L556-L573)). L vào hàng trước. Ưu tiên trong chương trình không có nghĩa gì với kernel.
3. L lấy signal, lock lại mutex, thấy cặp của H nhỏ hơn, và chờ lại. Lần chờ mới cho L vị trí trong G2 mới, nên dòng `L:` in `g_signals[1]` và `wakeups 1`.
4. H vẫn ngủ trong G1 với `wakeups 0`. Dòng `cv:` cho thấy `__g_size[0] = 1`: G1 còn nợ H một signal, nhưng `__g_signals` là `[0 0]`, không còn signal nào. Chỉ L hay H mới gọi `leave()` tiếp, nên trạng thái này là vĩnh viễn. Chương trình phát hiện sau 1 s rồi gỡ bằng `notify_all`.

Với `all`, cả L và H đều thức. H vào trước. Ở lần chạy chi tiết, L thức hai lần ở 16 vòng và một lần ở 4 vòng. Nếu L kiểm vị từ trước khi H vào cổng, hay khi H còn giữ chỗ, vị từ của L còn sai và L chờ thêm một lượt. L chỉ thức một lần khi H đã vào và rời cổng trước lần kiểm đầu của L. Qua sáu lần chạy, số vòng L chỉ thức một lần là 4, 4, 4, 2, 9, 3 trong 20 vòng (dòng cuối Output), tùy thread nào lock lại mutex trước. Với `own`, mỗi thread thức đúng một lần. `leave()` gọi notify trên condvar của waiter đầu hàng khi còn giữ mutex, vì condvar đó chỉ sống bằng thời gian chờ của waiter.

Phần 2 của lab bỏ cách sắp đặt cố ý ở trên. Mỗi vòng có 4-8 thread với ưu tiên ngẫu nhiên từ 0 tới 3, đến sau một khoảng ngẫu nhiên từ 0 tới 2000 µs, và giữ chỗ 50 µs. Sau 200 ms mà vòng chưa xong, main kiểm mọi thread còn lại đều đang ngủ trong futex của condvar thì mới tính là kẹt, rồi gỡ bằng `notify_all`. Đối số thứ ba là seed của bộ sinh số ngẫu nhiên. Một script Python tổng hợp các lần chạy:

<details>
<summary>Code (random_waiters.cpp)</summary>

```cpp
// Runs many rounds of 4-8 waiters with random priorities and random arrival
// times through a 1-slot gate and counts stalls for notify_one and notify_all.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread random_waiters.cpp -o /tmp/random_waiters
//   /tmp/random_waiters one 1000 1 && /tmp/random_waiters all 1000 1
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace std::chrono_literals;
using ticket_t = std::pair<int, long>;

struct gate {
  std::mutex m;
  std::condition_variable cv;
  int cap = 1;
  int in_use = 0;
  long next = 0;
  std::vector<ticket_t> waiting;
  bool all = false;
};

struct worker {
  int prio = 0;
  int arrive_us = 0;
  std::atomic<int> tid{0};
  std::atomic<int> evals{0};
  std::atomic<bool> waited{false};
  std::atomic<bool> done{false};
};

static void enter(gate& g, worker& w) {
  std::unique_lock<std::mutex> lk(g.m);
  ticket_t me{w.prio, g.next++};
  g.waiting.push_back(me);
  g.cv.wait(lk, [&] {
    bool ok = g.in_use < g.cap &&
              *std::min_element(g.waiting.begin(), g.waiting.end()) == me;
    if (w.evals++ == 0 && !ok) w.waited = true;
    return ok;
  });
  g.waiting.erase(std::find(g.waiting.begin(), g.waiting.end(), me));
  ++g.in_use;
}

static void leave(gate& g) {
  std::unique_lock<std::mutex> lk(g.m);
  --g.in_use;
  lk.unlock();
  if (g.all)
    g.cv.notify_all();
  else
    g.cv.notify_one();
}

static std::string slurp(const std::string& path) {
  std::ifstream f(path);
  std::stringstream ss;
  ss << f.rdbuf();
  return ss.str();
}

// true if the thread sleeps in futex_wait on one of the cv's g_signals words
static bool asleep_on_cv(int tid, pthread_cond_t* c) {
  std::string base = "/proc/self/task/" + std::to_string(tid) + "/";
  std::string st = slurp(base + "stat");
  size_t p = st.rfind(") ");
  if (p == std::string::npos || st[p + 2] != 'S') return false;
  long nr = -1;
  unsigned long a0 = 0;
  if (std::sscanf(slurp(base + "syscall").c_str(), "%ld %lx", &nr, &a0) != 2)
    return false;
  unsigned long s0 = reinterpret_cast<unsigned long>(&c->__data.__g_signals[0]);
  return nr == 202 && (a0 == s0 || a0 == s0 + 4);
}

int main(int argc, char** argv) {
  if (argc != 4 || (std::strcmp(argv[1], "one") && std::strcmp(argv[1], "all"))) {
    std::fprintf(stderr, "usage: %s one|all rounds seed\n", argv[0]);
    return 2;
  }
  bool all = std::strcmp(argv[1], "all") == 0;
  int rounds = std::atoi(argv[2]);
  std::mt19937 rng(static_cast<unsigned>(std::atoi(argv[3])));
  int stalls = 0, slow = 0, threads = 0, waited = 0, stuck = 0, bad_rounds = 0;
  long wakeups = 0, wasted = 0;

  for (int r = 0; r < rounds; ++r) {
    gate g;
    g.all = all;
    int n = std::uniform_int_distribution<int>(4, 8)(rng);
    std::vector<std::unique_ptr<worker>> ws;
    for (int i = 0; i < n; ++i) {
      ws.push_back(std::make_unique<worker>());
      ws.back()->prio = std::uniform_int_distribution<int>(0, 3)(rng);
      ws.back()->arrive_us = std::uniform_int_distribution<int>(0, 2000)(rng);
    }
    std::vector<std::thread> ts;
    for (auto& up : ws) {
      worker* w = up.get();
      ts.emplace_back([&g, w] {
        w->tid = static_cast<int>(gettid());
        std::this_thread::sleep_for(std::chrono::microseconds(w->arrive_us));
        enter(g, *w);
        std::this_thread::sleep_for(50us);
        leave(g);
        w->done = true;
      });
    }
    auto count_done = [&] {
      int d = 0;
      for (auto& w : ws) d += w->done;
      return d;
    };
    bool hit = false;
    while (count_done() < n) {
      auto until = std::chrono::steady_clock::now() + 200ms;
      while (count_done() < n && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(1ms);
      int left = n - count_done();
      if (left == 0) break;
      bool all_asleep = true;
      for (auto& w : ws)
        if (!w->done && !asleep_on_cv(w->tid, g.cv.native_handle()))
          all_asleep = false;
      if (all_asleep) {
        ++stalls;
        stuck += left;
      } else {
        ++slow;
      }
      hit = true;
      { std::lock_guard<std::mutex> lk(g.m); }
      g.cv.notify_all();
    }
    bad_rounds += hit;
    for (auto& t : ts) t.join();
    if (!hit) {
      for (auto& w : ws) {
        int k = w->evals - 1;
        wakeups += k;
        wasted += k - (w->waited ? 1 : 0);
        waited += w->waited;
      }
      threads += n;
    }
  }
  std::printf("variant %s: rounds %d, rounds with a stall %d, stalls %d "
              "(threads stuck %d), slow %d\n",
              argv[1], rounds, bad_rounds, stalls, stuck, slow);
  std::printf("  rounds without a stall: threads %d, waited %d, wakeups %ld, wasted %ld\n",
              threads, waited, wakeups, wasted);
  return 0;
}
```

</details>

<details>
<summary>Code (sum_rw.py)</summary>

```python
# Median and min-max over the random_waiters runs of each variant.
#   python3 sum_rw.py rw.txt
import re
import statistics
import sys

runs = {}
for line in open(sys.argv[1]):
    m = re.search(r"variant (\w+): rounds (\d+), rounds with a stall (\d+), "
                  r"stalls (\d+)", line)
    if m:
        cur = {"rounds": int(m[2]), "bad": int(m[3]), "stalls": int(m[4])}
        runs.setdefault(m[1], []).append(cur)
        continue
    m = re.search(r"wakeups (\d+), wasted (\d+)", line)
    if m:
        cur["wakeups"] = int(m[1])
        cur["wasted"] = int(m[2])


def show(label, xs, unit=""):
    f = ".1f" if unit else "g"
    print(f"  {label}: median {statistics.median(xs):{f}}{unit} "
          f"(min-max {min(xs):{f}}-{max(xs):{f}}{unit})")


for v, rs in runs.items():
    print(f"{v}: {len(rs)} runs of {rs[0]['rounds']} rounds")
    show("rounds with a stall", [r["bad"] for r in rs])
    show("stalls", [r["stalls"] for r in rs])
    show("wasted wakeups, rounds without a stall", [r["wasted"] for r in rs])
    show("wakeups, rounds without a stall", [r["wakeups"] for r in rs])
    show("wasted share of those wakeups",
         [round(100 * r["wasted"] / r["wakeups"], 1) for r in rs], "%")
    show("share of rounds with a stall",
         [round(100 * r["bad"] / r["rounds"], 1) for r in rs], "%")
```

</details>

<details>
<summary>Output</summary>

```bash
cut -d' ' -f1-3 /proc/loadavg
# -> 2.74 2.51 2.53
g++ -std=c++17 -O2 -Wall -Wextra -pthread random_waiters.cpp -o /tmp/random_waiters
for s in 1 2 3 4 5 1 1; do echo -n "seed $s: "; /tmp/random_waiters one 1000 $s; done | tee rw.txt
# -> seed 1: variant one: rounds 1000, rounds with a stall 69, stalls 112 (threads stuck 403), slow 0
# ->   rounds without a stall: threads 5543, waited 1363, wakeups 1392, wasted 29
# -> seed 2: variant one: rounds 1000, rounds with a stall 81, stalls 132 (threads stuck 461), slow 0
# ->   rounds without a stall: threads 5426, waited 1308, wakeups 1350, wasted 42
# -> seed 3: variant one: rounds 1000, rounds with a stall 75, stalls 122 (threads stuck 396), slow 0
# ->   rounds without a stall: threads 5515, waited 1411, wakeups 1449, wasted 38
# -> seed 4: variant one: rounds 1000, rounds with a stall 72, stalls 121 (threads stuck 419), slow 0
# ->   rounds without a stall: threads 5532, waited 1388, wakeups 1418, wasted 30
# -> seed 5: variant one: rounds 1000, rounds with a stall 87, stalls 155 (threads stuck 534), slow 0
# ->   rounds without a stall: threads 5369, waited 1351, wakeups 1390, wasted 39
# -> seed 1: variant one: rounds 1000, rounds with a stall 68, stalls 114 (threads stuck 388), slow 0
# ->   rounds without a stall: threads 5556, waited 1356, wakeups 1384, wasted 28
# -> seed 1: variant one: rounds 1000, rounds with a stall 82, stalls 134 (threads stuck 436), slow 0
# ->   rounds without a stall: threads 5458, waited 1306, wakeups 1330, wasted 24
for s in 1 2 3 4 5 1 1; do echo -n "seed $s: "; /tmp/random_waiters all 1000 $s; done | tee -a rw.txt
# -> seed 1: variant all: rounds 1000, rounds with a stall 0, stalls 0 (threads stuck 0), slow 0
# ->   rounds without a stall: threads 6036, waited 1550, wakeups 1810, wasted 260
# -> seed 2: variant all: rounds 1000, rounds with a stall 0, stalls 0 (threads stuck 0), slow 0
# ->   rounds without a stall: threads 5985, waited 1561, wakeups 1830, wasted 269
# -> seed 3: variant all: rounds 1000, rounds with a stall 0, stalls 0 (threads stuck 0), slow 0
# ->   rounds without a stall: threads 6018, waited 1625, wakeups 1891, wasted 266
# -> seed 4: variant all: rounds 1000, rounds with a stall 0, stalls 0 (threads stuck 0), slow 0
# ->   rounds without a stall: threads 6034, waited 1556, wakeups 1826, wasted 270
# -> seed 5: variant all: rounds 1000, rounds with a stall 0, stalls 0 (threads stuck 0), slow 0
# ->   rounds without a stall: threads 5977, waited 1601, wakeups 1882, wasted 281
# -> seed 1: variant all: rounds 1000, rounds with a stall 0, stalls 0 (threads stuck 0), slow 0
# ->   rounds without a stall: threads 6036, waited 1536, wakeups 1794, wasted 258
# -> seed 1: variant all: rounds 1000, rounds with a stall 0, stalls 0 (threads stuck 0), slow 0
# ->   rounds without a stall: threads 6036, waited 1541, wakeups 1783, wasted 242
python3 sum_rw.py rw.txt
# -> one: 7 runs of 1000 rounds
# ->   rounds with a stall: median 75 (min-max 68-87)
# ->   stalls: median 122 (min-max 112-155)
# ->   wasted wakeups, rounds without a stall: median 30 (min-max 24-42)
# ->   wakeups, rounds without a stall: median 1390 (min-max 1330-1449)
# ->   wasted share of those wakeups: median 2.1% (min-max 1.8-3.1%)
# ->   share of rounds with a stall: median 7.5% (min-max 6.8-8.7%)
# -> all: 7 runs of 1000 rounds
# ->   rounds with a stall: median 0 (min-max 0-0)
# ->   stalls: median 0 (min-max 0-0)
# ->   wasted wakeups, rounds without a stall: median 266 (min-max 242-281)
# ->   wakeups, rounds without a stall: median 1826 (min-max 1783-1891)
# ->   wasted share of those wakeups: median 14.4% (min-max 13.6-14.9%)
# ->   share of rounds with a stall: median 0.0% (min-max 0.0-0.0%)
```

</details>

Chương trình được chạy 7 lần mỗi biến thể, mỗi lần 1000 vòng: seed 1 tới 5, cộng thêm hai lần seed 1. Cùng seed cho cùng tải, nhưng thứ tự vào hàng futex vẫn khác nhau giữa các lần. Script tổng hợp in trung vị và min-max của 7 lần:

<div align="center">

| Chỉ số trên 1000 vòng | `notify_one`, trung vị (min-max) | `notify_all`, trung vị (min-max) |
|:---|---:|---:|
| Số vòng có kẹt | 75 (68-87) | 0 |
| Số lần kẹt | 122 (112-155) | 0 |
| Lần thức thừa, trong các vòng không kẹt | 30 (24-42) | 266 (242-281) |
| Lần thức, trong các vòng không kẹt | 1390 (1330-1449) | 1826 (1783-1891) |
| Tỉ lệ lần thức thừa, tính từng lần chạy | 2.1% (1.8-3.1%) | 14.4% (13.6-14.9%) |
| Tỉ lệ vòng có kẹt | 7.5% (6.8-8.7%) | 0 |

</div>

Một vòng có thể kẹt nhiều lần, vì sau mỗi lần gỡ, các lần `leave()` sau vẫn dùng `notify_one`. Lần thức thừa chiếm khoảng 2% số lần thức của `notify_one`, so với khoảng 14% của `notify_all`. Đó là cái giá của `notify_all`: mọi waiter thức, và tất cả trừ nhiều nhất một waiter lại ngủ tiếp. Nhưng `notify_one` ở đây không chỉ rẻ hơn mà còn sai: 6.8-8.7% số vòng bị kẹt.

Quy tắc rút ra:

- **`notify_one`** khi mọi waiter chờ cùng một điều kiện và mỗi lần đổi chỉ cho một waiter đi tiếp. Hàng đợi với một condvar "có phần tử" là ví dụ điển hình.
- **`notify_all`** khi các waiter trên cùng condvar chờ các điều kiện khác nhau, hay khi một lần đổi có thể cho nhiều waiter đi tiếp: đóng hàng đợi, bật cờ dừng, trả một lượng tài nguyên lớn. Lampson và Redell gọi condvar dùng chung kiểu này là covering condition. OSTEP lấy ví dụ một bộ cấp phát bộ nhớ: thread `free` không biết thread nào đang chờ đúng số byte vừa trả, nên đánh thức tất cả ([OSTEP chương 30, mục 30.3](https://pages.cs.wisc.edu/~remzi/OSTEP/threads-cv.pdf)).
- **Tách condvar** khi muốn tránh cả hai cái giá trên. Mỗi điều kiện một condvar, như `not_full` và `not_empty` ở mục 3 của [producer-consumer.md](../producer-consumer/producer-consumer.md). Hoặc mỗi waiter một condvar, như hàng đợi writer của LevelDB ở mục 3.1 của [lsm.md](../../database/leveldb/lsm/lsm.md): notifier biết chính xác cần đánh thức ai.

## 9. Chờ có hạn

Lần chờ có hạn kết thúc khi có notify, khi thức giả, hoặc khi tới hạn chót. Mục này trả lời ba câu hỏi: hạn chót đo bằng đồng hồ nào, thread thức muộn bao lâu sau hạn chót, và chuyện gì xảy ra khi giờ hệ thống bị chỉnh.

### 9.1. Đồng hồ của hạn chót

Chương trình dưới đây gọi sáu lần chờ có hạn 20 ms. Không ai notify, nên lần nào cũng hết hạn. Bốn lần đầu dùng `std::condition_variable`: `wait_for`, `wait_until` theo `steady_clock`, theo `system_clock`, và theo `my_clock`. `my_clock` là một clock tự định nghĩa, cùng nhịp với `steady_clock` nhưng khác kiểu. Hai lần sau gọi `pthread_cond_timedwait`, một trên condvar mặc định và một trên condvar đặt `CLOCK_MONOTONIC` bằng `pthread_condattr_setclock`. Trước mỗi lần chờ, chương trình ghi một dòng đánh dấu M1-M6 kèm giờ hiện tại bằng `write(2)`, để ghép với dòng strace ngay sau nó:

<details>
<summary>Code</summary>

```cpp
// timed_ops.cpp: which futex operation and timeout each timed wait uses.
// Nobody notifies, so every wait ends by timeout. A marker line is written
// with write(2) right before each wait so strace lines can be matched.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread timed_ops.cpp -o /tmp/timed_ops
//   strace -f -e trace=futex,write -s 80 -o /tmp/timed_ops.trace /tmp/timed_ops 2>/dev/null
//   cat /tmp/timed_ops.trace
#include <chrono>
#include <cerrno>
#include <condition_variable>
#include <cstdio>
#include <ctime>
#include <mutex>
#include <pthread.h>
#include <unistd.h>

using namespace std::chrono;

// A user-defined clock: same ticks as steady_clock, but a different type.
struct my_clock {
  using duration = steady_clock::duration;
  using rep = duration::rep;
  using period = duration::period;
  using time_point = std::chrono::time_point<my_clock>;
  static constexpr bool is_steady = true;
  static time_point now() {
    return time_point(steady_clock::now().time_since_epoch());
  }
};

static void say(const char* line) {
  char buf[128];
  int n = snprintf(buf, sizeof buf, "%s\n", line);
  ssize_t r = write(2, buf, n);
  (void)r;
}

static void mark(const char* what, clockid_t id) {
  timespec now;
  clock_gettime(id, &now);
  char buf[128];
  snprintf(buf, sizeof buf, "%s now=%ld.%09ld", what, (long)now.tv_sec,
           now.tv_nsec);
  say(buf);
}

static const char* name(std::cv_status s) {
  return s == std::cv_status::timeout ? "timeout" : "no_timeout";
}

static timespec plus_20ms(clockid_t id) {
  timespec t;
  clock_gettime(id, &t);
  t.tv_nsec += 20000000;
  if (t.tv_nsec >= 1000000000) {
    t.tv_nsec -= 1000000000;
    t.tv_sec += 1;
  }
  return t;
}

int main() {
  std::mutex m;
  std::condition_variable cv;
  std::unique_lock<std::mutex> lk(m);
  pthread_mutex_t pm = PTHREAD_MUTEX_INITIALIZER;
  pthread_cond_t c_rt = PTHREAD_COND_INITIALIZER;
  pthread_cond_t c_mono;
  char buf[128];
  snprintf(buf, sizeof buf, "cv at %p, c_rt at %p, c_mono at %p",
           (void*)cv.native_handle(), (void*)&c_rt, (void*)&c_mono);
  say(buf);

  mark("M1 wait_for(20ms) steady", CLOCK_MONOTONIC);
  say(name(cv.wait_for(lk, milliseconds(20))));

  mark("M2 wait_until(steady+20ms) steady", CLOCK_MONOTONIC);
  say(name(cv.wait_until(lk, steady_clock::now() + milliseconds(20))));

  mark("M3 wait_until(system+20ms) realtime", CLOCK_REALTIME);
  say(name(cv.wait_until(lk, system_clock::now() + milliseconds(20))));

  mark("M4 wait_until(my_clock+20ms) steady", CLOCK_MONOTONIC);
  say(name(cv.wait_until(lk, my_clock::now() + milliseconds(20))));

  pthread_condattr_t attr;
  pthread_condattr_init(&attr);
  pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
  pthread_cond_init(&c_mono, &attr);
  pthread_mutex_lock(&pm);

  mark("M5 pthread_cond_timedwait default realtime", CLOCK_REALTIME);
  timespec t1 = plus_20ms(CLOCK_REALTIME);
  int e1 = pthread_cond_timedwait(&c_rt, &pm, &t1);
  say(e1 == ETIMEDOUT ? "ETIMEDOUT" : "other");

  mark("M6 pthread_cond_timedwait setclock(MONOTONIC) steady", CLOCK_MONOTONIC);
  timespec t2 = plus_20ms(CLOCK_MONOTONIC);
  int e2 = pthread_cond_timedwait(&c_mono, &pm, &t2);
  say(e2 == ETIMEDOUT ? "ETIMEDOUT" : "other");

  pthread_mutex_unlock(&pm);
  pthread_cond_destroy(&c_mono);
  pthread_condattr_destroy(&attr);
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread timed_ops.cpp -o /tmp/timed_ops
strace -f -e trace=futex,write -s 80 -o /tmp/timed_ops.trace /tmp/timed_ops 2>/dev/null
cat /tmp/timed_ops.trace
# -> 222828 write(2, "cv at 0x7ffd03b4fda0, c_rt at 0x7ffd03b4fdd0, c_mono at 0x7ffd03b4fe00\n", 71) = 71
# -> 222828 write(2, "M1 wait_for(20ms) steady now=3831.168638147\n", 44) = 44
# -> 222828 futex(0x7ffd03b4fdc8, FUTEX_WAIT_BITSET_PRIVATE, 0, {tv_sec=3831, tv_nsec=188661485}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> 222828 write(2, "timeout\n", 8)         = 8
# -> 222828 write(2, "M2 wait_until(steady+20ms) steady now=3831.188923722\n", 53) = 53
# -> 222828 futex(0x7ffd03b4fdc8, FUTEX_WAIT_BITSET_PRIVATE, 0, {tv_sec=3831, tv_nsec=208963305}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> 222828 write(2, "timeout\n", 8)         = 8
# -> 222828 write(2, "M3 wait_until(system+20ms) realtime now=1797861217.620735476\n", 61) = 61
# -> 222828 futex(0x7ffd03b4fdc8, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, {tv_sec=1797861217, tv_nsec=640771088}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> 222828 write(2, "timeout\n", 8)         = 8
# -> 222828 write(2, "M4 wait_until(my_clock+20ms) steady now=3831.229430532\n", 55) = 55
# -> 222828 futex(0x7ffd03b4fdc8, FUTEX_WAIT_BITSET_PRIVATE, 0, {tv_sec=3831, tv_nsec=249482123}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> 222828 write(2, "timeout\n", 8)         = 8
# -> 222828 write(2, "M5 pthread_cond_timedwait default realtime now=1797861217.661363330\n", 68) = 68
# -> 222828 futex(0x7ffd03b4fdf8, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, {tv_sec=1797861217, tv_nsec=681418519}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> 222828 write(2, "ETIMEDOUT\n", 10)      = 10
# -> 222828 write(2, "M6 pthread_cond_timedwait setclock(MONOTONIC) steady now=3831.270048474\n", 72) = 72
# -> 222828 futex(0x7ffd03b4fe28, FUTEX_WAIT_BITSET_PRIVATE, 0, {tv_sec=3831, tv_nsec=290090091}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> 222828 write(2, "ETIMEDOUT\n", 10)      = 10
# -> 222828 +++ exited with 0 +++
```

</details>

Mỗi lần chờ là đúng một lời gọi futex `FUTEX_WAIT_BITSET` với hạn chót tuyệt đối, kể cả `wait_for`. Các lần chờ chỉ khác nhau ở cờ `FUTEX_CLOCK_REALTIME`:

<div align="center">

| Dòng | Lời gọi | Cờ `FUTEX_CLOCK_REALTIME` | `tv_sec` của hạn chót | Clock trong kernel |
|:---|:---|:---:|---:|:---|
| M1 | `wait_for(lk, 20ms)` | Không | 3831 | `CLOCK_MONOTONIC` |
| M2 | `wait_until(lk, steady_clock::now() + 20ms)` | Không | 3831 | `CLOCK_MONOTONIC` |
| M3 | `wait_until(lk, system_clock::now() + 20ms)` | Có | 1797861217 | `CLOCK_REALTIME` |
| M4 | `wait_until(lk, my_clock::now() + 20ms)` | Không | 3831 | `CLOCK_MONOTONIC` |
| M5 | `pthread_cond_timedwait`, condvar mặc định | Có | 1797861217 | `CLOCK_REALTIME` |
| M6 | `pthread_cond_timedwait`, condvar đặt `CLOCK_MONOTONIC` | Không | 3831 | `CLOCK_MONOTONIC` |

</div>

Giá trị 3831 là số giây từ lúc máy khởi động, tức `CLOCK_MONOTONIC`. Giá trị 1797861217 là giờ Unix, tức `CLOCK_REALTIME`. Hạn chót trong futex trừ đi giờ in ở dòng đánh dấu ra 20.023-20.055 ms: 20 ms, cộng thời gian của một lời gọi `write` đang bị strace theo dõi. Futex word là `cv + 0x28`, tức `__g_signals[0]` theo bố cục ở mục 6.1.

Clock được chọn qua ba tầng:

- **libstdc++ đổi mọi lần chờ thành hạn chót tuyệt đối.** `wait_for(lk, d)` tính `steady_clock::now() + d` rồi gọi `wait_until` ([`condition_variable`, dòng 157-166](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L157-L166)), nên M1 giống hệt M2. Theo bảng ở mục 3.1, hạn chót `steady_clock` đi qua `pthread_cond_clockwait` với `CLOCK_MONOTONIC`, còn `system_clock` đi qua `pthread_cond_timedwait`. Condvar bên trong `std::condition_variable` luôn dùng clock mặc định là `CLOCK_REALTIME`.
- **Clock khác được đổi sang `steady_clock` một lần, lúc vào hàm.** libstdc++ đọc `my_clock::now()` và `steady_clock::now()`, rồi chờ tới `steady_clock` cộng khoảng cách còn lại ([dòng 120-143](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L120-L143)). Vì thế M4 ra `CLOCK_MONOTONIC`. Một clock tự định nghĩa bọc `system_clock` cũng bị đổi như vậy, nên không đi theo lần chỉnh giờ xảy ra sau đó.
- **glibc lấy clock từ đối số hoặc từ condvar.** `pthread_cond_clockwait` nhận clock trong đối số, và chỉ chấp nhận `CLOCK_REALTIME` hay `CLOCK_MONOTONIC` ([`pthread_cond_wait.c`, dòng 679-680](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L679-L680)). `pthread_cond_timedwait` đọc bit clock mà `pthread_condattr_setclock` đã ghi vào `__wrefs` lúc khởi tạo ([dòng 640-642](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c#L640-L642)). Hàm chờ chung đặt cờ `FUTEX_CLOCK_REALTIME` khi clock là `CLOCK_REALTIME` ([`futex-internal.c`, dòng 83-84](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/futex-internal.c#L83-L84)).

Ở tầng cuối, kernel dùng cờ này để chọn gốc thời gian cho hrtimer của lần chờ: có cờ thì `CLOCK_REALTIME`, không có thì `CLOCK_MONOTONIC` ([`core.c`, dòng 135-152](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/core.c#L135-L152)). Mục 9.3 cho thấy hệ quả của lựa chọn này.

### 9.2. Thức muộn do timer slack

Lần chờ hết hạn không trả về đúng hạn chót. Chương trình dưới đây ghim một thread vào CPU 2 và gọi `wait_for(lk, 1ms)` 1000 lần, không ai notify. Mỗi lần, nó lấy thời gian chờ thật trừ 1000 µs, gọi là độ trễ. Đối số thứ hai chọn timer slack: `default` giữ nguyên, còn `1` đặt slack 1 ns bằng `prctl(PR_SET_TIMERSLACK, 1)`. Chương trình còn đọc trường thứ hai của `/proc/thread-self/schedstat` trước và sau vòng lặp. Trường này là tổng thời gian thread đã sẵn sàng chạy nhưng phải đợi CPU. Script chạy vòng in điều kiện của máy rồi chạy xen kẽ hai biến thể, mỗi biến thể 5 lần:

<details>
<summary>Code (overshoot.cpp)</summary>

```cpp
// overshoot.cpp: how late wait_for(1ms) returns when nobody notifies,
// with the default timer slack or with the slack set by prctl.
// Usage: overshoot <cpu> <slack_ns|default>
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread overshoot.cpp -o /tmp/overshoot
//   /tmp/overshoot 2 default; /tmp/overshoot 2 1
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sched.h>
#include <sys/prctl.h>
#include <vector>

using namespace std::chrono;

// Second field of schedstat: total ns this thread waited on a run queue.
static long long run_delay_ns() {
  long long on_cpu = 0, delay = 0, slices = 0;
  FILE* f = fopen("/proc/thread-self/schedstat", "r");
  if (!f) return -1;
  if (fscanf(f, "%lld %lld %lld", &on_cpu, &delay, &slices) != 3) delay = -1;
  fclose(f);
  return delay;
}

int main(int argc, char** argv) {
  if (argc != 3) {
    fprintf(stderr, "usage: %s <cpu> <slack_ns|default>\n", argv[0]);
    return 2;
  }
  int cpu = atoi(argv[1]);
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(cpu, &set);
  if (sched_setaffinity(0, sizeof set, &set) != 0) {
    perror("sched_setaffinity");
    return 1;
  }
  if (strcmp(argv[2], "default") != 0) {
    if (prctl(PR_SET_TIMERSLACK, strtoul(argv[2], nullptr, 10), 0, 0, 0)) {
      perror("prctl");
      return 1;
    }
  }
  long slack = prctl(PR_GET_TIMERSLACK, 0, 0, 0, 0);

  const int n = 1000;
  std::mutex m;
  std::condition_variable cv;
  std::unique_lock<std::mutex> lk(m);
  std::vector<double> late_us;
  late_us.reserve(n);
  int timeouts = 0;
  long long d0 = run_delay_ns();
  for (int i = 0; i < n; ++i) {
    auto t0 = steady_clock::now();
    auto st = cv.wait_for(lk, milliseconds(1));
    auto t1 = steady_clock::now();
    if (st == std::cv_status::timeout) ++timeouts;
    late_us.push_back(duration<double, std::micro>(t1 - t0).count() - 1000.0);
  }
  long long d1 = run_delay_ns();
  int on_cpu = sched_getcpu();
  int over_200 = 0;
  double over_200_us = 0;
  for (double x : late_us) {
    if (x > 200) {
      ++over_200;
      over_200_us += x;
    }
  }
  std::sort(late_us.begin(), late_us.end());
  printf("slack_ns=%ld cpu=%d waits=%d timeouts=%d late_us: min=%.1f "
         "median=%.1f p99=%.1f max=%.1f\n",
         slack, on_cpu, n, timeouts, late_us[0], late_us[n / 2],
         late_us[n * 99 / 100], late_us[n - 1]);
  printf("  waits late >200us: %d, their late sum %.0f us, "
         "run queue wait %.0f us\n",
         over_200, over_200_us, (d1 - d0) / 1000.0);
  return 0;
}
```

</details>

<details>
<summary>Code (overshoot.sh)</summary>

```bash
#!/bin/bash
# overshoot.sh: print the conditions, then 5 runs of each variant on CPU 2.
# Usage: bash overshoot.sh
cpu=2
echo "AC online: $(cat /sys/class/power_supply/AC/online)"
echo "cpu$cpu: $(cat /sys/devices/cpu_core/cpus | sed 's/^/P-cores /')," \
  "governor $(cat /sys/devices/system/cpu/cpu$cpu/cpufreq/scaling_governor)," \
  "EPP $(cat /sys/devices/system/cpu/cpu$cpu/cpufreq/energy_performance_preference)"
echo "no_turbo: $(cat /sys/devices/system/cpu/intel_pstate/no_turbo)"
echo "loadavg: $(cat /proc/loadavg)"
for run in 1 2 3 4 5; do
  for v in default 1; do
    echo -n "run $run $v: "
    /tmp/overshoot $cpu $v
  done
done
echo "loadavg: $(cat /proc/loadavg)"
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread overshoot.cpp -o /tmp/overshoot
bash overshoot.sh
# -> AC online: 1
# -> cpu2: P-cores 0-11, governor powersave, EPP balance_performance
# -> no_turbo: 0
# -> loadavg: 3.91 3.01 2.62 4/2265 78414
# -> run 1 default: slack_ns=50000 cpu=2 waits=1000 timeouts=1000 late_us: min=8.4 median=53.8 p99=66.5 max=987.0
# ->   waits late >200us: 1, their late sum 987 us, run queue wait 1092 us
# -> run 1 1: slack_ns=1 cpu=2 waits=1000 timeouts=1000 late_us: min=3.2 median=3.8 p99=18.8 max=80.3
# ->   waits late >200us: 0, their late sum 0 us, run queue wait 211 us
# -> run 2 default: slack_ns=50000 cpu=2 waits=1000 timeouts=1000 late_us: min=8.8 median=54.0 p99=67.3 max=473.4
# ->   waits late >200us: 2, their late sum 875 us, run queue wait 1012 us
# -> run 2 1: slack_ns=1 cpu=2 waits=1000 timeouts=1000 late_us: min=1.3 median=3.8 p99=194.2 max=3518.6
# ->   waits late >200us: 9, their late sum 17898 us, run queue wait 18815 us
# -> run 3 default: slack_ns=50000 cpu=2 waits=1000 timeouts=1000 late_us: min=5.4 median=54.0 p99=798.7 max=3952.3
# ->   waits late >200us: 20, their late sum 18291 us, run queue wait 18030 us
# -> run 3 1: slack_ns=1 cpu=2 waits=1000 timeouts=1000 late_us: min=3.2 median=3.8 p99=47.2 max=1748.0
# ->   waits late >200us: 6, their late sum 6798 us, run queue wait 7051 us
# -> run 4 default: slack_ns=50000 cpu=2 waits=1000 timeouts=1000 late_us: min=6.5 median=54.0 p99=68.3 max=3284.6
# ->   waits late >200us: 2, their late sum 3687 us, run queue wait 3912 us
# -> run 4 1: slack_ns=1 cpu=2 waits=1000 timeouts=1000 late_us: min=1.7 median=4.1 p99=45.2 max=2279.5
# ->   waits late >200us: 9, their late sum 9143 us, run queue wait 9258 us
# -> run 5 default: slack_ns=50000 cpu=2 waits=1000 timeouts=1000 late_us: min=9.2 median=53.9 p99=69.2 max=860.2
# ->   waits late >200us: 5, their late sum 2326 us, run queue wait 2355 us
# -> run 5 1: slack_ns=1 cpu=2 waits=1000 timeouts=1000 late_us: min=2.0 median=3.7 p99=17.9 max=2865.9
# ->   waits late >200us: 3, their late sum 4951 us, run queue wait 5149 us
# -> loadavg: 3.62 2.97 2.61 3/2267 78947
```

</details>

Cả 10000 lần chờ đều trả `timeout`. Tóm tắt 5 lần chạy:

<div align="center">

| Biến thể | Slack đọc lại | Trung vị độ trễ, trung vị của 5 lần (min-max) | p99, trung vị của 5 lần (min-max) | Nhỏ nhất | Lớn nhất |
|:---|---:|---:|---:|---:|---:|
| Mặc định | 50000 ns | 54.0 µs (53.8-54.0) | 68.3 µs (66.5-798.7) | 5.4 µs | 3952.3 µs |
| Slack 1 ns | 1 ns | 3.8 µs (3.7-4.1) | 45.2 µs (17.9-194.2) | 1.3 µs | 3518.6 µs |

</div>

Hạn chót của futex là một hrtimer có hai mốc. Mốc sớm là hạn chót, mốc muộn là hạn chót cộng timer slack của thread ([`waitwake.c`, dòng 694-695](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L694-L695)). Cơ chế này được trình bày ở mục 5.1 của [timed_mutex.md](../mutex/types/timed_mutex/timed_mutex.md). Từ đó:

- **Trung vị 54.0 µs là slack cộng đường thức dậy.** Slack mặc định là 50 µs: thread init có giá trị này và mọi thread con kế thừa ([prctl(2)](https://manpages.ubuntu.com/manpages/jammy/man2/prctl.2.html)). Hiệu hai trung vị là 54.0 - 3.8 = 50.2 µs. 3.8 µs còn lại gồm ngắt timer, đánh thức thread, CPU ra khỏi trạng thái nghỉ, đổi ngữ cảnh, glibc xử lý lần thức và lock lại mutex. Lab không tách nhỏ con số này.
- **Có lần chỉ trễ 5.4-9.2 µs dù slack là 50 µs.** Kernel hẹn ngắt ở mốc muộn. Nhưng khi có một ngắt hrtimer khác trên CPU đó, mọi timer đã qua mốc sớm đều được xử lý luôn ([`hrtimer.c`, dòng 1750](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c#L1750)). Lab không xác định ngắt đó của ai.
- **p99 và lớn nhất là thời gian đợi CPU, không phải sai số của timer.** Ở mọi lần chạy, thời gian đợi CPU gần bằng tổng độ trễ của các lần trễ hơn 200 µs. Ví dụ lần 3 của biến thể mặc định có 20 lần như vậy, tổng trễ 18291 µs, thời gian đợi CPU 18030 µs. Thread đã được đánh thức đúng lúc nhưng phải xếp sau thread khác trên CPU 2. Lab chỉ đo ở load average 3.6-3.9. Vì các lần trễ lớn trùng với thời gian đợi CPU, có thể đoán chúng tăng theo tải, còn trung vị thì không.

Vì vậy một vòng lặp định kỳ dùng `wait_for(lk, 1ms)` có chu kỳ khoảng 1.054 ms trên Linux mặc định. Thread cần hạn chót sát hơn có thể hạ slack bằng `prctl(PR_SET_TIMERSLACK, ...)`. Lời gọi này chỉ đổi slack của thread gọi nó.

### 9.3. Chỉnh giờ hệ thống

Hạn chót kiểu "chờ tối đa X giây" phải đo bằng `steady_clock`, vì hạn chót theo `system_clock` đi theo mọi lần chỉnh giờ hệ thống. Mục 4.3 của [timed_mutex.md](../mutex/types/timed_mutex/timed_mutex.md) đo điều này với `std::timed_mutex`. Lab dưới đây đo với condvar. Nó chạy trong máy ảo, vì cần quyền root và việc đổi giờ ảnh hưởng cả máy. Ở chế độ `forward`, ba thread chờ 10 s và không ai notify. A dùng `wait_until` theo `system_clock`, B theo `steady_clock`, C dùng `wait_for`. Ở giây thứ 1, main chỉnh `CLOCK_REALTIME` nhanh thêm 1 giờ bằng `clock_settime`. Ở chế độ `back`, A2 (`system_clock`) và B2 (`steady_clock`) chờ 3 s, và main lùi giờ 1 giờ ở giây thứ 1. Tới giây thứ 6, main bật cờ khi giữ mutex rồi gọi `notify_all`, để A2 không phải chờ thêm một giờ. NTP được tắt trước khi đo và bật lại sau đó. Output còn có `grep -n` trên header libstdc++ 13 của máy ảo, một lần chạy mỗi chế độ dưới strace, và một script Python tổng hợp 5 lần lặp:

<details>
<summary>Code (clock_jump.cpp)</summary>

```cpp
// clock_jump.cpp: timed waits on std::condition_variable while CLOCK_REALTIME
// is stepped by clock_settime. Nobody notifies, except in "back" at 6 s.
// Needs root for clock_settime.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread clock_jump.cpp -o /tmp/clock_jump
//   sudo /tmp/clock_jump forward   # 10 s waits, realtime +1 h at 1 s
//   sudo /tmp/clock_jump back      # 3 s waits, realtime -1 h at 1 s
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <thread>
#include <vector>

using namespace std::chrono;

static steady_clock::time_point t0;
static std::mutex m;
static std::condition_variable cv;
static bool go = false;

static double since() {
  return duration<double>(steady_clock::now() - t0).count();
}

// CLOCK_REALTIME minus CLOCK_MONOTONIC, in seconds.
static double rt_minus_mono() {
  timespec r, mo;
  clock_gettime(CLOCK_REALTIME, &r);
  clock_gettime(CLOCK_MONOTONIC, &mo);
  return double(r.tv_sec - mo.tv_sec) + (r.tv_nsec - mo.tv_nsec) / 1e9;
}

static void step(long secs) {
  timespec t;
  clock_gettime(CLOCK_REALTIME, &t);
  t.tv_sec += secs;
  if (clock_settime(CLOCK_REALTIME, &t) != 0) {
    perror("clock_settime");
    exit(1);
  }
}

struct result {
  const char* name;
  double at = -1;
  std::cv_status st = std::cv_status::no_timeout;
  bool flag = false;
};

// kind: 's' = wait_until(system_clock), 't' = wait_until(steady_clock),
// 'f' = wait_for. Loops until go is set or the wait reports timeout.
static void waiter(result* r, char kind, seconds d) {
  std::unique_lock<std::mutex> lk(m);
  auto sys_dl = system_clock::now() + d;
  auto st_dl = steady_clock::now() + d;
  while (!go) {
    if (kind == 's')
      r->st = cv.wait_until(lk, sys_dl);
    else if (kind == 't')
      r->st = cv.wait_until(lk, st_dl);
    else
      r->st = cv.wait_for(lk, d);
    if (r->st == std::cv_status::timeout) break;
  }
  r->flag = go;
  r->at = since();
}

static const char* name(std::cv_status s) {
  return s == std::cv_status::timeout ? "timeout" : "no_timeout";
}

static void show(const result& r) {
  printf("%-3s returned at %6.3f s  %-10s  flag=%d\n", r.name, r.at,
         name(r.st), r.flag);
}

int main(int argc, char** argv) {
  bool fwd = argc == 2 && strcmp(argv[1], "forward") == 0;
  bool back = argc == 2 && strcmp(argv[1], "back") == 0;
  if (!fwd && !back) {
    fprintf(stderr, "usage: %s forward|back\n", argv[0]);
    return 2;
  }
  t0 = steady_clock::now();
  std::vector<result> res;
  std::vector<std::thread> th;
  if (fwd) {
    res = {{"A"}, {"B"}, {"C"}};
    th.emplace_back(waiter, &res[0], 's', seconds(10));
    th.emplace_back(waiter, &res[1], 't', seconds(10));
    th.emplace_back(waiter, &res[2], 'f', seconds(10));
  } else {
    res = {{"A2"}, {"B2"}};
    th.emplace_back(waiter, &res[0], 's', seconds(3));
    th.emplace_back(waiter, &res[1], 't', seconds(3));
  }
  std::this_thread::sleep_until(t0 + seconds(1));
  double before = rt_minus_mono();
  step(fwd ? 3600 : -3600);
  printf("at %6.3f s: realtime-monotonic %.3f -> %.3f s\n", since(), before,
         rt_minus_mono());
  if (back) {
    std::this_thread::sleep_until(t0 + seconds(6));
    std::lock_guard<std::mutex> lk(m);
    printf("at %6.3f s: A2 %s, B2 %s; set flag, notify_all\n", since(),
           res[0].at < 0 ? "still waiting" : "returned",
           res[1].at < 0 ? "still waiting" : "returned");
    go = true;
    cv.notify_all();
  }
  for (auto& t : th) t.join();
  for (auto& r : res) show(r);
  return 0;
}
```

</details>

<details>
<summary>Code (summary.py)</summary>

```python
# summary.py: median and min-max of the clock_jump lines collected by tee.
#   python3 summary.py runs.txt
import re
import sys
from collections import Counter, defaultdict

step_re = re.compile(r"at +([0-9.]+) s: realtime-monotonic ([0-9.]+) -> ([0-9.]+) s")
ret_re = re.compile(r"(\w+) +returned at +([0-9.]+) s +(\w+) +flag=(\d)")
check_re = re.compile(r"at +([0-9.]+) s: A2 (still waiting|returned)")

steps = defaultdict(list)
rets = defaultdict(list)
checks = []
for line in open(sys.argv[1]):
    m = step_re.search(line)
    if m:
        at, before, after = float(m[1]), float(m[2]), float(m[3])
        kind = "forward" if after > before else "back"
        steps[kind].append((at, after - before))
        continue
    m = check_re.search(line)
    if m:
        checks.append((float(m[1]), m[2]))
        continue
    m = ret_re.search(line)
    if m:
        rets[m[1]].append((float(m[2]), m[3], m[4]))


def mid(xs):
    xs = sorted(xs)
    return "median %.3f min %.3f max %.3f" % (xs[len(xs) // 2], xs[0], xs[-1])


for kind in ("forward", "back"):
    s = steps[kind]
    print("step %-7s n=%d at: %s s; change: %s s" % (
        kind, len(s), mid([a for a, _ in s]), mid([c for _, c in s])))
waits = Counter(w for _, w in checks)
print("check   n=%d at: %s s; A2 still waiting %d, returned %d" % (
    len(checks), mid([a for a, _ in checks]), waits["still waiting"],
    waits["returned"]))
for name in ("A", "B", "C", "A2", "B2"):
    r = rets[name]
    st = Counter(s for _, s, _ in r)
    fl = Counter(f for _, _, f in r)
    print("%-2s n=%d returned at: %s s; timeout %d, no_timeout %d, flag=1 %d" % (
        name, len(r), mid([t for t, _, _ in r]), st["timeout"],
        st["no_timeout"], fl["1"]))
```

</details>

<details>
<summary>Output</summary>

```bash
uname -r
# -> 6.8.0-147-generic
ldd --version | head -1
# -> ldd (Ubuntu GLIBC 2.39-0ubuntu8.12) 2.39
g++ --version | head -1
# -> g++ (Ubuntu 13.3.0-6ubuntu2~24.04.1) 13.3.0
nproc
# -> 4
cut -d' ' -f1-3 /proc/loadavg
# -> 0.00 0.00 0.00
grep -nE 'pthread_cond_clockwait|__gthread_cond_timedwait|wait_until\(mutex' /usr/include/c++/13/bits/std_mutex.h
# -> 176:    wait_until(mutex& __m, timespec& __abs_time)
# -> 178:      __gthread_cond_timedwait(&_M_cond, __m.native_handle(), &__abs_time);
# -> 183:    wait_until(mutex& __m, clockid_t __clock, timespec& __abs_time)
# -> 185:      pthread_cond_clockwait(&_M_cond, __m.native_handle(), __clock,
grep -nE '^__gthread_cond_timedwait|__gthrw_\(pthread_cond_timedwait\)' /usr/include/x86_64-linux-gnu/c++/13/bits/gthr-default.h
# -> 869:__gthread_cond_timedwait (__gthread_cond_t *__cond, __gthread_mutex_t *__mutex,
# -> 872:  return __gthrw_(pthread_cond_timedwait) (__cond, __mutex, __abs_timeout);
grep -nE 'using __clock_t = steady|time_point<(steady|system)_clock|return __wait_until_impl\(__lock, __atime\)|steady_clock::now\(\) \+$|__c_entry =|__s_entry =|__delta =|__wait_until_impl\(__lock, __s_atime|_Clock::now\(\) < __atime|_M_cond\.wait_until\(\*__lock|(steady|system)_clock::now\(\) < __atime' /usr/include/c++/13/condition_variable
# -> 75:    using __clock_t = steady_clock;
# -> 112:		 const chrono::time_point<steady_clock, _Duration>& __atime)
# -> 113:      { return __wait_until_impl(__lock, __atime); }
# -> 119:		 const chrono::time_point<system_clock, _Duration>& __atime)
# -> 120:      { return __wait_until_impl(__lock, __atime); }
# -> 131:	const typename _Clock::time_point __c_entry = _Clock::now();
# -> 132:	const __clock_t::time_point __s_entry = __clock_t::now();
# -> 133:	const auto __delta = __atime - __c_entry;
# -> 137:	if (__wait_until_impl(__lock, __s_atime) == cv_status::no_timeout)
# -> 142:	if (_Clock::now() < __atime)
# -> 166:			  steady_clock::now() +
# -> 178:			  steady_clock::now() +
# -> 192:			const chrono::time_point<steady_clock, _Dur>& __atime)
# -> 203:	_M_cond.wait_until(*__lock.mutex(), CLOCK_MONOTONIC, __ts);
# -> 205:	return (steady_clock::now() < __atime
# -> 213:			const chrono::time_point<system_clock, _Dur>& __atime)
# -> 224:	_M_cond.wait_until(*__lock.mutex(), __ts);
# -> 226:	return (system_clock::now() < __atime
grep -n 'define _GLIBCXX_USE_PTHREAD_COND_CLOCKWAIT' /usr/include/x86_64-linux-gnu/c++/13/bits/c++config.h
# -> 1882:#define _GLIBCXX_USE_PTHREAD_COND_CLOCKWAIT 1
sudo timedatectl set-ntp false && sleep 2 && timedatectl show -p NTP && systemctl is-active systemd-timesyncd
# -> NTP=no
# -> inactive
g++ -std=c++17 -O2 -Wall -Wextra -pthread clock_jump.cpp -o /tmp/clock_jump
sudo strace -f -qq -e trace=futex /tmp/clock_jump forward 2>&1 | grep -E 'tv_sec|ETIMEDOUT|^[ABC] |^at '
# -> [pid  1206] futex(0x6430dd3ad088, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, {tv_sec=1797870245, tv_nsec=690338256}, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> [pid  1207] futex(0x6430dd3ad088, FUTEX_WAIT_BITSET_PRIVATE, 0, {tv_sec=275, tv_nsec=938376512}, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> [pid  1208] futex(0x6430dd3ad088, FUTEX_WAIT_BITSET_PRIVATE, 0, {tv_sec=275, tv_nsec=938530076}, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> [pid  1206] <... futex resumed>)        = -1 ETIMEDOUT (Connection timed out)
# -> [pid  1208] <... futex resumed>)        = -1 ETIMEDOUT (Connection timed out)
# -> [pid  1207] <... futex resumed>)        = -1 ETIMEDOUT (Connection timed out)
# -> at  1.001 s: realtime-monotonic 1797869969.752 -> 1797873569.752 s
# -> A   returned at  1.001 s  timeout     flag=0
# -> B   returned at 10.001 s  timeout     flag=0
# -> C   returned at 10.001 s  timeout     flag=0
sudo strace -f -qq -e trace=futex /tmp/clock_jump back 2>&1 | grep -E 'tv_sec|ETIMEDOUT|2147483647\) = 1|^[AB]2 |^at '
# -> [pid  1217] futex(0x5bdeb87e9088, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, {tv_sec=1797873848, tv_nsec=709674321}, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> [pid  1218] futex(0x5bdeb87e9088, FUTEX_WAIT_BITSET_PRIVATE, 0, {tv_sec=278, tv_nsec=957839168}, FUTEX_BITSET_MATCH_ANY) = -1 ETIMEDOUT (Connection timed out)
# -> [pid  1216] futex(0x5bdeb87e9088, FUTEX_WAKE_PRIVATE, 2147483647) = 1
# -> at  1.001 s: realtime-monotonic 1797873569.752 -> 1797869969.752 s
# -> at  6.000 s: A2 still waiting, B2 returned; set flag, notify_all
# -> A2  returned at  6.000 s  no_timeout  flag=1
# -> B2  returned at  3.001 s  timeout     flag=0
sudo /tmp/clock_jump forward | tee -a runs.txt
# -> at  1.001 s: realtime-monotonic 1797869969.752 -> 1797873569.752 s
# -> A   returned at  1.001 s  timeout     flag=0
# -> B   returned at 10.000 s  timeout     flag=0
# -> C   returned at 10.000 s  timeout     flag=0
sudo /tmp/clock_jump back | tee -a runs.txt
# -> at  1.000 s: realtime-monotonic 1797873569.752 -> 1797869969.752 s
# -> at  6.000 s: A2 still waiting, B2 returned; set flag, notify_all
# -> A2  returned at  6.000 s  no_timeout  flag=1
# -> B2  returned at  3.001 s  timeout     flag=0
sudo /tmp/clock_jump forward | tee -a runs.txt
# -> at  1.000 s: realtime-monotonic 1797869969.752 -> 1797873569.752 s
# -> A   returned at  1.000 s  timeout     flag=0
# -> B   returned at 10.000 s  timeout     flag=0
# -> C   returned at 10.001 s  timeout     flag=0
sudo /tmp/clock_jump back | tee -a runs.txt
# -> at  1.000 s: realtime-monotonic 1797873569.752 -> 1797869969.752 s
# -> at  6.000 s: A2 still waiting, B2 returned; set flag, notify_all
# -> A2  returned at  6.000 s  no_timeout  flag=1
# -> B2  returned at  3.000 s  timeout     flag=0
sudo /tmp/clock_jump forward | tee -a runs.txt
# -> at  1.001 s: realtime-monotonic 1797869969.752 -> 1797873569.752 s
# -> A   returned at  1.001 s  timeout     flag=0
# -> B   returned at 10.000 s  timeout     flag=0
# -> C   returned at 10.000 s  timeout     flag=0
sudo /tmp/clock_jump back | tee -a runs.txt
# -> at  1.000 s: realtime-monotonic 1797873569.752 -> 1797869969.752 s
# -> at  6.000 s: A2 still waiting, B2 returned; set flag, notify_all
# -> A2  returned at  6.001 s  no_timeout  flag=1
# -> B2  returned at  3.000 s  timeout     flag=0
sudo /tmp/clock_jump forward | tee -a runs.txt
# -> at  1.001 s: realtime-monotonic 1797869969.752 -> 1797873569.752 s
# -> A   returned at  1.001 s  timeout     flag=0
# -> B   returned at 10.001 s  timeout     flag=0
# -> C   returned at 10.001 s  timeout     flag=0
sudo /tmp/clock_jump back | tee -a runs.txt
# -> at  1.000 s: realtime-monotonic 1797873569.752 -> 1797869969.752 s
# -> at  6.000 s: A2 still waiting, B2 returned; set flag, notify_all
# -> A2  returned at  6.000 s  no_timeout  flag=1
# -> B2  returned at  3.000 s  timeout     flag=0
sudo /tmp/clock_jump forward | tee -a runs.txt
# -> at  1.000 s: realtime-monotonic 1797869969.752 -> 1797873569.752 s
# -> A   returned at  1.000 s  timeout     flag=0
# -> B   returned at 10.000 s  timeout     flag=0
# -> C   returned at 10.000 s  timeout     flag=0
sudo /tmp/clock_jump back | tee -a runs.txt
# -> at  1.000 s: realtime-monotonic 1797873569.752 -> 1797869969.752 s
# -> at  6.000 s: A2 still waiting, B2 returned; set flag, notify_all
# -> A2  returned at  6.001 s  no_timeout  flag=1
# -> B2  returned at  3.000 s  timeout     flag=0
python3 summary.py runs.txt
# -> step forward n=5 at: median 1.001 min 1.000 max 1.001 s; change: median 3600.000 min 3600.000 max 3600.000 s
# -> step back    n=5 at: median 1.000 min 1.000 max 1.000 s; change: median -3600.000 min -3600.000 max -3600.000 s
# -> check   n=5 at: median 6.000 min 6.000 max 6.000 s; A2 still waiting 5, returned 0
# -> A  n=5 returned at: median 1.001 min 1.000 max 1.001 s; timeout 5, no_timeout 0, flag=1 0
# -> B  n=5 returned at: median 10.000 min 10.000 max 10.001 s; timeout 5, no_timeout 0, flag=1 0
# -> C  n=5 returned at: median 10.000 min 10.000 max 10.001 s; timeout 5, no_timeout 0, flag=1 0
# -> A2 n=5 returned at: median 6.000 min 6.000 max 6.001 s; timeout 0, no_timeout 5, flag=1 5
# -> B2 n=5 returned at: median 3.000 min 3.000 max 3.001 s; timeout 5, no_timeout 0, flag=1 0
sudo timedatectl set-ntp true && sleep 2 && timedatectl show -p NTP && systemctl is-active systemd-timesyncd
# -> NTP=yes
# -> active
```

</details>

Dòng `realtime-monotonic` là hiệu `CLOCK_REALTIME` trừ `CLOCK_MONOTONIC`. Nó tăng đúng 3600.000 s ở `forward` và giảm đúng 3600.000 s ở `back`, nên chỉ đồng hồ thực bị đổi. Thời điểm trả về được đo bằng `steady_clock`. Script tổng hợp in kết quả của 5 lần lặp, trong cùng một lần khởi động máy ảo:

<div align="center">

| Thread | Hạn chót | Trả về lúc, trung vị (min-max) | Kết quả ở cả 5 lần |
|:---|:---|---:|:---|
| A | `system_clock`, 10 s, giờ nhanh thêm 1 giờ | 1.001 s (1.000-1.001) | `timeout` |
| B | `steady_clock`, 10 s | 10.000 s (10.000-10.001) | `timeout` |
| C | `wait_for`, 10 s | 10.000 s (10.000-10.001) | `timeout` |
| A2 | `system_clock`, 3 s, giờ lùi 1 giờ | 6.000 s (6.000-6.001), do notify | `no_timeout`, cờ đã bật |
| B2 | `steady_clock`, 3 s | 3.000 s (3.000-3.001) | `timeout` |

</div>

Giải thích:

- **A và A2 đi theo giờ mới.** Hai thread này ngủ trong futex có cờ `FUTEX_CLOCK_REALTIME` (mục 9.1), nên hrtimer của chúng nằm trên gốc `CLOCK_REALTIME`. Khi giờ bị chỉnh, kernel gọi `clock_was_set`. Hàm này cập nhật độ lệch của gốc realtime trên từng CPU và hẹn lại ngắt khi cần ([`hrtimer.c`, dòng 947-983](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c#L947-L983)). Sau khi giờ nhanh thêm 1 giờ, hạn chót của A đã qua khoảng 3591 s, nên A trả `timeout` ngay ở giây thứ 1. Sau khi giờ lùi 1 giờ, hạn chót của A2 xa thêm một giờ. Không có notify thì A2 ngủ thêm khoảng một giờ.
- **B, B2 và C không bị ảnh hưởng.** Timer của chúng nằm trên gốc `CLOCK_MONOTONIC`, và việc chỉnh giờ không đổi gốc này.
- **A2 nhận `no_timeout` dù đã chờ quá 3 s.** libstdc++ đọc lại `system_clock::now()` để chọn kết quả (mục 3.1). Lúc đó giờ hệ thống còn khoảng 3597 s nữa mới tới hạn chót của A2.

Máy ảo chạy glibc 2.39 và libstdc++ 13. Các dòng `grep -n` đầu Output cho thấy libstdc++ 13 chọn hàm glibc giống libstdc++ 11: `system_clock` đi qua `pthread_cond_timedwait`, còn `steady_clock` và `wait_for` đi qua `pthread_cond_clockwait` với `CLOCK_MONOTONIC` ([`condition_variable`, dòng 188-228](https://github.com/gcc-mirror/gcc/blob/releases/gcc-13.3.0/libstdc++-v3/include/std/condition_variable#L188-L228), [`std_mutex.h`, dòng 174-187](https://github.com/gcc-mirror/gcc/blob/releases/gcc-13.3.0/libstdc++-v3/include/bits/std_mutex.h#L174-L187)). Hai lần chạy dưới strace cho thấy futex của A và A2 có cờ `FUTEX_CLOCK_REALTIME`, của B, B2 và C thì không. Hạn chót của A là giờ Unix, của B và C là số giây từ lúc máy ảo khởi động, như ở mục 9.1. `notify_all` ở giây thứ 6 đánh thức đúng một thread (`= 1`), là A2.

Quy tắc rút ra: hạn chót kiểu "chờ tối đa X giây" dùng `wait_for` hoặc `steady_clock`. Chỉ dùng `system_clock` khi hạn chót là một giờ trên lịch, như "2 giờ sáng", và chấp nhận rằng nó đổi theo giờ hệ thống. Với pthread, đặt `CLOCK_MONOTONIC` bằng `pthread_condattr_setclock` trước `pthread_cond_init`, hoặc gọi `pthread_cond_clockwait`.

### 9.4. Vòng chờ với hạn chót

Hạn chót phải được tính một lần, trước vòng chờ:

```cpp
bool wait_ready(std::chrono::milliseconds limit) {
  auto deadline = std::chrono::steady_clock::now() + limit;
  std::unique_lock<std::mutex> lk(m);
  return cv.wait_until(lk, deadline, [] { return ready; });
}
```

Bản sai thường gặp tính lại thời lượng trong mỗi vòng:

```cpp
std::unique_lock<std::mutex> lk(m);
while (!ready)
  if (cv.wait_for(lk, limit) == std::cv_status::timeout)
    return false;
return true;
```

Mỗi lần thức mà `ready` vẫn sai, bản này chờ lại đủ `limit`. Nếu condvar được notify thường xuyên cho điều kiện khác, như khi dùng chung với `notify_all` ở mục 8, tổng thời gian chờ không có trần. Bản này còn trả `false` khi `ready` được bật ngay lúc lần chờ hết hạn, vì nó không kiểm lại `ready` sau `timeout`. Bản có vị từ trả `pred()` nên không bị vậy (mục 3.1).

`SubmissionGate` của MDD (mục 15.4) giữ hạn chót trong một biến thành viên và gọi `wait_until` trong vòng `while`. `DDFlash` của DTK (mục 16.2) tính hạn chót 10 phút một lần, rồi chờ từng đoạn 500 ms để kiểm thêm một cờ toàn cục.

## 10. Chi phí

### 10.1. Notify khi không có ai chờ

Chương trình dưới đây ghim main vào CPU 2 và gọi mỗi loại notify 10 triệu lần, không có thread nào chờ. Có năm loại: `notify_one` và `notify_all` của `std::condition_variable`, `notify_one` của `std::condition_variable_any`, `pthread_cond_signal`, và một futex wake trần như condvar tự dựng ở mục 5. Futex wake trần tăng một bộ đếm rồi gọi `FUTEX_WAKE_PRIVATE`. Mỗi loại chạy 5 lần, xen kẽ nhau, và chương trình được gọi 5 lần. Một script Python chia trung vị của từng loại cho trung vị của `notify_one` trong cùng lần gọi. Cuối cùng `strace -c` đếm syscall của 100000 lần gọi mỗi loại:

<details>
<summary>Code (notify_cost.cpp)</summary>

```cpp
// Shows what a notify costs when no thread waits: std::condition_variable
// and pthread_cond_signal return after one load, condition_variable_any
// also locks and unlocks its internal mutex, a raw FUTEX_WAKE always enters
// the kernel.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread notify_cost.cpp -o /tmp/notify_cost
//   /tmp/notify_cost time            (5 runs of 1e7 calls per kind)
//   /tmp/notify_cost count <kind> N  (N calls of one kind, for strace -c)
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

using clk = std::chrono::steady_clock;

static std::condition_variable cv;
static std::condition_variable_any cv_any;
static pthread_cond_t pcond = PTHREAD_COND_INITIALIZER;
static std::atomic<unsigned> seq{0};

static void futex_notify() {
    seq.fetch_add(1, std::memory_order_release);
    syscall(SYS_futex, &seq, FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
}

static const char* kinds[] = {"cv_one", "cv_all", "cv_any_one", "pthread_signal", "futex_wake"};
static const int n_kinds = 5;

static void call(int kind, long n) {
    for (long i = 0; i < n; ++i) {
        if (kind == 0) cv.notify_one();
        else if (kind == 1) cv.notify_all();
        else if (kind == 2) cv_any.notify_one();
        else if (kind == 3) pthread_cond_signal(&pcond);
        else futex_notify();
    }
}

static std::string read_line(const char* path) {
    std::ifstream f(path);
    std::string s;
    std::getline(f, s);
    return s;
}

static std::string load3() {
    std::ifstream f("/proc/loadavg");
    std::string a, b, c;
    f >> a >> b >> c;
    return a + " " + b + " " + c;
}

static void conditions(int cpu) {
    std::string base = "/sys/devices/system/cpu/cpu" + std::to_string(cpu) + "/cpufreq/";
    std::printf("cpu %d (P-core) ac=%s governor=%s epp=%s no_turbo=%s\n", sched_getcpu(),
                read_line("/sys/class/power_supply/AC/online").c_str(),
                read_line((base + "scaling_governor").c_str()).c_str(),
                read_line((base + "energy_performance_preference").c_str()).c_str(),
                read_line("/sys/devices/system/cpu/intel_pstate/no_turbo").c_str());
    std::printf("loadavg %s\n", load3().c_str());
}

int main(int argc, char** argv) {
    const int cpu = 2;
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    sched_setaffinity(0, sizeof(set), &set);

    if (argc == 4 && std::strcmp(argv[1], "count") == 0) {
        int kind = -1;
        for (int k = 0; k < n_kinds; ++k)
            if (std::strcmp(argv[2], kinds[k]) == 0) kind = k;
        if (kind < 0) return 2;
        long n = std::atol(argv[3]);
        call(kind, n);
        std::printf("%s: %ld calls done\n", kinds[kind], n);
        return 0;
    }
    if (argc != 2 || std::strcmp(argv[1], "time") != 0) return 2;

    conditions(cpu);
    const long calls = 10000000;
    const int runs = 5;
    double ns[n_kinds][runs];
    for (int k = 0; k < n_kinds; ++k) call(k, 100000);
    for (int r = 0; r < runs; ++r) {
        for (int k = 0; k < n_kinds; ++k) {
            auto t0 = clk::now();
            call(k, calls);
            auto t1 = clk::now();
            ns[k][r] = std::chrono::duration<double, std::nano>(t1 - t0).count() / calls;
        }
    }
    std::printf("%ld calls per run, %d runs, no waiter\n", calls, runs);
    std::printf("%-15s %8s %8s %8s\n", "kind", "median", "min", "max");
    for (int k = 0; k < n_kinds; ++k) {
        std::sort(ns[k], ns[k] + runs);
        std::printf("%-15s %8.2f %8.2f %8.2f ns/call\n", kinds[k], ns[k][runs / 2], ns[k][0],
                    ns[k][runs - 1]);
    }
    return 0;
}
```

</details>

<details>
<summary>Code (ratios.py)</summary>

```python
# Reads the output files of several "/tmp/notify_cost time" invocations and
# prints, per invocation, the median of each kind divided by the median of
# cv_one, then the min-max over the invocations.
#   python3 ratios.py <run1.txt> <run2.txt> ...
import sys

kinds = ["cv_one", "cv_all", "cv_any_one", "pthread_signal", "futex_wake"]
med = []
for path in sys.argv[1:]:
    m = {}
    for line in open(path):
        f = line.split()
        if f and f[0] in kinds and f[-1] == "ns/call":
            m[f[0]] = float(f[1])
    med.append(m)

print("median of each kind / median of cv_one, per invocation")
print(f"{'inv':4}" + "".join(f"{k:>15}" for k in kinds[1:]))
for i, m in enumerate(med, 1):
    print(f"{i:<4}" + "".join(f"{m[k] / m['cv_one']:15.2f}" for k in kinds[1:]))
print(f"min-max of the ratio over {len(med)} invocations")
for k in kinds[1:]:
    r = [m[k] / m["cv_one"] for m in med]
    print(f"  {k:15} {min(r):6.2f} - {max(r):6.2f}")
print(f"min-max of the median ns/call over {len(med)} invocations")
for k in kinds:
    v = [m[k] for m in med]
    print(f"  {k:15} {min(v):6.2f} - {max(v):6.2f}")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread notify_cost.cpp -o /tmp/notify_cost
/tmp/notify_cost time | tee run1.txt
# -> cpu 2 (P-core) ac=1 governor=powersave epp=balance_performance no_turbo=0
# -> loadavg 2.23 2.41 2.50
# -> 10000000 calls per run, 5 runs, no waiter
# -> kind              median      min      max
# -> cv_one              1.45     1.29     1.47 ns/call
# -> cv_all              1.47     1.42     1.50 ns/call
# -> cv_any_one          6.17     6.16     6.21 ns/call
# -> pthread_signal      1.47     1.46     1.48 ns/call
# -> futex_wake         81.70    81.49    82.13 ns/call
/tmp/notify_cost time | tee run2.txt
# -> cpu 2 (P-core) ac=1 governor=powersave epp=balance_performance no_turbo=0
# -> loadavg 2.29 2.42 2.50
# -> 10000000 calls per run, 5 runs, no waiter
# -> kind              median      min      max
# -> cv_one              1.49     1.37     1.53 ns/call
# -> cv_all              1.49     1.48     1.50 ns/call
# -> cv_any_one          6.21     6.18     6.40 ns/call
# -> pthread_signal      1.49     1.48     1.53 ns/call
# -> futex_wake         82.19    82.00    82.58 ns/call
/tmp/notify_cost time | tee run3.txt
# -> cpu 2 (P-core) ac=1 governor=powersave epp=balance_performance no_turbo=0
# -> loadavg 2.29 2.42 2.50
# -> 10000000 calls per run, 5 runs, no waiter
# -> kind              median      min      max
# -> cv_one              1.45     1.39     1.51 ns/call
# -> cv_all              1.51     1.50     1.56 ns/call
# -> cv_any_one          6.36     6.31     6.56 ns/call
# -> pthread_signal      1.50     1.49     1.51 ns/call
# -> futex_wake         82.67    82.55    82.75 ns/call
/tmp/notify_cost time | tee run4.txt
# -> cpu 2 (P-core) ac=1 governor=powersave epp=balance_performance no_turbo=0
# -> loadavg 2.35 2.43 2.51
# -> 10000000 calls per run, 5 runs, no waiter
# -> kind              median      min      max
# -> cv_one              1.47     1.42     1.55 ns/call
# -> cv_all              1.53     1.53     1.58 ns/call
# -> cv_any_one          6.46     6.34     6.49 ns/call
# -> pthread_signal      1.52     1.51     1.54 ns/call
# -> futex_wake         82.92    82.84    83.16 ns/call
/tmp/notify_cost time | tee run5.txt
# -> cpu 2 (P-core) ac=1 governor=powersave epp=balance_performance no_turbo=0
# -> loadavg 2.40 2.43 2.51
# -> 10000000 calls per run, 5 runs, no waiter
# -> kind              median      min      max
# -> cv_one              1.51     1.44     1.51 ns/call
# -> cv_all              1.55     1.53     1.65 ns/call
# -> cv_any_one          6.42     6.40     6.60 ns/call
# -> pthread_signal      1.54     1.53     1.55 ns/call
# -> futex_wake         83.41    82.88    84.32 ns/call
python3 ratios.py run1.txt run2.txt run3.txt run4.txt run5.txt
# -> median of each kind / median of cv_one, per invocation
# -> inv          cv_all     cv_any_one pthread_signal     futex_wake
# -> 1              1.01           4.26           1.01          56.34
# -> 2              1.00           4.17           1.00          55.16
# -> 3              1.04           4.39           1.03          57.01
# -> 4              1.04           4.39           1.03          56.41
# -> 5              1.03           4.25           1.02          55.24
# -> min-max of the ratio over 5 invocations
# ->   cv_all            1.00 -   1.04
# ->   cv_any_one        4.17 -   4.39
# ->   pthread_signal    1.00 -   1.03
# ->   futex_wake       55.16 -  57.01
# -> min-max of the median ns/call over 5 invocations
# ->   cv_one            1.45 -   1.51
# ->   cv_all            1.47 -   1.55
# ->   cv_any_one        6.17 -   6.46
# ->   pthread_signal    1.47 -   1.54
# ->   futex_wake       81.70 -  83.41
for k in cv_one cv_all cv_any_one pthread_signal futex_wake; do LC_ALL=C strace -f -c -U calls,errors,name -e trace=futex,write /tmp/notify_cost count $k 100000; done
# -> cv_one: 100000 calls done
# ->     calls    errors syscall
# -> --------- --------- ----------------
# ->         1           write
# -> --------- --------- ----------------
# ->         1           total
# -> cv_all: 100000 calls done
# ->     calls    errors syscall
# -> --------- --------- ----------------
# ->         1           write
# -> --------- --------- ----------------
# ->         1           total
# -> cv_any_one: 100000 calls done
# ->     calls    errors syscall
# -> --------- --------- ----------------
# ->         1           write
# -> --------- --------- ----------------
# ->         1           total
# -> pthread_signal: 100000 calls done
# ->     calls    errors syscall
# -> --------- --------- ----------------
# ->         1           write
# -> --------- --------- ----------------
# ->         1           total
# -> futex_wake: 100000 calls done
# ->     calls    errors syscall
# -> --------- --------- ----------------
# ->    100000           futex
# ->         1           write
# -> --------- --------- ----------------
# ->    100001           total
```

</details>

<div align="center">

| Lời gọi | ns mỗi lần, trung vị của từng lần gọi (min-max) | Gấp bao nhiêu lần `notify_one` | Syscall futex trong 100000 lần |
|:---|---:|---:|---:|
| `cv.notify_one()` | 1.45-1.51 | 1 | 0 |
| `cv.notify_all()` | 1.47-1.55 | 1.00-1.04 | 0 |
| `condition_variable_any::notify_one()` | 6.17-6.46 | 4.17-4.39 | 0 |
| `pthread_cond_signal` | 1.47-1.54 | 1.00-1.03 | 0 |
| Futex wake trần | 81.70-83.41 | 55.16-57.01 | 100000 |

</div>

Cả 5 lần gọi cho cùng kết quả: `notify_all` và `pthread_cond_signal` tốn bằng `notify_one`, `condition_variable_any` chậm hơn khoảng 4 lần, futex wake trần chậm hơn khoảng 56 lần. Lý do của các tỉ lệ:

- **glibc đếm waiter ngay trong bộ nhớ của tiến trình.** `pthread_cond_signal` đọc `__wrefs`, thấy không có waiter, và trả về trước khi lấy lock nội bộ ([`pthread_cond_signal.c`, dòng 41-43](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L41-L43)). `pthread_cond_broadcast` kiểm y như vậy ([`pthread_cond_broadcast.c`, dòng 42-44](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_broadcast.c#L42-L44)). Một lần notify không ai chờ chỉ tốn vài lời gọi hàm và một lần đọc bộ nhớ đang nằm trong cache.
- **`condition_variable_any` lock và unlock mutex nội bộ quanh mỗi lần notify**, kể cả khi không ai chờ ([`condition_variable`, dòng 289-301](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable#L289-L301)). Phần chênh là 4.72-4.99 ns, từ 6.17 - 1.45 ở lần gọi 1 tới 6.46 - 1.47 ở lần gọi 4. Lab không tách phần đó thành lock, unlock và lời gọi hàm. Mutex này khép khoảng hở cho waiter (mục 3.3).
- **Futex wake trần luôn vào kernel.** Kernel tính khóa băm của futex word, thấy không có waiter, rồi trả về ([`waitwake.c`, dòng 176-177](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L176-L177)). Cả lời gọi, gồm tăng bộ đếm, vào kernel, tính khóa và ra kernel, tốn 81.70-83.41 ns.
- **Dòng `write` duy nhất trong mỗi bảng của strace** là lệnh `printf` in dòng `calls done` của chính chương trình. Lệnh strace theo dõi cả `write` để bảng không rỗng khi không có futex nào.

Vì vậy không cần tự đếm waiter để tránh notify thừa: glibc đã làm việc đó.

### 10.2. Notify trong hay sau critical section

Mặc định nên unlock rồi mới notify: lab dưới đây đo được trên một CPU cách đó nhanh hơn khoảng 1 µs mỗi vòng chuyền lượt, còn trên hai CPU nó chậm hơn không quá 80 ns. Notifier có thể notify khi còn giữ mutex, gọi là `inside`, hoặc ngay sau khi unlock, gọi là `after`. Cả hai đều không làm mất tín hiệu, miễn là dữ liệu được đổi khi giữ mutex (mục 4.2). POSIX cho phép cả hai, nhưng nói rằng nếu cần hành vi lập lịch dự đoán được thì phải giữ mutex khi gọi ([POSIX, DESCRIPTION](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_broadcast.html#tag_17_421_03)). cppreference thì coi việc giữ mutex lúc notify là làm chậm vô ích: thread vừa thức sẽ chặn ngay trên mutex. Trừ khi cài đặt chuyển thẳng thread đó sang hàng chờ của mutex ([cppreference, `notify_one`, Notes](https://en.cppreference.com/w/cpp/thread/condition_variable/notify_one.html#Notes)). glibc 2.35 không chuyển như vậy (mục 10.3).

Chương trình dưới đây cho hai thread chuyền lượt cho nhau 100000 vòng qua một mutex, một condvar và biến `turn`. Mỗi thread lock, chờ `turn == me`, đổi `turn`, rồi notify theo một trong hai cách. Một vòng gồm hai lần chuyền lượt. Biến thể `inside` đếm thêm `collide`. Ngay trước `unlock()`, notifier đọc `__wrefs >> 3` trước và sau `notify_one`, và đếm những lần số này từ khác 0 về 0. Khi đó thread vừa thức đã qua bước 9 của wait (mục 6.2) và đang đi lock mutex, trong khi notifier còn giữ nó. Mỗi thread đọc số lần đổi ngữ cảnh của chính nó bằng `getrusage(RUSAGE_THREAD)` trước và sau vòng lặp. Chương trình chạy hai cấu hình: hai thread trên CPU 2 và CPU 4, và cả hai trên CPU 2. Mỗi cấu hình được gọi 5 lần, mỗi lần 5 lần chạy, và một script Python tổng hợp các lần gọi. Phần cuối chạy lại dưới strace, và một script Python khác đếm lời gọi futex theo từng futex word:

<details>
<summary>Code (notify_place.cpp)</summary>

```cpp
// Shows the cost of notify_one while holding the mutex ("inside") versus
// after unlocking it ("after") in a two-thread ping-pong over one
// std::mutex, one std::condition_variable and a turn variable, counts
// how often the woken thread reaches the mutex before the notifier unlocks,
// and the voluntary and involuntary context switches of each thread.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread notify_place.cpp -o /tmp/notify_place
//   /tmp/notify_place time <cpu0> <cpu1> <rounds>   5 runs per variant
//   /tmp/notify_place one <variant> <cpu0> <cpu1> <rounds>   for strace
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>

using clk = std::chrono::steady_clock;

alignas(64) static std::mutex m;
alignas(64) static std::condition_variable cv;
alignas(64) static int turn = 0;
alignas(64) static std::atomic<int> ready{0};
alignas(64) static std::atomic<bool> go{false};

struct result {
    int cpu = -1;
    long nvcsw = 0;
    long nivcsw = 0;
    long collide = 0;
};

static rusage usage_now() {
    rusage u;
    getrusage(RUSAGE_THREAD, &u);
    return u;
}

static void player(int me, int cpu, long rounds, bool inside, result* res) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
    res->cpu = sched_getcpu();
    ready.fetch_add(1);
    while (!go.load()) {
    }
    rusage first = usage_now();
    for (long i = 0; i < rounds; ++i) {
        std::unique_lock<std::mutex> lock(m);
        cv.wait(lock, [&] { return turn == me; });
        turn = 1 - me;
        if (inside) {
            // collide: the woken waiter already left __wrefs and goes for m
            // while this thread still holds m (pthread_cond_wait.c:603-607).
            unsigned* wrefs = &cv.native_handle()->__data.__wrefs;
            unsigned before = __atomic_load_n(wrefs, __ATOMIC_RELAXED) >> 3;
            cv.notify_one();
            if (before != 0 && __atomic_load_n(wrefs, __ATOMIC_RELAXED) >> 3 == 0) res->collide++;
            lock.unlock();
        } else {
            lock.unlock();
            cv.notify_one();
        }
    }
    rusage last = usage_now();
    res->nvcsw = last.ru_nvcsw - first.ru_nvcsw;
    res->nivcsw = last.ru_nivcsw - first.ru_nivcsw;
}

struct run_out {
    double rt_ns;
    result r0, r1;
};

static run_out run(bool inside, int cpu0, int cpu1, long rounds) {
    turn = 0;
    ready = 0;
    go = false;
    run_out o;
    std::thread t0(player, 0, cpu0, rounds, inside, &o.r0);
    std::thread t1(player, 1, cpu1, rounds, inside, &o.r1);
    while (ready.load() != 2) {
    }
    auto start = clk::now();
    go = true;
    t0.join();
    t1.join();
    auto end = clk::now();
    o.rt_ns = std::chrono::duration<double, std::nano>(end - start).count() / rounds;
    return o;
}

static std::string read_line(const std::string& path) {
    std::ifstream f(path);
    std::string s;
    std::getline(f, s);
    return s;
}

static std::string load3() {
    std::ifstream f("/proc/loadavg");
    std::string a, b, c;
    f >> a >> b >> c;
    return a + " " + b + " " + c;
}

static void conditions(int cpu0, int cpu1) {
    std::printf("ac=%s no_turbo=%s loadavg %s\n",
                read_line("/sys/class/power_supply/AC/online").c_str(),
                read_line("/sys/devices/system/cpu/intel_pstate/no_turbo").c_str(),
                load3().c_str());
    for (int c : {cpu0, cpu1}) {
        std::string base = "/sys/devices/system/cpu/cpu" + std::to_string(c) + "/cpufreq/";
        std::printf("cpu%d (P-core) governor=%s epp=%s\n", c,
                    read_line(base + "scaling_governor").c_str(),
                    read_line(base + "energy_performance_preference").c_str());
    }
}

static double med(double* v, int n, double* lo, double* hi) {
    std::sort(v, v + n);
    *lo = v[0];
    *hi = v[n - 1];
    return v[n / 2];
}

static const char* names[2] = {"inside", "after"};
static const int runs = 5;

static void time_mode(int cpu0, int cpu1, long rounds) {
    double rt[2][runs], c0[2][runs], c1[2][runs], i0[2][runs], i1[2][runs];
    std::printf("run variant cpus  rt_ns  nvcsw t0  nvcsw t1  nivcsw t0  nivcsw t1  collide\n");
    for (int r = 0; r < runs; ++r) {
        for (int v = 0; v < 2; ++v) {
            run_out o = run(v == 0, cpu0, cpu1, rounds);
            rt[v][r] = o.rt_ns;
            c0[v][r] = double(o.r0.nvcsw) / rounds;
            c1[v][r] = double(o.r1.nvcsw) / rounds;
            i0[v][r] = double(o.r0.nivcsw) / rounds;
            i1[v][r] = double(o.r1.nivcsw) / rounds;
            std::printf("%d   %-7s %d,%d %6.0f  %8ld  %8ld  %9ld  %9ld  %7ld\n", r + 1, names[v],
                        o.r0.cpu, o.r1.cpu, o.rt_ns, o.r0.nvcsw, o.r1.nvcsw, o.r0.nivcsw,
                        o.r1.nivcsw, o.r0.collide + o.r1.collide);
        }
    }
    std::printf("%d runs x %ld round trips: median (min-max)\n", runs, rounds);
    for (int v = 0; v < 2; ++v) {
        double lo[5], hi[5];
        double a = med(rt[v], runs, &lo[0], &hi[0]);
        double b = med(c0[v], runs, &lo[1], &hi[1]);
        double c = med(c1[v], runs, &lo[2], &hi[2]);
        double d = med(i0[v], runs, &lo[3], &hi[3]);
        double e = med(i1[v], runs, &lo[4], &hi[4]);
        std::printf("%-7s rt %.0f (%.0f-%.0f) ns, nvcsw per rt t0 %.3f (%.3f-%.3f) t1 %.3f (%.3f-%.3f)\n",
                    names[v], a, lo[0], hi[0], b, lo[1], hi[1], c, lo[2], hi[2]);
        std::printf("%-7s nivcsw per rt t0 %.3f (%.3f-%.3f) t1 %.3f (%.3f-%.3f)\n", names[v], d,
                    lo[3], hi[3], e, lo[4], hi[4]);
    }
}

int main(int argc, char** argv) {
    if (argc == 6 && std::strcmp(argv[1], "one") == 0) {
        bool inside = std::strcmp(argv[2], "inside") == 0;
        int cpu0 = std::atoi(argv[3]);
        int cpu1 = std::atoi(argv[4]);
        long rounds = std::atol(argv[5]);
        pthread_cond_t* c = cv.native_handle();
        std::printf("mutex %p g_signals %p %p\n", (void*)m.native_handle(),
                    (void*)&c->__data.__g_signals[0], (void*)&c->__data.__g_signals[1]);
        std::fflush(stdout);
        run_out o = run(inside, cpu0, cpu1, rounds);
        std::printf("%s rounds %ld cpus %d,%d rt %.0f ns collide %ld\n", names[inside ? 0 : 1],
                    rounds, o.r0.cpu, o.r1.cpu, o.rt_ns, o.r0.collide + o.r1.collide);
        return 0;
    }
    if (argc != 5) return 2;
    int cpu0 = std::atoi(argv[2]);
    int cpu1 = std::atoi(argv[3]);
    long rounds = std::atol(argv[4]);
    if (std::strcmp(argv[1], "time") != 0) return 2;
    conditions(cpu0, cpu1);
    time_mode(cpu0, cpu1, rounds);
    return 0;
}
```

</details>

<details>
<summary>Code (place_sum.py)</summary>

```python
# Reads the output files of several "/tmp/notify_place time" invocations and
# summarizes them per CPU pair and variant: the median round trip of each
# invocation, inside minus after per invocation, collide, and the voluntary
# and involuntary switches of both threads per hand-off (2 per round trip).
#   python3 place_sum.py <file> ...
import re
import statistics
import sys
from collections import defaultdict

row = re.compile(r"^\d+\s+(inside|after)\s+(\d+,\d+)\s+" + r"\s+".join([r"(\d+)"] * 6) + r"$")
inv = defaultdict(list)
runs = defaultdict(list)
for path in sys.argv[1:]:
    text = open(path).read()
    rounds = int(re.search(r"x (\d+) round trips", text).group(1))
    rt = defaultdict(list)
    for line in text.splitlines():
        m = row.match(line)
        if not m:
            continue
        var, cpus = m.group(1), m.group(2)
        ns, v0, v1, i0, i1, col = map(int, m.groups()[2:])
        rt[(cpus, var)].append(ns)
        h = 2 * rounds
        runs[(cpus, var)].append(((v0 + v1) / h, (i0 + i1) / h, col / h, col, v0 + v1 + i0 + i1 - h - 2 * col, i0 + i1 - col))
    for k, v in rt.items():
        inv[k].append(statistics.median(v))


def mm(v, f):
    return f"{f % statistics.median(v)} ({f % min(v)}-{f % max(v)})"


for cpus in sorted({k[0] for k in inv}, reverse=True):
    n = len(inv[(cpus, "inside")])
    print(f"cpus {cpus}: {n} invocations x 5 runs, median (min-max)")
    for var in ("inside", "after"):
        print(f"  {var:6} rt per invocation: {' '.join('%.0f' % x for x in inv[(cpus, var)])} ns")
        print(f"  {var:6} rt over invocations: {mm(inv[(cpus, var)], '%.0f')} ns")
    d = [a - b for a, b in zip(inv[(cpus, "inside")], inv[(cpus, "after")])]
    print(f"  inside - after per invocation: {' '.join('%+.0f' % x for x in d)} ns")
    for var in ("inside", "after"):
        r = runs[(cpus, var)]
        print(f"  {var:6} per hand-off over {len(r)} runs: nvcsw {mm([x[0] for x in r], '%.3f')}"
              f" nivcsw {mm([x[1] for x in r], '%.3f')}")
    r = runs[(cpus, "inside")]
    print(f"  inside collide per run {min(x[3] for x in r)}-{max(x[3] for x in r)},"
          f" per hand-off {mm([x[2] for x in r], '%.4f')}")
    a, b = cpus.split(",")
    if a == b:
        print(f"  inside nivcsw - collide per run: {min(x[5] for x in r)} to {max(x[5] for x in r)}")
        print(f"  inside nvcsw + nivcsw - hand-offs - 2 * collide per run:"
              f" {min(x[4] for x in r)} to {max(x[4] for x in r)}")
        r = runs[(cpus, "after")]
        print(f"  after  nvcsw + nivcsw - hand-offs per run: {min(x[4] for x in r)} to {max(x[4] for x in r)}")
```

</details>

<details>
<summary>Code (futex_split.py)</summary>

```python
# Splits the futex calls of one strace -f log by futex word, operation and
# result, and divides by the number of round trips. Then derived counts:
# wait exits through the futex (g_signals WAIT 0 + EAGAIN), signals to a
# registered waiter (all g_signals WAKE), the signals whose waiter left
# wait before its futex call (the difference), and the mutex calls. Last,
# the most common sequences of one thread's futex calls that end with a
# futex wait on g_signals.
#   python3 futex_split.py <program stdout> <strace log>
import re
import sys
from collections import Counter, defaultdict

out = open(sys.argv[1]).read().split()
mutex, sig0, sig1 = out[1], out[3], out[4]
rounds = int(out[out.index("rounds") + 1])
word = {mutex: "mutex", sig0: "g_signals[0]", sig1: "g_signals[1]"}

call = re.compile(r"^(\d+) futex\((0x[0-9a-f]+), (\w+)")
result = re.compile(r"\)\s+= (-?\d+)(?: (E\w+))?")
pending = {}
counts = Counter()
seq = defaultdict(list)
for line in open(sys.argv[2]):
    pid = line.split()[0]
    m = call.match(line)
    if m:
        name = word.get(m.group(2), "other")
        op = m.group(3).replace("FUTEX_", "").replace("_PRIVATE", "").replace("_BITSET", "")
        if "unfinished" in line:
            pending[pid] = (name, op)
            continue
    elif "resumed" in line and pid in pending:
        name, op = pending.pop(pid)
    else:
        continue
    r = result.search(line)
    res = r.group(2) or r.group(1)
    counts[(name, op, res)] += 1
    if name != "other":
        seq[pid].append(f"{name[:9]} {op} {res}")

print(f"{out[out.index('rounds') - 1]}: {rounds} round trips")
print(f"{'word':13} {'op':5} {'result':7} {'calls':>7} {'per rt':>7}")
total = 0
for (name, op, res), n in sorted(counts.items()):
    total += n
    print(f"{name:13} {op:5} {res:7} {n:7} {n / rounds:7.3f}")
print(f"{'total':27} {total:7} {total / rounds:7.3f}")

collide = int(out[out.index("collide") + 1])
g = ("g_signals[0]", "g_signals[1]")
via = sum(n for (w, op, res), n in counts.items() if w in g and op == "WAIT" and res in ("0", "EAGAIN"))
sig = sum(n for (w, op, res), n in counts.items() if w in g and op == "WAKE")
mw0 = counts[("mutex", "WAKE", "0")]
mw = sum(n for (w, op, res), n in counts.items() if w == "mutex" and op == "WAKE")
mwait = sum(n for (w, op, res), n in counts.items() if w == "mutex" and op == "WAIT")
print(f"{'derived':27} {'calls':>7} {'per rt':>7}")
for label, n in [("wait exits through futex", via), ("signals to a waiter", sig),
                 ("wait exits before futex", sig - via), ("mutex WAKE 0", mw0), ("mutex WAKE all", mw),
                 ("mutex WAKE all - signals", mw - sig), ("mutex WAIT all", mwait), ("collide", collide)]:
    print(f"{label:27} {n:7} {n / rounds:7.3f}")

segs = Counter()
for calls in seq.values():
    cur = []
    for c in calls:
        cur.append(c)
        if c.startswith("g_signals WAIT"):
            segs[", ".join(cur)] += 1
            cur = []
print(f"{'count':>7} {'per rt':>7}  most common call sequences of one thread ending with a g_signals WAIT")
for k, n in segs.most_common(3):
    print(f"{n:7} {n / rounds:7.3f}  {k}")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread notify_place.cpp -o /tmp/notify_place
/tmp/notify_place time 2 4 100000 | tee two1.txt
# -> ac=1 no_turbo=0 loadavg 2.39 2.35 2.46
# -> cpu2 (P-core) governor=powersave epp=balance_performance
# -> cpu4 (P-core) governor=powersave epp=balance_performance
# -> run variant cpus  rt_ns  nvcsw t0  nvcsw t1  nivcsw t0  nivcsw t1  collide
# -> 1   inside  2,4   3989     99972     99949          0          0       44
# -> 1   after   2,4   3873     99965     99940          0          0        0
# -> 2   inside  2,4   3814     99971     99942          0          0       49
# -> 2   after   2,4   3852     99957     99907          0          0        0
# -> 3   inside  2,4   3880     99999     99963          0          0       41
# -> 3   after   2,4   3904     99965     99924          0          0        0
# -> 4   inside  2,4   3803     99989     99941          0          0       53
# -> 4   after   2,4   3860     99948     99918          0          0        0
# -> 5   inside  2,4   3804     99963     99912          0          0       68
# -> 5   after   2,4   3855     99945     99909          0          1        0
# -> 5 runs x 100000 round trips: median (min-max)
# -> inside  rt 3814 (3803-3989) ns, nvcsw per rt t0 1.000 (1.000-1.000) t1 0.999 (0.999-1.000)
# -> inside  nivcsw per rt t0 0.000 (0.000-0.000) t1 0.000 (0.000-0.000)
# -> after   rt 3860 (3852-3904) ns, nvcsw per rt t0 1.000 (0.999-1.000) t1 0.999 (0.999-0.999)
# -> after   nivcsw per rt t0 0.000 (0.000-0.000) t1 0.000 (0.000-0.000)
/tmp/notify_place time 2 2 100000 | tee one1.txt
# -> ac=1 no_turbo=0 loadavg 2.39 2.35 2.46
# -> cpu2 (P-core) governor=powersave epp=balance_performance
# -> cpu2 (P-core) governor=powersave epp=balance_performance
# -> run variant cpus  rt_ns  nvcsw t0  nvcsw t1  nivcsw t0  nivcsw t1  collide
# -> 1   inside  2,2   2896    120247    124524      27020      22745    47268
# -> 1   after   2,2   1991     78243     81621      21756      18379        0
# -> 2   inside  2,2   2768    114376    118809      21336      16904    35713
# -> 2   after   2,2   1995     81637     78103      18362      21896        0
# -> 3   inside  2,2   2935    121594    125661      28009      23944    49604
# -> 3   after   2,2   2043     80566     84327      19433      15673        0
# -> 4   inside  2,2   2825    117469    121674      24137      19934    41607
# -> 4   after   2,2   1976     75682     80384      24317      19616        0
# -> 5   inside  2,2   2901    119412    123892      26612      22133    46025
# -> 5   after   2,2   2017     78193     82223      21806      17777        0
# -> 5 runs x 100000 round trips: median (min-max)
# -> inside  rt 2896 (2768-2935) ns, nvcsw per rt t0 1.194 (1.144-1.216) t1 1.239 (1.188-1.257)
# -> inside  nivcsw per rt t0 0.266 (0.213-0.280) t1 0.221 (0.169-0.239)
# -> after   rt 1995 (1976-2043) ns, nvcsw per rt t0 0.782 (0.757-0.816) t1 0.816 (0.781-0.843)
# -> after   nivcsw per rt t0 0.218 (0.184-0.243) t1 0.184 (0.157-0.219)
/tmp/notify_place time 2 4 100000 | tee two2.txt
# -> ac=1 no_turbo=0 loadavg 2.52 2.38 2.46
# -> cpu2 (P-core) governor=powersave epp=balance_performance
# -> cpu4 (P-core) governor=powersave epp=balance_performance
# -> run variant cpus  rt_ns  nvcsw t0  nvcsw t1  nivcsw t0  nivcsw t1  collide
# -> 1   inside  2,4   3947     99947     99942          0          0       60
# -> 1   after   2,4   3881     99940     99920          0          0        0
# -> 2   inside  2,4   3831     99957     99961          0          0       63
# -> 2   after   2,4   3891     99943     99938          0          0        0
# -> 3   inside  2,4   3828     99931     99937          0          0       85
# -> 3   after   2,4   4110     99952     99954          0          0        0
# -> 4   inside  2,4   3920     99943     99948          0          0       62
# -> 4   after   2,4   3923     99905     99919          0          0        0
# -> 5   inside  2,4   3843     99961     99966          1          0       56
# -> 5   after   2,4   3929     99972     99970          0          0        0
# -> 5 runs x 100000 round trips: median (min-max)
# -> inside  rt 3843 (3828-3947) ns, nvcsw per rt t0 0.999 (0.999-1.000) t1 0.999 (0.999-1.000)
# -> inside  nivcsw per rt t0 0.000 (0.000-0.000) t1 0.000 (0.000-0.000)
# -> after   rt 3923 (3881-4110) ns, nvcsw per rt t0 0.999 (0.999-1.000) t1 0.999 (0.999-1.000)
# -> after   nivcsw per rt t0 0.000 (0.000-0.000) t1 0.000 (0.000-0.000)
/tmp/notify_place time 2 2 100000 | tee one2.txt
# -> ac=1 no_turbo=0 loadavg 2.56 2.39 2.47
# -> cpu2 (P-core) governor=powersave epp=balance_performance
# -> cpu2 (P-core) governor=powersave epp=balance_performance
# -> run variant cpus  rt_ns  nvcsw t0  nvcsw t1  nivcsw t0  nivcsw t1  collide
# -> 1   inside  2,2   3105    125500    129878      32307      27930    57808
# -> 1   after   2,2   2035     80910     77257      19090      22742        0
# -> 2   inside  2,2   3026    123076    126973      29198      25302    52275
# -> 2   after   2,2   2051     78716     82320      21283      17680        0
# -> 3   inside  2,2   3097    125855    130114      32699      28441    58555
# -> 3   after   2,2   2048     77791     81215      22210      18786        0
# -> 4   inside  2,2   2941    119544    124085      26719      22178    46263
# -> 4   after   2,2   2079     80862     84885      19138      15116        0
# -> 5   inside  2,2   2916    119125    123845      26462      21744    45588
# -> 5   after   2,2   2046     78382     82052      21618      17948        0
# -> 5 runs x 100000 round trips: median (min-max)
# -> inside  rt 3026 (2916-3105) ns, nvcsw per rt t0 1.231 (1.191-1.259) t1 1.270 (1.238-1.301)
# -> inside  nivcsw per rt t0 0.292 (0.265-0.327) t1 0.253 (0.217-0.284)
# -> after   rt 2048 (2035-2079) ns, nvcsw per rt t0 0.787 (0.778-0.809) t1 0.821 (0.773-0.849)
# -> after   nivcsw per rt t0 0.213 (0.191-0.222) t1 0.179 (0.151-0.227)
/tmp/notify_place time 2 4 100000 | tee two3.txt
# -> ac=1 no_turbo=0 loadavg 2.56 2.39 2.47
# -> cpu2 (P-core) governor=powersave epp=balance_performance
# -> cpu4 (P-core) governor=powersave epp=balance_performance
# -> run variant cpus  rt_ns  nvcsw t0  nvcsw t1  nivcsw t0  nivcsw t1  collide
# -> 1   inside  2,4   3940     99971     99956          1          0       40
# -> 1   after   2,4   3913     99934     99941          1          0        0
# -> 2   inside  2,4   3854     99968     99956          0          1       74
# -> 2   after   2,4   3926     99946     99952          2          1        0
# -> 3   inside  2,4   3852     99920     99936          1          0       89
# -> 3   after   2,4   3934     99944     99936          0          0        0
# -> 4   inside  2,4   3841     99885     99916          1          0       88
# -> 4   after   2,4   3981     99927     99923          1          0        0
# -> 5   inside  2,4   3863     99942     99949          0          0       86
# -> 5   after   2,4   3956     99947     99951          1          0        0
# -> 5 runs x 100000 round trips: median (min-max)
# -> inside  rt 3854 (3841-3940) ns, nvcsw per rt t0 0.999 (0.999-1.000) t1 0.999 (0.999-1.000)
# -> inside  nivcsw per rt t0 0.000 (0.000-0.000) t1 0.000 (0.000-0.000)
# -> after   rt 3934 (3913-3981) ns, nvcsw per rt t0 0.999 (0.999-0.999) t1 0.999 (0.999-1.000)
# -> after   nivcsw per rt t0 0.000 (0.000-0.000) t1 0.000 (0.000-0.000)
/tmp/notify_place time 2 2 100000 | tee one3.txt
# -> ac=1 no_turbo=0 loadavg 2.67 2.42 2.48
# -> cpu2 (P-core) governor=powersave epp=balance_performance
# -> cpu2 (P-core) governor=powersave epp=balance_performance
# -> run variant cpus  rt_ns  nvcsw t0  nvcsw t1  nivcsw t0  nivcsw t1  collide
# -> 1   inside  2,2   3167    125206    129234      31608      27583    56815
# -> 1   after   2,2   2062     76806     80284      23193      19716        0
# -> 2   inside  2,2   3031    119959    124293      26784      22452    46744
# -> 2   after   2,2   2092     81485     77323      18514      22677        0
# -> 3   inside  2,2   3112    123146    127331      29816      25632    52961
# -> 3   after   2,2   2040     75349     79412      24651      20589        0
# -> 4   inside  2,2   3057    122127    126579      29092      24642    51220
# -> 4   after   2,2   2063     77093     80587      22908      19414        0
# -> 5   inside  2,2   3020    120685    124958      27391      23119    48076
# -> 5   after   2,2   2048     76013     80122      23987      19880        0
# -> 5 runs x 100000 round trips: median (min-max)
# -> inside  rt 3057 (3020-3167) ns, nvcsw per rt t0 1.221 (1.200-1.252) t1 1.266 (1.243-1.292)
# -> inside  nivcsw per rt t0 0.291 (0.268-0.316) t1 0.246 (0.225-0.276)
# -> after   rt 2062 (2040-2092) ns, nvcsw per rt t0 0.768 (0.753-0.815) t1 0.801 (0.773-0.806)
# -> after   nivcsw per rt t0 0.232 (0.185-0.247) t1 0.199 (0.194-0.227)
/tmp/notify_place time 2 4 100000 | tee two4.txt
# -> ac=1 no_turbo=0 loadavg 2.67 2.42 2.48
# -> cpu2 (P-core) governor=powersave epp=balance_performance
# -> cpu4 (P-core) governor=powersave epp=balance_performance
# -> run variant cpus  rt_ns  nvcsw t0  nvcsw t1  nivcsw t0  nivcsw t1  collide
# -> 1   inside  2,4   4038     99962     99969          0          0       58
# -> 1   after   2,4   3930     99951     99946          1          1        0
# -> 2   inside  2,4   3860     99959     99971          0          0       45
# -> 2   after   2,4   3943     99949     99952          1          0        0
# -> 3   inside  2,4   3874     99942     99948          0          1       68
# -> 3   after   2,4   3943     99939     99939          0          2        0
# -> 4   inside  2,4   3910     99947     99961          1          0       72
# -> 4   after   2,4   4008     99939     99959          0          0        0
# -> 5   inside  2,4   3879     99961     99969          0          0       58
# -> 5   after   2,4   3989     99914     99924          0          1        0
# -> 5 runs x 100000 round trips: median (min-max)
# -> inside  rt 3879 (3860-4038) ns, nvcsw per rt t0 1.000 (0.999-1.000) t1 1.000 (0.999-1.000)
# -> inside  nivcsw per rt t0 0.000 (0.000-0.000) t1 0.000 (0.000-0.000)
# -> after   rt 3943 (3930-4008) ns, nvcsw per rt t0 0.999 (0.999-1.000) t1 0.999 (0.999-1.000)
# -> after   nivcsw per rt t0 0.000 (0.000-0.000) t1 0.000 (0.000-0.000)
/tmp/notify_place time 2 2 100000 | tee one4.txt
# -> ac=1 no_turbo=0 loadavg 2.70 2.43 2.48
# -> cpu2 (P-core) governor=powersave epp=balance_performance
# -> cpu2 (P-core) governor=powersave epp=balance_performance
# -> run variant cpus  rt_ns  nvcsw t0  nvcsw t1  nivcsw t0  nivcsw t1  collide
# -> 1   inside  2,2   3214    129339    125577      27950      31712    57290
# -> 1   after   2,2   2100     78860     82440      21139      17560        0
# -> 2   inside  2,2   3017    119702    124060      26661      22303    46363
# -> 2   after   2,2   2112     79554     82872      20445      17128        0
# -> 3   inside  2,2   3019    119296    123529      25926      21694    45223
# -> 3   after   2,2   2072     80611     76467      19389      23532        0
# -> 4   inside  2,2   2973    118075    122280      24763      20560    42839
# -> 4   after   2,2   2112     82255     78537      17745      21463        0
# -> 5   inside  2,2   2997    118834    122877      25305      21263    44140
# -> 5   after   2,2   2111     78473     81994      21526      18006        0
# -> 5 runs x 100000 round trips: median (min-max)
# -> inside  rt 3017 (2973-3214) ns, nvcsw per rt t0 1.193 (1.181-1.293) t1 1.235 (1.223-1.256)
# -> inside  nivcsw per rt t0 0.259 (0.248-0.280) t1 0.217 (0.206-0.317)
# -> after   rt 2111 (2072-2112) ns, nvcsw per rt t0 0.796 (0.785-0.823) t1 0.820 (0.765-0.829)
# -> after   nivcsw per rt t0 0.204 (0.177-0.215) t1 0.180 (0.171-0.235)
/tmp/notify_place time 2 4 100000 | tee two5.txt
# -> ac=1 no_turbo=0 loadavg 2.72 2.44 2.48
# -> cpu2 (P-core) governor=powersave epp=balance_performance
# -> cpu4 (P-core) governor=powersave epp=balance_performance
# -> run variant cpus  rt_ns  nvcsw t0  nvcsw t1  nivcsw t0  nivcsw t1  collide
# -> 1   inside  2,4   4054     99964     99980          0          0       51
# -> 1   after   2,4   3980     99955     99974          0          0        0
# -> 2   inside  2,4   3876     99936     99944          0          0       70
# -> 2   after   2,4   3948     99940     99935          0          0        0
# -> 3   inside  2,4   3857     99920     99939          0          0       86
# -> 3   after   2,4   3952     99937     99949          0          0        0
# -> 4   inside  2,4   3883     99944     99960          2          0       56
# -> 4   after   2,4   3931     99931     99921          0          0        0
# -> 5   inside  2,4   3873     99940     99950          0          1       60
# -> 5   after   2,4   3970     99937     99949          0          0        0
# -> 5 runs x 100000 round trips: median (min-max)
# -> inside  rt 3876 (3857-4054) ns, nvcsw per rt t0 0.999 (0.999-1.000) t1 1.000 (0.999-1.000)
# -> inside  nivcsw per rt t0 0.000 (0.000-0.000) t1 0.000 (0.000-0.000)
# -> after   rt 3952 (3931-3980) ns, nvcsw per rt t0 0.999 (0.999-1.000) t1 0.999 (0.999-1.000)
# -> after   nivcsw per rt t0 0.000 (0.000-0.000) t1 0.000 (0.000-0.000)
/tmp/notify_place time 2 2 100000 | tee one5.txt
# -> ac=1 no_turbo=0 loadavg 2.74 2.45 2.48
# -> cpu2 (P-core) governor=powersave epp=balance_performance
# -> cpu2 (P-core) governor=powersave epp=balance_performance
# -> run variant cpus  rt_ns  nvcsw t0  nvcsw t1  nivcsw t0  nivcsw t1  collide
# -> 1   inside  2,2   3097    120235    124027      26228      22437    46464
# -> 1   after   2,2   2123     81237     78058      18763      21941        0
# -> 2   inside  2,2   2974    115510    119619      22029      17923    37540
# -> 2   after   2,2   2135     77660     81430      22339      18571        0
# -> 3   inside  2,2   2952    113699    118169      20778      16309    34478
# -> 3   after   2,2   2131     78015     81949      21984      18051        0
# -> 4   inside  2,2   2948    115433    119695      22160      17899    37593
# -> 4   after   2,2   2154     78790     82921      21210      17079        0
# -> 5   inside  2,2   3017    117858    121749      24127      20237    41986
# -> 5   after   2,2   2121     77193     80700      22806      19300        0
# -> 5 runs x 100000 round trips: median (min-max)
# -> inside  rt 2974 (2948-3097) ns, nvcsw per rt t0 1.155 (1.137-1.202) t1 1.197 (1.182-1.240)
# -> inside  nivcsw per rt t0 0.222 (0.208-0.262) t1 0.179 (0.163-0.224)
# -> after   rt 2131 (2121-2154) ns, nvcsw per rt t0 0.780 (0.772-0.812) t1 0.814 (0.781-0.829)
# -> after   nivcsw per rt t0 0.220 (0.188-0.228) t1 0.186 (0.171-0.219)
python3 place_sum.py two1.txt two2.txt two3.txt two4.txt two5.txt one1.txt one2.txt one3.txt one4.txt one5.txt
# -> cpus 2,4: 5 invocations x 5 runs, median (min-max)
# ->   inside rt per invocation: 3814 3843 3854 3879 3876 ns
# ->   inside rt over invocations: 3854 (3814-3879) ns
# ->   after  rt per invocation: 3860 3923 3934 3943 3952 ns
# ->   after  rt over invocations: 3934 (3860-3952) ns
# ->   inside - after per invocation: -46 -80 -80 -64 -76 ns
# ->   inside per hand-off over 25 runs: nvcsw 1.000 (0.999-1.000) nivcsw 0.000 (0.000-0.000)
# ->   after  per hand-off over 25 runs: nvcsw 0.999 (0.999-1.000) nivcsw 0.000 (0.000-0.000)
# ->   inside collide per run 40-89, per hand-off 0.0003 (0.0002-0.0004)
# -> cpus 2,2: 5 invocations x 5 runs, median (min-max)
# ->   inside rt per invocation: 2896 3026 3057 3017 2974 ns
# ->   inside rt over invocations: 3017 (2896-3057) ns
# ->   after  rt per invocation: 1995 2048 2062 2111 2131 ns
# ->   after  rt over invocations: 2062 (1995-2131) ns
# ->   inside - after per invocation: +901 +978 +995 +906 +843 ns
# ->   inside per hand-off over 25 runs: nvcsw 1.219 (1.159-1.280) nivcsw 0.244 (0.185-0.306)
# ->   after  per hand-off over 25 runs: nvcsw 0.799 (0.774-0.829) nivcsw 0.201 (0.171-0.226)
# ->   inside collide per run 34478-58555, per hand-off 0.2318 (0.1724-0.2928)
# ->   inside nivcsw - collide per run: 2201 to 2720
# ->   inside nvcsw + nivcsw - hand-offs - 2 * collide per run: -2 to 3
# ->   after  nvcsw + nivcsw - hand-offs per run: -2 to 2
LC_ALL=C strace -f -o st_inside.txt -e trace=futex /tmp/notify_place one inside 2 4 20000 > out_inside.txt; cat out_inside.txt; python3 futex_split.py out_inside.txt st_inside.txt
# -> mutex 0x58691e7ae180 g_signals 0x58691e7ae168 0x58691e7ae16c
# -> inside rounds 20000 cpus 2,4 rt 53015 ns collide 9583
# -> inside: 20000 round trips
# -> word          op    result    calls  per rt
# -> g_signals[0]  WAIT  0          5489   0.274
# -> g_signals[0]  WAIT  EAGAIN     4492   0.225
# -> g_signals[0]  WAKE  0          4493   0.225
# -> g_signals[0]  WAKE  1          5489   0.274
# -> g_signals[1]  WAIT  0          4126   0.206
# -> g_signals[1]  WAIT  EAGAIN     5855   0.293
# -> g_signals[1]  WAKE  0          5855   0.293
# -> g_signals[1]  WAKE  1          4126   0.206
# -> mutex         WAIT  0           602   0.030
# -> mutex         WAIT  EAGAIN     8984   0.449
# -> mutex         WAKE  0         20239   1.012
# -> mutex         WAKE  1           602   0.030
# -> other         WAIT  0             1   0.000
# -> total                         70353   3.518
# -> derived                       calls  per rt
# -> wait exits through futex      19962   0.998
# -> signals to a waiter           19963   0.998
# -> wait exits before futex           1   0.000
# -> mutex WAKE 0                  20239   1.012
# -> mutex WAKE all                20841   1.042
# -> mutex WAKE all - signals        878   0.044
# -> mutex WAIT all                 9586   0.479
# -> collide                        9583   0.479
# ->   count  per rt  most common call sequences of one thread ending with a g_signals WAIT
# ->    8842   0.442  g_signals WAKE 0, mutex WAKE 0, g_signals WAIT 0
# ->    8318   0.416  mutex WAIT EAGAIN, mutex WAKE 0, g_signals WAKE 1, g_signals WAIT EAGAIN
# ->     608   0.030  mutex WAKE 0, g_signals WAKE 1, g_signals WAIT EAGAIN
LC_ALL=C strace -f -o st_after.txt -e trace=futex /tmp/notify_place one after 2 4 20000 > out_after.txt; cat out_after.txt; python3 futex_split.py out_after.txt st_after.txt
# -> mutex 0x5fa6bd018180 g_signals 0x5fa6bd018168 0x5fa6bd01816c
# -> after rounds 20000 cpus 2,4 rt 87531 ns collide 0
# -> after: 20000 round trips
# -> word          op    result    calls  per rt
# -> g_signals[0]  WAIT  0         14631   0.732
# -> g_signals[0]  WAIT  EAGAIN      668   0.033
# -> g_signals[0]  WAKE  0           899   0.045
# -> g_signals[0]  WAKE  1         14631   0.732
# -> g_signals[1]  WAIT  0         14632   0.732
# -> g_signals[1]  WAIT  EAGAIN      673   0.034
# -> g_signals[1]  WAKE  0           897   0.045
# -> g_signals[1]  WAKE  1         14632   0.732
# -> mutex         WAIT  EAGAIN        6   0.000
# -> mutex         WAKE  0         31067   1.553
# -> other         WAIT  0             1   0.000
# -> total                         92737   4.637
# -> derived                       calls  per rt
# -> wait exits through futex      30604   1.530
# -> signals to a waiter           31059   1.553
# -> wait exits before futex         455   0.023
# -> mutex WAKE 0                  31067   1.553
# -> mutex WAKE all                31067   1.553
# -> mutex WAKE all - signals          8   0.000
# -> mutex WAIT all                    6   0.000
# -> collide                           0   0.000
# ->   count  per rt  most common call sequences of one thread ending with a g_signals WAIT
# ->   27554   1.378  mutex WAKE 0, g_signals WAKE 1, g_signals WAIT 0
# ->    1224   0.061  mutex WAKE 0, g_signals WAKE 1, g_signals WAIT EAGAIN
# ->     928   0.046  mutex WAKE 0, g_signals WAKE 0, g_signals WAIT 0
```

</details>

Cột `rt_ns` là thời gian một vòng. Kernel đếm một lần đổi ngữ cảnh vào `nvcsw` khi thread tự đi ngủ, và vào `nivcsw` khi thread còn chạy được nhưng bị thread khác giành CPU ([`core.c`, dòng 6651-6688](https://github.com/torvalds/linux/blob/v6.8/kernel/sched/core.c#L6651-L6688)). Script tổng hợp lấy trung vị `rt_ns` của từng lần gọi, rồi trung vị và min-max qua 5 lần gọi. Nó chia số lần đổi ngữ cảnh cho số lần chuyền lượt, 200000 mỗi lần chạy:

<div align="center">

| Cấu hình | `inside`, ns mỗi vòng | `after`, ns mỗi vòng | `inside` trừ `after`, từng lần gọi | `collide` mỗi lần chạy, trên 200000 notify | `nvcsw` mỗi lần chuyền lượt, `inside` và `after` | `nivcsw` mỗi lần chuyền lượt, `inside` và `after` |
|:---|---:|---:|---:|---:|:---|:---|
| CPU 2 và CPU 4 | 3854 (3814-3879) | 3934 (3860-3952) | -80 tới -46 ns | 40-89 (0.02-0.04%) | 1.000 và 0.999 | 0.000 và 0.000 |
| Cả hai trên CPU 2 | 3017 (2896-3057) | 2062 (1995-2131) | +843 tới +995 ns | 34478-58555 (17-29%) | 1.219 và 0.799 | 0.244 và 0.201 |

</div>

Giải thích phần đo không có strace:

- **Trên hai CPU, phần chênh nhỏ và chưa được giải thích.** Ở cả 5 lần gọi, `inside` có trung vị thấp hơn `after` 46-80 ns. Nhưng khoảng min-max qua các lần gọi chồng lên nhau, và lab không đo nguyên nhân. Thread được đánh thức chạy trên CPU kia, song song với notifier. Chỉ 40-89 trong 200000 lần notify là `collide`, nên thread thức gần như luôn tới mutex sau khi notifier đã unlock. Gần như mỗi lần chuyền lượt có một lần ngủ (`nvcsw` 1.000 và 0.999): thread vừa nhường lượt ngủ trong `wait` tới lượt sau. `nivcsw` chỉ là 0, 1 hoặc 2 mỗi thread mỗi lần chạy, và lab không truy vài lần đó.
- **Trên một CPU, `inside` chậm hơn 843-995 ns mỗi vòng ở cả 5 lần gọi.** Trên một CPU, thread thức chỉ trừ được `__wrefs` khi notifier không chạy, và `futex_wake` không ngủ. Vì vậy mỗi lần `collide` là một lần notifier bị giành CPU giữa `notify_one` và `unlock`, ở 23% số lần chuyền lượt (17-29%). Thread thức lock mutex, thấy mutex đang bị giữ, và ngủ trên mutex word. Notifier chạy lại, unlock, thấy giá trị 2 và gọi thêm một futex wake để đánh thức nó. Vì vậy mỗi lần chuyền lượt của `inside` có 1.219 lần ngủ và 0.244 lần bị giành CPU.
- **Đếm theo từng ca, hai cột khớp nhau.** Lần chuyền lượt không bị giành CPU có một lần ngủ. Mỗi lần `collide` thêm một lần bị giành CPU và một lần ngủ trên mutex. Đôi khi thread vừa được `unlock` đánh thức lại giành CPU của notifier lần nữa. Lần thứ hai đó đổi một lần ngủ thành một lần bị giành: notifier chạy lại thì `turn` đã là của nó, nên nó không ngủ. Cộng lại, `nvcsw + nivcsw` bằng số lần chuyền lượt cộng 2 × `collide`, và `nivcsw` trừ `collide` là số lần bị giành thứ hai. Script tổng hợp in hai số này: đẳng thức lệch -2 tới 3 mỗi lần chạy, và `nivcsw` lớn hơn `collide` 2201-2720 lần mỗi lần chạy. Lab không phân biệt lần bị giành thứ hai xảy ra lúc đánh thức hay ở tick.
- **Với `after`, mỗi lần chuyền lượt có đúng một lần đổi ngữ cảnh của notifier.** Ở 0.201 lần chuyền lượt, thread vừa thức giành CPU ngay sau `notify_one`. Nó thấy mutex rảnh, làm trọn lượt của mình, rồi notify khi notifier chưa vào lại `wait`, nên lần notify đó trả về ngay ở bước 1 của signal (mục 6.3). Khi notifier chạy lại, `turn` đã là của nó, nên nó không ngủ. Ở các lần chuyền lượt còn lại, notifier ngủ trong `wait` kế tiếp. Vì vậy `nvcsw + nivcsw` bằng số lần chuyền lượt, lệch -2 tới 2 mỗi lần chạy, và `nvcsw` là 1 - 0.201 = 0.799.
- **Cùng tỉ lệ bị giành CPU, tác dụng ngược nhau.** Notifier bị giành CPU ở 0.2318 lần chuyền lượt với `inside` (`collide`) và 0.201 với `after` (`nivcsw`). Ở `after`, lần bị giành bớt đi một lần ngủ. Ở `inside`, nó thêm một lần ngủ trên mutex và một futex wake. Điều đó khớp với chiều của phần chênh +843 tới +995 ns. Lab không đo riêng chi phí một lần đổi ngữ cảnh, nên không chia phần chênh ra từng phần.
- **Vì sao thread vừa thức được chạy ngay.** Theo source, EEVDF giành CPU cho thread vừa thức khi nó là thread sẽ được chọn kế tiếp ([`fair.c`, dòng 8337](https://github.com/torvalds/linux/blob/v6.8/kernel/sched/fair.c#L8337), mục 9 của [eevdf.md](../../os/linux/scheduler/eevdf/eevdf.md)). Lab không trace vì sao điều đó chỉ xảy ra ở một phần số lần đánh thức, cũng không giải thích vì sao t0 thường có `nivcsw` lớn hơn t1.

Giải thích phần chạy dưới strace:

- **strace quy lời gọi futex về từng futex word.** Dòng đầu in địa chỉ của mutex word và hai phần tử của `__g_signals`. strace dừng thread ở mỗi lần vào và ra syscall, nên một vòng trên hai CPU dài ra từ 3854-3934 ns lên 53015 ns ở `inside` và 87531 ns ở `after`. Hai lần chạy này chỉ dùng để quy lời gọi về từng word, không cho tỉ lệ tự nhiên. `WAIT` trên `__g_signals` là bước 6 của wait (mục 6.2), `WAIT` trên mutex là lock gặp mutex đang bị giữ, và `WAKE` là futex wake một thread. Kết quả của `WAKE` là số thread được đánh thức. `EAGAIN` nghĩa là lúc kernel so, futex word đã khác giá trị mong đợi, nên thread không ngủ ([`waitwake.c`, dòng 639-641](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L639-L641)). Dòng `other` là `pthread_join` của main.
- **Mỗi lần ngủ thật trên `__g_signals` kết thúc bằng đúng một futex wake.** Trên từng word, `WAKE 1` bằng `WAIT 0`: 5489 và 4126 ở `inside`, 14631 và 14632 ở `after`.
- **`WAIT EAGAIN` đi đôi với `WAKE 0`.** Signal cộng 2 vào `__g_signals` rồi luôn gọi futex wake, không biết có ai đang ngủ hay không ([`pthread_cond_signal.c`, dòng 84-93](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L84-L93)). Nếu lệnh cộng rơi vào giữa lúc waiter đọc `__g_signals` (bước 4 của wait) và lúc kernel so, waiter nhận `EAGAIN` mà không vào hàng chờ. Futex wake của signal đó vì vậy không thấy ai. Ở `inside`, hai số gần như bằng nhau trên từng word: 4492 và 4493, 5855 và 5855, và `wait exits before futex` là 1. Ở `after`, `WAKE 0` nhiều hơn `EAGAIN` 899 + 897 - 668 - 673 = 455 lần, đúng dòng `wait exits before futex`. Đó là những waiter thấy signal ở bước 4 hoặc 5 của wait, trước khi gọi futex.
- **`inside` gặp `EAGAIN` nhiều hơn: 0.225 và 0.293 mỗi vòng trên hai word, so với 0.033 và 0.034 ở `after`.** Ba dòng cuối của mỗi lần chạy là ba chuỗi lời gọi futex hay gặp nhất của một thread, kết thúc bằng một futex wait trên `__g_signals`. Ở `after`, chuỗi `mutex WAKE 0, g_signals WAKE 1, g_signals WAIT 0` có 1.378 lần mỗi vòng: thread unlock, notify đánh thức thread kia, rồi ngủ. Thread vừa thức phải gọi futex wake trên mutex khi unlock (gạch cuối), và lời gọi này nằm trước lệnh cộng của notify. Dưới strace, syscall đó cho thread kia đủ thời gian tới phép so của kernel trước, nên `WAIT 0` chiếm phần lớn. Ở `inside`, sau khi lấy được mutex, thread vừa thức notify ngay, trước syscall unlock của nó, nên lệnh cộng thường tới trước phép so: chuỗi kết thúc bằng `g_signals WAIT EAGAIN` có 0.416 lần mỗi vòng. Đây là suy luận từ các chuỗi lời gọi và thứ tự trong source, vì strace không ghi thời điểm của từng lời gọi. Các chuỗi còn lại là biến thể của hai chuỗi chính, với `WAKE 0` hay `EAGAIN` ở chỗ khác.
- **Va chạm của `inside` đi về mutex word.** Dưới strace, `collide` lên tới 9583 trên 40000 lần notify. Thread thức gọi futex wait trên mutex word 602 + 8984 = 9586 lần (`mutex WAIT all`), gần đúng bằng `collide`. 602 lần nó ngủ thật và được unlock của notifier đánh thức, nên `mutex WAKE 1` cũng là 602. 8984 lần nó nhận `EAGAIN`, vì notifier đã unlock trước khi kernel so. Ở `after`, chỉ có 6 lần `mutex WAIT`, đều là `EAGAIN`: hai thread hiếm khi tranh mutex.
- **Mỗi lần ra khỏi `wait` kéo theo một futex wake trên mutex.** Thread ra khỏi `pthread_cond_wait` lock lại mutex bằng `lll_cond_lock`, và hàm này luôn ghi giá trị 2 vào mutex word ([`lowlevellock.h`, dòng 114-124](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock.h#L114-L124)). Lần unlock sau đó thấy 2 nên luôn gọi futex wake ([dòng 145-158](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock.h#L145-L158)), dù thường không ai chờ mutex. Phần `derived` đếm điều này. `signals to a waiter` là mọi `WAKE` trên `__g_signals`, tức số lần ra khỏi một `wait` đã đăng ký: 19963 ở `inside` và 31059 ở `after`. `wait exits through futex` là phần đi qua futex wait, `WAIT 0` cộng `EAGAIN`: 19962 và 30604. Futex wake trên mutex là 20841 và 31067 (`mutex WAKE all`), tức 1.042 và 1.553 mỗi vòng. Trong đó `mutex WAKE 0`, những lần không đánh thức ai, là 20239 và 31067. Ở `after`, số futex wake trên mutex chỉ hơn số lần ra khỏi `wait` 8 lần. Ở `inside`, 878 lần dư, theo suy luận từ source, là unlock một mutex word mà thread khác đã đặt thành 2 khi tranh mutex. Số futex wake trên mutex vì vậy đi theo số lần ra khỏi `wait`, chứ không cố định một lần mỗi vòng.
- **Dưới strace, `inside` ra khỏi `wait` ít hơn.** Chỉ khoảng một nửa số lần chuyền lượt của `inside` đi qua một `wait` đã đăng ký: 0.998 trên 2 mỗi vòng. Ở các lần còn lại, thread quay lại `wait` thì `turn` đã là của nó. Mỗi lần ra khỏi `wait` kéo theo khoảng ba lời gọi futex: wake và wait trên `__g_signals`, wake trên mutex. Vì vậy tổng số lời gọi futex mỗi vòng của `inside` thấp hơn: 3.518 so với 4.637.

Nên notify khi còn giữ mutex trong hai trường hợp: waiter có thể hủy condvar ngay khi thấy điều kiện đúng (mục 11), hoặc cần hành vi lập lịch dự đoán được như POSIX nói. Ngoài hai trường hợp đó, unlock rồi mới notify.

### 10.3. Broadcast cho N thread

`notify_all` đánh thức mọi waiter bằng một lời gọi. Nhưng mỗi waiter phải lock lại mutex trước khi ra khỏi `wait`, nên chúng ra lần lượt. Chương trình dưới đây đo xem lần lượt đó dài bao lâu. Main ghim vào CPU 4. N waiter chờ trên cùng một condvar và không bị ghim CPU. Main đợi tới khi mọi waiter đều ngủ trong futex trên `__g_signals[0]`, đợi thêm 20 ms và kiểm lại, rồi mới gọi `notify_all`. Mỗi waiter ra khỏi `wait` thì ghi thời điểm, làm khoảng 2 µs việc trong critical section, rồi unlock. `first` và `last` là thời gian từ lúc gọi `notify_all` tới lúc waiter đầu tiên và cuối cùng ra khỏi `wait`. `spacing` là `(last - first) / (N - 1)`. `mutex_sleeps` đếm số waiter đã phải ngủ trên mutex. Mỗi N chạy 5 lần, mỗi lần với thread, mutex và condvar mới:

<details>
<summary>Code (bcast.cpp)</summary>

```cpp
// Shows that one notify_all wakes every waiter at once, but the waiters
// leave the wait one at a time because each must re-acquire the mutex.
// N waiters (not pinned) block in std::condition_variable::wait; main (pinned
// to main_cpu) checks in /proc that every waiter sleeps in futex on the
// condvar word, then calls notify_all once without holding the mutex.
// Each waiter, when its wait returns (holding the mutex), records the time
// since notify_all, busy-works 2 us inside the critical section and unlocks.
// Times are CLOCK_MONOTONIC, in us. Per run it prints:
//   first, last   time from notify_all to the first / last return
//   spacing       (last - first) / (N - 1)
//   cs            sum of the N - 1 critical sections before the last return;
//                 cs_preempted = critical sections with an involuntary switch
//   handoff       mutex free time before returns whose waiter had slept on
//                 the mutex: sum (count, median)
//   late          mutex free time before returns whose waiter never slept on
//                 the mutex (nobody was queued): sum (count)
//                 last = first + cs + handoff + late, exactly
//   notify_all    time spent inside notify_all; preempted / rq_wait = main's
//                 involuntary switches / run-queue wait meanwhile
//   mutex_sleeps  waiters that slept on the mutex after the broadcast, and
//                 the sum of their sleeps (voluntary switches in the wait
//                 minus the one condvar sleep)
//   on_E          returns that ran on an E-core (CPU >= 12)
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread bcast.cpp -o /tmp/bcast
//   /tmp/bcast n runs main_cpu [addr]
// addr (for strace): print the condvar and mutex addresses and the order in
// which the waiters returned, instead of the timing line.
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <thread>
#include <vector>

static const long cs_ns = 2000;

static long mono_ns() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000L + ts.tv_nsec;
}

static rusage usage() {
    rusage ru;
    getrusage(RUSAGE_THREAD, &ru);
    return ru;
}

// second field of /proc/thread-self/schedstat: ns runnable but not running
static long rq_wait_ns() {
    FILE* f = fopen("/proc/thread-self/schedstat", "r");
    long run = 0, wait = 0;
    if (f) {
        if (fscanf(f, "%ld %ld", &run, &wait) != 2) wait = 0;
        fclose(f);
    }
    return wait;
}

static long median(std::vector<long> v) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

struct shared {
    std::mutex m;
    std::condition_variable cv;
    bool go = false;
    int ready = 0;
    int k = 0;
    long t_unlock = 0;
    std::atomic<long> t0{0};
    std::vector<int> tid, order, cpu, loops;
    std::vector<long> ret, cs, cs_iv, free_ns, sleeps;
    explicit shared(int n)
        : tid(n), order(n), cpu(n), loops(n), ret(n), cs(n), cs_iv(n),
          free_ns(n), sleeps(n) {}
};

static cpu_set_t all_cpus;

static void waiter(shared* s, int i) {
    sched_setaffinity(0, sizeof(all_cpus), &all_cpus);
    std::unique_lock<std::mutex> lk(s->m);
    s->tid[i] = (int)syscall(SYS_gettid);
    s->ready++;
    long before = usage().ru_nvcsw;
    int n_loops = 0;
    while (!s->go) {
        s->cv.wait(lk);
        n_loops++;
    }
    long now = mono_ns();
    long iv = usage().ru_nivcsw;
    int idx = s->k++;
    s->ret[idx] = now - s->t0.load(std::memory_order_acquire);
    s->free_ns[idx] = idx > 0 ? now - s->t_unlock : 0;
    while (mono_ns() - now < cs_ns) {
    }
    s->cpu[idx] = sched_getcpu();
    s->order[idx] = i;
    s->cs_iv[idx] = usage().ru_nivcsw - iv;
    s->t_unlock = mono_ns();
    s->cs[idx] = s->t_unlock - now;
    lk.unlock();
    s->sleeps[i] = usage().ru_nvcsw - before - 1;
    s->loops[i] = n_loops;
}

// state field of /proc/self/task/<tid>/stat is S and
// /proc/self/task/<tid>/syscall shows futex (202) on addr
static bool asleep_on(int tid, unsigned long addr) {
    char path[64], buf[512];
    snprintf(path, sizeof(path), "/proc/self/task/%d/stat", tid);
    FILE* f = fopen(path, "r");
    if (!f) return false;
    size_t len = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[len] = 0;
    char* p = std::strrchr(buf, ')');
    if (!p || p[1] != ' ' || p[2] != 'S') return false;
    snprintf(path, sizeof(path), "/proc/self/task/%d/syscall", tid);
    f = fopen(path, "r");
    if (!f) return false;
    long nr = -1;
    unsigned long a0 = 0;
    int got = fscanf(f, "%ld %lx", &nr, &a0);
    fclose(f);
    return got == 2 && nr == SYS_futex && a0 == addr;
}

struct result {
    long first, last, spacing, cs, cs_pre, hand, hand_n, hand_med, late;
    long late_n, notify, preempt, rq, sleepers, sleeps, on_e;
};

static result one_run(int n, bool addr) {
    shared s(n);
    pthread_cond_t* pc = s.cv.native_handle();
    unsigned long g0 = (unsigned long)&pc->__data.__g_signals[0];
    std::vector<std::thread> th;
    for (int i = 0; i < n; i++) th.emplace_back(waiter, &s, i);
    for (;;) {
        { std::lock_guard<std::mutex> g(s.m); if (s.ready == n) break; }
        usleep(1000);
    }
    long t_check = mono_ns();
    for (int i = 0; i < n; i++) {
        while (!asleep_on(s.tid[i], g0)) {
            if (mono_ns() - t_check > 5000000000L) {
                printf("waiter %d not asleep on the condvar\n", i);
                exit(1);
            }
            usleep(1000);
        }
    }
    usleep(20000);
    int asleep = 0;
    for (int i = 0; i < n; i++) asleep += asleep_on(s.tid[i], g0);
    if (addr)
        printf("cv %p, its __g_signals[0] %p, mutex %p; waiters in state S "
               "inside futex on __g_signals[0]: %d/%d; main on cpu %d\n",
               (void*)pc, (void*)g0, (void*)s.m.native_handle(), asleep, n,
               sched_getcpu());
    if (asleep != n) {
        printf("only %d/%d asleep\n", asleep, n);
        exit(1);
    }
    { std::lock_guard<std::mutex> g(s.m); s.go = true; }
    rusage u0 = usage();
    long rq0 = rq_wait_ns();
    long t0 = mono_ns();
    s.t0.store(t0, std::memory_order_release);
    s.cv.notify_all();
    long notify = mono_ns() - t0;
    rusage u1 = usage();
    long rq1 = rq_wait_ns();
    for (auto& t : th) t.join();
    result r{};
    r.first = s.ret[0];
    r.last = s.ret[n - 1];
    r.spacing = n > 1 ? (r.last - r.first) / (n - 1) : 0;
    r.notify = notify;
    r.preempt = u1.ru_nivcsw - u0.ru_nivcsw;
    r.rq = rq1 - rq0;
    std::vector<long> hand;
    for (int j = 0; j < n; j++) {
        int i = s.order[j];
        if (j < n - 1) r.cs += s.cs[j];
        if (j < n - 1) r.cs_pre += s.cs_iv[j] > 0;
        if (j > 0 && s.sleeps[i] > 0) hand.push_back(s.free_ns[j]);
        if (j > 0 && s.sleeps[i] == 0) {
            r.late += s.free_ns[j];
            r.late_n++;
        }
        r.sleepers += s.sleeps[i] > 0;
        r.sleeps += s.sleeps[i];
        r.on_e += s.cpu[j] >= 12;
        if (s.loops[i] != 1) printf("waiter %d: %d wait returns\n", i, s.loops[i]);
    }
    for (long h : hand) r.hand += h;
    r.hand_n = (long)hand.size();
    r.hand_med = median(hand);
    if (addr)
        for (int j = 0; j < n; j++)
            printf("  return %d: tid %d\n", j + 1, s.tid[s.order[j]]);
    return r;
}

static void show(const char* name, std::vector<long> v, double scale) {
    auto mm = std::minmax_element(v.begin(), v.end());
    printf("  %-14s median %6.1f  min-max %6.1f - %6.1f\n", name,
           median(v) / scale, *mm.first / scale, *mm.second / scale);
}

int main(int argc, char** argv) {
    if (argc < 4) {
        fprintf(stderr, "usage: %s n runs main_cpu [addr]\n", argv[0]);
        return 2;
    }
    int n = atoi(argv[1]), runs = atoi(argv[2]), main_cpu = atoi(argv[3]);
    bool addr = argc > 4;
    sched_getaffinity(0, sizeof(all_cpus), &all_cpus);
    cpu_set_t one;
    CPU_ZERO(&one);
    CPU_SET(main_cpu, &one);
    sched_setaffinity(0, sizeof(one), &one);
    std::vector<long> first, last, spacing, hand_med, notify, sleeps;
    for (int r = 1; r <= runs; r++) {
        result x = one_run(n, addr);
        if (addr) continue;
        char sp[16] = "   -";
        if (n > 1) snprintf(sp, sizeof(sp), "%4.1f", x.spacing / 1e3);
        printf("N=%-2d run %d: first %4.1f last %5.1f spacing %s | cs %5.1f "
               "(cs_preempted %ld) + handoff %5.1f (%2ld, med %4.1f) + late "
               "%5.1f (%2ld) | notify_all %5.1f preempted %ld rq_wait %5.1f | "
               "mutex_sleeps %2ld (%2ld) on_E %2ld main_cpu %d\n",
               n, r, x.first / 1e3, x.last / 1e3, sp, x.cs / 1e3, x.cs_pre,
               x.hand / 1e3, x.hand_n, x.hand_med / 1e3, x.late / 1e3,
               x.late_n, x.notify / 1e3, x.preempt, x.rq / 1e3, x.sleepers,
               x.sleeps, x.on_e, sched_getcpu());
        first.push_back(x.first);
        last.push_back(x.last);
        spacing.push_back(x.spacing);
        hand_med.push_back(x.hand_med);
        notify.push_back(x.notify);
        sleeps.push_back(x.sleepers);
    }
    if (runs > 1 && !addr) {
        printf("N=%d, %d runs, %d CPUs allowed for the waiters:\n", n, runs,
               CPU_COUNT(&all_cpus));
        show("first us", first, 1e3);
        show("last us", last, 1e3);
        if (n > 1) show("spacing us", spacing, 1e3);
        if (n > 1) show("handoff med us", hand_med, 1e3);
        show("notify_all us", notify, 1e3);
        show("mutex_sleeps", sleeps, 1);
    }
    return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# Runs /tmp/bcast 5 times for each N = 1, 4, 16, 64 with main pinned to
# CPU 4 (P-core). Each N holds $LOCK while it runs.
lock=${LOCK:-/tmp/lab.lock}
echo "AC=$(cat /sys/class/power_supply/AC/online) no_turbo=$(cat /sys/devices/system/cpu/intel_pstate/no_turbo)"
echo "P-cores $(cat /sys/devices/cpu_core/cpus) E-cores $(cat /sys/devices/cpu_atom/cpus)"
for c in $(seq 0 21); do
  f=/sys/devices/system/cpu/cpu$c/cpufreq
  echo "$(cat $f/scaling_governor) $(cat $f/energy_performance_preference)"
done | sort | uniq -c | sed 's/^ */cpus: /'
echo "loadavg $(cat /proc/loadavg)"
for n in 1 4 16 64; do
  flock "$lock" /tmp/bcast "$n" 5 4
done
echo "loadavg $(cat /proc/loadavg)"
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread bcast.cpp -o /tmp/bcast
./run.sh
# -> AC=1 no_turbo=0
# -> P-cores 0-11 E-cores 12-21
# -> cpus: 22 powersave balance_performance
# -> loadavg 3.48 3.18 3.23 7/2290 304248
# -> N=1  run 1: first 11.3 last  11.3 spacing    - | cs   0.0 (cs_preempted 0) + handoff   0.0 ( 0, med  0.0) + late   0.0 ( 0) | notify_all   5.3 preempted 0 rq_wait   0.0 | mutex_sleeps  0 ( 0) on_E  0 main_cpu 4
# -> N=1  run 2: first 10.7 last  10.7 spacing    - | cs   0.0 (cs_preempted 0) + handoff   0.0 ( 0, med  0.0) + late   0.0 ( 0) | notify_all   2.4 preempted 0 rq_wait   0.0 | mutex_sleeps  0 ( 0) on_E  0 main_cpu 4
# -> N=1  run 3: first  7.0 last   7.0 spacing    - | cs   0.0 (cs_preempted 0) + handoff   0.0 ( 0, med  0.0) + late   0.0 ( 0) | notify_all   1.7 preempted 0 rq_wait   0.0 | mutex_sleeps  0 ( 0) on_E  0 main_cpu 4
# -> N=1  run 4: first  6.9 last   6.9 spacing    - | cs   0.0 (cs_preempted 0) + handoff   0.0 ( 0, med  0.0) + late   0.0 ( 0) | notify_all   1.3 preempted 0 rq_wait   0.0 | mutex_sleeps  0 ( 0) on_E  0 main_cpu 4
# -> N=1  run 5: first  7.7 last   7.7 spacing    - | cs   0.0 (cs_preempted 0) + handoff   0.0 ( 0, med  0.0) + late   0.0 ( 0) | notify_all   3.2 preempted 0 rq_wait   0.0 | mutex_sleeps  0 ( 0) on_E  0 main_cpu 4
# -> N=1, 5 runs, 22 CPUs allowed for the waiters:
# ->   first us       median    7.7  min-max    6.9 -   11.3
# ->   last us        median    7.7  min-max    6.9 -   11.3
# ->   notify_all us  median    2.4  min-max    1.3 -    5.3
# ->   mutex_sleeps   median    0.0  min-max    0.0 -    0.0
# -> N=4  run 1: first 17.4 last  40.0 spacing  7.5 | cs   8.1 (cs_preempted 0) + handoff  14.4 ( 3, med  4.7) + late   0.0 ( 0) | notify_all  13.0 preempted 0 rq_wait   0.0 | mutex_sleeps  3 ( 3) on_E  0 main_cpu 4
# -> N=4  run 2: first 12.4 last  38.0 spacing  8.5 | cs   9.2 (cs_preempted 0) + handoff  11.6 ( 2, med  6.3) + late   4.8 ( 1) | notify_all   6.5 preempted 0 rq_wait   0.0 | mutex_sleeps  2 ( 3) on_E  1 main_cpu 4
# -> N=4  run 3: first 10.4 last  32.1 spacing  7.2 | cs   7.9 (cs_preempted 0) + handoff  13.8 ( 3, med  4.5) + late   0.0 ( 0) | notify_all   5.6 preempted 0 rq_wait   0.0 | mutex_sleeps  3 ( 3) on_E  0 main_cpu 4
# -> N=4  run 4: first  9.6 last  37.5 spacing  9.3 | cs   7.9 (cs_preempted 0) + handoff  19.0 ( 2, med 10.6) + late   1.0 ( 1) | notify_all   6.0 preempted 0 rq_wait   0.0 | mutex_sleeps  2 ( 2) on_E  0 main_cpu 4
# -> N=4  run 5: first 14.0 last 174.6 spacing 53.5 | cs   8.6 (cs_preempted 0) + handoff   4.7 ( 1, med  4.7) + late 147.3 ( 2) | notify_all  12.3 preempted 0 rq_wait   0.0 | mutex_sleeps  1 ( 1) on_E  1 main_cpu 4
# -> N=4, 5 runs, 22 CPUs allowed for the waiters:
# ->   first us       median   12.4  min-max    9.6 -   17.4
# ->   last us        median   38.0  min-max   32.1 -  174.6
# ->   spacing us     median    8.5  min-max    7.2 -   53.5
# ->   handoff med us median    4.7  min-max    4.5 -   10.6
# ->   notify_all us  median    6.5  min-max    5.6 -   13.0
# ->   mutex_sleeps   median    2.0  min-max    1.0 -    3.0
# -> N=16 run 1: first 15.3 last 165.0 spacing 10.0 | cs  42.3 (cs_preempted 0) + handoff  28.5 ( 7, med  2.8) + late  79.0 ( 8) | notify_all  23.5 preempted 0 rq_wait   0.0 | mutex_sleeps  7 ( 9) on_E  8 main_cpu 4
# -> N=16 run 2: first 12.6 last 289.4 spacing 18.5 | cs  79.5 (cs_preempted 0) + handoff 187.9 (11, med  6.2) + late   9.4 ( 4) | notify_all  19.3 preempted 0 rq_wait   0.0 | mutex_sleeps 11 (15) on_E  8 main_cpu 4
# -> N=16 run 3: first  8.6 last 138.9 spacing  8.7 | cs  39.2 (cs_preempted 0) + handoff  58.2 (11, med  5.5) + late  32.8 ( 4) | notify_all  16.7 preempted 0 rq_wait   0.0 | mutex_sleeps 11 (14) on_E 10 main_cpu 4
# -> N=16 run 4: first  8.0 last 151.5 spacing  9.6 | cs  61.7 (cs_preempted 1) + handoff  74.6 (12, med  6.4) + late   7.3 ( 3) | notify_all  15.6 preempted 0 rq_wait   0.0 | mutex_sleeps 12 (15) on_E  9 main_cpu 4
# -> N=16 run 5: first  8.3 last 281.0 spacing 18.2 | cs  53.7 (cs_preempted 0) + handoff 151.2 ( 8, med  7.6) + late  67.8 ( 7) | notify_all  17.0 preempted 0 rq_wait   0.0 | mutex_sleeps  8 (12) on_E  8 main_cpu 4
# -> N=16, 5 runs, 22 CPUs allowed for the waiters:
# ->   first us       median    8.6  min-max    8.0 -   15.3
# ->   last us        median  165.0  min-max  138.9 -  289.4
# ->   spacing us     median   10.0  min-max    8.7 -   18.5
# ->   handoff med us median    6.2  min-max    2.8 -    7.6
# ->   notify_all us  median   17.0  min-max   15.6 -   23.5
# ->   mutex_sleeps   median   11.0  min-max    7.0 -   12.0
# -> N=64 run 1: first 24.2 last 596.1 spacing  9.1 | cs 169.7 (cs_preempted 0) + handoff 171.9 (30, med  2.9) + late 230.3 (33) | notify_all 503.9 preempted 1 rq_wait 330.9 | mutex_sleeps 30 (47) on_E 22 main_cpu 4
# -> N=64 run 2: first 13.9 last 490.4 spacing  7.6 | cs 195.7 (cs_preempted 0) + handoff 206.2 (45, med  4.6) + late  74.5 (18) | notify_all 200.3 preempted 0 rq_wait   0.0 | mutex_sleeps 45 (63) on_E 23 main_cpu 4
# -> N=64 run 3: first  9.8 last 716.3 spacing 11.2 | cs 201.4 (cs_preempted 1) + handoff 458.4 (41, med  5.0) + late  46.7 (22) | notify_all 188.9 preempted 1 rq_wait  64.4 | mutex_sleeps 41 (63) on_E 23 main_cpu 4
# -> N=64 run 4: first 11.6 last 620.9 spacing  9.7 | cs 253.1 (cs_preempted 2) + handoff 300.5 (42, med  5.5) + late  55.7 (21) | notify_all 145.7 preempted 0 rq_wait   0.0 | mutex_sleeps 42 (62) on_E 19 main_cpu 4
# -> N=64 run 5: first 15.4 last 476.6 spacing  7.3 | cs 222.3 (cs_preempted 2) + handoff 182.4 (38, med  5.0) + late  56.7 (25) | notify_all 205.0 preempted 0 rq_wait   0.0 | mutex_sleeps 38 (63) on_E 20 main_cpu 4
# -> N=64, 5 runs, 22 CPUs allowed for the waiters:
# ->   first us       median   13.9  min-max    9.8 -   24.2
# ->   last us        median  596.1  min-max  476.6 -  716.3
# ->   spacing us     median    9.1  min-max    7.3 -   11.2
# ->   handoff med us median    5.0  min-max    2.9 -    5.5
# ->   notify_all us  median  200.3  min-max  145.7 -  503.9
# ->   mutex_sleeps   median   41.0  min-max   30.0 -   45.0
# -> loadavg 3.94 3.40 3.30 4/2273 307561
```

</details>

Tóm tắt, đơn vị µs, trung vị (min-max) của 5 lần chạy:

<div align="center">

| N | Waiter đầu ra | Waiter cuối ra | Khoảng giữa hai lần ra | `notify_all` mất | Waiter phải ngủ trên mutex |
|---:|---:|---:|---:|---:|---:|
| 1 | 7.7 (6.9-11.3) | 7.7 (6.9-11.3) | - | 2.4 (1.3-5.3) | 0 |
| 4 | 12.4 (9.6-17.4) | 38.0 (32.1-174.6) | 8.5 (7.2-53.5) | 6.5 (5.6-13.0) | 2 (1-3) trên 3 |
| 16 | 8.6 (8.0-15.3) | 165.0 (138.9-289.4) | 10.0 (8.7-18.5) | 17.0 (15.6-23.5) | 11 (7-12) trên 15 |
| 64 | 13.9 (9.8-24.2) | 596.1 (476.6-716.3) | 9.1 (7.3-11.2) | 200.3 (145.7-503.9) | 41 (30-45) trên 63 |

</div>

Giải thích:

- **Waiter đầu ra sau 7.7-13.9 µs, gần như không phụ thuộc N.** Các waiter sau ra cách nhau 8.5-10.0 µs (trung vị `spacing`).
- **Khoảng cách đó gồm critical section và thời gian mutex rảnh.** Chương trình chia thời gian tới lần ra cuối thành bốn phần đo riêng: `last = first + cs + handoff + late`. Ở lần chạy trung vị của N = 64 (lần 1), 24.2 + 169.7 + 171.9 + 230.3 = 596.1 µs. `cs` là tổng 63 critical section, tức 169.7 / 63 = 2.7 µs mỗi critical section: 2 µs việc cộng các lời gọi đo thời gian. `handoff` là thời gian mutex rảnh trước 30 waiter đã ngủ trên mutex, trung vị 2.9 µs mỗi lần. Đó là lúc unlock, futex wake, scheduler đánh thức waiter, và waiter đó lock được mutex. `late` là thời gian mutex rảnh trước 33 waiter chưa từng ngủ trên mutex: không ai xếp hàng, và waiter kế tiếp còn đang trên đường ra khỏi futex wait của condvar. 33 lần đó tốn 230.3 µs, nhiều hơn cả `handoff`.
- **Waiter ra lần lượt vì bước 10 của wait (mục 6.2).** Waiter đầu tiên đổi mutex word từ 0 sang 2 và có mutex. Các waiter khác thấy mutex đang bị giữ và ngủ trên mutex word ([`lowlevellock.c`, dòng 39-51](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/lowlevellock.c#L39-L51)). Mỗi lần unlock đánh thức một thread.
- **Bản thân `notify_all` cũng lâu hơn khi N lớn.** Đó vẫn là một syscall. Kernel gom các waiter vào một danh sách, rồi đánh thức từng thread một ([`waitwake.c`, dòng 181-199](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L181-L199)). Trung vị tăng từ 17.0 µs với N = 16 lên 200.3 µs với N = 64, tức 200.3 / 17.0 = 11.8 lần khi N chỉ gấp 4. Lab không giải thích được phần tăng nhanh hơn tuyến tính này. Lần 1 của N = 64 mất 503.9 µs vì main bị giành CPU và chờ 330.9 µs trong run queue (`preempted`, `rq_wait`). Waiter đầu tiên đã ra khỏi `wait` khi main còn ở trong lời gọi đó.
- **Lần N = 4 có waiter cuối ra sau 174.6 µs** vì mutex rảnh suốt 147.3 µs mà không waiter nào tới lấy: lần đánh thức của hai waiter tới muộn. Lab không giải thích được vì sao.

Phần 2 chạy cùng chương trình dưới strace với N = 8, không đo thời gian:

<details>
<summary>Code (trace.sh)</summary>

```bash
#!/bin/bash
# One run of /tmp/bcast with N = 8 under strace -f -e trace=futex.
# Prints the program output, then the waiters' futex waits on the condvar
# word and every futex call after the broadcast except main's pthread_join
# wait and the thread exits, then counts the mutex-word calls after the
# broadcast.
t=/tmp/bcast.trace
strace -f -e trace=futex -o "$t" /tmp/bcast 8 1 4 addr | tee /tmp/bcast.out
cv=$(sed -n 's/.*__g_signals\[0\] \(0x[0-9a-f]*\),.*/\1/p' /tmp/bcast.out)
mutex=$(sed -n 's/.*mutex \(0x[0-9a-f]*\);.*/\1/p' /tmp/bcast.out)
awk -v cv="$cv" 'NR == FNR { if (/2147483647/) m = $1; next }
    /2147483647/ { after = 1; print; next }
    /exited/ || $1 == m { next }
    after || index($0, cv ", FUTEX_WAIT") { print }' "$t" "$t" > /tmp/bcast.cut
echo "--- trace"
cat /tmp/bcast.cut
echo "--- after the broadcast, on the mutex word $mutex"
echo "FUTEX_WAIT_PRIVATE calls: $(grep -c "$mutex, FUTEX_WAIT_PRIVATE" /tmp/bcast.cut)"
echo "waiters that slept on it: $(grep "$mutex, FUTEX_WAIT_PRIVATE" /tmp/bcast.cut | awk '{print $1}' | sort -u | wc -l)"
echo "FUTEX_WAKE_PRIVATE calls: $(grep -c "$mutex, FUTEX_WAKE_PRIVATE" /tmp/bcast.cut)"
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread bcast.cpp -o /tmp/bcast
./trace.sh
# -> cv 0x7ffdc9c70f88, its __g_signals[0] 0x7ffdc9c70fb0, mutex 0x7ffdc9c70f60; waiters in state S inside futex on __g_signals[0]: 8/8; main on cpu 4
# ->   return 1: tid 308335
# ->   return 2: tid 308336
# ->   return 3: tid 308337
# ->   return 4: tid 308338
# ->   return 5: tid 308334
# ->   return 6: tid 308340
# ->   return 7: tid 308333
# ->   return 8: tid 308339
# -> --- trace
# -> 308333 futex(0x7ffdc9c70fb0, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> 308334 futex(0x7ffdc9c70fb0, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> 308335 futex(0x7ffdc9c70fb0, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> 308336 futex(0x7ffdc9c70fb0, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> 308337 futex(0x7ffdc9c70fb0, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> 308338 futex(0x7ffdc9c70fb0, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> 308339 futex(0x7ffdc9c70fb0, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> 308340 futex(0x7ffdc9c70fb0, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> 308332 futex(0x7ffdc9c70fb0, FUTEX_WAKE_PRIVATE, 2147483647) = 8
# -> 308335 <... futex resumed>)             = 0
# -> 308334 <... futex resumed>)             = 0
# -> 308337 <... futex resumed>)             = 0
# -> 308336 <... futex resumed>)             = 0
# -> 308340 <... futex resumed>)             = 0
# -> 308338 <... futex resumed>)             = 0
# -> 308340 futex(0x7ffdc9c70f60, FUTEX_WAIT_PRIVATE, 2, NULL <unfinished ...>
# -> 308339 <... futex resumed>)             = 0
# -> 308337 futex(0x7ffdc9c70f60, FUTEX_WAIT_PRIVATE, 2, NULL <unfinished ...>
# -> 308338 futex(0x7ffdc9c70f60, FUTEX_WAIT_PRIVATE, 2, NULL <unfinished ...>
# -> 308334 futex(0x7ffdc9c70f60, FUTEX_WAIT_PRIVATE, 2, NULL <unfinished ...>
# -> 308333 <... futex resumed>)             = 0
# -> 308335 futex(0x7ffdc9c70f60, FUTEX_WAKE_PRIVATE, 1 <unfinished ...>
# -> 308340 <... futex resumed>)             = 0
# -> 308335 <... futex resumed>)             = 1
# -> 308340 futex(0x7ffdc9c70f60, FUTEX_WAIT_PRIVATE, 2, NULL <unfinished ...>
# -> 308339 futex(0x7ffdc9c70f60, FUTEX_WAIT_PRIVATE, 2, NULL <unfinished ...>
# -> 308333 futex(0x7ffdc9c70f60, FUTEX_WAIT_PRIVATE, 2, NULL <unfinished ...>
# -> 308336 futex(0x7ffdc9c70f60, FUTEX_WAKE_PRIVATE, 1 <unfinished ...>
# -> 308337 <... futex resumed>)             = 0
# -> 308336 <... futex resumed>)             = 1
# -> 308337 futex(0x7ffdc9c70f60, FUTEX_WAKE_PRIVATE, 1) = 1
# -> 308338 <... futex resumed>)             = 0
# -> 308338 futex(0x7ffdc9c70f60, FUTEX_WAKE_PRIVATE, 1) = 1
# -> 308334 <... futex resumed>)             = 0
# -> 308334 futex(0x7ffdc9c70f60, FUTEX_WAKE_PRIVATE, 1 <unfinished ...>
# -> 308340 <... futex resumed>)             = 0
# -> 308334 <... futex resumed>)             = 1
# -> 308340 futex(0x7ffdc9c70f60, FUTEX_WAKE_PRIVATE, 1 <unfinished ...>
# -> 308340 <... futex resumed>)             = 1
# -> 308333 <... futex resumed>)             = 0
# -> 308333 futex(0x7ffdc9c70f60, FUTEX_WAKE_PRIVATE, 1) = 1
# -> 308339 <... futex resumed>)             = 0
# -> 308339 futex(0x7ffdc9c70f60, FUTEX_WAKE_PRIVATE, 1) = 0
# -> --- after the broadcast, on the mutex word 0x7ffdc9c70f60
# -> FUTEX_WAIT_PRIVATE calls: 7
# -> waiters that slept on it: 6
# -> FUTEX_WAKE_PRIVATE calls: 8
```

</details>

Trace cho thấy:

- **Một lời gọi đánh thức cả 8.** Main gọi đúng một `FUTEX_WAKE_PRIVATE` trên `__g_signals[0]` với số lượng 2147483647, tức `INT_MAX` ([`pthread_cond_broadcast.c`, dòng 84-85](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_broadcast.c#L84-L85)). Kernel trả 8.
- **Sau đó cả bầy (thundering herd) đi qua mutex.** Mọi waiter cùng thức rồi tranh một mutex. Có 7 lần `FUTEX_WAIT_PRIVATE` trên mutex word, của 6 waiter. Thread 308340 ngủ hai lần: nó được đánh thức, nhưng thread 308336, vốn đang chạy, đã lấy mutex trước, nên nó ngủ lại.
- **8 lần `FUTEX_WAKE_PRIVATE` trên mutex word**, mỗi lần unlock một lần. Lần cuối trả 0 vì không còn ai chờ. Mutex word khi đó vẫn là 2 do `lll_cond_lock`, nên lần unlock cuối vẫn tốn một syscall.
- **Không có `FUTEX_CMP_REQUEUE` nào** trong trace.

glibc 2.24 trở về trước làm khác. Broadcast đánh thức một waiter, và dùng `FUTEX_CMP_REQUEUE` chuyển các waiter còn lại sang hàng chờ futex của mutex mà không đánh thức chúng ([glibc 2.24, `pthread_cond_broadcast.c`, dòng 56-82](https://github.com/bminor/glibc/blob/glibc-2.24/nptl/pthread_cond_broadcast.c#L56-L82)). Mỗi lần unlock sau đó đánh thức đúng một waiter, nên không có cả bầy thức dậy rồi lại ngủ. Condvar mới từ glibc 2.25 bỏ cách này. Commit ed19993b5b của Torvald Riegel nêu năm lý do không dùng requeue; ba lý do liên quan tới note này là ([commit ed19993b5b](https://github.com/bminor/glibc/commit/ed19993b5b0d05d62cc883571519a67dae481a14)):

- Vấn đề mở rộng nằm ở phía mutex, nên mutex phải quyết định có chuyển waiter hay không.
- Dồn mọi waiter trừ một vào hàng chờ kernel của mutex làm mất khả năng dùng lock elision cho mutex.
- Requeue buộc mọi waiter luôn đưa mutex vào trạng thái có tranh chấp, nên waiter nào cũng phải gọi futex wake sau khi unlock.

Lý do thứ ba vẫn còn đúng với glibc 2.35, vì `lll_cond_lock` luôn ghi 2. Đó là lời gọi futex wake trả 0 ở cuối trace.

Với N waiter, `notify_all` tốn khoảng N lần chuyển mutex nối tiếp nhau, mỗi lần 8.5-10.0 µs trên CPU của lab. Khi chỉ một waiter có thể đi tiếp, `notify_one` (nếu đủ điều kiện ở mục 8) hoặc mỗi waiter một condvar tránh được cả bầy thức dậy này.

## 11. Vòng đời và destroy

Khi waiter có thể hủy condvar ngay khi `wait` trả về, notifier phải gọi notify trong lúc còn giữ mutex, hoặc cùng sở hữu đối tượng tới khi notify xong. Các mục dưới đây cho thấy vì sao. Chuẩn cho phép hủy condvar ngay khi không còn thread nào bị chặn trên nó. C++ ghi rõ ở tiền điều kiện của destructor: không thread nào còn bị chặn trên `*this`. Các thread đã được notify có thể còn đang chờ lock lại mutex. Chỉ lần notify mở khóa cho `wait` cần xảy ra trước khi hủy ([[thread.condition.condvar] p4](https://timsong-cpp.github.io/cppwp/n4861/thread.condition#condvar-4)). POSIX cho một ví dụ: broadcast khi giữ mutex ở dòng A, unlock, rồi destroy và free ở dòng B ([POSIX, `pthread_cond_destroy`, EXAMPLES](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_destroy.html#tag_17_423_06)).

Cách dùng hay gặp nhất là một đối tượng dùng một lần: waiter tạo mutex, condvar và một cờ, đưa đối tượng cho thread khác, chờ cờ bật, rồi hủy đối tượng. Vấn đề nằm ở notifier. Nếu nó unlock rồi mới gọi `notify_one`, waiter có thể thấy cờ, ra khỏi `wait` và hủy đối tượng trong khi `notify_one` còn chạy.

### 11.1. Hủy condvar sớm

Chương trình dưới đây hủy condvar ngay khi `wait` trả về, lúc `notify_one` của notifier có thể chưa xong, một đối tượng mỗi vòng. Waiter (CPU 2) tạo đối tượng `done`, đưa con trỏ qua một ô atomic, lock, chờ `flag`, rồi hủy đối tượng ngay. Notifier (CPU 4) lấy con trỏ, bật `flag` khi giữ mutex, rồi notify theo một trong hai cách: `after_unlock` gọi `notify_one` sau khi unlock, `under_lock` gọi trước khi unlock. Hai biến thể `_delay` spin 20 µs ngay trước `notify_one` để nới rộng khoảng hở. Có hai cách phát hiện lỗi:

- **`mmap`**: mỗi đối tượng nằm trên một page riêng và bị `munmap` khi hủy. Page không bao giờ được map lại, nên mọi lần notifier đụng vào đối tượng đã hủy đều gây `SIGSEGV`. Handler ghi lại địa chỉ và lệnh gây lỗi rồi thoát. Process cha đổi địa chỉ ra tên trường của condvar, rồi chạy tiếp từ đối tượng sau trong một process con mới.
- **`heap`**: `new` và `delete` bình thường, chạy dưới ThreadSanitizer (TSan). Lab tắt ASLR bằng `setarch -R`, vì khi ASLR bật, bản build TSan của GCC 11 gần như luôn dừng ngay lúc khởi động (cuối mục này).

<details>
<summary>Code (lifetime.cpp)</summary>

```cpp
// lifetime: a one-shot "done" object (mutex + condition_variable + flag)
// that the waiter allocates, waits on, and destroys as soon as wait()
// returns. The notifier sets the flag under the mutex and calls notify_one
// either after unlocking (after_unlock) or while still holding the mutex
// (under_lock). The *_delay variants spin 20 us right before notify_one.
// alloc heap: new/delete in one process (run this under ThreadSanitizer).
// alloc mmap: each object on its own mmap page, munmap on destroy, so a late
// access by the notifier faults; the SIGSEGV handler records where and exits,
// and the run goes on from the next object in a new child process.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread lifetime.cpp -o /tmp/lifetime
//   /tmp/lifetime after_unlock mmap 10000 2 4
//   g++ -std=c++17 -O2 -g -fsanitize=thread -Wall -Wextra -pthread
//       ./lifetime.cpp -o /tmp/lifetime_tsan
//   setarch -R /tmp/lifetime_tsan after_unlock heap 10000 2 4
// (setarch -R turns off ASLR: GCC 11 TSan aborts with "unexpected memory
// mapping" under the address layout of kernel 6.8.)
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <map>
#include <mutex>
#include <new>
#include <pthread.h>
#include <sched.h>
#include <string>
#include <sys/mman.h>
#include <sys/wait.h>
#include <thread>
#include <ucontext.h>
#include <unistd.h>

struct done {
    std::mutex m;
    std::condition_variable cv;
    bool flag = false;
};

struct shared_info {
    std::atomic<long> cur;      // object the notifier is working on
    std::atomic<long> no_wait;  // objects whose waiter found the flag set
    std::atomic<int> cpu_w;
    std::atomic<int> cpu_n;
    uintptr_t fault_addr;
    uintptr_t fault_rip;
};

static const long pg = 4096;
static const int segv_code = 99;
static bool g_under, g_delay, g_mmap;
static char* g_base;
static shared_info* g_info;
static std::atomic<done*> g_slot{nullptr};

static void pin(int cpu, std::atomic<int>& seen)
{
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
    seen.store(sched_getcpu());
}

static done* make(long i)
{
    if (!g_mmap)
        return new done;
    void* a = mmap(g_base + i * pg, pg, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (a == MAP_FAILED) {
        perror("mmap");
        _exit(2);
    }
    return new (a) done;
}

static void drop(done* p)
{
    if (!g_mmap) {
        delete p;
        return;
    }
    p->~done();
    munmap(p, pg);
}

static void spin_20us()
{
    auto end = std::chrono::steady_clock::now() + std::chrono::microseconds(20);
    while (std::chrono::steady_clock::now() < end) {
    }
}

static void notify(done* p)
{
    if (g_under) {
        std::lock_guard<std::mutex> lk(p->m);
        p->flag = true;
        if (g_delay)
            spin_20us();
        p->cv.notify_one();
    } else {
        {
            std::lock_guard<std::mutex> lk(p->m);
            p->flag = true;
        }
        if (g_delay)
            spin_20us();
        p->cv.notify_one();
    }
}

static void waiter(long start, long n, int cpu)
{
    pin(cpu, g_info->cpu_w);
    for (long i = start; i < n; ++i) {
        done* p = make(i);
        g_slot.store(p, std::memory_order_release);
        {
            std::unique_lock<std::mutex> lk(p->m);
            if (p->flag)
                g_info->no_wait.fetch_add(1);
            else
                p->cv.wait(lk, [p] { return p->flag; });
        }
        drop(p);
    }
}

static void notifier(long start, long n, int cpu)
{
    pin(cpu, g_info->cpu_n);
    for (long i = start; i < n; ++i) {
        done* p;
        while (!(p = g_slot.exchange(nullptr, std::memory_order_acquire))) {
        }
        g_info->cur.store(i);
        notify(p);
    }
}

static void on_segv(int, siginfo_t* si, void* uc)
{
    g_info->fault_addr = reinterpret_cast<uintptr_t>(si->si_addr);
    g_info->fault_rip = static_cast<uintptr_t>(
        static_cast<ucontext_t*>(uc)->uc_mcontext.gregs[REG_RIP]);
    _exit(segv_code);
}

static void run_pair(long start, long n, int cw, int cn)
{
    std::thread w(waiter, start, n, cw);
    std::thread t(notifier, start, n, cn);
    w.join();
    t.join();
}

static std::string field_of(uintptr_t addr)
{
    long off = static_cast<long>(addr & (pg - 1));
    done probe;
    long cv = reinterpret_cast<char*>(&probe.cv) - reinterpret_cast<char*>(&probe);
    long c = off - cv;
    struct name_off {
        const char* name;
        long off;
    };
    const name_off f[] = {
        {"__wseq", offsetof(pthread_cond_t, __data.__wseq)},
        {"__g1_start", offsetof(pthread_cond_t, __data.__g1_start)},
        {"__g_refs", offsetof(pthread_cond_t, __data.__g_refs)},
        {"__g_size", offsetof(pthread_cond_t, __data.__g_size)},
        {"__g1_orig_size", offsetof(pthread_cond_t, __data.__g1_orig_size)},
        {"__wrefs", offsetof(pthread_cond_t, __data.__wrefs)},
        {"__g_signals", offsetof(pthread_cond_t, __data.__g_signals)},
    };
    if (c < 0 || c >= static_cast<long>(sizeof(pthread_cond_t)))
        return "obj+" + std::to_string(off);
    const char* best = "?";
    for (const auto& e : f)
        if (e.off <= c)
            best = e.name;
    return std::string("cv.") + best + "(+" + std::to_string(c) + ")";
}

static std::string where_of(uintptr_t rip)
{
    Dl_info di;
    if (dladdr(reinterpret_cast<void*>(rip), &di) && di.dli_sname) {
        char buf[128];
        snprintf(buf, sizeof(buf), "%s+0x%lx", di.dli_sname,
                 static_cast<unsigned long>(rip - reinterpret_cast<uintptr_t>(di.dli_saddr)));
        return buf;
    }
    return "?";
}

int main(int argc, char** argv)
{
    if (argc != 6) {
        fprintf(stderr, "usage: %s after_unlock|under_lock|after_unlock_delay|"
                        "under_lock_delay heap|mmap n cpu_waiter cpu_notifier\n",
                argv[0]);
        return 2;
    }
    std::string v = argv[1];
    g_under = v.rfind("under_lock", 0) == 0;
    g_delay = v.size() > 6 && v.compare(v.size() - 6, 6, "_delay") == 0;
    g_mmap = std::string(argv[2]) == "mmap";
    long n = atol(argv[3]);
    int cw = atoi(argv[4]);
    int cn = atoi(argv[5]);

    void* sh = mmap(nullptr, pg, PROT_READ | PROT_WRITE,
                    MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    g_info = new (sh) shared_info{};

    if (!g_mmap) {
        run_pair(0, n, cw, cn);
        printf("%s heap n=%ld no_wait=%ld cpus w=%d n=%d\n", v.c_str(), n,
               g_info->no_wait.load(), g_info->cpu_w.load(), g_info->cpu_n.load());
        return 0;
    }

    g_base = static_cast<char*>(mmap(nullptr, n * pg, PROT_NONE,
                                     MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0));
    long start = 0, crashes = 0, children = 0;
    std::map<std::string, long> sites;
    while (start < n) {
        ++children;
        pid_t pid = fork();
        if (pid == 0) {
            struct sigaction sa;
            memset(&sa, 0, sizeof(sa));
            sa.sa_sigaction = on_segv;
            sa.sa_flags = SA_SIGINFO;
            sigaction(SIGSEGV, &sa, nullptr);
            run_pair(start, n, cw, cn);
            _exit(0);
        }
        int st = 0;
        waitpid(pid, &st, 0);
        if (WIFEXITED(st) && WEXITSTATUS(st) == 0)
            break;
        if (!WIFEXITED(st) || WEXITSTATUS(st) != segv_code) {
            fprintf(stderr, "child status 0x%x\n", st);
            return 1;
        }
        ++crashes;
        ++sites[field_of(g_info->fault_addr) + " at " + where_of(g_info->fault_rip)];
        start = g_info->cur.load() + 1;
    }
    printf("%s mmap n=%ld crashes=%ld children=%ld no_wait=%ld cpus w=%d n=%d\n",
           v.c_str(), n, crashes, children, g_info->no_wait.load(),
           g_info->cpu_w.load(), g_info->cpu_n.load());
    for (const auto& s : sites)
        printf("  segv %s: %ld\n", s.first.c_str(), s.second);
    return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# run.sh: conditions, then 5 runs per variant for each detector of lifetime.
# Waiter pinned to CPU 2, notifier to CPU 4 (both P-cores).
set -u
echo "cpu_core: $(cat /sys/devices/cpu_core/cpus)  ac: $(cat /sys/class/power_supply/AC/online)  no_turbo: $(cat /sys/devices/system/cpu/intel_pstate/no_turbo)"
for c in 2 4; do
    echo "cpu$c: $(cat /sys/devices/system/cpu/cpu$c/cpufreq/scaling_governor) $(cat /sys/devices/system/cpu/cpu$c/cpufreq/energy_performance_preference)"
done
echo "loadavg: $(cat /proc/loadavg)"
ldd --version | head -1

echo "== mmap detector, natural, 5 runs x 10000 objects"
for v in after_unlock under_lock; do
    for r in 1 2 3 4 5; do /tmp/lifetime $v mmap 10000 2 4; done
done
echo "== mmap detector, natural, 5 runs x 1000000 objects"
for v in after_unlock under_lock; do
    for r in 1 2 3 4 5; do /tmp/lifetime $v mmap 1000000 2 4; done
done
echo "== mmap detector, widened (20 us spin before notify_one), 5 runs x 10000"
for v in after_unlock_delay under_lock_delay; do
    for r in 1 2 3 4 5; do /tmp/lifetime $v mmap 10000 2 4; done
done

echo "== TSan, default options, 5 runs x 10000 objects"
for v in after_unlock under_lock; do
    for r in 1 2 3 4 5; do
        out=$(setarch -R /tmp/lifetime_tsan $v heap 10000 2 4 2> /tmp/lifetime_tsan.err)
        echo "$out tsan_warnings=$(grep -c '^WARNING: ThreadSanitizer' /tmp/lifetime_tsan.err)"
    done
done
echo "== TSan, suppress_equal_stacks=0 suppress_equal_addresses=0, 1 run x 10000"
for v in after_unlock under_lock; do
    out=$(TSAN_OPTIONS="suppress_equal_stacks=0 suppress_equal_addresses=0" \
        setarch -R /tmp/lifetime_tsan $v heap 10000 2 4 2> /tmp/lifetime_tsan.err)
    echo "$out tsan_warnings=$(grep -c '^WARNING: ThreadSanitizer' /tmp/lifetime_tsan.err)"
    grep -A1 -E '^  (Write|Previous read|Read|Previous write)' /tmp/lifetime_tsan.err \
        | grep -oE '^  [A-Z][a-z]+( read| write)? of size [0-9]+|#0 [a-z_]+' \
        | paste - - | sort | uniq -c
done
echo "== one report (after_unlock, default options), top frames"
setarch -R /tmp/lifetime_tsan after_unlock heap 10000 2 4 2>&1 >/dev/null \
    | awk '/^WARNING|^SUMMARY|^  Location/ { print; k = 0; next }
           /^  (Write|Read|Previous)/ { print; k = 3; next }
           /^  Thread/ { k = 0 }
           k > 0 && /^    #/ { print; k-- }' \
    | sed -E 's/ \((libtsan|lifetime_tsan)[^)]*\)//; s|[./]*/src/libsanitizer/tsan/||; s/pid=[0-9]+/pid=N/'
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread lifetime.cpp -o /tmp/lifetime
g++ -std=c++17 -O2 -g -fsanitize=thread -Wall -Wextra -pthread ./lifetime.cpp -o /tmp/lifetime_tsan
bash run.sh
# -> cpu_core: 0-11  ac: 1  no_turbo: 0
# -> cpu2: powersave balance_performance
# -> cpu4: powersave balance_performance
# -> loadavg: 3.44 3.17 3.22 4/2284 303897
# -> ldd (Ubuntu GLIBC 2.35-0ubuntu3.19) 2.35
# -> == mmap detector, natural, 5 runs x 10000 objects
# -> after_unlock mmap n=10000 crashes=0 children=1 no_wait=0 cpus w=2 n=4
# -> after_unlock mmap n=10000 crashes=0 children=1 no_wait=0 cpus w=2 n=4
# -> after_unlock mmap n=10000 crashes=0 children=1 no_wait=0 cpus w=2 n=4
# -> after_unlock mmap n=10000 crashes=0 children=1 no_wait=0 cpus w=2 n=4
# -> after_unlock mmap n=10000 crashes=0 children=1 no_wait=1 cpus w=2 n=4
# -> under_lock mmap n=10000 crashes=0 children=1 no_wait=0 cpus w=2 n=4
# -> under_lock mmap n=10000 crashes=0 children=1 no_wait=0 cpus w=2 n=4
# -> under_lock mmap n=10000 crashes=0 children=1 no_wait=0 cpus w=2 n=4
# -> under_lock mmap n=10000 crashes=0 children=1 no_wait=0 cpus w=2 n=4
# -> under_lock mmap n=10000 crashes=0 children=1 no_wait=0 cpus w=2 n=4
# -> == mmap detector, natural, 5 runs x 1000000 objects
# -> after_unlock mmap n=1000000 crashes=1 children=2 no_wait=24 cpus w=2 n=4
# ->   segv cv.__g_size(+24) at pthread_cond_signal+0x6c: 1
# -> after_unlock mmap n=1000000 crashes=1 children=2 no_wait=20 cpus w=2 n=4
# ->   segv cv.__g_size(+24) at pthread_cond_signal+0x6c: 1
# -> after_unlock mmap n=1000000 crashes=1 children=2 no_wait=26 cpus w=2 n=4
# ->   segv cv.__g_size(+24) at pthread_cond_signal+0x6c: 1
# -> after_unlock mmap n=1000000 crashes=0 children=1 no_wait=44 cpus w=2 n=4
# -> after_unlock mmap n=1000000 crashes=1 children=2 no_wait=14 cpus w=2 n=4
# ->   segv cv.__g_size(+24) at pthread_cond_signal+0x6c: 1
# -> under_lock mmap n=1000000 crashes=0 children=1 no_wait=28 cpus w=2 n=4
# -> under_lock mmap n=1000000 crashes=0 children=1 no_wait=25 cpus w=2 n=4
# -> under_lock mmap n=1000000 crashes=0 children=1 no_wait=10 cpus w=2 n=4
# -> under_lock mmap n=1000000 crashes=0 children=1 no_wait=41 cpus w=2 n=4
# -> under_lock mmap n=1000000 crashes=0 children=1 no_wait=15 cpus w=2 n=4
# -> == mmap detector, widened (20 us spin before notify_one), 5 runs x 10000
# -> after_unlock_delay mmap n=10000 crashes=0 children=1 no_wait=0 cpus w=2 n=4
# -> after_unlock_delay mmap n=10000 crashes=0 children=1 no_wait=0 cpus w=2 n=4
# -> after_unlock_delay mmap n=10000 crashes=0 children=1 no_wait=0 cpus w=2 n=4
# -> after_unlock_delay mmap n=10000 crashes=2 children=3 no_wait=2 cpus w=2 n=4
# ->   segv cv.__wrefs(+36) at pthread_cond_signal+0x13: 2
# -> after_unlock_delay mmap n=10000 crashes=1 children=2 no_wait=1 cpus w=2 n=4
# ->   segv cv.__wrefs(+36) at pthread_cond_signal+0x13: 1
# -> under_lock_delay mmap n=10000 crashes=0 children=1 no_wait=1 cpus w=2 n=4
# -> under_lock_delay mmap n=10000 crashes=0 children=1 no_wait=0 cpus w=2 n=4
# -> under_lock_delay mmap n=10000 crashes=0 children=1 no_wait=3 cpus w=2 n=4
# -> under_lock_delay mmap n=10000 crashes=0 children=1 no_wait=3 cpus w=2 n=4
# -> under_lock_delay mmap n=10000 crashes=0 children=1 no_wait=2 cpus w=2 n=4
# -> == TSan, default options, 5 runs x 10000 objects
# -> after_unlock heap n=10000 no_wait=30 cpus w=2 n=4 tsan_warnings=1
# -> after_unlock heap n=10000 no_wait=20 cpus w=2 n=4 tsan_warnings=1
# -> after_unlock heap n=10000 no_wait=22 cpus w=2 n=4 tsan_warnings=1
# -> after_unlock heap n=10000 no_wait=28 cpus w=2 n=4 tsan_warnings=1
# -> after_unlock heap n=10000 no_wait=23 cpus w=2 n=4 tsan_warnings=1
# -> under_lock heap n=10000 no_wait=29 cpus w=2 n=4 tsan_warnings=0
# -> under_lock heap n=10000 no_wait=29 cpus w=2 n=4 tsan_warnings=0
# -> under_lock heap n=10000 no_wait=24 cpus w=2 n=4 tsan_warnings=0
# -> under_lock heap n=10000 no_wait=27 cpus w=2 n=4 tsan_warnings=0
# -> under_lock heap n=10000 no_wait=20 cpus w=2 n=4 tsan_warnings=0
# -> == TSan, suppress_equal_stacks=0 suppress_equal_addresses=0, 1 run x 10000
# -> after_unlock heap n=10000 no_wait=48 cpus w=2 n=4 tsan_warnings=10000
# ->   10000   Previous read of size 8	#0 pthread_cond_signal
# ->   10000   Write of size 8	#0 pthread_cond_destroy
# -> under_lock heap n=10000 no_wait=35 cpus w=2 n=4 tsan_warnings=0
# -> == one report (after_unlock, default options), top frames
# -> WARNING: ThreadSanitizer: data race (pid=N)
# ->   Write of size 8 at 0x7b1800003028 by thread T1:
# ->     #0 pthread_cond_destroy tsan_interceptors_posix.cpp:1215
# ->     #1 done::~done() lifetime.cpp:39
# ->     #2 drop lifetime.cpp:86
# ->   Previous read of size 8 at 0x7b1800003028 by thread T2:
# ->     #0 pthread_cond_signal tsan_interceptors_posix.cpp:1201
# ->     #1 notify lifetime.cpp:115
# ->     #2 notifier lifetime.cpp:144
# ->   Location is heap block of size 96 at 0x7b1800003000 allocated by thread T1:
# -> SUMMARY: ThreadSanitizer: data race lifetime.cpp:39 in done::~done()
```

</details>

`no_wait` đếm số đối tượng mà notifier lock được mutex trước, nên waiter thấy cờ đã bật và không chờ. Tóm tắt:

<div align="center">

| Cách phát hiện | Biến thể | Số đối tượng | Số lỗi mỗi lần chạy | Chỗ lỗi |
|:---|:---|---:|:---|:---|
| `mmap` | `after_unlock` | 5 × 10000 | 0, 0, 0, 0, 0 | - |
| `mmap` | `under_lock` | 5 × 10000 | 0, 0, 0, 0, 0 | - |
| `mmap` | `after_unlock` | 5 × 1000000 | 1, 1, 1, 0, 1 | `__g_size`, `pthread_cond_signal+0x6c` |
| `mmap` | `under_lock` | 5 × 1000000 | 0, 0, 0, 0, 0 | - |
| `mmap`, spin 20 µs | `after_unlock_delay` | 5 × 10000 | 0, 0, 0, 2, 1 | `__wrefs`, `pthread_cond_signal+0x13` |
| `mmap`, spin 20 µs | `under_lock_delay` | 5 × 10000 | 0, 0, 0, 0, 0 | - |
| TSan | `after_unlock` | 5 × 10000 | 1 cảnh báo mỗi lần | Ghi trong `pthread_cond_destroy`, đọc trong `pthread_cond_signal` |
| TSan | `under_lock` | 5 × 10000 | 0 | - |
| TSan, không gộp báo cáo | `after_unlock` | 10000 | 10000 cảnh báo | Như trên, mỗi đối tượng một cảnh báo |
| TSan, không gộp báo cáo | `under_lock` | 10000 | 0 | - |

</div>

TSan mặc định chỉ in một báo cáo cho mỗi cặp stack giống nhau, nên mỗi lần chạy `after_unlock` chỉ có 1 cảnh báo. Lần chạy với `suppress_equal_stacks=0 suppress_equal_addresses=0` tắt việc gộp đó và cho đúng 10000 cảnh báo.

Lab chạy bản build TSan dưới `setarch -R` vì khi ASLR bật, bản build đó gần như không khởi động được. Script dưới đây khởi động nó 100 lần với ASLR bật và 100 lần với `setarch -R`, rồi đếm cách mỗi lần kết thúc:

<details>
<summary>Code (startup.sh)</summary>

```bash
#!/bin/bash
# startup.sh: start the TSan build of lifetime.cpp N times and count how
# each start ends.
#   ./startup.sh N                 (normal start, ASLR on)
#   ./startup.sh N setarch -R      (same start with ASLR off)
# fatal_mapping: TSan printed "unexpected memory mapping"; start= is the first
#   hex digit of the rejected mapping's start address.
# ran: main() printed its result line (TSan race reports do not count here).
# other: neither (exit 139 = killed by SIGSEGV).
# The outer 2>/dev/null only hides bash's own "Segmentation fault" notice.
n=$1
shift
ulimit -c 0
for i in $(seq "$n"); do
    { "$@" /tmp/lifetime_tsan after_unlock heap 10 2 4 > run.out 2> run.err; e=$?; } 2>/dev/null
    if grep -q 'unexpected memory mapping' run.err; then
        a=$(grep -o 'mapping 0x[0-9a-f]*' run.err | cut -d' ' -f2)
        echo "fatal_mapping exit=$e start=${a:0:3}..."
    elif grep -q '^after_unlock' run.out; then
        echo "ran exit=$e"
    else
        echo "other exit=$e"
    fi
done | sort | uniq -c
```

</details>

<details>
<summary>Output</summary>

```bash
uname -r
# -> 6.8.0-40-generic
cat /proc/sys/vm/mmap_rnd_bits
# -> cat: /proc/sys/vm/mmap_rnd_bits: Permission denied
grep -E '^CONFIG_ARCH_MMAP_RND_BITS(_MIN|_MAX)?=' /boot/config-$(uname -r)
# -> CONFIG_ARCH_MMAP_RND_BITS_MIN=28
# -> CONFIG_ARCH_MMAP_RND_BITS_MAX=32
# -> CONFIG_ARCH_MMAP_RND_BITS=32
cut -d' ' -f1-3 /proc/loadavg
# -> 2.43 2.62 2.54
for i in $(seq 1000); do head -c 4 /proc/self/maps; echo; done | sort | sed -n '1p;$p'
# -> 5555
# -> 6554
g++ -std=c++17 -O2 -g -fsanitize=thread -Wall -Wextra -pthread ./lifetime.cpp -o /tmp/lifetime_tsan
/tmp/lifetime_tsan after_unlock heap 10 2 4; echo "exit $?"
# -> FATAL: ThreadSanitizer: unexpected memory mapping 0x610dd98de000-0x610dd98e0000
# -> exit 66
setarch -R /tmp/lifetime_tsan after_unlock heap 10 2 4 2> run.err; echo "exit $?"
# -> after_unlock heap n=10 no_wait=0 cpus w=2 n=4
# -> exit 66
grep -E '^(WARNING|SUMMARY|FATAL|ThreadSanitizer)' run.err | sed 's/pid=[0-9]*/pid=N/'
# -> WARNING: ThreadSanitizer: data race (pid=N)
# -> SUMMARY: ThreadSanitizer: data race lifetime.cpp:39 in done::~done()
# -> ThreadSanitizer: reported 1 warnings
setarch -R /tmp/lifetime_tsan under_lock heap 10 2 4 2> run.err; echo "exit $?"
# -> under_lock heap n=10 no_wait=1 cpus w=2 n=4
# -> exit 0
grep -c '^WARNING' run.err
# -> 0
./startup.sh 100
# ->      51 fatal_mapping exit=66 start=0x5...
# ->      36 fatal_mapping exit=66 start=0x6...
# ->       8 fatal_mapping exit=66 start=0x7...
# ->       4 other exit=139
# ->       1 ran exit=66
./startup.sh 100 setarch -R
# ->     100 ran exit=66
```

</details>

Kernel của lab dùng 32 bit ngẫu nhiên cho địa chỉ mmap (`CONFIG_ARCH_MMAP_RND_BITS=32`). File `mmap_rnd_bits` chỉ root đọc được, nên Output đọc giá trị mặc định trong config của kernel. 1000 lần chạy `head` cho thấy địa chỉ nạp của một chương trình PIE trải từ `5555` tới `6554` ở 4 chữ số hex đầu. TSan của GCC 11.4 chỉ nhận chương trình PIE nạp trong khoảng 0x5500-0x5680 ([`tsan_platform.h`, dòng 37](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/tsan/tsan_platform.h#L37), [dòng 69-70](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/tsan/tsan_platform.h#L69-L70)). Vì vậy 95 trên 100 lần khởi động dừng với `FATAL: ThreadSanitizer: unexpected memory mapping`, ở một vùng nhớ bắt đầu bằng 0x5, 0x6 hay 0x7. 4 lần chết vì `SIGSEGV` (exit 139) mà không in gì, và chỉ 1 lần chạy được. Với `setarch -R`, cả 100 lần đều chạy. TSan thoát với mã 66 cả khi dừng vì lỗi lẫn khi đã in cảnh báo: `after_unlock` thoát 66 vì một cảnh báo data race, còn `under_lock` không có cảnh báo nào và thoát 0.

Một người phát triển TSan giải thích: kernel dùng tối đa 32 bit ngẫu nhiên, còn TSan trên x86-64 Linux chỉ hỗ trợ tới 30 bit ([google/sanitizers, issue 1716](https://github.com/google/sanitizers/issues/1716#issuecomment-1902785983)). Commit sửa của LLVM cho TSan tự chạy lại không có ASLR, và ghi rằng chương trình có thể chết vì `SIGSEGV` trước khi TSan kịp kiểm vùng nhớ ([LLVM, commit 0784b1ee](https://github.com/llvm/llvm-project/commit/0784b1eefa36d4acbb0dacd2d18796e26313b6c5)). libtsan của GCC 11.4 chỉ tự chạy lại như vậy trên aarch64 ([`tsan_platform_linux.cpp`, dòng 286-297](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/tsan/tsan_platform_linux.cpp#L286-L297)), nên trên x86-64 người dùng phải tự gọi `setarch -R`.

### 11.2. Truy cập muộn của notifier

Mục này tìm xem notifier còn đọc và ghi gì trên condvar sau khi waiter đã có thể ra khỏi `wait`. Hai offset trong bảng ở mục 11.1, `+0x13` và `+0x6c`, là vị trí lệnh trong `pthread_cond_signal`. Các lệnh dưới đây đổi chúng ra dòng code, trên đúng file `libc.so.6` mà lab dùng. Không có chương trình nào, chỉ có lệnh và kết quả:

<details>
<summary>Output</summary>

```bash
dpkg-query -W libc6
# -> libc6:amd64	2.35-0ubuntu3.19
readelf -n /lib/x86_64-linux-gnu/libc.so.6 | grep 'Build ID'
# ->     Build ID: 7862ef0b2307b4405b1537ff82261f0cd997fcdb
readelf -Ws /lib/x86_64-linux-gnu/libc.so.6 | grep ' pthread_cond_signal@'
# ->    842: 0000000000093110   798 FUNC    GLOBAL DEFAULT   15 pthread_cond_signal@@GLIBC_2.3.2
# ->    843: 0000000000091d70   101 FUNC    GLOBAL DEFAULT   15 pthread_cond_signal@GLIBC_2.2.5
objdump -T /usr/lib/x86_64-linux-gnu/libstdc++.so.6 | grep pthread_cond_signal
# -> 0000000000000000      DF *UND*	0000000000000000 (GLIBC_2.3.2) pthread_cond_signal
B=0x$(nm -D /lib/x86_64-linux-gnu/libc.so.6 | awk '$3 == "pthread_cond_signal@GLIBC_2.2.5" {print $1}'); echo $B
# -> 0x0000000000091d70
objdump -d --no-show-raw-insn --prefix-addresses --start-address=$((B)) --stop-address=$((B+101)) /lib/x86_64-linux-gnu/libc.so.6 | grep 'jmp.*<pthread_cond_signal@@'
# -> 0000000000091d8b <pthread_cond_signal@GLIBC_2.2.5+0x1b> jmp    0000000000093110 <pthread_cond_signal@@GLIBC_2.3.2>
# -> 0000000000091dc0 <pthread_cond_signal@GLIBC_2.2.5+0x50> jmp    0000000000093110 <pthread_cond_signal@@GLIBC_2.3.2>
printf '#include <pthread.h>\nstruct __pthread_cond_s cv;\n' | gcc -g -c -x c - -o cv.o && gdb -batch -ex 'ptype/ox struct __pthread_cond_s' cv.o | grep __
# -> /* offset      |    size */  type = struct __pthread_cond_s {
# -> /* 0x0000      |  0x0008 */    __atomic_wide_counter __wseq;
# -> /* 0x0008      |  0x0008 */    __atomic_wide_counter __g1_start;
# -> /* 0x0010      |  0x0008 */    unsigned int __g_refs[2];
# -> /* 0x0018      |  0x0008 */    unsigned int __g_size[2];
# -> /* 0x0020      |  0x0004 */    unsigned int __g1_orig_size;
# -> /* 0x0024      |  0x0004 */    unsigned int __wrefs;
# -> /* 0x0028      |  0x0008 */    unsigned int __g_signals[2];
A=0x$(nm -D /lib/x86_64-linux-gnu/libc.so.6 | awk '$3 == "pthread_cond_signal@@GLIBC_2.3.2" {print $1}'); echo $A
# -> 0x0000000000093110
readelf -n /lib/x86_64-linux-gnu/libc.so.6 | grep -A1 'Name: cond_signal$'
# ->     Name: cond_signal
# ->     Location: 0x0000000000093122, Base: 0x00000000001e3e68, Semaphore: 0x0000000000000000
objdump -d --no-show-raw-insn --prefix-addresses --start-address=$((A)) --stop-address=$((A+0xa5)) /lib/x86_64-linux-gnu/libc.so.6 | grep '^0.*<pthread_cond_signal'
# -> 0000000000093110 <pthread_cond_signal@@GLIBC_2.3.2> endbr64 
# -> 0000000000093114 <pthread_cond_signal@@GLIBC_2.3.2+0x4> push   %r15
# -> 0000000000093116 <pthread_cond_signal@@GLIBC_2.3.2+0x6> push   %r14
# -> 0000000000093118 <pthread_cond_signal@@GLIBC_2.3.2+0x8> push   %r13
# -> 000000000009311a <pthread_cond_signal@@GLIBC_2.3.2+0xa> push   %r12
# -> 000000000009311c <pthread_cond_signal@@GLIBC_2.3.2+0xc> push   %rbp
# -> 000000000009311d <pthread_cond_signal@@GLIBC_2.3.2+0xd> push   %rbx
# -> 000000000009311e <pthread_cond_signal@@GLIBC_2.3.2+0xe> sub    $0x28,%rsp
# -> 0000000000093122 <pthread_cond_signal@@GLIBC_2.3.2+0x12> nop
# -> 0000000000093123 <pthread_cond_signal@@GLIBC_2.3.2+0x13> mov    0x24(%rdi),%ebx
# -> 0000000000093126 <pthread_cond_signal@@GLIBC_2.3.2+0x16> mov    %ebx,%eax
# -> 0000000000093128 <pthread_cond_signal@@GLIBC_2.3.2+0x18> shr    $0x3,%eax
# -> 000000000009312b <pthread_cond_signal@@GLIBC_2.3.2+0x1b> je     00000000000931c1 <pthread_cond_signal@@GLIBC_2.3.2+0xb1>
# -> 0000000000093131 <pthread_cond_signal@@GLIBC_2.3.2+0x21> shl    $0x7,%ebx
# -> 0000000000093134 <pthread_cond_signal@@GLIBC_2.3.2+0x24> mov    0x20(%rdi),%eax
# -> 0000000000093137 <pthread_cond_signal@@GLIBC_2.3.2+0x27> mov    %rdi,%r8
# -> 000000000009313a <pthread_cond_signal@@GLIBC_2.3.2+0x2a> lea    0x20(%rdi),%r9
# -> 000000000009313e <pthread_cond_signal@@GLIBC_2.3.2+0x2e> movzbl %bl,%ebx
# -> 0000000000093141 <pthread_cond_signal@@GLIBC_2.3.2+0x31> test   $0x3,%al
# -> 0000000000093143 <pthread_cond_signal@@GLIBC_2.3.2+0x33> jne    00000000000933c0 <pthread_cond_signal@@GLIBC_2.3.2+0x2b0>
# -> 0000000000093149 <pthread_cond_signal@@GLIBC_2.3.2+0x39> mov    %eax,%edx
# -> 000000000009314b <pthread_cond_signal@@GLIBC_2.3.2+0x3b> or     $0x1,%edx
# -> 000000000009314e <pthread_cond_signal@@GLIBC_2.3.2+0x3e> lock cmpxchg %edx,(%r9)
# -> 0000000000093153 <pthread_cond_signal@@GLIBC_2.3.2+0x43> jne    0000000000093141 <pthread_cond_signal@@GLIBC_2.3.2+0x31>
# -> 0000000000093155 <pthread_cond_signal@@GLIBC_2.3.2+0x45> mov    (%r8),%rax
# -> 0000000000093158 <pthread_cond_signal@@GLIBC_2.3.2+0x48> lea    0x28(%r8),%r14
# -> 000000000009315c <pthread_cond_signal@@GLIBC_2.3.2+0x4c> mov    %rax,%rbp
# -> 000000000009315f <pthread_cond_signal@@GLIBC_2.3.2+0x4f> not    %rbp
# -> 0000000000093162 <pthread_cond_signal@@GLIBC_2.3.2+0x52> and    $0x1,%ebp
# -> 0000000000093165 <pthread_cond_signal@@GLIBC_2.3.2+0x55> mov    0x18(%r8,%rbp,4),%edx
# -> 000000000009316a <pthread_cond_signal@@GLIBC_2.3.2+0x5a> mov    %ebp,%r13d
# -> 000000000009316d <pthread_cond_signal@@GLIBC_2.3.2+0x5d> test   %edx,%edx
# -> 000000000009316f <pthread_cond_signal@@GLIBC_2.3.2+0x5f> je     00000000000931d8 <pthread_cond_signal@@GLIBC_2.3.2+0xc8>
# -> 0000000000093171 <pthread_cond_signal@@GLIBC_2.3.2+0x61> lea    (%r14,%rbp,4),%rdi
# -> 0000000000093175 <pthread_cond_signal@@GLIBC_2.3.2+0x65> lock addl $0x2,(%rdi)
# -> 0000000000093179 <pthread_cond_signal@@GLIBC_2.3.2+0x69> mov    %r13d,%eax
# -> 000000000009317c <pthread_cond_signal@@GLIBC_2.3.2+0x6c> subl   $0x1,0x18(%r8,%rax,4)
# -> 0000000000093182 <pthread_cond_signal@@GLIBC_2.3.2+0x72> mov    0x20(%r8),%eax
# -> 0000000000093186 <pthread_cond_signal@@GLIBC_2.3.2+0x76> mov    %eax,%ecx
# -> 0000000000093188 <pthread_cond_signal@@GLIBC_2.3.2+0x78> mov    %eax,%edx
# -> 000000000009318a <pthread_cond_signal@@GLIBC_2.3.2+0x7a> and    $0xfffffffc,%ecx
# -> 000000000009318d <pthread_cond_signal@@GLIBC_2.3.2+0x7d> lock cmpxchg %ecx,(%r9)
# -> 0000000000093192 <pthread_cond_signal@@GLIBC_2.3.2+0x82> jne    0000000000093186 <pthread_cond_signal@@GLIBC_2.3.2+0x76>
# -> 0000000000093194 <pthread_cond_signal@@GLIBC_2.3.2+0x84> and    $0x3,%edx
# -> 0000000000093197 <pthread_cond_signal@@GLIBC_2.3.2+0x87> cmp    $0x2,%edx
# -> 000000000009319a <pthread_cond_signal@@GLIBC_2.3.2+0x8a> je     0000000000093380 <pthread_cond_signal@@GLIBC_2.3.2+0x270>
# -> 00000000000931a0 <pthread_cond_signal@@GLIBC_2.3.2+0x90> mov    %ebx,%esi
# -> 00000000000931a2 <pthread_cond_signal@@GLIBC_2.3.2+0x92> xor    $0x81,%sil
# -> 00000000000931a6 <pthread_cond_signal@@GLIBC_2.3.2+0x96> xor    %r10d,%r10d
# -> 00000000000931a9 <pthread_cond_signal@@GLIBC_2.3.2+0x99> mov    $0x1,%edx
# -> 00000000000931ae <pthread_cond_signal@@GLIBC_2.3.2+0x9e> mov    $0xca,%eax
# -> 00000000000931b3 <pthread_cond_signal@@GLIBC_2.3.2+0xa3> syscall 
```

</details>

Từ trên xuống, Output cho thấy:

- **File được đọc.** Gói `libc6` là bản `2.35-0ubuntu3.19`, và build ID xác định đúng file đó. Bản build khác có thể có offset khác.
- **Symbol nào là hàm thật.** Bản mặc định `pthread_cond_signal@@GLIBC_2.3.2` ở 0x93110, dài 798 byte, là hàm của condvar mới ([dòng 97-98](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L97-L98)). Bản `@GLIBC_2.2.5` ở 0x91d70, dài 101 byte, chỉ dành cho chương trình link trước glibc 2.3.2, và hai lệnh `jmp` của nó nhảy thẳng sang 0x93110. libstdc++ gọi bản `GLIBC_2.3.2`, nên `notify_one` đi vào hàm ở 0x93110.
- **Offset của các trường**, đọc từ header đã cài: `__g_size` ở 0x18, `__g1_orig_size` ở 0x20, `__wrefs` ở 0x24, `__g_signals` ở 0x28.
- **Lệnh `nop` ở `+0x12`** là điểm probe `cond_signal` của SystemTap ([dòng 36](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L36)), vì `readelf -n` in địa chỉ 0x93122 = 0x93110 + 0x12.

Trong listing, `%rdi` là con trỏ condvar, sau đó được chép sang `%r8`. Các lệnh chạm vào condvar:

<div align="center">

| Offset | Lệnh | Dòng code |
|:---|:---|:---|
| `+0x13` | `mov 0x24(%rdi),%ebx` | Đọc `__wrefs` ([dòng 41](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L41)), lệnh đầu tiên đọc condvar |
| `+0x24` tới `+0x43` | Đọc `0x20(%rdi)`, rồi `lock cmpxchg` trên nó | Lock khóa nội bộ trong `__g1_orig_size` ([`pthread_cond_common.c`, dòng 116-121](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_common.c#L116-L121)) |
| `+0x45` | `mov (%r8),%rax` | Đọc `__wseq` để tính `g1` ([dòng 66-67](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L66-L67)) |
| `+0x55` tới `+0x5f` | Đọc `0x18(%r8,%rbp,4)`, `test`, `je` | `__g_size[g1] != 0` ([dòng 76](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L76)) |
| `+0x65` | `lock addl $0x2,(%rdi)` | Cộng signal vào `__g_signals[g1]` ([dòng 84](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L84)) |
| `+0x6c` | `subl $0x1,0x18(%r8,%rax,4)` | `__g_size[g1]--` ([dòng 85](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L85)) |
| `+0x72` tới `+0x8a` | Vòng `lock cmpxchg` xóa hai bit thấp của `__g1_orig_size` | Trả khóa nội bộ ([dòng 90](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L90)) |
| `+0x90` tới `+0xa3` | `mov $0xca,%eax`, `syscall` | Futex wake trên `__g_signals[g1]` ([dòng 92-93](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L92-L93)), 0xca = 202 là số của syscall `futex` |

</div>

Giữa `+0x65` và `+0x6c` chỉ có một lệnh chép thanh ghi, ở `+0x69`. Page fault là loại exception "fault", và với fault, CPU lưu địa chỉ của chính lệnh gây lỗi ([AMD64 APM tập 2, mục 8.1.3](https://docs.amd.com/v/u/en-US/24593_3.46_APM_Vol2)). Vì vậy lỗi ở `+0x13` là lệnh đọc `__wrefs`, và lỗi ở `+0x6c` là lệnh trừ `__g_size[g1]`.

Waiter không thể ra khỏi `wait` trước khi signal xuất hiện trong `__g_signals`, tức trước dòng 84. Từ dòng đó trở đi, notifier còn làm ba việc:

1. Ghi `__g_size[g1]--` ở dòng 85.
2. Trả lock nội bộ ở [dòng 90](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L90), một lệnh đọc-sửa-ghi trên `__g1_orig_size`.
3. Gọi futex wake trên `__g_signals[g1]` ở [dòng 92-93](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c#L92-L93).

Việc 1 và 2 gây lỗi khi page đã bị `munmap`, và ghi đè lên đối tượng khác khi bộ nhớ đã được cấp lại sau `delete`. Việc 3 thì không. Với futex private, kernel chỉ dùng địa chỉ làm khóa mà không đọc page ([`core.c`, dòng 248-268](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/core.c#L248-L268)). Chương trình nhỏ dưới đây gọi futex wake trên một page đã `munmap`:

<details>
<summary>Code</summary>

```cpp
// futex_unmapped: FUTEX_WAKE on an address whose page was already munmapped.
// A private wake only hashes (mm, address) and does not touch the page; a
// shared wake has to look the page up and fails with EFAULT.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread futex_unmapped.cpp -o /tmp/futex_unmapped
//   /tmp/futex_unmapped
#include <cerrno>
#include <cstdio>
#include <linux/futex.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

static void wake(void* addr, int op, const char* name)
{
    long r = syscall(SYS_futex, addr, op, 1, nullptr, nullptr, 0);
    printf("%s wake on unmapped page: ret=%ld errno=%d\n", name, r, r < 0 ? errno : 0);
}

int main()
{
    void* p = mmap(nullptr, 4096, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    munmap(p, 4096);
    char* g_signals = static_cast<char*>(p) + 80;
    wake(g_signals, FUTEX_WAKE_PRIVATE, "private");
    wake(g_signals, FUTEX_WAKE, "shared");
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread futex_unmapped.cpp -o /tmp/futex_unmapped && /tmp/futex_unmapped
# -> private wake on unmapped page: ret=0 errno=0
# -> shared wake on unmapped page: ret=-1 errno=14
```

</details>

Wake private trả 0. Wake shared trả lỗi 14, tức `EFAULT`, và glibc cố ý bỏ qua lỗi này. Comment của glibc nhắc tới quy định của POSIX về lúc được hủy đối tượng đồng bộ. Theo comment đó, futex wake vì vậy có thể nhắm vào một đối tượng đã bị hủy, đã được dùng lại hay đã bị unmap ([`futex-internal.h`, dòng 57-66](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/futex-internal.h#L57-L66), [dòng 215](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/futex-internal.h#L215)). Phần nguy hiểm của một lần `notify_one` muộn vì thế là phần chạy ở user space, từ dòng 41 tới dòng 90.

Ba nhóm kết quả:

- **Lỗi tự nhiên ở `__g_size`: 4 lần trên 5 triệu đối tượng.** Lỗi này cần một thứ tự hiếm: giữa lệnh `+0x65` của dòng 84 và lệnh `+0x6c` của dòng 85, waiter phải kịp lấy signal, lock lại mutex, trả về, hủy đối tượng và `munmap` xong. Vậy notifier phải bị dừng vài µs đúng giữa hai lệnh đó. Lab không đo vì sao notifier bị dừng. Chạy 5 × 10000 đối tượng không lỗi lần nào cũng không chứng minh được gì: với tỉ lệ khoảng 0.8 trên một triệu, kỳ vọng là 0.008 lỗi mỗi lần chạy.
- **Lỗi ở `__wrefs` khi spin 20 µs trước `notify_one`.** Ở hai lần chạy có lỗi, số lỗi đúng bằng số đối tượng `no_wait`: 2 trên 2 và 1 trên 1. Ba lần chạy còn lại không có đối tượng `no_wait` nào và không lỗi. Waiter lock được mutex trong 20 µs đó, thấy cờ, hủy đối tượng, và `notify_one` bắt đầu trên một page đã mất. Biến thể này chỉ nới khoảng hở trước `notify_one`, không nới khoảng hở bên trong nó.
- **`under_lock` không lỗi lần nào, kể cả khi spin 20 µs trong lúc giữ mutex.** Waiter phải lock lại mutex trước khi ra khỏi `wait` (bước 10 của wait, mục 6.2), mà notifier giữ mutex tới khi `notify_one` trả về. Sau lệnh unlock, `pthread_mutex_unlock` chỉ còn có thể gọi futex wake trên mutex word, và lời gọi đó vô hại như đã thấy ở trên. `under_lock_delay` có 9 đối tượng `no_wait`, tình huống đã gây lỗi cả 3 lần gặp ở `after_unlock_delay`, và không đối tượng nào lỗi.

TSan báo lỗi theo cách khác. Nó không cần thứ tự xấu xảy ra thật, mà kiểm quan hệ happens-before. Ở `after_unlock`, lần release cuối của notifier trên đối tượng là lệnh unlock, xảy ra trước `notify_one`. Không gì xếp lệnh đọc trong `pthread_cond_signal` trước lệnh hủy của waiter, nên TSan báo cả 10000 đối tượng. Trong cả 10000 báo cáo, lệnh đọc thật sự xảy ra trước lệnh ghi của destroy: TSan in nó là `Previous read`. Ở `under_lock` có một chuỗi: notifier đọc condvar, unlock, waiter lock, rồi hủy. Chuỗi đó là happens-before, nên TSan không báo gì.

### 11.3. Destroy của glibc

`pthread_cond_destroy` của glibc bật bit 2 (giá trị 4) trong `__wrefs`, rồi chờ tới khi `__wrefs >> 3` về 0 ([`pthread_cond_destroy.c`, dòng 49-56](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_destroy.c#L49-L56)). Nó chỉ chờ waiter đã đăng ký và chưa xác nhận thức (bước 2 và bước 9 của wait, mục 6.2). Notifier không bao giờ đăng ký vào `__wrefs`, nên destroy không chờ nó. Comment ngay trên hàm nói rõ: chương trình đúng phải bảo đảm không có signal hay broadcast nào chạy đồng thời với destroy, và destroy phải xảy ra sau các lời gọi đó ([dòng 29-39](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_destroy.c#L29-L39)).

Quy tắc rút ra: khi waiter có thể hủy condvar ngay sau khi `wait` trả về, gọi notify trong lúc còn giữ mutex. Đây đúng là ví dụ của POSIX ở trên, và là biến thể `own` ở mục 8. Cách khác là để notifier cùng sở hữu đối tượng, ví dụ bằng `std::shared_ptr`, cho tới khi notify xong.

## 12. Condvar giữa các process

POSIX cho phép đặt condvar trong bộ nhớ dùng chung giữa các process, với thuộc tính `PTHREAD_PROCESS_SHARED` ([POSIX, `pthread_condattr_getpshared`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_condattr_getpshared.html#tag_17_426_03)). glibc lưu thuộc tính này ở bit 0 của `__wrefs` ([`pthread_cond_init.c`, dòng 32-45](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_init.c#L32-L45)), và khi đó dùng op futex không có cờ private. `std::condition_variable` không có thuộc tính này, giống `std::mutex` (mục 3.1 của [process_shared_mutex.md](../mutex/types/process_shared_mutex/process_shared_mutex.md)).

Mutex dùng chung có cách xử lý process chết khi đang giữ khóa: robust mutex (mục 6 của [process_shared_mutex.md](../mutex/types/process_shared_mutex/process_shared_mutex.md) và [robust.md](../mutex/types/robust/robust.md)). Condvar thì không có cơ chế nào như vậy. Waiter đã đăng ký ở bước 2 và bước 5 của wait (mục 6.2) bằng cách cộng vào `__wrefs` và `__g_refs[g]`. Nó chỉ trừ lại ở user space, sau khi futex trả về. Process bị `SIGKILL` khi đang ngủ trong futex thì không bao giờ quay lại user space.

### 12.1. Lab waiter bị kill

Chương trình dưới đây tạo một mutex và một condvar dùng chung trong vùng `MAP_SHARED | MAP_ANONYMOUS`, trước khi `fork`. Mỗi bước chạy trong một process con riêng: chờ (`wA` là A chờ), kill (`kA`), signal (`s`), broadcast (`b`) và destroy (`d`). Sau mỗi bước, process cha in mọi trường của condvar. Ký hiệu `a/b` tách phần đếm và các bit thấp: `wseq a/b` là `__wseq >> 1` và `__wseq & 1`. `g1_orig_size a/b` là kích thước G1 ban đầu và lock nội bộ (0 rảnh, 1 bị giữ, 2 bị giữ và có thread chờ). `wrefs a/b` là `__wrefs >> 3` và ba bit thấp: bit 0 là dùng chung, bit 2 là destroy đang chờ. `g_refs`, `g_size` và `g_signals` in giá trị thô của hai slot. Process cha còn đọc `/proc/<pid>/syscall` của process con để in futex nó đang chờ. Process con nào sau 1000 ms chưa xong thì bị in `still blocked` rồi bị kill. Bảy kịch bản khác nhau ở thứ tự các bước:

<details>
<summary>Code (dead_waiter.cpp)</summary>

```cpp
// dead_waiter.cpp: a process killed (SIGKILL) while it waits on a
// process-shared condvar keeps its references in the shared memory.
// Every step runs in a child; the parent prints the condvar fields after it.
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread dead_waiter.cpp -o /tmp/dead_waiter && /tmp/dead_waiter control
// Scenarios: control, kill, robust, early, early2, lost, empty.
// Optional second argument: helper deadline in ms (default 1000).
#include <gnu/libc-version.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

struct shared {
  pthread_mutex_t m;
  pthread_cond_t c;
};

static shared* sh;
static std::map<char, pid_t> waiters;
static int n_signal = 0;
static int deadline_ms = 1000;

static void sleep_ms(int ms) {
  timespec ts{ms / 1000, (ms % 1000) * 1000000L};
  nanosleep(&ts, nullptr);
}

static std::string read_file(const std::string& path) {
  FILE* f = fopen(path.c_str(), "r");
  if (!f) return "?";
  char buf[512];
  size_t n = fread(buf, 1, sizeof buf - 1, f);
  fclose(f);
  buf[n] = 0;
  std::string s(buf);
  while (!s.empty() && s.back() == '\n') s.pop_back();
  return s;
}

static char state_of(pid_t pid) {
  std::string st = read_file("/proc/" + std::to_string(pid) + "/stat");
  size_t p = st.rfind(')');
  if (p == std::string::npos || p + 2 >= st.size()) return '?';
  return st[p + 2];
}

static std::string wchan_of(pid_t pid) {
  return read_file("/proc/" + std::to_string(pid) + "/wchan");
}

static std::string field_name(unsigned long a) {
  auto& d = sh->c.__data;
  std::map<unsigned long, std::string> f = {
      {(unsigned long)&d.__g_refs[0], "g_refs[0]"},
      {(unsigned long)&d.__g_refs[1], "g_refs[1]"},
      {(unsigned long)&d.__g1_orig_size, "g1_orig_size"},
      {(unsigned long)&d.__wrefs, "wrefs"},
      {(unsigned long)&d.__g_signals[0], "g_signals[0]"},
      {(unsigned long)&d.__g_signals[1], "g_signals[1]"},
      {(unsigned long)&sh->m.__data.__lock, "mutex"}};
  auto it = f.find(a);
  return it == f.end() ? "other" : it->second;
}

static std::string futex_of(pid_t pid) {
  std::string sc = read_file("/proc/" + std::to_string(pid) + "/syscall");
  unsigned long nr, addr, op, val;
  if (sscanf(sc.c_str(), "%lu %lx %lx %lx", &nr, &addr, &op, &val) != 4 || nr != 202)
    return "syscall " + sc.substr(0, sc.find(' '));
  return "futex(" + field_name(addr) + ", op " + std::to_string(op) + ", val " +
         std::to_string(val) + ")";
}

static std::string where(pid_t pid) {
  return std::string("state ") + state_of(pid) + ", wchan " + wchan_of(pid) +
         ", " + futex_of(pid);
}

static unsigned ld(unsigned* p) { return __atomic_load_n(p, __ATOMIC_SEQ_CST); }

static void dump() {
  auto& d = sh->c.__data;
  unsigned long long wseq = __atomic_load_n(&d.__wseq.__value64, __ATOMIC_SEQ_CST);
  unsigned long long g1s = __atomic_load_n(&d.__g1_start.__value64, __ATOMIC_SEQ_CST);
  unsigned orig = ld(&d.__g1_orig_size);
  unsigned wrefs = ld(&d.__wrefs);
  printf("    wseq %llu/%llu  g1_start %llu/%llu  g1_orig_size %u/%u  wrefs %u/%u\n",
         wseq >> 1, wseq & 1, g1s >> 1, g1s & 1, orig >> 2, orig & 3,
         wrefs >> 3, wrefs & 7);
  printf("    g_refs %u,%u  g_size %u,%u  g_signals %u,%u\n",
         ld(&d.__g_refs[0]), ld(&d.__g_refs[1]), ld(&d.__g_size[0]),
         ld(&d.__g_size[1]), ld(&d.__g_signals[0]), ld(&d.__g_signals[1]));
}

static void collect_woken(int ms) {
  std::string woken;
  for (int t = 0; t < ms; t++) {
    for (auto it = waiters.begin(); it != waiters.end();) {
      int st;
      if (waitpid(it->second, &st, WNOHANG) == it->second) {
        woken += std::string(" ") + it->first + "(exit " +
                 std::to_string(WEXITSTATUS(st)) + ")";
        it = waiters.erase(it);
      } else {
        ++it;
      }
    }
    sleep_ms(1);
  }
  printf("    returned from wait:%s\n", woken.empty() ? " none" : woken.c_str());
}

static void do_wait(char name) {
  pid_t pid = fork();
  if (pid == 0) {
    int r = pthread_mutex_lock(&sh->m);
    if (r == EOWNERDEAD) pthread_mutex_consistent(&sh->m);
    r = pthread_cond_wait(&sh->c, &sh->m);
    pthread_mutex_unlock(&sh->m);
    _exit(r);
  }
  waiters[name] = pid;
  for (int t = 0; t < 2000; t++) {
    if (state_of(pid) == 'S' && wchan_of(pid) == "futex_wait_queue") break;
    sleep_ms(1);
  }
  printf("wait %c: %c is %s\n", name, name, where(pid).c_str());
}

static void do_kill(char name) {
  pid_t pid = waiters[name];
  printf("kill %c: before kill %c is %s\n", name, name, where(pid).c_str());
  kill(pid, SIGKILL);
  int st;
  waitpid(pid, &st, 0);
  waiters.erase(name);
  int r = pthread_mutex_lock(&sh->m);
  printf("    %c died by signal %d; parent pthread_mutex_lock -> %s\n", name,
         WTERMSIG(st), r == 0 ? "0" : strerror(r));
  if (r == EOWNERDEAD) pthread_mutex_consistent(&sh->m);
  pthread_mutex_unlock(&sh->m);
}

static void do_helper(char op) {
  std::string what;
  if (op == 's') what = "signal #" + std::to_string(++n_signal);
  else if (op == 'b') what = "broadcast";
  else what = "destroy";
  pid_t pid = fork();
  if (pid == 0) {
    if (op == 's') _exit(pthread_cond_signal(&sh->c));
    if (op == 'b') _exit(pthread_cond_broadcast(&sh->c));
    _exit(pthread_cond_destroy(&sh->c));
  }
  int st;
  for (int t = 0; t < deadline_ms; t++) {
    if (waitpid(pid, &st, WNOHANG) == pid) {
      printf("%s: returned %d\n", what.c_str(), WEXITSTATUS(st));
      if (op != 'd') collect_woken(300);
      return;
    }
    sleep_ms(1);
  }
  printf("%s: still blocked after %d ms, %s; killed\n", what.c_str(),
         deadline_ms, where(pid).c_str());
  kill(pid, SIGKILL);
  waitpid(pid, &st, 0);
  if (op != 'd') collect_woken(300);
}

static void run(const char* name, bool robust, const std::vector<std::string>& steps) {
  sh = static_cast<shared*>(mmap(nullptr, sizeof(shared), PROT_READ | PROT_WRITE,
                                 MAP_SHARED | MAP_ANONYMOUS, -1, 0));
  pthread_mutexattr_t ma;
  pthread_mutexattr_init(&ma);
  pthread_mutexattr_setpshared(&ma, PTHREAD_PROCESS_SHARED);
  if (robust) pthread_mutexattr_setrobust(&ma, PTHREAD_MUTEX_ROBUST);
  pthread_mutex_init(&sh->m, &ma);
  pthread_condattr_t ca;
  pthread_condattr_init(&ca);
  pthread_condattr_setpshared(&ca, PTHREAD_PROCESS_SHARED);
  pthread_cond_init(&sh->c, &ca);

  std::string seq;
  for (auto& s : steps) seq += " " + s;
  printf("== %s: glibc %s, %s mutex, steps:%s\n", name, gnu_get_libc_version(),
         robust ? "robust" : "normal", seq.c_str());
  printf("init:\n");
  dump();
  for (auto& s : steps) {
    if (s[0] == 'w') do_wait(s[1]);
    else if (s[0] == 'k') do_kill(s[1]);
    else do_helper(s[0]);
    dump();
  }
  for (auto& w : waiters) {
    printf("end: %c never returned, %s; killed\n", w.first, where(w.second).c_str());
    kill(w.second, SIGKILL);
    waitpid(w.second, nullptr, 0);
  }
  waiters.clear();
  munmap(sh, sizeof(shared));
}

int main(int argc, char** argv) {
  setvbuf(stdout, nullptr, _IOLBF, 0);
  std::string sc = argc > 1 ? argv[1] : "kill";
  if (argc > 2) deadline_ms = std::stoi(argv[2]);
  if (sc == "control") run("control", false, {"wA", "s", "wB", "s", "b", "d"});
  else if (sc == "kill") run("kill", false, {"wA", "kA", "s", "wB", "s", "b", "d"});
  else if (sc == "robust") run("robust", true, {"wA", "kA", "s", "wB", "s", "b", "d"});
  else if (sc == "early") run("early", false, {"wA", "wB", "kA", "s", "s", "wC", "s", "b", "d"});
  else if (sc == "early2") run("early2", false, {"wA", "kA", "wB", "s", "s", "wC", "s", "b", "d"});
  else if (sc == "lost") run("lost", false, {"wA", "wB", "kA", "s", "wC", "s", "s", "b", "d"});
  else if (sc == "empty") run("empty", false, {"wA", "kA", "s", "s", "b", "d"});
  else return 2;
  return 0;
}
```

</details>

<details>
<summary>Code (repeat.sh)</summary>

```bash
#!/bin/bash
# repeat.sh: run every dead_waiter scenario N times; one line per distinct output.
#   bash repeat.sh 10
n=${1:-10}
for s in control kill robust early early2 lost empty; do
  for i in $(seq "$n"); do
    out=$(/tmp/dead_waiter "$s")
    h=$(printf '%s\n' "$out" | md5sum | cut -c1-8)
    b=$(printf '%s\n' "$out" | grep -c 'still blocked')
    w=$(printf '%s\n' "$out" | grep -c 'never returned')
    echo "output $h, helpers blocked $b, waiters never returned $w"
  done | sort | uniq -c | sed "s/^ *\([0-9]*\) /$s: \1 of $n runs: /"
done
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread dead_waiter.cpp -o /tmp/dead_waiter && /tmp/dead_waiter control
# -> == control: glibc 2.35, normal mutex, steps: wA s wB s b d
# -> init:
# ->     wseq 0/0  g1_start 0/0  g1_orig_size 0/0  wrefs 0/1
# ->     g_refs 0,0  g_size 0,0  g_signals 0,0
# -> wait A: A is state S, wchan futex_wait_queue, futex(g_signals[0], op 265, val 0)
# ->     wseq 1/0  g1_start 0/0  g1_orig_size 0/0  wrefs 1/1
# ->     g_refs 2,0  g_size 0,0  g_signals 0,0
# -> signal #1: returned 0
# ->     returned from wait: A(exit 0)
# ->     wseq 1/1  g1_start 0/1  g1_orig_size 1/0  wrefs 0/1
# ->     g_refs 0,0  g_size 0,0  g_signals 0,0
# -> wait B: B is state S, wchan futex_wait_queue, futex(g_signals[1], op 265, val 0)
# ->     wseq 2/1  g1_start 0/1  g1_orig_size 1/0  wrefs 1/1
# ->     g_refs 0,2  g_size 0,0  g_signals 0,0
# -> signal #2: returned 0
# ->     returned from wait: B(exit 0)
# ->     wseq 2/0  g1_start 1/0  g1_orig_size 1/0  wrefs 0/1
# ->     g_refs 0,0  g_size 0,0  g_signals 0,0
# -> broadcast: returned 0
# ->     returned from wait: none
# ->     wseq 2/0  g1_start 1/0  g1_orig_size 1/0  wrefs 0/1
# ->     g_refs 0,0  g_size 0,0  g_signals 0,0
# -> destroy: returned 0
# ->     wseq 2/0  g1_start 1/0  g1_orig_size 1/0  wrefs 0/5
# ->     g_refs 0,0  g_size 0,0  g_signals 0,0
/tmp/dead_waiter kill
# -> == kill: glibc 2.35, normal mutex, steps: wA kA s wB s b d
# -> init:
# ->     wseq 0/0  g1_start 0/0  g1_orig_size 0/0  wrefs 0/1
# ->     g_refs 0,0  g_size 0,0  g_signals 0,0
# -> wait A: A is state S, wchan futex_wait_queue, futex(g_signals[0], op 265, val 0)
# ->     wseq 1/0  g1_start 0/0  g1_orig_size 0/0  wrefs 1/1
# ->     g_refs 2,0  g_size 0,0  g_signals 0,0
# -> kill A: before kill A is state S, wchan futex_wait_queue, futex(g_signals[0], op 265, val 0)
# ->     A died by signal 9; parent pthread_mutex_lock -> 0
# ->     wseq 1/0  g1_start 0/0  g1_orig_size 0/0  wrefs 1/1
# ->     g_refs 2,0  g_size 0,0  g_signals 0,0
# -> signal #1: returned 0
# ->     returned from wait: none
# ->     wseq 1/1  g1_start 0/1  g1_orig_size 1/0  wrefs 1/1
# ->     g_refs 2,0  g_size 0,0  g_signals 2,0
# -> wait B: B is state S, wchan futex_wait_queue, futex(g_signals[1], op 265, val 0)
# ->     wseq 2/1  g1_start 0/1  g1_orig_size 1/0  wrefs 2/1
# ->     g_refs 2,2  g_size 0,0  g_signals 2,0
# -> signal #2: still blocked after 1000 ms, state S, wchan futex_wait_queue, futex(g_refs[0], op 0, val 3); killed
# ->     returned from wait: none
# ->     wseq 2/1  g1_start 0/1  g1_orig_size 1/1  wrefs 2/1
# ->     g_refs 3,2  g_size 0,0  g_signals 3,0
# -> broadcast: still blocked after 1000 ms, state S, wchan futex_wait_queue, futex(g1_orig_size, op 0, val 6); killed
# ->     returned from wait: none
# ->     wseq 2/1  g1_start 0/1  g1_orig_size 1/2  wrefs 2/1
# ->     g_refs 3,2  g_size 0,0  g_signals 3,0
# -> destroy: still blocked after 1000 ms, state S, wchan futex_wait_queue, futex(wrefs, op 0, val 21); killed
# ->     wseq 2/1  g1_start 0/1  g1_orig_size 1/2  wrefs 2/5
# ->     g_refs 3,2  g_size 0,0  g_signals 3,0
# -> end: B never returned, state S, wchan futex_wait_queue, futex(g_signals[1], op 265, val 0); killed
/tmp/dead_waiter robust
# -> == robust: glibc 2.35, robust mutex, steps: wA kA s wB s b d
# -> init:
# ->     wseq 0/0  g1_start 0/0  g1_orig_size 0/0  wrefs 0/1
# ->     g_refs 0,0  g_size 0,0  g_signals 0,0
# -> wait A: A is state S, wchan futex_wait_queue, futex(g_signals[0], op 265, val 0)
# ->     wseq 1/0  g1_start 0/0  g1_orig_size 0/0  wrefs 1/1
# ->     g_refs 2,0  g_size 0,0  g_signals 0,0
# -> kill A: before kill A is state S, wchan futex_wait_queue, futex(g_signals[0], op 265, val 0)
# ->     A died by signal 9; parent pthread_mutex_lock -> 0
# ->     wseq 1/0  g1_start 0/0  g1_orig_size 0/0  wrefs 1/1
# ->     g_refs 2,0  g_size 0,0  g_signals 0,0
# -> signal #1: returned 0
# ->     returned from wait: none
# ->     wseq 1/1  g1_start 0/1  g1_orig_size 1/0  wrefs 1/1
# ->     g_refs 2,0  g_size 0,0  g_signals 2,0
# -> wait B: B is state S, wchan futex_wait_queue, futex(g_signals[1], op 265, val 0)
# ->     wseq 2/1  g1_start 0/1  g1_orig_size 1/0  wrefs 2/1
# ->     g_refs 2,2  g_size 0,0  g_signals 2,0
# -> signal #2: still blocked after 1000 ms, state S, wchan futex_wait_queue, futex(g_refs[0], op 0, val 3); killed
# ->     returned from wait: none
# ->     wseq 2/1  g1_start 0/1  g1_orig_size 1/1  wrefs 2/1
# ->     g_refs 3,2  g_size 0,0  g_signals 3,0
# -> broadcast: still blocked after 1000 ms, state S, wchan futex_wait_queue, futex(g1_orig_size, op 0, val 6); killed
# ->     returned from wait: none
# ->     wseq 2/1  g1_start 0/1  g1_orig_size 1/2  wrefs 2/1
# ->     g_refs 3,2  g_size 0,0  g_signals 3,0
# -> destroy: still blocked after 1000 ms, state S, wchan futex_wait_queue, futex(wrefs, op 0, val 21); killed
# ->     wseq 2/1  g1_start 0/1  g1_orig_size 1/2  wrefs 2/5
# ->     g_refs 3,2  g_size 0,0  g_signals 3,0
# -> end: B never returned, state S, wchan futex_wait_queue, futex(g_signals[1], op 265, val 0); killed
/tmp/dead_waiter early
# -> == early: glibc 2.35, normal mutex, steps: wA wB kA s s wC s b d
# -> init:
# ->     wseq 0/0  g1_start 0/0  g1_orig_size 0/0  wrefs 0/1
# ->     g_refs 0,0  g_size 0,0  g_signals 0,0
# -> wait A: A is state S, wchan futex_wait_queue, futex(g_signals[0], op 265, val 0)
# ->     wseq 1/0  g1_start 0/0  g1_orig_size 0/0  wrefs 1/1
# ->     g_refs 2,0  g_size 0,0  g_signals 0,0
# -> wait B: B is state S, wchan futex_wait_queue, futex(g_signals[0], op 265, val 0)
# ->     wseq 2/0  g1_start 0/0  g1_orig_size 0/0  wrefs 2/1
# ->     g_refs 4,0  g_size 0,0  g_signals 0,0
# -> kill A: before kill A is state S, wchan futex_wait_queue, futex(g_signals[0], op 265, val 0)
# ->     A died by signal 9; parent pthread_mutex_lock -> 0
# ->     wseq 2/0  g1_start 0/0  g1_orig_size 0/0  wrefs 2/1
# ->     g_refs 4,0  g_size 0,0  g_signals 0,0
# -> signal #1: returned 0
# ->     returned from wait: B(exit 0)
# ->     wseq 2/1  g1_start 0/1  g1_orig_size 2/0  wrefs 1/1
# ->     g_refs 2,0  g_size 1,0  g_signals 0,0
# -> signal #2: returned 0
# ->     returned from wait: none
# ->     wseq 2/1  g1_start 0/1  g1_orig_size 2/0  wrefs 1/1
# ->     g_refs 2,0  g_size 0,0  g_signals 2,0
# -> wait C: C is state S, wchan futex_wait_queue, futex(g_signals[1], op 265, val 0)
# ->     wseq 3/1  g1_start 0/1  g1_orig_size 2/0  wrefs 2/1
# ->     g_refs 2,2  g_size 0,0  g_signals 2,0
# -> signal #3: still blocked after 1000 ms, state S, wchan futex_wait_queue, futex(g_refs[0], op 0, val 3); killed
# ->     returned from wait: none
# ->     wseq 3/1  g1_start 0/1  g1_orig_size 2/1  wrefs 2/1
# ->     g_refs 3,2  g_size 0,0  g_signals 3,0
# -> broadcast: still blocked after 1000 ms, state S, wchan futex_wait_queue, futex(g1_orig_size, op 0, val 10); killed
# ->     returned from wait: none
# ->     wseq 3/1  g1_start 0/1  g1_orig_size 2/2  wrefs 2/1
# ->     g_refs 3,2  g_size 0,0  g_signals 3,0
# -> destroy: still blocked after 1000 ms, state S, wchan futex_wait_queue, futex(wrefs, op 0, val 21); killed
# ->     wseq 3/1  g1_start 0/1  g1_orig_size 2/2  wrefs 2/5
# ->     g_refs 3,2  g_size 0,0  g_signals 3,0
# -> end: C never returned, state S, wchan futex_wait_queue, futex(g_signals[1], op 265, val 0); killed
/tmp/dead_waiter early2
# -> == early2: glibc 2.35, normal mutex, steps: wA kA wB s s wC s b d
# -> init:
# ->     wseq 0/0  g1_start 0/0  g1_orig_size 0/0  wrefs 0/1
# ->     g_refs 0,0  g_size 0,0  g_signals 0,0
# -> wait A: A is state S, wchan futex_wait_queue, futex(g_signals[0], op 265, val 0)
# ->     wseq 1/0  g1_start 0/0  g1_orig_size 0/0  wrefs 1/1
# ->     g_refs 2,0  g_size 0,0  g_signals 0,0
# -> kill A: before kill A is state S, wchan futex_wait_queue, futex(g_signals[0], op 265, val 0)
# ->     A died by signal 9; parent pthread_mutex_lock -> 0
# ->     wseq 1/0  g1_start 0/0  g1_orig_size 0/0  wrefs 1/1
# ->     g_refs 2,0  g_size 0,0  g_signals 0,0
# -> wait B: B is state S, wchan futex_wait_queue, futex(g_signals[0], op 265, val 0)
# ->     wseq 2/0  g1_start 0/0  g1_orig_size 0/0  wrefs 2/1
# ->     g_refs 4,0  g_size 0,0  g_signals 0,0
# -> signal #1: returned 0
# ->     returned from wait: B(exit 0)
# ->     wseq 2/1  g1_start 0/1  g1_orig_size 2/0  wrefs 1/1
# ->     g_refs 2,0  g_size 1,0  g_signals 0,0
# -> signal #2: returned 0
# ->     returned from wait: none
# ->     wseq 2/1  g1_start 0/1  g1_orig_size 2/0  wrefs 1/1
# ->     g_refs 2,0  g_size 0,0  g_signals 2,0
# -> wait C: C is state S, wchan futex_wait_queue, futex(g_signals[1], op 265, val 0)
# ->     wseq 3/1  g1_start 0/1  g1_orig_size 2/0  wrefs 2/1
# ->     g_refs 2,2  g_size 0,0  g_signals 2,0
# -> signal #3: still blocked after 1000 ms, state S, wchan futex_wait_queue, futex(g_refs[0], op 0, val 3); killed
# ->     returned from wait: none
# ->     wseq 3/1  g1_start 0/1  g1_orig_size 2/1  wrefs 2/1
# ->     g_refs 3,2  g_size 0,0  g_signals 3,0
# -> broadcast: still blocked after 1000 ms, state S, wchan futex_wait_queue, futex(g1_orig_size, op 0, val 10); killed
# ->     returned from wait: none
# ->     wseq 3/1  g1_start 0/1  g1_orig_size 2/2  wrefs 2/1
# ->     g_refs 3,2  g_size 0,0  g_signals 3,0
# -> destroy: still blocked after 1000 ms, state S, wchan futex_wait_queue, futex(wrefs, op 0, val 21); killed
# ->     wseq 3/1  g1_start 0/1  g1_orig_size 2/2  wrefs 2/5
# ->     g_refs 3,2  g_size 0,0  g_signals 3,0
# -> end: C never returned, state S, wchan futex_wait_queue, futex(g_signals[1], op 265, val 0); killed
/tmp/dead_waiter lost
# -> == lost: glibc 2.35, normal mutex, steps: wA wB kA s wC s s b d
# -> init:
# ->     wseq 0/0  g1_start 0/0  g1_orig_size 0/0  wrefs 0/1
# ->     g_refs 0,0  g_size 0,0  g_signals 0,0
# -> wait A: A is state S, wchan futex_wait_queue, futex(g_signals[0], op 265, val 0)
# ->     wseq 1/0  g1_start 0/0  g1_orig_size 0/0  wrefs 1/1
# ->     g_refs 2,0  g_size 0,0  g_signals 0,0
# -> wait B: B is state S, wchan futex_wait_queue, futex(g_signals[0], op 265, val 0)
# ->     wseq 2/0  g1_start 0/0  g1_orig_size 0/0  wrefs 2/1
# ->     g_refs 4,0  g_size 0,0  g_signals 0,0
# -> kill A: before kill A is state S, wchan futex_wait_queue, futex(g_signals[0], op 265, val 0)
# ->     A died by signal 9; parent pthread_mutex_lock -> 0
# ->     wseq 2/0  g1_start 0/0  g1_orig_size 0/0  wrefs 2/1
# ->     g_refs 4,0  g_size 0,0  g_signals 0,0
# -> signal #1: returned 0
# ->     returned from wait: B(exit 0)
# ->     wseq 2/1  g1_start 0/1  g1_orig_size 2/0  wrefs 1/1
# ->     g_refs 2,0  g_size 1,0  g_signals 0,0
# -> wait C: C is state S, wchan futex_wait_queue, futex(g_signals[1], op 265, val 0)
# ->     wseq 3/1  g1_start 0/1  g1_orig_size 2/0  wrefs 2/1
# ->     g_refs 2,2  g_size 1,0  g_signals 0,0
# -> signal #2: returned 0
# ->     returned from wait: none
# ->     wseq 3/1  g1_start 0/1  g1_orig_size 2/0  wrefs 2/1
# ->     g_refs 2,2  g_size 0,0  g_signals 2,0
# -> signal #3: still blocked after 1000 ms, state S, wchan futex_wait_queue, futex(g_refs[0], op 0, val 3); killed
# ->     returned from wait: none
# ->     wseq 3/1  g1_start 0/1  g1_orig_size 2/1  wrefs 2/1
# ->     g_refs 3,2  g_size 0,0  g_signals 3,0
# -> broadcast: still blocked after 1000 ms, state S, wchan futex_wait_queue, futex(g1_orig_size, op 0, val 10); killed
# ->     returned from wait: none
# ->     wseq 3/1  g1_start 0/1  g1_orig_size 2/2  wrefs 2/1
# ->     g_refs 3,2  g_size 0,0  g_signals 3,0
# -> destroy: still blocked after 1000 ms, state S, wchan futex_wait_queue, futex(wrefs, op 0, val 21); killed
# ->     wseq 3/1  g1_start 0/1  g1_orig_size 2/2  wrefs 2/5
# ->     g_refs 3,2  g_size 0,0  g_signals 3,0
# -> end: C never returned, state S, wchan futex_wait_queue, futex(g_signals[1], op 265, val 0); killed
/tmp/dead_waiter empty
# -> == empty: glibc 2.35, normal mutex, steps: wA kA s s b d
# -> init:
# ->     wseq 0/0  g1_start 0/0  g1_orig_size 0/0  wrefs 0/1
# ->     g_refs 0,0  g_size 0,0  g_signals 0,0
# -> wait A: A is state S, wchan futex_wait_queue, futex(g_signals[0], op 265, val 0)
# ->     wseq 1/0  g1_start 0/0  g1_orig_size 0/0  wrefs 1/1
# ->     g_refs 2,0  g_size 0,0  g_signals 0,0
# -> kill A: before kill A is state S, wchan futex_wait_queue, futex(g_signals[0], op 265, val 0)
# ->     A died by signal 9; parent pthread_mutex_lock -> 0
# ->     wseq 1/0  g1_start 0/0  g1_orig_size 0/0  wrefs 1/1
# ->     g_refs 2,0  g_size 0,0  g_signals 0,0
# -> signal #1: returned 0
# ->     returned from wait: none
# ->     wseq 1/1  g1_start 0/1  g1_orig_size 1/0  wrefs 1/1
# ->     g_refs 2,0  g_size 0,0  g_signals 2,0
# -> signal #2: returned 0
# ->     returned from wait: none
# ->     wseq 1/1  g1_start 0/1  g1_orig_size 1/0  wrefs 1/1
# ->     g_refs 2,0  g_size 0,0  g_signals 2,0
# -> broadcast: returned 0
# ->     returned from wait: none
# ->     wseq 1/1  g1_start 0/1  g1_orig_size 1/0  wrefs 1/1
# ->     g_refs 2,0  g_size 0,0  g_signals 2,0
# -> destroy: still blocked after 1000 ms, state S, wchan futex_wait_queue, futex(wrefs, op 0, val 13); killed
# ->     wseq 1/1  g1_start 0/1  g1_orig_size 1/0  wrefs 1/5
# ->     g_refs 2,0  g_size 0,0  g_signals 2,0
/tmp/dead_waiter kill 10000 | grep blocked
# -> signal #2: still blocked after 10000 ms, state S, wchan futex_wait_queue, futex(g_refs[0], op 0, val 3); killed
# -> broadcast: still blocked after 10000 ms, state S, wchan futex_wait_queue, futex(g1_orig_size, op 0, val 6); killed
# -> destroy: still blocked after 10000 ms, state S, wchan futex_wait_queue, futex(wrefs, op 0, val 21); killed
bash repeat.sh 10
# -> control: 10 of 10 runs: output 2f5a69a2, helpers blocked 0, waiters never returned 0
# -> kill: 10 of 10 runs: output 719dc34a, helpers blocked 3, waiters never returned 1
# -> robust: 10 of 10 runs: output dd798e48, helpers blocked 3, waiters never returned 1
# -> early: 10 of 10 runs: output 743ebc40, helpers blocked 3, waiters never returned 1
# -> early2: 10 of 10 runs: output c04fbcde, helpers blocked 3, waiters never returned 1
# -> lost: 10 of 10 runs: output df185e49, helpers blocked 3, waiters never returned 1
# -> empty: 10 of 10 runs: output 038860a7, helpers blocked 1, waiters never returned 0
```

</details>

Kịch bản `control` không có kill, và mọi bước đều trả về. Kịch bản `kill` diễn ra như sau:

1. **kill A.** `SIGKILL` đánh thức A ngay trong kernel. Kernel gỡ A khỏi hàng chờ futex ([`waitwake.c`, dòng 671-685](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L671-L685)). Trên đường về user space, kernel thấy `SIGKILL` và kết thúc process bằng `do_group_exit` ([`signal.c`, dòng 2890-2893](https://github.com/torvalds/linux/blob/v6.8/kernel/signal.c#L2890-L2893)), nên A không bao giờ quay lại user space. Code trừ `__g_refs` và `__wrefs` của glibc không chạy. Dòng sau kill vẫn là `wrefs 1/1` và `g_refs 2,0`. Process cha lock mutex được ngay, vì A đã unlock mutex ở bước 3 của wait (mục 6.2) trước khi ngủ.
2. **signal #1** chạy giống hệt `control`, vì `wrefs` vẫn báo một waiter. Nó đổi nhóm, slot 0 thành G1 chỉ có A đã chết, và thêm một signal (`g_signals 2,0`). Futex wake không đánh thức ai. Signal này nằm đó mãi, nhưng lúc này chưa có waiter sống nào nên chưa mất gì.
3. **wait B.** B lấy vị trí trong slot 1, tức G2. `wrefs 2/1` gồm A đã chết và B.
4. **signal #2 kẹt.** G1 không còn waiter chưa được signal (`g_size` của slot 0 là 0), nên signal phải đổi nhóm. Để đóng slot 0, nó phải đợi `__g_refs[0]` về 0 (mục 6.3). Nó bật bit yêu cầu đánh thức (`g_refs 3,2`) rồi gọi `futex(g_refs[0], op 0, val 3)` ([`pthread_cond_common.c`, dòng 273-276](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_common.c#L273-L276)), trong lúc giữ lock nội bộ (`g1_orig_size 1/1`). Chỉ waiter của slot 0 mới trừ được số này, mà waiter đó đã chết.
5. **broadcast kẹt** ở lock nội bộ: `futex(g1_orig_size, op 0, val 6)`. Broadcast đổi trạng thái lock sang 2 rồi chờ ([`pthread_cond_common.c`, dòng 127-141](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_common.c#L127-L141)). Giá trị thô của `__g1_orig_size` là kích thước G1 nhân 4 cộng trạng thái lock: 1 × 4 + 2 = 6. Sau khi process signal bị kill, các bit lock vẫn giữ nguyên (`g1_orig_size 1/2`), vì không có gì trả lock của một thread đã chết.
6. **destroy kẹt.** Nó bật bit 2 (giá trị 4), nên `__wrefs` thô là 2 × 8 + 4 + 1 = 21, rồi chờ `__wrefs >> 3` về 0. A sẽ không bao giờ trừ phần của mình.
7. **B không bao giờ thức.** Slot của B chưa bao giờ trở thành G1.

Op 265 là `FUTEX_WAIT_BITSET` (9) cộng `FUTEX_CLOCK_REALTIME` (256), không có cờ private (128), đúng như waiter của condvar dùng chung. Op 0 là `FUTEX_WAIT` shared.

Các kịch bản còn lại:

- **`robust` giống hệt `kill`** ở mọi dòng trạng thái. Robust mutex chỉ xử lý mutex mà thread chết còn giữ. A đã unlock mutex trong `pthread_cond_wait` trước khi ngủ, nên process cha nhận 0, không phải `EOWNERDEAD`.
- **`early` và `early2`: A đã chết và B cùng ở slot 0.** signal #1 đánh thức B, vì kernel không còn A trong hàng chờ futex. Nhưng `g_size` vẫn tính A là waiter chưa được signal, nên signal #2 đi vào slot 0, dành cho A đã chết, và không ai lấy nó. C đến chờ ở slot 1, và signal #3 kẹt như signal #2 của `kill`. Broadcast chờ lock với `val 10`, vì G1 lúc đó có kích thước 2: 2 × 4 + 2 = 10.
- **`lost`: mất một lần đánh thức thật.** C bắt đầu chờ trước signal #2. signal #2 trả 0, nhưng signal của nó đi vào slot 0 cho A đã chết, trong khi C còn sống và vẫn ngủ ở slot 1.
- **`empty`: không có waiter sống sau kill.** Signal và broadcast trả 0 và không đổi gì, vì G2 rỗng nên không cần đổi nhóm ([`pthread_cond_common.c`, dòng 212-216](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_common.c#L212-L216)). Destroy vẫn kẹt, với `__wrefs` thô là 8 + 4 + 1 = 13.

Mỗi kịch bản chạy 11 lần: một lần trong Output, 10 lần qua script lặp. Ở cả 11 lần, output giống hệt nhau từng byte:

<div align="center">

| Kịch bản | Thứ tự bước | Process con bị kẹt mỗi lần | Waiter sống không bao giờ thức |
|:---|:---|:---|:---|
| `control` | `wA s wB s b d` | 0 | 0 |
| `kill` | `wA kA s wB s b d` | 3: signal #2, broadcast, destroy | B |
| `robust` | Như `kill`, mutex robust | 3 | B |
| `early` | `wA wB kA s s wC s b d` | 3: signal #3, broadcast, destroy | C |
| `early2` | `wA kA wB s s wC s b d` | 3: signal #3, broadcast, destroy | C |
| `lost` | `wA wB kA s wC s s b d` | 3: signal #3, broadcast, destroy | C |
| `empty` | `wA kA s s b d` | 1: destroy | Không có |

</div>

Lần chạy thêm với hạn 10 s cho cùng kết quả. Hạn 1 s và 10 s chỉ là thời gian quan sát. Kẹt mãi là suy ra từ code: `futex_wait_simple` không có timeout, và không đường code nào khác ghi rồi đánh thức các futex word đó.

### 12.2. Hệ quả

Với glibc 2.35, một waiter chết vì `SIGKILL`, segfault hay OOM killer làm hỏng condvar dùng chung. Waiter sống có thể không bao giờ thức. Signal, broadcast và destroy về sau có thể kẹt mãi. Không có mã lỗi nào báo chuyện này, và robust mutex không giúp được.

Cách xử lý thực tế: coi condvar dùng chung là hỏng ngay khi một process có thể đang chờ trên nó chết bất thường. Dừng mọi process dùng vùng nhớ đó rồi khởi tạo lại. Nếu cần chờ giữa các process mà vẫn chịu được process chết, hãy để trạng thái chờ chỉ nằm ở nơi kernel tự dọn khi process chết, như pipe, socket hay eventfd ([ipc.md](../process/ipc/ipc.md)). Một futex word trần như condvar tự dựng ở mục 5, dùng op không private, cũng không để lại bộ đếm nào của waiter trong bộ nhớ chung. Biến thể đó chưa được chạy trong lab.

## 13. Quan hệ với các primitive khác

Condvar không nhớ tín hiệu. Đó là khác biệt chính so với các primitive chờ khác:

<div align="center">

| Primitive | Báo khi chưa ai chờ thì sao | Điều kiện nằm ở đâu | Khi nào dùng |
|:---|:---|:---|:---|
| Condition variable | Mất, không để lại gì (mục 2.2) | Dữ liệu do mutex bảo vệ, waiter tự kiểm | Điều kiện bất kỳ trên dữ liệu chung |
| Semaphore (`sem_post`, `sem_wait`) | Giá trị tăng lên và được giữ ([POSIX, `sem_post`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/sem_post.html#tag_17_510_03)) | Một số đếm. `sem_wait` trừ 1 nếu số đếm lớn hơn 0, không thì chặn ([XBD 4.20](https://pubs.opengroup.org/onlinepubs/9799919799/basedefs/V1_chap04.html#tag_04_20)) | Đếm tài nguyên hay số việc đang chờ |
| `std::atomic<T>::wait`, `notify_one` | Không cần nhớ: `wait(old)` chỉ chặn khi giá trị còn bằng `old` ([[atomics.types.operations] p30](https://timsong-cpp.github.io/cppwp/n4861/atomics.types.operations#30)) | Chính giá trị atomic | Chờ một giá trị đổi, không cần mutex |
| Futex | Không cần nhớ: kernel so giá trị rồi mới cho ngủ ([`waitwake.c`, dòng 598-614](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L598-L614)) | Một word 32 bit | Xây primitive khác (mục 5) |
| Event của Windows | Manual-reset giữ trạng thái signaled tới khi reset. Auto-reset giữ tới khi thả một waiter ([Event Objects](https://learn.microsoft.com/en-us/windows/win32/sync/event-objects)) | Trạng thái của event | Báo một sự kiện, như "đã xong" |
| eventfd | `write` cộng vào bộ đếm. `read` trên fd blocking chặn khi bộ đếm bằng 0 ([eventfd(2)](https://manpages.ubuntu.com/manpages/jammy/man2/eventfd.2.html#description)) | Bộ đếm trong kernel | Đánh thức thread đang chờ I/O bằng `poll` hay `epoll` |

</div>

Hai điểm cần lưu ý:

- **`atomic::wait` có thể bỏ lỡ giá trị tạm thời.** Nếu giá trị đổi từ A sang B rồi quay về A trước khi waiter đọc, waiter vẫn chờ tiếp. Chuẩn gọi đây là vấn đề A-B-A ([[atomics.wait] p1](https://timsong-cpp.github.io/cppwp/n4861/atomics.wait#1)). Với libstdc++ 11, `atomic::wait` giữa hai process không đánh thức được waiter ở process kia (mục 4.3 của [process_shared_mutex.md](../mutex/types/process_shared_mutex/process_shared_mutex.md)). Thứ tự bộ nhớ của cặp `wait` và `notify` có ở mục 6 của [seq_cst.md](../memory-order/types/seq_cst/seq_cst.md).
- **Semaphore thay được condvar khi điều kiện là một số đếm**, như số phần tử trong hàng đợi. Khi điều kiện phức tạp hơn, như "đúng lượt của mình" hay "còn đủ chỗ cho N byte", cần condvar với mutex.

## 14. Đối chiếu trên Windows

Mục này dựa trên tài liệu của Microsoft và source của MSVC STL, không chạy lab.

Windows có `CONDITION_VARIABLE`. Nó là đối tượng user-mode, không dùng chung được giữa các process, và đi với SRW lock hay critical section ([Condition Variables](https://learn.microsoft.com/en-us/windows/win32/sync/condition-variables)). Các hàm tương ứng:

<div align="center">

| POSIX, C++ | Windows | Khác biệt |
|:---|:---|:---|
| `pthread_cond_wait`, `wait(lock)` | `SleepConditionVariableSRW(cv, srw, INFINITE, 0)` | `Flags` là `CONDITION_VARIABLE_LOCKMODE_SHARED` thì chờ với SRW lock ở chế độ shared |
| `pthread_cond_timedwait`, `wait_for` | `SleepConditionVariableSRW(cv, srw, ms, 0)` | Timeout tương đối, tính bằng ms. Hết hạn thì trả `FALSE` và `GetLastError` là `ERROR_TIMEOUT` |
| `pthread_cond_signal`, `notify_one` | `WakeConditionVariable` | Như auto-reset event, theo tài liệu |
| `pthread_cond_broadcast`, `notify_all` | `WakeAllConditionVariable` | Như pulse một manual-reset event nhưng tin cậy hơn, theo tài liệu |
| `pthread_cond_destroy` | Không có | Condvar không có waiter có thể bị bỏ đi mà không cần hủy |
| `PTHREAD_PROCESS_SHARED` | Không có | Chỉ dùng trong một process |

</div>

Nguồn của bảng: [SleepConditionVariableSRW](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-sleepconditionvariablesrw), [WakeConditionVariable](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-wakeconditionvariable), [WakeAllConditionVariable](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-wakeallconditionvariable) và [InitializeConditionVariable](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-initializeconditionvariable).

Tài liệu của Microsoft nói thẳng hai điều mà mục 7 và mục 10.2 đo trên Linux. Một là condvar có thể bị thức giả và bị lấy mất lần thức (stolen wakeup), nên phải kiểm lại vị từ trong vòng `while`. Hai là thường nên unlock trước khi đánh thức thread khác để giảm số lần đổi ngữ cảnh ([Condition Variables](https://learn.microsoft.com/en-us/windows/win32/sync/condition-variables)).

Trong MSVC STL, `std::mutex` chứa một SRW lock. `wait` gọi `SleepConditionVariableSRW` với `INFINITE` và cờ 0, tức chế độ exclusive ([`stl/src/primitives.hpp`, dòng 11-21](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/src/primitives.hpp#L11-L21)). `notify_one` và `notify_all` gọi `WakeConditionVariable` và `WakeAllConditionVariable` ([dòng 23-31](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/src/primitives.hpp#L23-L31)). Windows chỉ nhận timeout tương đối, nên `wait_until` của MSVC chạy một vòng lặp. Mỗi vòng, nó đọc clock của người gọi và chờ phần còn lại, làm tròn lên ms và tối đa 24 giờ mỗi lần ([`stl/inc/thread`, dòng 188-198](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/thread#L188-L198)). Nó chỉ trả `timeout` khi clock đó đã tới hạn chót ([`stl/inc/mutex`, dòng 558-598](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/mutex#L558-L598)). Cách này khác libstdc++ ở mục 9.1, nơi hạn chót tuyệt đối đi thẳng xuống kernel.

## 15. Ứng dụng trên Linux (MDD)

### 15.1. Worker telemetry

**Bài toán.** MDD gửi telemetry về collector của OPSWAT bằng một worker thread, để lượt quét không bao giờ phải chờ mạng ([`Telemetry.h`, dòng 3-19](code/mdd/Telemetry.h#L3-L19)). Worker này phải chờ cả việc lẫn hạn chót, vì nó có ba việc. Gửi các báo cáo đang xếp hàng, như báo cáo cuối mỗi lượt quét. Tới giờ thì đóng cửa sổ một giờ và tạo báo cáo theo giờ. Dừng ngay khi telemetry bị tắt hay máy sắp tắt. Một thread phải chờ cả ba loại sự kiện.

**Cách làm.** Một mutex, một condvar `_wake`, một hàng đợi và cờ `_stopping` ([`Telemetry.h`, dòng 75-80](code/mdd/Telemetry.h#L75-L80)). Toàn bộ vòng của worker là một vòng kiểm vị từ ([`Telemetry.cpp`, dòng 205-226](code/mdd/Telemetry.cpp#L205-L226)):

```cpp
while (!_stopping) {
    if (!_queue.empty()) {
        auto report = std::move(_queue.front());
        _queue.pop_front();
        lock.unlock();
        _deps.send(report);
        lock.lock();
        continue;
    }
    if (const auto due = _policy.NextTick()) {
        if (Clock::now() >= *due) {
            Enqueue(_policy.Tick(Clock::now()));
            continue;
        }
        _wake.wait_until(lock, *due);
    } else {
        _wake.wait(lock);
    }
}
```

- **Mỗi lần thức, kiểm lại từ đầu.** Thức vì có báo cáo mới, vì cài đặt đổi, vì tới hạn hay vì thức giả, worker đều đi lại đúng một đường: kiểm `_stopping`, rồi hàng đợi, rồi hạn kế tiếp. Không lần thức nào được coi là mang theo lý do của nó.
- **Gửi khi không giữ mutex.** Worker lấy báo cáo ra khỏi hàng khi giữ mutex, unlock trong lúc gửi qua mạng, rồi lock lại và quay về đầu vòng. Trong lúc gửi, các thread khác vẫn xếp thêm báo cáo hay bật `_stopping` được.
- **Hạn chót được hỏi lại sau mỗi lần thức.** `Reconcile()` áp cài đặt mới vào policy khi giữ mutex rồi `notify_all` ([dòng 185-203](code/mdd/Telemetry.cpp#L185-L203)). Worker thức, gọi lại `NextTick()`, và chờ tới hạn mới hoặc chờ không hạn. Không cần một tín hiệu riêng kiểu "hạn chót đã đổi".
- **Mọi thay đổi đều đi kèm notify.** `Enqueue()` được gọi khi giữ mutex và notify ngay ([dòng 148-153](code/mdd/Telemetry.cpp#L148-L153)). `Shutdown()` xóa hàng, bật `_stopping`, unlock rồi notify ([dòng 228-240](code/mdd/Telemetry.cpp#L228-L240)). Destructor làm tương tự trước khi `join()` ([dòng 128-138](code/mdd/Telemetry.cpp#L128-L138)).

Hạn chót tính bằng `system_clock` ([dòng 20](code/mdd/Telemetry.cpp#L20), [`ReportPolicy.h`, dòng 60](code/mdd/ReportPolicy.h#L60)), cùng đồng hồ với mốc đầu và cuối của cửa sổ báo cáo. Theo mục 9.1, `wait_until` khi đó đi qua `pthread_cond_timedwait` với `CLOCK_REALTIME`, nên hạn chót đi theo giờ hệ thống như thread A ở mục 9.3.

### 15.2. Cổng tải và sổ dung lượng

**Bài toán.** Một lần cập nhật engine có thể tải nhiều gói cùng lúc, chia thành nhiều đợt cài. Policy giới hạn số lượt tải chạy đồng thời, cho mọi đợt cài của cùng một lần cập nhật. Khi có giới hạn, lượt tải đang chờ của đợt cài sớm nhất phải được đi trước, để đợt sắp được cài không phải xếp sau một đợt muộn hơn ([`UpdateSources.h`, dòng 100-103](code/mdd/UpdateSources.h#L100-L103)). Các lượt tải vào cùng một thư mục còn phải chia nhau dung lượng trống. Một gói chỉ được bắt đầu tải khi dung lượng trống, trừ phần các lượt tải khác đã giữ chỗ, đủ cho cả gói ([dòng 59-63](code/mdd/UpdateSources.h#L59-L63)).

**Cách làm.** Hai lớp, mỗi lớp một mutex và một condvar.

`TransferGate::Enter()` cho mỗi lượt tải một số thứ tự, đưa cặp (ưu tiên, số thứ tự) vào `_waiting`, rồi chờ ([`UpdateSources.cpp`, dòng 189-208](code/mdd/UpdateSources.cpp#L189-L208)):

```cpp
const auto first = [&] { return *std::min_element(_waiting.begin(), _waiting.end()) == me; };
_changed.wait(lock, [&] { return _interrupted || cancellation.IsCancelled() || (_in_use < cap && first()); });
_waiting.erase(std::find(_waiting.begin(), _waiting.end(), me));
```

- **Mỗi waiter chờ một điều kiện riêng.** Chỉ cặp nhỏ nhất được vào. Đây đúng là tình huống ở mục 8, và lab ở mục 8 dựng lại chính cổng này. Vì vậy `Leave()` trả chỗ, unlock, rồi `notify_all` ([dòng 210-216](code/mdd/UpdateSources.cpp#L210-L216)). `notify_one` có thể đánh thức một waiter không đứng đầu, và waiter đứng đầu thì không ai đánh thức.
- **Ai làm đổi `first()` thì phải notify.** Lượt tải vừa vào tự xóa mình khỏi `_waiting`, nên waiter kế tiếp mới trở thành người đứng đầu. Với giới hạn lớn hơn một, waiter đó có thể vào ngay, nên `Enter()` notify thêm một lần trước khi trả về ([dòng 205-206](code/mdd/UpdateSources.cpp#L205-L206)). Lượt tải bị hủy khi đang chờ cũng xóa mình và notify ([dòng 199-201](code/mdd/UpdateSources.cpp#L199-L201)).
- **Hủy và ngắt nằm trong vị từ.** `Interrupt()` bật `_interrupted` khi giữ mutex rồi `notify_all` ([dòng 218-224](code/mdd/UpdateSources.cpp#L218-L224)), nên mọi waiter thức và trả `Cancelled`.

`DownloadSpaceLedger::Reserve()` giải bài toán dung lượng ([dòng 148-169](code/mdd/UpdateSources.cpp#L148-L169)). Mỗi vòng, nó hỏi filesystem dung lượng trống. Đủ chỗ thì giữ chỗ và trả về. Không đủ mà không còn lượt tải nào khác giữ chỗ thì từ chối ngay, vì chờ cũng không có gì thay đổi ([`UpdateSources.h`, dòng 84-86](code/mdd/UpdateSources.h#L84-L86)). Còn lại thì chờ:

```cpp
const auto claimed = _claimed;
_released.wait(lock, [&] { return _claimed != claimed || wait->IsCancelled() || _interrupted; });
```

Vị từ ở đây không phải "đã đủ chỗ", vì dung lượng trống là trạng thái của filesystem, nằm ngoài mutex. Vị từ là "sổ đã đổi so với lúc mình xem". Thức dậy thì vòng lặp hỏi lại filesystem. Mỗi lần một lượt tải kết thúc, `Claim::Release()` trừ phần đã giữ khi giữ mutex, rồi `notify_all` sau khi unlock ([dòng 137-146](code/mdd/UpdateSources.cpp#L137-L146)). Các waiter cần số byte khác nhau, nên không biết trước ai vừa đủ chỗ, và phải đánh thức tất cả.

### 15.3. Chờ kết quả của thread khác

**Bài toán.** Trang Engines của UI hỏi trạng thái engine mỗi 2 giây, và câu trả lời cần biết mỗi gói engine đã tải có đúng SHA-256 không. Lời hỏi của UI không được chờ hash. Mỗi file chỉ được hash một lần, dù nhiều lời hỏi đến cùng lúc. Comment ở đầu file ghi lý do của hai yêu cầu này ([`ArchiveVerificationCache.h`, dòng 3-20](code/mdd/ArchiveVerificationCache.h#L3-L20)). Bộ tải engine lại khác: nó phải biết gói có nguyên vẹn không trước khi bỏ gói cũ, nên phải chờ tới khi có kết quả ([dòng 74-83](code/mdd/ArchiveVerificationCache.h#L74-L83)).

**Cách làm.** Một hàng đợi, một worker tính hash, và hai cách hỏi:

- **`Lookup()` không bao giờ chờ** ([dòng 53-72](code/mdd/ArchiveVerificationCache.h#L53-L72)). Đã có kết quả thì trả về. Chưa có thì đánh dấu `Pending`, xếp file vào hàng, khởi động worker nếu chưa chạy, và trả `Pending`. Bên hỏi coi `Pending` như một file đang được ghi dở, nên trang Engines vẫn hiện được thay vì trống cả trang. Đây là ý ở mục 7.2 của [cas.md](../atomic/cas/cas.md): "chưa biết" phải là một câu trả lời riêng, khác "không".
- **`Await()` chờ trên condvar** ([dòng 84-98](code/mdd/ArchiveVerificationCache.h#L84-L98)). Nó hỏi qua `Lookup()` trước, nên file đã được xếp hàng bởi một lời hỏi của UI không bị tính hash lần hai. Sau đó nó chờ tới khi file đổi phiên bản, file không đọc được, hoặc đã có kết quả.
- **Worker tính hash ngoài mutex, rồi notify trong mutex** ([dòng 109-147](code/mdd/ArchiveVerificationCache.h#L109-L147)). Nó lấy file khỏi hàng khi giữ mutex, unlock trong lúc tính hash ([dòng 124-125](code/mdd/ArchiveVerificationCache.h#L124-L125)), lock lại, rồi `notify_all` ([dòng 130](code/mdd/ArchiveVerificationCache.h#L130)).

Lệnh `notify_all` đứng trước dòng ghi kết quả ([dòng 140](code/mdd/ArchiveVerificationCache.h#L140)), nhưng cả hai nằm trong cùng một critical section. Waiter được đánh thức phải lock lại mutex trước khi kiểm vị từ (bước 10 của wait, mục 6.2), nên nó chỉ kiểm được sau khi worker đã ghi xong và unlock. Khi notify nằm trong critical section, vị trí của nó trong critical section không quan trọng. Mỗi lượt của worker đều notify, kể cả lượt bỏ qua vì file đã đổi phiên bản hay không đọc được, vì vị từ của `Await()` cũng chờ cả hai kết cục đó. Các `Await()` cho những file khác nhau dùng chung một condvar, nên phải là `notify_all` (mục 8).

### 15.4. Tạm dừng có hạn

**Bài toán.** Khi một engine dùng hết bộ nhớ, MDD khởi động lại engine đó. Trong lúc đó, mọi file gửi sang MD Core sẽ quay về mà thiếu kết quả của engine này. Vì vậy MDD tạm dừng việc gửi file mới của lượt quét, và cho gửi tiếp khi engine sẵn sàng. File đang được quét thì chạy tiếp ([`SubmissionGate.h`, dòng 3-8](code/mdd/SubmissionGate.h#L3-L8)). Lệnh cho gửi tiếp có thể không bao giờ tới, ví dụ khi reply bị mất. Lệnh dừng lượt quét thì phải có tác dụng ngay, kể cả khi đang tạm dừng ([dòng 10-12](code/mdd/SubmissionGate.h#L10-L12)).

**Cách làm.** Tạm dừng là một hợp đồng thuê có hạn (lease), không phải một cờ:

- **Đồng hồ là `steady_clock`** ([dòng 21](code/mdd/SubmissionGate.h#L21)), nên hạn thuê không đổi khi giờ hệ thống bị chỉnh (mục 9.3).
- **`Pause()` không notify** ([dòng 25-29](code/mdd/SubmissionGate.h#L25-L29)). Nó chỉ đặt `_paused` và `_until = now + lease` khi giữ mutex. Đóng cổng không làm ai cần thức dậy.
- **`WaitOpen()` đọc lại hạn chót ở mỗi vòng** ([dòng 52-59](code/mdd/SubmissionGate.h#L52-L59)):

```cpp
while (!stop && Holding())
    _open.wait_until(lock, _until);
if (!Holding())
    _paused = false;
return !stop;
```

`Holding()` là `_paused && Clock::now() < _until` ([dòng 62](code/mdd/SubmissionGate.h#L62)). Nếu một lần `Pause()` thứ hai kéo dài hạn thuê, waiter đang ngủ thức ở hạn cũ, thấy `Holding()` vẫn đúng, và ngủ tiếp tới hạn mới. Hạn thuê hết thì waiter đầu tiên thấy điều đó bỏ trạng thái tạm dừng cho mọi người ([dòng 56-57](code/mdd/SubmissionGate.h#L56-L57)).
- **`Resume()` đổi cờ khi giữ mutex, rồi notify sau khi unlock** ([dòng 31-37](code/mdd/SubmissionGate.h#L31-L37)).
- **Lệnh dừng là một atomic nằm ngoài mutex.** `stop` là cờ `std::atomic_bool` của bộ xử lý, được bật trước khi gọi `Release()`. `Release()` lock mutex của cổng rồi `notify_all` khi còn giữ nó ([dòng 44-48](code/mdd/SubmissionGate.h#L44-L48)). Đây đúng là biến thể `empty_lock` ở mục 4.2. Một waiter kiểm `stop` trước khi `Release()` lock được mutex thì đã nằm trong hàng chờ của condvar, vì nó giữ mutex từ lúc kiểm tới lúc ngủ, và sẽ được đánh thức. Waiter kiểm sau đó thì thấy `stop` đã bật. Nếu `Release()` không lock mutex, lần notify có thể rơi vào giữa lúc waiter kiểm `stop` và lúc nó ngủ, như biến thể `outside` ở mục 4.2.

## 16. Ứng dụng trên Windows (DTK)

DTK dùng `std::condition_variable` của MSVC. Trên Windows, `wait` đi xuống `SleepConditionVariableSRW` và notify đi xuống `WakeConditionVariable` hay `WakeAllConditionVariable` (mục 14). Một condvar khác của DTK, chờ một việc trên ổ dừng hẳn, có ở mục 11.1 của [mutex.md](../mutex/mutex.md).

### 16.1. Giấc ngủ dừng được ngay

**Bài toán.** DTK gửi heartbeat tới My OPSWAT Central Management mỗi 15 giây. Khi không tới được, khoảng cách tăng gấp đôi sau mỗi lần lỗi, tối đa 300 giây ([`HeartbeatLoop.h`, dòng 23-38](code/dtk/HeartbeatLoop.h#L23-L38)). Giữa hai lần gửi, thread heartbeat ngủ có thể tới 5 phút. Lệnh dừng phải đánh thức nó ngay. Lệnh dừng tới trước khi thread kịp ngủ, kể cả trước câu lệnh đầu tiên của thread, cũng không được mất. Vì vậy chỉ chủ của vòng lặp được xóa lệnh dừng ([dòng 12-15](code/dtk/HeartbeatLoop.h#L12-L15), [dòng 18-19](code/dtk/HeartbeatLoop.h#L18-L19)).

**Cách làm.** Lớp `StopSignal` gói một cờ `_requested`, một mutex và một condvar ([dòng 40-79](code/dtk/HeartbeatLoop.h#L40-L79)):

```cpp
void Request()
{
    {
        std::lock_guard<std::mutex> lock(_m);
        _requested = true;
    }
    _cv.notify_all();
}

bool WaitFor(std::chrono::duration<Rep, Period> duration)
{
    std::unique_lock<std::mutex> lock(_m);
    return _cv.wait_for(lock, duration, [this] { return _requested; });
}
```

- **Lệnh dừng được nhớ bằng cờ, không bằng condvar.** Condvar không nhớ lần notify không có ai chờ (mục 2.2). Cờ `_requested` thì nhớ. `wait_for` có vị từ kiểm cờ khi giữ mutex trước khi ngủ, nên `Request()` tới trước `WaitFor()` làm `WaitFor()` trả `true` ngay.
- **`WaitFor()` trả `true` khi có lệnh dừng, `false` khi ngủ đủ thời gian** ([dòng 66-73](code/dtk/HeartbeatLoop.h#L66-L73)). Đó là giá trị `pred()` mà bản `wait_for` có vị từ trả về (mục 3.1). Vòng heartbeat dùng nó để quyết định gửi tiếp hay thoát.
- **Chỉ chủ của vòng lặp được xóa lệnh dừng.** `Reset()` chỉ được gọi trước khi bắt đầu một vòng mới, không bao giờ từ trong vòng lặp ([dòng 52-58](code/dtk/HeartbeatLoop.h#L52-L58)).

### 16.2. Chờ xác nhận sao lưu

**Bài toán.** Trước khi flash một ổ đã cài MDD, DTK sao lưu dữ liệu trên ổ. Khi có file không sao lưu được, ví dụ vì NTFS bẩn sau một lần rút ổ không an toàn, ổ không được flash, trừ khi người dùng biết file nào sẽ mất và chọn tiếp tục ([`DDFlash.cpp`, dòng 90-105](code/dtk/DDFlash.cpp#L90-L105)). Thread flash phải chờ câu trả lời từ UI. Không ai trả lời trong 10 phút thì coi như hủy: ổ không bị flash, dữ liệu được giữ ([dòng 313-315](code/dtk/DDFlash.cpp#L313-L315)). Ứng dụng tắt thì thread cũng phải thôi chờ.

**Cách làm.** Câu trả lời đi vào `SetBackupDecision()`: ghi lựa chọn khi giữ mutex, rồi `notify_all` sau khi unlock ([dòng 302-309](code/dtk/DDFlash.cpp#L302-L309)). Waiter ([dòng 311-328](code/dtk/DDFlash.cpp#L311-L328)):

```cpp
const auto deadline = steady_clock::now() + kDecisionTimeout;
std::unique_lock<std::mutex> lock(_backup_decision_mutex);
while (_backup_decision == BackupDecision::None) {
    if (!g_should_keep_running.load(std::memory_order_relaxed))
        return false;
    if (steady_clock::now() >= deadline) {
        logWrite(LogLevel::error, 0, "[flash] no answer to backup-incomplete confirmation, canceling", {});
        return false;
    }
    _backup_decision_cv.wait_for(lock, milliseconds(500));
}
```

- **Hạn chót tính một lần, bằng `steady_clock`**, đúng cách ở mục 9.4. Vòng lặp so với hạn cố định đó, nên thức bao nhiêu lần cũng không kéo dài tổng thời gian chờ.
- **Hai loại sự kiện, hai cách chờ.** Câu trả lời của người dùng có notify, nên thread thức ngay. Cờ `g_should_keep_running` là biến atomic toàn cục của ứng dụng ([dòng 17](code/dtk/DDFlash.cpp#L17)), không gắn với condvar này. Nơi duy nhất notify `_backup_decision_cv` là `SetBackupDecision()`. Vì vậy thread thức mỗi 500 ms để đọc cờ, và thấy ứng dụng tắt chậm nhất khoảng 500 ms sau.
- **Vòng `while` kiểm `_backup_decision`**, nên thức vì hết 500 ms, thức giả hay thức vì notify đều đi chung một đường.

## 17. Sai lầm thường gặp

- **Dùng `if` thay cho `while` quanh `wait`.** Thức dậy không có nghĩa điều kiện đang đúng. Khi có thread khác lấy việc, 99.93-100% số lần consumer thức gặp hàng rỗng (mục 7.2). Dùng bản `wait` có vị từ.
- **Đổi điều kiện ngoài mutex rồi notify.** Lần notify có thể rơi vào giữa lúc waiter kiểm điều kiện và lúc nó ngủ, và waiter ngủ mãi (mục 4.2). Biến điều kiện là atomic cũng không cứu được. Đổi khi giữ mutex. Nếu biến phải đổi ngoài mutex, lock mutex sau lệnh đổi và trước `notify`, như biến thể `empty_lock` ở mục 4.2 và `Release()` ở mục 15.4.
- **Nghĩ notify được nhớ.** Không ai chờ thì notify không để lại gì. Trạng thái phải nằm trong dữ liệu, như cờ `_requested` ở mục 16.1 (mục 2.2).
- **Dùng `notify_one` khi các waiter chờ những điều kiện khác nhau.** Waiter sai thức rồi ngủ lại, còn waiter đúng không ai đánh thức. Lab ở mục 8 kẹt 6.8-8.7% số vòng.
- **Nghĩ vòng `while` là để đề phòng signal của POSIX.** Trên glibc 2.35, signal có handler không làm `pthread_cond_wait` trả về lần nào (mục 7.1). Lý do chính là thread khác đổi dữ liệu trước khi waiter lock lại mutex (mục 7.3).
- **Dùng `system_clock` hay `pthread_cond_timedwait` mặc định cho hạn chót kiểu "chờ tối đa X giây".** Giờ chỉnh tới thì hết hạn ngay, chỉnh lùi thì chờ thêm (mục 9.3). Dùng `wait_for`, `steady_clock`, hoặc `pthread_condattr_setclock(CLOCK_MONOTONIC)`.
- **Gọi lại `wait_for(lk, limit)` trong một vòng tự viết.** Mỗi lần thức lại chờ đủ `limit`, nên tổng thời gian chờ không có trần (mục 9.4). Tính hạn chót một lần rồi dùng `wait_until`.
- **Nghĩ `wait_for(1ms)` trả về sau đúng 1 ms.** Timer slack mặc định làm nó trễ khoảng 54 µs (mục 9.2).
- **Hủy condvar khi notifier có thể còn ở trong `notify_one`.** Notify sau khi unlock, mà waiter hủy đối tượng ngay khi `wait` trả về, là dùng bộ nhớ đã giải phóng. Lab đo được 4 lần crash trên 5 triệu đối tượng, và TSan báo mọi đối tượng (mục 11). Notify trong lúc giữ mutex.
- **Dùng condvar dùng chung giữa process khi process có thể bị kill.** Waiter chết làm signal, broadcast và destroy về sau kẹt mãi, và waiter sống không bao giờ thức. Robust mutex không giúp được (mục 12).
- **Notify khi giữ mutex mà không có lý do.** Trên cùng một CPU, mỗi vòng chuyền lượt chậm hơn 843-995 ns (mục 10.2). Mặc định unlock rồi notify, trừ trường hợp ở mục 11.
- **Dùng một condvar cho mọi điều kiện rồi `notify_all` mỗi lần đổi.** Các waiter đi qua mutex lần lượt, mỗi waiter 8.5-10.0 µs (mục 10.3), và phần lớn chỉ để ngủ lại. Tách condvar theo điều kiện (mục 8).
- **Tự dựng condvar từ futex mà đọc số thứ tự sau khi unlock mutex.** Tín hiệu đến giữa lúc unlock và lúc đọc bị mất (mục 5). Đọc số thứ tự khi còn giữ mutex.

## 18. Tóm tắt nhanh (cheat sheet)

- **Khuôn chuẩn.** Notifier: lock, đổi dữ liệu, unlock, notify. Waiter: `std::unique_lock`, rồi `cv.wait(lk, pred)`.
- **Condvar là hàng chờ không có bộ nhớ.** Điều kiện nằm trong dữ liệu do mutex bảo vệ. Không ai chờ thì notify không để lại gì.
- **`wait` đăng ký vào hàng chờ và unlock trong một bước, ngủ, rồi lock lại.** Trả về không có nghĩa điều kiện đúng (ngữ nghĩa Mesa), nên luôn kiểm lại vị từ.
- **`notify_one`** khi mọi waiter chờ cùng một điều kiện và mỗi lần đổi chỉ cho một waiter đi tiếp. Còn lại thì `notify_all`, hoặc tách condvar.
- **Hạn chót**: `wait_for` hay `steady_clock`, tính một lần, dùng bản có vị từ. Thực tế trễ thêm khoảng 54 µs, phần lớn do timer slack 50 µs.
- **Chi phí**: notify khi không ai chờ khoảng 1.5 ns, không syscall. Broadcast cho N waiter tốn khoảng N lần 8.5-10.0 µs nối tiếp nhau, vì mọi waiter phải lock lại mutex.
- **glibc 2.35**: waiter chia hai nhóm G1 và G2, ngủ trên `__g_signals[0]` hay `__g_signals[1]`, và được đếm trong `__wrefs`. Broadcast không requeue: mọi waiter thức rồi tranh mutex. Lock lại mutex sau `wait` luôn ghi 2, nên lần unlock kế tiếp luôn tốn một futex wake.
- **Destroy** chỉ an toàn khi mọi lần notify đã xong. Waiter hủy condvar ngay sau `wait` thì notify trong lúc giữ mutex.
- **Giữa process**: process chết khi đang chờ làm hỏng condvar dùng chung, và không có cơ chế robust nào cho condvar.
- **Windows**: `CONDITION_VARIABLE` đi với SRW lock, chỉ dùng trong một process, timeout tương đối tính bằng ms.

## 19. Nguồn tham khảo

- The Open Group, *POSIX.1-2024 (IEEE Std 1003.1-2024)*, 2024: [`pthread_cond_wait`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_wait.html) (mô tả, lỗi, rationale), [`pthread_cond_broadcast`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_broadcast.html) (gọi khi có hay không giữ mutex, thức giả), [`pthread_cond_destroy`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_cond_destroy.html) (lúc được hủy, ví dụ broadcast rồi free), [`pthread_condattr_getpshared`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/pthread_condattr_getpshared.html), [`sem_post`](https://pubs.opengroup.org/onlinepubs/9799919799/functions/sem_post.html), [XBD 4.20 Semaphore](https://pubs.opengroup.org/onlinepubs/9799919799/basedefs/V1_chap04.html#tag_04_20).
- R. Smith (biên tập), N4861, *Working Draft, Standard for Programming Language C++*, 2020: [[thread.condition]](https://timsong-cpp.github.io/cppwp/n4861/thread.condition) (hợp đồng của `wait`, `notify`, destructor, `condition_variable_any`), [[atomics.types.operations]](https://timsong-cpp.github.io/cppwp/n4861/atomics.types.operations#30) và [[atomics.wait]](https://timsong-cpp.github.io/cppwp/n4861/atomics.wait#1) (`atomic::wait`).
- cppreference.com, *C++ reference*, truy cập 2026: [*std::condition_variable*](https://en.cppreference.com/w/cpp/thread/condition_variable.html) và [*std::condition_variable::notify_one*](https://en.cppreference.com/w/cpp/thread/condition_variable/notify_one.html#Notes), phần Notes về notify khi giữ mutex.
- B. W. Lampson, D. D. Redell, *Experience with Processes and Monitors in Mesa*, Communications of the ACM 23(2), 1980, mục 3.1 về monitor và invariant, mục 4 về condition variable và covering condition. [doi.org](https://doi.org/10.1145/358818.358824), [bản đọc tự do](https://www.bwlampson.site/23-ProcessesInMesa/Acrobat.pdf)
- C. A. R. Hoare, *Monitors: An Operating System Structuring Concept*, Communications of the ACM 17(10), 1974, trang 550-551 về signal đánh thức waiter ngay. [doi.org](https://doi.org/10.1145/355620.361161), [bản đọc tự do](https://pages.cs.wisc.edu/~remzi/Classes/736/Spring2000/Papers/hoare-monitors.pdf)
- R. H. Arpaci-Dusseau, A. C. Arpaci-Dusseau, *Operating Systems: Three Easy Pieces*, chương 30 *Condition Variables*, 2025, mục 30.2 về vòng `while` và mục 30.3 về covering condition. [pages.cs.wisc.edu](https://pages.cs.wisc.edu/~remzi/OSTEP/threads-cv.pdf)
- GNU C Library, *glibc 2.35*, 2022: [`nptl/pthread_cond_wait.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_wait.c) (thuật toán, các bước của `wait`, hủy chờ), [`pthread_cond_signal.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_signal.c), [`pthread_cond_broadcast.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_broadcast.c), [`pthread_cond_common.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_common.c) (lock nội bộ, đổi nhóm), [`pthread_cond_destroy.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_destroy.c), [`pthread_cond_init.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_cond_init.c), [`pthread_condattr_setclock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_condattr_setclock.c), [`pthread_condattr_setpshared.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_condattr_setpshared.c), [`pthread_mutex_unlock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/pthread_mutex_unlock.c), [`nptl/futex-internal.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/futex-internal.c), [`sysdeps/nptl/futex-internal.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/futex-internal.h), [`sysdeps/nptl/lowlevellock.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/lowlevellock.h), [`nptl/lowlevellock.c`](https://github.com/bminor/glibc/blob/glibc-2.35/nptl/lowlevellock.c), [`sysdeps/nptl/bits/thread-shared-types.h`](https://github.com/bminor/glibc/blob/glibc-2.35/sysdeps/nptl/bits/thread-shared-types.h) (bố cục `pthread_cond_t`).
- GNU C Library, *NEWS* của glibc 2.25 (2017), 2.30 (2019) và 2.41 (2025): [2.25](https://github.com/bminor/glibc/blob/glibc-2.25/NEWS#L192-L194) (condvar mới, BZ 13165), [2.30](https://github.com/bminor/glibc/blob/glibc-2.30/NEWS#L43-L50) (`pthread_cond_clockwait`), [2.41](https://github.com/bminor/glibc/blob/glibc-2.41/NEWS#L166-L167) (BZ 25847). Kèm [`thread-shared-types.h` của glibc 2.41](https://github.com/bminor/glibc/blob/glibc-2.41/sysdeps/nptl/bits/thread-shared-types.h#L94-L102), bố cục sau khi bỏ `__g_refs`.
- GNU C Library, *glibc 2.24*, 2016: [`nptl/pthread_cond_broadcast.c`](https://github.com/bminor/glibc/blob/glibc-2.24/nptl/pthread_cond_broadcast.c#L56-L82), broadcast dùng requeue.
- T. Riegel, *New condvar implementation that provides stronger ordering guarantees*, commit [ed19993b5b](https://github.com/bminor/glibc/commit/ed19993b5b0d05d62cc883571519a67dae481a14), 2016: condvar G1/G2 và năm lý do không dùng requeue.
- F. Barrus, *pthreads NPTL: lost wakeup fix 2*, commit [1db84775](https://github.com/bminor/glibc/commit/1db84775f831a1494993ce9c118deaf9537cc50a), 2024, và M. Skarupke, *nptl: Remove g_refs from condition variables*, commit [c36fc507](https://github.com/bminor/glibc/commit/c36fc50781995e6758cae2b6927839d0157f213c), 2024: sửa BZ 25847.
- GNU C Library, *nhánh release/2.35/master*, commit [bb59339d02](https://github.com/bminor/glibc/commit/bb59339d02faebac534a87eea50c83c948f35b77), 2026: điểm ghim để kiểm rằng nhánh không sửa `nptl/pthread_cond*` sau bản 2.35.
- Ubuntu, *glibc 2.35-0ubuntu3.19*, 2026: [changelog](https://changelogs.ubuntu.com/changelogs/pool/main/g/glibc/glibc_2.35-0ubuntu3.19/changelog) (phần của bản 2.32-0ubuntu5, LP: #1899800) và bản vá `submitted-broadcast-to-prevent-deadlock.diff` trong [gói nguồn](https://launchpad.net/ubuntu/+archive/primary/+sourcefiles/glibc/2.35-0ubuntu3.19/glibc_2.35-0ubuntu3.19.debian.tar.xz).
- Ubuntu, *Launchpad bug 1899800*, 2020: [bugs.launchpad.net](https://bugs.launchpad.net/ubuntu/+source/glibc/+bug/1899800), deadlock hiếm trong `pthread_cond_signal`.
- GCC 11.4, *libstdc++*, 2023: [`include/std/condition_variable`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/std/condition_variable) (`wait_until` theo từng clock, `condition_variable_any`), [`include/bits/std_mutex.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/std_mutex.h) (lớp `__condvar`), [`src/c++11/condition_variable.cc`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/src/c%2B%2B11/condition_variable.cc) (`notify_all_at_thread_exit`).
- GCC 13.3, *libstdc++*, 2024: [`include/std/condition_variable`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-13.3.0/libstdc++-v3/include/std/condition_variable) và [`include/bits/std_mutex.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-13.3.0/libstdc++-v3/include/bits/std_mutex.h), `wait_until` theo `steady_clock` và `system_clock` trong máy ảo của mục 9.3.
- GCC 11.4, *libsanitizer (ThreadSanitizer)*, 2023: [`tsan/tsan_platform.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/tsan/tsan_platform.h) (vùng địa chỉ TSan nhận trên x86-64), [`tsan/tsan_platform_linux.cpp`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libsanitizer/tsan/tsan_platform_linux.cpp) (tự chạy lại không có ASLR, chỉ trên aarch64).
- T. Dang, bình luận trong issue *Thread Sanitizer FATAL error on kernel version 6.6.6-x* của google/sanitizers, 2024: [github.com](https://github.com/google/sanitizers/issues/1716#issuecomment-1902785983), TSan trên x86-64 Linux chỉ hỗ trợ tới 30 bit ngẫu nhiên.
- T. Dang, *Re-exec TSan with no ASLR if memory layout is incompatible on Linux*, LLVM commit [0784b1ee](https://github.com/llvm/llvm-project/commit/0784b1eefa36d4acbb0dacd2d18796e26313b6c5), 2024.
- Linux kernel, *Linux v6.8*, 2024: [`kernel/futex/waitwake.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c) (futex wait và wake), [`kernel/futex/core.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/core.c) (khóa futex, hàng chờ, timer), [`kernel/time/hrtimer.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/time/hrtimer.c) (timer slack, chỉnh giờ), [`arch/x86/kernel/signal.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/signal.c) (chạy lại syscall sau signal), [`kernel/signal.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/signal.c) (`SIGKILL` kết thúc process), [`kernel/sched/core.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/sched/core.c) (đếm `nvcsw` và `nivcsw`), [`kernel/sched/fair.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/sched/fair.c) (wakeup preemption của EEVDF).
- AMD, *AMD64 Architecture Programmer's Manual, Volume 2: System Programming*, 24593 Rev. 3.46, 2026: [docs.amd.com](https://docs.amd.com/v/u/en-US/24593_3.46_APM_Vol2), mục 8.1.3 về fault.
- Linux man-pages project, *Linux man-pages 5.10*, 2020, bản trong Ubuntu 22.04: [prctl(2)](https://manpages.ubuntu.com/manpages/jammy/man2/prctl.2.html) (`PR_SET_TIMERSLACK`), [eventfd(2)](https://manpages.ubuntu.com/manpages/jammy/man2/eventfd.2.html).
- Microsoft, *Win32 documentation*, truy cập 2026: [*Condition Variables*](https://learn.microsoft.com/en-us/windows/win32/sync/condition-variables), [*SleepConditionVariableSRW*](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-sleepconditionvariablesrw), [*WakeConditionVariable*](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-wakeconditionvariable), [*WakeAllConditionVariable*](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-wakeallconditionvariable), [*InitializeConditionVariable*](https://learn.microsoft.com/en-us/windows/win32/api/synchapi/nf-synchapi-initializeconditionvariable), [*Event Objects*](https://learn.microsoft.com/en-us/windows/win32/sync/event-objects).
- Microsoft, *MSVC STL*, tag vs-2022-17.14, 2025: [`stl/inc/mutex`](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/mutex#L538-L598) (`condition_variable`), [`stl/inc/thread`](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/inc/thread#L188-L198) (làm tròn timeout lên ms, tối đa 24 giờ), [`stl/src/primitives.hpp`](https://github.com/microsoft/STL/blob/vs-2022-17.14/stl/src/primitives.hpp#L11-L31) (gọi API Win32).
- OPSWAT, *MetaDefender Drive*, 2026: submodule `mdd-drive-backend` commit `6009866a`: `telemetry/Telemetry.cpp`, `telemetry/Telemetry.h`, `telemetry/ReportPolicy.h`, `update/application/UpdateSources.cpp`, `update/application/UpdateSources.h`, `ArchiveVerificationCache.h`. Submodule `xplat` commit `464447f7`: `client/infection/SubmissionGate.h`. Tất cả chép ở [`code/mdd/`](code/mdd/).
- OPSWAT, *MetaDefender Drive Toolkit* (DTK), 2026: repo `mdd-drive-toolkit` commit `2c166fc6`: `NewMetaDefender-Drive-Creator/HeartbeatLoop.h`, `DDFlash.cpp`, `DDFlash.h`, chép ở [`code/dtk/`](code/dtk/).
