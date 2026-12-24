# POSIX thread (pthread)

> Note này đọc sau [thread.md](../thread.md): ở đó là thread là gì và dùng chung những gì; ở đây là API C để tạo và quản lý thread trên các hệ POSIX. Điều đáng ngạc nhiên nhất: trên Linux, giá trị `pthread_t` không phải TID mà là địa chỉ của khối quản lý thread (thread control block, TCB); với thread tạo bằng `pthread_create()`, địa chỉ đó nằm ngay trong vùng stack của chính thread (mục 7).
>
> Mọi số đo trong note là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), `ulimit -s` = 8192. Chương trình đo nằm trong [`code/`](code/).

## 1. Ý chính cần nắm

**POSIX thread**, thường gọi là **pthread**, là bộ API chuẩn POSIX để tạo, chờ, detach thread và đồng bộ (synchronization) giữa các thread.

> POSIX là bản thiết kế, pthread là API trong bản thiết kế đó, còn NPTL là phần Linux dùng để biến API pthread thành thread thật chạy trên kernel.

Ba điều quan trọng nhất:

- **Là gì**: một nhóm hàm C `pthread_*` (tạo, join, detach, mutex, condition variable...) cùng các kiểu `pthread_t`, `pthread_mutex_t`, `pthread_attr_t`. Pthread không phải một loại thread khác: thread vẫn là thread, pthread chỉ là cách gọi.
- **Để làm gì**: viết code đa luồng (multithreading) một lần mà chạy được trên mọi hệ POSIX, dù bên dưới mỗi hệ tạo thread theo cách riêng. `std::thread` của C++ trên Linux cũng dựng trên pthread (mục 2).
- **Vì sao vẫn nên biết khi đã có `std::thread`**: pthread lộ ra những thứ `std::thread` che đi: vòng đời thread (join, detach, exit), dữ liệu đi qua `void*`, mã lỗi (error code) trả về trực tiếp, thuộc tính stack. Debug, đọc log hay gọi thư viện C đều gặp lại chúng.

## 2. Định nghĩa

**POSIX thread**, thường gọi là **pthread**, là chuẩn API để lập trình đa luồng trên các hệ điều hành tuân theo POSIX, đặc biệt là Linux, Unix và macOS. Chuẩn này là POSIX.1c, ban hành năm 1995 (IEEE Std 1003.1c-1995).

POSIX thread cho phép một process tạo ra nhiều thread chạy bên trong nó:

```mermaid
flowchart TB
    subgraph P["Process P"]
        M["Main thread"]
        W1["Worker thread 1"]
        W2["Worker thread 2"]
        W3["Worker thread 3"]
    end
```

Các thread này:

- Cùng nằm trong một process.
- Chia sẻ code, data segment, heap và file descriptor của process (danh sách ở mục 2 của [thread.md](../thread.md)).
- Mỗi thread có stack riêng.
- Có thể chạy song song trên nhiều CPU core nếu hệ điều hành lập lịch (scheduling) như vậy.

Trong C++ hiện đại, ta thường dùng `std::thread`. Trên Linux, `std::thread` được libstdc++ dựng trên pthread: chính `libstdc++.so` gọi `pthread_create`.

```bash
nm -D --undefined-only /lib/x86_64-linux-gnu/libstdc++.so.6 | grep pthread_create
# -> U pthread_create@GLIBC_2.34
```

Vì vậy hiểu pthread giúp hiểu rõ hơn thread thật sự được tạo và quản lý như thế nào.

## 3. Mục đích của POSIX thread

POSIX thread là chuẩn API trong phạm vi các hệ thống tuân theo POSIX hoặc gần với POSIX, như Linux, các hệ Unix, BSD và macOS.

Vấn đề mà pthread giải quyết là: trong nhóm hệ Unix-like, mỗi hệ có thể có cơ chế thread hoặc API thread riêng ở tầng thấp. Nếu lập trình viên viết trực tiếp theo từng cơ chế đó, code sẽ khó port giữa các hệ.

Một vài ví dụ trong thế giới Unix-like:

| Hệ / cơ chế | Ý nghĩa |
|---|---|
| Linux `clone3()` / `clone()` | System call tầng thấp để tạo task mới; NPTL gọi nó ở bên dưới (mục 4) |
| Linux NPTL | Implementation pthread của glibc trên Linux |
| Solaris threads | API thread riêng cũ của Solaris, ví dụ nhóm hàm `thr_*` |
| Mach threads | Cơ chế thread tầng kernel trong hệ dựa trên Mach, như Darwin/macOS ở tầng thấp |
| BSD pthread implementations | Các hệ BSD có implementation pthread riêng, ví dụ FreeBSD `libthr` |
| GNU Pth | Thư viện user-level thread kiểu cooperative, không giống kernel thread thông thường |

Các cơ chế trên không nhất thiết có cùng API. Ví dụ tạo thread bằng API riêng của Solaris khác với gọi trực tiếp `clone()` trên Linux. POSIX thread tạo ra một lớp API chung ở phía lập trình viên: trên mọi hệ hỗ trợ pthread, cùng một lời gọi `pthread_create()` dùng để tạo thread.

Nói cách khác, pthread giải quyết các vấn đề sau:

- Chuẩn hóa cách tạo thread.
- Chuẩn hóa cách chờ thread kết thúc.
- Chuẩn hóa cách detach thread.
- Chuẩn hóa mutex, condition variable và nhiều primitive đồng bộ khác.
- Giúp code dễ port giữa Linux, Unix và macOS hơn.
- Tạo nền tảng thấp hơn để thư viện bậc cao như `std::thread` dựa vào trên các hệ POSIX.

Tác dụng thật của POSIX nằm ở chỗ này: bên dưới Linux, BSD, macOS hay Solaris có thể dùng implementation và cơ chế kernel khác nhau, nhưng code của lập trình viên vẫn gọi cùng nhóm hàm `pthread_*`.

### 3.1. POSIX thread và thread thông thường

Thật ra **POSIX thread không phải một loại thread hoàn toàn khác** so với thread thông thường. Nó là **một chuẩn API** để làm việc với thread.

Cần phân biệt:

- **Thread** là khái niệm: một luồng thực thi (thread of execution) bên trong process.
- **pthread** là API chuẩn POSIX để tạo và quản lý thread.
- **NPTL** là implementation pthread của glibc trên Linux.
- **std::thread** là wrapper cấp C++ cao hơn, trên Linux dùng pthread ở bên dưới.

Có thể hình dung theo tầng:

```mermaid
flowchart TD
    A["Code C++ của bạn"] --> B["std::thread hoặc pthread API"]
    B --> C["Implementation pthread: NPTL trên Linux/glibc"]
    C --> D["Kernel task, Linux tạo bằng clone3()"]
    D --> E["CPU chạy thread"]
```

Nếu dùng `std::thread`, code nhìn hiện đại và an toàn hơn theo phong cách C++.

Nếu dùng `pthread`, bạn làm việc gần hơn với API hệ thống, thấy rõ hơn các khái niệm như `pthread_create`, `pthread_join`, `pthread_mutex_t`, `pthread_attr_t`.

## 4. NPTL

**NPTL** là viết tắt của **Native POSIX Thread Library**. Đây là implementation POSIX thread của glibc trên Linux, ra đời khoảng năm 2003, cùng thời với Linux 2.6. Từ glibc 2.4 (2006), NPTL là implementation duy nhất của glibc; các thư viện C khác như musl hay Bionic (Android) có implementation pthread riêng.

Điểm quan trọng: POSIX chỉ định nghĩa **API và hành vi mong muốn**, còn mỗi hệ điều hành phải có một implementation cụ thể để biến API đó thành thread thật.

Khi bạn gọi `pthread_create(&thread, nullptr, worker, nullptr)`, bạn đang gọi API pthread. Bên dưới, NPTL xử lý lời gọi đó rồi nhờ Linux kernel tạo một task mới. Chạy chương trình ở mục 6 dưới `strace` sẽ thấy đúng system call đó:

```bash
strace -e trace=clone3 ./create
# -> clone3({flags=CLONE_VM|CLONE_FS|CLONE_FILES|CLONE_SIGHAND|CLONE_THREAD|CLONE_SYSVSEM|CLONE_SETTLS|CLONE_PARENT_SETTID|CLONE_CHILD_CLEARTID, child_tid=0x76a0ecc00910, parent_tid=0x76a0ecc00910, exit_signal=0, stack=0x76a0ec400000, stack_size=0x7fff00, tls=0x76a0ecc00640} => {parent_tid=[343630]}, 88) = 343630
# -> Worker thread is running
# -> +++ exited with 0 +++
```

Mỗi flag quyết định thread mới dùng chung gì với thread tạo ra nó:

| Flag | Nghĩa với thread mới |
|---|---|
| `CLONE_VM` | Dùng chung không gian địa chỉ (address space) |
| `CLONE_FS` | Dùng chung thư mục hiện tại, thư mục root, `umask` |
| `CLONE_FILES` | Dùng chung bảng file descriptor |
| `CLONE_SIGHAND` | Dùng chung bảng signal handler |
| `CLONE_THREAD` | Vào cùng thread group: chung PID, và signal gửi cho process được giao cho một thread bất kỳ đang không chặn (block) nó |
| `CLONE_SYSVSEM` | Dùng chung trạng thái hoàn tác (undo) của System V semaphore |
| `CLONE_SETTLS` | Đặt vùng TLS cho thread mới; trên x86-64 đó là giá trị của thanh ghi (register) FS |
| `CLONE_PARENT_SETTID` | Kernel ghi TID của thread mới vào bộ nhớ trước khi `clone3()` trả về |
| `CLONE_CHILD_CLEARTID` | Khi thread kết thúc, kernel xóa TID đó về 0 và đánh thức futex ở địa chỉ ấy; `pthread_join()` chờ đúng chỗ này |

`stack_size=0x7fff00` là stack khoảng 8 MiB mà glibc vừa cấp (mục 4 của [thread.md](../thread.md)), còn `tls=` chính là giá trị `pthread_t` của thread mới (mục 7).

### 4.1. Vai trò của NPTL

Linux/glibc cần NPTL vì chỉ có chuẩn POSIX thôi là chưa đủ. Chuẩn POSIX nói API nên trông như thế nào và hành vi nên ra sao, nhưng kernel và thư viện C vẫn cần một lớp triển khai thật.

NPTL đảm nhận vai trò đó:

- Cung cấp implementation cho các hàm `pthread_*`.
- Kết nối API pthread với cơ chế thread của Linux kernel.
- Quản lý việc tạo thread, join, detach, mutex, condition variable và thread-local storage.

Trước NPTL, Linux dùng implementation cũ tên là **LinuxThreads**. LinuxThreads cũng là mô hình 1:1, mỗi thread một task tạo bằng `clone()`, nhưng mỗi thread có PID riêng, signal không đúng chuẩn POSIX, và cần một "manager thread" để tạo và dọn thread.

NPTL sửa được các điểm đó nhờ các tính năng kernel thêm trong loạt 2.5, ra bản ổn định ở Linux 2.6:

- **Thread group làm đúng POSIX** (`CLONE_THREAD`): bản thân thread group và việc mọi thread chung một PID đã có từ Linux 2.4. Cái mới là kernel xử lý signal cho cả nhóm: signal gửi cho process được giao cho một thread, còn signal làm chết hay làm dừng (`SIGSTOP`) thì tác động cả process. Kernel cũng thêm `exit_group()` để thoát cả process một lần.
- **Futex**: mutex và condition variable chỉ phải vào kernel khi thật sự có tranh chấp (contention), nên đồng bộ nhanh hơn nhiều.
- **TLS qua thanh ghi segment** (`CLONE_SETTLS`, thanh ghi FS trên x86-64): mỗi thread tìm thấy dữ liệu riêng của mình mà không tốn system call.
- **`clone()` mở rộng** (`CLONE_PARENT_SETTID`, `CLONE_CHILD_CLEARTID`): kernel ghi TID của thread mới, và khi thread chết thì xóa TID rồi đánh thức futex (mục 4).

Nhờ kernel tự lo signal cho cả nhóm, tự dọn thread đã chết và báo tin qua `CLONE_CHILD_CLEARTID`, NPTL bỏ được manager thread: thread tự tạo và tự dọn, chạy nhanh hơn và mở rộng tốt hơn với chương trình có nhiều thread.

### 4.2. Quan hệ giữa POSIX, pthread và NPTL

| Tên | Vai trò |
|---|---|
| POSIX | Bộ chuẩn quy định API/hành vi chung cho hệ Unix-like |
| pthread | Nhóm API POSIX dùng để lập trình thread |
| NPTL | Implementation pthread của glibc trên Linux |
| Linux kernel task | Đơn vị được kernel lập lịch; thread trên Linux là task chia sẻ tài nguyên với task khác trong cùng process |

## 5. Header và cách compile

Để dùng POSIX thread, cần include `<pthread.h>`, và nên compile với `-pthread`:

```bash
g++ -std=c++17 -pthread main.cpp -o app
```

`-pthread` làm hai việc: định nghĩa macro `_REENTRANT` khi compile, và link thư viện thread khi link. `-lpthread` chỉ làm việc thứ hai.

```bash
g++ -dM -E -x c++ /dev/null | grep -c _REENTRANT
# -> 0
g++ -pthread -dM -E -x c++ /dev/null | grep _REENTRANT
# -> #define _REENTRANT 1
```

Từ glibc 2.34, toàn bộ hàm pthread đã được đưa vào `libc.so.6`. `libpthread.so.0` chỉ còn là một file stub giữ lại cho chương trình cũ (tương thích ngược, backward compatibility). Vì vậy trên máy này, bỏ hẳn `-pthread` thì chương trình ở mục 6 vẫn link và chạy được, và `ldd` không còn thấy libpthread:

```bash
g++ -std=c++17 create.cpp -o create_noflag && ./create_noflag && ldd create_noflag
# -> Worker thread is running
# -> linux-vdso.so.1 (0x00007ffd959e4000)
# -> libstdc++.so.6 => /lib/x86_64-linux-gnu/libstdc++.so.6 (0x000072e4f8b8c000)
# -> libc.so.6 => /lib/x86_64-linux-gnu/libc.so.6 (0x000072e4f8963000)
# -> libm.so.6 => /lib/x86_64-linux-gnu/libm.so.6 (0x000072e4f887c000)
# -> /lib64/ld-linux-x86-64.so.2 (0x000072e4f8dd2000)
# -> libgcc_s.so.1 => /lib/x86_64-linux-gnu/libgcc_s.so.1 (0x000072e4f885c000)
nm -D /lib/x86_64-linux-gnu/libc.so.6 | grep -E " T pthread_(create|join)@@"
# -> 0000000000094c00 T pthread_create@@GLIBC_2.34
# -> 0000000000096470 T pthread_join@@GLIBC_2.34
stat -c '%s %n' /lib/x86_64-linux-gnu/libpthread.so.0
# -> 21448 /lib/x86_64-linux-gnu/libpthread.so.0
```

Vẫn nên dùng `-pthread`: nó đúng trên mọi hệ, kể cả glibc cũ, musl, BSD và macOS. Còn `-lpthread` trên glibc từ 2.34 gần như không còn tác dụng gì.

## 6. Tạo thread bằng `pthread_create`

Hàm quan trọng nhất để tạo thread là:

```cpp
int pthread_create(
    pthread_t* thread,
    const pthread_attr_t* attr,
    void* (*start_routine)(void*),
    void* arg
);
```

Ý nghĩa các tham số:

| Tham số | Ý nghĩa |
|---|---|
| `thread` | Con trỏ tới biến `pthread_t`, dùng để nhận ID của thread mới |
| `attr` | Thuộc tính thread (thread attributes); nếu không cần tùy chỉnh thì truyền `nullptr` |
| `start_routine` | Hàm mà thread mới sẽ chạy |
| `arg` | Tham số truyền cho hàm thread, kiểu `void*` |

Hàm thread bắt buộc có dạng:

```cpp
void* functionName(void* arg);
```

Ví dụ đơn giản, lưu thành `create.cpp`:

```cpp
#include <iostream>
#include <pthread.h>

void* worker(void* arg) {
    std::cout << "Worker thread is running\n";
    return nullptr;
}

int main() {
    pthread_t thread;

    int result = pthread_create(&thread, nullptr, worker, nullptr);

    if (result != 0) {
        std::cerr << "Failed to create thread\n";
        return 1;
    }

    pthread_join(thread, nullptr);

    return 0;
}
```

Trong ví dụ này:

- `main()` chạy trên main thread.
- `pthread_create()` tạo thêm một worker thread.
- Worker thread bắt đầu chạy từ hàm `worker()`.
- `pthread_join()` làm main thread chờ worker thread kết thúc.

Để ý cách kiểm tra lỗi. Khác với đa số system call (trả `-1` và đặt `errno`), các hàm `pthread_*` trả **mã lỗi** trực tiếp: `0` là thành công, khác `0` là mã lỗi như `EAGAIN` (không đủ tài nguyên để tạo thêm thread) hay `EINVAL`. Vì vậy kiểm tra bằng `result != 0`, và in lỗi bằng `strerror(result)` chứ không phải `perror()`.

## 7. `pthread_t`

`pthread_t` là kiểu dữ liệu đại diện cho một thread, ví dụ `pthread_t thread;`.

Biến `thread` không phải object thread theo kiểu C++ `std::thread`. Nó là một handle để thư viện pthread nhận diện thread.

Ta thường dùng `pthread_t` để:

- Tạo thread bằng `pthread_create()`.
- Chờ thread bằng `pthread_join()`.
- Detach thread bằng `pthread_detach()`.
- So sánh thread bằng `pthread_equal()`.

Không nên giả định `pthread_t` luôn là số nguyên. Tùy hệ thống, nó có thể là integer, pointer hoặc struct. Muốn so sánh hai `pthread_t` thì dùng `pthread_equal(a, b)` (trả khác 0 nếu là cùng một thread), không dùng `==`.

Trên Linux/glibc, `pthread_t` là địa chỉ của khối quản lý thread (`struct pthread`), không phải TID mà kernel dùng. Đo bằng [`code/pthread_self.cpp`](code/pthread_self.cpp):

```bash
g++ -std=c++17 -pthread code/pthread_self.cpp -o /tmp/pthread_self && /tmp/pthread_self
# -> main:   pthread_self = 0x7bb8cd93a3c0, gettid = 344351, getpid = 344351
# -> worker: pthread_self = 0x7bb8cd800640, gettid = 344352
# -> worker: &local       = 0x7bb8cd7ffdfc
# -> worker: region of pthread_self = 7bb8cd001000-7bb8cd801000
# -> worker: region of &local       = 7bb8cd001000-7bb8cd801000
```

Ba điều đọc được từ output:

- TID (`gettid`) là một số nguyên do kernel cấp cho từng thread; TID của main thread trùng PID.
- `pthread_self()` của worker là một địa chỉ, nằm cùng vùng 8 MiB với biến cục bộ `local` của nó: glibc đặt khối quản lý thread ở đỉnh vùng stack của chính thread đó. Đây cũng là giá trị NPTL truyền vào `tls=` khi gọi `clone3()` ở mục 4: cùng đuôi `...640`, chỉ khác phần đầu vì mỗi lần chạy ASLR đặt vùng nhớ ở chỗ khác.
- Muốn TID thì gọi `gettid()`; đó là số mà `ps -L`, `top -H` và `/proc/<PID>/task/` dùng (mục 7 của [lwp.md](../lwp/lwp.md)).

## 8. Chờ thread kết thúc bằng `pthread_join`

Sau khi tạo thread, main thread thường cần chờ worker thread chạy xong.

Hàm dùng để chờ là:

```cpp
int pthread_join(pthread_t thread, void** retval);
```

Ý nghĩa:

- `thread`: thread cần chờ.
- `retval`: nơi nhận giá trị trả về từ thread. Nếu không cần thì truyền `nullptr`.

Ví dụ:

```cpp
#include <iostream>
#include <pthread.h>

void* worker(void* arg) {
    std::cout << "Doing work\n";
    return nullptr;
}

int main() {
    pthread_t thread;
    pthread_create(&thread, nullptr, worker, nullptr);

    pthread_join(thread, nullptr);

    std::cout << "Worker finished\n";
}
```

Nếu không `join`, chương trình có thể kết thúc trước khi worker thread chạy xong. Ví dụ lỗi logic, lưu thành `nojoin.cpp`:

```cpp
#include <iostream>
#include <pthread.h>

void* worker(void* arg) {
    std::cout << "Doing work\n";
    return nullptr;
}

int main() {
    pthread_t thread;
    pthread_create(&thread, nullptr, worker, nullptr);

    return 0;
}
```

Ở đây main thread return ngay. Khi process kết thúc, các thread bên trong process cũng bị kết thúc theo. Chạy thật 5 lần, worker chưa in được dòng nào:

```bash
for run in 1 2 3 4 5; do ./nojoin; done | wc -l
# -> 0
```

Mỗi thread joinable phải được join **đúng một lần**. Join hai lần, hay join một thread đã detach, là undefined behavior theo POSIX.

## 9. Truyền dữ liệu vào thread

Tham số thứ tư của `pthread_create()` có kiểu `void*`, nghĩa là có thể truyền vào địa chỉ của dữ liệu bất kỳ.

Ví dụ truyền một số nguyên:

```cpp
#include <iostream>
#include <pthread.h>

void* worker(void* arg) {
    int* value = static_cast<int*>(arg);
    std::cout << "Value = " << *value << '\n';
    return nullptr;
}

int main() {
    pthread_t thread;
    int number = 42;

    pthread_create(&thread, nullptr, worker, &number);
    pthread_join(thread, nullptr);
}
```

Ở đây `&number` được truyền vào thread. Trong hàm `worker`, ta ép kiểu (cast) `void*` về `int*` để dùng.

### 9.1. Truyền struct vào thread

Khi cần truyền nhiều giá trị, nên gom chúng vào struct.

```cpp
#include <iostream>
#include <pthread.h>
#include <string>

struct ThreadData {
    int id;
    std::string name;
};

void* worker(void* arg) {
    ThreadData* data = static_cast<ThreadData*>(arg);

    std::cout << "id = " << data->id << '\n';
    std::cout << "name = " << data->name << '\n';

    return nullptr;
}

int main() {
    pthread_t thread;
    ThreadData data{1, "worker-1"};

    pthread_create(&thread, nullptr, worker, &data);
    pthread_join(thread, nullptr);
}
```

Điểm cần cẩn thận: dữ liệu truyền vào thread phải còn sống trong suốt thời gian thread sử dụng.

Ví dụ trên an toàn vì `main()` gọi `pthread_join()` trước khi biến `data` bị hủy.

## 10. Lỗi lifetime khi truyền tham số

Một lỗi rất phổ biến là truyền địa chỉ của biến cục bộ cho thread, nhưng biến đó bị hủy trước khi thread dùng xong.

Ví dụ nguy hiểm:

```cpp
#include <pthread.h>

void* worker(void* arg) {
    int* value = static_cast<int*>(arg);
    ++(*value);
    return nullptr;
}

void startThread() {
    pthread_t thread;
    int localValue = 10;

    pthread_create(&thread, nullptr, worker, &localValue);
    pthread_detach(thread);
}
```

Vấn đề:

- `localValue` nằm trên stack của hàm `startThread()`.
- Sau khi `startThread()` kết thúc, `localValue` không còn hợp lệ.
- Thread đã detach vẫn có thể tiếp tục chạy và truy cập vào địa chỉ cũ.
- Đây là lỗi con trỏ treo (dangling pointer), tức undefined behavior.

Cách an toàn hơn là `join` trước khi biến cục bộ bị hủy:

```cpp
#include <pthread.h>

void* worker(void* arg) {
    int* value = static_cast<int*>(arg);
    ++(*value);
    return nullptr;
}

void startThread() {
    pthread_t thread;
    int localValue = 10;

    pthread_create(&thread, nullptr, worker, &localValue);
    pthread_join(thread, nullptr);
}
```

Hoặc cấp phát dữ liệu có lifetime phù hợp hơn, rồi quy định rõ thread nào chịu trách nhiệm giải phóng. Ví dụ giao quyền sở hữu cho thread con:

```cpp
#include <pthread.h>

void* worker(void* arg) {
    int* value = static_cast<int*>(arg);
    ++(*value);
    delete value; // the worker owns the data and frees it
    return nullptr;
}

void startThread() {
    pthread_t thread;
    int* value = new int(10);

    if (pthread_create(&thread, nullptr, worker, value) != 0) {
        delete value; // the thread never started, so ownership stays here
        return;
    }

    pthread_detach(thread);
}
```

## 11. Trả dữ liệu từ thread

Hàm thread trả về `void*`. Giá trị trả về có thể được lấy thông qua `pthread_join()`.

Ví dụ:

```cpp
#include <iostream>
#include <pthread.h>

void* worker(void* arg) {
    int* result = new int(100);
    return result;
}

int main() {
    pthread_t thread;
    pthread_create(&thread, nullptr, worker, nullptr);

    void* returnValue = nullptr;
    pthread_join(thread, &returnValue);

    int* result = static_cast<int*>(returnValue);
    std::cout << "Result = " << *result << '\n';

    delete result;
}
```

Điểm cần chú ý:

- Không được trả về địa chỉ của biến cục bộ trong thread.
- Nếu dùng `new`, phải có bên chịu trách nhiệm `delete`.

Ví dụ sai, lưu thành `retlocal.cpp`:

```cpp
#include <iostream>
#include <pthread.h>

void* worker(void*) {
    int localResult = 100;
    return &localResult;
}

int main() {
    pthread_t thread;
    pthread_create(&thread, nullptr, worker, nullptr);
    void* returnValue = nullptr;
    pthread_join(thread, &returnValue);
    std::cout << "returnValue = " << returnValue << '\n';
}
```

`localResult` nằm trên stack của worker thread. Khi thread kết thúc, stack frame của hàm `worker()` không còn hợp lệ. GCC 11 bắt được lỗi này lúc compile (cảnh báo `-Wreturn-local-addr`), và còn thay hẳn giá trị trả về bằng null pointer, ở cả `-O0` lẫn `-O2`:

```bash
g++ -std=c++17 -pthread retlocal.cpp -o retlocal && ./retlocal
# -> returnValue = 0
```

Tức là bên gọi mà dereference giá trị đó thì segfault ngay.

## 12. Detach thread bằng `pthread_detach`

Một thread có thể ở trạng thái **joinable** hoặc **detached**.

Mặc định, thread tạo bằng `pthread_create()` là joinable. Nghĩa là thread khác có thể `pthread_join()` nó để lấy trạng thái kết thúc và thu hồi (reclaim) tài nguyên quản lý của nó.

Nếu không muốn join, có thể detach:

```cpp
int pthread_detach(pthread_t thread);
```

Ví dụ:

```cpp
#include <iostream>
#include <pthread.h>
#include <unistd.h>

void* worker(void* arg) {
    std::cout << "Detached worker\n";
    return nullptr;
}

int main() {
    pthread_t thread;
    pthread_create(&thread, nullptr, worker, nullptr);
    pthread_detach(thread);

    sleep(1);
}
```

`sleep(1)` ở đây chỉ để giữ process sống đủ lâu cho worker in ra; `sleep` không phải cách đồng bộ.

Khi thread detached kết thúc, tài nguyên quản lý của nó được tự động thu hồi. Nhưng sau khi detach, bạn không thể `pthread_join()` thread đó nữa. Muốn thread detached ngay từ lúc tạo thì đặt thuộc tính `PTHREAD_CREATE_DETACHED` bằng `pthread_attr_setdetachstate()` rồi truyền attr đó vào `pthread_create()`.

Nên dùng detach khi:

- Không cần lấy kết quả từ thread.
- Không cần biết chính xác khi nào thread kết thúc.
- Dữ liệu thread dùng có lifetime độc lập và an toàn.

Không nên dùng detach để né việc phải quản lý vòng đời thread. Detach làm code khó kiểm soát hơn nếu thread vẫn truy cập dữ liệu chung.

## 13. Nhiều thread cùng chạy

Ví dụ tạo nhiều thread, lưu thành `many.cpp`:

```cpp
#include <iostream>
#include <pthread.h>
#include <vector>

struct ThreadData {
    int id;
};

void* worker(void* arg) {
    ThreadData* data = static_cast<ThreadData*>(arg);
    std::cout << "Thread " << data->id << " is running\n";
    return nullptr;
}

int main() {
    constexpr int threadCount = 4;

    std::vector<pthread_t> threads(threadCount);
    std::vector<ThreadData> data(threadCount);

    for (int i = 0; i < threadCount; ++i) {
        data[i].id = i;
        pthread_create(&threads[i], nullptr, worker, &data[i]);
    }

    for (int i = 0; i < threadCount; ++i) {
        pthread_join(threads[i], nullptr);
    }
}
```

Chạy thật 3 lần, mỗi dòng output nối bằng `|`:

```bash
for run in 1 2 3; do ./many | tr '\n' '|'; echo; done
# -> Thread Thread 1 is running|0 is running|Thread 3 is running|Thread 2 is running|
# -> Thread Thread 2 is running|Thread 0 is running|Thread 3 is running|1 is running|
# -> Thread Thread 0 is running|1 is running|Thread 2 is running|Thread 3 is running|
```

Hai điều đáng để ý:

- Thứ tự các thread chạy thay đổi mỗi lần: scheduler quyết định, không phải thứ tự gọi `pthread_create()`.
- Chữ của hai thread bị xen vào nhau (`Thread Thread 1 is running`). `std::cout` không bị data race, nhưng `<< "Thread " << id << " is running\n"` là ba lời gọi riêng, và thread khác chen vào được giữa chúng. Muốn mỗi dòng nguyên vẹn thì ghép chuỗi trước rồi in một lần, hoặc dùng `printf` (một lời gọi cho cả dòng).

Lưu ý quan trọng:

- Không truyền địa chỉ của biến vòng lặp `i` cho tất cả thread.
- Mỗi thread nên nhận địa chỉ dữ liệu riêng, ví dụ `&data[i]`.

Ví dụ dễ sai, lưu thành `loop_bug.cpp` (dùng `printf` để output không bị xen):

```cpp
#include <cstdio>
#include <pthread.h>
#include <vector>

void* worker(void* arg) {
    int id = *static_cast<int*>(arg);
    std::printf("Thread %d is running\n", id);
    return nullptr;
}

int main() {
    constexpr int threadCount = 4;
    std::vector<pthread_t> threads(threadCount);

    for (int i = 0; i < threadCount; ++i) {
        pthread_create(&threads[i], nullptr, worker, &i);
    }

    for (int i = 0; i < threadCount; ++i) {
        pthread_join(threads[i], nullptr);
    }
}
```

Id đúng phải là `0 1 2 3`. Chạy thật 6 lần, in id của từng lần:

```bash
for run in 1 2 3 4 5 6; do ./loop_bug | awk '{print $2}' | tr '\n' ' '; echo; done
# -> 1 2 3 4
# -> 1 2 3 4
# -> 1 2 3 4
# -> 2 2 3 4
# -> 1 2 3 4
# -> 1 2 3 4
```

Không lần nào đúng. Tất cả thread cùng nhận địa chỉ của một biến `i`, nên thread đọc giá trị mà vòng lặp đã tăng tới lúc đó: có id trùng, và có cả `4`, giá trị sau khi vòng lặp kết thúc, lúc `i` đã hết scope. Vừa là data race (main thread ghi `i` trong lúc worker đọc), vừa là con trỏ treo.

## 14. Vấn đề bộ nhớ chia sẻ trong pthread

Các thread trong cùng process chia sẻ heap và biến global, nên nếu nhiều thread cùng sửa một dữ liệu thì phải đồng bộ.

Ví dụ lỗi data race, lưu thành `race.cpp`:

```cpp
#include <iostream>
#include <pthread.h>

int counter = 0;

void* increment(void* arg) {
    for (int i = 0; i < 100000; ++i) {
        ++counter;
    }

    return nullptr;
}

int main() {
    pthread_t t1;
    pthread_t t2;

    pthread_create(&t1, nullptr, increment, nullptr);
    pthread_create(&t2, nullptr, increment, nullptr);

    pthread_join(t1, nullptr);
    pthread_join(t2, nullptr);

    std::cout << "counter = " << counter << '\n';
}
```

Kết quả kỳ vọng là `200000`, nhưng `++counter` không phải thao tác an toàn giữa nhiều thread. Chạy thật 5 lần:

```bash
for run in 1 2 3 4 5; do ./race; done
# -> counter = 114690
# -> counter = 115071
# -> counter = 101356
# -> counter = 126527
# -> counter = 125232
```

Vì sao mất, khác gì giữa data race và race condition, và cách bắt bằng ThreadSanitizer: xem mục 6.1 của [thread.md](../thread.md).

## 15. Đồng bộ bằng `pthread_mutex_t`

Để bảo vệ dữ liệu chung, pthread cung cấp mutex.

Mutex là khóa dùng để đảm bảo tại một thời điểm chỉ có một thread đi vào critical section.

Khai báo mutex:

```cpp
pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
```

Thread gọi `pthread_mutex_lock(&mutex)` trước khi đụng vào dữ liệu chung, và `pthread_mutex_unlock(&mutex)` ngay khi xong. Ví dụ sửa data race ở mục 14:

```cpp
#include <iostream>
#include <pthread.h>

int counter = 0;
pthread_mutex_t counterMutex = PTHREAD_MUTEX_INITIALIZER;

void* increment(void* arg) {
    for (int i = 0; i < 100000; ++i) {
        pthread_mutex_lock(&counterMutex);
        ++counter;
        pthread_mutex_unlock(&counterMutex);
    }

    return nullptr;
}

int main() {
    pthread_t t1;
    pthread_t t2;

    pthread_create(&t1, nullptr, increment, nullptr);
    pthread_create(&t2, nullptr, increment, nullptr);

    pthread_join(t1, nullptr);
    pthread_join(t2, nullptr);

    std::cout << "counter = " << counter << '\n';

    pthread_mutex_destroy(&counterMutex);
}
```

Lưu thành `mutex.cpp` rồi chạy:

```bash
g++ -std=c++17 -pthread mutex.cpp -o mutex && ./mutex
# -> counter = 200000
```

Sau khi dùng xong mutex, nên gọi `pthread_mutex_destroy()`. Với mutex global khởi tạo bằng `PTHREAD_MUTEX_INITIALIZER`, chương trình nhỏ kết thúc mà không destroy thường không gây lỗi thực tế, nhưng thói quen tốt là hủy tài nguyên khi không cần nữa.

## 16. Khởi tạo và hủy mutex động

Ngoài `PTHREAD_MUTEX_INITIALIZER`, có thể khởi tạo mutex lúc chạy bằng `pthread_mutex_init(&mutex, attr)`, dùng nó, rồi hủy bằng `pthread_mutex_destroy(&mutex)`. Tham số thứ hai là thuộc tính mutex; truyền `nullptr` là dùng thuộc tính mặc định, kết quả tương đương `PTHREAD_MUTEX_INITIALIZER`.

Từ bản POSIX 2013 (POSIX.1-2008 TC1), `PTHREAD_MUTEX_INITIALIZER` dùng được cho mọi mutex có thuộc tính mặc định, kể cả mutex nằm trong struct trên stack hay trong object tạo bằng `new`, ví dụ `SharedData data{0, PTHREAD_MUTEX_INITIALIZER};`. Trong code portable, `pthread_mutex_init()` thật sự cần ở ba trường hợp:

- Mutex cần thuộc tính khác mặc định (recursive, error-checking, robust, dùng chung giữa các process), đặt qua `pthread_mutexattr_t`.
- Vùng nhớ không viết initializer được, ví dụ cấp phát bằng `malloc`.
- Khởi tạo lại một mutex đã destroy.

Ví dụ dùng `pthread_mutex_init()` cho mutex trong struct:

```cpp
#include <iostream>
#include <pthread.h>

struct SharedData {
    int counter;
    pthread_mutex_t mutex;
};

void* increment(void* arg) {
    SharedData* data = static_cast<SharedData*>(arg);

    pthread_mutex_lock(&data->mutex);
    ++data->counter;
    pthread_mutex_unlock(&data->mutex);

    return nullptr;
}

int main() {
    SharedData data{};
    pthread_mutex_init(&data.mutex, nullptr);

    pthread_t t1;
    pthread_t t2;

    pthread_create(&t1, nullptr, increment, &data);
    pthread_create(&t2, nullptr, increment, &data);

    pthread_join(t1, nullptr);
    pthread_join(t2, nullptr);

    std::cout << "counter = " << data.counter << '\n';

    pthread_mutex_destroy(&data.mutex);
}
```

Chạy thật in `counter = 2`. Chỉ được destroy một mutex khi không thread nào còn giữ hay đang chờ nó.

## 17. `pthread_exit`

Thread có thể kết thúc bằng cách return từ hàm thread:

```cpp
void* worker(void* arg) {
    return nullptr;
}
```

Hoặc gọi `pthread_exit()`:

```cpp
#include <pthread.h>

void* worker(void* arg) {
    pthread_exit(nullptr);
}
```

`pthread_exit()` kết thúc thread hiện tại, không nhất thiết kết thúc toàn bộ process.

Điểm thú vị: nếu main thread gọi `pthread_exit(nullptr)` thay vì `return 0`, process tiếp tục sống cho đến khi các thread khác kết thúc.

Ví dụ, lưu thành `pexit.cpp`:

```cpp
#include <iostream>
#include <pthread.h>
#include <unistd.h>

void* worker(void* arg) {
    sleep(1);
    std::cout << "Worker still runs after main thread exits\n";
    return nullptr;
}

int main() {
    pthread_t thread;
    pthread_create(&thread, nullptr, worker, nullptr);

    pthread_exit(nullptr);
}
```

Chạy thật, và nhìn trạng thái của main thread trong lúc worker còn ngủ:

```bash
./pexit & sleep 0.3; awk '/^State/{print $2, $3}' /proc/$!/task/$!/status; wait $!; echo "exit status: $?"
# -> Z (zombie)
# -> Worker still runs after main thread exits
# -> exit status: 0
```

Nếu `main()` dùng `return 0`, process kết thúc và worker thread cũng bị kết thúc theo (mục 4 của [thread.md](../thread.md)). Nếu main thread gọi `pthread_exit()`, chỉ main thread kết thúc và nằm ở trạng thái zombie; process vẫn sống vì worker thread đang chạy, và chỉ thoát (với exit status `0`) khi thread cuối cùng kết thúc.

## 18. Sai lầm thường gặp

- **Quên `pthread_join()` hoặc `pthread_detach()`.** Thread joinable đã kết thúc vẫn giữ stack và khối quản lý cho tới khi được join; tạo nhiều thread mà không join hay detach là rò rỉ tài nguyên (resource leak) (mục 12).
- **Join hai lần, hoặc join một thread đã detach.** POSIX coi đó là undefined behavior (mục 8).
- **Kiểm tra lỗi `pthread_*` bằng `-1` và `errno`.** Các hàm này trả mã lỗi trực tiếp (mục 6).
- **Coi `pthread_t` là số nguyên hay là TID.** So sánh bằng `pthread_equal()`; TID thì lấy bằng `gettid()` (mục 7).
- **Truyền địa chỉ biến cục bộ cho thread sống lâu hơn biến đó.** Con trỏ treo (mục 10).
- **Trả về địa chỉ biến cục bộ của thread.** GCC 11 thay hẳn bằng null pointer (mục 11).
- **Truyền chung `&i` của vòng lặp cho mọi thread.** Đo thật không lần nào ra đúng id `0 1 2 3` (mục 13).
- **Không bảo vệ dữ liệu dùng chung.** Nếu nhiều thread cùng ghi vào biến global, object trên heap hoặc container như `std::vector`, cần mutex hoặc cơ chế đồng bộ phù hợp (mục 14, 15).
- **Quên unlock mutex.** Thread lock mutex rồi return sớm mà không unlock thì các thread khác kẹt mãi. Trong C++, nếu có thể, nên dùng RAII (`std::lock_guard`) để tránh quên; nhưng khi học pthread thuần, cần hiểu rõ cặp `pthread_mutex_lock()` và `pthread_mutex_unlock()` (mục 15).
- **Nghĩ `-lpthread` và `-pthread` là một.** `-pthread` còn định nghĩa `_REENTRANT`; trên glibc từ 2.34 thì `-lpthread` gần như không còn tác dụng gì (mục 5).
- **Nghĩ thread detached vẫn chạy tiếp sau khi `main()` return.** Return là cả process kết thúc; muốn chỉ main thread thoát thì dùng `pthread_exit()` (mục 17).

## 19. Tóm tắt nhanh (cheat sheet)

- **pthread = API C chuẩn POSIX (POSIX.1c, 1995)** để tạo và quản lý thread. NPTL là implementation của glibc; `std::thread` trên Linux dựng trên nó.
- **Tạo**: `pthread_create(&t, attr, fn, arg)`, với hàm thread dạng `void* fn(void*)`. Trả `0` hoặc mã lỗi, không dùng `errno`.
- **Bên dưới Linux**: NPTL gọi `clone3()` với `CLONE_VM`, `CLONE_FILES`, `CLONE_SIGHAND`, `CLONE_THREAD`...
- **`pthread_t`** là handle không nên đoán kiểu; trên Linux/glibc nó là địa chỉ khối quản lý thread, không phải TID. So sánh bằng `pthread_equal()`.
- **Kết thúc**: return từ hàm thread hoặc gọi `pthread_exit()`. Mỗi thread phải được `pthread_join()` hoặc `pthread_detach()` đúng một lần.
- **Dữ liệu vào ra qua `void*`**: ép kiểu đúng, bảo đảm lifetime, không trả địa chỉ biến cục bộ; dữ liệu cấp phát thì phải rõ ai giải phóng.
- **Mỗi thread một vùng dữ liệu riêng**, đừng truyền chung `&i`.
- **Dữ liệu chung có ghi** thì khóa bằng `pthread_mutex_lock()`/`pthread_mutex_unlock()`. Khởi tạo bằng `PTHREAD_MUTEX_INITIALIZER` (đủ cho mọi mutex thuộc tính mặc định) hoặc `pthread_mutex_init()` (khi cần thuộc tính khác), hủy bằng `pthread_mutex_destroy()`.
- **Compile với `-pthread`**. Trên glibc từ 2.34 không bắt buộc để link, nhưng vẫn nên dùng.
- **`main()` return** là cả process kết thúc; **`pthread_exit()` trong `main()`** chỉ kết thúc main thread.

Một câu tóm gọn:

> pthread là tầng API thấp để tạo thread trực tiếp; nó mạnh và rõ cơ chế, nhưng lập trình viên phải tự quản lý vòng đời thread, dữ liệu truyền vào và đồng bộ bộ nhớ dùng chung.

## 20. Nguồn tham khảo

- Linux man-pages: [`pthreads(7)`](https://man7.org/linux/man-pages/man7/pthreads.7.html): tổng quan pthread trên Linux, thuộc tính nào dùng chung hay riêng, NPTL so với LinuxThreads.
- Linux man-pages: [`pthread_create(3)`](https://man7.org/linux/man-pages/man3/pthread_create.3.html), [`pthread_join(3)`](https://man7.org/linux/man-pages/man3/pthread_join.3.html), [`pthread_detach(3)`](https://man7.org/linux/man-pages/man3/pthread_detach.3.html), [`pthread_exit(3)`](https://man7.org/linux/man-pages/man3/pthread_exit.3.html), [`pthread_self(3)`](https://man7.org/linux/man-pages/man3/pthread_self.3.html), [`pthread_equal(3)`](https://man7.org/linux/man-pages/man3/pthread_equal.3.html).
- Linux man-pages: [`clone(2)`](https://man7.org/linux/man-pages/man2/clone.2.html): ý nghĩa từng flag `CLONE_*`.
- POSIX: [`<pthread.h>`](https://pubs.opengroup.org/onlinepubs/9699919799/basedefs/pthread.h.html): định nghĩa chuẩn của các kiểu và hàm pthread.
- Ulrich Drepper, Ingo Molnar: [*The Native POSIX Thread Library for Linux*](https://www.akkadia.org/drepper/nptl-design.pdf): thiết kế NPTL và vì sao nó thay LinuxThreads.
- glibc: [Release 2.34](https://sourceware.org/glibc/wiki/Release/2.34): libpthread được đưa vào libc.
