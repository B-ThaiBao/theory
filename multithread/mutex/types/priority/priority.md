# Mutex có giao thức ưu tiên (priority protocol)

> Note này đọc sau [mutex.md](../../mutex.md): mutex bảo đảm điều gì ở mục 2 và futex nằm bên dưới ở mục 3 của [mutex.md](../../mutex.md); ở đây là thuộc tính *protocol*, thứ quyết định thread đang giữ mutex được chạy ở độ ưu tiên nào khi có thread quan trọng hơn đang chờ nó. Điều đáng ngạc nhiên nhất: trên máy này, một thread thường (`SCHED_OTHER`) gọi `pthread_mutex_lock()` lên mutex `PTHREAD_PRIO_PROTECT` thì lần đầu nhận `EINVAL` và không khóa được gì, còn từ lần thứ hai lại nhận `0`, khóa được, mà độ ưu tiên không hề được nâng (mục 7.2). Máy đo không có root và `RLIMIT_RTPRIO` bằng 0, nên demo đảo ngược ưu tiên với `SCHED_FIFO` chưa chạy được ở đây (mục 8.1).
>
> Mọi số đo trong note là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), 22 CPU. Chương trình đo nằm trong [`code/`](code/).

## 1. Ý chính cần nắm

**Mutex có giao thức ưu tiên** là mutex POSIX được tạo với thuộc tính *protocol* khác mặc định: `PTHREAD_PRIO_INHERIT` hoặc `PTHREAD_PRIO_PROTECT`. Thuộc tính này không đổi chuyện ai được vào critical section; nó đổi chuyện **thread đang giữ mutex chạy ở độ ưu tiên nào**.

> Mutex thường chỉ trả lời câu hỏi "ai được vào". Giao thức ưu tiên trả lời thêm "người đang ở trong được chạy gấp cỡ nào, khi ngoài cửa có người quan trọng hơn đang chờ".

Ba điều quan trọng nhất:

- **Là gì**: thuộc tính protocol có ba giá trị: `PTHREAD_PRIO_NONE` (mặc định, độ ưu tiên không bị đụng tới), `PTHREAD_PRIO_INHERIT` (chủ sở hữu được nâng lên bằng thread cao nhất đang chờ nó), `PTHREAD_PRIO_PROTECT` (chủ sở hữu được nâng lên một mức trần cố định ngay khi khóa). Chuẩn C++ không có thuộc tính này: `std::mutex` luôn là `PTHREAD_PRIO_NONE` (mục 4.1).
- **Để làm gì**: chặn đảo ngược ưu tiên không giới hạn, khi thread ưu tiên cao chờ một mutex mà thread ưu tiên thấp đang giữ, còn thread ưu tiên trung bình chiếm hết CPU của thread thấp (mục 2). Đây là lỗi đã làm tàu Mars Pathfinder liên tục tự reset trên sao Hỏa năm 1997 (mục 2.1).
- **Vì sao trên Linux chỉ có nghĩa với thread thời gian thực**: kernel chỉ đổi được phần CPU của chủ sở hữu khi thread chờ là `SCHED_FIFO`/`SCHED_RR`; khi đó chủ, kể cả chủ là thread thường, được lập lịch như thread thời gian thực (mục 6.3). Giữa các thread thường, kernel có nâng `prio` nhưng CPU vẫn chia theo nice, nên đo thật thời gian chờ không ngắn đi chút nào (mục 8.2); còn `PTHREAD_PRIO_PROTECT` thì báo lỗi (mục 7.2).

## 2. Đảo ngược ưu tiên (priority inversion)

Thuật ngữ dùng trong note này:

| Tiếng Việt | Tiếng Anh | Nghĩa |
|---|---|---|
| lập lịch | **scheduling** | kernel chọn thread nào được chạy trên CPU nào, lúc nào |
| bộ lập lịch | **scheduler** | phần của kernel làm việc lập lịch |
| độ ưu tiên | **priority** | con số bộ lập lịch dùng để chọn thread chạy trước; với `SCHED_FIFO` là 1 đến 99, càng lớn càng được ưu tiên |
| chính sách lập lịch | **scheduling policy** | `SCHED_OTHER` (thread thường, chia CPU theo nice) hay `SCHED_FIFO`/`SCHED_RR` (thời gian thực) |
| thời gian thực | **real-time** | thread `SCHED_FIFO`/`SCHED_RR`: có thread ưu tiên cao hơn sẵn sàng chạy là thread thấp hơn trên cùng CPU phải nhường ngay |
| chiếm quyền chạy | **preempt** | thread ưu tiên cao hơn lấy CPU khỏi thread đang chạy |
| trọng số | **weight** | phần CPU của thread `SCHED_OTHER`, tính từ nice: nice 0 là 1024, nice 19 là 15 |
| ghim | **pin** (CPU affinity) | buộc thread chỉ chạy trên các CPU chỉ định |
| quay vòng | **spin** | chạy vòng lặp bận liên tục, không ngủ |
| hạn cứng | **hard deadline** | mốc thời gian không được trễ; trễ là hệ thống coi như hỏng |
| băng thông thời gian thực | **real-time bandwidth** | phần thời gian CPU mỗi giây mà thread thời gian thực được dùng (RT throttling) |
| đảo ngược ưu tiên | **priority inversion** | thread ưu tiên cao phải chờ một thread ưu tiên thấp hơn |
| đảo ngược ưu tiên không giới hạn | **unbounded priority inversion** | thời gian chờ đó không còn bị chặn bởi độ dài critical section mà tùy một thread thứ ba chạy bao lâu |
| kế thừa ưu tiên | **priority inheritance**, PI | chủ sở hữu mutex tạm mang độ ưu tiên của thread cao nhất đang chờ nó |
| trần ưu tiên | **priority ceiling** | mức ưu tiên gắn sẵn với mutex; thread nào khóa mutex được nâng lên mức đó |
| giao thức | **protocol** | thuộc tính của mutex, chọn giữa không làm gì, kế thừa ưu tiên và trần ưu tiên |
| khóa | **lock** | lấy mutex; mutex đã có chủ thì phải chờ |
| mở khóa | **unlock** | nhả mutex cho thread khác |
| chủ sở hữu | **owner** | thread đang giữ mutex |
| bị chặn | **blocked** | thread ngủ trong kernel chờ một điều kiện, ở đây là chờ mutex được nhả |
| thread đang chờ | **waiter** | thread bị chặn trong `pthread_mutex_lock()` vì mutex đã có chủ |
| thread chờ đứng đầu | **top waiter** | thread chờ được xếp đầu tiên: độ ưu tiên cao nhất, cùng mức thì đến trước nhất; mở khóa mutex PI là giao mutex cho nó |
| đánh thức | **wake** | kernel cho một thread đang ngủ trên futex chạy tiếp |
| nâng độ ưu tiên | **boost** | kernel hoặc thư viện tạm tăng độ ưu tiên của chủ sở hữu |
| chuỗi kế thừa | **PI chain** | chủ sở hữu được nâng lại đang chờ một mutex khác, nên chủ của mutex đó cũng phải được nâng |
| giao thẳng | **handoff** | khi mở khóa, kernel ghi luôn thread đang chờ làm chủ mới, không để các thread giành lại |
| tranh chấp | **contention** | nhiều thread cùng muốn một mutex trong cùng lúc |
| đường nhanh | **fast path** | nhánh code cho trường hợp hay gặp nhất, ở đây là khóa mutex trống bằng một lệnh CAS, không vào kernel |
| lệnh ghi thường | **plain store** | ghi vào bộ nhớ như một phép gán bình thường, không dùng lệnh atomic như CAS |
| chuyển ngữ cảnh tự nguyện | **voluntary context switch** | thread tự nhường CPU vì phải chờ, ví dụ ngủ trong `futex()`; `getrusage()` đếm ở `ru_nvcsw` |
| giới hạn tài nguyên | **resource limit** | `RLIMIT_RTPRIO`: mức `SCHED_FIFO` cao nhất mà user không có đặc quyền được tự đặt |
| đặc quyền | **privilege** | root hoặc capability `CAP_SYS_NICE`: được đặt độ ưu tiên thời gian thực tùy ý |
| mã lỗi | **error code** | số khác 0 mà hàm `pthread_*` trả về khi thất bại |
| thăm dò | **probe** | gọi thử một syscall để biết kernel có hỗ trợ một tính năng hay không |
| đồng hồ | **clock** (`clockid_t`) | nguồn thời gian dùng để đo hạn chờ: `CLOCK_REALTIME` hay `CLOCK_MONOTONIC` |
| hàng đợi thông điệp | **message queue** | cấu trúc để một thread gửi việc cho thread khác làm sau, như `pa_asyncmsgq` của PulseAudio (mục 12) |
| lùi về | **fallback** | không bật được một tính năng thì tạo lại bằng thiết lập mặc định thay vì báo lỗi |
| khóa ngủ | **sleeping lock** | khóa mà task chờ được ngủ thay vì quay vòng, nên task đang giữ khóa vẫn bị chiếm quyền chạy được |
| kiểm thử tải nặng | **stress test** | chạy lặp một kịch bản khó rất nhiều lần để lỗi hiếm lộ ra |
| độ ưu tiên nền | **background priority** | mức thấp dành cho việc không gấp; Chromium gọi là `ThreadType::kBackground` |
| thời gian khởi động | **startup time** | thời gian từ lúc mở chương trình tới lúc nó dùng được |
| khóa công bằng, khóa không công bằng | **fair lock**, **unfair lock** | công bằng: mở khóa là giao cho thread chờ đứng đầu; không công bằng: thread đang chạy được lấy khóa trước cả thread đang chờ |
| leo thang đặc quyền | **privilege escalation** | lỗi bảo mật cho code không có đặc quyền chiếm được quyền cao hơn, ví dụ root |
| bản vá | **patch** | thay đổi code gửi vào một nhánh kernel hay thư viện để sửa lỗi |
| tính lại trọng số | **reweight** | đổi trọng số của thread `SCHED_OTHER` cho khớp độ ưu tiên mới |

Mutex chỉ bảo đảm mỗi lúc một thread ở trong critical section (mục 2 của [mutex.md](../../mutex.md)); nó không quyết định thread nào được CPU trước. Bộ lập lịch quyết định chuyện đó, theo chính sách lập lịch và độ ưu tiên của từng thread. Với thread thời gian thực, quy tắc rất cứng: thread ưu tiên cao hơn sẵn sàng chạy là thread thấp hơn trên cùng CPU bị chiếm quyền chạy ngay. Hai cơ chế, mỗi cái đúng theo cách của nó, ghép lại thì sinh ra đảo ngược ưu tiên.

Kịch bản kinh điển có ba thread trên cùng một CPU, ưu tiên L < M < H, và chỉ L với H dùng chung mutex:

```mermaid
sequenceDiagram
    participant H as H, ưu tiên cao
    participant M as M, ưu tiên trung bình
    participant L as L, ưu tiên thấp
    Note over L: L khóa mutex, vào critical section
    Note over H: H thức dậy, chiếm CPU của L
    H->>L: pthread_mutex_lock() bị chặn, chờ L nhả mutex
    Note over M: M thức dậy, ưu tiên cao hơn L
    M->>L: chiếm CPU, L đứng yên giữa critical section
    Note over M: M chạy bao lâu tùy M
    Note over H: H chờ M dù không dùng chung gì với M
    Note over L: M xong, L mới chạy nốt critical section
    L->>H: nhả mutex, H chạy tiếp, có thể đã trễ hạn
```

Hai đoạn chờ của H khác hẳn nhau:

| Đoạn | H thực chất chờ ai | Dài bao lâu |
|---|---|---|
| H bị chặn, L chạy nốt critical section | L | Tối đa bằng độ dài critical section: có giới hạn, và không tránh được |
| M chiếm CPU của L | M, qua trung gian L | Bằng thời gian M chạy: không còn giới hạn nào liên quan tới mutex |

Đoạn thứ hai là đảo ngược ưu tiên không giới hạn, đúng chữ tài liệu kernel dùng ([rt-mutex-design](https://docs.kernel.org/locking/rt-mutex-design.html)).

> Mutex không làm sai gì ở đây: mỗi lúc vẫn chỉ một thread ở trong critical section. Cái sai là bộ lập lịch không biết H đang chờ L, nên vẫn coi L là thread kém quan trọng nhất.

Trên máy nhiều CPU, M chỉ chặn được L khi hai thread phải tranh nhau cùng một CPU; vì vậy demo ở mục 8 ghim cả ba thread vào một CPU.

### 2.1. Mars Pathfinder, 1997

Tàu Mars Pathfinder đáp xuống sao Hỏa ngày 4/7/1997. Vài ngày sau, khi bắt đầu thu dữ liệu khí tượng, máy tính trên tàu liên tục tự reset toàn bộ, mỗi lần bỏ dở phần việc còn lại của ngày. Ngày 7/12/1997, Mike Jones kể lại bài nói của David Wilner, CTO của Wind River (hãng làm hệ điều hành VxWorks chạy trên tàu), trong email *What really happened on Mars?*. Ngày 15/12/1997, Glenn Reeves, trưởng nhóm phần mềm bay của JPL, gửi bản kể của người trong cuộc. Hai bản giống nhau ở phần cốt lõi và khác nhau ở chi tiết:

| Chi tiết | Jones, kể lại lời Wilner | Reeves, JPL |
|---|---|---|
| Thread ưu tiên cao bị chặn | Task quản lý "information bus" | Task `bc_dist`, ưu tiên thứ ba trong hệ thống |
| Thread ưu tiên thấp đang giữ khóa | Task thu dữ liệu khí tượng | Task ASI/MET (khí tượng), ưu tiên thấp |
| Thread ưu tiên trung bình | Task liên lạc, chạy lâu | Vài task ưu tiên trung bình |
| Khóa gây chuyện | Mutex bảo vệ information bus | Semaphore loại mutex bên trong cơ chế `select()` của VxWorks, bảo vệ danh sách file descriptor; IPC giữa hai task đi qua `pipe()` nên đụng tới nó |
| Ai phát hiện | Watchdog timer thấy task bus lâu không chạy | `bc_sched`, task ưu tiên cao nhất (trừ task `tExec` của VxWorks), thấy `bc_dist` chưa xong chu kỳ 0.125 s của bus 8 Hz, một hạn cứng |
| Cách sửa | Bật cờ kế thừa ưu tiên: một chương trình C nhỏ gửi lên tàu, chạy bằng trình thông dịch C có sẵn, đổi biến global từ FALSE sang TRUE | Đổi biến global chứa option của `semMCreate()` mà `select()` dùng, để bật kế thừa ưu tiên cho mọi semaphore của `select()`; gửi lên bằng cơ chế vá phần mềm riêng của tàu, không dùng shell |

Ba điều đáng nhớ:

- Không ai chủ động tắt kế thừa ưu tiên. Reeves viết: "We just missed it". Wind River để option này tắt trong `select()` mặc định vì hiệu năng, và cái khóa nằm sâu trong thư viện hệ thống chứ không nằm trong code của nhóm.
- Lỗi chỉ hiện ra khi task khí tượng đang thu dữ liệu và các task trung bình đang bận. Theo Reeves, nhóm đã thấy nó trước khi đáp nhưng không lặp lại được; trên mặt đất, nhờ công cụ trace cài sẵn trong phần mềm, họ tái hiện được trong chưa tới 18 giờ.
- Lời giải đã có từ trước: Jones dẫn bài báo *Priority Inheritance Protocols: An Approach to Real-Time Synchronization* của Sha, Rajkumar và Lehoczky (IEEE Transactions on Computers, 1990).

> Ở Pathfinder, cái khóa trong `select()` mặc định không kế thừa ưu tiên. POSIX và `std::mutex` hôm nay cũng mặc định như vậy. Muốn có thì phải bật, và phải bật đúng ở cái khóa đang chặn, kể cả khi nó nằm trong thư viện của người khác.

## 3. Kế thừa ưu tiên và trần ưu tiên

Kế thừa ưu tiên và trần ưu tiên là hai cách chữa đảo ngược ưu tiên. POSIX định nghĩa hai giao thức (trang [`pthread_mutexattr_setprotocol()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutexattr_setprotocol.html)):

- **`PTHREAD_PRIO_INHERIT`**: khi chủ sở hữu đang chặn các thread ưu tiên cao hơn, nó chạy ở mức cao hơn trong hai mức: của chính nó, hoặc của thread cao nhất đang chờ các mutex nó giữ. Nếu chủ sở hữu được nâng đó lại bị chặn ở một mutex PI khác, việc nâng phải lan tiếp sang chủ của mutex ấy (chuỗi kế thừa).
- **`PTHREAD_PRIO_PROTECT`**: khi thread giữ một hay nhiều mutex loại này, nó chạy ở mức cao hơn trong hai mức: của chính nó, hoặc trần cao nhất của các mutex đó, **bất kể có ai đang chờ hay không**. POSIX yêu cầu đặt trần không thấp hơn độ ưu tiên cao nhất trong số các thread có thể khóa mutex.

Cùng kịch bản ở mục 2, có kế thừa ưu tiên:

```mermaid
sequenceDiagram
    participant H as H, ưu tiên cao
    participant M as M, ưu tiên trung bình
    participant L as L, ưu tiên thấp
    Note over L: L khóa mutex PTHREAD_PRIO_INHERIT
    H->>L: pthread_mutex_lock() bị chặn
    Note over L: kernel nâng L lên mức của H
    Note over M: M thức dậy nhưng lúc này thấp hơn L
    Note over L: L chạy nốt critical section, nhả mutex, về lại mức cũ
    L->>H: kernel giao mutex cho H
    Note over M: M chạy khi H xong việc
```

H vẫn phải chờ L chạy nốt critical section: đoạn chờ có giới hạn đó không giao thức nào xóa được. Giao thức chỉ xóa đoạn M chen vào.

| Tiêu chí | `PTHREAD_PRIO_INHERIT` | `PTHREAD_PRIO_PROTECT` |
|---|---|---|
| Khi nào chủ sở hữu được nâng | Chỉ khi có thread ưu tiên cao hơn đang chờ | Ngay lúc khóa, dù không ai chờ |
| Nâng lên mức nào | Mức của thread cao nhất đang chờ | Trần của mutex, đặt lúc tạo |
| Phải biết trước điều gì | Không | Thread ưu tiên cao nhất sẽ dùng mutex, để đặt trần |
| Chuỗi kế thừa | Có, POSIX bắt buộc | Không cần: chủ đã ở mức trần từ đầu |
| Ai làm trên Linux | Kernel, qua PI futex và `rt_mutex` (mục 6) | glibc ở user space, bằng `sched_setscheduler()` (mục 7) |
| Khóa và mở khóa khi không tranh chấp | Không syscall (mục 6.2) | Gọi `sched_setscheduler()` mỗi khi mức trần cao nhất đang giữ thay đổi, nếu thread thấp hơn trần (mục 7.1) |

## 4. API

### 4.1. C++ chuẩn

Chuẩn C++ không có khái niệm độ ưu tiên thread, và `std::mutex` không nhận thuộc tính nào. Trong libstdc++ 11, mutex bên trong được khởi tạo cứng bằng `PTHREAD_MUTEX_INITIALIZER`, tức `PTHREAD_PRIO_NONE`:

```bash
grep -n '_M_mutex = \|mutex() noexcept = default' /usr/include/c++/11/bits/std_mutex.h
# -> 63:    __native_type  _M_mutex = __GTHREAD_MUTEX_INIT;
# -> 91:    mutex() noexcept = default;
grep -n 'define __GTHREAD_MUTEX_INIT ' /usr/include/x86_64-linux-gnu/c++/11/bits/gthr-posix.h
# -> 59:#define __GTHREAD_MUTEX_INIT PTHREAD_MUTEX_INITIALIZER
```

`native_handle()` trả về `pthread_mutex_t*`, nhưng POSIX không có hàm nào đổi protocol của một mutex đã khởi tạo; gọi lại `pthread_mutex_init()` lên `native_handle()` là dựa vào chi tiết cài đặt của libstdc++, không phải điều chuẩn C++ hứa. Muốn mutex PI trong C++ thì tự bọc `pthread_mutex_t`. Lớp dưới đây có đủ `lock()`, `try_lock()`, `unlock()` nên dùng được với `std::lock_guard`, `std::unique_lock` và RAII nói chung (mục 4 của [mutex.md](../../mutex.md)). Lưu thành `pi_mutex.cpp`:

```cpp
#include <pthread.h>

#include <cstdio>
#include <mutex>
#include <system_error>
#include <thread>

class PiMutex {
public:
    PiMutex() {
        pthread_mutexattr_t attr;
        pthread_mutexattr_init(&attr);
        pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
        const int rc = pthread_mutex_init(&mutex_, &attr);
        pthread_mutexattr_destroy(&attr);
        if (rc != 0) {
            throw std::system_error(rc, std::generic_category(), "pthread_mutex_init");
        }
    }
    ~PiMutex() { pthread_mutex_destroy(&mutex_); }
    PiMutex(const PiMutex&) = delete;
    PiMutex& operator=(const PiMutex&) = delete;

    void lock() {
        const int rc = pthread_mutex_lock(&mutex_);
        if (rc != 0) {
            throw std::system_error(rc, std::generic_category(), "pthread_mutex_lock");
        }
    }
    bool try_lock() { return pthread_mutex_trylock(&mutex_) == 0; }
    void unlock() { pthread_mutex_unlock(&mutex_); }

private:
    pthread_mutex_t mutex_;
};

int main() {
    PiMutex mutex;
    long counter = 0;
    auto work = [&] {
        for (int i = 0; i < 100000; ++i) {
            std::lock_guard<PiMutex> lock(mutex);
            ++counter;
        }
    };
    std::thread first(work);
    std::thread second(work);
    first.join();
    second.join();
    std::printf("counter = %ld\n", counter);
}
```

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread pi_mutex.cpp -o /tmp/pi_mutex && /tmp/pi_mutex
# -> counter = 200000
strace -f -qq -e trace=futex /tmp/pi_mutex 2>&1 | grep -o 'FUTEX_[A-Z_]*PI[A-Z_]*' | sort | uniq -c
# -> 1179 FUTEX_LOCK_PI_PRIVATE
# -> 957 FUTEX_UNLOCK_PI_PRIVATE
```

Số lần gọi đổi theo từng lần chạy, tùy hai thread đụng nhau bao nhiêu lần, nhưng tên thao tác cho thấy đây đúng là PI futex (mục 6.2).

Chờ điều kiện là chỗ dễ hở. `std::condition_variable` chỉ nhận `std::unique_lock<std::mutex>`, nên với `PiMutex` phải dùng `std::condition_variable_any`. Trong libstdc++ 11, lớp này tự giữ thêm một `std::mutex` thường và một `std::condition_variable`:

```bash
grep -n -E '^\s+(condition_variable|shared_ptr<mutex>)\s+_M_(cond|mutex);' /usr/include/c++/11/condition_variable | tr -s '\t' ' '
# -> 249: condition_variable _M_cond;
# -> 250: shared_ptr<mutex> _M_mutex;
```

Tức là đường chờ của `condition_variable_any` đi qua một mutex không có PI, và bên dưới nữa là `pthread_cond_t` của glibc, vốn cũng không PI (mục 10).

### 4.2. POSIX

| Hàm | Việc |
|---|---|
| `pthread_mutexattr_setprotocol(&attr, protocol)` | Chọn `PTHREAD_PRIO_NONE` (mặc định), `PTHREAD_PRIO_INHERIT` hoặc `PTHREAD_PRIO_PROTECT`; `pthread_mutexattr_getprotocol()` đọc lại |
| `pthread_mutexattr_setprioceiling(&attr, ceiling)` | Đặt trần cho mutex `PTHREAD_PRIO_PROTECT`, trong khoảng độ ưu tiên của `SCHED_FIFO`; `pthread_mutexattr_getprioceiling()` đọc lại |
| `pthread_mutex_setprioceiling(&mutex, ceiling, &old)` | Đổi trần của mutex đã khởi tạo: khóa mutex, đổi trần, mở khóa; `pthread_mutex_getprioceiling()` đọc trần hiện tại |
| `pthread_mutex_init(&mutex, &attr)` | Nơi duy nhất protocol có hiệu lực; không có hàm nào đổi protocol của mutex đã khởi tạo |

Cả hai giao thức là phần tùy chọn của POSIX. glibc báo có hỗ trợ qua các macro của `<unistd.h>`, định nghĩa trong `bits/posix_opt.h`:

```bash
grep -n 'PRIO_INHERIT\|PRIO_PROTECT' /usr/include/x86_64-linux-gnu/bits/posix_opt.h | tr -s '\t' ' '
# -> 88:#define _POSIX_THREAD_PRIO_INHERIT 200809L
# -> 92:#define _POSIX_THREAD_PRIO_PROTECT 200809L
# -> 96:# define _POSIX_THREAD_ROBUST_PRIO_INHERIT 200809L
# -> 99:# define _POSIX_THREAD_ROBUST_PRIO_PROTECT -1
```

Giá trị `-1` ở dòng cuối nghĩa là tùy chọn đó không được hỗ trợ: glibc không làm mutex vừa robust vừa `PTHREAD_PRIO_PROTECT` (mục 7.2 đo ra `ENOTSUP`).

### 4.3. Phần riêng của glibc

| Điểm | Chi tiết | Nguồn |
|---|---|---|
| Không có static initializer | `pthread.h` chỉ có `PTHREAD_MUTEX_INITIALIZER` và ba macro `_NP` cho recursive, errorcheck, adaptive; mutex PI hay PROTECT phải tạo bằng `pthread_mutex_init()` | `/usr/include/pthread.h`, dòng 90 đến 98 |
| Protocol lạ | `pthread_mutexattr_setprotocol(&attr, 3)` trả `EINVAL` | Đo ở mục 7.2 |
| Trần hợp lệ | Từ `sched_get_priority_min(SCHED_FIFO)` đến `sched_get_priority_max(SCHED_FIFO)`, tức 1 đến 99; trần 0 trả `EINVAL` | `pthread_mutexattr_setprioceiling.c`, đo ở mục 7.2 |
| Trần mặc định | Không đặt thì trần là `sched_get_priority_min(SCHED_FIFO)`, tức 1 | `pthread_mutex_init.c`, đo ở mục 7.2 |
| Thăm dò PI futex | `pthread_mutex_init()` với `PTHREAD_PRIO_INHERIT` gọi thử `FUTEX_UNLOCK_PI` một lần; kernel trả `ENOSYS` thì init trả `ENOTSUP` | `prio_inherit_missing()` trong `pthread_mutex_init.c`, thấy ở mục 6.2 |
| Robust cộng PROTECT | `pthread_mutex_init()` trả `ENOTSUP` | `pthread_mutex_init.c`, đo ở mục 7.2 |
| Đường chậm hơn | `pthread_mutex_lock()` thấy mutex PI, PROTECT hay robust là chuyển sang `__pthread_mutex_lock_full()`, bỏ qua đường nhanh của mutex thường | `pthread_mutex_lock.c`, đo ở mục 9 |

## 5. Ngữ nghĩa chính xác

Bảng dưới gom hành vi của ba giao thức trên glibc 2.35, kernel 6.8. Mỗi ô hoặc đã đo ở mục được ghi, hoặc đọc từ source được ghi.

| Tình huống | `PTHREAD_PRIO_NONE` | `PTHREAD_PRIO_INHERIT` | `PTHREAD_PRIO_PROTECT` |
|---|---|---|---|
| Độ ưu tiên của chủ sở hữu (POSIX) | Không đổi | Mức của thread cao nhất đang chờ, nếu cao hơn mức của nó | Trần của mutex, từ lúc khóa tới lúc mở |
| Futex word khi đang bị giữ | `1`; có thread chờ thì `2` (mục 6.1) | TID của chủ; có thread chờ thì thêm bit `0x80000000` (mục 6.1) | Trần ở bit 19 trở lên, cộng `1` hoặc `2` như mutex thường (`pthreadP.h`, `pthread_mutex_lock.c`) |
| Khóa khi mutex trống | CAS ở user space, không syscall (mục 6.2) | CAS ghi TID, không syscall (mục 6.2) | Có thể gọi `sched_setscheduler()` trước, rồi CAS (mục 7.1) |
| Khóa khi mutex đã có chủ | `FUTEX_WAIT` (mục 6.2) | `FUTEX_LOCK_PI`, kernel nâng chủ sở hữu (mục 6.2, mục 6.3) | `FUTEX_WAIT` thường (`pthread_mutex_lock.c`) |
| Mở khóa khi có thread chờ | `FUTEX_WAKE` một thread, thread đó phải giành lại khóa | `FUTEX_UNLOCK_PI`: kernel ghi luôn thread chờ cao nhất làm chủ mới (mục 6.3) | `FUTEX_WAKE`, rồi hạ độ ưu tiên (mục 7.1) |
| Thread chờ nào được đánh thức trước | Thread thời gian thực theo độ ưu tiên, thread thường theo thứ tự đến (kernel `__futex_queue()`) | Như cột trái; mọi thread thường xếp ngang nhau, nice không tính (kernel `__waiter_prio()`) | Như `PTHREAD_PRIO_NONE` |
| Thread không phải chủ gọi unlock, type NORMAL | Trả `0` và mở khóa thật; POSIX coi là undefined behavior (mục 6.4) | `EPERM`, mutex vẫn bị giữ (mục 6.4) | Không đo ở đây |
| Chủ khóa lại lần nữa, type NORMAL | Treo ở `FUTEX_WAIT` (mục 6.4) | Kernel trả `EDEADLK`, glibc vẫn cố ý treo thread (mục 6.4) | Không đo ở đây |
| Kết hợp với robust | Được | Được (`_POSIX_THREAD_ROBUST_PRIO_INHERIT`) | `ENOTSUP` (mục 7.2) |
| Static initializer | `PTHREAD_MUTEX_INITIALIZER` | Không có | Không có |
| Thread `SCHED_OTHER` | Không liên quan | Thread chờ cũng là `SCHED_OTHER`: kernel nâng `prio` nhưng phần CPU không đổi (mục 8.2). Thread chờ là thread thời gian thực: chủ được lập lịch như thread thời gian thực (mục 6.3) | Lần khóa đầu `EINVAL` và không khóa; các lần sau `0` mà không nâng gì (mục 7.2) |
| Thread `SCHED_FIFO`/`SCHED_RR` | Không liên quan | Kernel nâng thật (`rt_mutex_setprio()`); chưa đo được ở đây (mục 8.1) | glibc gọi `sched_setscheduler()` với policy hiện tại và độ ưu tiên bằng trần; trần vượt `RLIMIT_RTPRIO` và mức hiện tại thì cần `CAP_SYS_NICE` (`tpp.c`, kernel `user_check_sched_setscheduler()`); chưa đo |

## 6. PTHREAD_PRIO_INHERIT trên Linux

Trên Linux, `PTHREAD_PRIO_INHERIT` được cài bằng PI futex và `rt_mutex` trong kernel. Mutex thường của glibc là một futex word mang giá trị 0, 1 hoặc 2 (mục 3 của [mutex.md](../../mutex.md)). Con số đó cho biết mutex có bị giữ không, nhưng không cho biết **ai** giữ. Muốn nâng độ ưu tiên của chủ sở hữu thì kernel phải biết chủ là ai, nên Linux có một loại futex riêng, PI futex, với quy ước giá trị do kernel đặt ra ([`futex(2)`](https://man7.org/linux/man-pages/man2/futex.2.html), [pi-futex](https://docs.kernel.org/locking/pi-futex.html)):

| Futex word | Nghĩa |
|---|---|
| `0` | Mutex trống |
| TID của chủ sở hữu | Đang bị giữ, không ai chờ |
| `FUTEX_WAITERS` (`0x80000000`) cộng TID | Đang bị giữ, có thread chờ trong kernel |
| Thêm `FUTEX_OWNER_DIED` (`0x40000000`) | Chủ cũ chết khi đang giữ; dùng cho mutex robust |

### 6.1. Futex word của mutex PI

Futex word của mutex PI chứa TID của chủ sở hữu. [`code/protocol_futex.cpp`](code/protocol_futex.cpp) khóa mutex trong main thread, in futex word (trường `__data.__lock` của `pthread_mutex_t` trong glibc), rồi tạo một thread khác chờ mutex và in lại:

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread code/protocol_futex.cpp -o /tmp/protocol_futex
/tmp/protocol_futex none
# -> protocol none, main tid = 1124608 (0x112900)
# -> unlocked        : lock word = 0x00000000
# -> held, no waiter : lock word = 0x00000001
# -> held, 1 waiter  : lock word = 0x00000002
# -> after join      : lock word = 0x00000000
/tmp/protocol_futex inherit
# -> protocol inherit, main tid = 1124612 (0x112904)
# -> unlocked        : lock word = 0x00000000
# -> held, no waiter : lock word = 0x00112904
# -> held, 1 waiter  : lock word = 0x80112904
# -> after join      : lock word = 0x00000000
```

Mutex PI đang bị giữ thì futex word chính là TID của main thread (`0x112904` = 1124612); khi có thread chờ thì thêm bit `FUTEX_WAITERS`. Kernel đọc thẳng TID này để biết phải nâng ai.

### 6.2. Syscall futex qua strace

Khóa mutex PI đang có chủ thì glibc gọi `FUTEX_LOCK_PI` thay cho `FUTEX_WAIT`. Chạy cùng chương trình dưới `strace`, chỉ giữ syscall `futex`:

```bash
strace -f -qq -e trace=futex /tmp/protocol_futex none > /dev/null
# -> [pid 1124625] futex(0x639b251d8040, FUTEX_WAIT_PRIVATE, 2, NULL <unfinished ...>
# -> [pid 1124624] futex(0x639b251d8040, FUTEX_WAKE_PRIVATE, 1) = 1
# -> [pid 1124624] futex(0x7cc364400910, FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME, 1124625, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> [pid 1124625] <... futex resumed>)      = 0
# -> [pid 1124625] futex(0x639b251d8040, FUTEX_WAKE_PRIVATE, 1) = 0
# -> [pid 1124624] <... futex resumed>)      = 0
strace -f -qq -e trace=futex /tmp/protocol_futex inherit > /dev/null
# -> futex(0x7ffc93763ff4, FUTEX_UNLOCK_PI_PRIVATE) = -1 EPERM (Operation not permitted)
# -> [pid 1124630] futex(0x58331d48c040, FUTEX_LOCK_PI_PRIVATE, NULL <unfinished ...>
# -> [pid 1124629] futex(0x58331d48c040, FUTEX_UNLOCK_PI_PRIVATE) = 0
# -> [pid 1124630] <... futex resumed>)      = 0
# -> [pid 1124629] futex(0x76ff9b000910, FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME, 1124630, NULL, FUTEX_BITSET_MATCH_ANY <unfinished ...>
# -> [pid 1124630] futex(0x58331d48c040, FUTEX_UNLOCK_PI_PRIVATE) = 0
# -> [pid 1124629] <... futex resumed>)      = 0
```

Dòng `FUTEX_WAIT_BITSET|FUTEX_CLOCK_REALTIME` trên địa chỉ đuôi `...910` là `pthread_join()` chờ thread kia thoát, không liên quan tới mutex. Các dòng còn lại, đặt cạnh nhau:

| Bước | `PTHREAD_PRIO_NONE` | `PTHREAD_PRIO_INHERIT` |
|---|---|---|
| `pthread_mutex_init()` | Không syscall | `FUTEX_UNLOCK_PI` lên một biến tạm trên stack, nhận `EPERM`: glibc thăm dò xem kernel có PI futex không |
| main khóa khi mutex trống | Không syscall | Không syscall |
| Thread kia khóa khi main đang giữ | `FUTEX_WAIT_PRIVATE` | `FUTEX_LOCK_PI_PRIVATE` |
| main mở khóa | `FUTEX_WAKE_PRIVATE`, đánh thức `1` thread | `FUTEX_UNLOCK_PI_PRIVATE`, kernel trao mutex cho thread đang chờ |
| Thread kia mở khóa, không còn ai chờ | `FUTEX_WAKE_PRIVATE`, đánh thức `0` thread | `FUTEX_UNLOCK_PI_PRIVATE` |

Lần thăm dò nhận `EPERM` vì kernel chỉ cho chủ sở hữu mở khóa, mà biến tạm bằng 0, không chứa TID của thread gọi (`futex_unlock_pi()` trong `kernel/futex/pi.c`); nhận được `EPERM` thay vì `ENOSYS` nghĩa là kernel có PI futex.

Dòng cuối cho thấy cả hai loại đều vào kernel dù không còn ai chờ, vì hai lý do khác nhau:

- `PTHREAD_PRIO_NONE`: thread vừa thức dậy từ `FUTEX_WAIT` không biết còn ai chờ nữa không, nên `__lll_lock_wait()` lấy khóa với giá trị `2`; lúc mở khóa thấy `2` thì `__lll_unlock()` phải gọi `FUTEX_WAKE` (glibc `nptl/lowlevellock.c`, `sysdeps/nptl/lowlevellock.h`).
- `PTHREAD_PRIO_INHERIT`: khi giao mutex, kernel ghi `FUTEX_WAITERS` cộng TID của chủ mới, và bit `FUTEX_WAITERS` được giữ chừng nào futex còn trạng thái PI trong kernel (`wake_futex_pi()`). `pthread_mutex_unlock()` thấy bit này thì không thử CAS từ TID về 0 ở user space nữa mà gọi thẳng `FUTEX_UNLOCK_PI` (`pthread_mutex_unlock.c`).

### 6.3. FUTEX_LOCK_PI và FUTEX_UNLOCK_PI trong kernel

| Bước | Kernel 6.8 làm gì | Ở đâu |
|---:|---|---|
| 1 | Đọc futex word; TID trong đó trùng thread gọi thì trả `EDEADLK` | `futex_lock_pi_atomic()`, `kernel/futex/pi.c` |
| 2 | Tìm task có TID trong futex word, gắn cho futex một `pi_state` chứa một `rt_mutex` có chủ là task đó, bật `FUTEX_WAITERS` | `kernel/futex/pi.c`, tài liệu pi-futex |
| 3 | Xếp thread gọi vào cây waiter của `rt_mutex` theo độ ưu tiên, cùng độ ưu tiên thì theo thứ tự đến | `kernel/locking/rtmutex.c`, tài liệu rt-mutex |
| 4 | Thread chờ đứng đầu thay đổi thì tính lại `prio` của chủ: lấy số nhỏ hơn giữa `normal_prio` của chủ và `prio` của thread chờ đứng đầu | `rt_mutex_adjust_prio()`, `rt_mutex_setprio()` |
| 5 | Chủ đang bị chặn ở một `rt_mutex` khác thì nâng tiếp chủ của mutex đó, dọc theo chuỗi kế thừa | `rt_mutex_adjust_prio_chain()` |
| 6 | `FUTEX_UNLOCK_PI`: thread gọi không phải chủ thì trả `EPERM`; ngược lại ghi `FUTEX_WAITERS` cộng TID của thread chờ đứng đầu vào futex word, tức giao thẳng mutex cho nó, rồi trả chủ cũ về mức cũ | `futex_unlock_pi()`, `wake_futex_pi()`, tài liệu rt-mutex |

`prio` trong kernel là thang ngược: số nhỏ hơn được ưu tiên hơn. Công thức nằm ở `__normal_prio()` (`kernel/sched/core.c`):

| Thread | `prio` trong kernel | Nguồn |
|---|---:|---|
| `SCHED_FIFO`, độ ưu tiên 30 | 69 | `99 - 30`, theo `__normal_prio()` |
| `SCHED_FIFO`, độ ưu tiên 10 | 89 | `99 - 10`, theo `__normal_prio()` |
| `SCHED_OTHER`, nice 0 | 120 | `120 + nice`; đọc thấy trong `/proc` ở mục 7.2 và mục 8.2 |
| `SCHED_OTHER`, nice 19 | 139 | Đọc thấy trong `/proc` ở mục 8.2 |

Bước 3 và bước 4 có hai chi tiết quyết định chuyện PI làm được gì cho thread thường. Một: `__waiter_prio()` trong `rtmutex.c` trả cùng một giá trị `DEFAULT_PRIO` (120) cho mọi task không phải thời gian thực, nên giữa các thread thường, thứ tự chờ chỉ là thứ tự đến. Hai: `rt_mutex_setprio()` có đổi `prio` của chủ, nhưng phần CPU của thread `SCHED_OTHER` lại tính bằng trọng số lấy từ `static_prio` (`set_load_weight()`), thứ PI không đụng tới. Mục 8.2 đo đúng chỗ này. Khi thread chờ là thread thời gian thực thì khác: `prio` mới nằm trong dải thời gian thực, và `__setscheduler_prio()` (gọi từ `rt_mutex_setprio()`) chuyển chủ sang `rt_sched_class`, kể cả khi chủ là `SCHED_OTHER`, nên chủ được lập lịch như thread thời gian thực.

### 6.4. Hệ quả của TID trong futex word

Vì futex word ghi TID của chủ, mutex PI biết ai là chủ ngay cả khi type là `PTHREAD_MUTEX_NORMAL`. [`code/pi_semantics.cpp`](code/pi_semantics.cpp) thử hai chuyện: một thread không phải chủ gọi unlock, và chủ tự khóa lại lần nữa (chế độ này treo vĩnh viễn, nên chạy dưới `timeout 1`):

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread code/pi_semantics.cpp -o /tmp/pi_semantics
/tmp/pi_semantics unlock
# -> none   : unlock by non-owner = 0 (Success), then owner trylock = 0 (Success)
# -> inherit: unlock by non-owner = 1 (Operation not permitted), then owner trylock = 16 (Device or resource busy)
timeout 1 strace -f -qq -e trace=futex /tmp/pi_semantics relock none
# -> locked once, locking again
# -> futex(0x614ba7ef6060, FUTEX_WAIT_PRIVATE, 2, NULL <detached ...>
timeout 1 strace -f -qq -e trace=futex /tmp/pi_semantics relock inherit
# -> futex(0x7ffe69eca9d4, FUTEX_UNLOCK_PI_PRIVATE) = -1 EPERM (Operation not permitted)
# -> locked once, locking again
# -> futex(0x60e5020d3060, FUTEX_LOCK_PI_PRIVATE, NULL) = -1 EDEADLK (Resource deadlock avoided)
# -> futex(0x7ffe69eca9f4, FUTEX_WAIT_BITSET_PRIVATE|FUTEX_CLOCK_REALTIME, 0, NULL, FUTEX_BITSET_MATCH_ANY <detached ...>
```

| Thử | `PTHREAD_PRIO_NONE` | `PTHREAD_PRIO_INHERIT` |
|---|---|---|
| Thread không phải chủ gọi unlock | Trả `0` và mở khóa thật: chủ `trylock` lại được ngay. POSIX coi đây là undefined behavior | `EPERM`, mutex vẫn thuộc chủ cũ nên `trylock` của chủ nhận `EBUSY` |
| Chủ khóa lại lần nữa | Ngủ ở `FUTEX_WAIT_PRIVATE` mãi mãi | Kernel phát hiện và trả `EDEADLK`, nhưng glibc không trả lỗi đó cho người gọi mà cho thread ngủ mãi trên một futex tạm trên stack |

Việc treo ở cột phải là cố ý: `pthread_mutex_lock.c` ghi chú "Delay the thread indefinitely" để giữ đúng ngữ nghĩa của `PTHREAD_MUTEX_NORMAL`, vốn phải deadlock khi tự khóa lại (mục 5 của [mutex.md](../../mutex.md)). Muốn nhận lỗi thì dùng type `PTHREAD_MUTEX_ERRORCHECK`: với mutex PI loại này, glibc so TID trong futex word và trả `EDEADLK` ngay ở user space, trước khi gọi syscall nào.

## 7. PTHREAD_PRIO_PROTECT trên Linux

Trên Linux, glibc tự cài `PTHREAD_PRIO_PROTECT` bằng cách gọi `sched_setscheduler()`.

### 7.1. Cài đặt trong glibc 2.35

Kernel không biết gì về trần ưu tiên: không có thao tác futex nào cho nó. Toàn bộ `PTHREAD_PRIO_PROTECT` nằm trong glibc (`nptl/tpp.c`, `nptl/pthread_mutex_lock.c`). Mỗi thread có một bảng đếm `tpp->priomap` (đang giữ bao nhiêu mutex ở mỗi mức trần) và `tpp->priomax` (mức trần cao nhất đang giữ). `pthread_mutex_lock()` trên mutex loại này đi qua các bước:

| Bước | Việc | Code glibc 2.35 |
|---:|---|---|
| 1 | Đọc trần từ futex word | `(oldval & PTHREAD_MUTEX_PRIO_CEILING_MASK) >> PTHREAD_MUTEX_PRIO_CEILING_SHIFT` |
| 2 | Độ ưu tiên hiện tại của thread cao hơn trần thì trả `EINVAL`, đúng lỗi POSIX quy định | `__pthread_current_priority () > ceiling` |
| 3 | Tăng bộ đếm của mức trần; nếu `priomax` đổi và độ ưu tiên của thread thấp hơn mức mới thì gọi `sched_setscheduler()` với policy hiện tại và mức mới | `__pthread_tpp_change_priority (oldprio, ceiling)` |
| 4 | CAS lấy khóa; đã có chủ thì ngủ bằng `futex_wait` thường | cuối nhánh `PTHREAD_MUTEX_PP_*` |

`pthread_mutex_unlock()` làm ngược lại: mở khóa, đánh thức một thread chờ nếu có, giảm bộ đếm, và nếu `priomax` giảm thì gọi `sched_setscheduler()` để hạ.

Hai hệ quả đọc được ngay từ code:

- Bước 3 giữ nguyên **policy hiện tại** của thread và chỉ đổi `sched_priority`. Thread `SCHED_FIFO` thì đúng ý. Thread `SCHED_OTHER` thì kernel từ chối, vì `SCHED_OTHER` chỉ nhận `sched_priority` bằng 0 (mục 7.2).
- Bước 3 chạy **trước** CAS, kể cả khi mutex đang có chủ: thread đang chờ cũng đã được nâng lên mức trần.

### 7.2. PTHREAD_PRIO_PROTECT với thread thường

Thread thường khóa mutex PROTECT thì lần đầu nhận `EINVAL`, từ lần thứ hai nhận `0`. [`code/protect_lock.cpp`](code/protect_lock.cpp) thử các hàm thuộc tính, rồi khóa cùng một mutex PROTECT có trần 10 ba lần. Mỗi lần nó in mã lỗi cùng `policy` và `prio` mà kernel báo cho thread, đọc từ `/proc/thread-self/sched` để chương trình không tự gọi thêm syscall `sched_*` nào. Chạy dưới `strace` để thấy glibc gọi gì:

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread code/protect_lock.cpp -o /tmp/protect_lock
strace -qq -e trace=sched_getparam,sched_getscheduler,sched_setscheduler /tmp/protect_lock
# -> setprotocol(3)             = 22 (Invalid argument)
# -> setprotocol(PROTECT)       = 0 (Success)
# -> ceiling when not set       = 1
# -> setprioceiling(0)          = 22 (Invalid argument)
# -> setprioceiling(10)         = 0 (Success)
# -> init(robust + PROTECT)     = 95 (Operation not supported)
# -> init(PROTECT)              = 0 (Success)
# -> before: policy 0, prio 120
# -> sched_getparam(1149286, [0])            = 0
# -> sched_getscheduler(1149286)             = 0 (SCHED_OTHER)
# -> sched_setscheduler(1149286, SCHED_OTHER, [10]) = -1 EINVAL (Invalid argument)
# -> lock #1 = 22 (Invalid argument), policy 0, prio 120
# -> lock #2 = 0 (Success), policy 0, prio 120
# -> lock #3 = 0 (Success), policy 0, prio 120
```

| Output | Giải thích |
|---|---|
| `setprotocol(3) = 22` | Chỉ nhận ba giá trị của enum, khác thì `EINVAL` |
| `ceiling when not set = 1` | Không đặt trần thì trần là `sched_get_priority_min(SCHED_FIFO)` |
| `setprioceiling(0) = 22` | Trần phải nằm trong 1 đến 99 |
| `init(robust + PROTECT) = 95` | `ENOTSUP`: glibc không làm tổ hợp này |
| `sched_getparam`, `sched_getscheduler` | Lần khóa đầu, glibc hỏi kernel policy và độ ưu tiên hiện tại: `SCHED_OTHER`, 0 |
| `sched_setscheduler(..., SCHED_OTHER, [10]) = -1 EINVAL` | glibc giữ policy `SCHED_OTHER` và xin `sched_priority` bằng 10; kernel từ chối |
| `lock #1 = 22` | `pthread_mutex_lock()` trả nguyên lỗi đó; mutex **không** bị khóa |
| `lock #2 = 0`, `lock #3 = 0` | Không còn syscall `sched_*` nào; khóa thành công, `prio` vẫn 120 |

Vì sao lần thứ hai lại thành công: trong `__pthread_tpp_change_priority()` (`tpp.c`), glibc tăng `priomap` và đặt `priomax` bằng 10 **trước khi** gọi `sched_setscheduler()`, và khi syscall thất bại thì không hoàn tác. Lần khóa sau, `priomax` đã là 10 nên glibc kết luận "không cần đổi gì", trả 0 ngay, rồi CAS lấy khóa. Từ đó glibc tin thread đang ở mức 10, còn kernel vẫn thấy một thread `SCHED_OTHER` với `prio` 120.

Kernel kiểm tra "`SCHED_OTHER` chỉ nhận độ ưu tiên 0" trước khi kiểm tra quyền (`__sched_setscheduler()` trong `kernel/sched/core.c` trả `-EINVAL` trước khi gọi `user_check_sched_setscheduler()`). Đọc theo source thì root chạy cùng chương trình với thread `SCHED_OTHER` cũng nhận `EINVAL`; máy này không có root nên điều đó chưa được đo.

> Với thread thường, `PTHREAD_PRIO_PROTECT` vừa không làm được việc của nó, vừa làm lần khóa đầu thất bại. Code không kiểm tra giá trị trả về sẽ chạy critical section đầu tiên mà không có khóa. Code có kiểm tra thì nhận `EINVAL`, mã lỗi mà POSIX dành cho một chuyện khác hẳn: độ ưu tiên của thread cao hơn trần.

## 8. Tái hiện đảo ngược ưu tiên

[`code/inversion.cpp`](code/inversion.cpp) dựng đúng kịch bản ở mục 2. Cả ba thread bị ghim vào CPU 1 để M thật sự tranh CPU với L; main chạy ở CPU 0. Chương trình có hai chế độ:

| Thread | Chế độ `fifo` | Chế độ `nice` | Việc |
|---|---|---|---|
| L | `SCHED_FIFO` 10 | `SCHED_OTHER`, nice 19 | Khóa mutex, đốt 10 ms thời gian CPU trong critical section, rồi mở khóa |
| H | `SCHED_FIFO` 30 | `SCHED_OTHER`, nice 0 | Được tạo sau khi L đã giữ mutex; khóa mutex và tự đo thời gian chờ |
| M | `SCHED_FIFO` 20 | `SCHED_OTHER`, nice 0 | Được tạo sau khi H đã bị chặn; quay vòng không đụng mutex, dừng khi H xong hoặc sau 3000 ms |

Mỗi lần chạy gồm ba kịch bản: `PTHREAD_PRIO_NONE` không có M (mốc so sánh), `PTHREAD_PRIO_NONE` có M, và `PTHREAD_PRIO_INHERIT` có M. Lúc H đang bị chặn, main đọc `prio` và `se.load.weight` của L từ `/proc/self/task/<TID>/sched`.

### 8.1. Thread thời gian thực với SCHED_FIFO

Chế độ `fifo` cần root và chưa chạy được ở đây.

```bash
ulimit -r
# -> 0
chrt -f 10 true
# -> chrt: failed to set pid 0's policy: Operation not permitted
g++ -std=c++17 -O2 -Wall -Wextra -pthread code/inversion.cpp -o /tmp/inversion
/tmp/inversion fifo
# -> fifo: L, M, H = SCHED_FIFO 10, 20, 30 on CPU 1
# -> L burns 10 ms CPU inside the lock, M spins until H is done (max 3000 ms)
# -> pthread_create for L failed: Operation not permitted
strace -f -qq -e trace=sched_setscheduler /tmp/inversion fifo > /dev/null
# -> [pid 1129233] sched_setscheduler(1129234, SCHED_FIFO, [10]) = -1 EPERM (Operation not permitted)
```

`ulimit -r` là giới hạn tài nguyên `RLIMIT_RTPRIO`. Theo [`sched(7)`](https://man7.org/linux/man-pages/man7/sched.7.html), khi giới hạn này bằng 0, thread không có đặc quyền chỉ được hạ độ ưu tiên hoặc chuyển sang chính sách không phải thời gian thực. Trong kernel, `user_check_sched_setscheduler()` thấy đổi sang chính sách thời gian thực mà `RLIMIT_RTPRIO` bằng 0 thì đòi `CAP_SYS_NICE`, không có thì trả `EPERM`. Với `PTHREAD_EXPLICIT_SCHED`, glibc tạo thread ở trạng thái dừng rồi gọi `sched_setscheduler()` cho nó; lỗi thì báo thread đó tự thoát ngay, chờ nó thoát, và `pthread_create()` trả về đúng lỗi ấy (`create_thread()` và `__pthread_create_2_1()` trong `nptl/pthread_create.c`). TID trong dòng `strace` là của thread chưa kịp chạy đó.

> **Demo `fifo` cần root, hoặc `CAP_SYS_NICE`, hoặc `RLIMIT_RTPRIO` từ 30 trở lên, và chưa được chạy trên máy này.** Note không có số đo nào cho đảo ngược ưu tiên giữa các thread thời gian thực.

Điều source dự đoán, chưa kiểm chứng bằng đo: không có PI thì L (10) bị M (20) chiếm quyền chạy suốt lúc M quay, nên H chỉ lấy được mutex sau khi M tự dừng ở mốc 3000 ms; có PI thì khi H bị chặn, kernel nâng L lên 30, M không chiếm được CPU của L, và H chỉ chờ phần critical section còn lại. Mốc 3000 ms có lý do: thread `SCHED_FIFO` quay vòng không bao giờ tự nhường CPU. Máy này để mặc định giới hạn băng thông thời gian thực:

```bash
cat /proc/sys/kernel/sched_rt_runtime_us /proc/sys/kernel/sched_rt_period_us
# -> 950000
# -> 1000000
```

Theo [tài liệu kernel](https://docs.kernel.org/scheduler/sched-rt-group.html), mỗi giây kernel chừa 0.05 s cho thread không phải thời gian thực, để một thread thời gian thực chạy mất kiểm soát không treo cứng cả máy. Phần đó dành cho thread thường, nên nó không giúp L, vốn cũng là thread thời gian thực.

### 8.2. Thread thường với nice

Giữa các thread thường, PI không rút ngắn thời gian chờ của H. Chế độ `nice` chạy được với user thường: nâng nice của chính thread mình (hạ độ ưu tiên) không cần quyền gì, và trên Linux nice là thuộc tính riêng của từng thread ([`setpriority(2)`](https://man7.org/linux/man-pages/man2/setpriority.2.html), mục BUGS).

```bash
/tmp/inversion nice
# -> nice: L, M, H = SCHED_OTHER nice 19, 0, 0 on CPU 1
# -> L burns 10 ms CPU inside the lock, M spins until H is done (max 3000 ms)
# -> none   , no M  : L prio 139, weight  15360 while H waits; H waited     9.8 ms
# -> none   , with M: L prio 139, weight  15360 while H waits; H waited   601.0 ms
# -> inherit, with M: L prio 120, weight  15360 while H waits; H waited   610.7 ms
for run in 1 2 3 4 5 6 7 8; do /tmp/inversion nice | awk -F'waited +' 'NR > 2 {printf "%-11s", $2} END {print ""}'; done
# -> 9.8 ms     629.0 ms   613.7 ms
# -> 9.6 ms     606.2 ms   614.7 ms
# -> 7.9 ms     413.9 ms   617.7 ms
# -> 9.9 ms     601.3 ms   521.7 ms
# -> 9.8 ms     604.0 ms   615.7 ms
# -> 9.8 ms     590.4 ms   610.7 ms
# -> 9.8 ms     604.0 ms   614.7 ms
# -> 9.8 ms     603.0 ms   612.7 ms
```

Thời gian H chờ qua 8 lần chạy:

| Kịch bản | Thấp nhất (ms) | Trung vị (ms) | Cao nhất (ms) |
|---|---:|---:|---:|
| `PTHREAD_PRIO_NONE`, không có M | 7.9 | 9.8 | 9.9 |
| `PTHREAD_PRIO_NONE`, có M | 413.9 | 603.5 | 629.0 |
| `PTHREAD_PRIO_INHERIT`, có M | 521.7 | 614.2 | 617.7 |

Đọc kết quả:

- **Đảo ngược ưu tiên có thật, ngay cả với thread thường.** Không có M, H chờ khoảng 10 ms, đúng bằng critical section của L. Có M, H chờ khoảng 600 ms: L với nice 19 chỉ còn được một phần CPU rất nhỏ bên cạnh M.
- **PI có chạy.** Ở dòng `inherit`, `prio` của L là 120 thay vì 139: kernel đã nâng L lên mức của H, đúng bước 4 ở mục 6.3.
- **Nhưng PI không giúp gì.** Trọng số của L vẫn là 15360, tức 15 nhân 1024 (bảng `sched_prio_to_weight` cho nice 19 là 15, kernel 64-bit nhân thêm 1024). Bộ lập lịch cho thread thường chia CPU theo trọng số này, tính từ `static_prio`, nên thời gian chờ của H với PI (trung vị 614.2 ms) không ngắn hơn không có PI (603.5 ms).
- Thỉnh thoảng một lần đo ngắn hơn hẳn: 413.9 ms ở cột không có PI, 521.7 ms ở cột có PI. Chúng xuất hiện ở cả hai cột có M, nên đó là chuyện thời điểm lập lịch, không phải tác dụng của PI.

> Trên Linux, `PTHREAD_PRIO_INHERIT` chỉ đổi được phần CPU khi thread chờ là thread thời gian thực. Giữa các thread thường, nó không làm thread quan trọng chờ ngắn đi, chỉ làm mutex chậm hơn (mục 9).

## 9. Chi phí lock và unlock

[`code/pi_cost.cpp`](code/pi_cost.cpp) so hai giao thức ở hai tình huống: một thread khóa rồi mở 20 triệu lần, không ai tranh chấp; và 4 thread, mỗi thread 250 000 lần khóa, tăng biến đếm, mở khóa. Nó in thời gian và số lần chuyển ngữ cảnh tự nguyện, tức số lần một thread phải ngủ. Số đo dao động mạnh giữa các lần chạy, nên chạy 20 lần và lưu output vào file; hai dòng đầu là lần chạy thứ nhất:

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread code/pi_cost.cpp -o /tmp/pi_cost
for run in $(seq 20); do /tmp/pi_cost; done > /tmp/pi_cost.txt
head -n 2 /tmp/pi_cost.txt
# -> none   : uncontended   3.5 ns/pair | 4 threads:    80.5 ms,   25280 voluntary switches, counter 1000000
# -> inherit: uncontended  15.5 ns/pair | 4 threads:  3636.2 ms,  999583 voluntary switches, counter 1000000
```

| Đo, 20 lần chạy | `PTHREAD_PRIO_NONE` | `PTHREAD_PRIO_INHERIT` |
|---|---:|---:|
| Không tranh chấp, ns cho một cặp lock và unlock | 2.7 đến 10.1 | 15.5 đến 20.4 |
| 4 thread, mỗi thread 250 000 lần, ms | 68.7 đến 292.9 | 1019.8 đến 3875.9 |
| Số lần chuyển ngữ cảnh tự nguyện | 13371 đến 35552 | 333952 đến 999767 |

Cột `PTHREAD_PRIO_INHERIT` có tranh chấp chia làm hai nhóm. 17 trong 20 lần có 995510 đến 999767 lần ngủ cho 1 000 000 lần lấy khóa, tức gần như lần lấy khóa nào cũng phải ngủ, và mất 3345.3 đến 3875.9 ms. 3 lần còn lại ngủ ít hơn: 333952 lần (1019.8 ms), 776375 lần (2912.5 ms), 866943 lần (3420.8 ms). Tính theo trung vị, mutex PI chậm hơn mutex thường khoảng 45 lần (khoảng 3540 ms so với 79.4 ms).

Không phải loạt nào cũng vậy. Trong một loạt 5 lần khác của cùng buổi đo, không lần nào mutex PI ngủ nhiều như thế:

```bash
for run in 1 2 3 4 5; do /tmp/pi_cost; done
# -> none   : uncontended   5.1 ns/pair | 4 threads:    81.3 ms,    9563 voluntary switches, counter 1000000
# -> inherit: uncontended  23.2 ns/pair | 4 threads:   220.7 ms,   17600 voluntary switches, counter 1000000
# -> none   : uncontended   6.0 ns/pair | 4 threads:    88.0 ms,   15481 voluntary switches, counter 1000000
# -> inherit: uncontended  23.9 ns/pair | 4 threads:   243.4 ms,   33357 voluntary switches, counter 1000000
# -> none   : uncontended   6.0 ns/pair | 4 threads:    88.5 ms,   15341 voluntary switches, counter 1000000
# -> inherit: uncontended  24.3 ns/pair | 4 threads:   205.2 ms,   10976 voluntary switches, counter 1000000
# -> none   : uncontended   6.1 ns/pair | 4 threads:    79.0 ms,   11888 voluntary switches, counter 1000000
# -> inherit: uncontended  24.9 ns/pair | 4 threads:    86.5 ms,   14152 voluntary switches, counter 1000000
# -> none   : uncontended   5.4 ns/pair | 4 threads:    33.1 ms,     246 voluntary switches, counter 1000000
# -> inherit: uncontended  22.4 ns/pair | 4 threads:   118.4 ms,    7401 voluntary switches, counter 1000000
```

Ở loạt này, có tranh chấp thì mutex PI chỉ chậm hơn mutex thường 1.1 đến 3.6 lần trong cùng một lần chạy.

Dòng không tranh chấp của `PTHREAD_PRIO_NONE` (trung vị 3.1 ns ở loạt 20 lần) thấp hơn hẳn con số 11-15 ns ở mục 3 của [mutex.md](../../mutex.md), vì `Run()` đo nó khi main chưa tạo thread nào. Chừng nào process chưa tạo thread nào, glibc 2.35 khóa và mở mutex mặc định bằng lệnh ghi thường, không có lệnh atomic (`lll_mutex_lock_optimized()` trong `pthread_mutex_lock.c`, `lll_mutex_unlock_optimized()` trong `pthread_mutex_unlock.c`, điều kiện `SINGLE_THREAD_P`); mutex PI không có nhánh này. Tham số `threaded` cho main tạo rồi join một thread trước khi đo, đúng hoàn cảnh của mọi chương trình thật sự dùng chung mutex; `sed` chỉ giữ phần không tranh chấp:

```bash
for run in 1 2 3 4 5; do /tmp/pi_cost threaded | sed 's/ |.*//'; done
# -> none   : uncontended  12.2 ns/pair
# -> inherit: uncontended  16.2 ns/pair
# -> none   : uncontended  12.6 ns/pair
# -> inherit: uncontended  15.2 ns/pair
# -> none   : uncontended  12.5 ns/pair
# -> inherit: uncontended  15.4 ns/pair
# -> none   : uncontended  12.1 ns/pair
# -> inherit: uncontended  15.4 ns/pair
# -> none   : uncontended  12.8 ns/pair
# -> inherit: uncontended  16.2 ns/pair
```

So trong cùng điều kiện, mutex PI không tranh chấp chỉ chậm hơn mutex thường 1.2 đến 1.3 lần trong cùng một lần chạy, tức thêm 2.6 đến 4.0 ns; một loạt 5 lần khác cho 1.3 đến 1.5 lần.

Đọc kết quả:

- **Không tranh chấp**: cả hai đều không vào kernel (mục 6.2). Mutex PI chậm hơn vì `pthread_mutex_lock()` và `pthread_mutex_unlock()` gửi nó sang `__pthread_mutex_lock_full()` và `__pthread_mutex_unlock_full()`, bỏ qua đường nhanh của mutex thường. Khi process đã có thread thứ hai, phần chênh chỉ 1.2 đến 1.5 lần, vài ns; cặp trung vị 16.8 ns so với 3.1 ns ở loạt 20 lần phóng đại nó, vì lúc đo cột `PTHREAD_PRIO_NONE`, mutex thường chưa dùng lệnh atomic nào.
- **Tranh chấp, mutex thường**: mở khóa chỉ đặt futex word về 0 rồi đánh thức một thread. Thread nào đang chạy cũng CAS lấy được ngay, kể cả thread vừa mở khóa, nên phần lớn lần lấy khóa không phải ngủ (mục 3 của [mutex.md](../../mutex.md)).
- **Tranh chấp, mutex PI**: mở khóa là giao thẳng (mục 6.3), và kernel 6.8 xử lý các thread chờ theo các bước dưới đây.

| Bước | Kernel làm gì | Ở đâu |
|---:|---|---|
| 1 | Chủ A mở khóa: ghi TID của thread chờ đứng đầu B vào futex word, và chỉ đánh thức B | `wake_futex_pi()` trong `kernel/futex/pi.c`, `mark_wakeup_next_waiter()` trong `kernel/locking/rtmutex.c` |
| 2 | A khóa lại ngay: futex word đã thuộc về B, nên A vào `FUTEX_LOCK_PI` và thành thread chờ; thread thường cùng một mức nên A đứng sau mọi thread chờ có sẵn | `futex_lock_pi()`, `__waiter_prio()` (mục 6.3) |
| 3 | Chỉ thread chờ đứng đầu được quay vòng chờ, và chỉ khi chủ đang chạy trên một CPU; các thread chờ khác ngủ | `rt_mutex_slowlock_block()`, `rtmutex_spin_on_owner()` |
| 4 | B lấy khóa mà không đánh thức ai: thread chờ kế tiếp C thành thread chờ đứng đầu trong khi vẫn đang ngủ | `try_to_take_rt_mutex()` |
| 5 | B mở khóa: mutex được giao cho C lúc C còn ngủ; chừng nào C chưa chạy, thread nào muốn khóa cũng thành thread chờ và ngủ | Quay lại bước 1 |

Khi có từ hai thread chờ trở lên, vòng này tự duy trì: các thread nối đuôi nhau, lần lấy khóa nào cũng là một lần ngủ rồi được đánh thức. Hiện tượng này gọi là *lock convoy*. Nếu chỉ có một thread chờ, nó luôn đứng đầu, nên được quay vòng chờ trong lúc chủ còn chạy thay vì ngủ. Lúc nào đủ thread chờ để convoy bắt đầu, và lúc nào nó tan, tùy thời điểm lập lịch; còn vì sao loạt 5 lần ở trên không lần nào rơi vào convoy thì phép đo này không trả lời được.

> Kế thừa ưu tiên đổi throughput lấy thời gian chờ có giới hạn cho thread ưu tiên cao. Với hệ thời gian thực đó là đổi đúng; với ứng dụng thường, chỉ thấy phần mất.

## 10. Phạm vi áp dụng

| Tình huống | Nên làm |
|---|---|
| Ứng dụng thường, mọi thread là `SCHED_OTHER` | Dùng `std::mutex`. PI không rút ngắn thời gian chờ (mục 8.2) mà làm mutex chậm hơn (mục 9); PROTECT thì báo lỗi (mục 7.2) |
| Thread `SCHED_FIFO`/`SCHED_RR` dùng chung mutex với thread ưu tiên thấp hơn | `PTHREAD_PRIO_INHERIT`, kể cả khi critical section rất ngắn: ở Pathfinder, kế thừa ưu tiên bị tắt mặc định vì hiệu năng (mục 2.1) |
| Hệ thời gian thực tĩnh, biết trước thread nào dùng mutex nào, mọi thread đều là thời gian thực | Có thể dùng `PTHREAD_PRIO_PROTECT`, trần bằng độ ưu tiên cao nhất trong số các thread dùng mutex; nhớ mỗi lần khóa đầu tiên là một syscall (mục 7.1) |
| Thread thời gian thực chờ điều kiện | Biết rằng condition variable của glibc không PI (đoạn dưới); cân nhắc librtpi |
| Mutex PI dùng chung giữa nhiều process | Được: đặt thêm `PTHREAD_PROCESS_SHARED` (mục 11) |

Về condition variable: glibc 2.35 không dùng `FUTEX_WAIT_REQUEUE_PI` hay `FUTEX_CMP_REQUEUE_PI` trong `pthread_cond_wait.c`, `pthread_cond_signal.c`, `pthread_cond_broadcast.c`, `pthread_cond_common.c`; hai macro này có trong `lowlevellock-futex.h` nhưng condvar không gọi. Bug [11588](https://sourceware.org/bugzilla/show_bug.cgi?id=11588) "pthread condvars are not priority inheritance aware" vẫn ở trạng thái NEW. Dự án [librtpi](https://github.com/linux-rt/librtpi) ra đời để lấp đúng chỗ này: README của nó viết rằng PI đúng nghĩa cần đánh thức theo độ ưu tiên, trái với cách condvar của glibc đánh thức theo nhóm thời gian.

Bảng chọn loại mutex nói chung nằm ở mục 8 của [mutex.md](../../mutex.md).

## 11. Quan hệ với các loại mutex khác

Protocol độc lập với type: glibc ghép cờ PI (giá trị 32) với type NORMAL, RECURSIVE, ERRORCHECK, ADAPTIVE và với cờ robust, còn cờ PROTECT (64) chỉ với bốn type đó, thành các loại nội bộ như `PTHREAD_MUTEX_PI_NORMAL_NP`, `PTHREAD_MUTEX_PP_RECURSIVE_NP` (`sysdeps/nptl/pthreadP.h`). Bảng tổng của mọi loại mutex ở mục 7 của [mutex.md](../../mutex.md).

| Loại | Quan hệ với protocol |
|---|---|
| [normal](../../mutex.md) | `std::mutex` là NORMAL cộng `PTHREAD_PRIO_NONE`. Mutex PI type NORMAL vẫn deadlock khi tự khóa lại (mục 6.4) |
| [errorcheck_mutex](../errorcheck_mutex/errorcheck_mutex.md) | Mutex PI type NORMAL đã tự có một phần kiểm tra: unlock của thread không phải chủ trả `EPERM`. Muốn tự khóa lại nhận `EDEADLK` thay vì treo thì vẫn cần ERRORCHECK (mục 6.4) |
| [recursive_mutex](../recursive_mutex/recursive_mutex.md) | PI cộng RECURSIVE được: bộ đếm nằm ở user space, kernel chỉ thấy lần khóa đầu (`pthread_mutex_lock.c`) |
| [timed_mutex](../timed_mutex/timed_mutex.md) | `pthread_mutex_timedlock()` trên mutex PI dùng `FUTEX_LOCK_PI` với `CLOCK_REALTIME`; `pthread_mutex_clocklock()` với `CLOCK_MONOTONIC` phải dùng `FUTEX_LOCK_PI2` (Linux 5.14 trở lên) vì `FUTEX_LOCK_PI` không chọn được đồng hồ (`nptl/futex-internal.c`) |
| [shared_mutex](../shared_mutex/shared_mutex.md) | Không có protocol: PI futex chỉ có một chủ, kernel không có bản PI cho rwlock (tài liệu pi-futex) |
| [robust](../robust/robust.md) | Robust cộng PI được: kernel nhận cả bốn tổ hợp futex, robust futex, PI futex, robust cộng PI. Robust cộng PROTECT thì glibc trả `ENOTSUP` (mục 7.2) |
| [process_shared_mutex](../process_shared_mutex/process_shared_mutex.md) | PI dùng được giữa các process; thao tác futex khi đó không có hậu tố `_PRIVATE` (`pthread_mutex_init.c` đặt bit pshared) |
| [adaptive](../adaptive/adaptive.md) | `PTHREAD_MUTEX_ADAPTIVE_NP` cộng PI rơi vào cùng nhánh code với PI NORMAL, không có vòng quay chờ ở user space (`pthread_mutex_lock.c`) |
| [spinlock](../spinlock/spinlock.md) | Không có protocol: kernel không biết ai giữ một spinlock ở user space nên không nâng được ai. Tài liệu pi-futex ghi rõ spinlock ở user space cũng dính đảo ngược ưu tiên như mọi khóa khác |

## 12. Ca thực tế

Bảng dưới gom các chỗ code thật bật kế thừa ưu tiên, cố ý tránh nó, hoặc lo chuyện độ ưu tiên theo cách khác; mỗi chỗ đã được mở lại ở đúng tag trong link.

| Dự án | Chỗ dùng | Giải quyết việc gì |
|---|---|---|
| PulseAudio 16.1 | [`src/pulsecore/mutex-posix.c` dòng 42-80](https://gitlab.freedesktop.org/pulseaudio/pulseaudio/-/blob/v16.1/src/pulsecore/mutex-posix.c#L42-80) | `pa_mutex_new(recursive, inherit_priority)` bật `PTHREAD_PRIO_INHERIT` cho các mutex mà thread I/O thời gian thực và thread thường cùng khóa: phía ghi của hàng đợi thông điệp (message queue) `pa_asyncmsgq`, memblock pool, khóa của threaded mainloop. `pthread_mutex_init()` trả `ENOTSUP` thì lùi về (fallback) `PTHREAD_PRIO_NONE` (mục 12.3) |
| JUCE 9.0.3 | [`modules/juce_core/native/juce_SharedCode_posix.h` dòng 38-48](https://github.com/juce-framework/JUCE/blob/9.0.3/modules/juce_core/native/juce_SharedCode_posix.h#L38-L48) | `CriticalSection` là khóa mặc định của ứng dụng và plugin âm thanh, nơi audio callback chạy trên thread thời gian thực còn GUI chạy ở mức thường. Trên POSIX nó là RECURSIVE cộng `PTHREAD_PRIO_INHERIT`, trừ Android. Giá trị trả về của `pthread_mutexattr_setprotocol()` bị bỏ qua, nên thư viện C nào không nhận PI thì khóa lặng lẽ thành recursive mutex thường |
| ros2_control, realtime_tools 5.4.0 | [`realtime_tools/include/realtime_tools/mutex.hpp` dòng 113-117](https://github.com/ros-controls/realtime_tools/blob/5.4.0/realtime_tools/include/realtime_tools/mutex.hpp#L113-L117) | `prio_inherit_mutex` (PI cộng ERRORCHECK cộng robust) là khóa mặc định của `RealtimeThreadSafeBox`, chỗ controller chạy trên thread thời gian thực trao dữ liệu với callback ROS ưu tiên thấp hơn; phía thời gian thực còn có `try_set()`, `try_get()` chỉ trylock. Ghi chú của lớp (dòng 32-38) hứa "a priority ceiling of 99", nhưng code không gọi `pthread_mutexattr_setprioceiling()` ở đâu cả, và trần chỉ có nghĩa với `PTHREAD_PRIO_PROTECT` (mục 3) |
| Linux v6.8, `PREEMPT_RT` | [`include/linux/spinlock_types.h` dòng 45-55](https://github.com/torvalds/linux/blob/v6.8/include/linux/spinlock_types.h#L45-L55) | Bật `CONFIG_PREEMPT_RT` thì `spinlock_t` thành một `rt_mutex_base`, tức khóa ngủ (sleeping lock): task đang giữ nó bị chiếm quyền chạy được, nên task chờ đi qua `task_blocks_on_rt_mutex()` và nâng chủ sở hữu bằng đúng bộ máy `rt_mutex` ở mục 6.3. Khác spinlock ở user space (mục 11), ở đây kernel biết ai giữ khóa. `raw_spinlock_t` vẫn quay vòng thật |
| rt-tests v2.6, `pi_stress` | [`src/pi_tests/pi_stress.c` dòng 7-27](https://git.kernel.org/pub/scm/utils/rt-tests/rt-tests.git/tree/src/pi_tests/pi_stress.c?h=v2.6#n7) | Kiểm thử tải nặng (stress test) cho mutex PI: mỗi "inversion group" gồm ba thread `SCHED_FIFO` thấp, trung bình, cao quanh một mutex `PTHREAD_PRIO_INHERIT` (dòng 1085-1093), dựng đi dựng lại kịch bản ở mục 2; nhóm nào ngừng tiến triển thì watchdog báo "group %d is deadlocked!". Ghi chú đầu file gọi kết cục không có PI là deadlock; đúng tên là đảo ngược ưu tiên không giới hạn, vì H chờ chừng nào M còn chạy |
| Chromium 155, `base::Lock` | [`base/synchronization/lock_impl_posix.cc` dòng 179-202](https://github.com/chromium/chromium/blob/155.0.8059.39/base/synchronization/lock_impl_posix.cc#L179-L202) | Bật `PTHREAD_PRIO_INHERIT` (dòng 111-118) luôn luôn trên Apple, trên Android chỉ khi đủ điều kiện (mục 12.2), còn trên Linux desktop thì không bao giờ, vì ba CVE trong code futex của kernel và một bug glibc (mục 12.1) |
| Chromium 155, thread pool | [`base/task/thread_pool/environment_config.cc` dòng 25-31](https://github.com/chromium/chromium/blob/155.0.8059.39/base/task/thread_pool/environment_config.cc#L25-L31) | `Lock::HandlesMultipleThreadPriorities()` trả false, như trên Linux desktop, thì không worker nào chạy ở độ ưu tiên nền (background priority), để thread mức thường không phải chờ khóa mà thread mức nền đang giữ. Trên Windows hàm này trả true, dựa vào AutoBoost có từ Windows 11 (mục 12.1) |
| Chromium 155, network service trên Android | [`content/browser/network_service_instance_impl.cc` dòng 325-337](https://github.com/chromium/chromium/blob/155.0.8059.39/content/browser/network_service_instance_impl.cc#L325-L337) | Bật khóa PI làm thread network service hay phải xếp hàng sau worker của thread pool, thời gian khởi động (startup time) tăng; Chromium nâng thread đó lên `kPresentation` để bù (mục 12.2) |
| Chromium 155, Blink WebAudio | [`third_party/blink/renderer/modules/webaudio/audio_context.cc` dòng 1556-1560](https://github.com/chromium/chromium/blob/155.0.8059.39/third_party/blink/renderer/modules/webaudio/audio_context.cc#L1556-L1560) | Tránh hẳn việc chờ thay vì dùng PI: thread render âm thanh thời gian thực chỉ trylock khóa của audio graph, ở đầu và ở cuối mỗi render quantum (thêm dòng 1624-1629); không lấy được thì để quantum sau, nên ở hai chỗ đó nó không bao giờ phải chờ main thread nhả khóa |
| Abseil 20260817.0 | [`absl/synchronization/mutex.cc` dòng 952-1005](https://github.com/abseil/abseil-cpp/blob/20260817.0/absl/synchronization/mutex.cc#L952-L1005) | `absl::Mutex` không kế thừa ưu tiên, chỉ xếp thread chờ theo `sched_priority`: thread sắp ngủ chen lên trước các thread chờ có `sched_priority` thấp hơn, với giá trị đọc bằng `pthread_getschedparam()` nhiều nhất khoảng mỗi giây một lần (theo ghi chú, lời gọi này chiếm 5% thời gian chặn và đánh thức). Chủ sở hữu không được nâng nên M vẫn chặn được H như ở mục 2; với thread `SCHED_OTHER`, `sched_priority` bằng 0 nên thứ tự chỉ là FIFO |

Không ca nào đến từ MDD hay Toolkit: hai repo không đặt protocol cho mutex nào và không chạy thread nào ở `SCHED_FIFO`/`SCHED_RR`; chỗ duy nhất đụng tới độ ưu tiên là `setpriority(PRIO_PROCESS, 0, mdd_target_nice)` với `mdd_target_nice` bằng -4, ở `mdd-drive-backend/MddCoreApi/mdd.cpp` dòng 3960-3969 (commit `49101f02`), tức chỉnh nice của thread thường, loại độ ưu tiên mà PI trên kernel mainline không đổi được thành phần CPU (mục 8.2).

Loại này hiếm trong code thật. Không ca nào dùng `PTHREAD_PRIO_PROTECT`, và trong Chromium nó không xuất hiện ở đâu cả. Trong các ca trên, ngoài Chromium, kế thừa ưu tiên chỉ có ở nơi thật sự có thread thời gian thực chờ thread ưu tiên thấp hơn: âm thanh (PulseAudio, JUCE), điều khiển robot (realtime_tools), kernel `PREEMPT_RT` và rt-tests. Lý do đã đo ở các mục trước: trên kernel mainline, PI chỉ đổi được phần CPU khi thread chờ là thread thời gian thực (mục 8.2), mutex PI chậm hơn khi tranh chấp (mục 9), còn PROTECT báo lỗi với thread thường (mục 7.2).

### 12.1. Chromium trên Linux desktop

Trên Linux desktop, Chromium không bật PI cho `base::Lock`. `base::Lock` là khóa dùng khắp Chromium. Trên POSIX, constructor của `LockImpl` bên dưới nó chỉ gọi `pthread_mutexattr_setprotocol(&mta, PTHREAD_PRIO_INHERIT)` (dòng 111-118) khi hàm dưới đây trả true; Linux desktop rơi vào nhánh `#else`:

```cpp
bool LockImpl::PriorityInheritanceAvailable() {
#if BUILDFLAG(ENABLE_MUTEX_PRIORITY_INHERITANCE) && BUILDFLAG(IS_ANDROID)
  return IsMutexPriorityInheritanceEnabled();
#elif PRIORITY_INHERITANCE_LOCKS_POSSIBLE() && BUILDFLAG(IS_APPLE)
  return true;
#else
  // Security concerns prevent the use of priority inheritance mutexes on Linux.
  //   * CVE-2010-0622 - Linux < 2.6.33-rc7, wake_futex_pi possible DoS.
  //     https://cve.mitre.org/cgi-bin/cvename.cgi?name=CVE-2010-0622
  //   * CVE-2012-6647 - Linux < 3.5.1, futex_wait_requeue_pi possible DoS.
  //     https://cve.mitre.org/cgi-bin/cvename.cgi?name=CVE-2012-6647
  //   * CVE-2014-3153 - Linux <= 3.14.5, futex_requeue, privilege escalation.
  //     https://cve.mitre.org/cgi-bin/cvename.cgi?name=CVE-2014-3153
  //
  // If the above were all addressed, we still need a runtime check to deal with
  // the bug below.
  //   * glibc Bug 14652: https://sourceware.org/bugzilla/show_bug.cgi?id=14652
  //     Fixed in glibc 2.17.
  //     Priority inheritance mutexes may deadlock with condition variables
  //     during reacquisition of the mutex after the condition variable is
  //     signalled.
  return false;
#endif
}
```

Ba CVE đều nằm trong code futex của kernel: `wake_futex_pi` là bước giao mutex PI khi mở khóa (bước 6 ở mục 6.3), `futex_wait_requeue_pi` là phía chờ của `FUTEX_WAIT_REQUEUE_PI`, thao tác mà [`futex(2)`](https://man7.org/linux/man-pages/man2/futex.2.html) nói được thêm vào để làm condition variable có PI (mục 10), còn lỗi trong `futex_requeue` cho phép leo thang đặc quyền (privilege escalation). Bug glibc 14652 rơi vào đúng chỗ mục 10 cảnh báo: mutex PI có thể deadlock với condition variable lúc lấy lại mutex sau khi condvar được signal. Sandbox seccomp của Chromium cũng chặn PI futex: helper `RestrictFutex()` (`sandbox/linux/seccomp-bpf-helpers/syscall_parameters_restrictions.cc` dòng 361-377) chỉ cho một danh sách thao tác futex không PI, gặp `FUTEX_LOCK_PI` hay thao tác PI khác thì mặc định crash process (`CrashSIGSYSFutex()`), trừ trên Android.

Hệ quả lan lên thiết kế: không chống được đảo ngược ưu tiên thì bỏ luôn chênh lệch ưu tiên. Trên Linux desktop, `Lock::HandlesMultipleThreadPriorities()` trả false nên thread pool không chạy worker nào ở độ ưu tiên nền (`environment_config.cc` dòng 25-31). Trên Windows hàm này trả true: ghi chú ở `base/synchronization/lock.h` dòng 89-107 nói từ Windows 11 có AutoBoost, cơ chế giữ độ ưu tiên của thread đang giữ khóa không thấp hơn mức cao nhất của các thread chờ, tương tự PI trên POSIX.

### 12.2. Chromium trên Android

Khóa PI công bằng làm Chromium trên Android khởi động chậm hơn. Trên Android, Chromium chỉ bật PI khi đủ bốn điều kiện: build 64-bit (`base/BUILD.gn` dòng 72-80, kèm `assert` ở dòng 96-98 với lời nhắc "Do not enable PI mutexes without consulting the security team"), thư viện C bionic của Android có `pthread_mutexattr_setprotocol()`, tức từ API level 28 (`lock_impl_posix.cc` dòng 27-35 và 47-58), một *field trial*, và phiên bản kernel lọt vào các mốc của `KernelSupportsPriorityInheritanceFutex()` (`lock_impl_posix.cc` dòng 206-224). Các mốc này ứng với change 3481472 mà ghi chú của hàm dẫn, tức bản vá (patch) [*ANDROID: sched/pi: Reweight fair_policy() tasks when inheriting prio*](https://android.googlesource.com/kernel/common/+/b02669867bbeeb3c8cdb1021468bb58dccd0ed88); theo ghi chú đó, bản vá có trong kernel Android 6.12.13, được backport về 6.1.75 và 6.6.29, và chưa vào mainline. Commit message của nó nói đúng điều mục 8.2 đo được: với thread thường, kế thừa nice mà không tính lại trọng số (reweight) là "a NOP as the task's share won't change". Thí nghiệm trong commit message cũng giống mục 8.2: main thread quay vòng, thread nice +10 giữ mutex PI rồi cũng quay vòng, thread nice 0 chờ mutex, tất cả ghim vào CPU0; không có bản vá, thread nice +10 chỉ chạy khoảng 10% thời gian, có bản vá thì khoảng 50%. Bản vá tính lại trọng số trong `rt_mutex_setprio()` và cho `__waiter_prio()` trả `task->prio` thay vì gom mọi thread thường về `DEFAULT_PRIO` (mục 6.3), nên thread thường được xếp trong cây waiter theo nice.

Bật PI xong, Chromium gặp tác dụng phụ ở thread network service (khi nó chạy trên thread riêng, `kNetworkServiceDedicatedThread`, dòng 320):

```cpp
#if BUILDFLAG(IS_ANDROID)
    // Local testing shows that when priority inheritance (PI) locks are enabled
    // on Android, the network service thread is frequently queued behind thread
    // pool worker threads when contending for a PI lock, regressing startup
    // time. This is because of the Linux kernel enforcing FIFO ordering on
    // threads of same priority contending on a PI lock. Increase the network
    // thread's priority when PI locks are enabled to compensate for the shift
    // from an unfair to a fair lock.
    if (base::android::BackgroundThreadPoolFieldTrial::
            ShouldUsePriorityInheritanceLocks()) {
      options.thread_type = base::ThreadType::kPresentation;
    }
#endif  // BUILDFLAG(IS_ANDROID)
```

Nguyên nhân là cơ chế giao thẳng, cũng là thứ gây *lock convoy* ở mục 9. Mutex thường là khóa không công bằng (unfair lock): thread đang chạy CAS lấy được ngay, chen trước các thread đang ngủ. Mutex PI là khóa công bằng (fair lock): mở khóa là giao thẳng cho thread chờ đứng đầu (bước 6 ở mục 6.3), cùng độ ưu tiên thì ai đến trước được trước. Thread network service cùng mức với worker nên phải xếp sau mọi worker đến trước nó; trên kernel đã vá, cây waiter xếp thread thường theo `prio`, nên nâng độ ưu tiên của thread này đưa nó lên trước các worker. Bài học: đổi sang PI là đổi luật xếp hàng của mọi khóa, nên độ ưu tiên của từng thread có thể phải chỉnh lại.

### 12.3. PulseAudio

PulseAudio bật PI, và khi không có PI thì lùi về mutex thường. PulseAudio đúng là tình huống mục 10 khuyên dùng `PTHREAD_PRIO_INHERIT`: khi bật realtime scheduling, thread I/O của ALSA tự chuyển sang `SCHED_RR` (`src/modules/alsa/alsa-sink.c` dòng 1971-1972 gọi `pa_thread_make_realtime()` ở `src/pulse/util.c` dòng 463-509), còn main thread và client chạy ở mức thường. Ghi chú ở `src/pulsecore/asyncmsgq.h` dòng 29-35 nói `pa_asyncmsgq` "is intended to be used for controlling real-time threads from normal-priority threads"; mutex ở phía ghi của nó được tạo bằng `pa_mutex_new(false, true)` (`asyncmsgq.c` dòng 72). Phần protocol trong `pa_mutex_new()`:

```c
#ifdef HAVE_PTHREAD_PRIO_INHERIT
    if (inherit_priority) {
        r = pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
        pa_assert(r == 0 || r == ENOTSUP);
    }
#endif

    m = pa_xnew(pa_mutex, 1);

#ifndef HAVE_PTHREAD_PRIO_INHERIT
    pa_assert_se(pthread_mutex_init(&m->mutex, &attr) == 0);

#else
    if ((r = pthread_mutex_init(&m->mutex, &attr))) {

        /* If this failed, then this was probably due to non-available
         * priority inheritance. In which case we fall back to normal
         * mutexes. */
        pa_assert(r == ENOTSUP && inherit_priority);

        pa_assert_se(pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_NONE) == 0);
        pa_assert_se(pthread_mutex_init(&m->mutex, &attr) == 0);
    }
#endif
```

Hai chỗ chấp nhận `ENOTSUP` ứng với hai nơi PI có thể vắng: thư viện C không nhận protocol này, hoặc glibc thăm dò thấy kernel không có PI futex nên `pthread_mutex_init()` trả `ENOTSUP` (mục 4.3). PulseAudio chọn chạy tiếp không có PI. Hai ca khác trong bảng chọn khác: realtime_tools ném `std::system_error` ở mọi bước, như lớp `PiMutex` ở mục 4.1 làm với `pthread_mutex_init()`; JUCE bỏ qua giá trị trả về nên không ai biết PI có bật hay không.

Mutex PI của PulseAudio còn theo thư viện vào process của người khác. `pa_threaded_mainloop_new()` tạo khóa bằng `pa_mutex_new(true, true)` (`src/pulse/thread-mainloop.c` dòng 118), Chromium gọi hàm này trong `media/audio/pulse/pulse_util.cc` (dòng 247 và 538), và seccomp policy của process audio (`AudioProcessPolicy` trong `sandbox/policy/linux/bpf_audio_policy_linux.cc` dòng 84-93), khi build với `USE_PULSEAUDIO`, cho phép `FUTEX_LOCK_PI` và `FUTEX_UNLOCK_PI`, hai thao tác mà `RestrictFutex()` ở mục 12.1 không cho. Như ở Pathfinder (mục 2.1), giao thức của một khóa có thể do thư viện của người khác quyết định.

## 13. Sai lầm thường gặp

- **Nghĩ `std::mutex` bật được PI.** Không có thuộc tính nào; phải tự bọc `pthread_mutex_t` khởi tạo bằng `pthread_mutex_init()` (mục 4.1).
- **Bật `PTHREAD_PRIO_INHERIT` rồi chờ thread nice cao được nâng.** Kernel đổi `prio` nhưng phần CPU vẫn theo nice; đo thật H vẫn chờ khoảng 600 ms dù có PI (mục 8.2).
- **Dùng `PTHREAD_PRIO_PROTECT` cho thread `SCHED_OTHER`.** Lần khóa đầu `EINVAL`, các lần sau `0` mà không nâng gì (mục 7.2).
- **Bỏ qua giá trị trả về của `pthread_mutex_lock()`.** Với mutex PROTECT, lần lỗi đầu nghĩa là chạy critical section mà không có khóa (mục 7.2).
- **Đọc `EINVAL` theo nghĩa POSIX ("độ ưu tiên cao hơn trần").** Ở đây glibc trả nó vì kernel từ chối `sched_setscheduler()` (mục 7.2).
- **Chờ trên `pthread_cond_t` hay `std::condition_variable_any` và tưởng cả đường chờ đều PI.** Condvar của glibc không PI, còn `condition_variable_any` khóa thêm một `std::mutex` thường bên trong (mục 4.1, mục 10).
- **Tưởng PI miễn phí.** Khi tranh chấp cao, mutex PI hay rơi vào *lock convoy*, gần như lần lấy khóa nào cũng là một lần ngủ: 17 trong 20 lần đo như vậy, và tính theo trung vị thì chậm hơn mutex thường khoảng 45 lần (mục 9).
- **Chờ kernel báo deadlock khi tự khóa lại mutex PI.** Kernel có phát hiện, nhưng glibc cố ý treo thread để giữ ngữ nghĩa của type NORMAL; muốn nhận `EDEADLK` thì dùng ERRORCHECK (mục 6.4).
- **Tin rằng code của mình không có khóa nào dùng chung giữa các mức ưu tiên.** Khóa của Pathfinder nằm trong `select()` của hệ điều hành, không nằm trong code của nhóm (mục 2.1).
- **Thử demo đảo ngược ưu tiên bằng `SCHED_FIFO` mà không có quyền.** `pthread_create()` trả `EPERM` khi `RLIMIT_RTPRIO` bằng 0 (mục 8.1).

## 14. Tóm tắt nhanh (cheat sheet)

- **Đảo ngược ưu tiên không giới hạn**: L giữ mutex, H chờ, M chiếm CPU của L; H chờ bao lâu là tùy M. Pathfinder 1997 tự reset vì đúng lỗi này.
- **Ba giá trị protocol**: `PTHREAD_PRIO_NONE` (mặc định, cũng là `std::mutex`), `PTHREAD_PRIO_INHERIT` (nâng chủ lên mức của thread chờ cao nhất), `PTHREAD_PRIO_PROTECT` (nâng chủ lên trần ngay khi khóa).
- **API**: `pthread_mutexattr_setprotocol()`, `pthread_mutexattr_setprioceiling()` (1 đến 99, mặc định 1), rồi `pthread_mutex_init()`. Không có static initializer, không có bản C++ chuẩn.
- **INHERIT trên Linux**: PI futex. Futex word là TID của chủ, thêm `0x80000000` khi có thread chờ. Khóa có tranh chấp gọi `FUTEX_LOCK_PI` thay vì `FUTEX_WAIT`; kernel dùng `rt_mutex` để nâng chủ, lan theo chuỗi kế thừa, và khi mở khóa thì giao thẳng cho thread chờ cao nhất.
- **INHERIT chỉ có tác dụng khi thread chờ là thread thời gian thực.** Giữa các thread thường, `prio` đổi mà phần CPU không đổi.
- **PROTECT trên Linux**: hoàn toàn trong glibc, bằng `sched_setscheduler()`. Với thread `SCHED_OTHER`: lần khóa đầu `EINVAL`, các lần sau `0` mà không nâng.
- **Giá**: không tranh chấp chỉ chậm hơn 1.2 đến 1.5 lần, vài ns, khi process đã có từ hai thread (mục 9); tranh chấp cao thường rơi vào *lock convoy*, gần như lần lấy khóa nào cũng là một lần ngủ, chậm hàng chục lần, nhưng không phải lần chạy nào cũng vậy.
- **Ngữ nghĩa phụ của PI**: unlock của thread không phải chủ trả `EPERM`; tự khóa lại vẫn treo (kernel thấy `EDEADLK`, glibc giấu đi).
- **Không PI**: condvar của glibc, `std::condition_variable_any`, rwlock, spinlock.
- **Demo `SCHED_FIFO` cần root, `CAP_SYS_NICE` hoặc `RLIMIT_RTPRIO` đủ lớn**; trên máy này `RLIMIT_RTPRIO` bằng 0 nên chưa đo được.

Một câu tóm gọn:

> Mutex chỉ lo ai được vào critical section; giao thức ưu tiên lo người đang ở trong được chạy đủ nhanh. Trên Linux, việc đó chỉ thành với thread thời gian thực, và cái giá của `PTHREAD_PRIO_INHERIT` là throughput khi tranh chấp cao.

## 15. Nguồn tham khảo

- Glenn Reeves (JPL): [What really happened on Mars? Authoritative Account](https://www.cs.unc.edu/~anderson/teach/comp790/papers/mars_pathfinder_long_version.html): bản kể của trưởng nhóm phần mềm bay Pathfinder, khóa nằm trong `select()`, cách tái hiện và cách vá.
- Mike Jones: [What really happened on Mars Rover Pathfinder](https://www.cs.cornell.edu/courses/cs614/1999sp/papers/pathfinder.html): bản kể lại bài nói của David Wilner; cuối trang trích bài báo gốc của Sha, Rajkumar, Lehoczky về các giao thức kế thừa ưu tiên (IEEE Transactions on Computers, 1990).
- POSIX: [`pthread_mutexattr_setprotocol()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutexattr_setprotocol.html), [`pthread_mutexattr_setprioceiling()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutexattr_setprioceiling.html), [`pthread_mutex_setprioceiling()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutex_setprioceiling.html), [`pthread_mutex_lock()`](https://pubs.opengroup.org/onlinepubs/9699919799/functions/pthread_mutex_lock.html): định nghĩa ba giao thức, trần ưu tiên và lỗi `EINVAL`.
- Linux man-pages: [`futex(2)`](https://man7.org/linux/man-pages/man2/futex.2.html) (phần Priority-inheritance futexes), [`sched(7)`](https://man7.org/linux/man-pages/man7/sched.7.html) (quy tắc của `RLIMIT_RTPRIO`), [`setpriority(2)`](https://man7.org/linux/man-pages/man2/setpriority.2.html) (nice là thuộc tính của từng thread).
- Tài liệu kernel: [Lightweight PI-futexes](https://docs.kernel.org/locking/pi-futex.html), [RT-mutex subsystem with PI support](https://docs.kernel.org/locking/rt-mutex.html), [RT-mutex implementation design](https://docs.kernel.org/locking/rt-mutex-design.html), [Real-Time group scheduling](https://docs.kernel.org/scheduler/sched-rt-group.html).
- Source kernel v6.8: [`kernel/futex/pi.c`](https://elixir.bootlin.com/linux/v6.8/source/kernel/futex/pi.c), [`kernel/locking/rtmutex.c`](https://elixir.bootlin.com/linux/v6.8/source/kernel/locking/rtmutex.c), [`kernel/sched/core.c`](https://elixir.bootlin.com/linux/v6.8/source/kernel/sched/core.c), [`include/linux/spinlock_types.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/spinlock_types.h#L45-L55).
- Source glibc 2.35: [`nptl/tpp.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/tpp.c;hb=refs/tags/glibc-2.35), [`nptl/pthread_mutex_lock.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_lock.c;hb=refs/tags/glibc-2.35), [`nptl/pthread_mutex_init.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_init.c;hb=refs/tags/glibc-2.35), [`nptl/pthread_mutex_unlock.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=nptl/pthread_mutex_unlock.c;hb=refs/tags/glibc-2.35).
- glibc Bugzilla: [Bug 11588, pthread condvars are not priority inheritance aware](https://sourceware.org/bugzilla/show_bug.cgi?id=11588).
- [librtpi](https://github.com/linux-rt/librtpi): thư viện mutex và condvar có PI đúng nghĩa cho Linux.
- cppreference: [`std::mutex`](https://en.cppreference.com/w/cpp/thread/mutex), [`std::condition_variable_any`](https://en.cppreference.com/w/cpp/thread/condition_variable_any).
- Ca thực tế, Chromium 155.0.8059.39: [`base/synchronization/lock_impl_posix.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/synchronization/lock_impl_posix.cc#L179-L202), [`base/synchronization/lock.h`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/synchronization/lock.h#L89-L107), [`base/BUILD.gn`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/BUILD.gn#L72-L98), [`base/task/thread_pool/environment_config.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/base/task/thread_pool/environment_config.cc#L25-L31), [`content/browser/network_service_instance_impl.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/content/browser/network_service_instance_impl.cc#L325-L337), [`third_party/blink/renderer/modules/webaudio/audio_context.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/third_party/blink/renderer/modules/webaudio/audio_context.cc#L1556-L1560), [`sandbox/linux/seccomp-bpf-helpers/syscall_parameters_restrictions.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/sandbox/linux/seccomp-bpf-helpers/syscall_parameters_restrictions.cc#L361-L377), [`sandbox/policy/linux/bpf_audio_policy_linux.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/sandbox/policy/linux/bpf_audio_policy_linux.cc#L84-L93), [`media/audio/pulse/pulse_util.cc`](https://github.com/chromium/chromium/blob/155.0.8059.39/media/audio/pulse/pulse_util.cc#L538): PI bật hay tắt theo hệ điều hành, lý do bảo mật và các hệ quả ở mục 12.
- Android common kernel: [commit `b0266986`, ANDROID: sched/pi: Reweight fair_policy() tasks when inheriting prio](https://android.googlesource.com/kernel/common/+/b02669867bbeeb3c8cdb1021468bb58dccd0ed88): bản vá cho PI tính lại trọng số của thread thường, đúng chỗ mục 8.2 đo ra.
- PulseAudio 16.1: [`src/pulsecore/mutex-posix.c`](https://gitlab.freedesktop.org/pulseaudio/pulseaudio/-/blob/v16.1/src/pulsecore/mutex-posix.c#L42-80), [`src/pulsecore/asyncmsgq.h`](https://gitlab.freedesktop.org/pulseaudio/pulseaudio/-/blob/v16.1/src/pulsecore/asyncmsgq.h#L29-35), [`src/pulse/thread-mainloop.c`](https://gitlab.freedesktop.org/pulseaudio/pulseaudio/-/blob/v16.1/src/pulse/thread-mainloop.c#L118), [`src/pulse/util.c`](https://gitlab.freedesktop.org/pulseaudio/pulseaudio/-/blob/v16.1/src/pulse/util.c#L463-509): mutex PI cho thread âm thanh thời gian thực, lùi về `PTHREAD_PRIO_NONE` khi không có PI.
- rt-tests v2.6: [`src/pi_tests/pi_stress.c`](https://git.kernel.org/pub/scm/utils/rt-tests/rt-tests.git/tree/src/pi_tests/pi_stress.c?h=v2.6#n7): kiểm thử tải nặng mutex PI bằng các nhóm ba thread `SCHED_FIFO`.
- Thư viện C++: [realtime_tools 5.4.0, `mutex.hpp`](https://github.com/ros-controls/realtime_tools/blob/5.4.0/realtime_tools/include/realtime_tools/mutex.hpp#L113-L117), [JUCE 9.0.3, `juce_SharedCode_posix.h`](https://github.com/juce-framework/JUCE/blob/9.0.3/modules/juce_core/native/juce_SharedCode_posix.h#L38-L48), [Abseil 20260817.0, `mutex.cc`](https://github.com/abseil/abseil-cpp/blob/20260817.0/absl/synchronization/mutex.cc#L952-L1005).
