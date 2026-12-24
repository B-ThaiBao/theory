# Thread

> Note này đọc sau [process.md](../process/process.md): ở đó process là cái "hộp" chứa tài nguyên, ở đây là những dòng lệnh chạy bên trong cái hộp đó. Điều đáng ngạc nhiên nhất: một chương trình có data race có thể in kết quả đúng ở mọi lần chạy khi build `-O2`, mà code vẫn sai (mục 6.1).
>
> Mọi số đo trong note là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), `ulimit -s` = 8192.

## 1. Ý chính cần nắm

**Thread** là một luồng thực thi (thread of execution) bên trong process.

> Process là cái "hộp" chứa tài nguyên. Thread là dòng lệnh đang chạy bên trong cái hộp đó.

Ba điều quan trọng nhất:

- **Là gì**: một dòng lệnh đang chạy, có stack, thanh ghi (register) và TID riêng, nhưng dùng chung không gian địa chỉ (address space), heap, biến global và bảng file descriptor với các thread khác cùng process.
- **Để làm gì**: **chạy song song trên cùng dữ liệu**, không phải copy hay gửi dữ liệu qua IPC như giữa các process.
- **Vì sao phải cẩn thận**: dùng chung bộ nhớ nghĩa là mọi dữ liệu chung đều phải đồng bộ (synchronization). Truy cập không đồng bộ là data race, tức undefined behavior, và một thread lỗi bộ nhớ là cả process chết.

## 2. Định nghĩa

**Thread** là một luồng thực thi bên trong process.

Một process có thể có một hoặc nhiều thread. Các thread trong cùng process cùng chạy trên cùng một không gian bộ nhớ của process đó. Trên Linux, mỗi thread là một task riêng mà kernel lập lịch (scheduling) độc lập; mọi thread trong process có chung PID nhưng mỗi thread có TID riêng (chi tiết ở [lwp.md](lwp/lwp.md)).

Mỗi thread có riêng:

- Thread ID.
- Stack riêng.
- Program counter riêng.
- Tập thanh ghi riêng.
- Trạng thái chạy (thread state) riêng.
- Thread-local storage: biến khai báo `thread_local`, và cả `errno`.
- Signal mask riêng.

Nhưng các thread trong cùng process thường chia sẻ:

- PID.
- Code segment.
- Data segment.
- Heap.
- Biến global.
- File descriptor hoặc handle.
- Cách xử lý signal (signal handler).
- Thư mục làm việc hiện tại.

Mô hình đơn giản:

```mermaid
flowchart TB
    subgraph P["Process P: một không gian địa chỉ"]
        S["Dùng chung: code, data, BSS, heap, bảng fd"]
        T1["Thread 1: stack, thanh ghi, TLS"]
        T2["Thread 2: stack, thanh ghi, TLS"]
        T3["Thread 3: stack, thanh ghi, TLS"]
    end
    T1 --> S
    T2 --> S
    T3 --> S
```

Điểm quan trọng nhất: **thread không có bộ nhớ riêng hoàn toàn như process**. Thread chỉ có một số phần riêng, còn phần lớn bộ nhớ cấp process được chia sẻ.

> Chữ "riêng" ở đây là riêng theo cách dùng, không phải được bảo vệ. Stack của thread 1 vẫn nằm trong cùng không gian địa chỉ, nên thread 2 có con trỏ tới đó thì vẫn đọc ghi được. Lỗi dangling reference ở mục 6.2 sinh ra từ chính chỗ này.

Quyền hạn (credentials) là chỗ dễ nhầm. POSIX coi user và group là thuộc tính của process, nhưng Linux kernel lưu chúng theo từng thread: mỗi task có bộ credential riêng. glibc che chỗ này: khi gọi `setuid()`, nó báo cho mọi thread trong process cùng đổi theo. Capability thì không được che: `capset()` chỉ đổi thread gọi nó. Chi tiết ở mục 4.1 của [capabilities.md](../../os/linux/capabilities/capabilities.md), dẫn theo `capabilities(7)` và mã kernel.

## 3. So sánh với process

Process được trình bày riêng ở [process.md](../process/process.md). Đặt cạnh nhau:

| Tiêu chí | Process | Thread |
|---|---|---|
| Cấp độ | Cấp chương trình đang chạy | Cấp luồng thực thi trong process |
| Ai quản lý | Kernel quản lý như một thực thể độc lập, có PID riêng | Kernel cũng lập lịch từng thread, nhưng thread thuộc về một process và dùng chung PID của process đó |
| Tạo bằng gì | Linux: `fork()` rồi `execve()`, hoặc `posix_spawn()`. Windows: `CreateProcess()` | `std::thread` hoặc `pthread_create()`, bên dưới Linux là `clone3()`/`clone()`. Windows: `CreateThread()` |
| Bộ nhớ | Có không gian địa chỉ riêng | Chia sẻ không gian địa chỉ của process |
| Heap | Riêng theo process | Dùng chung heap của process |
| Stack | Mỗi thread bên trong process có stack riêng | Mỗi thread có stack riêng, nhưng thread khác vẫn với tới được bằng con trỏ |
| Biến global | Riêng giữa các process | Chia sẻ giữa các thread trong cùng process |
| Chi phí tạo | Nặng hơn: cần page table và cấu trúc quản lý riêng | Nhẹ hơn: một task mới cộng một vùng stack |
| Chuyển ngữ cảnh (context switch) | Phải đổi sang không gian địa chỉ khác | Giữa hai thread cùng process thì không phải đổi không gian địa chỉ |
| Trao đổi dữ liệu | Phải qua IPC: pipe, socket, shared memory | Đọc ghi thẳng biến chung, nhưng phải đồng bộ |
| Khi một bên lỗi bộ nhớ (segfault) | Chỉ process đó chết | Cả process chết, kéo theo mọi thread |
| Ảnh hưởng khi sửa dữ liệu chung | Không ảnh hưởng process khác nếu không dùng cơ chế chia sẻ | Dễ ảnh hưởng thread khác vì dùng chung bộ nhớ |

## 4. Khởi tạo thread

Thread được tạo bên trong một process đang tồn tại. Khi tạo thread mới, hệ điều hành hoặc runtime không cần tạo một không gian địa chỉ mới như process.

Luồng khởi tạo `std::thread` trên Linux với glibc:

| Bước | Ai làm | Việc |
|---:|---|---|
| 1 | Code của bạn | Tạo `std::thread t(worker)`. Bên dưới là `pthread_create()`. |
| 2 | glibc | `mmap` một vùng nhớ làm stack cho thread mới, mặc định 8 MiB (theo `ulimit -s`), cộng một guard page 4 KiB ở đáy để tràn stack (stack overflow) thì segfault ngay thay vì đè lên vùng nhớ khác. Thông tin quản lý thread của glibc và TLS cũng đặt trong vùng này. |
| 3 | glibc gọi kernel | `clone3()` (hoặc `clone()`) với các flag `CLONE_VM`, `CLONE_FILES`, `CLONE_SIGHAND`, `CLONE_THREAD`... Kernel tạo một task mới dùng chung không gian địa chỉ, bảng fd và signal handler với process. |
| 4 | Kernel | Đưa task mới vào hàng đợi chạy (run queue). |
| 5 | Thread mới | Chạy hàm trung gian `start_thread` của glibc, hàm này gọi `worker()`. Khi `worker()` return thì thread kết thúc. |

Kích thước stack và guard page ở bước 2 là số đo thật, ở mục 6 của [virtual_memory.md](../../memory/virtual_memory/virtual_memory.md).

So với process: kernel không phải dựng page table mới, cũng không có copy-on-write nào (mục 3.1 của [process.md](../process/process.md)). Đó là lý do tạo thread nhẹ hơn.

Ví dụ C++ dùng `std::thread`:

```cpp
#include <iostream>
#include <thread>

void worker() {
    std::cout << "Worker thread is running\n";
}

int main() {
    std::thread thread(worker);
    thread.join();

    return 0;
}
```

Trong ví dụ này:

- `main()` chạy trên main thread.
- `std::thread thread(worker)` tạo thêm một thread mới.
- Thread mới bắt đầu chạy từ hàm `worker()`.
- `thread.join()` làm main thread chờ worker thread kết thúc.

Hai quy tắc về vòng đời cần nhớ:

- Nếu đối tượng `std::thread` bị hủy khi vẫn còn joinable (chưa `join()`, chưa `detach()`), chương trình gọi `std::terminate()`. Từ C++20 có `std::jthread`, tự `join()` trong destructor.
- Khi `main()` return, hoặc bất kỳ thread nào gọi `exit()`, **cả process** kết thúc. Các thread còn lại, kể cả thread đã `detach()`, bị dừng giữa chừng chứ không được chạy nốt.

Điểm cần nhớ: tạo thread nhẹ hơn tạo process vì thread không cần không gian địa chỉ riêng. Nhưng thread không miễn phí: mỗi thread vẫn là một task trong kernel và giữ một vùng stack ảo 8 MiB. RAM thật chỉ bị tốn cho phần stack đã dùng tới.

## 5. Bộ nhớ của thread

Thread nằm trong process, nên nó không có một không gian địa chỉ riêng hoàn toàn.

Các thread trong cùng process chia sẻ code segment, data segment, BSS segment, heap và bảng file descriptor hoặc handle (danh sách ở mục 2). Mỗi thread có stack riêng, nằm ở các vị trí khác nhau trong cùng một không gian địa chỉ. Đo trên máy này (mục 2.3 của [virtual_memory.md](../../memory/virtual_memory/virtual_memory.md)): chỉ stack của main thread nằm ở vùng `[stack]`; stack của thread khác là một vùng ẩn danh (anonymous mapping) 8 MiB trong vùng mmap.

Ví dụ:

```cpp
#include <iostream>
#include <thread>

int globalCounter = 0;

void worker(int id) {
    int localValue = id;
    ++globalCounter;

    std::cout << "localValue = " << localValue << '\n';
}

int main() {
    std::thread t1(worker, 1);
    std::thread t2(worker, 2);

    t1.join();
    t2.join();
}
```

Trong ví dụ này:

- `globalCounter` là biến global, được chia sẻ giữa `t1` và `t2`.
- `localValue` là biến cục bộ trong hàm `worker`, nằm trên stack riêng của từng thread.
- Mỗi thread có một `localValue` riêng.
- Hai thread cùng sửa `globalCounter` mà không đồng bộ. Đó là **data race**, và theo chuẩn C++ thì data race là undefined behavior (mục 6.1).

## 6. Vấn đề bộ nhớ khi dùng thread

Vì các thread trong cùng process chia sẻ heap và biến global, vấn đề bộ nhớ của thread thường nguy hiểm hơn của process.

### 6.1. Data race và race condition

Hai khái niệm hay bị dùng lẫn:

- **Data race**: hai thread cùng truy cập một vùng nhớ, ít nhất một bên ghi, và không có đồng bộ (mutex, atomic) xếp thứ tự giữa hai lần truy cập đó. Theo chuẩn C++, data race là **undefined behavior**: không chỉ cho ra kết quả sai, compiler còn được phép tối ưu như thể race không tồn tại.
- **Race condition**: kết quả phụ thuộc vào thứ tự chạy không xác định. Đây là lỗi logic, có thể xảy ra cả khi mọi truy cập đều đã dùng mutex hay atomic, ví dụ kiểm tra một điều kiện rồi mới hành động ở hai bước tách rời ("check-then-act").

Ví dụ lỗi:

```cpp
#include <iostream>
#include <thread>

int counter = 0;

void increment() {
    for (int i = 0; i < 1000000; ++i)
        ++counter;
}

int main() {
    std::thread t1(increment);
    std::thread t2(increment);

    t1.join();
    t2.join();

    std::cout << counter << '\n';
}
```

Mỗi thread tăng một triệu lần nên kết quả đúng phải là `2000000`. Lưu đoạn trên thành `race.cpp` rồi chạy thật trên máy này:

```bash
g++ -std=c++17 -O0 -pthread race.cpp -o race && ./race && ./race && ./race
# -> 1093085
# -> 1125962
# -> 1130614
```

Nếu mỗi thread chỉ tăng một lần thì 200 lần chạy đều ra `2`: lỗi vẫn ở đó nhưng cửa sổ quá hẹp để thấy. Vì vậy ví dụ dùng vòng lặp.

`++counter` trên `int` là thao tác đọc, sửa, ghi (read-modify-write) và không nguyên tử (atomic). Nó có thể được hiểu thành ba bước, và hai thread xen kẽ nhau sẽ làm mất một lần tăng:

| Thời điểm | Thread 1 | Thread 2 | Giá trị `counter` trong bộ nhớ |
|---:|---|---|---:|
| 1 | Đọc `counter` (0) vào thanh ghi | | 0 |
| 2 | | Đọc `counter` (0) vào thanh ghi | 0 |
| 3 | Tăng thanh ghi lên 1, ghi về | | 1 |
| 4 | | Tăng thanh ghi lên 1, ghi về | 1 |

Hai lần tăng nhưng `counter` chỉ lên 1: mất một lần cập nhật (lost update).

Build với `-O2` thì ví dụ trên lại in đúng `2000000` ở cả 5 lần chạy, vì compiler gộp cả vòng lặp thành một lần cộng nên cửa sổ xen kẽ gần như biến mất. Code vẫn sai y nguyên.

> Data race không lộ ra không có nghĩa là không có. Chạy ra đúng không chứng minh code đúng; công cụ bắt nó là ThreadSanitizer.

Output dưới đây đã rút gọn:

```bash
g++ -std=c++17 -g -O1 -fsanitize=thread -pthread race.cpp -o race_tsan
# GCC 11 on kernel 6.8 aborts with "unexpected memory mapping" under full ASLR,
# so disable ASLR for this one run
setarch "$(uname -m)" -R ./race_tsan
# -> WARNING: ThreadSanitizer: data race (pid=...)
# -> SUMMARY: ThreadSanitizer: data race .../race.cpp:7 in increment()
```

Sửa bằng `std::mutex`:

```cpp
#include <iostream>
#include <mutex>
#include <thread>

int counter = 0;
std::mutex counterMutex;

void increment() {
    for (int i = 0; i < 1000000; ++i) {
        std::lock_guard<std::mutex> lock(counterMutex);
        ++counter;
    }
}

int main() {
    std::thread t1(increment);
    std::thread t2(increment);

    t1.join();
    t2.join();

    std::cout << counter << '\n';
}
```

Với một biến đếm đơn giản như vậy, `std::atomic` gọn hơn mutex. Chỉ cần đổi khai báo, phần còn lại giữ nguyên:

```cpp
#include <atomic>

std::atomic<int> counter{0};

void increment() {
    for (int i = 0; i < 1000000; ++i)
        ++counter; // one atomic read-modify-write
}
```

Cả hai cách đều in `2000000` khi chạy trên máy này.

### 6.2. Dangling reference khi truyền dữ liệu cho thread

Một lỗi bộ nhớ phổ biến là truyền reference tới biến cục bộ cho thread, nhưng biến đó hết lifetime trước khi thread dùng xong.

Ví dụ nguy hiểm:

```cpp
#include <thread>

void useValue(int& value) {
    ++value;
}

void startThread() {
    int localValue = 10;
    std::thread thread(useValue, std::ref(localValue));
    thread.detach();
}
```

Sau khi `startThread()` kết thúc, `localValue` bị hủy. Thread đã `detach()` vẫn có thể tiếp tục chạy và truy cập vào reference không còn hợp lệ.

Cách an toàn hơn là đảm bảo thread kết thúc trước khi biến cục bộ bị hủy:

```cpp
#include <thread>

void useValue(int& value) {
    ++value;
}

void startThread() {
    int localValue = 10;
    std::thread thread(useValue, std::ref(localValue));
    thread.join();
}
```

Nếu thread không cần sửa biến của người gọi, cách đơn giản hơn nữa là truyền theo giá trị: đổi tham số thành `int value` và bỏ `std::ref`. Thread nhận bản copy của riêng nó và không còn phụ thuộc vào lifetime của biến gốc.

### 6.3. Heap dùng chung

Heap dùng chung cần được bảo vệ khi có thread ghi. Nếu nhiều thread cùng truy cập một object trên heap mà không thread nào ghi, đọc đồng thời là an toàn. Chỉ cần ít nhất một thread ghi là phải đồng bộ.

Ví dụ:

```cpp
#include <memory>
#include <thread>
#include <vector>

int main() {
    auto numbers = std::make_shared<std::vector<int>>();

    std::thread t1([numbers]() {
        numbers->push_back(1);
    });

    std::thread t2([numbers]() {
        numbers->push_back(2);
    });

    t1.join();
    t2.join();
}
```

Hai thread cùng gọi `push_back()` trên cùng một `std::vector` mà không khóa là không an toàn: `push_back()` có thể cấp phát lại mảng bên trong đúng lúc thread kia đang ghi vào mảng cũ. Cũng đừng nhầm `std::shared_ptr` là thread-safe: nó chỉ làm bộ đếm tham chiếu (reference count) an toàn giữa các thread, không bảo vệ object mà nó trỏ tới.

Một cách sửa cơ bản:

```cpp
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

int main() {
    auto numbers = std::make_shared<std::vector<int>>();
    auto mutex = std::make_shared<std::mutex>();

    std::thread t1([numbers, mutex]() {
        std::lock_guard<std::mutex> lock(*mutex);
        numbers->push_back(1);
    });

    std::thread t2([numbers, mutex]() {
        std::lock_guard<std::mutex> lock(*mutex);
        numbers->push_back(2);
    });

    t1.join();
    t2.join();
}
```

## 7. Sai lầm thường gặp

- **Nghĩ thread có bộ nhớ riêng như process.** Chỉ stack, thanh ghi và TLS là riêng, và stack "riêng" đó cũng không được bảo vệ khỏi thread khác (mục 2).
- **Nghĩ quyền hạn luôn là thuộc tính chung của cả process.** Linux kernel lưu credential theo từng thread; glibc đồng bộ `setuid()` cho mọi thread nhưng không đồng bộ `capset()` (mục 2).
- **Nghĩ stack của mọi thread nằm ở `[stack]`.** Chỉ main thread; thread khác là vùng ẩn danh 8 MiB trong vùng mmap (mục 5).
- **Nghĩ thread đã `detach()` chạy tiếp được sau khi `main()` return.** `main()` return là cả process kết thúc (mục 4).
- **Thấy `-O2` in đúng `2000000` rồi kết luận code đúng.** Data race là undefined behavior; bắt nó bằng ThreadSanitizer (mục 6.1).
- **Dùng lẫn data race và race condition.** Data race là truy cập không đồng bộ; race condition là lỗi logic phụ thuộc thứ tự chạy, có thể xảy ra cả khi đã dùng mutex hay atomic (mục 6.1).
- **`detach()` thread rồi để nó giữ reference tới biến cục bộ.** Biến hết lifetime trước khi thread dùng xong (mục 6.2).
- **Tin `std::shared_ptr` là thread-safe.** Chỉ bộ đếm tham chiếu an toàn; object bên trong vẫn cần mutex (mục 6.3).

## 8. Tóm tắt nhanh (cheat sheet)

- **Thread = luồng thực thi bên trong process**, dùng chung không gian địa chỉ của process đó.
- **Riêng từng thread**: stack, thanh ghi, program counter, TID, TLS (`errno`), signal mask. **Dùng chung**: code, data, BSS, heap, bảng fd, signal handler, thư mục làm việc, PID.
- **Credential trên Linux lưu theo từng thread**: glibc đồng bộ `setuid()` cho mọi thread, không đồng bộ `capset()`.
- **Tạo thread**: glibc `mmap` stack 8 MiB (theo `ulimit -s`) cộng guard page 4 KiB, rồi gọi `clone3()`. Rẻ hơn tạo process nhưng không miễn phí.
- **Stack của main thread ở `[stack]`; stack của thread khác là vùng ẩn danh trong vùng mmap.**
- **`main()` return là cả process kết thúc**, kể cả thread đã `detach()`. `std::thread` còn joinable mà bị hủy thì gọi `std::terminate()`.
- **Một thread segfault là cả process chết**, khác với process, nơi lỗi chỉ giết process đó.
- **Data race = undefined behavior.** `-O2` in đúng không chứng minh gì; bắt bằng ThreadSanitizer (trên máy này cần `setarch -R`).
- **Sửa data race**: mutex, hoặc `std::atomic` cho biến đếm đơn giản.
- **`std::shared_ptr` chỉ bảo vệ bộ đếm tham chiếu**, không bảo vệ object.

Một câu tóm gọn:

> Process tách bộ nhớ ra riêng; thread chạy chung trong bộ nhớ của process. Vì vậy process nặng hơn nhưng tách biệt hơn, còn thread nhẹ hơn nhưng phải cẩn thận hơn với dữ liệu dùng chung.

## 9. Nguồn tham khảo

- Linux man-pages: [`clone(2)`](https://man7.org/linux/man-pages/man2/clone.2.html): các flag quyết định task mới dùng chung gì với task tạo ra nó.
- Linux man-pages: [`pthread_create(3)`](https://man7.org/linux/man-pages/man3/pthread_create.3.html): kích thước stack mặc định của thread lấy theo `RLIMIT_STACK`.
- Linux man-pages: [`capabilities(7)`](https://man7.org/linux/man-pages/man7/capabilities.7.html): capability là thuộc tính theo từng thread.
- cppreference: [Multi-threaded executions and data races](https://en.cppreference.com/w/cpp/language/multithread): định nghĩa data race và vì sao nó là undefined behavior.
- cppreference: [`std::thread::~thread`](https://en.cppreference.com/w/cpp/thread/thread/~thread), [`std::jthread`](https://en.cppreference.com/w/cpp/thread/jthread).
