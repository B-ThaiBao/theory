# SPSC ring buffer (single producer, single consumer)

> Note này đọc sau [ring-buffer.md](../../ring-buffer.md), nhất là mục 2.3 (chỉ số chạy tự do), 2.4 (sức chứa lũy thừa của 2) và 5.1 (một producer, một consumer). Mục 3 cần quan hệ happens-before ở [memory-order.md mục 3.2](../../../../memory-order/memory-order.md), cùng hai note [release.md](../../../../memory-order/types/release/release.md) và [acquire.md](../../../../memory-order/types/acquire/acquire.md). Mục 3.2 cần thêm [atomic.md mục 2.2](../../../../atomic/atomic.md). Mục 4 và 5 so số đo với [mesi.md mục 8.3](../../../../../memory/cache/coherence/mesi/mesi.md), và đọc bộ đếm PMU theo cách [mesi.md mục 5.2](../../../../../memory/cache/coherence/mesi/mesi.md) giải thích. Mục 7 cần phép thử store buffer ở [memory-order.md mục 2.2](../../../../memory-order/memory-order.md), fence ở mục 5 của note đó, futex word ở [mutex.md mục 3.1](../../../../mutex/mutex.md) và mẫu "ghi rồi đọc" ở [seq_cst.md mục 4 và 6](../../../../memory-order/types/seq_cst/seq_cst.md). Mục 8 cần [shared_memory.md mục 6.2 và 7.1](../../../../process/ipc/shared_memory/shared_memory.md). Note này đi từ một lớp ring dùng được tới các chi tiết làm nó đúng và nhanh. Đó là quyền sở hữu ô (ownership), memory order của từng lần đọc ghi, bản sao chỉ số (cached index), cách xếp biến vào cache line, đọc ghi theo lô (batching) và cách chờ khi ring rỗng hay đầy. Mục 8 là data pipe của Chromium, một ring SPSC giữa hai process.
>
> Điều đáng ngạc nhiên nhất: bản thân ring chỉ cần cặp release và acquire, nhưng cơ chế cho consumer ngủ khi ring rỗng thì không. Trước khi ngủ, consumer ghi cờ `waiting` rồi đọc `tail`, còn producer ghi `tail` rồi đọc `waiting`. Ở lab mục 7.1, consumer chờ bận ngẫu nhiên 0 tới 1000 ns trước mỗi lần pop. Khi đó, bản chỉ có release và acquire mất lần đánh thức (lost wakeup) ở 35645 trong 1000000 lượt khứ hồi (round trip). Ở những lượt đó, consumer chỉ dậy khi producer hết hạn chờ 1 ms. Fence `seq_cst` chỉ ở consumer vẫn để mất 2204 lần, chỉ ở producer mất 1170 lần. Fence ở cả hai bên thì không mất lần nào.
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc 2.35, GCC 11.4 với libstdc++ 11, binutils 2.38 (x86-64), Python 3.10, CPU Intel Core Ultra 7 165H với 22 CPU (P-core là CPU 0-11). Các lab đếm sự kiện PMU dùng perf 6.8.12 với bộ đếm của P-core (tên sự kiện có tiền tố `cpu_core/`), và in giá trị `perf_event_paranoid` (1) trong Output. Code ARM64 chỉ được compile, không chạy, bằng `aarch64-linux-gnu-g++` 11.4 trong một container Ubuntu 22.04. Mọi lab có hai bên đều ghim producer vào CPU 2 và consumer vào CPU 4, hai P-core khác nhau. Lab đo thời gian giữ một file khóa chung bằng `flock` để không chạy chồng lên nhau. Mỗi lab đo thời gian in điều kiện đo trong Output: máy cắm sạc hay chạy pin, governor `powersave`, EPP `balance_performance`, tải của máy, và CPU nào chung core với CPU được ghim. Kết luận về thời gian chỉ đúng cho các điều kiện đó. Lớp ring nằm ở [`code/spsc_ring.hpp`](code/spsc_ring.hpp). Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Để chạy lại một lab, tạo một thư mục riêng cho lab đó và chép thư mục `code/` của note vào, vì nhiều lab dùng chung tên file như `run.sh`, `sum.py` và `runs.txt`. Script nào chạy bằng `./` thì cần `chmod +x` trước.

## 1. Ý chính cần nắm

**Ring SPSC** (single producer, single consumer) là ring buffer cho đúng một thread producer và một thread consumer. Producer là thread duy nhất ghi `tail`, consumer là thread duy nhất ghi `head`. Không biến nào có hai thread ghi, nên hai bên chạy song song mà không cần lock hay phép đọc, sửa, ghi nguyên tử (read-modify-write) nào. Mỗi bên ghi chỉ số của mình bằng store `release` và đọc chỉ số của bên kia bằng load `acquire`.

> Mọi quy tắc của ring SPSC đều suy ra từ một ý: tại mỗi lúc, mỗi ô thuộc về đúng một thread, và một lần ghi chỉ số chuyển ô sang thread kia. Cặp release, acquire bảo đảm thread nhận ô thấy đủ những gì thread kia đã làm với ô đó. Bản sao chỉ số, cách xếp cache line và đọc ghi theo lô chỉ để giảm số lần hai core chuyển cache line cho nhau.

Ba điều quan trọng nhất:

- **Là gì**: một mảng `cap` ô với `cap` là lũy thừa của 2, hai chỉ số `uint32_t` chạy tự do (free-running index), và ở mỗi bên một bản sao chỉ số của bên kia (mục 2 và 4). Lab ở mục 2.3 chuyển tới 100000000 phần tử qua lớp ring trong mỗi lần chạy. Không lần chạy nào mất, lặp hay đảo thứ tự phần tử nào, và bản build ThreadSanitizer không có cảnh báo nào. Một bản chép của lớp với chỉ số bắt đầu ở $2^{32} - 600$ cũng chuyển đúng 1000000 phần tử qua mốc tràn.
- **Để làm gì**: chuyển dữ liệu giữa hai thread, hay giữa hai process qua shared memory, mà không cần lock. Ví dụ là hàng submission giữa process và kernel của io_uring (mục 7.1), hay body của HTTP response từ network process tới renderer của Chromium (mục 8). Công bố chỉ số một lần cho mỗi lô 256 phần tử thì giá ở lab mục 6 giảm từ 4.65 ns xuống 1.18 ns mỗi phần tử, so với push và pop từng phần tử.
- **Vì sao chỉ cần release và acquire**: mỗi lần ghi chỉ số chuyển ô theo một chiều, nên bên nhận chỉ cần thấy những gì bên gửi đã làm trước lần ghi đó (mục 3.1). Bỏ một release hay acquire nào thì ThreadSanitizer báo race ở 10 trên 10 lần chạy, dù trên x86-64 mọi phần tử vẫn qua đúng (mục 3.3). Riêng cơ chế ngủ và đánh thức cần thêm fence `seq_cst` (mục 7.1).

## 2. Cài đặt

### 2.1. Quyền sở hữu ô

Ring SPSC dùng chỉ số chạy tự do như [ring-buffer.md mục 2.3](../../ring-buffer.md). `tail` và `head` là hai số `uint32_t` chỉ tăng, ô của chỉ số `i` là `i & mask`, và số phần tử là `tail - head` tính theo modulo $2^{32}$. Tại mọi lúc, hai chỉ số thỏa:

$$
0 \le \texttt{tail} - \texttt{head} \le \texttt{cap}
$$

Bất biến này chia `cap` chỉ số liên tiếp thành hai khoảng liền nhau:

- **Consumer sở hữu các chỉ số trong `[head, tail)`.** Ô của chúng chứa phần tử producer đã ghi xong mà consumer chưa đọc. Chỉ consumer được đọc hay hủy phần tử ở đó.
- **Producer sở hữu các chỉ số trong `[tail, head + cap)`.** Ô của chúng trống. Chỉ producer được ghi vào đó.

Hai khoảng cộng lại đúng `cap` chỉ số liên tiếp, nên mỗi ô thuộc về đúng một bên. Hình dưới vẽ ring 8 ô với `head = 10` và `tail = 14`, cùng hai lần chuyển ô: một lần push và một lần pop.

<p align="center">
  <img src="images/ownership.svg" alt="Ring 8 ô với head bằng 10 và tail bằng 14. Consumer sở hữu chỉ số 10 tới 13, producer sở hữu chỉ số 14 tới 17. Push ghi ô 6 rồi ghi tail bằng 15. Pop đọc ô 2 rồi ghi head bằng 11, và ô 2 thành ô của chỉ số 18">
</p>

Mỗi bên chỉ dời ranh giới của chính mình, và lần ghi chỉ số chính là lần chuyển ô:

- **Push chuyển một ô từ producer sang consumer.** Producer dựng phần tử ở ô `tail & mask`, rồi ghi `tail + 1`. Trước lần ghi đó, ô vẫn là của producer. Sau lần ghi, chỉ số cũ nằm trong `[head, tail)`, nên ô là của consumer.
- **Pop chuyển một ô từ consumer về producer.** Consumer đọc và hủy phần tử ở ô `head & mask`, rồi ghi `head + 1`. Từ lúc đó, ô ấy là ô của chỉ số `h + cap`, với `h` là giá trị `head` cũ, tức chỉ số cuối trong khoảng của producer.

Quy tắc cho từng bên suy ra từ đây. Bên gửi phải làm xong mọi việc với ô trước khi ghi chỉ số chuyển ô đi. Bên nhận chỉ được đụng vào ô sau khi thấy lần ghi đó. Mục 3 viết hai điều này thành memory order.

Mỗi bên chỉ đọc được chỉ số của bên kia, và giá trị đọc được có thể đã cũ. Chỉ số chỉ tăng, nên giá trị cũ làm khoảng của mình trông nhỏ hơn thật. Producer đọc `head` cũ thì thấy ít ô trống hơn. Consumer đọc `tail` cũ thì thấy ít phần tử hơn. Vì vậy không bên nào đụng vào ô của bên kia chỉ vì đọc phải giá trị cũ. Comment của folly nói cùng ý: "a stale remoteIndexCache is always a safe (conservative) underestimate of the other side's true progress" ([`ProducerConsumerQueue.h`, dòng 81-88](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/ProducerConsumerQueue.h#L81-L88)). Mục 4 dựa vào tính chất này để giữ bản sao chỉ số.

### 2.2. Lớp ring hoàn chỉnh

Lớp `spsc_ring<T>` trong [`code/spsc_ring.hpp`](code/spsc_ring.hpp) là một ring SPSC dùng được, dài 126 dòng. Producer gọi ba hàm, consumer gọi bốn hàm:

<div align="center">

| Hàm | Bên gọi | Việc làm |
|:---|:---|:---|
| `try_emplace(args...)` | Producer | Dựng phần tử ở ô `tail` từ `args`, rồi tăng `tail`. Ring đầy thì trả `false` |
| `try_push(v)` | Producer | Gọi `try_emplace` để copy hay move `v` vào ô |
| `try_push_n(src, n)` | Producer | Copy tối đa `n` phần tử, công bố bằng một lần ghi `tail` |
| `front()` | Consumer | Trả con trỏ tới phần tử cũ nhất, hay `nullptr` khi ring rỗng |
| `pop()` | Consumer | Hủy phần tử cũ nhất, rồi tăng `head`. Chỉ gọi sau khi `front()` trả về một phần tử |
| `try_pop(out)` | Consumer | Gọi `front()`, move phần tử sang `out`, rồi gọi `pop()` |
| `try_pop_n(dst, n)` | Consumer | Move tối đa `n` phần tử ra, trả ô bằng một lần ghi `head` |

</div>

Push của producer ([dòng 41-51](code/spsc_ring.hpp#L41-L51)):

```cpp
template <typename... A>
bool try_emplace(A &&...a) {
    uint32_t t = tail_.load(std::memory_order_relaxed);
    if (t - head_copy_ == cap_) {
        head_copy_ = head_.load(std::memory_order_acquire);
        if (t - head_copy_ == cap_) return false;
    }
    new (&slots_[t & mask_]) T(std::forward<A>(a)...);
    tail_.store(t + 1, std::memory_order_release);
    return true;
}
```

Hàm làm bốn bước. Nó đọc `tail` của chính nó. Nó kiểm đầy bằng `head_copy_`, bản sao của `head` mà producer giữ riêng, và chỉ đọc `head` thật khi bản sao báo đầy (mục 4). Nó dựng phần tử ngay trong ô bằng placement new. Cuối cùng nó công bố ô bằng `tail_.store` với `release`. Ring đầy thì hàm trả `false` trước placement new, nên không dựng gì.

Phía consumer dùng phần tử ngay trong ô rồi mới trả ô ([dòng 68-82](code/spsc_ring.hpp#L68-L82)):

```cpp
T *front() {
    uint32_t h = head_.load(std::memory_order_relaxed);
    if (tail_copy_ == h) {
        tail_copy_ = tail_.load(std::memory_order_acquire);
        if (tail_copy_ == h) return nullptr;
    }
    return &slots_[h & mask_];
}

void pop() {
    uint32_t h = head_.load(std::memory_order_relaxed);
    slots_[h & mask_].~T();
    head_.store(h + 1, std::memory_order_release);
}
```

Giữa `front()` và `pop()`, ô vẫn là của consumer, vì `head` chưa đổi. Consumer xử lý phần tử tại chỗ mà không phải copy hay move nó ra. `SPSCQueue` của Erik Rigtorp có đúng cặp hàm này ([`SPSCQueue.h`, dòng 158-180](https://github.com/rigtorp/SPSCQueue/blob/v1.1/include/rigtorp/SPSCQueue.h#L158-L180)).

Những điểm còn lại của lớp:

- **Ô là bộ nhớ thô.** `alloc()` cấp phát `cap * sizeof(T)` byte, làm tròn lên bội của 64 và căn theo 64 byte, mà không dựng phần tử nào ([dòng 109-114](code/spsc_ring.hpp#L109-L114)). Phần tử chỉ tồn tại ở các chỉ số trong `[head, tail)`: push dựng nó, `pop()` hay `try_pop_n` hủy nó. Destructor của ring hủy các phần tử còn lại rồi mới trả bộ nhớ ([dòng 28-33](code/spsc_ring.hpp#L28-L33)). Vì vậy `T` không cần constructor mặc định, và ring rỗng không giữ đối tượng nào.
- **Copy và move trong lô không được ném exception.** `try_push_n` dựng nhiều phần tử rồi mới ghi `tail` một lần. Nếu lần copy thứ ba ném exception, hai phần tử đầu đã nằm trong ô mà `tail` chưa trỏ qua, nên không ai hủy chúng. `try_pop_n` gặp lỗi ngược lại: hai ô đầu đã bị hủy mà `head` chưa qua chúng, nên destructor của ring hủy chúng lần nữa. Vì vậy `try_push_n` đòi copy constructor `noexcept` ([dòng 58](code/spsc_ring.hpp#L58)), `try_pop_n` đòi move assignment `noexcept` ([dòng 95](code/spsc_ring.hpp#L95)), và cả hai được kiểm lúc compile bằng `static_assert`. Copy constructor của `std::string` không `noexcept`, vì nó có thể phải cấp phát bộ nhớ. Ở lab mục 2.3, chương trình gọi `try_push_n` trên `spsc_ring<std::string>` vì vậy dừng ở `static_assert`. Move assignment của `std::string` là `noexcept`, nên chương trình chỉ gọi `try_pop_n` vẫn build được.
- **Sức chứa là lũy thừa của 2.** Ô `i & mask` chỉ đúng qua mốc tràn $2^{32}$ khi `cap` là lũy thừa của 2 ([ring-buffer.md mục 2.3](../../ring-buffer.md)). Với sức chứa khác, constructor ném `std::invalid_argument` từ `alloc()` ([dòng 110-111](code/spsc_ring.hpp#L110-L111)).
- **Chỉ số phải lock-free.** [Dòng 20](code/spsc_ring.hpp#L20) dừng việc build nếu `std::atomic<uint32_t>::is_always_lock_free` là `false`. Chuẩn định nghĩa thành viên này là "true if the atomic type's operations are always lock-free" (N4861 [[atomics.types.operations]](https://timsong-cpp.github.io/cppwp/n4861/atomics.types.operations#4) đoạn 4). Với kiểu không lock-free, libatomic dùng lock ([atomic.md mục 3.4](../../../../atomic/atomic.md)), và ring không còn lock-free nữa.
- **Chỉ dùng giữa các thread của một process.** `alloc()` lấy mảng ô bằng `::operator new` ([dòng 113](code/spsc_ring.hpp#L113)), và ring giữ địa chỉ của mảng trong con trỏ `slots_` ([dòng 119](code/spsc_ring.hpp#L119)). Địa chỉ đó chỉ có nghĩa trong process đã cấp phát nó. Giữa hai process, mảng ô và hai chỉ số phải nằm trong vùng shared memory, ô được tìm bằng offset thay vì con trỏ ([shared_memory.md mục 4.3](../../../../process/ipc/shared_memory/shared_memory.md)), và atomic phải lock-free ([shared_memory.md mục 4.2](../../../../process/ipc/shared_memory/shared_memory.md)). Bản `shared` ở lab mục 8 giữ vùng byte và hai bộ đếm `std::atomic<uint64_t>` trong một vùng memfd mà hai process cùng map.
- **Không có hàm `size()`.** Số phần tử là `tail - head`, nhưng thread nào cũng chỉ đọc được một bản có thể đã cũ của chỉ số bên kia. folly vẫn có hàm này nhưng đặt tên là `sizeGuess()`. Comment của nó ghi: consumer gọi thì "may undercount but not overcount", producer gọi thì "may overcount but not undercount" ([`ProducerConsumerQueue.h`, dòng 173-184](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/ProducerConsumerQueue.h#L173-L184)). Lớp ở đây bỏ hẳn hàm đó.

### 2.3. Kiểm tra lớp ring

Chương trình dưới đây kiểm lớp ring theo ba phần. Phần a chạy một thread trên ring 4 ô, với kiểu `record` đếm mọi lần dựng (`made`) và mọi lần hủy (`gone`). Phần b cho producer trên CPU 2 chuyển các số 1, 2, ..., n cho consumer trên CPU 4 qua ring 1024 ô, lần lượt bằng ba cặp hàm: `try_push` với `try_pop`, `try_push_n` với `try_pop_n`, và `try_emplace` với `front`, `pop`. Consumer kiểm mỗi giá trị bằng đúng giá trị trước cộng 1. Mỗi cặp chạy 5 lần, với n = 100000000 cho hai cặp đầu và n = 1000000 cho cặp thứ ba. Phần c chạy lại phần b dưới ThreadSanitizer với n = 1000000 (cặp thứ ba 10000), và dùng `setarch -R` để tắt ASLR như ở [memory-order.md mục 3.2](../../../../memory-order/memory-order.md).

<details>
<summary>Code (stress.cpp)</summary>

```cpp
// Checks spsc_ring from code/spsc_ring.hpp. Part a, one thread: a record type
// that counts every construction and destruction goes through a ring of 4
// slots; a refused push constructs nothing and every object is destroyed
// once, by pop, by try_pop_n or by the ring's destructor. Part b, two
// threads (producer on CPU 2, consumer on CPU 4): 1..n through try_push and
// try_pop, 1..n through try_push_n and try_pop_n, then n/100 records through
// try_emplace and front/pop; the consumer checks every value. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread stress.cpp -o stress
//   ./stress a
//   ./stress b 100000000 1     (part b with n = 100000000, run number 1)
#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

#include "code/spsc_ring.hpp"

std::atomic<uint64_t> made{0}, gone{0};

std::string make_text(uint64_t seq) { return "log record number " + std::to_string(seq); }

struct record {
    uint64_t seq = 0;
    std::string text;

    record() noexcept { made.fetch_add(1, std::memory_order_relaxed); }
    explicit record(uint64_t s) : seq(s), text(make_text(s)) {
        made.fetch_add(1, std::memory_order_relaxed);
    }
    // try_push_n needs a noexcept copy: a failed allocation here ends the program.
    record(const record &o) noexcept : seq(o.seq), text(o.text) {
        made.fetch_add(1, std::memory_order_relaxed);
    }
    record(record &&o) noexcept : seq(o.seq), text(std::move(o.text)) {
        made.fetch_add(1, std::memory_order_relaxed);
    }
    record &operator=(record &&o) noexcept {
        seq = o.seq;
        text = std::move(o.text);
        return *this;
    }
    ~record() { gone.fetch_add(1, std::memory_order_relaxed); }
};

void show(const char *call) {
    uint64_t m = made.load(std::memory_order_relaxed), g = gone.load(std::memory_order_relaxed);
    std::printf("%-36s made=%2" PRIu64 " gone=%2" PRIu64 " live=%" PRIu64 "\n", call, m, g, m - g);
}

void part_a() {
    std::printf("spsc_ring<record> of capacity 4, live = made - gone\n");
    auto r = std::make_unique<spsc_ring<record>>(4);
    char call[64];
    for (uint64_t s = 1; s <= 5; ++s) {
        bool ok = r->try_emplace(s);
        std::snprintf(call, sizeof call, "try_emplace(%" PRIu64 ") -> %s", s, ok ? "true" : "false");
        show(call);
    }
    record *p = r->front();
    std::printf("front() -> seq=%" PRIu64 " text=\"%s\"\n", p->seq, p->text.c_str());
    r->pop();
    show("pop()");

    record batch[3] = {record(10), record(11), record(12)};
    show("record batch[3] = {10, 11, 12}");
    uint32_t pushed = r->try_push_n(batch, 3);
    std::snprintf(call, sizeof call, "try_push_n(batch, 3) -> %u", pushed);
    show(call);

    record out[2];
    show("record out[2]");
    uint32_t popped = r->try_pop_n(out, 2);
    std::snprintf(call, sizeof call, "try_pop_n(out, 2) -> %u, seq %" PRIu64 " %" PRIu64, popped,
                  out[0].seq, out[1].seq);
    show(call);

    uint64_t before = gone.load(std::memory_order_relaxed);
    r.reset();
    std::snprintf(call, sizeof call, "~spsc_ring() destroyed %" PRIu64,
                  gone.load(std::memory_order_relaxed) - before);
    show(call);
}

void part_a_end() {
    show("batch and out out of scope");
    try {
        spsc_ring<int> bad(6);
    } catch (const std::invalid_argument &e) {
        std::printf("spsc_ring<int>(6) -> invalid_argument: %s\n", e.what());
    }
}

void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof set, &set) != 0) {
        std::fprintf(stderr, "cannot pin to CPU %d\n", cpu);
        std::exit(1);
    }
}

// Runs prod on CPU 2 and cons on CPU 4, both released together by a barrier.
template <typename P, typename C>
void run_pair(P prod, C cons) {
    pthread_barrier_t start;
    pthread_barrier_init(&start, nullptr, 2);
    std::thread tp([&] { pin(2); pthread_barrier_wait(&start); prod(); });
    std::thread tc([&] { pin(4); pthread_barrier_wait(&start); cons(); });
    tp.join();
    tc.join();
    pthread_barrier_destroy(&start);
}

struct tally {
    uint64_t got = 0, bad = 0, push_full = 0, push_part = 0, pop_empty = 0;
};

// The consumer reads done before it tries to pop: if done was already set and
// the pop finds nothing, the producer has finished and every item is taken.
tally phase_one(uint64_t n) {
    spsc_ring<uint64_t> r(1024);
    std::atomic<bool> done{false};
    tally t;
    run_pair(
        [&] {
            for (uint64_t v = 1; v <= n; ++v)
                while (!r.try_push(v)) ++t.push_full;
            done.store(true, std::memory_order_release);
        },
        [&] {
            uint64_t expect = 1, v;
            for (;;) {
                bool fin = done.load(std::memory_order_acquire);
                if (r.try_pop(v)) {
                    if (v != expect) ++t.bad;
                    expect = v + 1;
                    ++t.got;
                    continue;
                }
                ++t.pop_empty;
                if (fin) break;
            }
        });
    return t;
}

tally phase_two(uint64_t n) {
    spsc_ring<uint64_t> r(1024);
    std::atomic<bool> done{false};
    tally t;
    run_pair(
        [&] {
            uint64_t src[64], next = 1;
            for (uint32_t k = 0; next <= n; ++k) {
                uint32_t b = k % 64 + 1;
                if (n - next + 1 < b) b = uint32_t(n - next + 1);
                for (uint32_t i = 0; i < b; ++i) src[i] = next + i;
                for (uint32_t sent = 0; sent < b;) {
                    uint32_t m = r.try_push_n(src + sent, b - sent);
                    if (m == 0) ++t.push_full;
                    else if (m < b - sent) ++t.push_part;
                    sent += m;
                }
                next += b;
            }
            done.store(true, std::memory_order_release);
        },
        [&] {
            uint64_t dst[256], expect = 1;
            for (;;) {
                bool fin = done.load(std::memory_order_acquire);
                uint32_t m = r.try_pop_n(dst, 256);
                for (uint32_t i = 0; i < m; ++i) {
                    if (dst[i] != expect) ++t.bad;
                    expect = dst[i] + 1;
                }
                t.got += m;
                if (m != 0) continue;
                ++t.pop_empty;
                if (fin) break;
            }
        });
    return t;
}

tally phase_three(uint64_t n) {
    spsc_ring<record> r(1024);
    std::atomic<bool> done{false};
    tally t;
    run_pair(
        [&] {
            for (uint64_t s = 1; s <= n; ++s)
                while (!r.try_emplace(s)) ++t.push_full;
            done.store(true, std::memory_order_release);
        },
        [&] {
            uint64_t expect = 1;
            for (;;) {
                bool fin = done.load(std::memory_order_acquire);
                if (record *p = r.front()) {
                    if (p->seq != expect || p->text != make_text(p->seq)) ++t.bad;
                    expect = p->seq + 1;
                    ++t.got;
                    r.pop();
                    continue;
                }
                ++t.pop_empty;
                if (fin) break;
            }
        });
    return t;
}

void print(const char *phase, int run, uint64_t n, const tally &t) {
    std::printf("phase=%s run=%d n=%" PRIu64 " got=%" PRIu64 " bad=%" PRIu64 " push_full=%" PRIu64
                " push_part=%" PRIu64 " pop_empty=%" PRIu64,
                phase, run, n, t.got, t.bad, t.push_full, t.push_part, t.pop_empty);
}

int main(int argc, char **argv) {
    if (argc == 2 && std::string(argv[1]) == "a") {
        part_a();
        part_a_end();
        return 0;
    }
    if (argc != 4 || std::string(argv[1]) != "b") {
        std::fprintf(stderr, "usage: %s a | %s b n run\n", argv[0], argv[0]);
        return 2;
    }
    uint64_t n = std::strtoull(argv[2], nullptr, 10);
    int run = std::atoi(argv[3]);
    print("one", run, n, phase_one(n));
    std::printf("\n");
    print("batch", run, n, phase_two(n));
    std::printf("\n");
    tally t = phase_three(n / 100);
    print("record", run, n / 100, t);
    std::printf(" made=%" PRIu64 " gone=%" PRIu64 "\n", made.load(std::memory_order_relaxed),
                gone.load(std::memory_order_relaxed));
    return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# Runs part b of stress 5 times with n = 100000000, then part b of
# stress_tsan 5 times with n = 1000000 (ASLR off, which GCC 11
# ThreadSanitizer needs on this kernel), each run under the shared lab lock.
# Result lines go to runs.txt and tsan.txt; each ThreadSanitizer run's stderr
# goes to tsan_<run>.txt and one check line per run counts its warnings.
# Build stress and stress_tsan first, then run:
#   bash run.sh
lock=${LOCK:-/tmp/lab.lock}
: > runs.txt
for run in 1 2 3 4 5; do
    flock "${lock}" ./stress b 100000000 "${run}" | tee -a runs.txt
done
: > tsan.txt
for run in 1 2 3 4 5; do
    flock "${lock}" setarch -R ./stress_tsan b 1000000 "${run}" 2> "tsan_${run}.txt" | tee -a tsan.txt
    status=${PIPESTATUS[0]}
    warnings=$(grep -c 'WARNING: ThreadSanitizer' "tsan_${run}.txt")
    echo "check=tsan run=${run} exit=${status} warnings=${warnings}" \
         "stderr_lines=$(wc -l < "tsan_${run}.txt")" | tee -a tsan.txt
done
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# Summarizes runs.txt and tsan.txt written by run.sh. Per file and phase:
# the number of runs, how many runs took exactly n items (got == n), the
# items out of order (bad) over all runs, min-max of made - gone for the
# record phase, and min-max of push_full, push_part and pop_empty. For
# ThreadSanitizer: runs with 0 warnings and the exit statuses seen. Run:
#   python3 sum.py runs.txt tsan.txt
import sys


def rows(path):
    with open(path) as f:
        return [dict(kv.split("=", 1) for kv in line.split()) for line in f]


def span(vals):
    return f"{min(vals)}-{max(vals)}"


for path in sys.argv[1:]:
    rs = rows(path)
    for phase in ("one", "batch", "record"):
        ps = [r for r in rs if r.get("phase") == phase]
        full = sum(r["got"] == r["n"] for r in ps)
        bad = sum(int(r["bad"]) for r in ps)
        line = f"{path} {phase}: runs={len(ps)} got_n={full} bad={bad}"
        if phase == "record":
            line += f" made-gone={span([int(r['made']) - int(r['gone']) for r in ps])}"
        for key in ("push_full", "push_part", "pop_empty"):
            line += f" {key}={span([int(r[key]) for r in ps])}"
        print(line)
    checks = [r for r in rs if r.get("check") == "tsan"]
    if checks:
        clean = sum(r["warnings"] == "0" for r in checks)
        exits = sorted({r["exit"] for r in checks})
        print(f"{path} tsan: runs={len(checks)} zero_warnings={clean} exit={','.join(exits)}")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread stress.cpp -o stress
g++ -std=c++17 -O1 -g -fsanitize=thread -pthread ./stress.cpp -o stress_tsan
./stress a
# -> spsc_ring<record> of capacity 4, live = made - gone
# -> try_emplace(1) -> true               made= 1 gone= 0 live=1
# -> try_emplace(2) -> true               made= 2 gone= 0 live=2
# -> try_emplace(3) -> true               made= 3 gone= 0 live=3
# -> try_emplace(4) -> true               made= 4 gone= 0 live=4
# -> try_emplace(5) -> false              made= 4 gone= 0 live=4
# -> front() -> seq=1 text="log record number 1"
# -> pop()                                made= 4 gone= 1 live=3
# -> record batch[3] = {10, 11, 12}       made= 7 gone= 1 live=6
# -> try_push_n(batch, 3) -> 1            made= 8 gone= 1 live=7
# -> record out[2]                        made=10 gone= 1 live=9
# -> try_pop_n(out, 2) -> 2, seq 2 3      made=10 gone= 3 live=7
# -> ~spsc_ring() destroyed 2             made=10 gone= 5 live=5
# -> batch and out out of scope           made=10 gone=10 live=0
# -> spsc_ring<int>(6) -> invalid_argument: spsc_ring: capacity must be a power of two, at most 2^31
bash run.sh
# -> phase=one run=1 n=100000000 got=100000000 bad=0 push_full=60837123 push_part=0 pop_empty=10232185
# -> phase=batch run=1 n=100000000 got=100000000 bad=0 push_full=486923 push_part=51392 pop_empty=891617
# -> phase=record run=1 n=1000000 got=1000000 bad=0 push_full=0 push_part=0 pop_empty=36085609 made=1000000 gone=1000000
# -> phase=one run=2 n=100000000 got=100000000 bad=0 push_full=59511587 push_part=0 pop_empty=13961246
# -> phase=batch run=2 n=100000000 got=100000000 bad=0 push_full=405056 push_part=39200 pop_empty=814193
# -> phase=record run=2 n=1000000 got=1000000 bad=0 push_full=0 push_part=0 pop_empty=38411438 made=1000000 gone=1000000
# -> phase=one run=3 n=100000000 got=100000000 bad=0 push_full=60300087 push_part=0 pop_empty=14771385
# -> phase=batch run=3 n=100000000 got=100000000 bad=0 push_full=603581 push_part=56257 pop_empty=722753
# -> phase=record run=3 n=1000000 got=1000000 bad=0 push_full=0 push_part=0 pop_empty=34918288 made=1000000 gone=1000000
# -> phase=one run=4 n=100000000 got=100000000 bad=0 push_full=57703999 push_part=0 pop_empty=37257239
# -> phase=batch run=4 n=100000000 got=100000000 bad=0 push_full=520485 push_part=57485 pop_empty=693213
# -> phase=record run=4 n=1000000 got=1000000 bad=0 push_full=0 push_part=0 pop_empty=34466588 made=1000000 gone=1000000
# -> phase=one run=5 n=100000000 got=100000000 bad=0 push_full=61150056 push_part=0 pop_empty=18309700
# -> phase=batch run=5 n=100000000 got=100000000 bad=0 push_full=602740 push_part=88366 pop_empty=303350
# -> phase=record run=5 n=1000000 got=1000000 bad=0 push_full=0 push_part=0 pop_empty=30934424 made=1000000 gone=1000000
# -> phase=one run=1 n=1000000 got=1000000 bad=0 push_full=34199253 push_part=0 pop_empty=9
# -> phase=batch run=1 n=1000000 got=1000000 bad=0 push_full=30862 push_part=683 pop_empty=4348
# -> phase=record run=1 n=10000 got=10000 bad=0 push_full=20279 push_part=0 pop_empty=257 made=10000 gone=10000
# -> check=tsan run=1 exit=0 warnings=0 stderr_lines=0
# -> phase=one run=2 n=1000000 got=1000000 bad=0 push_full=1649336 push_part=0 pop_empty=82
# -> phase=batch run=2 n=1000000 got=1000000 bad=0 push_full=0 push_part=0 pop_empty=3041
# -> phase=record run=2 n=10000 got=10000 bad=0 push_full=27868 push_part=0 pop_empty=987 made=10000 gone=10000
# -> check=tsan run=2 exit=0 warnings=0 stderr_lines=0
# -> phase=one run=3 n=1000000 got=1000000 bad=0 push_full=34172539 push_part=0 pop_empty=63
# -> phase=batch run=3 n=1000000 got=1000000 bad=0 push_full=38388 push_part=813 pop_empty=5531
# -> phase=record run=3 n=10000 got=10000 bad=0 push_full=18161 push_part=0 pop_empty=1190 made=10000 gone=10000
# -> check=tsan run=3 exit=0 warnings=0 stderr_lines=0
# -> phase=one run=4 n=1000000 got=1000000 bad=0 push_full=44360596 push_part=0 pop_empty=77
# -> phase=batch run=4 n=1000000 got=1000000 bad=0 push_full=41602 push_part=818 pop_empty=4091
# -> phase=record run=4 n=10000 got=10000 bad=0 push_full=19359 push_part=0 pop_empty=1330 made=10000 gone=10000
# -> check=tsan run=4 exit=0 warnings=0 stderr_lines=0
# -> phase=one run=5 n=1000000 got=1000000 bad=0 push_full=1472622 push_part=0 pop_empty=83
# -> phase=batch run=5 n=1000000 got=1000000 bad=0 push_full=108 push_part=2 pop_empty=3084
# -> phase=record run=5 n=10000 got=10000 bad=0 push_full=27286 push_part=0 pop_empty=1021 made=10000 gone=10000
# -> check=tsan run=5 exit=0 warnings=0 stderr_lines=0
python3 sum.py runs.txt tsan.txt
# -> runs.txt one: runs=5 got_n=5 bad=0 push_full=57703999-61150056 push_part=0-0 pop_empty=10232185-37257239
# -> runs.txt batch: runs=5 got_n=5 bad=0 push_full=405056-603581 push_part=39200-88366 pop_empty=303350-891617
# -> runs.txt record: runs=5 got_n=5 bad=0 made-gone=0-0 push_full=0-0 push_part=0-0 pop_empty=30934424-38411438
# -> tsan.txt one: runs=5 got_n=5 bad=0 push_full=1472622-44360596 push_part=0-0 pop_empty=9-83
# -> tsan.txt batch: runs=5 got_n=5 bad=0 push_full=0-41602 push_part=0-818 pop_empty=3041-5531
# -> tsan.txt record: runs=5 got_n=5 bad=0 made-gone=0-0 push_full=18161-27868 push_part=0-0 pop_empty=257-1330
# -> tsan.txt tsan: runs=5 zero_warnings=5 exit=0
```

</details>

Phần a cho thấy vòng đời của phần tử đi đúng theo quyền sở hữu ô. Số dòng trong bảng là dòng của `code/spsc_ring.hpp`:

<div align="center">

| Dòng output | Điều xảy ra trong lớp |
|:---|:---|
| `try_emplace(5) -> false`, `made` vẫn là 4 | Bản sao và `head` thật đều báo đầy, hàm trả về trước placement new ở [dòng 48](code/spsc_ring.hpp#L48) |
| `pop()`, `gone` thành 1 | [Dòng 80](code/spsc_ring.hpp#L80) gọi `~T()` trước khi trả ô |
| `try_push_n(batch, 3) -> 1`, `made` thành 8 | [Dòng 60](code/spsc_ring.hpp#L60) đọc lại `head` và thấy 1. [Dòng 61](code/spsc_ring.hpp#L61) cắt `n` còn 1, nên chỉ `batch[0]` được copy |
| `try_pop_n(out, 2) -> 2, seq 2 3` | Hai phần tử cũ nhất được move sang `out`, rồi bị hủy trong ô ([dòng 101-102](code/spsc_ring.hpp#L101-L102)) |
| `~spsc_ring() destroyed 2` | [Dòng 29-31](code/spsc_ring.hpp#L29-L31) hủy hai phần tử còn trong `[head, tail)`, số 4 và số 10 |
| `batch and out out of scope` | Năm phần tử của hai mảng bị hủy khi ra khỏi scope |
| `spsc_ring<int>(6) -> invalid_argument` | [Dòng 110-111](code/spsc_ring.hpp#L110-L111) từ chối sức chứa không phải lũy thừa của 2 |

</div>

Dòng cuối của phần a in `made=10 gone=10 live=0`: mười đối tượng được dựng, mười đối tượng bị hủy, mỗi đối tượng đúng một lần. Lần push bị từ chối không dựng gì, kể cả phần bị cắt của `try_push_n`.

Phần b in `got_n=5 bad=0` cho cả ba cặp hàm. `got_n` là số lần chạy mà consumer nhận đúng n phần tử. `bad` là số phần tử khác giá trị đứng trước cộng 1, cộng qua mọi lần chạy. Vậy ở cả 5 lần chạy, consumer nhận đủ n phần tử theo đúng thứ tự 1, 2, ..., n. Mỗi lần chạy của cặp `try_emplace` và `front`, `pop` in `made=1000000 gone=1000000`. Mỗi phần tử được dựng một lần ngay trong ô và hủy một lần ở đó, không có bản copy hay move nào. Các cột `push_full`, `push_part` và `pop_empty` cho thấy ba nhánh đã chạy: ring đầy, lô chỉ vào được một phần, và ring rỗng. Ví dụ, mỗi lần chạy của cặp `try_push_n` và `try_pop_n` có 39200 tới 88366 lần lô chỉ vào được một phần.

Phần c không có cảnh báo nào ở cả 5 lần chạy (`zero_warnings=5`), và cả ba cặp hàm vẫn nhận đủ, đúng thứ tự.

Hai chương trình dưới đây kiểm hai `static_assert` của mục 2.2 với `std::string`. Chương trình đầu gọi `try_push_n` trên `spsc_ring<std::string>`, nên phải dừng lúc compile. Chương trình sau chỉ gọi `try_push` và `try_pop_n`. Nó in hai trait mà hai `static_assert` kiểm, rồi lấy ba chuỗi ra bằng một lần `try_pop_n`.

<details>
<summary>Code (push_n_string.cpp)</summary>

```cpp
// Calls try_push_n on a spsc_ring<std::string>. The copy constructor of
// std::string is not noexcept, so the static_assert on line 58 of
// spsc_ring.hpp stops the build. Build (fails on purpose):
//   g++ -std=c++17 -O2 -c ./push_n_string.cpp -o push_n_string.o
#include <string>

#include "code/spsc_ring.hpp"

int main() {
    spsc_ring<std::string> r(4);
    std::string src[2] = {"first", "second"};
    return int(r.try_push_n(src, 2));
}
```

</details>

<details>
<summary>Code (pop_n_string.cpp)</summary>

```cpp
// A spsc_ring<std::string> that uses try_pop_n and no try_push_n: the move
// assignment of std::string is noexcept, so the static_assert on line 95 of
// spsc_ring.hpp holds and the program builds. The first line prints the two
// traits the static_asserts test. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra ./pop_n_string.cpp -o pop_n_string && ./pop_n_string
#include <cstdio>
#include <string>
#include <type_traits>

#include "code/spsc_ring.hpp"

int main() {
    std::printf("is_nothrow_copy_constructible_v<std::string> = %d, "
                "is_nothrow_move_assignable_v<std::string> = %d\n",
                std::is_nothrow_copy_constructible_v<std::string>,
                std::is_nothrow_move_assignable_v<std::string>);
    spsc_ring<std::string> r(4);
    r.try_push("first");
    r.try_push("second, longer than the 15-character small-string buffer");
    r.try_push("third");
    std::string out[4];
    uint32_t got = r.try_pop_n(out, 4);
    std::printf("try_pop_n(out, 4) -> %u\n", got);
    for (uint32_t i = 0; i < got; ++i) std::printf("out[%u] = \"%s\"\n", i, out[i].c_str());
    std::printf("try_pop_n(out, 4) -> %u\n", r.try_pop_n(out, 4));
}
```

</details>

<details>
<summary>Output</summary>

```bash
LC_ALL=C g++ -std=c++17 -O2 -Wall -Wextra -c ./push_n_string.cpp -o push_n_string.o 2> push_n_string.err; echo "exit=$?"
# -> exit=1
grep -E 'required from here|error:|evaluates to' push_n_string.err
# -> ./push_n_string.cpp:12:28:   required from here
# -> ./code/spsc_ring.hpp:58:28: error: static assertion failed
# -> ./code/spsc_ring.hpp:58:28: note: 'std::is_nothrow_copy_constructible_v<std::__cxx11::basic_string<char> >' evaluates to false
g++ -std=c++17 -O2 -Wall -Wextra ./pop_n_string.cpp -o pop_n_string && ./pop_n_string
# -> is_nothrow_copy_constructible_v<std::string> = 0, is_nothrow_move_assignable_v<std::string> = 1
# -> try_pop_n(out, 4) -> 3
# -> out[0] = "first"
# -> out[1] = "second, longer than the 15-character small-string buffer"
# -> out[2] = "third"
# -> try_pop_n(out, 4) -> 0
```

</details>

- **Copy không `noexcept` thì `try_push_n` không build được.** GCC dừng ở [dòng 58](code/spsc_ring.hpp#L58) của lớp với `static assertion failed`, và in lý do: `std::is_nothrow_copy_constructible_v` của `std::string` là `false`. Dòng `required from here` trỏ tới lời gọi `try_push_n` ở dòng 12 của chương trình đầu.
- **Move `noexcept` thì `try_pop_n` dùng được.** Chương trình sau in hai trait là 0 và 1, rồi `try_pop_n(out, 4)` trả 3 và lấy đủ ba chuỗi theo đúng thứ tự. Lần gọi kế tiếp trả 0, vì ring đã rỗng.
- **Phép kiểm chỉ chặn hàm được gọi.** Hai chương trình dùng cùng lớp `spsc_ring<std::string>`, nhưng GCC chỉ báo lỗi ở chương trình có gọi `try_push_n`. Một `T` có copy không `noexcept` vẫn dùng được `try_push` và `try_pop_n`.

Lab cuối của mục chạy lại phần b qua mốc tràn $2^{32}$ của chỉ số. Lớp ring không cho đặt chỉ số ban đầu, nên lab dùng một bản chép của `code/spsc_ring.hpp` có constructor nhận thêm `start` cho cả bốn biến chỉ số. Với `start` $= 2^{32} - 600$, mọi chỉ số tràn về 0 sau 600 phần tử. Ba cặp hàm của phần b, mỗi cặp chạy 5 lần, mỗi lần 1000000 phần tử, trên ring 1024 ô với producer ở CPU 2 và consumer ở CPU 4. Cặp `try_push_n` và `try_pop_n` đẩy từng lô 1 tới 64 phần tử và lấy tối đa 256 phần tử mỗi lần.

<details>
<summary>Code (wrap_ring.hpp)</summary>

```cpp
// A bounded ring of T for exactly one producer thread and one consumer thread.
// Only the producer calls try_emplace, try_push and try_push_n. Only the
// consumer calls front, pop, try_pop and try_pop_n. Indices run free as
// uint32_t and the capacity is a power of two, so slot = index & mask stays
// right across the 2^32 wrap. Each side keeps a copy of the other side's index
// and reloads the real index only when its copy says full or empty.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>

template <typename T>
class spsc_ring {
    static_assert(std::atomic<uint32_t>::is_always_lock_free);
    static constexpr size_t line = 64;
    static_assert(alignof(T) <= line);

public:
    explicit spsc_ring(uint32_t cap, uint32_t start)
        : cap_(cap), mask_(cap - 1), slots_(alloc(cap)),
          tail_(start), head_copy_(start), head_(start), tail_copy_(start) {}

    // No thread may use the ring any more, so relaxed loads see the last values.
    ~spsc_ring() {
        uint32_t t = tail_.load(std::memory_order_relaxed);
        for (uint32_t h = head_.load(std::memory_order_relaxed); h != t; ++h)
            slots_[h & mask_].~T();
        ::operator delete(slots_, std::align_val_t(line));
    }

    spsc_ring(const spsc_ring &) = delete;
    spsc_ring &operator=(const spsc_ring &) = delete;

    uint32_t capacity() const { return cap_; }

    // Producer only.
    template <typename... A>
    bool try_emplace(A &&...a) {
        uint32_t t = tail_.load(std::memory_order_relaxed);
        if (t - head_copy_ == cap_) {
            head_copy_ = head_.load(std::memory_order_acquire);
            if (t - head_copy_ == cap_) return false;
        }
        new (&slots_[t & mask_]) T(std::forward<A>(a)...);
        tail_.store(t + 1, std::memory_order_release);
        return true;
    }

    bool try_push(const T &v) { return try_emplace(v); }
    bool try_push(T &&v) { return try_emplace(std::move(v)); }

    // Producer only: copies up to n items in, publishes them with one store.
    uint32_t try_push_n(const T *src, uint32_t n) {
        static_assert(std::is_nothrow_copy_constructible_v<T>);
        uint32_t t = tail_.load(std::memory_order_relaxed);
        if (cap_ - (t - head_copy_) < n) head_copy_ = head_.load(std::memory_order_acquire);
        n = std::min(n, cap_ - (t - head_copy_));
        for (uint32_t i = 0; i < n; ++i) new (&slots_[(t + i) & mask_]) T(src[i]);
        if (n != 0) tail_.store(t + n, std::memory_order_release);
        return n;
    }

    // Consumer only: the oldest item, or nullptr when the ring is empty.
    T *front() {
        uint32_t h = head_.load(std::memory_order_relaxed);
        if (tail_copy_ == h) {
            tail_copy_ = tail_.load(std::memory_order_acquire);
            if (tail_copy_ == h) return nullptr;
        }
        return &slots_[h & mask_];
    }

    // Consumer only, after front() returned an item: destroys it, frees its slot.
    void pop() {
        uint32_t h = head_.load(std::memory_order_relaxed);
        slots_[h & mask_].~T();
        head_.store(h + 1, std::memory_order_release);
    }

    // Consumer only.
    bool try_pop(T &out) {
        T *p = front();
        if (p == nullptr) return false;
        out = std::move(*p);
        pop();
        return true;
    }

    // Consumer only: moves up to n items out, frees their slots with one store.
    uint32_t try_pop_n(T *dst, uint32_t n) {
        static_assert(std::is_nothrow_move_assignable_v<T>);
        uint32_t h = head_.load(std::memory_order_relaxed);
        if (tail_copy_ - h < n) tail_copy_ = tail_.load(std::memory_order_acquire);
        n = std::min(n, tail_copy_ - h);
        for (uint32_t i = 0; i < n; ++i) {
            T &s = slots_[(h + i) & mask_];
            dst[i] = std::move(s);
            s.~T();
        }
        if (n != 0) head_.store(h + n, std::memory_order_release);
        return n;
    }

private:
    static T *alloc(uint32_t cap) {
        if (cap == 0 || (cap & (cap - 1)) != 0 || cap > (1u << 31))
            throw std::invalid_argument("spsc_ring: capacity must be a power of two, at most 2^31");
        size_t bytes = (sizeof(T) * size_t{cap} + line - 1) / line * line;
        return static_cast<T *>(::operator new(bytes, std::align_val_t(line)));
    }

    // Read by both sides, written only by the constructor.
    alignas(line) const uint32_t cap_;
    const uint32_t mask_;
    T *const slots_;
    // Written by the producer: its index and its copy of the consumer's index.
    alignas(line) std::atomic<uint32_t> tail_{0};
    uint32_t head_copy_ = 0;
    // Written by the consumer: its index and its copy of the producer's index.
    alignas(line) std::atomic<uint32_t> head_{0};
    uint32_t tail_copy_ = 0;
};
```

</details>

<details>
<summary>Code (wrap.cpp)</summary>

```cpp
// Part b of stress.cpp on a ring whose four indices start at 2^32 - 600
// (wrap_ring.hpp, a copy of spsc_ring.hpp with a start index in the
// constructor), so every index passes 2^32 and wraps to 0 after 600 items.
// Two threads (producer on CPU 2, consumer on CPU 4), a ring of 1024 uint64_t,
// 1..n through try_push and try_pop, through try_push_n and try_pop_n, and
// through try_emplace and front/pop; the consumer checks every value. The
// first line prints the start index, the items before the wrap and the index
// after n items, computed modulo 2^32. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread wrap.cpp -o wrap
//   ./wrap 1000000 1     (n = 1000000, run number 1)
#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include "wrap_ring.hpp"

constexpr uint32_t start = 0u - 600u;

void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof set, &set) != 0) {
        std::fprintf(stderr, "cannot pin to CPU %d\n", cpu);
        std::exit(1);
    }
}

// Runs prod on CPU 2 and cons on CPU 4, both released together by a barrier.
template <typename P, typename C>
void run_pair(P prod, C cons) {
    pthread_barrier_t go;
    pthread_barrier_init(&go, nullptr, 2);
    std::thread tp([&] { pin(2); pthread_barrier_wait(&go); prod(); });
    std::thread tc([&] { pin(4); pthread_barrier_wait(&go); cons(); });
    tp.join();
    tc.join();
    pthread_barrier_destroy(&go);
}

struct tally {
    uint64_t got = 0, bad = 0, push_full = 0, push_part = 0, pop_empty = 0;
};

// The consumer reads done before it tries to pop: if done was already set and
// the pop finds nothing, the producer has finished and every item is taken.
tally phase_one(uint64_t n) {
    spsc_ring<uint64_t> r(1024, start);
    std::atomic<bool> done{false};
    tally t;
    run_pair(
        [&] {
            for (uint64_t v = 1; v <= n; ++v)
                while (!r.try_push(v)) ++t.push_full;
            done.store(true, std::memory_order_release);
        },
        [&] {
            uint64_t expect = 1, v;
            for (;;) {
                bool fin = done.load(std::memory_order_acquire);
                if (r.try_pop(v)) {
                    if (v != expect) ++t.bad;
                    expect = v + 1;
                    ++t.got;
                    continue;
                }
                ++t.pop_empty;
                if (fin) break;
            }
        });
    return t;
}

tally phase_two(uint64_t n) {
    spsc_ring<uint64_t> r(1024, start);
    std::atomic<bool> done{false};
    tally t;
    run_pair(
        [&] {
            uint64_t src[64], next = 1;
            for (uint32_t k = 0; next <= n; ++k) {
                uint32_t b = k % 64 + 1;
                if (n - next + 1 < b) b = uint32_t(n - next + 1);
                for (uint32_t i = 0; i < b; ++i) src[i] = next + i;
                for (uint32_t sent = 0; sent < b;) {
                    uint32_t m = r.try_push_n(src + sent, b - sent);
                    if (m == 0) ++t.push_full;
                    else if (m < b - sent) ++t.push_part;
                    sent += m;
                }
                next += b;
            }
            done.store(true, std::memory_order_release);
        },
        [&] {
            uint64_t dst[256], expect = 1;
            for (;;) {
                bool fin = done.load(std::memory_order_acquire);
                uint32_t m = r.try_pop_n(dst, 256);
                for (uint32_t i = 0; i < m; ++i) {
                    if (dst[i] != expect) ++t.bad;
                    expect = dst[i] + 1;
                }
                t.got += m;
                if (m != 0) continue;
                ++t.pop_empty;
                if (fin) break;
            }
        });
    return t;
}

tally phase_three(uint64_t n) {
    spsc_ring<uint64_t> r(1024, start);
    std::atomic<bool> done{false};
    tally t;
    run_pair(
        [&] {
            for (uint64_t v = 1; v <= n; ++v)
                while (!r.try_emplace(v)) ++t.push_full;
            done.store(true, std::memory_order_release);
        },
        [&] {
            uint64_t expect = 1;
            for (;;) {
                bool fin = done.load(std::memory_order_acquire);
                if (uint64_t *p = r.front()) {
                    if (*p != expect) ++t.bad;
                    expect = *p + 1;
                    ++t.got;
                    r.pop();
                    continue;
                }
                ++t.pop_empty;
                if (fin) break;
            }
        });
    return t;
}

void print(const char *phase, int run, uint64_t n, const tally &t) {
    std::printf("phase=%s run=%d n=%" PRIu64 " got=%" PRIu64 " bad=%" PRIu64 " push_full=%" PRIu64
                " push_part=%" PRIu64 " pop_empty=%" PRIu64 "\n",
                phase, run, n, t.got, t.bad, t.push_full, t.push_part, t.pop_empty);
}

int main(int argc, char **argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: %s n run\n", argv[0]);
        return 2;
    }
    uint64_t n = std::strtoull(argv[1], nullptr, 10);
    int run = std::atoi(argv[2]);
    std::printf("run=%d start=%" PRIu32 " before_wrap=%" PRIu64 " after_n=%" PRIu32 "\n", run, start,
                (uint64_t{1} << 32) - start, uint32_t(start + n));
    print("one", run, n, phase_one(n));
    print("batch", run, n, phase_two(n));
    print("emplace", run, n, phase_three(n));
    return 0;
}
```

</details>

<details>
<summary>Code (wrap_run.sh)</summary>

```bash
#!/bin/bash
# Runs wrap 5 times with n = 1000000, each run under the shared lab lock, and
# appends its lines to wrap_runs.txt. Build wrap first, then run:
#   bash wrap_run.sh
lock=${LOCK:-/tmp/lab.lock}
: > wrap_runs.txt
for run in 1 2 3 4 5; do
    flock "${lock}" ./wrap 1000000 "${run}" | tee -a wrap_runs.txt
done
```

</details>

<details>
<summary>Code (wrap_sum.py)</summary>

```python
# Summarizes wrap_runs.txt written by wrap_run.sh. Per phase: the number of
# runs, how many runs took exactly n items (got_n), the items out of order
# (bad) over all runs, and min-max of push_full, push_part and pop_empty.
# Run:
#   python3 wrap_sum.py wrap_runs.txt
import sys


def rows(path):
    with open(path) as f:
        return [dict(kv.split("=", 1) for kv in line.split()) for line in f]


def span(vals):
    return f"{min(vals)}-{max(vals)}"


rs = rows(sys.argv[1])
for phase in ("one", "batch", "emplace"):
    ps = [r for r in rs if r.get("phase") == phase]
    full = sum(r["got"] == r["n"] for r in ps)
    bad = sum(int(r["bad"]) for r in ps)
    line = f"{phase}: runs={len(ps)} got_n={full} bad={bad}"
    for key in ("push_full", "push_part", "pop_empty"):
        line += f" {key}={span([int(r[key]) for r in ps])}"
    print(line)
```

</details>

<details>
<summary>Output</summary>

```bash
diff code/spsc_ring.hpp wrap_ring.hpp
# -> 25c25,27
# -> <     explicit spsc_ring(uint32_t cap) : cap_(cap), mask_(cap - 1), slots_(alloc(cap)) {}
# -> ---
# -> >     explicit spsc_ring(uint32_t cap, uint32_t start)
# -> >         : cap_(cap), mask_(cap - 1), slots_(alloc(cap)),
# -> >           tail_(start), head_copy_(start), head_(start), tail_copy_(start) {}
g++ -std=c++17 -O2 -Wall -Wextra -pthread wrap.cpp -o wrap
bash wrap_run.sh
# -> run=1 start=4294966696 before_wrap=600 after_n=999400
# -> phase=one run=1 n=1000000 got=1000000 bad=0 push_full=734527 push_part=0 pop_empty=127250
# -> phase=batch run=1 n=1000000 got=1000000 bad=0 push_full=7368 push_part=730 pop_empty=13754
# -> phase=emplace run=1 n=1000000 got=1000000 bad=0 push_full=597205 push_part=0 pop_empty=152050
# -> run=2 start=4294966696 before_wrap=600 after_n=999400
# -> phase=one run=2 n=1000000 got=1000000 bad=0 push_full=388207 push_part=0 pop_empty=9848
# -> phase=batch run=2 n=1000000 got=1000000 bad=0 push_full=36909 push_part=1683 pop_empty=2194
# -> phase=emplace run=2 n=1000000 got=1000000 bad=0 push_full=377110 push_part=0 pop_empty=33912
# -> run=3 start=4294966696 before_wrap=600 after_n=999400
# -> phase=one run=3 n=1000000 got=1000000 bad=0 push_full=553425 push_part=0 pop_empty=870641
# -> phase=batch run=3 n=1000000 got=1000000 bad=0 push_full=5995 push_part=260 pop_empty=6711
# -> phase=emplace run=3 n=1000000 got=1000000 bad=0 push_full=481502 push_part=0 pop_empty=131718
# -> run=4 start=4294966696 before_wrap=600 after_n=999400
# -> phase=one run=4 n=1000000 got=1000000 bad=0 push_full=760556 push_part=0 pop_empty=96393
# -> phase=batch run=4 n=1000000 got=1000000 bad=0 push_full=4749 push_part=136 pop_empty=17071
# -> phase=emplace run=4 n=1000000 got=1000000 bad=0 push_full=633999 push_part=0 pop_empty=75250
# -> run=5 start=4294966696 before_wrap=600 after_n=999400
# -> phase=one run=5 n=1000000 got=1000000 bad=0 push_full=380630 push_part=0 pop_empty=7318
# -> phase=batch run=5 n=1000000 got=1000000 bad=0 push_full=9194 push_part=724 pop_empty=6576
# -> phase=emplace run=5 n=1000000 got=1000000 bad=0 push_full=381200 push_part=0 pop_empty=29588
python3 wrap_sum.py wrap_runs.txt
# -> one: runs=5 got_n=5 bad=0 push_full=380630-760556 push_part=0-0 pop_empty=7318-870641
# -> batch: runs=5 got_n=5 bad=0 push_full=4749-36909 push_part=136-1683 pop_empty=2194-17071
# -> emplace: runs=5 got_n=5 bad=0 push_full=377110-633999 push_part=0-0 pop_empty=29588-152050
```

</details>

- **Bản chép chỉ khác ở constructor.** `diff` với `code/spsc_ring.hpp` chỉ in dòng constructor, nên mọi phép so của lớp chạy đúng như trong lớp.
- **Cả ba cặp hàm qua mốc tràn mà không sai phần tử nào.** Mỗi lần chạy in `start=4294966696`, tức $2^{32} - 600$, `before_wrap=600` và `after_n=999400`, chỉ số sau 1000000 phần tử tính theo modulo $2^{32}$. Dòng tổng kết in `got_n=5 bad=0` cho `one`, `batch` và `emplace`.
- **Nhánh đầy chạy sau mốc tràn.** Ring 1024 ô chỉ đầy khi producer đã đẩy ít nhất 1024 phần tử, nên mọi lần push gặp ring đầy đều xảy ra sau khi `tail` đã tràn về 0. Lúc đó `head_copy_` có thể còn ở trước mốc tràn. Mỗi lần chạy có từ 4749 tới 760556 lần push gặp ring đầy, và cặp `batch` có từ 136 tới 1683 lô chỉ vào được một phần. Phép kiểm đầy và phép cắt lô của `try_push_n` vì vậy đã chạy với `tail` ở sau mốc tràn.

Lab chỉ cho thấy năm lần chạy của mỗi cặp hàm đi qua mốc tràn mà không sai. Nó không ép riêng từng tổ hợp, như lúc ring đầy ngay khi `tail` vừa tràn mà `head` chưa tràn, và không có bản lớp sai nào để đối chứng.

## 3. Memory order

### 3.1. Hai cặp release và acquire

Push và pop có tám lần đọc ghi. Bảng dưới ghi order của từng lần và lý do:

<div align="center">

| Lần đọc ghi | Bên | Order | Lý do |
|:---|:---|:---|:---|
| Đọc `tail_` | Producer | `relaxed` | Chỉ producer ghi `tail_` |
| Đọc lại `head_` khi bản sao báo đầy | Producer | `acquire` | Cặp với lần ghi `head_` của consumer |
| Dựng phần tử trong ô | Producer | Biến thường | Ô đang là của producer |
| Ghi `tail_ + 1` | Producer | `release` | Cặp với lần đọc lại `tail_` của consumer |
| Đọc `head_` | Consumer | `relaxed` | Chỉ consumer ghi `head_` |
| Đọc lại `tail_` khi bản sao báo rỗng | Consumer | `acquire` | Cặp với lần ghi `tail_` của producer |
| Đọc và hủy phần tử trong ô | Consumer | Biến thường | Ô đang là của consumer |
| Ghi `head_ + 1` | Consumer | `release` | Cặp với lần đọc lại `head_` của producer |

</div>

Hai cặp release, acquire, mỗi cặp chuyển ô theo một chiều:

- **Cặp `tail_` chuyển phần tử sang consumer.** Producer dựng phần tử rồi mới ghi `tail_` với `release`. Consumer đọc `tail_` với `acquire` rồi mới đọc ô. Consumer đọc được `t + 1` thì lần dựng phần tử ở chỉ số `t` xảy ra trước (happens-before) lần đọc ô ([memory-order.md mục 3.2](../../../../memory-order/memory-order.md)).
- **Cặp `head_` chuyển ô trống về producer.** Consumer đọc và hủy phần tử rồi mới ghi `head_` với `release`. Producer đọc `head_` với `acquire` rồi mới dựng phần tử mới vào ô đó. Lần consumer đọc phần tử cũ trong ô vì vậy xảy ra trước lần producer dựng phần tử mới vào ô đó.

Ring chỉ cần hai cặp này, không cần `seq_cst`. Giữa hai lần push liên tiếp, producer ghi `tail_` rồi có thể đọc `head_`. Giữa hai lần pop liên tiếp, consumer cũng ghi `head_` rồi có thể đọc `tail_`. Lần đọc có thể trả giá trị cũ. Giá trị cũ chỉ làm producer tưởng ring đầy hay consumer tưởng ring rỗng, và bên đó thử lại ở lần gọi sau. Mẫu "ghi rồi đọc" này chỉ gây lỗi khi một bên dựa vào giá trị cũ để đi ngủ (mục 7.1).

Ring của perf trong Linux có đủ bốn rào như vậy, dưới tên khác. Kernel là producer và ghi `data_head`, chương trình đọc là consumer và ghi `data_tail`. Tên của perf ngược với note này: `data_head` ứng với `tail_`, `data_tail` ứng với `head_`. Comment trong kernel vẽ cả bốn rào và ghi "A pairs with D, and B pairs with C" ([`ring_buffer.c`, dòng 83-108](https://github.com/torvalds/linux/blob/v6.8/kernel/events/ring_buffer.c#L83-L108)):

- **(B) và (C) là cặp của `tail_`.** (B) là `smp_wmb()` giữa lần ghi dữ liệu và lần ghi `data_head`, ứng với `release` ở bảng trên. (C) là `smp_rmb()` giữa lần đọc `data_head` và lần đọc dữ liệu, ứng với `acquire`.
- **(D) là nửa release của cặp `head_`.** (D) là `smp_mb()`, một rào đầy đủ, giữa lần đọc dữ liệu và lần ghi `data_tail`. Comment giải thích: "D needs to be a full barrier since it separates the data READ from the tail WRITE". `smp_wmb()` chỉ chặn hai lần ghi, `smp_rmb()` chỉ chặn hai lần đọc. Trong C++, store `release` của `head_` đã giữ mọi lần đọc ghi đứng trước nó ở trước nó, kể cả lần đọc dữ liệu ([release.md mục 2](../../../../memory-order/types/release/release.md)).
- **(A) là nửa acquire của cặp `head_`, và không có lệnh rào nào.** (A) nằm giữa lần kernel đọc `data_tail` và lần nó ghi dữ liệu. Kernel chỉ ghi dữ liệu nếu còn chỗ, và tài liệu kernel giải thích vì sao vậy là đủ: "stores are not speculated" ([`memory-barriers.txt`, dòng 713-719](https://github.com/torvalds/linux/blob/v6.8/Documentation/memory-barriers.txt#L713-L719)). Nhưng compiler không hiểu loại thứ tự dựa trên nhánh này, "current compilers do not understand them" ([`memory-barriers.txt`, dòng 686-687](https://github.com/torvalds/linux/blob/v6.8/Documentation/memory-barriers.txt#L686-L687)). Ring viết bằng C++ vì vậy đọc `head_` bằng `acquire`.

### 3.2. Chỉ số kiểu biến thường

Nếu `head` và `tail` là `uint32_t` thường, compiler được giả định không thread nào khác ghi chúng, vì data race là undefined behavior ([atomic.md mục 2.2](../../../../atomic/atomic.md)). Hai phép tối ưu trong bảng của mục đó, đưa lần đọc ra khỏi vòng lặp và xóa vòng lặp không làm gì, đều xảy ra với ring. Chương trình dưới đây chạy push và pop của [ring-buffer.md mục 5.1](../../ring-buffer.md) với hai kiểu chỉ số. Bản `plain` dùng `uint32_t` thường, bản `atomic` dùng `std::atomic<uint32_t>`, mọi thứ khác giống nhau. Producer đẩy 1 tới 1000 vào ring 8 ô, consumer lấy 1000 phần tử. Sau 1 s mà hai bên chưa xong thì chương trình in tiến độ rồi dừng. Output còn có bản `plain` build lại với `-fno-finite-loops`, dùng ở đoạn giải thích bên dưới.

<details>
<summary>Code</summary>

```cpp
// The two-index SPSC ring of ring-buffer.md 5.1 (no index copies) with plain
// uint32_t indices versus std::atomic<uint32_t> indices. The producer (CPU 2)
// pushes 1..1000 into 8 slots, the consumer (CPU 4) pops 1000 items. If both
// are not done after 1 s, main prints the progress and the indices it reads at
// that moment, then ends the process. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread plain_hub.cpp -o plain_hub
//   ./plain_hub plain; ./plain_hub atomic
#include <pthread.h>
#include <sched.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>

// Plain index: an ordinary read or write, the order argument is ignored.
inline uint32_t ld(const uint32_t &x, std::memory_order) { return x; }
inline void st(uint32_t &x, uint32_t v, std::memory_order) { x = v; }
// Atomic index: load and store with the order the hub code uses.
inline uint32_t ld(const std::atomic<uint32_t> &x, std::memory_order o) { return x.load(o); }
inline void st(std::atomic<uint32_t> &x, uint32_t v, std::memory_order o) { x.store(v, o); }

template <typename I>
struct ring {
    static constexpr uint32_t cap = 8, mask = cap - 1;
    uint64_t buf[cap];
    I tail{0};
    I head{0};

    bool push(uint64_t v) {
        uint32_t t = ld(tail, std::memory_order_relaxed);
        if (t - ld(head, std::memory_order_acquire) == cap) return false;
        buf[t & mask] = v;
        st(tail, t + 1, std::memory_order_release);
        return true;
    }

    bool pop(uint64_t &v) {
        uint32_t h = ld(head, std::memory_order_relaxed);
        if (ld(tail, std::memory_order_acquire) == h) return false;
        v = buf[h & mask];
        st(head, h + 1, std::memory_order_release);
        return true;
    }
};

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

template <typename I>
[[gnu::noinline]] void produce(ring<I> &r, uint32_t n, std::atomic<uint32_t> &pushed) {
    for (uint32_t v = 1; v <= n; ++v) {
        while (!r.push(v)) {}
        pushed.store(v, std::memory_order_relaxed);
    }
}

template <typename I>
[[gnu::noinline]] uint32_t consume(ring<I> &r, uint32_t n, std::atomic<uint32_t> &received) {
    uint32_t bad = 0;
    for (uint32_t i = 1; i <= n; ++i) {
        uint64_t v;
        while (!r.pop(v)) {}
        if (v != i) ++bad;
        received.store(i, std::memory_order_relaxed);
    }
    return bad;
}

template <typename I>
static void run(const char *name, uint32_t n) {
    ring<I> r;
    std::atomic<uint32_t> pushed{0}, received{0}, done{0};
    uint32_t bad = 0;
    std::thread p([&] { pin(2); produce(r, n, pushed); done.fetch_add(1); });
    std::thread c([&] { pin(4); bad = consume(r, n, received); done.fetch_add(1); });
    for (int ms = 0; ms < 1000 && done.load() < 2; ++ms)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (done.load() < 2) {
        std::printf("%-6s stuck after 1 s: pushed %u received %u head %u tail %u\n", name,
                    pushed.load(), received.load(), ld(r.head, std::memory_order_relaxed),
                    ld(r.tail, std::memory_order_relaxed));
        std::fflush(stdout);
        _exit(1);
    }
    p.join();
    c.join();
    std::printf("%-6s done: pushed %u received %u mismatches %u head %u tail %u\n", name,
                pushed.load(), received.load(), bad, ld(r.head, std::memory_order_relaxed),
                ld(r.tail, std::memory_order_relaxed));
}

int main(int argc, char **argv) {
    const char *v = argc > 1 ? argv[1] : "";
    if (std::strcmp(v, "plain") == 0) run<uint32_t>("plain", 1000);
    else if (std::strcmp(v, "atomic") == 0) run<std::atomic<uint32_t>>("atomic", 1000);
    else { std::fprintf(stderr, "usage: plain_hub plain|atomic\n"); return 2; }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread plain_hub.cpp -o plain_hub
for i in 1 2 3; do flock /tmp/lab.lock ./plain_hub plain; flock /tmp/lab.lock ./plain_hub atomic; done
# -> plain  stuck after 1 s: pushed 8 received 1000 head 1000 tail 8
# -> atomic done: pushed 1000 received 1000 mismatches 0 head 1000 tail 1000
# -> plain  stuck after 1 s: pushed 8 received 1000 head 1000 tail 8
# -> atomic done: pushed 1000 received 1000 mismatches 0 head 1000 tail 1000
# -> plain  done: pushed 1000 received 1000 mismatches 1000 head 1000 tail 1000
# -> atomic done: pushed 1000 received 1000 mismatches 0 head 1000 tail 1000
objdump -d --no-show-raw-insn -M intel -C plain_hub > plain_hub.txt
sed -n '/^[0-9a-f]* <void produce<unsigned int>(/,/^$/p' plain_hub.txt | sed -E 's/ <.*(\+0x[0-9a-f]+)>$/ <\1>/'
# -> 0000000000001d50 <void produce<unsigned int>(ring<unsigned int>&, unsigned int, std::atomic<unsigned int>&)>:
# ->     1d50:       endbr64
# ->     1d54:       mov    ecx,0x1
# ->     1d59:       test   esi,esi
# ->     1d5b:       jne    1d7a <+0x2a>
# ->     1d5d:       jmp    1d90 <+0x40>
# ->     1d5f:       nop
# ->     1d60:       mov    r8d,eax
# ->     1d63:       add    eax,0x1
# ->     1d66:       and    r8d,0x7
# ->     1d6a:       mov    QWORD PTR [rdi+r8*8],r9
# ->     1d6e:       mov    DWORD PTR [rdi+0x40],eax
# ->     1d71:       mov    DWORD PTR [rdx],ecx
# ->     1d73:       add    ecx,0x1
# ->     1d76:       cmp    esi,ecx
# ->     1d78:       jb     1d90 <+0x40>
# ->     1d7a:       mov    eax,DWORD PTR [rdi+0x40]
# ->     1d7d:       mov    r9d,ecx
# ->     1d80:       mov    r8d,eax
# ->     1d83:       sub    r8d,DWORD PTR [rdi+0x44]
# ->     1d87:       cmp    r8d,0x8
# ->     1d8b:       jne    1d60 <+0x10>
# ->     1d8d:       jmp    1d8d <+0x3d>
# ->     1d8f:       nop
# ->     1d90:       ret
# ->     1d91:       cs nop WORD PTR [rax+rax*1+0x0]
# ->     1d9b:       nop    DWORD PTR [rax+rax*1+0x0]
# ->
sed -n '/^[0-9a-f]* <unsigned int consume<unsigned int>(/,/^$/p' plain_hub.txt | sed -E 's/ <.*(\+0x[0-9a-f]+)>$/ <\1>/'
# -> 0000000000001da0 <unsigned int consume<unsigned int>(ring<unsigned int>&, unsigned int, std::atomic<unsigned int>&)>:
# ->     1da0:       endbr64
# ->     1da4:       mov    eax,esi
# ->     1da6:       test   esi,esi
# ->     1da8:       jne    1db0 <+0x10>
# ->     1daa:       ret
# ->     1dab:       nop    DWORD PTR [rax+rax*1+0x0]
# ->     1db0:       mov    ecx,0x1
# ->     1db5:       xor    r8d,r8d
# ->     1db8:       mov    esi,DWORD PTR [rdi+0x44]
# ->     1dbb:       mov    r9d,esi
# ->     1dbe:       add    esi,0x1
# ->     1dc1:       and    r9d,0x7
# ->     1dc5:       mov    r9,QWORD PTR [rdi+r9*8]
# ->     1dc9:       mov    DWORD PTR [rdi+0x44],esi
# ->     1dcc:       mov    esi,ecx
# ->     1dce:       mov    DWORD PTR [rdx],ecx
# ->     1dd0:       cmp    rsi,r9
# ->     1dd3:       setne  sil
# ->     1dd7:       add    ecx,0x1
# ->     1dda:       movzx  esi,sil
# ->     1dde:       add    r8d,esi
# ->     1de1:       cmp    eax,ecx
# ->     1de3:       jae    1db8 <+0x18>
# ->     1de5:       mov    eax,r8d
# ->     1de8:       ret
# ->     1de9:       nop    DWORD PTR [rax+0x0]
# ->
g++ -std=c++17 -O2 -fno-finite-loops -pthread plain_hub.cpp -o plain_hub_nf && objdump -d --no-show-raw-insn -M intel -C plain_hub_nf > plain_hub_nf.txt
sed -n '/^[0-9a-f]* <unsigned int consume<unsigned int>(/,/^$/p' plain_hub_nf.txt | sed -E 's/ <.*(\+0x[0-9a-f]+)>$/ <\1>/'
# -> 0000000000001da0 <unsigned int consume<unsigned int>(ring<unsigned int>&, unsigned int, std::atomic<unsigned int>&)>:
# ->     1da0:       endbr64
# ->     1da4:       mov    rcx,rdi
# ->     1da7:       mov    eax,esi
# ->     1da9:       test   esi,esi
# ->     1dab:       jne    1db0 <+0x10>
# ->     1dad:       ret
# ->     1dae:       xchg   ax,ax
# ->     1db0:       mov    edi,0x1
# ->     1db5:       xor    r8d,r8d
# ->     1db8:       mov    esi,DWORD PTR [rcx+0x44]
# ->     1dbb:       mov    r9d,DWORD PTR [rcx+0x40]
# ->     1dbf:       cmp    esi,r9d
# ->     1dc2:       je     1dbf <+0x1f>
# ->     1dc4:       mov    r9d,esi
# ->     1dc7:       add    esi,0x1
# ->     1dca:       and    r9d,0x7
# ->     1dce:       mov    r9,QWORD PTR [rcx+r9*8]
# ->     1dd2:       mov    DWORD PTR [rcx+0x44],esi
# ->     1dd5:       mov    esi,edi
# ->     1dd7:       mov    DWORD PTR [rdx],edi
# ->     1dd9:       cmp    rsi,r9
# ->     1ddc:       setne  sil
# ->     1de0:       add    edi,0x1
# ->     1de3:       movzx  esi,sil
# ->     1de7:       add    r8d,esi
# ->     1dea:       cmp    eax,edi
# ->     1dec:       jae    1db8 <+0x18>
# ->     1dee:       mov    eax,r8d
# ->     1df1:       ret
# ->     1df2:       cs nop WORD PTR [rax+rax*1+0x0]
# ->     1dfc:       nop    DWORD PTR [rax+0x0]
# ->
```

</details>

Bản `atomic` xong cả 3 lần, không sai phần tử nào. Bản `plain` hỏng cả 3 lần, theo hai cách:

- **Producer quay mãi.** Lần 1 và 2 in `stuck after 1 s: pushed 8 received 1000`. Với mỗi phần tử, producer đọc `head` một lần ở `1d83` (`sub r8d,DWORD PTR [rdi+0x44]`) rồi so hiệu với 8. Khi ring đầy, nó nhảy vào `1d8d: jmp 1d8d`, một lệnh nhảy về chính nó. Với biến thường, không gì trong vòng lặp đổi được `head`, nên "đầy một lần" thành "đầy mãi".
- **Consumer không chờ.** Hàm của consumer không có lần đọc `tail` (`[rdi+0x40]`) nào. Nó đọc `head`, đọc ô, ghi `head + 1` rồi đi tiếp, nên "nhận" đủ 1000 phần tử mà không chờ phần tử nào. Lần 3 in `mismatches 1000`: cả 1000 giá trị consumer lấy đều sai. Vậy consumer đã đọc mỗi ô trước khi producer ghi đúng phần tử vào đó, tức consumer luôn đi trước producer. Lab không ghi thời điểm của từng bên, nên thứ tự này là suy ra từ Output. Khi consumer đi trước, `head` lớn hơn `t`, và `t - head` tính theo modulo $2^{32}$ là một số rất lớn, không bao giờ bằng 8. Vì vậy producer không lần nào thấy ring đầy và đẩy đủ 1000 phần tử.

Bản build thứ ba cho thấy vì sao phép kiểm rỗng biến mất. Nó chỉ thêm `-fno-finite-loops`, và lúc đó consumer đọc `tail` một lần (`1dbb`) rồi quay mãi trên hai thanh ghi (`1dbf: cmp esi,r9d`, `1dc2: je 1dbf`). Đó là dạng "đưa lần đọc ra khỏi vòng lặp". Ở `-O2`, GCC 11 bật `-ffinite-loops` cho C++11 trở lên. Tài liệu của GCC viết: "Assume that a loop with an exit will eventually take the exit and not loop indefinitely. This allows the compiler to remove loops that otherwise have no side-effects" ([GCC 11.4, `-ffinite-loops`](https://gcc.gnu.org/onlinedocs/gcc-11.4.0/gcc/Optimize-Options.html#index-ffinite-loops)). Vòng chờ trên một `tail` thường không có tác dụng phụ, và một khi đã vào thì không thoát ra được. GCC vì thế coi như vòng lặp không bao giờ được vào, rồi xóa cả phép kiểm rỗng dẫn vào nó.

Lớp ring ở mục 2.2 thì chỉ đọc chỉ số bên kia sau phép kiểm bản sao. Chương trình dưới đây giữ nguyên logic của lớp, chỉ đổi kiểu chỉ số, và chạy cùng bài kiểm 1000 phần tử. Nó còn in danh sách các lần đọc mà GCC dời ra khỏi vòng lặp (`-fdump-tree-lim2-details`) và báo cáo của ThreadSanitizer.

<details>
<summary>Code</summary>

```cpp
// The SPSC ring with plain uint32_t indices versus std::atomic<uint32_t>
// indices. Everything else is the push and pop logic of spsc_ring.hpp. The
// producer (CPU 2) pushes 1..1000 into 8 slots, the consumer (CPU 4) pops 1000
// items. If both are not done after 1 s, main prints the progress and the
// indices it reads at that moment, then ends the process. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread plain.cpp -o plain
//   ./plain plain && ./plain atomic
#include <pthread.h>
#include <sched.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>
#include <stdexcept>
#include <thread>
#include <utility>

// Plain index: an ordinary read or write, the order argument is ignored.
inline uint32_t ld(const uint32_t &x, std::memory_order) { return x; }
inline void st(uint32_t &x, uint32_t v, std::memory_order) { x = v; }
// Atomic index: load and store with the order the class uses.
inline uint32_t ld(const std::atomic<uint32_t> &x, std::memory_order o) { return x.load(o); }
inline void st(std::atomic<uint32_t> &x, uint32_t v, std::memory_order o) { x.store(v, o); }

// spsc_ring<T> with the index type I as a parameter.
template <typename T, typename I>
class ring {
    static constexpr size_t line = 64;

public:
    explicit ring(uint32_t cap) : cap_(cap), mask_(cap - 1), slots_(alloc(cap)) {}

    ~ring() {
        uint32_t t = ld(tail_, std::memory_order_relaxed);
        for (uint32_t h = ld(head_, std::memory_order_relaxed); h != t; ++h)
            slots_[h & mask_].~T();
        ::operator delete(slots_, std::align_val_t(line));
    }

    template <typename... A>
    bool try_emplace(A &&...a) {
        uint32_t t = ld(tail_, std::memory_order_relaxed);
        if (t - head_copy_ == cap_) {
            head_copy_ = ld(head_, std::memory_order_acquire);
            if (t - head_copy_ == cap_) return false;
        }
        new (&slots_[t & mask_]) T(std::forward<A>(a)...);
        st(tail_, t + 1, std::memory_order_release);
        return true;
    }

    bool try_push(const T &v) { return try_emplace(v); }

    T *front() {
        uint32_t h = ld(head_, std::memory_order_relaxed);
        if (tail_copy_ == h) {
            tail_copy_ = ld(tail_, std::memory_order_acquire);
            if (tail_copy_ == h) return nullptr;
        }
        return &slots_[h & mask_];
    }

    void pop() {
        uint32_t h = ld(head_, std::memory_order_relaxed);
        slots_[h & mask_].~T();
        st(head_, h + 1, std::memory_order_release);
    }

    bool try_pop(T &out) {
        T *p = front();
        if (p == nullptr) return false;
        out = std::move(*p);
        pop();
        return true;
    }

    // For the watchdog in main. With plain indices this read is itself a race.
    uint32_t head_now() const { return ld(head_, std::memory_order_relaxed); }
    uint32_t tail_now() const { return ld(tail_, std::memory_order_relaxed); }

private:
    static T *alloc(uint32_t cap) {
        if (cap == 0 || (cap & (cap - 1)) != 0 || cap > (1u << 31))
            throw std::invalid_argument("ring: capacity must be a power of two, at most 2^31");
        size_t bytes = (sizeof(T) * size_t{cap} + line - 1) / line * line;
        return static_cast<T *>(::operator new(bytes, std::align_val_t(line)));
    }

    alignas(line) const uint32_t cap_;
    const uint32_t mask_;
    T *const slots_;
    alignas(line) I tail_{0};
    uint32_t head_copy_ = 0;
    alignas(line) I head_{0};
    uint32_t tail_copy_ = 0;
};

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

template <typename I>
[[gnu::noinline]] void produce(ring<uint64_t, I> &r, uint32_t n, std::atomic<uint32_t> &pushed) {
    for (uint32_t v = 1; v <= n; ++v) {
        while (!r.try_push(v)) {}
        pushed.store(v, std::memory_order_relaxed);
    }
}

template <typename I>
[[gnu::noinline]] uint32_t consume(ring<uint64_t, I> &r, uint32_t n, std::atomic<uint32_t> &received) {
    uint32_t bad = 0;
    for (uint32_t i = 1; i <= n; ++i) {
        uint64_t v;
        while (!r.try_pop(v)) {}
        if (v != i) ++bad;
        received.store(i, std::memory_order_relaxed);
    }
    return bad;
}

template <typename I>
static void run(const char *name, uint32_t n) {
    ring<uint64_t, I> r(8);
    std::atomic<uint32_t> pushed{0}, received{0}, done{0};
    uint32_t bad = 0;
    std::thread p([&] { pin(2); produce(r, n, pushed); done.fetch_add(1); });
    std::thread c([&] { pin(4); bad = consume(r, n, received); done.fetch_add(1); });
    for (int ms = 0; ms < 1000 && done.load() < 2; ++ms)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (done.load() < 2) {
        std::printf("%-6s stuck after 1 s: pushed %u received %u head_ %u tail_ %u\n", name,
                    pushed.load(), received.load(), r.head_now(), r.tail_now());
        std::fflush(stdout);
        _exit(1);
    }
    p.join();
    c.join();
    std::printf("%-6s done: pushed %u received %u mismatches %u head_ %u tail_ %u\n", name,
                pushed.load(), received.load(), bad, r.head_now(), r.tail_now());
}

int main(int argc, char **argv) {
    const char *v = argc > 1 ? argv[1] : "";
    if (std::strcmp(v, "plain") == 0) run<uint32_t>("plain", 1000);
    else if (std::strcmp(v, "atomic") == 0) run<std::atomic<uint32_t>>("atomic", 1000);
    else { std::fprintf(stderr, "usage: plain plain|atomic\n"); return 2; }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread plain.cpp -o plain
for i in 1 2 3; do flock /tmp/lab.lock ./plain plain; flock /tmp/lab.lock ./plain atomic; done
# -> plain  done: pushed 1000 received 1000 mismatches 0 head_ 1000 tail_ 1000
# -> atomic done: pushed 1000 received 1000 mismatches 0 head_ 1000 tail_ 1000
# -> plain  done: pushed 1000 received 1000 mismatches 0 head_ 1000 tail_ 1000
# -> atomic done: pushed 1000 received 1000 mismatches 0 head_ 1000 tail_ 1000
# -> plain  done: pushed 1000 received 1000 mismatches 0 head_ 1000 tail_ 1000
# -> atomic done: pushed 1000 received 1000 mismatches 0 head_ 1000 tail_ 1000
objdump -d --no-show-raw-insn -M intel -C plain > plain.txt
sed -n '/^[0-9a-f]* <unsigned int consume<unsigned int>(/,/^$/p' plain.txt | sed -E 's/ <.*(\+0x[0-9a-f]+)>$/ <\1>/'
# -> 0000000000002f10 <unsigned int consume<unsigned int>(ring<unsigned long, unsigned int>&, unsigned int, std::atomic<unsigned int>&)>:
# ->     2f10:       endbr64
# ->     2f14:       mov    r10d,esi
# ->     2f17:       test   esi,esi
# ->     2f19:       je     2f7f <+0x6f>
# ->     2f1b:       mov    eax,0x1
# ->     2f20:       xor    r9d,r9d
# ->     2f23:       jmp    2f51 <+0x41>
# ->     2f25:       nop    DWORD PTR [rax]
# ->     2f28:       test   r8,r8
# ->     2f2b:       je     2f66 <+0x56>
# ->     2f2d:       mov    rsi,QWORD PTR [r8]
# ->     2f30:       add    ecx,0x1
# ->     2f33:       mov    DWORD PTR [rdi+0x80],ecx
# ->     2f39:       mov    ecx,eax
# ->     2f3b:       mov    DWORD PTR [rdx],eax
# ->     2f3d:       cmp    rcx,rsi
# ->     2f40:       setne  cl
# ->     2f43:       add    eax,0x1
# ->     2f46:       movzx  ecx,cl
# ->     2f49:       add    r9d,ecx
# ->     2f4c:       cmp    r10d,eax
# ->     2f4f:       jb     2f82 <+0x72>
# ->     2f51:       mov    ecx,DWORD PTR [rdi+0x80]
# ->     2f57:       mov    rsi,QWORD PTR [rdi+0x8]
# ->     2f5b:       mov    r8d,ecx
# ->     2f5e:       and    r8d,DWORD PTR [rdi+0x4]
# ->     2f62:       lea    r8,[rsi+r8*8]
# ->     2f66:       mov    esi,DWORD PTR [rdi+0x84]
# ->     2f6c:       cmp    ecx,esi
# ->     2f6e:       jne    2f28 <+0x18>
# ->     2f70:       mov    esi,DWORD PTR [rdi+0x40]
# ->     2f73:       mov    DWORD PTR [rdi+0x84],esi
# ->     2f79:       cmp    ecx,esi
# ->     2f7b:       jne    2f28 <+0x18>
# ->     2f7d:       jmp    2f6c <+0x5c>
# ->     2f7f:       xor    r9d,r9d
# ->     2f82:       mov    eax,r9d
# ->     2f85:       ret
# ->     2f86:       cs nop WORD PTR [rax+rax*1+0x0]
# ->
sed -n '/^[0-9a-f]* <void produce<unsigned int>(/,/^$/p' plain.txt | sed -E 's/ <.*(\+0x[0-9a-f]+)>$/ <\1>/'
# -> 0000000000002ea0 <void produce<unsigned int>(ring<unsigned long, unsigned int>&, unsigned int, std::atomic<unsigned int>&)>:
# ->     2ea0:       endbr64
# ->     2ea4:       mov    ecx,0x1
# ->     2ea9:       test   esi,esi
# ->     2eab:       jne    2ece <+0x2e>
# ->     2ead:       jmp    2f01 <+0x61>
# ->     2eaf:       nop
# ->     2eb0:       mov    r8,QWORD PTR [rdi+0x8]
# ->     2eb4:       mov    r9d,eax
# ->     2eb7:       add    eax,0x1
# ->     2eba:       and    r9d,DWORD PTR [rdi+0x4]
# ->     2ebe:       mov    QWORD PTR [r8+r9*8],r11
# ->     2ec2:       mov    DWORD PTR [rdi+0x40],eax
# ->     2ec5:       mov    DWORD PTR [rdx],ecx
# ->     2ec7:       add    ecx,0x1
# ->     2eca:       cmp    esi,ecx
# ->     2ecc:       jb     2f00 <+0x60>
# ->     2ece:       mov    eax,DWORD PTR [rdi+0x40]
# ->     2ed1:       mov    r10d,DWORD PTR [rdi]
# ->     2ed4:       mov    r11d,ecx
# ->     2ed7:       mov    r8d,DWORD PTR [rdi+0x44]
# ->     2edb:       mov    r9d,eax
# ->     2ede:       sub    r9d,r8d
# ->     2ee1:       cmp    r9d,r10d
# ->     2ee4:       jne    2eb0 <+0x10>
# ->     2ee6:       mov    r8d,DWORD PTR [rdi+0x80]
# ->     2eed:       mov    r9d,eax
# ->     2ef0:       sub    r9d,r8d
# ->     2ef3:       mov    DWORD PTR [rdi+0x44],r8d
# ->     2ef7:       cmp    r10d,r9d
# ->     2efa:       jne    2eb0 <+0x10>
# ->     2efc:       jmp    2edb <+0x3b>
# ->     2efe:       xchg   ax,ax
# ->     2f00:       ret
# ->     2f01:       ret
# ->     2f02:       cs nop WORD PTR [rax+rax*1+0x0]
# ->     2f0c:       nop    DWORD PTR [rax+0x0]
# ->
g++ -std=c++17 -O2 -pthread -c plain.cpp -o plain.o -fdump-tree-lim2-details && awk '/^;; Function /{f=$3" "$4} /^Moving statement/{getline s; print f ": " s}' plain.cpp.136t.lim2 | grep -E '^(produce|consume)<unsigned int>'
# -> produce<unsigned int>: _16 = MEM[(const uint32_t &)r_8(D) + 64];
# -> produce<unsigned int>: _19 = r_8(D)->cap_;
# -> consume<unsigned int>: _25 = MEM[(const uint32_t &)r_11(D) + 128];
# -> consume<unsigned int>: _28 = r_11(D)->slots_;
# -> consume<unsigned int>: _29 = r_11(D)->mask_;
# -> consume<unsigned int>: _30 = _25 & _29;
# -> consume<unsigned int>: _31 = (long unsigned int) _30;
# -> consume<unsigned int>: _32 = _31 * 8;
# -> consume<unsigned int>: _33 = _28 + _32;
g++ -std=c++17 -O1 -g -fsanitize=thread -pthread ./plain.cpp -o plain_tsan
for v in plain atomic; do flock /tmp/lab.lock setarch -R ./plain_tsan $v 2> tsan_$v.txt; grep -c 'WARNING: ThreadSanitizer' tsan_$v.txt; done
# -> plain  done: pushed 1000 received 1000 mismatches 0 head_ 1000 tail_ 1000
# -> 3
# -> atomic done: pushed 1000 received 1000 mismatches 0 head_ 1000 tail_ 1000
# -> 0
grep --no-group-separator -A2 -E '^  (Read|Write|Previous (read|write)) of size' tsan_plain.txt | sed -E 's/ring<[^>]*>::/ring<...>::/; s/ \(plain_tsan\+0x[0-9a-f]+\)$//'
# ->   Read of size 4 at 0x7fffffffd3c0 by thread T2:
# ->     #0 ld(unsigned int const&, std::memory_order) plain.cpp:24
# ->     #1 ring<...>::front() plain.cpp:62
# ->   Previous write of size 4 at 0x7fffffffd3c0 by thread T1:
# ->     #0 st(unsigned int&, unsigned int, std::memory_order) plain.cpp:25
# ->     #1 bool ring<...>::try_emplace<unsigned long const&>(unsigned long const&) plain.cpp:53
# ->   Read of size 8 at 0x7b1000000000 by thread T2:
# ->     #0 ring<...>::try_pop(unsigned long&) plain.cpp:77
# ->     #1 unsigned int consume<unsigned int>(ring<unsigned long, unsigned int>&, unsigned int, std::atomic<unsigned int>&) plain.cpp:123
# ->   Previous write of size 8 at 0x7b1000000000 by thread T1:
# ->     #0 bool ring<...>::try_emplace<unsigned long const&>(unsigned long const&) plain.cpp:52
# ->     #1 ring<...>::try_push(unsigned long const&) plain.cpp:57
# ->   Write of size 4 at 0x7fffffffd400 by thread T2:
# ->     #0 st(unsigned int&, unsigned int, std::memory_order) plain.cpp:25
# ->     #1 ring<...>::pop() plain.cpp:71
# ->   Previous read of size 4 at 0x7fffffffd400 by thread T1:
# ->     #0 ld(unsigned int const&, std::memory_order) plain.cpp:24
# ->     #1 bool ring<...>::try_emplace<unsigned long const&>(unsigned long const&) plain.cpp:49
```

</details>

Lần này bản `plain` xong cả 3 lần, không sai phần tử nào. Vòng thử lại của consumer vẫn đọc `tail` ở mỗi vòng (`2f70: mov esi,DWORD PTR [rdi+0x40]`), và vòng của producer đọc `head` ở `2ee6`. Danh sách của GCC chỉ có chỉ số của chính mỗi bên, `cap_`, `slots_`, `mask_` và phép tính địa chỉ ô, không có chỉ số của bên kia. Đây là kết quả của GCC 11.4 với dạng code này, không phải điều ngôn ngữ bảo đảm. ThreadSanitizer vẫn báo 3 data race cho bản `plain`: trên `tail_`, trên ô 0 và trên `head_`. Bản `atomic` không có cảnh báo nào.

> Chạy đúng chưa chứng minh code đúng. Cùng một ý tưởng, cùng compiler, hai dạng code cho hai kết quả khác hẳn. Chỉ số của ring SPSC phải là `std::atomic`. Trên x86-64, load `acquire` và store `release` vẫn chỉ là lệnh `mov` (mục 3.3), nên atomic không thêm fence hay lệnh `lock` nào vào push và pop.

### 3.3. Thiếu release hay acquire

Chỉ số đã là atomic vẫn có thể bị đọc ghi với order yếu hơn cần thiết. Chương trình dưới đây lấy logic của lớp ring, với order của từng lần đọc ghi chỉ số là tham số template. Bản `ok` dùng order ở mục 3.1. Bốn bản còn lại mỗi bản đổi đúng một lần thành `relaxed`: lần ghi `tail_`, lần đọc lại `tail_`, lần ghi `head_`, lần đọc lại `head_`. Mỗi bản chạy 10 lần dưới ThreadSanitizer với 100000 phần tử, rồi 5 lần ở build `-O2` thường với 50000000 phần tử, trên ring 8 ô. Output gọi script chạy vòng bằng `./run.sh`, nên cần `chmod +x run.sh` trước.

<details>
<summary>Code (orders.cpp)</summary>

```cpp
// The SPSC ring with the order of each index access as a template parameter:
// ok uses the orders of spsc_ring.hpp, each other variant makes exactly one of
// the four accesses relaxed. The producer (CPU 2) pushes 1..n into 8 slots, the
// consumer (CPU 4) pops n items and counts the ones out of order. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread orders.cpp -o orders
//   ./orders tail_store_relaxed 50000000
//   g++ -std=c++17 -O1 -g -fsanitize=thread -pthread ./orders.cpp -o orders_tsan
//   setarch -R ./orders_tsan tail_store_relaxed 100000
#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <stdexcept>
#include <thread>
#include <utility>

using mo = std::memory_order;

// spsc_ring<T> with the orders of the four index accesses as parameters:
// ts = tail_ store, tl = tail_ refresh load, hs = head_ store, hl = head_ refresh load.
template <typename T, mo ts, mo tl, mo hs, mo hl>
class ring {
    static_assert(std::atomic<uint32_t>::is_always_lock_free);
    static constexpr size_t line = 64;
    static_assert(alignof(T) <= line);

public:
    explicit ring(uint32_t cap) : cap_(cap), mask_(cap - 1), slots_(alloc(cap)) {}

    ~ring() {
        uint32_t t = tail_.load(std::memory_order_relaxed);
        for (uint32_t h = head_.load(std::memory_order_relaxed); h != t; ++h)
            slots_[h & mask_].~T();
        ::operator delete(slots_, std::align_val_t(line));
    }

    template <typename... A>
    bool try_emplace(A &&...a) {
        uint32_t t = tail_.load(std::memory_order_relaxed);
        if (t - head_copy_ == cap_) {
            head_copy_ = head_.load(hl);
            if (t - head_copy_ == cap_) return false;
        }
        new (&slots_[t & mask_]) T(std::forward<A>(a)...);
        tail_.store(t + 1, ts);
        return true;
    }

    bool try_push(const T &v) { return try_emplace(v); }
    bool try_push(T &&v) { return try_emplace(std::move(v)); }

    T *front() {
        uint32_t h = head_.load(std::memory_order_relaxed);
        if (tail_copy_ == h) {
            tail_copy_ = tail_.load(tl);
            if (tail_copy_ == h) return nullptr;
        }
        return &slots_[h & mask_];
    }

    void pop() {
        uint32_t h = head_.load(std::memory_order_relaxed);
        slots_[h & mask_].~T();
        head_.store(h + 1, hs);
    }

    bool try_pop(T &out) {
        T *p = front();
        if (p == nullptr) return false;
        out = std::move(*p);
        pop();
        return true;
    }

private:
    static T *alloc(uint32_t cap) {
        if (cap == 0 || (cap & (cap - 1)) != 0 || cap > (1u << 31))
            throw std::invalid_argument("ring: capacity must be a power of two, at most 2^31");
        size_t bytes = (sizeof(T) * size_t{cap} + line - 1) / line * line;
        return static_cast<T *>(::operator new(bytes, std::align_val_t(line)));
    }

    alignas(line) const uint32_t cap_;
    const uint32_t mask_;
    T *const slots_;
    alignas(line) std::atomic<uint32_t> tail_{0};
    uint32_t head_copy_ = 0;
    alignas(line) std::atomic<uint32_t> head_{0};
    uint32_t tail_copy_ = 0;
};

constexpr mo rel = std::memory_order_release;
constexpr mo acq = std::memory_order_acquire;
constexpr mo rlx = std::memory_order_relaxed;

using ring_ok = ring<uint64_t, rel, acq, rel, acq>;
using ring_ts = ring<uint64_t, rlx, acq, rel, acq>;
using ring_tl = ring<uint64_t, rel, rlx, rel, acq>;
using ring_hs = ring<uint64_t, rel, acq, rlx, acq>;
using ring_hl = ring<uint64_t, rel, acq, rel, rlx>;

// One push and one pop per variant, kept out of line (noinline) and not merged
// with an identical body (no_icf), so each has its own machine code to read.
extern "C" {
[[gnu::noinline, gnu::no_icf]] bool push_ok(ring_ok &r, uint64_t v) { return r.try_push(v); }
[[gnu::noinline, gnu::no_icf]] bool pop_ok(ring_ok &r, uint64_t &v) { return r.try_pop(v); }
[[gnu::noinline, gnu::no_icf]] bool push_tail_store_relaxed(ring_ts &r, uint64_t v) { return r.try_push(v); }
[[gnu::noinline, gnu::no_icf]] bool pop_tail_store_relaxed(ring_ts &r, uint64_t &v) { return r.try_pop(v); }
[[gnu::noinline, gnu::no_icf]] bool push_tail_load_relaxed(ring_tl &r, uint64_t v) { return r.try_push(v); }
[[gnu::noinline, gnu::no_icf]] bool pop_tail_load_relaxed(ring_tl &r, uint64_t &v) { return r.try_pop(v); }
[[gnu::noinline, gnu::no_icf]] bool push_head_store_relaxed(ring_hs &r, uint64_t v) { return r.try_push(v); }
[[gnu::noinline, gnu::no_icf]] bool pop_head_store_relaxed(ring_hs &r, uint64_t &v) { return r.try_pop(v); }
[[gnu::noinline, gnu::no_icf]] bool push_head_load_relaxed(ring_hl &r, uint64_t v) { return r.try_push(v); }
[[gnu::noinline, gnu::no_icf]] bool pop_head_load_relaxed(ring_hl &r, uint64_t &v) { return r.try_pop(v); }
}

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
}

template <typename R>
static void run(const char *name, bool (*push)(R &, uint64_t), bool (*pop)(R &, uint64_t &), uint64_t n) {
    R r(8);
    uint64_t bad = 0;
    std::thread p([&] {
        pin(2);
        for (uint64_t v = 1; v <= n; ++v)
            while (!push(r, v)) {}
    });
    std::thread c([&] {
        pin(4);
        for (uint64_t i = 1; i <= n; ++i) {
            uint64_t v;
            while (!pop(r, v)) {}
            if (v != i) ++bad;
        }
    });
    p.join();
    c.join();
    std::printf("%s n %llu mismatches %llu\n", name, (unsigned long long)n, (unsigned long long)bad);
}

int main(int argc, char **argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: orders <variant> <n>\n");
        return 2;
    }
    const char *v = argv[1];
    uint64_t n = std::strtoull(argv[2], nullptr, 10);
    if (std::strcmp(v, "ok") == 0) run(v, push_ok, pop_ok, n);
    else if (std::strcmp(v, "tail_store_relaxed") == 0) run(v, push_tail_store_relaxed, pop_tail_store_relaxed, n);
    else if (std::strcmp(v, "tail_load_relaxed") == 0) run(v, push_tail_load_relaxed, pop_tail_load_relaxed, n);
    else if (std::strcmp(v, "head_store_relaxed") == 0) run(v, push_head_store_relaxed, pop_head_store_relaxed, n);
    else if (std::strcmp(v, "head_load_relaxed") == 0) run(v, push_head_load_relaxed, pop_head_load_relaxed, n);
    else {
        std::fprintf(stderr, "unknown variant %s\n", v);
        return 2;
    }
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# Runs every variant 10 times under ThreadSanitizer (n = 100000), then 5 times
# natively at -O2 (n = 50000000), all variants once per round. Each run takes
# /tmp/lab.lock so it never overlaps another measurement. One line per run;
# the TSan report of each run is kept in tsan_<variant>_<run>.txt.
vs="ok tail_store_relaxed tail_load_relaxed head_store_relaxed head_load_relaxed"
for i in 1 2 3 4 5 6 7 8 9 10; do
    for v in $vs; do
        out=$(flock /tmp/lab.lock setarch -R ./orders_tsan "$v" 100000 2> "tsan_${v}_$i.txt")
        w=$(grep -c 'WARNING: ThreadSanitizer' "tsan_${v}_$i.txt")
        echo "tsan $v run $i warnings $w mismatches $(echo "$out" | awk '{print $5}')"
    done
done
for i in 1 2 3 4 5; do
    for v in $vs; do
        out=$(flock /tmp/lab.lock ./orders "$v" 50000000)
        echo "native $v run $i mismatches $(echo "$out" | awk '{print $5}')"
    done
done
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# Reads the lines of run.sh on stdin and prints, per variant, how many TSan
# runs reported at least one data race and how many items came out of order.
import sys

tsan, native = {}, {}
for line in sys.stdin:
    f = line.split()
    if f[0] == "tsan":
        tsan.setdefault(f[1], []).append((int(f[5]), int(f[7])))
    elif f[0] == "native":
        native.setdefault(f[1], []).append(int(f[5]))

print(f"{'variant':<20}{'tsan runs':>11}{'with race':>11}{'warnings':>10}{'mismatch':>10}"
      f"{'native runs':>13}{'mismatch':>10}")
for v in tsan:
    w = [a for a, _ in tsan[v]]
    rng = f"{min(w)}-{max(w)}"
    print(f"{v:<20}{len(w):>11}{sum(1 for a in w if a > 0):>11}{rng:>10}"
          f"{sum(b for _, b in tsan[v]):>10}{len(native[v]):>13}{sum(native[v]):>10}")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread orders.cpp -o orders
g++ -std=c++17 -O1 -g -fsanitize=thread -pthread ./orders.cpp -o orders_tsan
./run.sh > runs.txt
cat runs.txt
# -> tsan ok run 1 warnings 0 mismatches 0
# -> tsan tail_store_relaxed run 1 warnings 2 mismatches 0
# -> tsan tail_load_relaxed run 1 warnings 2 mismatches 0
# -> tsan head_store_relaxed run 1 warnings 2 mismatches 0
# -> tsan head_load_relaxed run 1 warnings 2 mismatches 0
# -> tsan ok run 2 warnings 0 mismatches 0
# -> tsan tail_store_relaxed run 2 warnings 2 mismatches 0
# -> tsan tail_load_relaxed run 2 warnings 2 mismatches 0
# -> tsan head_store_relaxed run 2 warnings 2 mismatches 0
# -> tsan head_load_relaxed run 2 warnings 2 mismatches 0
# -> tsan ok run 3 warnings 0 mismatches 0
# -> tsan tail_store_relaxed run 3 warnings 2 mismatches 0
# -> tsan tail_load_relaxed run 3 warnings 2 mismatches 0
# -> tsan head_store_relaxed run 3 warnings 2 mismatches 0
# -> tsan head_load_relaxed run 3 warnings 2 mismatches 0
# -> tsan ok run 4 warnings 0 mismatches 0
# -> tsan tail_store_relaxed run 4 warnings 2 mismatches 0
# -> tsan tail_load_relaxed run 4 warnings 2 mismatches 0
# -> tsan head_store_relaxed run 4 warnings 2 mismatches 0
# -> tsan head_load_relaxed run 4 warnings 2 mismatches 0
# -> tsan ok run 5 warnings 0 mismatches 0
# -> tsan tail_store_relaxed run 5 warnings 2 mismatches 0
# -> tsan tail_load_relaxed run 5 warnings 2 mismatches 0
# -> tsan head_store_relaxed run 5 warnings 2 mismatches 0
# -> tsan head_load_relaxed run 5 warnings 2 mismatches 0
# -> tsan ok run 6 warnings 0 mismatches 0
# -> tsan tail_store_relaxed run 6 warnings 2 mismatches 0
# -> tsan tail_load_relaxed run 6 warnings 2 mismatches 0
# -> tsan head_store_relaxed run 6 warnings 2 mismatches 0
# -> tsan head_load_relaxed run 6 warnings 2 mismatches 0
# -> tsan ok run 7 warnings 0 mismatches 0
# -> tsan tail_store_relaxed run 7 warnings 2 mismatches 0
# -> tsan tail_load_relaxed run 7 warnings 2 mismatches 0
# -> tsan head_store_relaxed run 7 warnings 2 mismatches 0
# -> tsan head_load_relaxed run 7 warnings 2 mismatches 0
# -> tsan ok run 8 warnings 0 mismatches 0
# -> tsan tail_store_relaxed run 8 warnings 2 mismatches 0
# -> tsan tail_load_relaxed run 8 warnings 2 mismatches 0
# -> tsan head_store_relaxed run 8 warnings 2 mismatches 0
# -> tsan head_load_relaxed run 8 warnings 2 mismatches 0
# -> tsan ok run 9 warnings 0 mismatches 0
# -> tsan tail_store_relaxed run 9 warnings 2 mismatches 0
# -> tsan tail_load_relaxed run 9 warnings 2 mismatches 0
# -> tsan head_store_relaxed run 9 warnings 2 mismatches 0
# -> tsan head_load_relaxed run 9 warnings 2 mismatches 0
# -> tsan ok run 10 warnings 0 mismatches 0
# -> tsan tail_store_relaxed run 10 warnings 2 mismatches 0
# -> tsan tail_load_relaxed run 10 warnings 2 mismatches 0
# -> tsan head_store_relaxed run 10 warnings 2 mismatches 0
# -> tsan head_load_relaxed run 10 warnings 2 mismatches 0
# -> native ok run 1 mismatches 0
# -> native tail_store_relaxed run 1 mismatches 0
# -> native tail_load_relaxed run 1 mismatches 0
# -> native head_store_relaxed run 1 mismatches 0
# -> native head_load_relaxed run 1 mismatches 0
# -> native ok run 2 mismatches 0
# -> native tail_store_relaxed run 2 mismatches 0
# -> native tail_load_relaxed run 2 mismatches 0
# -> native head_store_relaxed run 2 mismatches 0
# -> native head_load_relaxed run 2 mismatches 0
# -> native ok run 3 mismatches 0
# -> native tail_store_relaxed run 3 mismatches 0
# -> native tail_load_relaxed run 3 mismatches 0
# -> native head_store_relaxed run 3 mismatches 0
# -> native head_load_relaxed run 3 mismatches 0
# -> native ok run 4 mismatches 0
# -> native tail_store_relaxed run 4 mismatches 0
# -> native tail_load_relaxed run 4 mismatches 0
# -> native head_store_relaxed run 4 mismatches 0
# -> native head_load_relaxed run 4 mismatches 0
# -> native ok run 5 mismatches 0
# -> native tail_store_relaxed run 5 mismatches 0
# -> native tail_load_relaxed run 5 mismatches 0
# -> native head_store_relaxed run 5 mismatches 0
# -> native head_load_relaxed run 5 mismatches 0
python3 sum.py < runs.txt
# -> variant               tsan runs  with race  warnings  mismatch  native runs  mismatch
# -> ok                           10          0       0-0         0            5         0
# -> tail_store_relaxed           10         10       2-2         0            5         0
# -> tail_load_relaxed            10         10       2-2         0            5         0
# -> head_store_relaxed           10         10       2-2         0            5         0
# -> head_load_relaxed            10         10       2-2         0            5         0
for v in tail_store_relaxed tail_load_relaxed head_store_relaxed head_load_relaxed; do echo "== $v"; grep --no-group-separator -m2 -A1 -E '^  (Read|Write|Previous (read|write)) of size 8' tsan_${v}_1.txt | sed -E 's/ring<[^>]*>::/ring<...>::/; s/ \(orders_tsan\+0x[0-9a-f]+\)$//'; done
# -> == tail_store_relaxed
# ->   Read of size 8 at 0x7b1000000000 by thread T2:
# ->     #0 ring<...>::try_pop(unsigned long&) orders.cpp:76
# ->   Previous write of size 8 at 0x7b1000000000 by thread T1:
# ->     #0 bool ring<...>::try_emplace<unsigned long const&>(unsigned long const&) orders.cpp:50
# -> == tail_load_relaxed
# ->   Read of size 8 at 0x7b1000000000 by thread T2:
# ->     #0 ring<...>::try_pop(unsigned long&) orders.cpp:76
# ->   Previous write of size 8 at 0x7b1000000000 by thread T1:
# ->     #0 bool ring<...>::try_emplace<unsigned long const&>(unsigned long const&) orders.cpp:50
# -> == head_store_relaxed
# ->   Write of size 8 at 0x7b1000000000 by thread T1:
# ->     #0 bool ring<...>::try_emplace<unsigned long const&>(unsigned long const&) orders.cpp:50
# ->   Previous read of size 8 at 0x7b1000000000 by thread T2:
# ->     #0 ring<...>::try_pop(unsigned long&) orders.cpp:76
# -> == head_load_relaxed
# ->   Write of size 8 at 0x7b1000000000 by thread T1:
# ->     #0 bool ring<...>::try_emplace<unsigned long const&>(unsigned long const&) orders.cpp:50
# ->   Previous read of size 8 at 0x7b1000000000 by thread T2:
# ->     #0 ring<...>::try_pop(unsigned long&) orders.cpp:76
```

</details>

ThreadSanitizer báo race ở cả 10 lần chạy của mỗi bản `relaxed`, và không báo lần nào với bản `ok`. Mọi cảnh báo nằm ở hai dòng của `orders.cpp`. Dòng 50 của `orders.cpp` là placement new trong `try_emplace`, lần producer ghi ô. Dòng 76 của `orders.cpp` là `out = std::move(*p)` trong `try_pop`, lần consumer đọc ô. Thứ tự của hai lần truy cập cho biết cặp nào bị gãy:

- **Thiếu cặp `tail_`.** ThreadSanitizer thấy lần đọc của consumer (`Read ... by thread T2`) sau lần ghi của producer (`Previous write ... by thread T1`). Không có cặp release, acquire trên `tail_` thì lần dựng phần tử không xảy ra trước lần đọc ô. Consumer có thể đọc ô trước khi phần tử nằm trong đó.
- **Thiếu cặp `head_`.** Thứ tự đảo lại: lần ghi của producer (`Write ... by thread T1`) đến sau lần đọc của consumer. Đó là lần producer ghi lại ô 0 ở vòng sau của ring, trong khi consumer có thể còn đang đọc phần tử cũ.

Thế nhưng 5 lần chạy thường của mỗi bản, mỗi lần 50000000 phần tử, không sai phần tử nào. Mã máy giải thích vì sao. Phần dưới compile lại chương trình ở trên cho x86-64 và ARM64, rồi so mã máy của từng hàm push và pop bằng `diff`. Script đi kèm lọc một hàm ra khỏi output của objdump. Bản ARM64 được build trong container `ubuntu:22.04` bằng lệnh `docker` ở Output. Lệnh đó cài `g++-aarch64-linux-gnu` bằng `apt-get`, nên cần mạng, và có thể cài một bản mới hơn bản in ở Output.

<details>
<summary>Code (fn.sh)</summary>

```bash
#!/bin/bash
# Reads objdump -d output on stdin and prints the instructions of function $1
# without the address column, with jump targets cut to <+offset> and without
# the alignment padding after the last ret, so the machine code of two
# functions can be compared with diff.
sed -n "/^[0-9a-f]* <$1>:\$/,/^\$/p" |
    sed -E '1d; /^$/d; s/^ *[0-9a-f]+:\t//; s/[0-9a-f]+ <[^>+]*(\+0x[0-9a-f]+)?>/<\1>/' |
    awk '{ l[NR] = $0 } /^ret/ { r = NR } END { for (i = 1; i <= r; i++) print l[i] }'
```

</details>

<details>
<summary>Output</summary>

```bash
chmod +x fn.sh
g++ -std=c++17 -O2 -c orders.cpp -o orders.o && objdump -d --no-show-raw-insn -M intel orders.o > x86.txt
sed -n '/<push_ok>:$/,/^$/p' x86.txt
# -> 0000000000000000 <push_ok>:
# ->        0:       endbr64
# ->        4:       mov    eax,DWORD PTR [rdi+0x40]
# ->        7:       mov    edx,eax
# ->        9:       sub    edx,DWORD PTR [rdi+0x44]
# ->        c:       cmp    edx,DWORD PTR [rdi]
# ->        e:       je     30 <push_ok+0x30>
# ->       10:       mov    rdx,QWORD PTR [rdi+0x8]
# ->       14:       mov    ecx,eax
# ->       16:       and    ecx,DWORD PTR [rdi+0x4]
# ->       19:       add    eax,0x1
# ->       1c:       mov    QWORD PTR [rdx+rcx*8],rsi
# ->       20:       mov    DWORD PTR [rdi+0x40],eax
# ->       23:       mov    eax,0x1
# ->       28:       ret
# ->       29:       nop    DWORD PTR [rax+0x0]
# ->       30:       mov    edx,DWORD PTR [rdi+0x80]
# ->       36:       mov    ecx,eax
# ->       38:       sub    ecx,edx
# ->       3a:       mov    DWORD PTR [rdi+0x44],edx
# ->       3d:       cmp    ecx,DWORD PTR [rdi]
# ->       3f:       jne    10 <push_ok+0x10>
# ->       41:       xor    eax,eax
# ->       43:       ret
# ->       44:       data16 cs nop WORD PTR [rax+rax*1+0x0]
# ->       4f:       nop
# ->
diff <(./fn.sh push_ok < x86.txt) <(./fn.sh push_tail_store_relaxed < x86.txt) && echo same
# -> 9d8
# -> < and    ecx,DWORD PTR [rdi+0x4]
# -> 10a10
# -> > and    ecx,DWORD PTR [rdi+0x4]
diff <(./fn.sh push_ok < x86.txt) <(./fn.sh push_head_load_relaxed < x86.txt) && echo same
# -> 18d17
# -> < sub    ecx,edx
# -> 19a19
# -> > sub    ecx,edx
sed -n '/<pop_ok>:$/,/^$/p' x86.txt
# -> 0000000000000050 <pop_ok>:
# ->       50:       endbr64
# ->       54:       mov    eax,DWORD PTR [rdi+0x80]
# ->       5a:       cmp    eax,DWORD PTR [rdi+0x84]
# ->       60:       je     90 <pop_ok+0x40>
# ->       62:       mov    rdx,QWORD PTR [rdi+0x8]
# ->       66:       and    eax,DWORD PTR [rdi+0x4]
# ->       69:       lea    rax,[rdx+rax*8]
# ->       6d:       test   rax,rax
# ->       70:       je     9d <pop_ok+0x4d>
# ->       72:       mov    rax,QWORD PTR [rax]
# ->       75:       mov    QWORD PTR [rsi],rax
# ->       78:       mov    eax,DWORD PTR [rdi+0x80]
# ->       7e:       add    eax,0x1
# ->       81:       mov    DWORD PTR [rdi+0x80],eax
# ->       87:       mov    eax,0x1
# ->       8c:       ret
# ->       8d:       nop    DWORD PTR [rax]
# ->       90:       mov    edx,DWORD PTR [rdi+0x40]
# ->       93:       mov    DWORD PTR [rdi+0x84],edx
# ->       99:       cmp    eax,edx
# ->       9b:       jne    62 <pop_ok+0x12>
# ->       9d:       xor    eax,eax
# ->       9f:       ret
# ->
diff <(./fn.sh pop_ok < x86.txt) <(./fn.sh pop_tail_load_relaxed < x86.txt) && echo same
# -> same
diff <(./fn.sh pop_ok < x86.txt) <(./fn.sh pop_head_store_relaxed < x86.txt) && echo same
# -> same
docker run --rm -v "$PWD":/w -w /w ubuntu:22.04 bash -c 'apt-get update -qq && apt-get install -y -qq g++-aarch64-linux-gnu >/dev/null 2>&1 && aarch64-linux-gnu-g++ --version | head -1 && aarch64-linux-gnu-g++ -std=c++17 -O2 -c orders.cpp -o orders_arm.o && aarch64-linux-gnu-objdump -d --no-show-raw-insn orders_arm.o > arm.txt'
# -> aarch64-linux-gnu-g++ (Ubuntu 11.4.0-1ubuntu1~22.04.4) 11.4.0
sed -n '/<push_ok>:$/,/^$/p' arm.txt
# -> 0000000000000000 <push_ok>:
# ->        0:       add     x4, x0, #0x40
# ->        4:       ldr     w2, [x4]
# ->        8:       ldr     w3, [x0, #68]
# ->        c:       ldr     w5, [x0]
# ->       10:       sub     w3, w2, w3
# ->       14:       cmp     w3, w5
# ->       18:       b.eq    3c <push_ok+0x3c>  // b.none
# ->       1c:       ldr     w5, [x0, #4]
# ->       20:       add     w3, w2, #0x1
# ->       24:       ldr     x0, [x0, #8]
# ->       28:       and     w2, w2, w5
# ->       2c:       str     x1, [x0, x2, lsl #3]
# ->       30:       stlr    w3, [x4]
# ->       34:       mov     w0, #0x1                        // #1
# ->       38:       ret
# ->       3c:       add     x3, x0, #0x80
# ->       40:       ldar    w3, [x3]
# ->       44:       ldr     w5, [x0]
# ->       48:       sub     w6, w2, w3
# ->       4c:       str     w3, [x0, #68]
# ->       50:       cmp     w6, w5
# ->       54:       b.ne    1c <push_ok+0x1c>  // b.any
# ->       58:       mov     w0, #0x0                        // #0
# ->       5c:       ret
# ->
diff <(./fn.sh push_ok < arm.txt) <(./fn.sh push_tail_store_relaxed < arm.txt) && echo same
# -> 13c13
# -> < stlr  w3, [x4]
# -> ---
# -> > str   w3, [x4]
diff <(./fn.sh push_ok < arm.txt) <(./fn.sh push_head_load_relaxed < arm.txt) && echo same
# -> 16,21c16,20
# -> < add   x3, x0, #0x80
# -> < ldar  w3, [x3]
# -> < ldr   w5, [x0]
# -> < sub   w6, w2, w3
# -> < str   w3, [x0, #68]
# -> < cmp   w6, w5
# -> ---
# -> > add   x5, x0, #0x80
# -> > ldr   w5, [x5]
# -> > sub   w6, w2, w5
# -> > str   w5, [x0, #68]
# -> > cmp   w6, w3
sed -n '/<pop_ok>:$/,/^$/p' arm.txt
# -> 0000000000000060 <pop_ok>:
# ->       60:       add     x3, x0, #0x80
# ->       64:       ldr     w2, [x3]
# ->       68:       ldr     w4, [x0, #132]
# ->       6c:       cmp     w2, w4
# ->       70:       b.eq    a4 <pop_ok+0x44>  // b.none
# ->       74:       ldr     w4, [x0, #4]
# ->       78:       ldr     x0, [x0, #8]
# ->       7c:       and     w2, w2, w4
# ->       80:       add     x4, x0, x2, lsl #3
# ->       84:       cbz     x4, b8 <pop_ok+0x58>
# ->       88:       ldr     x0, [x0, x2, lsl #3]
# ->       8c:       str     x0, [x1]
# ->       90:       ldr     w0, [x3]
# ->       94:       add     w0, w0, #0x1
# ->       98:       stlr    w0, [x3]
# ->       9c:       mov     w0, #0x1                        // #1
# ->       a0:       ret
# ->       a4:       add     x4, x0, #0x40
# ->       a8:       ldar    w4, [x4]
# ->       ac:       str     w4, [x0, #132]
# ->       b0:       cmp     w2, w4
# ->       b4:       b.ne    74 <pop_ok+0x14>  // b.any
# ->       b8:       mov     w0, #0x0                        // #0
# ->       bc:       ret
# ->
diff <(./fn.sh pop_ok < arm.txt) <(./fn.sh pop_tail_load_relaxed < arm.txt) && echo same
# -> 19c19
# -> < ldar  w4, [x4]
# -> ---
# -> > ldr   w4, [x4]
diff <(./fn.sh pop_ok < arm.txt) <(./fn.sh pop_head_store_relaxed < arm.txt) && echo same
# -> 15c15
# -> < stlr  w0, [x3]
# -> ---
# -> > str   w0, [x3]
```

</details>

- **x86-64: order không đổi lệnh nào.** Ở `push_ok`, lệnh ghi ô là `1c: mov QWORD PTR [rdx+rcx*8],rsi`. Lệnh ghi `tail_` với `release` là `20: mov DWORD PTR [rdi+0x40],eax`, lệnh đọc lại `head_` với `acquire` là `30: mov edx,DWORD PTR [rdi+0x80]`. Cả hai là `mov` thường, không có fence hay `lock`. Mỗi bản `relaxed` của push chỉ đổi chỗ hai lệnh liền nhau. `push_tail_store_relaxed` đổi `and ecx,DWORD PTR [rdi+0x4]` với `add eax,0x1`, còn `push_head_load_relaxed` đổi `sub ecx,edx` với lần ghi `head_copy_` (`mov DWORD PTR [rdi+0x44],edx`). Mọi lần đọc ghi vẫn là cùng lệnh và theo cùng thứ tự. Hai bản `relaxed` của pop giống hệt `pop_ok` (`same`).
- **ARM64: order chọn lệnh.** `push_ok` ghi `tail_` bằng `30: stlr w3, [x4]` và đọc lại `head_` bằng `40: ldar w3, [x3]`. `pop_ok` ghi `head_` bằng `98: stlr w0, [x3]` và đọc lại `tail_` bằng `a8: ldar w4, [x4]`. Mỗi bản `relaxed` đổi đúng lệnh tương ứng thành `str` hay `ldr`. Riêng ở `push_head_load_relaxed`, GCC còn bỏ một lần đọc `cap_`. Sau `ldar`, `push_ok` đọc lại `cap_` (`44: ldr w5, [x0]`) rồi so bằng `cmp w6, w5`. Bản `relaxed` so bằng `cmp w6, w3`, với `w3` là `t - head_copy_` đã tính ở lệnh `10`, trên nhánh này bằng đúng `cap_`.

Chuẩn không đòi lần đọc lại `cap_` đó. `cap_` là `const uint32_t` như ở [dòng 117](code/spsc_ring.hpp#L117) của lớp, và sửa một đối tượng `const` là undefined behavior: "Any attempt to modify ... a const object ... during its lifetime ... results in undefined behavior" (N4861 [[dcl.type.cv]](https://timsong-cpp.github.io/cppwp/n4861/dcl.type.cv#4) đoạn 4). Compiler vì vậy được coi `cap_` không đổi, dù trước đó có load `acquire` hay không. Đọc lại `cap_` sau `ldar` là lựa chọn của GCC 11.4, không phải điều chuẩn bắt buộc.

Trên x86-64, CPU vốn không cho lần đọc ghi phía trước chạy sau một lần ghi, và không cho lần đọc ghi phía sau chạy trước một lần đọc ([release.md mục 3](../../../../memory-order/types/release/release.md), [acquire.md mục 3](../../../../memory-order/types/acquire/acquire.md)). Order chỉ còn giới hạn những gì compiler được dời. Ở hai hàm này compiler chỉ đổi chỗ hai lệnh liền nhau, và mọi lần đọc ghi bộ nhớ vẫn giữ thứ tự cũ. Vì vậy chạy thử trên x86-64 không lộ lỗi thiếu order. ThreadSanitizer kiểm theo quan hệ happens-before của C++, không theo thứ tự lệnh mà CPU x86-64 thật sự thực thi, nên ở lab nó bắt được lỗi ở cả 10 trên 10 lần chạy của mỗi bản.

## 4. Bản sao chỉ số

### 4.1. Thuật toán

Ở push và pop của [ring-buffer.md mục 5.1](../../ring-buffer.md), mỗi push đọc `head` và mỗi pop đọc `tail`. Mỗi lần đọc một chỉ số mà bên kia vừa ghi là một lần cache line của chỉ số đó chuyển từ core kia sang ([mesi.md mục 8.3](../../../../../memory/cache/coherence/mesi/mesi.md)). Bản sao chỉ số bớt các lần đọc đó:

- **Mỗi bên giữ một bản sao.** Producer giữ `head_copy_`, giá trị `head` nó đọc lần gần nhất. Consumer giữ `tail_copy_`, giá trị `tail` nó đọc lần gần nhất. Bản sao là biến thường, vì chỉ một thread đọc ghi nó.
- **Chỉ đọc chỉ số thật khi bản sao báo đầy hay rỗng.** Push kiểm `t - head_copy_ == cap_`. Chỉ khi bản sao báo đầy, producer mới đọc `head_` thật bằng `acquire`, ghi vào bản sao, rồi kiểm lại. Pop làm tương tự với `tail_copy_ == h`.

Hình dưới vẽ lúc bản sao của producer báo đầy, trong khi ring thật còn 4 ô trống:

<p align="center">
  <img src="images/shadow_copy.svg" alt="Ring 8 ô. Producer có tail bằng 17 và bản sao head_copy_ bằng 9, nên thấy 8 phần tử, tức ring đầy. Head thật đã là 13, nên ring chỉ có 4 phần tử. Producer đọc lại head và thấy 4 ô trống">
</p>

Bản sao cũ không làm hỏng ring. Bản sao là một giá trị `head` đã có trước đây, mà `head` chỉ tăng, nên bản sao không lớn hơn `head` hiện tại. Vì vậy `t - head_copy_` không nhỏ hơn số phần tử thật, và bản sao chỉ có thể báo thiếu chỗ trống, không báo thừa (mục 2.1). Giá của một bản sao cũ là một lần đọc lại, không phải một phần tử bị ghi đè.

Lần đọc lại phải là `acquire`. Giả sử producer đọc được `head = 13` như trong hình. Lần ghi 13 của consumer là `release`, và nó đứng sau mọi lần consumer đọc và hủy phần tử ở các chỉ số tới 12. Các lần đọc đó vì vậy xảy ra trước mọi lần producer ghi lại những ô ấy. Điều này đúng cả với các lần push về sau chỉ dùng bản sao mà không đọc `head_` nữa.

Lớp ở đây so bản sao bằng `==`, còn folly so bằng `>=` hay phép trừ. Comment của folly giải thích: bản sao chỉ được làm mới trong `write()`, `read()` và `frontPtr()`. Nếu chỉ số của mình tăng bằng đường khác, bản sao có thể tụt lại phía sau, và "equality would then never match again and the cache would be trusted forever after it stopped meaning anything" ([`ProducerConsumerQueue.h`, dòng 93-99](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/ProducerConsumerQueue.h#L93-L99)). Trong lớp ở đây, `head` chỉ tăng qua `pop()` sau khi `front()` đã trả về một phần tử, hay qua `try_pop_n`, hàm cắt `n` theo `tail_copy_ - h` ([dòng 98](code/spsc_ring.hpp#L98)). Cả hai đường giữ `tail_copy_ - h` trong khoảng 0 tới `cap`, nên `==` là đủ. Phía producer đối xứng: `tail` chỉ tăng sau phép kiểm, hay theo số ô trống mà `try_push_n` đã cắt.

Gọi `pop()` khi `front()` chưa trả về phần tử thì `head` vượt qua `tail_copy_`, và phép so `==` không bao giờ khớp lại. Chương trình dưới đây làm đúng lỗi đó trên một thread, với kiểu `record` của lab mục 2.3. Nó gọi `pop()` trên ring 4 ô còn rỗng, rồi một lần push, sáu cặp `front()` và `pop()`, và một lần `try_pop_n(out, 4)`. Gọi `~T()` trên một ô không chứa đối tượng nào, hay đọc ô đó, là undefined behavior. Output là những gì bản build GCC 11.4 với `-O2` đã làm, không phải điều ngôn ngữ hứa.

<details>
<summary>Code</summary>

```cpp
// Calls pop() on an empty spsc_ring<record> of 4 slots, without a front()
// that returned an item, then shows what the consumer side does next: front()
// returns a slot on an empty ring, and keeps doing so after one push and six
// pops, and try_pop_n takes 4 items from a ring that got 1. The record type is
// the one of stress.cpp: made counts constructions, gone destructions.
// Running ~T() on a slot that holds no object, or reading such a slot, is
// undefined behavior: the Output shows what this build (GCC 11.4, -O2) did,
// not what the language promises. The program never prints a value read from
// such a slot. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra pop_empty.cpp -o pop_empty && ./pop_empty
#include <atomic>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <string>

#include "code/spsc_ring.hpp"

std::atomic<uint64_t> made{0}, gone{0};

std::string make_text(uint64_t seq) { return "log record number " + std::to_string(seq); }

struct record {
    uint64_t seq = 0;
    std::string text;

    record() noexcept { made.fetch_add(1, std::memory_order_relaxed); }
    explicit record(uint64_t s) : seq(s), text(make_text(s)) {
        made.fetch_add(1, std::memory_order_relaxed);
    }
    // try_push_n needs a noexcept copy: a failed allocation here ends the program.
    record(const record &o) noexcept : seq(o.seq), text(o.text) {
        made.fetch_add(1, std::memory_order_relaxed);
    }
    record(record &&o) noexcept : seq(o.seq), text(std::move(o.text)) {
        made.fetch_add(1, std::memory_order_relaxed);
    }
    record &operator=(record &&o) noexcept {
        seq = o.seq;
        text = std::move(o.text);
        return *this;
    }
    ~record() { gone.fetch_add(1, std::memory_order_relaxed); }
};

void show(const char *call) {
    uint64_t m = made.load(std::memory_order_relaxed), g = gone.load(std::memory_order_relaxed);
    std::printf("%-36s made=%2" PRIu64 " gone=%2" PRIu64 " live=%" PRId64 "\n", call, m, g,
                int64_t(m - g));
}

const char *what(const record *p) { return p == nullptr ? "nullptr" : "an element"; }

int main() {
    // Neither r nor out is destroyed. The ring's destructor would run ~T()
    // from head_ = 11 through the 2^32 wrap up to tail_ = 1, and out[1] ends up
    // holding the text pointer of record 1, which the fourth pop already freed.
    auto *r = new spsc_ring<record>(4);
    char call[64];
    show("spsc_ring<record>(4), empty");

    r->pop();
    show("pop() on the empty ring");
    std::printf("front() on the empty ring -> %s\n", what(r->front()));

    bool ok = r->try_emplace(uint64_t{1});
    std::snprintf(call, sizeof call, "try_emplace(1) -> %s", ok ? "true" : "false");
    show(call);

    for (int k = 1; k <= 6; ++k) {
        const char *f = what(r->front());
        r->pop();
        std::snprintf(call, sizeof call, "front() -> %s, pop() #%d", f, k);
        show(call);
    }

    auto *out = new record[4];
    show("new record[4]");
    uint32_t got = r->try_pop_n(out, 4);
    std::snprintf(call, sizeof call, "try_pop_n(out, 4) -> %u", got);
    show(call);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ --version | head -1
# -> g++ (Ubuntu 11.4.0-1ubuntu1~22.04.5) 11.4.0
g++ -std=c++17 -O2 -Wall -Wextra pop_empty.cpp -o pop_empty
./pop_empty | tee pop_empty_1.txt
# -> spsc_ring<record>(4), empty          made= 0 gone= 0 live=0
# -> pop() on the empty ring              made= 0 gone= 1 live=-1
# -> front() on the empty ring -> an element
# -> try_emplace(1) -> true               made= 1 gone= 1 live=0
# -> front() -> an element, pop() #1      made= 1 gone= 2 live=-1
# -> front() -> an element, pop() #2      made= 1 gone= 3 live=-2
# -> front() -> an element, pop() #3      made= 1 gone= 4 live=-3
# -> front() -> an element, pop() #4      made= 1 gone= 5 live=-4
# -> front() -> an element, pop() #5      made= 1 gone= 6 live=-5
# -> front() -> an element, pop() #6      made= 1 gone= 7 live=-6
# -> new record[4]                        made= 5 gone= 7 live=-2
# -> try_pop_n(out, 4) -> 4               made= 5 gone=11 live=-6
./pop_empty > pop_empty_2.txt && cmp pop_empty_1.txt pop_empty_2.txt && echo identical
# -> identical
```

</details>

Theo từng dòng của Output:

- **`pop()` trên ring rỗng hủy một đối tượng không tồn tại.** [Dòng 79-81](code/spsc_ring.hpp#L79-L81) không kiểm gì. Nó gọi `~T()` trên ô 0, nơi chưa có phần tử nào, rồi ghi `head = 1`. `gone` thành 1 trong khi `made` vẫn là 0. Lúc này `tail - head` tính theo modulo $2^{32}$ là $2^{32} - 1$, nên bất biến $0 \le \texttt{tail} - \texttt{head} \le \texttt{cap}$ của mục 2.1 đã gãy.
- **`front()` không còn trả `nullptr`.** `tail_copy_` vẫn là 0, còn `h` từ 1 trở đi, nên phép so `tail_copy_ == h` ở [dòng 70](code/spsc_ring.hpp#L70) không khớp lần nào. Consumer không đọc lại `tail` nữa, và `front()` trả một ô ở cả bảy lần gọi, kể cả trên ring rỗng. Sau một lần push và sáu lần pop, `gone` là 7 trong khi `made` chỉ là 1.
- **`try_pop_n` lấy 4 phần tử từ ring chỉ nhận 1.** `new record[4]` dựng bốn phần tử của `out`, nên `made` lên 5. Với `h = 7`, phép so `tail_copy_ - h < n` ở [dòng 97](code/spsc_ring.hpp#L97) tính $0 - 7 = 2^{32} - 7$, không nhỏ hơn 4, nên hàm không đọc lại `tail`. [Dòng 98](code/spsc_ring.hpp#L98) giữ `n = 4`, và `gone` lên 11.

Chương trình cố ý không hủy ring và mảng `out`. Destructor của ring sẽ gọi `~T()` từ `head = 11` qua mốc tràn tới `tail = 1` ([dòng 29-31](code/spsc_ring.hpp#L29-L31)), tức $2^{32} - 10$ lần. Lần pop thứ tư đã hủy phần tử 1 ở ô 0, rồi `try_pop_n` move ô đó vào `out[1]`. `out[1]` vì vậy giữ con trỏ tới một chuỗi đã bị giải phóng, và hủy `out` sẽ giải phóng nó lần nữa. Hai lần chạy in giống hệt nhau (`identical`), nhưng kết quả này không được bảo đảm. Với byte khác trong một ô chưa từng có phần tử, `~T()` của `std::string` có thể giải phóng một con trỏ rác.

Đây đúng là trường hợp comment của folly nói tới: bản sao được tin mãi sau khi nó hết đúng. Với lớp ở đây, chỉ gọi `pop()` sau khi `front()` trả về một phần tử, hoặc dùng `try_pop`.

### 4.2. Số lần đọc lại

Chương trình dưới đây chuyển các số 1 tới n qua ring 1024 ô theo 13 cách xếp biến, và đếm trạng thái bên trong của từng bên:

- **`p_load` và `p_full`**: số lần producer đọc `head` thật cho mỗi phần tử, và số lần trong đó vẫn thấy ring đầy.
- **`c_load` và `c_empty`**: hai số tương ứng của consumer với `tail`.
- **`p_room` và `c_room`**: số ô trống trung bình mà một lần đọc lại của producer tìm thấy, chỉ tính các lần tìm được chỗ. `c_room` là số phần tử trung bình mà một lần đọc lại của consumer tìm thấy.
- **`vs_copies`**: thời gian mỗi phần tử của ring đó chia cho thời gian của ring `copies` ở cùng chế độ chạy.

Ring `copies` xếp biến như lớp ring và chạy logic của `try_push`, `front()` và `pop()`. `one_line` và `two_lines` chạy code của [ring-buffer.md mục 5.1](../../ring-buffer.md), không có bản sao, với hai chỉ số chung một line hay mỗi chỉ số một line. Bốn ring `copies_inline`, `copies_int`, `copies_apart` và `copies_wide` mỗi ring đổi đúng một điểm của `copies` cho giống chương trình ở [mesi.md mục 8.3](../../../../../memory/cache/coherence/mesi/mesi.md). Sáu ring còn lại dùng ở mục 5. Mỗi push và pop là một hàm không inline (`noipa`), trừ ở `copies_inline`, nên mỗi lần gọi đọc lại các trường của ring từ bộ nhớ.

Output có ba phần:

- **Phần 1** chạy mỗi ring 7 lần với n = 100000000, hai bên chạy hết tốc độ (chế độ `balanced`). Mỗi vòng chạy thêm chương trình của mesi.md mục 8.3, không sửa gì, ở cách 3 là cách có bản sao (dòng `mesi_way3`). Để chạy lại phần này, lưu khối Code của mesi.md mục 8.3 thành `spsc_ring.cpp` cạnh `layout.cpp`.
- **Phần 2** cho một bên chạy thêm một vòng tính 30 bước cho mỗi phần tử, với n = 20000000 (chế độ `producer_slow` và `consumer_slow`). Cột `minus_work` là thời gian mỗi phần tử trừ thời gian của vòng tính khi chạy một mình (dòng `work alone`).
- **Phần PMU** đếm sự kiện PMU riêng cho từng thread, ở năm ring trong chế độ `balanced` và ở `copies`, `copies_apart` trong hai chế độ có bên chậm.

<details>
<summary>Code (layout.cpp)</summary>

```cpp
// Passes 1..n from a producer on CPU 2 to a consumer on CPU 4 through a ring of
// 1024 slots in one of thirteen layouts, and prints ns per item and six
// counts: per item, the producer's loads of the real head and how many of them
// still found the ring full, the same for the consumer and the real tail; and
// per load that found room, the mean free slots the producer saw (p_room) and
// the mean items the consumer saw (c_room). The consumer checks that the sum
// is n(n+1)/2. Rings with copies run push_copy/pop_copy, the logic of try_push
// and front/pop of code/spsc_ring.hpp; one_line and two_lines run push_plain/
// pop_plain, the hub's two-index code, which loads the other index every call.
// Every push and pop is a separate noipa function (not inlined, not cloned)
// per layout, so every call loads the ring's fields from memory; only
// copies_inline lets the compiler inline them into the two loops. ns per item
// is the consumer's time from leaving the start barrier to its last pop,
// divided by n. Every ring is placed so that its tail starts a 128-byte
// aligned block. w is the length of an arithmetic loop that the slow side
// runs once per item. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread layout.cpp -o layout
//   ./layout layout                                 (field offsets per ring)
//   ./layout ring copies balanced 100000000 0 1     (mode, regime, n, w, run)
//   ./layout work 30 20000000 1                     (w, calls, run)
#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <new>
#include <thread>
#include <type_traits>
#include <utility>

template <typename S>
struct ro_fields {
    const uint32_t cap;
    const uint32_t mask;
    S *const slots;
};

using index_t = std::atomic<uint32_t>;

struct one_line {
    using slot = uint64_t;
    alignas(64) ro_fields<slot> ro;
    alignas(64) index_t tail{0};
    index_t head{0};
    explicit one_line(ro_fields<slot> f) : ro(f) {}
};

struct two_lines {
    using slot = uint64_t;
    alignas(64) ro_fields<slot> ro;
    alignas(64) index_t tail{0};
    alignas(64) index_t head{0};
    explicit two_lines(ro_fields<slot> f) : ro(f) {}
};

// The class's layout. I: index type, S: slot type, A: alignment of each group.
template <typename I, typename S, size_t A>
struct copies_t {
    using slot = S;
    alignas(A) ro_fields<slot> ro;
    alignas(A) std::atomic<I> tail{0};
    I head_copy = 0;
    alignas(A) std::atomic<I> head{0};
    I tail_copy = 0;
    explicit copies_t(ro_fields<slot> f) : ro(f) {}
};

using copies = copies_t<uint32_t, uint64_t, 64>;
using copies_int = copies_t<uint32_t, uint32_t, 64>;
using copies_wide = copies_t<uint64_t, uint64_t, 64>;
using copies_128 = copies_t<uint32_t, uint64_t, 128>;

// Each copy on a line of its own, in the order of mesi.md 8.3.
struct copies_apart {
    using slot = uint64_t;
    alignas(64) ro_fields<slot> ro;
    alignas(64) index_t tail{0};
    alignas(64) index_t head{0};
    alignas(64) uint32_t head_copy = 0;
    alignas(64) uint32_t tail_copy = 0;
    explicit copies_apart(ro_fields<slot> f) : ro(f) {}
};

struct copies_swapped {
    using slot = uint64_t;
    alignas(64) ro_fields<slot> ro;
    alignas(64) index_t tail{0};
    uint32_t tail_copy = 0;
    alignas(64) index_t head{0};
    uint32_t head_copy = 0;
    explicit copies_swapped(ro_fields<slot> f) : ro(f) {}
};

struct ro_on_tail {
    using slot = uint64_t;
    alignas(64) index_t tail{0};
    uint32_t head_copy = 0;
    ro_fields<slot> ro;
    alignas(64) index_t head{0};
    uint32_t tail_copy = 0;
    explicit ro_on_tail(ro_fields<slot> f) : ro(f) {}
};

// folly's split: each side's line has its own copy of the read-only fields.
template <typename I, size_t A>
struct ro_per_side_t {
    using slot = uint64_t;
    alignas(A) std::atomic<I> tail{0};
    I head_copy = 0;
    ro_fields<slot> p_ro;
    alignas(A) std::atomic<I> head{0};
    I tail_copy = 0;
    ro_fields<slot> c_ro;
    explicit ro_per_side_t(ro_fields<slot> f) : p_ro(f), c_ro(f) {}
};

using ro_per_side = ro_per_side_t<uint32_t, 64>;
using ro_per_side_128 = ro_per_side_t<uint32_t, 128>;
using ro_per_side_folly = ro_per_side_t<uint64_t, 128>;

// Kept by one thread on its own stack: loads of the other side's real index,
// how many of those loads still found the ring full (or empty), and the sum
// of free slots (or items) over the loads that found room.
struct counts {
    uint64_t loads = 0;
    uint64_t misses = 0;
    uint64_t room = 0;
};

// try_push of spsc_ring: reload head only when the copy says full.
template <typename R, auto F>
inline bool push_copy(R &r, uint64_t v, counts &c) {
    const auto &f = r.*F;
    auto t = r.tail.load(std::memory_order_relaxed);
    if (t - r.head_copy == f.cap) {
        r.head_copy = r.head.load(std::memory_order_acquire);
        ++c.loads;
        if (t - r.head_copy == f.cap) {
            ++c.misses;
            return false;
        }
        c.room += f.cap - (t - r.head_copy);
    }
    f.slots[t & f.mask] = v;
    r.tail.store(t + 1, std::memory_order_release);
    return true;
}

// front() then pop() of spsc_ring: reload tail only when the copy says empty.
template <typename R, auto F>
inline bool pop_copy(R &r, uint64_t &out, counts &c) {
    const auto &f = r.*F;
    auto h = r.head.load(std::memory_order_relaxed);
    if (r.tail_copy == h) {
        r.tail_copy = r.tail.load(std::memory_order_acquire);
        ++c.loads;
        if (r.tail_copy == h) {
            ++c.misses;
            return false;
        }
        c.room += r.tail_copy - h;
    }
    out = f.slots[h & f.mask];
    h = r.head.load(std::memory_order_relaxed);
    r.head.store(h + 1, std::memory_order_release);
    return true;
}

template <typename R, auto F>
__attribute__((noipa)) bool push_call(R &r, uint64_t v, counts &c) {
    return push_copy<R, F>(r, v, c);
}

template <typename R, auto F>
__attribute__((noipa)) bool pop_call(R &r, uint64_t &out, counts &c) {
    return pop_copy<R, F>(r, out, c);
}

// The hub's push: loads head on every call.
template <typename R>
__attribute__((noipa)) bool push_plain(R &r, uint64_t v, counts &c) {
    uint32_t t = r.tail.load(std::memory_order_relaxed);
    uint32_t h = r.head.load(std::memory_order_acquire);
    ++c.loads;
    if (t - h == r.ro.cap) {
        ++c.misses;
        return false;
    }
    c.room += r.ro.cap - (t - h);
    r.ro.slots[t & r.ro.mask] = v;
    r.tail.store(t + 1, std::memory_order_release);
    return true;
}

// The hub's pop: loads tail on every call.
template <typename R>
__attribute__((noipa)) bool pop_plain(R &r, uint64_t &out, counts &c) {
    uint32_t h = r.head.load(std::memory_order_relaxed);
    uint32_t t = r.tail.load(std::memory_order_acquire);
    ++c.loads;
    if (t == h) {
        ++c.misses;
        return false;
    }
    c.room += t - h;
    out = r.ro.slots[h & r.ro.mask];
    r.head.store(h + 1, std::memory_order_release);
    return true;
}

// w steps of a dependent multiply-add chain that the compiler cannot remove.
inline uint64_t work(uint64_t x, uint32_t w) {
    for (uint32_t i = 0; i < w; ++i) {
        x = x * 6364136223846793005u + 1442695040888963407u;
        asm volatile("" : "+r"(x));
    }
    return x;
}

volatile uint64_t sink;

void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof set, &set) != 0) {
        std::fprintf(stderr, "cannot pin to CPU %d\n", cpu);
        std::exit(1);
    }
}

struct result {
    double ns = 0;
    counts p, c;
    bool ok = false;
};

// Puts R in a 128-byte aligned block so that its tail starts a 128-byte block.
template <typename R>
R *place(void *block, ro_fields<typename R::slot> f) {
    static_assert(std::is_standard_layout_v<R>);
    size_t off = (128 - offsetof(R, tail) % 128) % 128;
    return new (static_cast<char *>(block) + off) R(f);
}

template <typename R, bool (*Push)(R &, uint64_t, counts &),
          bool (*Pop)(R &, uint64_t &, counts &)>
result run(uint64_t n, uint32_t wp, uint32_t wc) {
    using S = typename R::slot;
    const uint32_t cap = 1024;
    void *mem = ::operator new(cap * sizeof(S), std::align_val_t(64));
    auto *slots = static_cast<S *>(mem);
    void *block = ::operator new(sizeof(R) + 128, std::align_val_t(128));
    R *r = place<R>(block, ro_fields<S>{cap, cap - 1, slots});
    result res;
    uint64_t sum = 0;
    pthread_barrier_t start;
    pthread_barrier_init(&start, nullptr, 2);
    std::thread tp([&] {
        pin(2);
        counts pc;
        uint64_t x = 1;
        pthread_barrier_wait(&start);
        for (uint64_t v = 1; v <= n; ++v) {
            x = work(x, wp);
            while (!Push(*r, v, pc)) {
            }
        }
        sink = x;
        res.p = pc;
    });
    std::thread tc([&] {
        pin(4);
        counts cc;
        uint64_t x = 1, s = 0, v;
        pthread_barrier_wait(&start);
        auto t0 = std::chrono::steady_clock::now();
        for (uint64_t i = 0; i < n; ++i) {
            while (!Pop(*r, v, cc)) {
            }
            s += v;
            x = work(x, wc);
        }
        auto t1 = std::chrono::steady_clock::now();
        sink = x;
        sum = s;
        res.c = cc;
        res.ns = std::chrono::duration<double, std::nano>(t1 - t0).count() / n;
    });
    tp.join();
    tc.join();
    pthread_barrier_destroy(&start);
    res.ok = sum == n * (n + 1) / 2;
    r->~R();
    ::operator delete(block, std::align_val_t(128));
    ::operator delete(slots, std::align_val_t(64));
    return res;
}

template <typename R>
result run_plain(uint64_t n, uint32_t wp, uint32_t wc) {
    return run<R, push_plain<R>, pop_plain<R>>(n, wp, wc);
}

// P: the read-only fields the producer reads, C: those the consumer reads.
// Inline: call push_copy/pop_copy directly instead of the noipa wrappers.
template <typename R, auto P, auto C, bool Inline = false>
result run_copy(uint64_t n, uint32_t wp, uint32_t wc) {
    if constexpr (Inline)
        return run<R, push_copy<R, P>, pop_copy<R, C>>(n, wp, wc);
    else
        return run<R, push_call<R, P>, pop_call<R, C>>(n, wp, wc);
}

template <typename R>
result run_one_ro(uint64_t n, uint32_t wp, uint32_t wc) {
    return run_copy<R, &R::ro, &R::ro>(n, wp, wc);
}

template <typename R>
result run_two_ro(uint64_t n, uint32_t wp, uint32_t wc) {
    return run_copy<R, &R::p_ro, &R::c_ro>(n, wp, wc);
}

using runner = result (*)(uint64_t, uint32_t, uint32_t);

struct mode {
    const char *name;
    runner fn;
};

const mode modes[] = {
    {"one_line", run_plain<one_line>},
    {"two_lines", run_plain<two_lines>},
    {"copies", run_one_ro<copies>},
    {"copies_inline", run_copy<copies, &copies::ro, &copies::ro, true>},
    {"copies_int", run_one_ro<copies_int>},
    {"copies_apart", run_one_ro<copies_apart>},
    {"copies_wide", run_one_ro<copies_wide>},
    {"copies_128", run_one_ro<copies_128>},
    {"copies_swapped", run_one_ro<copies_swapped>},
    {"ro_on_tail", run_one_ro<ro_on_tail>},
    {"ro_per_side", run_two_ro<ro_per_side>},
    {"ro_per_side_128", run_two_ro<ro_per_side_128>},
    {"ro_per_side_folly", run_two_ro<ro_per_side_folly>},
};

using field = std::pair<const char *, const void *>;

// Prints the ring's size, its start address mod 128 and the byte offset of
// each field from the start of the ring.
template <typename R>
void show(const char *name, R &r, std::initializer_list<field> fields) {
    const char *base = reinterpret_cast<const char *>(&r);
    std::printf("%-17s size=%3zu start%%128=%3zu", name, sizeof(R),
                reinterpret_cast<uintptr_t>(base) % 128);
    for (const field &f : fields)
        std::printf(" %s=%td", f.first, static_cast<const char *>(f.second) - base);
    std::printf("\n");
}

template <typename R>
void show_copies(const char *name, void *block) {
    auto *r = place<R>(block, {1024, 1023, nullptr});
    show(name, *r, {{"ro", &r->ro}, {"tail", &r->tail}, {"head_copy", &r->head_copy},
                    {"head", &r->head}, {"tail_copy", &r->tail_copy}});
}

template <typename R>
void show_per_side(const char *name, void *block) {
    auto *r = place<R>(block, {1024, 1023, nullptr});
    show(name, *r, {{"tail", &r->tail}, {"head_copy", &r->head_copy}, {"p_ro", &r->p_ro},
                    {"head", &r->head}, {"tail_copy", &r->tail_copy}, {"c_ro", &r->c_ro}});
}

void show_layouts() {
    alignas(128) static unsigned char block[1024];
    auto *a = place<one_line>(block, {1024, 1023, nullptr});
    show("one_line", *a, {{"ro", &a->ro}, {"tail", &a->tail}, {"head", &a->head}});
    auto *b = place<two_lines>(block, {1024, 1023, nullptr});
    show("two_lines", *b, {{"ro", &b->ro}, {"tail", &b->tail}, {"head", &b->head}});
    show_copies<copies>("copies", block);
    show_copies<copies_int>("copies_int", block);
    show_copies<copies_apart>("copies_apart", block);
    show_copies<copies_wide>("copies_wide", block);
    show_copies<copies_128>("copies_128", block);
    show_copies<copies_swapped>("copies_swapped", block);
    show_copies<ro_on_tail>("ro_on_tail", block);
    show_per_side<ro_per_side>("ro_per_side", block);
    show_per_side<ro_per_side_128>("ro_per_side_128", block);
    show_per_side<ro_per_side_folly>("ro_per_side_folly", block);
}

int main(int argc, char **argv) {
    if (argc == 2 && std::strcmp(argv[1], "layout") == 0) {
        show_layouts();
        return 0;
    }
    if (argc == 5 && std::strcmp(argv[1], "work") == 0) {
        uint32_t w = std::strtoul(argv[2], nullptr, 10);
        uint64_t calls = std::strtoull(argv[3], nullptr, 10);
        pin(2);
        uint64_t x = 1;
        auto t0 = std::chrono::steady_clock::now();
        for (uint64_t i = 0; i < calls; ++i) x = work(x, w);
        auto t1 = std::chrono::steady_clock::now();
        sink = x;
        double ns = std::chrono::duration<double, std::nano>(t1 - t0).count() / calls;
        std::printf("work w=%u run=%s calls=%llu ns=%.1f\n", w, argv[4],
                    static_cast<unsigned long long>(calls), ns);
        return 0;
    }
    if (argc != 7 || std::strcmp(argv[1], "ring") != 0) {
        std::fprintf(stderr, "usage: layout layout | ring MODE REGIME N W RUN"
                             " | work W CALLS RUN\n");
        return 2;
    }
    const char *regime = argv[3];
    uint64_t n = std::strtoull(argv[4], nullptr, 10);
    uint32_t w = std::strtoul(argv[5], nullptr, 10);
    uint32_t wp = std::strcmp(regime, "producer_slow") == 0 ? w : 0;
    uint32_t wc = std::strcmp(regime, "consumer_slow") == 0 ? w : 0;
    for (const mode &m : modes) {
        if (std::strcmp(m.name, argv[2]) != 0) continue;
        result r = m.fn(n, wp, wc);
        double k = static_cast<double>(n);
        auto room = [](const counts &c) {
            uint64_t found = c.loads - c.misses;
            return found ? static_cast<double>(c.room) / found : 0.0;
        };
        std::printf("mode=%s regime=%s run=%s n=%llu ns=%.1f", m.name, regime, argv[6],
                    static_cast<unsigned long long>(n), r.ns);
        std::printf(" p_load=%.4g p_full=%.4g c_load=%.4g c_empty=%.4g", r.p.loads / k,
                    r.p.misses / k, r.c.loads / k, r.c.misses / k);
        std::printf(" p_room=%.4g c_room=%.4g ok=%d\n", room(r.p), room(r.c), r.ok);
        return 0;
    }
    std::fprintf(stderr, "unknown mode %s\n", argv[2]);
    return 2;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# Runs layout, every run under the shared lab lock. Part 1: 7 rounds of the
# thirteen rings with n = 100000000, the order rotated by one ring each
# round, and in each round one run of mesi.md 8.3's spsc_ring (way 3, the
# ring with copies). Part 2: 5 rounds of the work loop alone, then copies,
# copies_apart and two_lines in three speed regimes with n = 20000000 and
# w = 30, again rotated. Prints the machine conditions first and the load
# average again at the end; result lines also go to runs.txt. Build layout
# and spsc_ring first, then run:
#   bash run.sh
lock=/tmp/lab.lock
w=30
echo "ac_online=$(cat /sys/class/power_supply/AC*/online)"
for c in 1 2 3 4; do
    d=/sys/devices/system/cpu/cpu${c}
    echo "cpu${c} governor=$(cat ${d}/cpufreq/scaling_governor)" \
         "epp=$(cat ${d}/cpufreq/energy_performance_preference)" \
         "smt_siblings=$(cat ${d}/topology/thread_siblings_list)"
done
echo "loadavg_before=$(cut -d' ' -f1-3 /proc/loadavg)"
: > runs.txt
part1=(one_line two_lines copies copies_inline copies_int copies_apart copies_wide
       copies_128 copies_swapped ro_on_tail ro_per_side ro_per_side_128 ro_per_side_folly)
for run in 1 2 3 4 5 6 7; do
    flock "${lock}" ./spsc_ring 3 | sed "s/^/run=${run} /" | tee -a runs.txt
    for i in "${!part1[@]}"; do
        m=${part1[(i + run - 1) % ${#part1[@]}]}
        flock "${lock}" ./layout ring "${m}" balanced 100000000 0 "${run}" | tee -a runs.txt
    done
done
part2=(copies:balanced copies_apart:balanced two_lines:balanced
       copies:producer_slow copies_apart:producer_slow two_lines:producer_slow
       copies:consumer_slow copies_apart:consumer_slow two_lines:consumer_slow)
for run in 1 2 3 4 5; do
    flock "${lock}" ./layout work "${w}" 20000000 "${run}" | tee -a runs.txt
    for i in "${!part2[@]}"; do
        p=${part2[(i + run - 1) % ${#part2[@]}]}
        flock "${lock}" ./layout ring "${p%%:*}" "${p##*:}" 20000000 "${w}" "${run}" \
            | tee -a runs.txt
    done
done
echo "loadavg_after=$(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (pmu.sh)</summary>

```bash
#!/bin/bash
# Samples PMU events of layout per thread, every run under the shared lab
# lock. 5 rounds; in each round the work loop alone under perf stat (cycles
# per call), then nine ring/regime pairs, the order rotated by one pair each
# round: n = 100000000 when balanced, n = 20000000 and w = 30 for a slow
# side. Each pair runs twice under perf record, once per event set: A counts
# lines that move between the cores, B counts cycles and stall cycles. A
# sample's thread id says which side it came from: the producer thread is
# created first, so it has the smaller id. Events per item = samples x
# period / n. The periods keep every event under this machine's limit of
# 7000 samples per second (perf_event_max_sample_rate), so that perf
# throttles nothing. Result lines go to pmu.txt; the perf data files are
# overwritten each run.
# Build layout first, then run:
#   bash pmu.sh
lock=/tmp/lab.lock
w=30
A='cpu_core/ocr.demand_data_rd.l3_hit.snoop_hitm,period=20011/u,cpu_core/offcore_requests.demand_rfo,period=20011/u,cpu_core/machine_clears.memory_ordering,period=20011/u,cpu_core/mem_load_retired.fb_hit,period=200003/u'
B='cpu_core/cycles,period=2000003/u,cpu_core/cycle_activity.stalls_l1d_miss,period=2000003/u,cpu_core/exe_activity.bound_on_stores,period=2000003/u'
pairs=(copies:balanced copies_apart:balanced ro_on_tail:balanced ro_per_side:balanced
       ro_per_side_folly:balanced copies:producer_slow copies:consumer_slow
       copies_apart:producer_slow copies_apart:consumer_slow)
# Prints one line per thread: the sum of period over its samples, per event, per item.
split() {
    perf script -i "$1" -F pid,tid,event,period 2> /dev/null | awk -v n=${n} -v head="$2" '
        { split($1, a, "/"); if (a[1] == a[2]) next
          e = $3; sub(/,period=.*/, "", e); sub(/^cpu_core\//, "", e)
          tid[a[2]] = 1; ev[e] = 1; s[a[2], e] += $2 }
        END { k = 0; for (t in tid) id[++k] = t + 0
              if (id[1] > id[2]) { x = id[1]; id[1] = id[2]; id[2] = x }
              for (i = 1; i <= 2; i++) {
                  line = head " thread=" (i == 1 ? "producer" : "consumer")
                  for (e in ev) line = line " " e "=" sprintf("%.4g", s[id[i], e] / n)
                  print line } }'
}
echo "perf_event_paranoid=$(cat /proc/sys/kernel/perf_event_paranoid)"
echo "loadavg_before=$(cut -d' ' -f1-3 /proc/loadavg)"
: > pmu.txt
throttled=0
for run in 1 2 3 4 5; do
    flock "${lock}" perf stat --no-scale -x, -o work.csv -e cpu_core/cycles/u \
        -- ./layout work "${w}" 20000000 "${run}" > /dev/null
    awk -F, -v n=20000000 -v run=${run} '/cycles/ { printf "work run=%s cycles_per_call=%.1f\n", run, $1 / n }' \
        work.csv | tee -a pmu.txt
    for i in "${!pairs[@]}"; do
        p=${pairs[(i + run - 1) % ${#pairs[@]}]}
        m=${p%%:*}
        g=${p##*:}
        if [ "${g}" = balanced ]; then n=100000000 wr=0; else n=20000000 wr=${w}; fi
        for set in A B; do
            flock "${lock}" perf record -q -o ${set}.data -e "${!set}" \
                -- ./layout ring "${m}" "${g}" "${n}" "${wr}" "${run}" > ring.txt
            t=$(perf report -i ${set}.data --stats 2> /dev/null | awk '/ THROTTLE events/ { print $3; exit }')
            throttled=$((throttled + ${t:-0}))
            split ${set}.data "pmu set=${set} mode=${m} regime=${g} run=${run} $(cut -d' ' -f5 ring.txt)" \
                >> pmu.txt
        done
    done
done
echo "throttle_events=${throttled}"
echo "loadavg_after=$(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# Summarizes runs.txt written by run.sh and pmu.txt written by pmu.sh.
# Every value is printed as median (min-max), all three rounded to the same
# decimal place: the second significant digit of max - min. Per ring, regime
# and n: runs, how many passed the sum check (ok), ns per item, the ratio of
# the median to the median of copies with the same regime and n, for a slow
# regime ns minus the median of the work loop alone; then the six counts.
# For a slow regime of a ring with copies, a third line compares the reloads
# that found room per item with 1 / p_room and 1 / c_room. Then the work loop
# alone, and per pair and thread the PMU events per item. Run:
#   python3 sum.py runs.txt pmu.txt
import math
import re
import statistics
import sys


def rounded(x, e):
    return f"{round(x, -e):.{max(-e, 0)}f}"


def exponent(x):
    return math.floor(math.log10(abs(x))) if x else 0


def stat(vals):
    m, lo, hi = statistics.median(vals), min(vals), max(vals)
    if hi == lo:
        return f"{m:#.3g} ({m:#.3g}-{m:#.3g})"
    e = exponent(hi - lo) - 1
    return f"{rounded(m, e)} ({rounded(lo, e)}-{rounded(hi, e)})"


def fields(line):
    return dict(kv.split("=", 1) for kv in line.split() if "=" in kv)


rings, work = {}, []
for line in open(sys.argv[1]):
    if line.startswith("work"):
        work.append(float(fields(line)["ns"]))
    elif " way 3:" in line:
        v = [float(x) for x in re.findall(r"[0-9.]+(?= ns| reads| full| empty)", line)]
        r = dict(zip(("ns", "p_load", "p_full", "c_load", "c_empty"), v), ok="1")
        rings.setdefault(("mesi_way3", "balanced", "100000000"), []).append(r)
    else:
        r = fields(line)
        rings.setdefault((r["mode"], r["regime"], r["n"]), []).append(r)


def col(g, k):
    return [float(r[k]) for r in g]


work_med = statistics.median(work)
for (mode, regime, n), g in rings.items():
    ns = col(g, "ns")
    base = statistics.median(col(rings[("copies", regime, n)], "ns"))
    line = f"{mode} {regime} n={n}: runs={len(g)} ok={sum(r['ok'] == '1' for r in g)}"
    line += f" ns={stat(ns)} vs_copies={statistics.median(ns) / base:#.2g}"
    if regime != "balanced":
        line += f" minus_work={stat([x - work_med for x in ns])}"
    print(line)
    keys = [k for k in ("p_load", "p_full", "c_load", "c_empty", "p_room", "c_room") if k in g[0]]
    print("   " + " ".join(f"{k}={stat(col(g, k))}" for k in keys))
    if regime != "balanced" and mode != "two_lines":
        found = {s: [float(r[s + "_load"]) - float(r[s + "_" + m]) for r in g]
                 for s, m in (("p", "full"), ("c", "empty"))}
        print("   " + " ".join(
            f"{s}_found={statistics.median(found[s]):.4g} 1/{s}_room="
            f"{statistics.median(1 / float(r[s + '_room']) for r in g):.4g}" for s in "pc"))
print(f"work alone: runs={len(work)} ns per call={stat(work)}")

if len(sys.argv) < 3:
    sys.exit()
pmu, cycles = {}, []
for line in open(sys.argv[2]):
    r = fields(line)
    if line.startswith("work"):
        cycles.append(float(r["cycles_per_call"]))
        continue
    pmu.setdefault((r["mode"], r["regime"]), {}).setdefault(r["thread"], []).append(r)
print(f"pmu work alone: runs={len(cycles)} cycles per call={stat(cycles)}")
names = {"ocr.demand_data_rd.l3_hit.snoop_hitm": "hitm_rd", "offcore_requests.demand_rfo": "rfo",
         "machine_clears.memory_ordering": "clears", "mem_load_retired.fb_hit": "fb_hit",
         "cycles": "cycles", "cycle_activity.stalls_l1d_miss": "stalls_l1d",
         "exe_activity.bound_on_stores": "bound_on_stores"}
for (mode, regime), threads in pmu.items():
    ns = col(threads["producer"], "ns")
    print(f"pmu {mode} {regime}: runs={len(ns)} ns={stat(ns)}")
    for t in ("producer", "consumer"):
        out = []
        for e, short in names.items():
            v = [float(r.get(e, 0)) for r in threads[t] if r["set"] == ("B" if short in
                 ("cycles", "stalls_l1d", "bound_on_stores") else "A")]
            out.append(f"{short}={stat(v)}")
        print(f"   {t}: " + " ".join(out))
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread layout.cpp -o layout
g++ -std=c++17 -O2 -Wall -Wextra -pthread spsc_ring.cpp -o spsc_ring
./layout layout
# -> one_line          size=128 start%128= 64 ro=0 tail=64 head=68
# -> two_lines         size=192 start%128= 64 ro=0 tail=64 head=128
# -> copies            size=192 start%128= 64 ro=0 tail=64 head_copy=68 head=128 tail_copy=132
# -> copies_int        size=192 start%128= 64 ro=0 tail=64 head_copy=68 head=128 tail_copy=132
# -> copies_apart      size=320 start%128= 64 ro=0 tail=64 head_copy=192 head=128 tail_copy=256
# -> copies_wide       size=192 start%128= 64 ro=0 tail=64 head_copy=72 head=128 tail_copy=136
# -> copies_128        size=384 start%128=  0 ro=0 tail=128 head_copy=132 head=256 tail_copy=260
# -> copies_swapped    size=192 start%128= 64 ro=0 tail=64 head_copy=132 head=128 tail_copy=68
# -> ro_on_tail        size=128 start%128=  0 ro=8 tail=0 head_copy=4 head=64 tail_copy=68
# -> ro_per_side       size=128 start%128=  0 tail=0 head_copy=4 p_ro=8 head=64 tail_copy=68 c_ro=72
# -> ro_per_side_128   size=256 start%128=  0 tail=0 head_copy=4 p_ro=8 head=128 tail_copy=132 c_ro=136
# -> ro_per_side_folly size=256 start%128=  0 tail=0 head_copy=8 p_ro=16 head=128 tail_copy=136 c_ro=144
objdump -d --no-show-raw-insn -M intel -C layout | awk '/^[0-9a-f]+ <bool pop_call<ro_on_tail/ {p = 1} p && /^$/ {exit} p' | sed -E 's/ <.*(\+0x[0-9a-f]+)>$/ <\1>/'
# -> 0000000000007010 <bool pop_call<ro_on_tail, &ro_on_tail::ro>(ro_on_tail&, unsigned long&, counts&)>:
# ->     7010:       endbr64
# ->     7014:       mov    eax,DWORD PTR [rdi+0x40]
# ->     7017:       cmp    eax,DWORD PTR [rdi+0x44]
# ->     701a:       je     7040 <+0x30>
# ->     701c:       mov    rdx,QWORD PTR [rdi+0x10]
# ->     7020:       and    eax,DWORD PTR [rdi+0xc]
# ->     7023:       mov    rax,QWORD PTR [rdx+rax*8]
# ->     7027:       mov    QWORD PTR [rsi],rax
# ->     702a:       mov    eax,DWORD PTR [rdi+0x40]
# ->     702d:       add    eax,0x1
# ->     7030:       mov    DWORD PTR [rdi+0x40],eax
# ->     7033:       mov    eax,0x1
# ->     7038:       ret
# ->     7039:       nop    DWORD PTR [rax+0x0]
# ->     7040:       mov    ecx,DWORD PTR [rdi]
# ->     7042:       mov    DWORD PTR [rdi+0x44],ecx
# ->     7045:       add    QWORD PTR [rdx],0x1
# ->     7049:       cmp    eax,ecx
# ->     704b:       je     7058 <+0x48>
# ->     704d:       sub    ecx,eax
# ->     704f:       add    QWORD PTR [rdx+0x10],rcx
# ->     7053:       jmp    701c <+0xc>
# ->     7055:       nop    DWORD PTR [rax]
# ->     7058:       add    QWORD PTR [rdx+0x8],0x1
# ->     705d:       xor    eax,eax
# ->     705f:       ret
objdump -d --no-show-raw-insn -M intel -C layout | awk '/^[0-9a-f]+ <bool pop_call<ro_per_side_t<unsigned int, 64ul>/ {p = 1} p && /^$/ {exit} p' | sed -E 's/ <.*(\+0x[0-9a-f]+)>$/ <\1>/'
# -> 0000000000007390 <bool pop_call<ro_per_side_t<unsigned int, 64ul>, &ro_per_side_t<unsigned int, 64ul>::c_ro>(ro_per_side_t<unsigned int, 64ul>&, unsigned long&, counts&)>:
# ->     7390:       endbr64
# ->     7394:       mov    eax,DWORD PTR [rdi+0x40]
# ->     7397:       cmp    eax,DWORD PTR [rdi+0x44]
# ->     739a:       je     73c0 <+0x30>
# ->     739c:       mov    rdx,QWORD PTR [rdi+0x50]
# ->     73a0:       and    eax,DWORD PTR [rdi+0x4c]
# ->     73a3:       mov    rax,QWORD PTR [rdx+rax*8]
# ->     73a7:       mov    QWORD PTR [rsi],rax
# ->     73aa:       mov    eax,DWORD PTR [rdi+0x40]
# ->     73ad:       add    eax,0x1
# ->     73b0:       mov    DWORD PTR [rdi+0x40],eax
# ->     73b3:       mov    eax,0x1
# ->     73b8:       ret
# ->     73b9:       nop    DWORD PTR [rax+0x0]
# ->     73c0:       mov    ecx,DWORD PTR [rdi]
# ->     73c2:       mov    DWORD PTR [rdi+0x44],ecx
# ->     73c5:       add    QWORD PTR [rdx],0x1
# ->     73c9:       cmp    eax,ecx
# ->     73cb:       je     73d8 <+0x48>
# ->     73cd:       sub    ecx,eax
# ->     73cf:       add    QWORD PTR [rdx+0x10],rcx
# ->     73d3:       jmp    739c <+0xc>
# ->     73d5:       nop    DWORD PTR [rax]
# ->     73d8:       add    QWORD PTR [rdx+0x8],0x1
# ->     73dd:       xor    eax,eax
# ->     73df:       ret
objdump -d --no-show-raw-insn -C layout | awk '/^[0-9a-f]+ <.*_M_run/ {p = /push_copy<copies_t<unsigned int, unsigned long, 64ul>/} p && /call/' | sed -E 's/.*call +[0-9a-f]+ //' | sort | uniq -c
# ->       2 <pin(int)>
# ->       2 <pthread_barrier_wait@plt>
# ->       2 <std::chrono::_V2::steady_clock::now()@plt>
bash run.sh
# -> ac_online=1
# -> cpu1 governor=powersave epp=balance_performance smt_siblings=1-2
# -> cpu2 governor=powersave epp=balance_performance smt_siblings=1-2
# -> cpu3 governor=powersave epp=balance_performance smt_siblings=3-4
# -> cpu4 governor=powersave epp=balance_performance smt_siblings=3-4
# -> loadavg_before=4.01 3.96 3.60
# -> run=1 way 3:  2.59 ns, head 0.0267 reads 0.0177 full, tail 0.0240 reads 0.0125 empty, sum 51149901696
# -> mode=one_line regime=balanced run=1 n=100000000 ns=22.8 p_load=2.498 p_full=1.498 c_load=1.016 c_empty=0.01624 p_room=32.51 c_room=988.1 ok=1
# -> mode=two_lines regime=balanced run=1 n=100000000 ns=16.4 p_load=2.109 p_full=1.109 c_load=1.011 c_empty=0.01069 p_room=34.06 c_room=985.4 ok=1
# -> mode=copies regime=balanced run=1 n=100000000 ns=8.3 p_load=0.8189 p_full=0.7211 c_load=0.006583 c_empty=0.004336 p_room=10.23 c_room=445.1 ok=1
# -> mode=copies_inline regime=balanced run=1 n=100000000 ns=6.2 p_load=0.3059 p_full=0.2779 c_load=0.2952 c_empty=0.2562 p_room=35.71 c_room=25.61 ok=1
# -> mode=copies_int regime=balanced run=1 n=100000000 ns=11.2 p_load=1.343 p_full=1.225 c_load=0.01524 c_empty=0.01353 p_room=8.518 c_room=585.9 ok=1
# -> mode=copies_apart regime=balanced run=1 n=100000000 ns=2.9 p_load=0.02298 p_full=0.007781 c_load=0.006196 c_empty=0.004916 p_room=65.8 c_room=780.7 ok=1
# -> mode=copies_wide regime=balanced run=1 n=100000000 ns=8.0 p_load=0.679 p_full=0.5907 c_load=0.01194 c_empty=0.009749 p_room=11.32 c_room=455.4 ok=1
# -> mode=copies_128 regime=balanced run=1 n=100000000 ns=9.7 p_load=0.9868 p_full=0.8803 c_load=0.01198 c_empty=0.009112 p_room=9.393 c_room=348.6 ok=1
# -> mode=copies_swapped regime=balanced run=1 n=100000000 ns=27.4 p_load=1.039 p_full=0.72 c_load=0.02243 c_empty=0.02006 p_room=3.135 c_room=421.2 ok=1
# -> mode=ro_on_tail regime=balanced run=1 n=100000000 ns=17.4 p_load=0.01786 p_full=0.01457 c_load=0.3323 c_empty=0.1733 p_room=304 c_room=6.289 ok=1
# -> mode=ro_per_side regime=balanced run=1 n=100000000 ns=10.2 p_load=1.426 p_full=1.315 c_load=0.02431 c_empty=0.0208 p_room=9.007 c_room=285.4 ok=1
# -> mode=ro_per_side_128 regime=balanced run=1 n=100000000 ns=11.0 p_load=1.538 p_full=1.425 c_load=0.08096 c_empty=0.06939 p_room=8.883 c_room=86.39 ok=1
# -> mode=ro_per_side_folly regime=balanced run=1 n=100000000 ns=11.6 p_load=1.543 p_full=1.429 c_load=0.143 c_empty=0.1288 p_room=8.774 c_room=70.7 ok=1
# -> run=2 way 3:  2.90 ns, head 0.0300 reads 0.0213 full, tail 0.0585 reads 0.0446 empty, sum 51149901696
# -> mode=two_lines regime=balanced run=2 n=100000000 ns=16.3 p_load=1.27 p_full=0.2701 c_load=1.029 c_empty=0.02893 p_room=302.9 c_room=716.4 ok=1
# -> mode=copies regime=balanced run=2 n=100000000 ns=8.9 p_load=0.9903 p_full=0.8903 c_load=0.005256 c_empty=0.003266 p_room=10 c_room=502.6 ok=1
# -> mode=copies_inline regime=balanced run=2 n=100000000 ns=6.0 p_load=0.4109 p_full=0.3736 c_load=0.2079 c_empty=0.1807 p_room=26.86 c_room=36.7 ok=1
# -> mode=copies_int regime=balanced run=2 n=100000000 ns=10.8 p_load=1.297 p_full=1.178 c_load=0.006695 c_empty=0.005035 p_room=8.463 c_room=602.6 ok=1
# -> mode=copies_apart regime=balanced run=2 n=100000000 ns=3.1 p_load=0.0358 p_full=0.01619 c_load=0.006112 c_empty=0.00495 p_room=51 c_room=860.7 ok=1
# -> mode=copies_wide regime=balanced run=2 n=100000000 ns=7.2 p_load=0.5905 p_full=0.5168 c_load=0.006812 c_empty=0.004854 p_room=13.57 c_room=510.9 ok=1
# -> mode=copies_128 regime=balanced run=2 n=100000000 ns=9.4 p_load=0.872 p_full=0.7681 c_load=0.01687 c_empty=0.01407 p_room=9.621 c_room=357.3 ok=1
# -> mode=copies_swapped regime=balanced run=2 n=100000000 ns=26.0 p_load=0.9721 p_full=0.6769 c_load=0.01297 c_empty=0.01039 p_room=3.388 c_room=387.5 ok=1
# -> mode=ro_on_tail regime=balanced run=2 n=100000000 ns=16.0 p_load=0.02827 p_full=0.02302 c_load=0.2903 c_empty=0.1516 p_room=190.3 c_room=7.214 ok=1
# -> mode=ro_per_side regime=balanced run=2 n=100000000 ns=12.7 p_load=2.096 p_full=1.968 c_load=0.0356 c_empty=0.03032 p_room=7.787 c_room=189.3 ok=1
# -> mode=ro_per_side_128 regime=balanced run=2 n=100000000 ns=12.6 p_load=1.726 p_full=1.599 c_load=0.05886 c_empty=0.0504 p_room=7.838 c_room=118.1 ok=1
# -> mode=ro_per_side_folly regime=balanced run=2 n=100000000 ns=10.5 p_load=1.31 p_full=1.213 c_load=0.01094 c_empty=0.00738 p_room=10.25 c_room=280.7 ok=1
# -> mode=one_line regime=balanced run=2 n=100000000 ns=15.8 p_load=1.518 p_full=0.5179 c_load=1.011 c_empty=0.01121 p_room=92.72 c_room=926.4 ok=1
# -> run=3 way 3:  2.85 ns, head 0.0221 reads 0.0145 full, tail 0.0343 reads 0.0201 empty, sum 51149901696
# -> mode=copies regime=balanced run=3 n=100000000 ns=8.2 p_load=0.6768 p_full=0.5873 c_load=0.02046 c_empty=0.01819 p_room=11.17 c_room=442 ok=1
# -> mode=copies_inline regime=balanced run=3 n=100000000 ns=5.6 p_load=0.4565 p_full=0.4177 c_load=0.07772 c_empty=0.0537 p_room=25.77 c_room=41.63 ok=1
# -> mode=copies_int regime=balanced run=3 n=100000000 ns=8.3 p_load=0.8649 p_full=0.7784 c_load=0.003679 c_empty=0.002192 p_room=11.56 c_room=672.6 ok=1
# -> mode=copies_apart regime=balanced run=3 n=100000000 ns=2.9 p_load=0.02254 p_full=0.007215 c_load=0.001363 c_empty=0.0002041 p_room=65.24 c_room=862.8 ok=1
# -> mode=copies_wide regime=balanced run=3 n=100000000 ns=7.7 p_load=0.6068 p_full=0.5244 c_load=0.01117 c_empty=0.008565 p_room=12.14 c_room=383.1 ok=1
# -> mode=copies_128 regime=balanced run=3 n=100000000 ns=8.5 p_load=0.851 p_full=0.7527 c_load=0.004903 c_empty=0.003108 p_room=10.17 c_room=557.1 ok=1
# -> mode=copies_swapped regime=balanced run=3 n=100000000 ns=26.8 p_load=0.8353 p_full=0.5537 c_load=0.013 c_empty=0.01055 p_room=3.552 c_room=409 ok=1
# -> mode=ro_on_tail regime=balanced run=3 n=100000000 ns=17.1 p_load=0.02694 p_full=0.02229 c_load=0.2538 c_empty=0.1154 p_room=215.2 c_room=7.226 ok=1
# -> mode=ro_per_side regime=balanced run=3 n=100000000 ns=12.6 p_load=1.632 p_full=1.507 c_load=0.08401 c_empty=0.07313 p_room=7.99 c_room=91.97 ok=1
# -> mode=ro_per_side_128 regime=balanced run=3 n=100000000 ns=10.4 p_load=1.291 p_full=1.196 c_load=0.05749 c_empty=0.04818 p_room=10.52 c_room=107.4 ok=1
# -> mode=ro_per_side_folly regime=balanced run=3 n=100000000 ns=12.7 p_load=1.766 p_full=1.633 c_load=0.01952 c_empty=0.01546 p_room=7.513 c_room=246.2 ok=1
# -> mode=one_line regime=balanced run=3 n=100000000 ns=17.7 p_load=1.348 p_full=0.3478 c_load=1.015 c_empty=0.01465 p_room=152.2 c_room=867.2 ok=1
# -> mode=two_lines regime=balanced run=3 n=100000000 ns=17.2 p_load=2.024 p_full=1.024 c_load=1.014 c_empty=0.01353 p_room=36.35 c_room=983.1 ok=1
# -> run=4 way 3:  2.82 ns, head 0.0551 reads 0.0434 full, tail 0.0232 reads 0.0122 empty, sum 51149901696
# -> mode=copies_inline regime=balanced run=4 n=100000000 ns=5.9 p_load=0.402 p_full=0.3651 c_load=0.2199 c_empty=0.1944 p_room=27.1 c_room=39.29 ok=1
# -> mode=copies_int regime=balanced run=4 n=100000000 ns=10.3 p_load=1.129 p_full=1.017 c_load=0.008415 c_empty=0.006704 p_room=8.93 c_room=584.3 ok=1
# -> mode=copies_apart regime=balanced run=4 n=100000000 ns=2.9 p_load=0.02171 p_full=0.007301 c_load=0.00638 c_empty=0.003642 p_room=69.42 c_room=365.3 ok=1
# -> mode=copies_wide regime=balanced run=4 n=100000000 ns=8.3 p_load=0.7356 p_full=0.6466 c_load=0.007436 c_empty=0.004891 p_room=11.24 c_room=392.9 ok=1
# -> mode=copies_128 regime=balanced run=4 n=100000000 ns=9.1 p_load=0.8841 p_full=0.7832 c_load=0.01107 c_empty=0.008808 p_room=9.91 c_room=442.2 ok=1
# -> mode=copies_swapped regime=balanced run=4 n=100000000 ns=29.5 p_load=1.855 p_full=1.5 c_load=0.01754 c_empty=0.01534 p_room=2.816 c_room=454.5 ok=1
# -> mode=ro_on_tail regime=balanced run=4 n=100000000 ns=13.8 p_load=0.04138 p_full=0.03479 c_load=0.1973 c_empty=0.09294 p_room=151.7 c_room=9.582 ok=1
# -> mode=ro_per_side regime=balanced run=4 n=100000000 ns=12.9 p_load=1.739 p_full=1.61 c_load=0.1052 c_empty=0.09397 p_room=7.757 c_room=89.08 ok=1
# -> mode=ro_per_side_128 regime=balanced run=4 n=100000000 ns=12.8 p_load=1.736 p_full=1.612 c_load=0.073 c_empty=0.0631 p_room=8.044 c_room=101.1 ok=1
# -> mode=ro_per_side_folly regime=balanced run=4 n=100000000 ns=12.8 p_load=1.66 p_full=1.533 c_load=0.1377 c_empty=0.1245 p_room=7.824 c_room=75.75 ok=1
# -> mode=one_line regime=balanced run=4 n=100000000 ns=16.9 p_load=1.376 p_full=0.376 c_load=1.019 c_empty=0.01897 p_room=164.1 c_room=855.5 ok=1
# -> mode=two_lines regime=balanced run=4 n=100000000 ns=17.5 p_load=1.693 p_full=0.6929 c_load=1.015 c_empty=0.0154 p_room=75.25 c_room=944.4 ok=1
# -> mode=copies regime=balanced run=4 n=100000000 ns=8.3 p_load=0.7529 p_full=0.6571 c_load=0.007309 c_empty=0.005242 p_room=10.44 c_room=483.8 ok=1
# -> run=5 way 3:  2.75 ns, head 0.0585 reads 0.0470 full, tail 0.0443 reads 0.0335 empty, sum 51149901696
# -> mode=copies_int regime=balanced run=5 n=100000000 ns=9.1 p_load=1.052 p_full=0.9475 c_load=0.009487 c_empty=0.008203 p_room=9.535 c_room=778.9 ok=1
# -> mode=copies_apart regime=balanced run=5 n=100000000 ns=2.8 p_load=0.02196 p_full=0.008076 c_load=0.004275 c_empty=0.003085 p_room=72.04 c_room=840.4 ok=1
# -> mode=copies_wide regime=balanced run=5 n=100000000 ns=9.1 p_load=1.026 p_full=0.9231 c_load=0.007206 c_empty=0.005091 p_room=9.735 c_room=472.8 ok=1
# -> mode=copies_128 regime=balanced run=5 n=100000000 ns=8.2 p_load=0.7319 p_full=0.6402 c_load=0.01035 c_empty=0.008173 p_room=10.9 c_room=459.7 ok=1
# -> mode=copies_swapped regime=balanced run=5 n=100000000 ns=22.8 p_load=1.151 p_full=0.8911 c_load=0.008994 c_empty=0.007832 p_room=3.847 c_room=860.1 ok=1
# -> mode=ro_on_tail regime=balanced run=5 n=100000000 ns=14.1 p_load=0.02834 p_full=0.02283 c_load=0.194 c_empty=0.08779 p_room=181.7 c_room=9.412 ok=1
# -> mode=ro_per_side regime=balanced run=5 n=100000000 ns=13.2 p_load=2.257 p_full=2.121 c_load=0.03863 c_empty=0.03326 p_room=7.364 c_room=186.2 ok=1
# -> mode=ro_per_side_128 regime=balanced run=5 n=100000000 ns=13.0 p_load=1.78 p_full=1.658 c_load=0.1094 c_empty=0.09741 p_room=8.229 c_room=83.5 ok=1
# -> mode=ro_per_side_folly regime=balanced run=5 n=100000000 ns=12.8 p_load=1.649 p_full=1.522 c_load=0.1489 c_empty=0.1354 p_room=7.881 c_room=74.32 ok=1
# -> mode=one_line regime=balanced run=5 n=100000000 ns=15.0 p_load=1.502 p_full=0.5016 c_load=1.01 c_empty=0.01044 p_room=109.7 c_room=909.4 ok=1
# -> mode=two_lines regime=balanced run=5 n=100000000 ns=17.7 p_load=1.824 p_full=0.824 c_load=1.012 c_empty=0.01246 p_room=48.45 c_room=970.8 ok=1
# -> mode=copies regime=balanced run=5 n=100000000 ns=7.8 p_load=0.6143 p_full=0.5302 c_load=0.006762 c_empty=0.004499 p_room=11.89 c_room=441.8 ok=1
# -> mode=copies_inline regime=balanced run=5 n=100000000 ns=5.6 p_load=0.4361 p_full=0.3976 c_load=0.1619 c_empty=0.1364 p_room=26 c_room=39.3 ok=1
# -> run=6 way 3:  2.75 ns, head 0.0237 reads 0.0140 full, tail 0.0286 reads 0.0150 empty, sum 51149901696
# -> mode=copies_apart regime=balanced run=6 n=100000000 ns=3.0 p_load=0.02758 p_full=0.009847 c_load=0.00543 c_empty=0.004281 p_room=56.39 c_room=870.6 ok=1
# -> mode=copies_wide regime=balanced run=6 n=100000000 ns=7.7 p_load=0.572 p_full=0.5001 c_load=0.0183 c_empty=0.01426 p_room=13.92 c_room=247.4 ok=1
# -> mode=copies_128 regime=balanced run=6 n=100000000 ns=8.6 p_load=0.8122 p_full=0.7154 c_load=0.008406 c_empty=0.005996 p_room=10.33 c_room=414.8 ok=1
# -> mode=copies_swapped regime=balanced run=6 n=100000000 ns=31.0 p_load=1.261 p_full=0.8892 c_load=0.02122 c_empty=0.01974 p_room=2.691 c_room=676.1 ok=1
# -> mode=ro_on_tail regime=balanced run=6 n=100000000 ns=13.4 p_load=0.04967 p_full=0.0406 c_load=0.1787 c_empty=0.08443 p_room=110.3 c_room=10.61 ok=1
# -> mode=ro_per_side regime=balanced run=6 n=100000000 ns=12.7 p_load=1.758 p_full=1.636 c_load=0.1608 c_empty=0.1485 p_room=8.254 c_room=80.75 ok=1
# -> mode=ro_per_side_128 regime=balanced run=6 n=100000000 ns=13.4 p_load=1.918 p_full=1.784 c_load=0.1746 c_empty=0.1605 p_room=7.475 c_room=70.95 ok=1
# -> mode=ro_per_side_folly regime=balanced run=6 n=100000000 ns=12.7 p_load=1.782 p_full=1.658 c_load=0.02667 c_empty=0.0211 p_room=8.079 c_room=179.3 ok=1
# -> mode=one_line regime=balanced run=6 n=100000000 ns=24.7 p_load=2.336 p_full=1.336 c_load=1.028 c_empty=0.02781 p_room=40.41 c_room=980.1 ok=1
# -> mode=two_lines regime=balanced run=6 n=100000000 ns=19.4 p_load=1.917 p_full=0.917 c_load=1.014 c_empty=0.01433 p_room=39.91 c_room=979.4 ok=1
# -> mode=copies regime=balanced run=6 n=100000000 ns=7.3 p_load=0.5761 p_full=0.4946 c_load=0.003638 c_empty=0.002187 p_room=12.26 c_room=689.2 ok=1
# -> mode=copies_inline regime=balanced run=6 n=100000000 ns=6.0 p_load=0.3906 p_full=0.352 c_load=0.09391 c_empty=0.06897 p_room=25.92 c_room=40.11 ok=1
# -> mode=copies_int regime=balanced run=6 n=100000000 ns=12.7 p_load=1.48 p_full=1.366 c_load=0.01145 c_empty=0.009888 p_room=8.81 c_room=641.3 ok=1
# -> run=7 way 3:  2.64 ns, head 0.0642 reads 0.0521 full, tail 0.0168 reads 0.0088 empty, sum 51149901696
# -> mode=copies_wide regime=balanced run=7 n=100000000 ns=7.0 p_load=0.3568 p_full=0.297 c_load=0.01509 c_empty=0.01093 p_room=16.72 c_room=240.3 ok=1
# -> mode=copies_128 regime=balanced run=7 n=100000000 ns=10.2 p_load=0.7309 p_full=0.6323 c_load=0.01124 c_empty=0.007589 p_room=10.14 c_room=273.6 ok=1
# -> mode=copies_swapped regime=balanced run=7 n=100000000 ns=27.8 p_load=1.082 p_full=0.7851 c_load=0.01351 c_empty=0.01154 p_room=3.371 c_room=505.8 ok=1
# -> mode=ro_on_tail regime=balanced run=7 n=100000000 ns=16.7 p_load=0.02091 p_full=0.01752 c_load=0.337 c_empty=0.1872 p_room=294.8 c_room=6.677 ok=1
# -> mode=ro_per_side regime=balanced run=7 n=100000000 ns=13.0 p_load=1.635 p_full=1.511 c_load=0.1158 c_empty=0.1033 p_room=8.038 c_room=80.37 ok=1
# -> mode=ro_per_side_128 regime=balanced run=7 n=100000000 ns=13.1 p_load=2.092 p_full=1.965 c_load=0.03031 c_empty=0.02233 p_room=7.897 c_room=125.4 ok=1
# -> mode=ro_per_side_folly regime=balanced run=7 n=100000000 ns=12.9 p_load=1.597 p_full=1.472 c_load=0.03688 c_empty=0.03126 p_room=7.974 c_room=177.9 ok=1
# -> mode=one_line regime=balanced run=7 n=100000000 ns=18.3 p_load=1.352 p_full=0.3515 c_load=1.018 c_empty=0.01845 p_room=163 c_room=856.3 ok=1
# -> mode=two_lines regime=balanced run=7 n=100000000 ns=18.5 p_load=1.882 p_full=0.8817 c_load=1.008 c_empty=0.008385 p_room=41.46 c_room=977.7 ok=1
# -> mode=copies regime=balanced run=7 n=100000000 ns=7.3 p_load=0.5644 p_full=0.4886 c_load=0.009462 c_empty=0.007136 p_room=13.19 c_room=429.9 ok=1
# -> mode=copies_inline regime=balanced run=7 n=100000000 ns=6.2 p_load=0.4366 p_full=0.4002 c_load=0.2099 c_empty=0.1816 p_room=27.49 c_room=35.26 ok=1
# -> mode=copies_int regime=balanced run=7 n=100000000 ns=11.2 p_load=1.22 p_full=1.103 c_load=0.01203 c_empty=0.0103 p_room=8.58 c_room=578.1 ok=1
# -> mode=copies_apart regime=balanced run=7 n=100000000 ns=3.0 p_load=0.0262 p_full=0.009737 c_load=0.001803 c_empty=0.0006242 p_room=60.75 c_room=848.5 ok=1
# -> work w=30 run=1 calls=20000000 ns=28.7
# -> mode=copies regime=balanced run=1 n=20000000 ns=7.5 p_load=0.6154 p_full=0.5404 c_load=0.009644 c_empty=0.007681 p_room=13.33 c_room=509.3 ok=1
# -> mode=copies_apart regime=balanced run=1 n=20000000 ns=3.3 p_load=0.04271 p_full=0.01985 c_load=0.00167 c_empty=0.0004945 p_room=43.75 c_room=850.3 ok=1
# -> mode=two_lines regime=balanced run=1 n=20000000 ns=16.8 p_load=1.827 p_full=0.8273 c_load=1.045 c_empty=0.04456 p_room=44.5 c_room=973.8 ok=1
# -> mode=copies regime=producer_slow run=1 n=20000000 ns=34.2 p_load=0.000984 p_full=0 c_load=1.579 c_empty=1.248 p_room=1016 c_room=3.03 ok=1
# -> mode=copies_apart regime=producer_slow run=1 n=20000000 ns=34.3 p_load=0.02236 p_full=0.02138 c_load=1.886 c_empty=1.54 p_room=1015 c_room=2.895 ok=1
# -> mode=two_lines regime=producer_slow run=1 n=20000000 ns=41.6 p_load=1.02 p_full=0.02008 c_load=3.24 c_empty=2.24 p_room=1015 c_room=4.883 ok=1
# -> mode=copies regime=consumer_slow run=1 n=20000000 ns=51.6 p_load=14.09 p_full=13.72 c_load=0.0386 c_empty=0.03762 p_room=2.716 c_room=1021 ok=1
# -> mode=copies_apart regime=consumer_slow run=1 n=20000000 ns=49.1 p_load=13.13 p_full=12.74 c_load=0.0009788 c_empty=0 p_room=2.549 c_room=1022 ok=1
# -> mode=two_lines regime=consumer_slow run=1 n=20000000 ns=65.7 p_load=11.27 p_full=10.27 c_load=1.021 c_empty=0.02141 p_room=2.109 c_room=1021 ok=1
# -> work w=30 run=2 calls=20000000 ns=29.3
# -> mode=copies_apart regime=balanced run=2 n=20000000 ns=3.6 p_load=0.05317 p_full=0.03052 c_load=0.004002 c_empty=0.00277 p_room=44.15 c_room=811.7 ok=1
# -> mode=two_lines regime=balanced run=2 n=20000000 ns=19.9 p_load=1.495 p_full=0.4947 c_load=1.024 c_empty=0.02365 p_room=102.6 c_room=917.6 ok=1
# -> mode=copies regime=producer_slow run=2 n=20000000 ns=34.8 p_load=0.003777 p_full=0.002793 c_load=2.252 c_empty=1.949 p_room=1016 c_room=3.297 ok=1
# -> mode=copies_apart regime=producer_slow run=2 n=20000000 ns=34.7 p_load=0.001954 p_full=0.0009696 c_load=1.913 c_empty=1.575 p_room=1016 c_room=2.955 ok=1
# -> mode=two_lines regime=producer_slow run=2 n=20000000 ns=43.2 p_load=1 p_full=0 c_load=2.541 c_empty=1.541 p_room=1016 c_room=4.142 ok=1
# -> mode=copies regime=consumer_slow run=2 n=20000000 ns=47.8 p_load=14.63 p_full=14.3 c_load=0.00133 c_empty=0.0003513 p_room=3.064 c_room=1021 ok=1
# -> mode=copies_apart regime=consumer_slow run=2 n=20000000 ns=48.2 p_load=13.05 p_full=12.7 c_load=0.002453 c_empty=0.001474 p_room=2.908 c_room=1022 ok=1
# -> mode=two_lines regime=consumer_slow run=2 n=20000000 ns=60.7 p_load=10.56 p_full=9.557 c_load=1.026 c_empty=0.02647 p_room=2.014 c_room=1021 ok=1
# -> mode=copies regime=balanced run=2 n=20000000 ns=9.3 p_load=1.007 p_full=0.9074 c_load=0.003642 c_empty=0.00186 p_room=10.03 c_room=561.2 ok=1
# -> work w=30 run=3 calls=20000000 ns=28.7
# -> mode=two_lines regime=balanced run=3 n=20000000 ns=18.0 p_load=1.59 p_full=0.5896 c_load=1.045 c_empty=0.04548 p_room=98.29 c_room=921.2 ok=1
# -> mode=copies regime=producer_slow run=3 n=20000000 ns=35.6 p_load=0.0009836 p_full=0 c_load=1.653 c_empty=1.322 p_room=1017 c_room=3.018 ok=1
# -> mode=copies_apart regime=producer_slow run=3 n=20000000 ns=34.5 p_load=0.002634 p_full=0.001649 c_load=1.609 c_empty=1.253 p_room=1015 c_room=2.809 ok=1
# -> mode=two_lines regime=producer_slow run=3 n=20000000 ns=40.3 p_load=1 p_full=0.0003363 c_load=2.325 c_empty=1.325 p_room=1014 c_room=5.134 ok=1
# -> mode=copies regime=consumer_slow run=3 n=20000000 ns=53.5 p_load=14.11 p_full=13.67 c_load=0.008329 c_empty=0.00735 p_room=2.242 c_room=1022 ok=1
# -> mode=copies_apart regime=consumer_slow run=3 n=20000000 ns=47.4 p_load=13.37 p_full=13.03 c_load=0.01968 c_empty=0.0187 p_room=2.908 c_room=1022 ok=1
# -> mode=two_lines regime=consumer_slow run=3 n=20000000 ns=65.1 p_load=9.81 p_full=8.81 c_load=1 c_empty=0 p_room=1.827 c_room=1021 ok=1
# -> mode=copies regime=balanced run=3 n=20000000 ns=8.8 p_load=0.914 p_full=0.8215 c_load=0.02533 c_empty=0.02361 p_room=10.81 c_room=583.3 ok=1
# -> mode=copies_apart regime=balanced run=3 n=20000000 ns=3.2 p_load=0.04045 p_full=0.0193 c_load=0.04137 c_empty=0.04023 p_room=47.3 c_room=880.4 ok=1
# -> work w=30 run=4 calls=20000000 ns=28.6
# -> mode=copies regime=producer_slow run=4 n=20000000 ns=35.0 p_load=0.0009838 p_full=0 c_load=1.627 c_empty=1.295 p_room=1016 c_room=3.006 ok=1
# -> mode=copies_apart regime=producer_slow run=4 n=20000000 ns=34.6 p_load=0.00115 p_full=0.0001643 c_load=1.576 c_empty=1.217 p_room=1015 c_room=2.789 ok=1
# -> mode=two_lines regime=producer_slow run=4 n=20000000 ns=41.1 p_load=1.002 p_full=0.001616 c_load=2.139 c_empty=1.139 p_room=1014 c_room=5.317 ok=1
# -> mode=copies regime=consumer_slow run=4 n=20000000 ns=49.5 p_load=15.26 p_full=14.87 c_load=0.0009789 c_empty=0 p_room=2.551 c_room=1022 ok=1
# -> mode=copies_apart regime=consumer_slow run=4 n=20000000 ns=48.3 p_load=13.18 p_full=12.81 c_load=0.01991 c_empty=0.01893 p_room=2.672 c_room=1021 ok=1
# -> mode=two_lines regime=consumer_slow run=4 n=20000000 ns=64.9 p_load=9.903 p_full=8.903 c_load=1.028 c_empty=0.02777 p_room=1.886 c_room=1021 ok=1
# -> mode=copies regime=balanced run=4 n=20000000 ns=8.6 p_load=0.9135 p_full=0.823 c_load=0.004577 c_empty=0.002632 p_room=11.04 c_room=514 ok=1
# -> mode=copies_apart regime=balanced run=4 n=20000000 ns=3.1 p_load=0.02936 p_full=0.01161 c_load=0.001427 c_empty=0.0002872 p_room=56.33 c_room=877.2 ok=1
# -> mode=two_lines regime=balanced run=4 n=20000000 ns=18.5 p_load=1.727 p_full=0.7273 c_load=1.004 c_empty=0.004031 p_room=63.59 c_room=956 ok=1
# -> work w=30 run=5 calls=20000000 ns=28.5
# -> mode=copies_apart regime=producer_slow run=5 n=20000000 ns=33.9 p_load=0.0123 p_full=0.01132 c_load=1.696 c_empty=1.341 p_room=1015 c_room=2.819 ok=1
# -> mode=two_lines regime=producer_slow run=5 n=20000000 ns=42.9 p_load=1 p_full=0.0001098 c_load=5.183 c_empty=4.183 p_room=1018 c_room=3.886 ok=1
# -> mode=copies regime=consumer_slow run=5 n=20000000 ns=50.7 p_load=14.14 p_full=13.73 c_load=0.0009789 c_empty=0 p_room=2.463 c_room=1022 ok=1
# -> mode=copies_apart regime=consumer_slow run=5 n=20000000 ns=45.2 p_load=13.8 p_full=13.49 c_load=0.0009785 c_empty=0 p_room=3.295 c_room=1022 ok=1
# -> mode=two_lines regime=consumer_slow run=5 n=20000000 ns=67.4 p_load=10.62 p_full=9.617 c_load=1.023 c_empty=0.02346 p_room=1.857 c_room=1022 ok=1
# -> mode=copies regime=balanced run=5 n=20000000 ns=8.6 p_load=0.6893 p_full=0.5908 c_load=0.01969 c_empty=0.01827 p_room=10.15 c_room=706 ok=1
# -> mode=copies_apart regime=balanced run=5 n=20000000 ns=3.1 p_load=0.02848 p_full=0.01266 c_load=0.004214 c_empty=0.002948 p_room=63.22 c_room=789.8 ok=1
# -> mode=two_lines regime=balanced run=5 n=20000000 ns=19.9 p_load=1.839 p_full=0.8391 c_load=1.013 c_empty=0.01344 p_room=46.47 c_room=973 ok=1
# -> mode=copies regime=producer_slow run=5 n=20000000 ns=34.5 p_load=0.0009842 p_full=0 c_load=1.627 c_empty=1.303 p_room=1016 c_room=3.087 ok=1
# -> loadavg_after=4.82 4.55 3.99
bash pmu.sh
# -> perf_event_paranoid=1
# -> loadavg_before=4.82 4.55 3.99
# -> work run=1 cycles_per_call=120.6
# -> work run=2 cycles_per_call=120.8
# -> work run=3 cycles_per_call=120.6
# -> work run=4 cycles_per_call=121.0
# -> work run=5 cycles_per_call=120.8
# -> throttle_events=0
# -> loadavg_after=5.02 4.86 4.26
python3 sum.py runs.txt pmu.txt
# -> mesi_way3 balanced n=100000000: runs=7 ok=7 ns=2.75 (2.59-2.90) vs_copies=0.34
# ->    p_load=0.030 (0.022-0.064) p_full=0.021 (0.014-0.052) c_load=0.029 (0.017-0.059) c_empty=0.015 (0.009-0.045)
# -> one_line balanced n=100000000: runs=7 ok=7 ns=17.7 (15.0-24.7) vs_copies=2.2
# ->    p_load=1.5 (1.3-2.5) p_full=0.5 (0.3-1.5) c_load=1.016 (1.010-1.028) c_empty=0.016 (0.010-0.028) p_room=110 (30-160) c_room=910 (860-990)
# -> two_lines balanced n=100000000: runs=7 ok=7 ns=17.5 (16.3-19.4) vs_copies=2.1
# ->    p_load=1.88 (1.27-2.11) p_full=0.88 (0.27-1.11) c_load=1.014 (1.008-1.029) c_empty=0.014 (0.008-0.029) p_room=40 (30-300) c_room=980 (720-990)
# -> copies balanced n=100000000: runs=7 ok=7 ns=8.2 (7.3-8.9) vs_copies=1.0
# ->    p_load=0.68 (0.56-0.99) p_full=0.59 (0.49-0.89) c_load=0.007 (0.004-0.020) c_empty=0.004 (0.002-0.018) p_room=11.2 (10.0-13.2) c_room=450 (430-690)
# -> copies_inline balanced n=100000000: runs=7 ok=7 ns=6.00 (5.60-6.20) vs_copies=0.73
# ->    p_load=0.41 (0.31-0.46) p_full=0.37 (0.28-0.42) c_load=0.21 (0.08-0.30) c_empty=0.18 (0.05-0.26) p_room=26.9 (25.8-35.7) c_room=39 (26-42)
# -> copies_int balanced n=100000000: runs=7 ok=7 ns=10.8 (8.3-12.7) vs_copies=1.3
# ->    p_load=1.22 (0.86-1.48) p_full=1.10 (0.78-1.37) c_load=0.009 (0.004-0.015) c_empty=0.008 (0.002-0.014) p_room=8.8 (8.5-11.6) c_room=600 (580-780)
# -> copies_apart balanced n=100000000: runs=7 ok=7 ns=2.90 (2.80-3.10) vs_copies=0.35
# ->    p_load=0.023 (0.022-0.036) p_full=0.0081 (0.0072-0.0162) c_load=0.0054 (0.0014-0.0064) c_empty=0.0036 (0.0002-0.0050) p_room=65 (51-72) c_room=850 (370-870)
# -> copies_wide balanced n=100000000: runs=7 ok=7 ns=7.7 (7.0-9.1) vs_copies=0.94
# ->    p_load=0.61 (0.36-1.03) p_full=0.52 (0.30-0.92) c_load=0.011 (0.007-0.018) c_empty=0.0086 (0.0049-0.0143) p_room=12.1 (9.7-16.7) c_room=390 (240-510)
# -> copies_128 balanced n=100000000: runs=7 ok=7 ns=9.1 (8.2-10.2) vs_copies=1.1
# ->    p_load=0.85 (0.73-0.99) p_full=0.75 (0.63-0.88) c_load=0.011 (0.005-0.017) c_empty=0.008 (0.003-0.014) p_room=10.1 (9.4-10.9) c_room=410 (270-560)
# -> copies_swapped balanced n=100000000: runs=7 ok=7 ns=27.4 (22.8-31.0) vs_copies=3.3
# ->    p_load=1.1 (0.8-1.9) p_full=0.79 (0.55-1.50) c_load=0.014 (0.009-0.022) c_empty=0.012 (0.008-0.020) p_room=3.4 (2.7-3.8) c_room=450 (390-860)
# -> ro_on_tail balanced n=100000000: runs=7 ok=7 ns=16.0 (13.4-17.4) vs_copies=2.0
# ->    p_load=0.028 (0.018-0.050) p_full=0.023 (0.015-0.041) c_load=0.25 (0.18-0.34) c_empty=0.12 (0.08-0.19) p_room=190 (110-300) c_room=7.2 (6.3-10.6)
# -> ro_per_side balanced n=100000000: runs=7 ok=7 ns=12.7 (10.2-13.2) vs_copies=1.5
# ->    p_load=1.74 (1.43-2.26) p_full=1.61 (1.31-2.12) c_load=0.08 (0.02-0.16) c_empty=0.07 (0.02-0.15) p_room=8.0 (7.4-9.0) c_room=90 (80-290)
# -> ro_per_side_128 balanced n=100000000: runs=7 ok=7 ns=12.8 (10.4-13.4) vs_copies=1.6
# ->    p_load=1.74 (1.29-2.09) p_full=1.61 (1.20-1.97) c_load=0.07 (0.03-0.17) c_empty=0.06 (0.02-0.16) p_room=8.0 (7.5-10.5) c_room=101 (71-125)
# -> ro_per_side_folly balanced n=100000000: runs=7 ok=7 ns=12.7 (10.5-12.9) vs_copies=1.5
# ->    p_load=1.65 (1.31-1.78) p_full=1.52 (1.21-1.66) c_load=0.04 (0.01-0.15) c_empty=0.03 (0.01-0.14) p_room=8.0 (7.5-10.2) c_room=180 (70-280)
# -> copies balanced n=20000000: runs=5 ok=5 ns=8.6 (7.5-9.3) vs_copies=1.0
# ->    p_load=0.91 (0.62-1.01) p_full=0.82 (0.54-0.91) c_load=0.010 (0.004-0.025) c_empty=0.008 (0.002-0.024) p_room=10.8 (10.0-13.3) c_room=560 (510-710)
# -> copies_apart balanced n=20000000: runs=5 ok=5 ns=3.20 (3.10-3.60) vs_copies=0.37
# ->    p_load=0.040 (0.028-0.053) p_full=0.019 (0.012-0.031) c_load=0.004 (0.001-0.041) c_empty=0.003 (0.000-0.040) p_room=47 (44-63) c_room=850 (790-880)
# -> two_lines balanced n=20000000: runs=5 ok=5 ns=18.5 (16.8-19.9) vs_copies=2.2
# ->    p_load=1.73 (1.50-1.84) p_full=0.73 (0.49-0.84) c_load=1.024 (1.004-1.045) c_empty=0.024 (0.004-0.045) p_room=64 (44-103) c_room=956 (918-974)
# -> copies producer_slow n=20000000: runs=5 ok=5 ns=34.8 (34.2-35.6) vs_copies=1.0 minus_work=6.1 (5.5-6.9)
# ->    p_load=0.0010 (0.0010-0.0038) p_full=0.0000 (0.0000-0.0028) c_load=1.63 (1.58-2.25) c_empty=1.30 (1.25-1.95) p_room=1016.0 (1016.0-1017.0) c_room=3.03 (3.01-3.30)
# ->    p_found=0.000984 1/p_room=0.0009843 c_found=0.331 1/c_room=0.33
# -> copies_apart producer_slow n=20000000: runs=5 ok=5 ns=34.50 (33.90-34.70) vs_copies=0.99 minus_work=5.80 (5.20-6.00)
# ->    p_load=0.003 (0.001-0.022) p_full=0.002 (0.000-0.021) c_load=1.70 (1.58-1.91) c_empty=1.34 (1.22-1.57) p_room=1015.0 (1015.0-1016.0) c_room=2.82 (2.79-2.96)
# ->    p_found=0.0009844 1/p_room=0.0009852 c_found=0.355 1/c_room=0.3547
# -> two_lines producer_slow n=20000000: runs=5 ok=5 ns=41.6 (40.3-43.2) vs_copies=1.2 minus_work=12.9 (11.6-14.5)
# ->    p_load=1.000 (1.000-1.020) p_full=0.000 (0.000-0.020) c_load=2.5 (2.1-5.2) c_empty=1.5 (1.1-4.2) p_room=1015.0 (1014.0-1018.0) c_room=4.9 (3.9-5.3)
# -> copies consumer_slow n=20000000: runs=5 ok=5 ns=50.7 (47.8-53.5) vs_copies=1.0 minus_work=22.0 (19.1-24.8)
# ->    p_load=14.1 (14.1-15.3) p_full=13.7 (13.7-14.9) c_load=0.001 (0.001-0.039) c_empty=0.000 (0.000-0.038) p_room=2.55 (2.24-3.06) c_room=1022.0 (1021.0-1022.0)
# ->    p_found=0.39 1/p_room=0.392 c_found=0.0009789 1/c_room=0.0009785
# -> copies_apart consumer_slow n=20000000: runs=5 ok=5 ns=48.2 (45.2-49.1) vs_copies=0.95 minus_work=19.5 (16.5-20.4)
# ->    p_load=13.18 (13.05-13.80) p_full=12.81 (12.70-13.49) c_load=0.002 (0.001-0.020) c_empty=0.001 (0.000-0.019) p_room=2.91 (2.55-3.29) c_room=1022.0 (1021.0-1022.0)
# ->    p_found=0.35 1/p_room=0.3439 c_found=0.000979 1/c_room=0.0009785
# -> two_lines consumer_slow n=20000000: runs=5 ok=5 ns=65.1 (60.7-67.4) vs_copies=1.3 minus_work=36.4 (32.0-38.7)
# ->    p_load=10.6 (9.8-11.3) p_full=9.6 (8.8-10.3) c_load=1.023 (1.000-1.028) c_empty=0.023 (0.000-0.028) p_room=1.89 (1.83-2.11) c_room=1021.0 (1021.0-1022.0)
# -> work alone: runs=5 ns per call=28.70 (28.50-29.30)
# -> pmu work alone: runs=5 cycles per call=120.80 (120.60-121.00)
# -> pmu copies balanced: runs=10 ns=8.1 (6.6-8.7)
# ->    producer: hitm_rd=0.081 (0.075-0.087) rfo=0.162 (0.157-0.168) clears=0.0220 (0.0204-0.0262) fb_hit=0.0340 (0.0320-0.0380) cycles=28.8 (24.6-32.0) stalls_l1d=11.0 (8.5-11.1) bound_on_stores=0.36 (0.30-0.48)
# ->    consumer: hitm_rd=0.036 (0.030-0.041) rfo=0.081 (0.075-0.087) clears=0.085 (0.082-0.094) fb_hit=0.624 (0.588-0.652) cycles=29.0 (24.3-33.0) stalls_l1d=12.8 (9.8-15.7) bound_on_stores=0.56 (0.44-0.70)
# -> pmu copies_apart balanced: runs=10 ns=3.0 (2.8-5.6)
# ->    producer: hitm_rd=0.015 (0.013-0.049) rfo=0.1391 (0.1389-0.1433) clears=0.0036 (0.0032-0.0114) fb_hit=0.144 (0.136-0.152) cycles=11.4 (10.6-12.7) stalls_l1d=3.86 (3.22-4.06) bound_on_stores=0.30 (0.12-0.42)
# ->    consumer: hitm_rd=0.00540 (0.00540-0.00560) rfo=0.015 (0.013-0.049) clears=0.015 (0.013-0.042) fb_hit=0.024 (0.016-0.026) cycles=9.9 (9.4-10.9) stalls_l1d=0.66 (0.60-0.80) bound_on_stores=0.36 (0.28-0.66)
# -> pmu ro_on_tail balanced: runs=10 ns=14.7 (9.4-18.3)
# ->    producer: hitm_rd=0.008 (0.003-0.041) rfo=0.40 (0.25-0.46) clears=0.070 (0.048-0.080) fb_hit=2.57 (2.08-2.76) cycles=62 (37-78) stalls_l1d=32 (17-41) bound_on_stores=15 (2-23)
# ->    consumer: hitm_rd=0.27 (0.13-0.33) rfo=0.008 (0.003-0.041) clears=0.145 (0.096-0.172) fb_hit=0.92 (0.82-1.17) cycles=47 (36-59) stalls_l1d=17.0 (16.5-20.4) bound_on_stores=0.000 (0.000-0.040)
# -> pmu ro_per_side balanced: runs=10 ns=12.5 (10.8-13.9)
# ->    producer: hitm_rd=0.121 (0.095-0.129) rfo=0.215 (0.201-0.221) clears=0.050 (0.037-0.051) fb_hit=0.16 (0.12-0.27) cycles=43.3 (39.6-47.6) stalls_l1d=15.3 (13.6-17.9) bound_on_stores=1.48 (1.26-1.62)
# ->    consumer: hitm_rd=0.093 (0.081-0.098) rfo=0.121 (0.095-0.129) clears=0.122 (0.106-0.131) fb_hit=2.13 (1.84-2.32) cycles=46.0 (40.9-49.7) stalls_l1d=22.7 (20.3-27.1) bound_on_stores=0.16 (0.08-0.20)
# -> pmu ro_per_side_folly balanced: runs=10 ns=12.8 (12.0-15.7)
# ->    producer: hitm_rd=0.117 (0.104-0.133) rfo=0.211 (0.203-0.233) clears=0.050 (0.049-0.063) fb_hit=0.21 (0.15-0.28) cycles=45.0 (43.4-47.3) stalls_l1d=14.9 (10.0-16.4) bound_on_stores=1.32 (0.84-1.78)
# ->    consumer: hitm_rd=0.087 (0.080-0.109) rfo=0.117 (0.104-0.133) clears=0.116 (0.110-0.137) fb_hit=2.18 (2.04-2.27) cycles=48.2 (46.6-49.9) stalls_l1d=24.9 (23.7-27.4) bound_on_stores=0.18 (0.14-0.32)
# -> pmu copies producer_slow: runs=10 ns=34.7 (34.3-36.3)
# ->    producer: hitm_rd=0.00100 (0.00100-0.00100) rfo=0.710 (0.679-0.757) clears=0.322 (0.304-0.350) fb_hit=0.970 (0.960-0.970) cycles=134.3 (133.6-135.3) stalls_l1d=17.4 (17.3-18.5) bound_on_stores=0.10 (0.00-0.20)
# ->    consumer: hitm_rd=0.670 (0.636-0.721) rfo=0.0010 (0.0010-0.0020) clears=0.292 (0.282-0.330) fb_hit=0.72 (0.69-0.79) cycles=119.6 (117.2-120.6) stalls_l1d=46 (38-48) bound_on_stores=0.00 (0.00-0.00)
# -> pmu copies consumer_slow: runs=10 ns=53 (46-57)
# ->    producer: hitm_rd=0.444 (0.416-0.459) rfo=0.517 (0.497-0.526) clears=0.256 (0.246-0.266) fb_hit=0.51 (0.46-0.61) cycles=196 (167-197) stalls_l1d=67 (53-68) bound_on_stores=6.8 (5.6-7.3)
# ->    consumer: hitm_rd=0.391 (0.372-0.399) rfo=0.444 (0.416-0.459) clears=0.545 (0.505-0.578) fb_hit=1.570 (1.570-1.580) cycles=197 (175-199) stalls_l1d=48.9 (45.5-53.1) bound_on_stores=0.00 (0.00-0.00)
# -> pmu copies_apart producer_slow: runs=10 ns=34.8 (34.0-37.0)
# ->    producer: hitm_rd=0.00100 (0.00100-0.00100) rfo=0.753 (0.705-0.790) clears=0.340 (0.306-0.359) fb_hit=0.010 (0.010-0.030) cycles=135.1 (134.2-136.2) stalls_l1d=2.8 (2.4-3.8) bound_on_stores=1.00 (0.60-1.50)
# ->    consumer: hitm_rd=0.714 (0.673-0.747) rfo=0.00100 (0.00100-0.00100) clears=0.308 (0.295-0.345) fb_hit=0.740 (0.690-0.750) cycles=117.0 (114.4-120.2) stalls_l1d=40.9 (37.1-46.3) bound_on_stores=0.00 (0.00-0.00)
# -> pmu copies_apart consumer_slow: runs=10 ns=48 (45-55)
# ->    producer: hitm_rd=0.34 (0.31-0.44) rfo=0.462 (0.448-0.520) clears=0.228 (0.201-0.261) fb_hit=0.38 (0.29-0.57) cycles=180 (167-184) stalls_l1d=57 (45-61) bound_on_stores=8.0 (7.4-8.9)
# ->    consumer: hitm_rd=0.308 (0.293-0.367) rfo=0.34 (0.31-0.44) clears=0.36 (0.35-0.48) fb_hit=0.57 (0.51-0.62) cycles=177 (170-182) stalls_l1d=32.0 (29.1-34.6) bound_on_stores=0.00 (0.00-0.00)
```

</details>

Phần PMU dùng hai sự kiện của [mesi.md mục 5.2](../../../../../memory/cache/coherence/mesi/mesi.md) và năm sự kiện khác. `perf record` lấy một mẫu mỗi khi một sự kiện đếm đủ một chu kỳ lấy mẫu (period). Số mỗi phần tử là số mẫu nhân chu kỳ lấy mẫu rồi chia n, nên là số ước lượng. Mẫu được chia cho producer hay consumer theo thread id.

<div align="center">

| Cột | Sự kiện | Intel mô tả |
|:---|:---|:---|
| `hitm_rd` | [`ocr.demand_data_rd.l3_hit.snoop_hitm`](https://github.com/torvalds/linux/blob/v6.8/tools/perf/pmu-events/arch/x86/meteorlake/cache.json#L980) | *"demand data reads that resulted in a snoop hit in another cores caches, data forwarding is required as the data is modified"* |
| `rfo` | [`offcore_requests.demand_rfo`](https://github.com/torvalds/linux/blob/v6.8/tools/perf/pmu-events/arch/x86/meteorlake/cache.json#L1066) | *"Demand RFO requests including regular RFOs, locks, ItoM"* |
| `clears` | [`machine_clears.memory_ordering`](https://github.com/torvalds/linux/blob/v6.8/tools/perf/pmu-events/arch/x86/meteorlake/memory.json#L78) | *"Number of machine clears due to memory ordering conflicts."* |
| `fb_hit` | [`mem_load_retired.fb_hit`](https://github.com/torvalds/linux/blob/v6.8/tools/perf/pmu-events/arch/x86/meteorlake/cache.json#L591) | *"demand load requests that missed the L1, but hit the FB(fill buffer)"* |
| `cycles` | `cycles` | Số chu kỳ của core |
| `stalls_l1d` | [`cycle_activity.stalls_l1d_miss`](https://github.com/torvalds/linux/blob/v6.8/tools/perf/pmu-events/arch/x86/meteorlake/pipeline.json#L537) | *"Execution stalls while L1 cache miss demand load is outstanding."* |
| `bound_on_stores` | [`exe_activity.bound_on_stores`](https://github.com/torvalds/linux/blob/v6.8/tools/perf/pmu-events/arch/x86/meteorlake/pipeline.json#L609) | *"Cycles where the Store Buffer was full and no loads caused an execution stall."* |

</div>

Ở mọi cặp ring và chế độ, `hitm_rd` của producer bằng `rfo` của consumer, ví dụ 0.081 và 0.081 ở `copies` khi chạy `balanced`. Line duy nhất producer đọc mà consumer sửa là line chỉ số của consumer. Mỗi lần producer đọc line đó, lần ghi `head` kế tiếp của consumer phải xin lại quyền sở hữu line một lần. Hai số bằng nhau cho thấy mẫu được chia đúng thread.

Phần 1, ba ring đầu (trung vị của 7 lần chạy, min-max trong ngoặc):

<div align="center">

| Ring | ns mỗi phần tử | `vs_copies` | `p_load` | `p_full` | `c_load` |
|:---|---:|---:|---:|---:|---:|
| `one_line` | 17.7 (15.0-24.7) | 2.2 | 1.5 (1.3-2.5) | 0.5 | 1.016 |
| `two_lines` | 17.5 (16.3-19.4) | 2.1 | 1.88 (1.27-2.11) | 0.88 | 1.014 |
| `copies` | 8.2 (7.3-8.9) | 1.0 | 0.68 (0.56-0.99) | 0.59 | 0.007 (0.004-0.020) |

</div>

- **Bản sao giảm số lần đọc của consumer.** Consumer đọc `tail` 1.014 lần mỗi phần tử ở `two_lines`, và khoảng 0.007 lần ở `copies`. Thời gian giảm từ 17.5 ns xuống 8.2 ns.
- **Producer là bên nhanh hơn, nên vẫn đọc lại nhiều.** `p_full` 0.59 cho thấy producer thấy ring vẫn đầy 0.59 lần mỗi phần tử. `p_room` 11.2 cho thấy một lần đọc lại tìm được chỗ chỉ thấy khoảng 11 ô trống. Ring vì vậy gần như luôn đầy, tức producer nhanh hơn consumer. Trên ring gần đầy, bản sao của producer hết đúng chỉ sau vài lần push, nên producer đọc `head` 0.68 lần mỗi phần tử.
- **Tách hai chỉ số ra hai line gần như không giúp gì.** Hai khoảng min-max của `one_line` và `two_lines` chồng lên nhau. Cả hai đều đọc chỉ số bên kia ở mọi lần gọi (`c_load` 1.016 và 1.014), nên line vẫn chuyển ở mỗi phần tử. Đó là chia sẻ thật, đệm không chữa được, như [mesi.md mục 8.3](../../../../../memory/cache/coherence/mesi/mesi.md) đã thấy.

Ring có bản sao của mesi.md mục 8.3 chạy cùng các vòng với lab này và tốn 2.75 ns mỗi phần tử (2.59-2.90), còn `copies` tốn 8.2 ns. Chương trình đó ghim thread vào CPU 1 và 3. Output in `smt_siblings=1-2` và `smt_siblings=3-4`, nên CPU 1 và 3 là hyper-thread còn lại của hai P-core chứa CPU 2 và 4, và hai chương trình chạy trên cùng hai core. Hai chương trình khác nhau ở tám điểm. Bốn ring dưới đây mỗi ring đổi một điểm của `copies` cho giống chương trình kia:

<div align="center">

| Ring | Điểm đổi so với `copies` | ns mỗi phần tử | `p_load` | `p_room` | `c_load` |
|:---|:---|---:|---:|---:|---:|
| `copies` | Không đổi | 8.2 (7.3-8.9) | 0.68 (0.56-0.99) | 11.2 | 0.007 |
| `copies_inline` | Push và pop được inline | 6.00 (5.60-6.20) | 0.41 (0.31-0.46) | 26.9 | 0.21 |
| `copies_int` | Ô 4 byte (`uint32_t`) | 10.8 (8.3-12.7) | 1.22 (0.86-1.48) | 8.8 | 0.009 |
| `copies_apart` | Mỗi bản sao một line riêng | 2.90 (2.80-3.10) | 0.023 (0.022-0.036) | 65 | 0.0054 |
| `copies_wide` | Chỉ số `uint64_t` | 7.7 (7.0-9.1) | 0.61 (0.36-1.03) | 12.1 | 0.011 |
| `mesi_way3` | Chương trình của mesi.md | 2.75 (2.59-2.90) | 0.030 (0.022-0.064) | Không đếm | 0.029 |

</div>

- **Điểm quyết định là chỗ đặt bản sao.** Chỉ riêng việc cho mỗi bản sao một line riêng đã đưa ring từ 8.2 ns xuống 2.90 ns, và `p_load` từ 0.68 xuống 0.023 lần mỗi phần tử. Đó là cách xếp của chương trình ở mesi.md mục 8.3 và của `SPSCQueue` của Rigtorp ([`SPSCQueue.h`, dòng 215-221](https://github.com/rigtorp/SPSCQueue/blob/v1.1/include/rigtorp/SPSCQueue.h#L215-L221)). Khoảng 2.80-3.10 ns chồng lên khoảng 2.59-2.90 ns của `mesi_way3`.
- **Inline giúp một phần.** `copies_inline` tốn 6.00 ns. Ring cách xa trạng thái đầy hơn (`p_room` 26.9), nhưng cả hai bên vẫn đọc lại (`p_load` 0.41, `c_load` 0.21).
- **Ô 4 byte làm ring chậm hơn, chỉ số 64 bit không đổi gì đo được.** `copies_int` tốn 10.8 ns. Producer của nó đọc lại `head` 1.22 lần mỗi phần tử thay vì 0.68, và mỗi lần đọc lại chỉ thấy khoảng 9 ô trống (`p_room` 8.8, so với 11.2). Lab chỉ đo các con số này, không đo nguyên nhân của chúng. `copies_wide` tốn 7.7 ns, khoảng min-max chồng lên khoảng của `copies`.

Bốn điểm khác chưa được đổi riêng. Trong chương trình của mesi.md, sức chứa là hằng số lúc compile và mảng ô nằm trong đối tượng ring. Push bị từ chối thì spin ngay trong push, pop đọc `head` một lần thay vì hai, và thời gian đo từ trước khi tạo thread, không có barrier. `copies_apart` đã tới gần chương trình kia, nên lab không đo riêng ảnh hưởng của bốn điểm này.

Phần PMU cho thấy `copies` và `copies_apart` khác nhau ở đâu (chế độ `balanced`, số mỗi phần tử):

<div align="center">

| Bộ đếm | `copies` | `copies_apart` |
|:---|---:|---:|
| ns mỗi phần tử, khi chạy dưới `perf record` | 8.1 | 3.0 |
| `hitm_rd` của producer | 0.081 | 0.015 |
| `fb_hit` của consumer | 0.624 | 0.024 |
| `stalls_l1d` của consumer (chu kỳ) | 12.8 | 0.66 |
| `clears` của consumer | 0.085 | 0.015 |

</div>

Ở `copies`, line chỉ số của consumer chứa cả `head` lẫn `tail_copy_`. Producer đọc line đó mỗi khi đọc lại `head`, 0.081 lần mỗi phần tử theo `hitm_rd`, còn mỗi pop đọc `tail_copy_` từ chính line đó. Consumer có 0.624 lần đọc mỗi phần tử trúng một line đang được tải về, và core của nó đứng chờ L1d 12.8 chu kỳ mỗi phần tử. Ở `copies_apart`, `tail_copy_` nằm ở line chỉ consumer dùng, ring cách xa trạng thái đầy (`p_room` 65), và cả bốn số đều giảm hẳn. Bộ đếm không cho biết lần đọc trúng line đang tải về là lần đọc line nào. Lab cũng không chỉ ra bước nào giữ ring `copies` ở trạng thái gần đầy.

Phần 2 cho bên chậm thêm một vòng tính. Vòng tính chạy một mình tốn 28.70 ns mỗi lần (28.50-29.30):

<div align="center">

| Bên chậm | Ring | ns mỗi phần tử | Trừ vòng tính | `p_load` | `c_load` |
|:---|:---|---:|---:|---:|---:|
| Producer | `copies` | 34.8 (34.2-35.6) | +6.1 (5.5-6.9) | 0.0010 | 1.63 |
| Producer | `copies_apart` | 34.50 (33.90-34.70) | +5.80 (5.20-6.00) | 0.003 | 1.70 |
| Producer | `two_lines` | 41.6 (40.3-43.2) | +12.9 (11.6-14.5) | 1.000 | 2.5 |
| Consumer | `copies` | 50.7 (47.8-53.5) | +22.0 (19.1-24.8) | 14.1 | 0.001 |
| Consumer | `copies_apart` | 48.2 (45.2-49.1) | +19.5 (16.5-20.4) | 13.18 | 0.002 |
| Consumer | `two_lines` | 65.1 (60.7-67.4) | +36.4 (32.0-38.7) | 10.6 | 1.023 |

</div>

Bản sao chỉ bớt lần đọc của bên chậm. Bên nhanh phải chờ, và mỗi lần thử là một lần đọc lại chỉ số thật, có bản sao hay không. Khi consumer chậm, producer thấy ring đầy 13.7 lần mỗi phần tử (`p_full`) và đọc `head` 14.1 lần mỗi phần tử ở ring `copies`. Khi producer chậm, consumer thấy ring rỗng 1.30 lần mỗi phần tử (`c_empty`). Bên chậm thì gần như không đọc lại. Producer chậm đọc `head` 0.0010 lần mỗi phần tử ở `copies`, so với 1.000 lần ở `two_lines`. Consumer chậm đọc `tail` 0.001 lần, so với 1.023 lần.

Số lần đọc lại của bên chậm tính được chính xác. Một lần đọc lại tìm thấy $r$ ô trống thì đủ cho đúng $r$ lần push kế tiếp. Số lần đọc lại tìm được chỗ cho mỗi phần tử vì vậy là:

$$
p_{\text{load}} - p_{\text{full}} = \frac{1}{\bar{r}}
$$

với $\bar{r}$ là số ô trống trung bình mỗi lần, tức `p_room`. Khi producer chậm, `p_room` là 1016.0. Dòng thứ ba của chế độ đó in hai vế: `p_found=0.000984 1/p_room=0.0009843`, với `p_found` là vế trái. Lúc producer đọc lại, ring còn 1024 - 1016 = 8 phần tử, nên lần đọc lại kế tiếp đến sau 1016 lần push chứ không phải 1024. Phía consumer chậm cũng vậy: `c_room` là 1022.0, và dòng `c_found=0.0009789 1/c_room=0.0009785` cho hai vế bằng nhau.

Hai bên chậm không tốn như nhau, dù code hai bên đối xứng. Consumer chậm làm mỗi phần tử tốn thêm 22.0 ns so với vòng tính, producer chậm chỉ thêm 6.1 ns. Phần PMU đếm bên chậm trong hai chế độ (ring `copies`, số mỗi phần tử):

<div align="center">

| Bộ đếm của bên chậm | Producer chậm | Consumer chậm |
|:---|---:|---:|
| `cycles` | 134.3 | 197 |
| `stalls_l1d` (chu kỳ) | 17.4 | 48.9 |
| `hitm_rd` | 0.00100 | 0.391 |
| `rfo` | 0.710 | 0.444 |
| `fb_hit` | 0.970 | 1.570 |
| `bound_on_stores` (chu kỳ) | 0.10 | 0.00 |

</div>

Vòng tính chạy một mình tốn 120.80 chu kỳ mỗi lần (dòng `pmu work alone`). Theo các bộ đếm, lần đọc của bên chậm làm nó tốn thêm, còn lần ghi thì không:

- **Producer chậm chuyển line qua lần ghi.** Producer chậm gần như không đọc line nào consumer vừa sửa (`hitm_rd` 0.00100 mỗi phần tử). Phần lớn lần chuyển line của nó là lần ghi phải xin quyền sở hữu (`rfo` 0.710). Lần ghi nằm chờ trong store buffer trong lúc core chạy tiếp vòng tính, và store buffer gần như không bao giờ đầy (`bound_on_stores` 0.10 chu kỳ mỗi phần tử).
- **Consumer chậm phải đọc line producer vừa sửa.** Ring gần đầy (`p_room` 2.55), nên producer ghi vào một ô ngay khi consumer trả ô đó. Ô vừa trả thường nằm cùng line với ô consumer sắp đọc, nên line của ô chuyển qua lại giữa hai core. Consumer gần như không đọc line chỉ số của producer (`c_load` 0.001), vậy mà vẫn đọc line bị producer sửa 0.391 lần mỗi phần tử. Core của nó đứng chờ L1d 48.9 chu kỳ mỗi phần tử, so với 17.4 ở producer chậm.
- **Chỗ đặt bản sao không phải nguyên nhân.** `copies_apart` cho cùng kiểu chênh lệch: +5.80 ns khi producer chậm, +19.5 ns khi consumer chậm.

Lab không chia 197 chu kỳ thành từng phần. Core thực thi không theo thứ tự (out-of-order), nên chu kỳ chờ L1d chồng lên vòng tính, và các bộ đếm không cộng lại thành phần chênh lệch. Câu "lần đọc tốn, lần ghi không" là cách đọc mà các bộ đếm ủng hộ, không phải một phép tách đã đo.

## 5. Bố cục bộ nhớ

### 5.1. Nhóm biến theo bên ghi

Quy tắc chung là mỗi cache line chỉ chứa biến do một thread ghi, và biến chỉ đọc nằm ở line không ai ghi. Lớp ring xếp ba line như vậy ([dòng 116-125](code/spsc_ring.hpp#L116-L125)):

<div align="center">

| Line | Biến | Thread ghi | Thread đọc |
|:---|:---|:---|:---|
| 1 | `cap_`, `mask_`, `slots_` | Chỉ constructor | Cả hai |
| 2 | `tail_`, `head_copy_` | Producer | Producer, và consumer khi đọc lại `tail_` |
| 3 | `head_`, `tail_copy_` | Consumer | Consumer, và producer khi đọc lại `head_` |

</div>

Hình dưới so cách xếp này với sáu cách khác của lab ở mục 4.2. Mỗi khung là một cache line 64 byte, mỗi biến tô theo màu của thread ghi nó. Cột bên phải là trung vị ns mỗi phần tử ở phần 1 của Output.

<p align="center">
  <img src="images/layout.svg" alt="Bảy cách xếp biến trên cache line và thời gian trung vị mỗi phần tử: copies 8.2 ns, copies_apart 2.90 ns, two_lines 17.5 ns, one_line 17.7 ns, copies_swapped 27.4 ns, ro_on_tail 16.0 ns, ro_per_side 12.7 ns">
</p>

Ở lab, mỗi push và pop là một hàm không inline, nên mỗi lần gọi đọc lại các trường của ring từ bộ nhớ. Bốn cách xếp khác cho bốn kết quả:

- **Mỗi bản sao một line riêng (`copies_apart`): 2.90 ns, `vs_copies` 0.35.** Đây là cách xếp của Rigtorp và của mesi.md mục 8.3, nhanh nhất trong lab khi hai bên chạy hết tốc độ (mục 4.2). Ở `copies`, bản sao của consumer nằm chung line với `head`, line mà producer đọc mỗi khi đọc lại. Ở `copies_apart`, line mà bên kia đọc chỉ chứa chỉ số. Khi một bên chậm, hai cách xếp gần như ngang nhau: 34.50 so với 34.8 ns khi producer chậm, 48.2 so với 50.7 ns khi consumer chậm. Cái giá là bộ nhớ: ring chiếm 320 byte thay vì 192 byte.
- **Bản sao nằm ở line của bên kia (`copies_swapped`): 27.4 ns, `vs_copies` 3.3.** Mỗi push đọc `head_copy_`, nay nằm cạnh `head` mà mỗi pop ghi. Mỗi pop đọc `tail_copy_`, nay nằm cạnh `tail` mà mỗi push ghi. Ring này chậm hơn cả hai ring không có bản sao. `c_load` vẫn chỉ là 0.014, như ở một ring có bản sao, vì bộ đếm chỉ đếm lần đọc chỉ số thật. Giá nằm ở chỗ đặt bản sao, thứ bộ đếm đó không thấy.
- **Trường chỉ đọc nằm ở line của `tail` (`ro_on_tail`): 16.0 ns, `vs_copies` 2.0.** Mã máy của pop ở đầu Output cho thấy mỗi pop đọc `slots` (`701c: mov rdx,QWORD PTR [rdi+0x10]`) và `mask` (`7020: and eax,DWORD PTR [rdi+0xc]`). Hai trường này nằm trên line của `tail` ở offset 0 (`[rdi]`), chỉ số mà mỗi push ghi và pop đọc lại ở lệnh `7040`. Đó là biến chỉ đọc nằm cạnh biến bị ghi, như ở [mesi.md mục 6.2](../../../../../memory/cache/coherence/mesi/mesi.md).
- **Mỗi bên một bản trường chỉ đọc (`ro_per_side`): 12.7 ns, `vs_copies` 1.5.** Đây là cách folly chia trường. Mỗi bên có một `Side` gồm bản copy của con trỏ, mask và size, chỉ số của mình và bản sao chỉ số bên kia ([`ProducerConsumerQueue.h`, dòng 204-210](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/ProducerConsumerQueue.h#L204-L210)). Mỗi `Side` được căn riêng ([dòng 270-271](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/ProducerConsumerQueue.h#L270-L271)). Lab căn mỗi bên theo 64 byte với chỉ số 32 bit, còn folly căn theo 128 byte trên x86-64 với chỉ số `uint64_t`. Hai ring thêm vào cho cùng kết quả: `ro_per_side_128` (căn 128 byte) tốn 12.8 ns (10.4-13.4), `ro_per_side_folly` (căn 128 byte, chỉ số `uint64_t`) tốn 12.7 ns (10.5-12.9). Ring chậm vì cách chia trường, không vì cách căn hay độ rộng chỉ số của lab.

Ở `ro_on_tail`, producer là bên chậm hơn: consumer thấy ring rỗng 0.12 lần mỗi phần tử, và mỗi lần đọc lại chỉ thấy khoảng 7 phần tử (`c_room` 7.2). Phần PMU đo được các lần chuyển line mà các trường chỉ đọc gây ra. Consumer đọc line bị producer sửa 0.27 lần mỗi phần tử, so với 0.036 ở `copies`. Producer xin lại quyền sở hữu line 0.40 lần mỗi phần tử, so với 0.162. Lần đọc của producer trúng line đang tải về 2.57 lần mỗi phần tử, và core của nó đứng chờ vì store buffer đầy 15 chu kỳ mỗi phần tử, so với 0.36 ở `copies`. Ring gần rỗng thì consumer cũng đọc ô ngay sau khi producer ghi. Con số 0.27 vì vậy là cận trên của số lần chuyển line do các trường chỉ đọc gây ra.

Ở `ro_per_side`, mã máy của pop cho thấy vì sao cách chia của folly chậm trong lab. Pop đọc `slots` (`739c: mov rdx,QWORD PTR [rdi+0x50]`) và `mask` (`73a0: and eax,DWORD PTR [rdi+0x4c]`) từ line của chính consumer, line chứa `head` và `tail_copy_`. Lần đọc ô cần cả hai giá trị đó. Producer đọc đúng line này mỗi khi đọc lại `head`, và trong lab producer là bên nhanh hơn. Ring gần đầy (`p_room` 8.0), nên producer đọc `head` 1.74 lần mỗi phần tử. So với `copies`, producer lấy line của consumer 0.121 lần mỗi phần tử thay vì 0.081. Lần đọc của consumer trúng line đang tải về 2.13 lần thay vì 0.624, và core của consumer đứng chờ L1d 22.7 chu kỳ thay vì 12.8. Ở `copies`, địa chỉ ô đến từ line chỉ đọc mà không ai ghi.

Comment của folly giả định một chế độ khác: "In steady state, where the two sides stay within a queue's worth of each other, that real read is rare rather than universal" ([dòng 86-88](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/ProducerConsumerQueue.h#L86-L88)). Lab không đo `ro_per_side` ở chế độ đó. Lab còn khác folly ở thứ tự trường trong một `Side`, ở `size` thay cho `cap`, ở phép so `>=` thay cho `==`, và ở lần đọc `head` thứ hai trong `pop()` của lớp ring.

Mảng ô cũng cần line riêng. `alloc()` căn mảng theo 64 byte và làm tròn kích thước lên bội của 64 ([dòng 112-113](code/spsc_ring.hpp#L112-L113)). Mảng vì vậy chiếm trọn các line của nó, và không đối tượng nào khác trên heap nằm chung line đầu hay line cuối với mảng. `SPSCQueue` của Rigtorp làm cùng việc bằng cách thêm ô đệm ở hai đầu mảng: "Padding to avoid false sharing between slots_ and adjacent allocations" ([`SPSCQueue.h`, dòng 203-204](https://github.com/rigtorp/SPSCQueue/blob/v1.1/include/rigtorp/SPSCQueue.h#L203-L204)).

### 5.2. Khoảng cách 128 byte

C++17 có hằng số `std::hardware_destructive_interference_size`. Chuẩn gọi nó là "the minimum recommended offset between two concurrently-accessed objects to avoid additional performance degradation due to contention introduced by the implementation" (N4861 [[hardware.interference]](https://timsong-cpp.github.io/cppwp/n4861/hardware.interference#1) đoạn 1). libstdc++ 11 chưa có hằng số này, nên thư viện cần thì tự chọn con số. Nhiều thư viện chọn 128 byte thay vì 64, và hai nguồn ghi lý do:

- **folly.** Khi thư viện chuẩn không có hằng số trên, folly dùng 128 cho mọi kiến trúc trừ Arm và S390X. Lý do được ghi là "pairs of cache lines also see destructive interference under heavy use of atomic operations, as observed for atomic increment on Sandy Bridge" ([`Align.h`, dòng 172-187](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/lang/Align.h#L172-L187)).
- **Sách tối ưu của Intel.** Mục 11.4.6 lấy con số 128 byte từ vi kiến trúc NetBurst: "bus reads typically fetch 128 bytes into a cache, the optimal spacing to minimize eviction of cached data is 128 bytes". Với vi kiến trúc Intel Core, cùng mục ghi "a synchronization variable should be placed alone and in separate cache line to avoid false-sharing". Mục 11.3.1 và quy tắc User/Source Coding Rule 18 cho cả hai cách: "Place each synchronization variable alone, separated by 128 bytes or in a separate cache line".

Bộ prefetch L2 tên Streamer có thể là cơ chế đứng sau hiện tượng cặp line mà folly thấy. Mục 3.7.3 của sách mô tả nó trên vi kiến trúc Intel Core: "The first access to one of the two cache lines in this block while it is in memory triggers the streamer to prefetch the pair line". Sách không nối bộ Streamer với false sharing, và lab không đo bộ prefetch nào.

Lab ở mục 4.2 đặt mọi ring sao cho `tail` bắt đầu một khối 128 byte, như comment đầu chương trình ghi. Ở ring `copies`, `head` nằm sau `tail` 64 byte, tức ở line thứ hai của cùng khối đó. Đó đúng là trường hợp khoảng cách 128 byte nhắm tới. Ring `copies_128` xếp ba nhóm biến cách nhau 128 byte và tốn 9.1 ns (8.2-10.2), còn `copies` tốn 8.2 ns (7.3-8.9). Hai khoảng chồng lên nhau, và `ro_per_side_128` cũng không nhanh hơn `ro_per_side` (12.8 ns so với 12.7 ns). Trên máy đo, khoảng cách 128 byte không đem lại gì đo được. [mesi.md mục 6.1](../../../../../memory/cache/coherence/mesi/mesi.md) cũng thấy cách 64 byte là đủ trên máy đo. Cái giá của 128 byte là bộ nhớ: ring `copies_128` chiếm 384 byte, ring `copies` chiếm 192 byte.

## 6. Đọc ghi theo lô

Mỗi lần ghi chỉ số là một lần cache line của chỉ số đó phải chuyển sang core kia khi bên kia đọc lại. `try_push_n` dựng tối đa `n` phần tử rồi ghi `tail_` một lần ([dòng 56-65](code/spsc_ring.hpp#L56-L65)). `try_pop_n` lấy tối đa `n` phần tử rồi ghi `head_` một lần ([dòng 93-106](code/spsc_ring.hpp#L93-L106)). Với lô `k` phần tử, mỗi phần tử chỉ còn chịu $1/k$ lần ghi chỉ số. Hai hàm tính ô của từng phần tử bằng `(t + i) & mask_`, nên lô vắt qua cuối mảng không cần tách hai đoạn như cách chép `memcpy` ở [ring-buffer.md mục 3.2](../../ring-buffer.md).

Chương trình dưới đây đo hai mặt của việc gom lô trên một ring 1024 ô `uint64_t`, và mỗi chế độ chạy 7 lần:

- **Phần 1** cho producer đẩy 100000000 phần tử nhanh hết mức, mỗi lần một lô `k` phần tử bằng `try_push_n`, và consumer lấy tối đa `k` phần tử mỗi lần bằng `try_pop_n`, với k = 1, 16, 64, 256. Chế độ `one` cũng chuyển từng phần tử, nhưng qua `try_push` và `try_pop`, không có bộ đệm lô. `vs_k1` và `vs_one` chia thời gian của chế độ đó cho thời gian của k = 1 và của `one`.
- **Phần 2** cho producer làm một phần tử mỗi $T = 1000$ ns (hằng `gap` trong code) và gửi đi khi đủ lô, với k = 1, 8, 64. Độ trễ của một phần tử là thời gian từ lúc producer làm nó tới lúc lần `try_pop_n` lấy được nó trả về.
- **Phần 3** chạy riêng việc của từng bên trên CPU 2, không có ring và không có thread kia (dòng `alone`). Vòng của producer điền bộ đệm lô rồi chép vào mảng 1024 ô bằng vòng lặp của `try_push_n`. Vòng của consumer chép ra bằng vòng lặp của `try_pop_n` rồi cộng. `tput_minus_slower` là thời gian ở phần 1 trừ thời gian của bên chậm hơn khi chạy một mình.

<details>
<summary>Code (batch.cpp)</summary>

```cpp
// Passes items from a producer on CPU 2 to a consumer on CPU 4 through an
// spsc_ring<uint64_t> of 1024 slots, publishing them in batches of k with
// try_push_n and try_pop_n of code/spsc_ring.hpp.
// tput: the producer pushes 1..n in batches of k, the consumer pops up to k
// per call and checks that the sum is n(n+1)/2. Prints ns per item (the
// consumer's time from leaving the start barrier to its last item, divided
// by n) and four counts per item: the calls of each side that moved items
// (each stores tail or head once) and the calls that moved nothing (ring
// full for the producer, empty for the consumer). k = one is k = 1 through
// try_push and try_pop instead: no batch buffer, no push_all, no _n call.
// lat: the producer makes one item every T = 1000 ns, whose value is the
// steady_clock time in ns when it was made, and pushes when k items are
// ready; the consumer pops up to 1024 per call and records now - value for
// every item it got. Prints the median, mean, p99 and max of that latency in
// ns, the expected wait for a batch to fill, (k - 1) / 2 * T, the producer's
// mean interval in ns and the same four counts per item.
// alone: one thread on CPU 2 does one side's work per item with no ring and
// no other thread. Side p fills the batch buffer and copies it into a
// 1024-slot array with the loop of try_push_n; side c copies k items out
// with the loop of try_pop_n and adds them. Prints ns per item.
// The two threads of tput and lat are named prod and cons, so that perf can
// count each side. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread batch.cpp -o batch
//   ./batch tput 16 100000000 1      (part, k, n, run)
//   ./batch tput one 100000000 1
//   ./batch lat 8 200000 1
//   ./batch alone_p 256 100000000 1
#include <pthread.h>
#include <sched.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <numeric>
#include <thread>
#include <vector>

#include "code/spsc_ring.hpp"

using ring = spsc_ring<uint64_t>;

// The ring's capacity, the largest batch. Each thread keeps its batch buffer
// on its own stack, so the two buffers never share a cache line.
const uint32_t max_k = 1024;

// Kept by one thread in its own locals: calls that moved items and calls
// that moved nothing.
struct counts {
    uint64_t moved = 0;
    uint64_t idle = 0;
};

void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof set, &set) != 0) {
        std::fprintf(stderr, "cannot pin to CPU %d\n", cpu);
        std::exit(1);
    }
}

int64_t now_ns() {
    auto t = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(t).count();
}

// Runs prod on CPU 2 and cons on CPU 4, both started by one barrier.
template <typename P, typename C>
void run_pair(P prod, C cons) {
    pthread_barrier_t start;
    pthread_barrier_init(&start, nullptr, 2);
    std::thread tp([&] {
        pin(2);
        pthread_setname_np(pthread_self(), "prod");
        pthread_barrier_wait(&start);
        prod();
    });
    std::thread tc([&] {
        pin(4);
        pthread_setname_np(pthread_self(), "cons");
        pthread_barrier_wait(&start);
        cons();
    });
    tp.join();
    tc.join();
    pthread_barrier_destroy(&start);
}

// Pushes src[0..m), calling try_push_n again at once for the rest when the
// ring takes fewer.
void push_all(ring &r, const uint64_t *src, uint32_t m, counts &c) {
    while (m != 0) {
        uint32_t got = r.try_push_n(src, m);
        if (got == 0) {
            ++c.idle;
            continue;
        }
        ++c.moved;
        src += got;
        m -= got;
    }
}

void print_counts(const counts &p, const counts &c, uint64_t n) {
    double k = static_cast<double>(n);
    std::printf(" p_store=%.4g p_full=%.4g c_store=%.4g c_empty=%.4g", p.moved / k,
                p.idle / k, c.moved / k, c.idle / k);
}

void print_ns(double ns) { std::printf(ns < 10 ? " ns=%.2f" : " ns=%.1f", ns); }

void tput(uint32_t k, uint64_t n, const char *run) {
    ring r(max_k);
    counts p, c;
    uint64_t sum = 0;
    double ns = 0;
    run_pair(
        [&] {
            counts pc;
            uint64_t src[max_k];
            for (uint64_t next = 1; next <= n; next += k) {
                uint32_t m = static_cast<uint32_t>(std::min<uint64_t>(k, n - next + 1));
                for (uint32_t i = 0; i < m; ++i) src[i] = next + i;
                push_all(r, src, m, pc);
            }
            p = pc;
        },
        [&] {
            counts cc;
            uint64_t s = 0, dst[max_k];
            auto t0 = std::chrono::steady_clock::now();
            for (uint64_t got = 0; got < n;) {
                uint32_t m = r.try_pop_n(dst, k);
                if (m == 0) {
                    ++cc.idle;
                    continue;
                }
                ++cc.moved;
                for (uint32_t i = 0; i < m; ++i) s += dst[i];
                got += m;
            }
            auto t1 = std::chrono::steady_clock::now();
            ns = std::chrono::duration<double, std::nano>(t1 - t0).count() / n;
            sum = s;
            c = cc;
        });
    std::printf("part=tput k=%u run=%s n=%llu", k, run, static_cast<unsigned long long>(n));
    print_ns(ns);
    print_counts(p, c, n);
    std::printf(" ok=%d\n", sum == n * (n + 1) / 2);
}

// tput with k = 1 through try_push and try_pop: the same loops and counters
// without the batch buffer, push_all and the _n functions.
void tput_one(uint64_t n, const char *run) {
    ring r(max_k);
    counts p, c;
    uint64_t sum = 0;
    double ns = 0;
    run_pair(
        [&] {
            counts pc;
            for (uint64_t v = 1; v <= n; ++v) {
                while (!r.try_push(v)) ++pc.idle;
                ++pc.moved;
            }
            p = pc;
        },
        [&] {
            counts cc;
            uint64_t s = 0, v;
            auto t0 = std::chrono::steady_clock::now();
            for (uint64_t got = 0; got < n;) {
                if (!r.try_pop(v)) {
                    ++cc.idle;
                    continue;
                }
                ++cc.moved;
                s += v;
                ++got;
            }
            auto t1 = std::chrono::steady_clock::now();
            ns = std::chrono::duration<double, std::nano>(t1 - t0).count() / n;
            sum = s;
            c = cc;
        });
    std::printf("part=tput k=one run=%s n=%llu", run, static_cast<unsigned long long>(n));
    print_ns(ns);
    print_counts(p, c, n);
    std::printf(" ok=%d\n", sum == n * (n + 1) / 2);
}

void lat(uint32_t k, uint64_t n, const char *run) {
    // T, the producer's gap between two items, in ns.
    const int64_t gap = 1000;
    ring r(max_k);
    std::vector<uint32_t> wait(n);
    counts p, c;
    double interval = 0;
    run_pair(
        [&] {
            counts pc;
            uint64_t src[max_k];
            uint32_t fill = 0;
            int64_t t0 = now_ns();
            for (uint64_t i = 0; i < n; ++i) {
                int64_t t;
                while ((t = now_ns()) < t0 + static_cast<int64_t>(i) * gap) {
                }
                src[fill++] = t;
                if (fill == k) {
                    push_all(r, src, k, pc);
                    fill = 0;
                }
            }
            if (fill != 0) push_all(r, src, fill, pc);
            interval = static_cast<double>(now_ns() - t0) / n;
            p = pc;
        },
        [&] {
            counts cc;
            uint64_t dst[max_k];
            for (uint64_t got = 0; got < n;) {
                uint32_t m = r.try_pop_n(dst, max_k);
                if (m == 0) {
                    ++cc.idle;
                    continue;
                }
                ++cc.moved;
                int64_t t = now_ns();
                for (uint32_t i = 0; i < m; ++i) wait[got + i] = t - dst[i];
                got += m;
            }
            c = cc;
        });
    std::sort(wait.begin(), wait.end());
    double median = n % 2 ? wait[n / 2] : (wait[n / 2 - 1] + wait[n / 2]) / 2.0;
    double mean = std::accumulate(wait.begin(), wait.end(), 0.0) / n;
    std::printf("part=lat k=%u run=%s n=%llu median=%.0f mean=%.0f p99=%u max=%u"
                " batch_wait=%.0f interval=%.0f",
                k, run, static_cast<unsigned long long>(n), median, mean, wait[n * 99 / 100],
                wait[n - 1], (k - 1) / 2.0 * gap, interval);
    print_counts(p, c, n);
    std::printf("\n");
}

// One side's work per item, alone on CPU 2: no ring indices, no other thread.
// The copy loops are those of try_push_n and try_pop_n; copy_in is a call, as
// push_all is in tput, and the consumer's loop is inline, as try_pop_n is.
__attribute__((noipa)) void copy_in(uint64_t *slots, uint32_t t, const uint64_t *src,
                                    uint32_t m) {
    for (uint32_t i = 0; i < m; ++i) slots[(t + i) & (max_k - 1)] = src[i];
}

void alone(char side, uint32_t k, uint64_t n, const char *run) {
    pin(2);
    std::vector<uint64_t> slots(max_k);
    std::iota(slots.begin(), slots.end(), 1);
    uint64_t s = 0, src[max_k], dst[max_k];
    uint32_t t = 0;
    auto t0 = std::chrono::steady_clock::now();
    if (side == 'p') {
        for (uint64_t next = 1; next <= n; next += k) {
            uint32_t m = static_cast<uint32_t>(std::min<uint64_t>(k, n - next + 1));
            for (uint32_t i = 0; i < m; ++i) src[i] = next + i;
            copy_in(slots.data(), t, src, m);
            t += m;
        }
    } else {
        for (uint64_t got = 0; got < n; got += k) {
            for (uint32_t i = 0; i < k; ++i) dst[i] = slots[(t + i) & (max_k - 1)];
            for (uint32_t i = 0; i < k; ++i) s += dst[i];
            t += k;
        }
    }
    auto t1 = std::chrono::steady_clock::now();
    double ns = std::chrono::duration<double, std::nano>(t1 - t0).count() / n;
    std::printf("part=alone_%c k=%u run=%s n=%llu", side, k, run,
                static_cast<unsigned long long>(n));
    print_ns(ns);
    std::printf(" check=%llu\n", static_cast<unsigned long long>(s + slots[n % max_k]));
}

int main(int argc, char **argv) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: batch tput|lat|alone_p|alone_c K N RUN\n");
        return 2;
    }
    uint32_t k = std::strtoul(argv[2], nullptr, 10);
    uint64_t n = std::strtoull(argv[3], nullptr, 10);
    if (std::strcmp(argv[1], "tput") == 0 && std::strcmp(argv[2], "one") == 0)
        tput_one(n, argv[4]);
    else if (std::strcmp(argv[1], "tput") == 0)
        tput(k, n, argv[4]);
    else if (std::strcmp(argv[1], "lat") == 0)
        lat(k, n, argv[4]);
    else if (std::strcmp(argv[1], "alone_p") == 0)
        alone('p', k, n, argv[4]);
    else if (std::strcmp(argv[1], "alone_c") == 0)
        alone('c', k, n, argv[4]);
    else
        return 2;
    return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# Runs batch, every run under the shared lab lock. Part 1: 7 rounds of tput
# with k = 1, one, 16, 64, 256 and n = 100000000. Part 2: 7 rounds of lat
# with k = 1, 8, 64 and n = 200000. Part 3: 7 rounds of alone, side p and c
# with k = 1, 16, 64, 256 and n = 100000000. Each round starts one mode
# later than the round before. Prints the machine conditions first and the
# load average again at the end; result lines also go to runs.txt. Build
# batch first, then run:
#   bash run.sh
lock=/tmp/lab.lock
echo "ac_online=$(cat /sys/class/power_supply/AC*/online)"
for c in 2 4; do
    d=/sys/devices/system/cpu/cpu${c}
    echo "cpu${c} governor=$(cat ${d}/cpufreq/scaling_governor)" \
         "epp=$(cat ${d}/cpufreq/energy_performance_preference)" \
         "smt_siblings=$(cat ${d}/topology/thread_siblings_list)"
done
echo "loadavg_before=$(cut -d' ' -f1-3 /proc/loadavg)"
: > runs.txt
tput_k=(1 one 16 64 256)
for run in 1 2 3 4 5 6 7; do
    for i in 0 1 2 3 4; do
        k=${tput_k[(i + run - 1) % 5]}
        flock "${lock}" ./batch tput "${k}" 100000000 "${run}" | tee -a runs.txt
    done
done
lat_k=(1 8 64)
for run in 1 2 3 4 5 6 7; do
    for i in 0 1 2; do
        k=${lat_k[(i + run - 1) % 3]}
        flock "${lock}" ./batch lat "${k}" 200000 "${run}" | tee -a runs.txt
    done
done
alone_m=("p 1" "c 1" "p 16" "c 16" "p 64" "c 64" "p 256" "c 256")
for run in 1 2 3 4 5 6 7; do
    for i in 0 1 2 3 4 5 6 7; do
        read -r side k <<< "${alone_m[(i + run - 1) % 8]}"
        flock "${lock}" ./batch "alone_${side}" "${k}" 100000000 "${run}" | tee -a runs.txt
    done
done
echo "loadavg_after=$(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# Summarizes runs.txt written by run.sh. Every value is the median over runs
# with the min-max in parentheses. tput, per k: the number of runs, how many
# passed the sum check (ok), ns per item, the ratio of its median to the
# medians at k = 1 and at k = one, and on a second line the four counts per
# item. lat, per k:
# the median, mean, p99 and max latency in ns; on a second line the expected
# batching wait (k - 1) / 2 * T with T = 1000 ns and how far the medians of
# the median and of the mean lie above those at k = 1; on a third line the
# producer's interval and the four counts per item. alone, per k: ns per
# item of side p and side c alone, the median of tput at that k, and how far
# it lies above the slower side alone. Run:
#   python3 sum.py runs.txt
import statistics
import sys


def ns_fmt(x):
    return f"{x:.1f}" if x >= 10 else f"{x:.2f}"


def cnt_fmt(x):
    if x == 0:
        return "0"
    return f"{x:.0f}" if x >= 100 else f"{x:#.3g}"


def int_fmt(x):
    return f"{x:.0f}"


def stat(vals, fmt):
    return f"{fmt(statistics.median(vals))} ({fmt(min(vals))}-{fmt(max(vals))})"


def col(g, key):
    return [float(r[key]) for r in g]


def med(g, key):
    return statistics.median(col(g, key))


parts = {}
with open(sys.argv[1]) as f:
    for line in f:
        r = dict(kv.split("=", 1) for kv in line.split())
        parts.setdefault(r["part"], {}).setdefault(r["k"], []).append(r)

counts = ("p_store", "p_full", "c_store", "c_empty")
tput = parts["tput"]
for k in ("1", "one", "16", "64", "256"):
    g = tput[k]
    ok = sum(r["ok"] == "1" for r in g)
    print(f"tput k={k}: runs={len(g)} ok={ok} ns={stat(col(g, 'ns'), ns_fmt)}"
          f" vs_k1={med(g, 'ns') / med(tput['1'], 'ns'):#.2g}"
          f" vs_one={med(g, 'ns') / med(tput['one'], 'ns'):#.2g}")
    print("   " + " ".join(f"{c}={stat(col(g, c), cnt_fmt)}" for c in counts))

lat = parts["lat"]
for k in ("1", "8", "64"):
    g = lat[k]
    cols = " ".join(f"{c}={stat(col(g, c), int_fmt)}" for c in ("median", "mean", "p99", "max"))
    print(f"lat k={k}: runs={len(g)} {cols}")
    print(f"   batch_wait={(int(k) - 1) / 2 * 1000:.0f}"
          f" median_minus_k1={med(g, 'median') - med(lat['1'], 'median'):+.0f}"
          f" mean_minus_k1={med(g, 'mean') - med(lat['1'], 'mean'):+.0f}")
    print(f"   interval={stat(col(g, 'interval'), int_fmt)} "
          + " ".join(f"{c}={stat(col(g, c), cnt_fmt)}" for c in counts))

for k in ("1", "16", "64", "256"):
    p, c = parts["alone_p"][k], parts["alone_c"][k]
    slower = max(med(p, "ns"), med(c, "ns"))
    print(f"alone k={k}: runs={len(p)}+{len(c)} p={stat(col(p, 'ns'), ns_fmt)}"
          f" c={stat(col(c, 'ns'), ns_fmt)} tput={ns_fmt(med(tput[k], 'ns'))}"
          f" tput_minus_slower={med(tput[k], 'ns') - slower:+.2f}")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread batch.cpp -o batch
bash run.sh
# -> ac_online=1
# -> cpu2 governor=powersave epp=balance_performance smt_siblings=1-2
# -> cpu4 governor=powersave epp=balance_performance smt_siblings=3-4
# -> loadavg_before=3.81 4.57 4.20
# -> part=tput k=1 run=1 n=100000000 ns=28.7 p_store=1 p_full=0.002879 c_store=1 c_empty=0.3865 ok=1
# -> part=tput k=one run=1 n=100000000 ns=4.79 p_store=1 p_full=0.5142 c_store=1 c_empty=0.09496 ok=1
# -> part=tput k=16 run=1 n=100000000 ns=2.19 p_store=0.0625 p_full=0.01136 c_store=0.0625 c_empty=0.2124 ok=1
# -> part=tput k=64 run=1 n=100000000 ns=1.35 p_store=0.01562 p_full=0.04281 c_store=0.01562 c_empty=0.008319 ok=1
# -> part=tput k=256 run=1 n=100000000 ns=1.12 p_store=0.003906 p_full=0.2719 c_store=0.003906 c_empty=0.004994 ok=1
# -> part=tput k=one run=2 n=100000000 ns=4.67 p_store=1 p_full=0.5024 c_store=1 c_empty=0.1427 ok=1
# -> part=tput k=16 run=2 n=100000000 ns=2.16 p_store=0.0625 p_full=0.01309 c_store=0.0625 c_empty=0.1599 ok=1
# -> part=tput k=64 run=2 n=100000000 ns=1.40 p_store=0.01562 p_full=0.04996 c_store=0.01562 c_empty=0.005078 ok=1
# -> part=tput k=256 run=2 n=100000000 ns=1.15 p_store=0.003906 p_full=0.3157 c_store=0.003906 c_empty=0.005849 ok=1
# -> part=tput k=1 run=2 n=100000000 ns=28.5 p_store=1 p_full=0.01455 c_store=1 c_empty=0.3891 ok=1
# -> part=tput k=16 run=3 n=100000000 ns=2.35 p_store=0.0625 p_full=0.008445 c_store=0.0625 c_empty=0.1904 ok=1
# -> part=tput k=64 run=3 n=100000000 ns=1.45 p_store=0.01562 p_full=0.0605 c_store=0.01562 c_empty=0.005309 ok=1
# -> part=tput k=256 run=3 n=100000000 ns=1.18 p_store=0.003906 p_full=0.2832 c_store=0.003906 c_empty=0.002752 ok=1
# -> part=tput k=1 run=3 n=100000000 ns=24.4 p_store=1 p_full=0.0009435 c_store=1 c_empty=0.4471 ok=1
# -> part=tput k=one run=3 n=100000000 ns=4.08 p_store=1 p_full=0.4402 c_store=1 c_empty=0.04255 ok=1
# -> part=tput k=64 run=4 n=100000000 ns=1.50 p_store=0.01562 p_full=0.06364 c_store=0.01562 c_empty=0.001854 ok=1
# -> part=tput k=256 run=4 n=100000000 ns=1.23 p_store=0.003906 p_full=0.2686 c_store=0.003906 c_empty=0.001871 ok=1
# -> part=tput k=1 run=4 n=100000000 ns=24.8 p_store=1 p_full=0.00213 c_store=1 c_empty=0.4349 ok=1
# -> part=tput k=one run=4 n=100000000 ns=4.18 p_store=1 p_full=0.5583 c_store=1 c_empty=0.03356 ok=1
# -> part=tput k=16 run=4 n=100000000 ns=2.16 p_store=0.0625 p_full=0.0121 c_store=0.0625 c_empty=0.1678 ok=1
# -> part=tput k=256 run=5 n=100000000 ns=1.23 p_store=0.003906 p_full=0.3198 c_store=0.003906 c_empty=0.004095 ok=1
# -> part=tput k=1 run=5 n=100000000 ns=19.2 p_store=1 p_full=0.001086 c_store=1 c_empty=0.3688 ok=1
# -> part=tput k=one run=5 n=100000000 ns=4.98 p_store=1 p_full=0.5315 c_store=1 c_empty=0.1137 ok=1
# -> part=tput k=16 run=5 n=100000000 ns=2.29 p_store=0.0625 p_full=0.01628 c_store=0.0625 c_empty=0.1949 ok=1
# -> part=tput k=64 run=5 n=100000000 ns=1.50 p_store=0.01562 p_full=0.04334 c_store=0.01562 c_empty=0.003187 ok=1
# -> part=tput k=1 run=6 n=100000000 ns=28.4 p_store=1 p_full=0.001974 c_store=1 c_empty=0.4585 ok=1
# -> part=tput k=one run=6 n=100000000 ns=4.46 p_store=1 p_full=0.4576 c_store=1 c_empty=0.1324 ok=1
# -> part=tput k=16 run=6 n=100000000 ns=2.06 p_store=0.0625 p_full=0.01483 c_store=0.0625 c_empty=0.1828 ok=1
# -> part=tput k=64 run=6 n=100000000 ns=1.41 p_store=0.01562 p_full=0.05295 c_store=0.01562 c_empty=0.004727 ok=1
# -> part=tput k=256 run=6 n=100000000 ns=1.18 p_store=0.003906 p_full=0.2933 c_store=0.003906 c_empty=0.003119 ok=1
# -> part=tput k=one run=7 n=100000000 ns=4.65 p_store=1 p_full=0.6042 c_store=1 c_empty=0.08651 ok=1
# -> part=tput k=16 run=7 n=100000000 ns=2.22 p_store=0.0625 p_full=0.02367 c_store=0.0625 c_empty=0.1868 ok=1
# -> part=tput k=64 run=7 n=100000000 ns=1.48 p_store=0.01562 p_full=0.05615 c_store=0.01562 c_empty=0.003178 ok=1
# -> part=tput k=256 run=7 n=100000000 ns=1.20 p_store=0.003906 p_full=0.321 c_store=0.003906 c_empty=0.003473 ok=1
# -> part=tput k=1 run=7 n=100000000 ns=19.0 p_store=1 p_full=0.0009251 c_store=1 c_empty=0.4116 ok=1
# -> part=lat k=1 run=1 n=200000 median=150 mean=159 p99=208 max=26367 batch_wait=0 interval=1000 p_store=1 p_full=0 c_store=0.9954 c_empty=880.3
# -> part=lat k=8 run=1 n=200000 median=3402 mean=3687 p99=7216 max=94425 batch_wait=3500 interval=1000 p_store=0.125 p_full=0 c_store=0.125 c_empty=937.4
# -> part=lat k=64 run=1 n=200000 median=31354 mean=31760 p99=63224 max=256029 batch_wait=31500 interval=1000 p_store=0.01562 p_full=0 c_store=0.01562 c_empty=934.4
# -> part=lat k=8 run=2 n=200000 median=3478 mean=3679 p99=7207 max=49478 batch_wait=3500 interval=1000 p_store=0.125 p_full=0 c_store=0.125 c_empty=931.6
# -> part=lat k=64 run=2 n=200000 median=32071 mean=31738 p99=63224 max=86177 batch_wait=31500 interval=1000 p_store=0.01562 p_full=0 c_store=0.01562 c_empty=940.1
# -> part=lat k=1 run=2 n=200000 median=134 mean=142 p99=185 max=27294 batch_wait=0 interval=1000 p_store=1 p_full=0 c_store=0.9958 c_empty=888.9
# -> part=lat k=64 run=3 n=200000 median=32178 mean=31741 p99=63223 max=79914 batch_wait=31500 interval=1000 p_store=0.01562 p_full=0 c_store=0.01562 c_empty=936.7
# -> part=lat k=1 run=3 n=200000 median=145 mean=151 p99=210 max=13455 batch_wait=0 interval=1000 p_store=1 p_full=0 c_store=0.9944 c_empty=896.9
# -> part=lat k=8 run=3 n=200000 median=3606 mean=3678 p99=7209 max=33881 batch_wait=3500 interval=1000 p_store=0.125 p_full=0 c_store=0.125 c_empty=948.5
# -> part=lat k=1 run=4 n=200000 median=138 mean=146 p99=192 max=31986 batch_wait=0 interval=1000 p_store=1 p_full=0 c_store=0.9954 c_empty=877
# -> part=lat k=8 run=4 n=200000 median=4139 mean=3702 p99=7217 max=53585 batch_wait=3500 interval=1000 p_store=0.125 p_full=0 c_store=0.125 c_empty=944.5
# -> part=lat k=64 run=4 n=200000 median=31380 mean=31721 p99=63221 max=79072 batch_wait=31500 interval=1000 p_store=0.01562 p_full=0 c_store=0.01562 c_empty=916.5
# -> part=lat k=8 run=5 n=200000 median=3506 mean=3690 p99=7216 max=85314 batch_wait=3500 interval=1000 p_store=0.125 p_full=0 c_store=0.125 c_empty=923.1
# -> part=lat k=64 run=5 n=200000 median=31953 mean=31747 p99=63226 max=86031 batch_wait=31500 interval=1000 p_store=0.01562 p_full=0 c_store=0.01562 c_empty=957.8
# -> part=lat k=1 run=5 n=200000 median=149 mean=154 p99=210 max=14898 batch_wait=0 interval=1000 p_store=1 p_full=0 c_store=0.9941 c_empty=876.5
# -> part=lat k=64 run=6 n=200000 median=31410 mean=31765 p99=63231 max=140774 batch_wait=31500 interval=1000 p_store=0.01562 p_full=0 c_store=0.01562 c_empty=919.5
# -> part=lat k=1 run=6 n=200000 median=140 mean=145 p99=192 max=5482 batch_wait=0 interval=1000 p_store=1 p_full=0 c_store=0.9963 c_empty=880.5
# -> part=lat k=8 run=6 n=200000 median=3230 mean=3669 p99=7214 max=162142 batch_wait=3500 interval=1000 p_store=0.125 p_full=0 c_store=0.125 c_empty=932.3
# -> part=lat k=1 run=7 n=200000 median=156 mean=162 p99=215 max=16464 batch_wait=0 interval=1000 p_store=1 p_full=0 c_store=0.9941 c_empty=845.8
# -> part=lat k=8 run=7 n=200000 median=3256 mean=3673 p99=7200 max=58267 batch_wait=3500 interval=1000 p_store=0.125 p_full=0 c_store=0.125 c_empty=929.6
# -> part=lat k=64 run=7 n=200000 median=31910 mean=31762 p99=63228 max=144483 batch_wait=31500 interval=1000 p_store=0.01562 p_full=0 c_store=0.01562 c_empty=923
# -> part=alone_p k=1 run=1 n=100000000 ns=1.95 check=99998977
# -> part=alone_c k=1 run=1 n=100000000 ns=1.00 check=51249901953
# -> part=alone_p k=16 run=1 n=100000000 ns=0.80 check=99998977
# -> part=alone_c k=16 run=1 n=100000000 ns=0.95 check=51249901953
# -> part=alone_p k=64 run=1 n=100000000 ns=0.82 check=99998977
# -> part=alone_c k=64 run=1 n=100000000 ns=0.87 check=51249901953
# -> part=alone_p k=256 run=1 n=100000000 ns=0.57 check=99998977
# -> part=alone_c k=256 run=1 n=100000000 ns=0.64 check=51249901953
# -> part=alone_c k=1 run=2 n=100000000 ns=1.00 check=51249901953
# -> part=alone_p k=16 run=2 n=100000000 ns=0.80 check=99998977
# -> part=alone_c k=16 run=2 n=100000000 ns=0.95 check=51249901953
# -> part=alone_p k=64 run=2 n=100000000 ns=0.80 check=99998977
# -> part=alone_c k=64 run=2 n=100000000 ns=0.84 check=51249901953
# -> part=alone_p k=256 run=2 n=100000000 ns=0.57 check=99998977
# -> part=alone_c k=256 run=2 n=100000000 ns=0.64 check=51249901953
# -> part=alone_p k=1 run=2 n=100000000 ns=1.94 check=99998977
# -> part=alone_p k=16 run=3 n=100000000 ns=0.79 check=99998977
# -> part=alone_c k=16 run=3 n=100000000 ns=0.95 check=51249901953
# -> part=alone_p k=64 run=3 n=100000000 ns=0.78 check=99998977
# -> part=alone_c k=64 run=3 n=100000000 ns=0.84 check=51249901953
# -> part=alone_p k=256 run=3 n=100000000 ns=0.56 check=99998977
# -> part=alone_c k=256 run=3 n=100000000 ns=0.64 check=51249901953
# -> part=alone_p k=1 run=3 n=100000000 ns=1.95 check=99998977
# -> part=alone_c k=1 run=3 n=100000000 ns=0.97 check=51249901953
# -> part=alone_c k=16 run=4 n=100000000 ns=0.96 check=51249901953
# -> part=alone_p k=64 run=4 n=100000000 ns=0.79 check=99998977
# -> part=alone_c k=64 run=4 n=100000000 ns=0.87 check=51249901953
# -> part=alone_p k=256 run=4 n=100000000 ns=0.55 check=99998977
# -> part=alone_c k=256 run=4 n=100000000 ns=0.63 check=51249901953
# -> part=alone_p k=1 run=4 n=100000000 ns=1.92 check=99998977
# -> part=alone_c k=1 run=4 n=100000000 ns=0.98 check=51249901953
# -> part=alone_p k=16 run=4 n=100000000 ns=0.80 check=99998977
# -> part=alone_p k=64 run=5 n=100000000 ns=0.78 check=99998977
# -> part=alone_c k=64 run=5 n=100000000 ns=0.84 check=51249901953
# -> part=alone_p k=256 run=5 n=100000000 ns=0.55 check=99998977
# -> part=alone_c k=256 run=5 n=100000000 ns=0.63 check=51249901953
# -> part=alone_p k=1 run=5 n=100000000 ns=1.91 check=99998977
# -> part=alone_c k=1 run=5 n=100000000 ns=0.97 check=51249901953
# -> part=alone_p k=16 run=5 n=100000000 ns=0.80 check=99998977
# -> part=alone_c k=16 run=5 n=100000000 ns=0.98 check=51249901953
# -> part=alone_c k=64 run=6 n=100000000 ns=0.86 check=51249901953
# -> part=alone_p k=256 run=6 n=100000000 ns=0.55 check=99998977
# -> part=alone_c k=256 run=6 n=100000000 ns=0.64 check=51249901953
# -> part=alone_p k=1 run=6 n=100000000 ns=1.94 check=99998977
# -> part=alone_c k=1 run=6 n=100000000 ns=0.97 check=51249901953
# -> part=alone_p k=16 run=6 n=100000000 ns=0.79 check=99998977
# -> part=alone_c k=16 run=6 n=100000000 ns=0.95 check=51249901953
# -> part=alone_p k=64 run=6 n=100000000 ns=0.78 check=99998977
# -> part=alone_p k=256 run=7 n=100000000 ns=0.55 check=99998977
# -> part=alone_c k=256 run=7 n=100000000 ns=0.63 check=51249901953
# -> part=alone_p k=1 run=7 n=100000000 ns=1.95 check=99998977
# -> part=alone_c k=1 run=7 n=100000000 ns=0.98 check=51249901953
# -> part=alone_p k=16 run=7 n=100000000 ns=0.82 check=99998977
# -> part=alone_c k=16 run=7 n=100000000 ns=0.98 check=51249901953
# -> part=alone_p k=64 run=7 n=100000000 ns=0.79 check=99998977
# -> part=alone_c k=64 run=7 n=100000000 ns=0.85 check=51249901953
# -> loadavg_after=4.76 4.71 4.26
python3 sum.py runs.txt
# -> tput k=1: runs=7 ok=7 ns=24.8 (19.0-28.7) vs_k1=1.0 vs_one=5.3
# ->    p_store=1.00 (1.00-1.00) p_full=0.00197 (0.000925-0.0146) c_store=1.00 (1.00-1.00) c_empty=0.412 (0.369-0.459)
# -> tput k=one: runs=7 ok=7 ns=4.65 (4.08-4.98) vs_k1=0.19 vs_one=1.0
# ->    p_store=1.00 (1.00-1.00) p_full=0.514 (0.440-0.604) c_store=1.00 (1.00-1.00) c_empty=0.0950 (0.0336-0.143)
# -> tput k=16: runs=7 ok=7 ns=2.19 (2.06-2.35) vs_k1=0.088 vs_one=0.47
# ->    p_store=0.0625 (0.0625-0.0625) p_full=0.0131 (0.00844-0.0237) c_store=0.0625 (0.0625-0.0625) c_empty=0.187 (0.160-0.212)
# -> tput k=64: runs=7 ok=7 ns=1.45 (1.35-1.50) vs_k1=0.058 vs_one=0.31
# ->    p_store=0.0156 (0.0156-0.0156) p_full=0.0529 (0.0428-0.0636) c_store=0.0156 (0.0156-0.0156) c_empty=0.00473 (0.00185-0.00832)
# -> tput k=256: runs=7 ok=7 ns=1.18 (1.12-1.23) vs_k1=0.048 vs_one=0.25
# ->    p_store=0.00391 (0.00391-0.00391) p_full=0.293 (0.269-0.321) c_store=0.00391 (0.00391-0.00391) c_empty=0.00347 (0.00187-0.00585)
# -> lat k=1: runs=7 median=145 (134-156) mean=151 (142-162) p99=208 (185-215) max=16464 (5482-31986)
# ->    batch_wait=0 median_minus_k1=+0 mean_minus_k1=+0
# ->    interval=1000 (1000-1000) p_store=1.00 (1.00-1.00) p_full=0 (0-0) c_store=0.995 (0.994-0.996) c_empty=880 (846-897)
# -> lat k=8: runs=7 median=3478 (3230-4139) mean=3679 (3669-3702) p99=7214 (7200-7217) max=58267 (33881-162142)
# ->    batch_wait=3500 median_minus_k1=+3333 mean_minus_k1=+3528
# ->    interval=1000 (1000-1000) p_store=0.125 (0.125-0.125) p_full=0 (0-0) c_store=0.125 (0.125-0.125) c_empty=932 (923-948)
# -> lat k=64: runs=7 median=31910 (31354-32178) mean=31747 (31721-31765) p99=63224 (63221-63231) max=86177 (79072-256029)
# ->    batch_wait=31500 median_minus_k1=+31765 mean_minus_k1=+31596
# ->    interval=1000 (1000-1000) p_store=0.0156 (0.0156-0.0156) p_full=0 (0-0) c_store=0.0156 (0.0156-0.0156) c_empty=934 (916-958)
# -> alone k=1: runs=7+7 p=1.94 (1.91-1.95) c=0.98 (0.97-1.00) tput=24.8 tput_minus_slower=+22.86
# -> alone k=16: runs=7+7 p=0.80 (0.79-0.82) c=0.95 (0.95-0.98) tput=2.19 tput_minus_slower=+1.24
# -> alone k=64: runs=7+7 p=0.79 (0.78-0.82) c=0.85 (0.84-0.87) tput=1.45 tput_minus_slower=+0.60
# -> alone k=256: runs=7+7 p=0.55 (0.55-0.57) c=0.64 (0.63-0.64) tput=1.18 tput_minus_slower=+0.54
```

</details>

Chương trình thứ hai đếm sự kiện PMU khi chạy phần 1, với cùng file `batch`. `hitm` và `rfo` là hai sự kiện `hitm_rd` và `rfo` của mục 4.2:

- **Phần 4** dùng `perf stat` đếm cả process: chu kỳ, số lệnh, `hitm` và `rfo`, 7 lần mỗi chế độ.
- **Phần 5** lấy mẫu bằng `perf record` và cộng riêng cho thread `prod` và thread `cons`, 3 lần mỗi chế độ. `cons_share` là phần của consumer trong tổng số.
- **Phần 6** dùng `perf c2c` để biết lần đọc HITM rơi vào line nào: line của mảng ô trên heap, hay line chỉ số của ring trên stack. Phần này chạy 3 lần cho k = 1, `one` và k = 256. `heap_share` là phần của mảng ô trong số mẫu đọc HITM.

Lấy mẫu làm chương trình chậm đi, nên thời gian của phần 5 và 6 chỉ dùng để so trong chính phần đó.

<details>
<summary>Code (pmu.sh)</summary>

```bash
#!/bin/bash
# Counts PMU events of tput with perf, every run under the shared lab lock,
# n = 100000000. Part 4: 7 rounds of perf stat over the whole process for
# k = 1, one, 16, 64, 256, each round starting one mode later: user-mode
# cycles, instructions, demand reads that got a line modified in another
# core (snoop_hitm) and demand RFOs. Part 5: 3 rounds of perf record with the
# same events, one sample every 10000019 cycles or instructions and every
# 20011 snoop_hitm or RFO events (few enough samples per second that the
# kernel does not throttle them), summed per thread name (prod, cons) by
# pmu.py. Part 6: 3 rounds of perf c2c record for k = 1, one, 256, which
# samples loads of 30 cycles or more and stores with their data address;
# pmu.py sums the HITM load samples (loads that got a line modified in the
# other core) of the lines on the main thread's stack (ring r) and of the
# heap lines (the slots). Prints the conditions first and the load average
# again at the end; result lines go to stat.txt, rec.txt, split.txt,
# c2c_runs.txt and c2c.txt. Build batch first, then run:
#   bash pmu.sh
lock=/tmp/lab.lock
export LC_ALL=C
echo "perf_event_paranoid=$(cat /proc/sys/kernel/perf_event_paranoid)"
echo "ac_online=$(cat /sys/class/power_supply/AC*/online)"
for c in 2 4; do
    d=/sys/devices/system/cpu/cpu${c}
    echo "cpu${c} governor=$(cat ${d}/cpufreq/scaling_governor)" \
         "epp=$(cat ${d}/cpufreq/energy_performance_preference)" \
         "smt_siblings=$(cat ${d}/topology/thread_siblings_list)"
done
echo "loadavg_before=$(cut -d' ' -f1-3 /proc/loadavg)"
ev=(cycles instructions ocr.demand_data_rd.l3_hit.snoop_hitm offcore_requests.demand_rfo)
per=(10000019 10000019 20011 20011)
stat_ev=$(printf 'cpu_core/%s/u,' "${ev[@]}")
rec_ev=$(for i in 0 1 2 3; do printf 'cpu_core/%s,period=%s/u,' "${ev[i]}" "${per[i]}"; done)
tput_k=(1 one 16 64 256)
: > stat.txt
for run in 1 2 3 4 5 6 7; do
    for i in 0 1 2 3 4; do
        k=${tput_k[(i + run - 1) % 5]}
        flock "${lock}" perf stat -x, --no-scale -e "${stat_ev%,}" \
            -- ./batch tput "${k}" 100000000 "${run}" 2>&1 | tee -a stat.txt | grep '^part'
    done
done
: > rec.txt
: > split.txt
for run in 1 2 3; do
    for i in 0 1 2 3 4; do
        k=${tput_k[(i + run - 1) % 5]}
        flock "${lock}" perf record -q -o pmu.data -e "${rec_ev%,}" \
            -- ./batch tput "${k}" 100000000 "${run}" | tee -a rec.txt
        taskset -c 12-19 nice -n 19 perf script -i pmu.data -F comm,event,period |
            taskset -c 12-19 nice -n 19 python3 pmu.py fold "${k}" "${run}" >> split.txt
    done
done
c2c_k=(1 one 256)
: > c2c_runs.txt
: > c2c.txt
for run in 1 2 3; do
    for i in 0 1 2; do
        k=${c2c_k[(i + run - 1) % 3]}
        flock "${lock}" perf c2c record -o c2c.data \
            -- ./batch tput "${k}" 100000000 "${run}" 2> /dev/null | tee -a c2c_runs.txt
        taskset -c 12-19 nice -n 19 perf c2c report -i c2c.data --stdio --no-source 2> /dev/null |
            taskset -c 12-19 nice -n 19 python3 pmu.py c2c "${k}" "${run}" >> c2c.txt
    done
done
echo "loadavg_after=$(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (pmu.py)</summary>

```python
# Three uses. Fold: reads perf script lines (comm, period, event) of one
# perf record run on stdin and prints, per thread name prod and cons, the
# sum of the periods of each event. C2c: reads the perf c2c report of one
# run on stdin and prints the number of lines, HITM load samples, load
# samples and store samples of the lines on the main thread's stack
# (addresses from 0x7ff000000000: ring r with its tail_ and head_ lines, and
# the other locals of tput) and of the heap lines (the slots, from operator
# new). Sum: prints, per k, the median and min-max over runs of each perf
# stat count per item, the clock (cycles of both threads over twice the
# consumer's time; both threads run the whole time), ns per snoop_hitm read,
# and at k = 1 each run's ns, counts and clock and the correlation over runs
# of ns with each count; it stops if
# the events of one run were not counted for the same time, which would mean
# multiplexing. Then, from the folded perf record runs, each count per item
# and per thread, the cons share of each count, and the sum of the two
# threads' medians over the perf stat median (near 1 if sampling lost
# nothing). Last, from the c2c runs, the heap lines' share of the HITM
# samples and that share times the perf stat median of snoop_hitm per item.
# Run:
#   perf script -i pmu.data -F comm,event,period | python3 pmu.py fold K RUN
#   perf c2c report -i c2c.data --stdio --no-source | python3 pmu.py c2c K RUN
#   python3 pmu.py sum stat.txt rec.txt split.txt c2c_runs.txt c2c.txt
import statistics
import sys

short = {"cycles": "cycles", "instructions": "instr",
         "ocr.demand_data_rd.l3_hit.snoop_hitm": "hitm",
         "offcore_requests.demand_rfo": "rfo"}
order = ("cycles", "instr", "hitm", "rfo")
n = 100000000


def name(ev):
    return short[ev.split("/")[1].split(",")[0]]


def fmt(x):
    if x == 0:
        return "0"
    return f"{x:.1f}" if x >= 10 else f"{x:#.3g}"


def stat(vals):
    return f"{fmt(statistics.median(vals))} ({fmt(min(vals))}-{fmt(max(vals))})"


def fold(k, run):
    tot = {}
    for line in sys.stdin:
        f = line.split()
        if len(f) == 3 and f[0] in ("prod", "cons"):
            key = (f[0], name(f[2].rstrip(":")))
            tot[key] = tot.get(key, 0) + int(f[1])
    for side in ("prod", "cons"):
        print(f"k={k} run={run} side={side} "
              + " ".join(f"{e}={tot.get((side, e), 0)}" for e in order))


def c2c(k, run):
    tot = {}
    table = False
    for line in sys.stdin:
        if "Shared Data Cache Line Table" in line:
            table = True
        elif "Shared Cache Line Distribution" in line:
            break
        f = line.split()
        if table and len(f) > 12 and f[0].isdigit() and f[1].startswith("0x"):
            cls = "stack" if int(f[1], 16) >= 0x7ff000000000 else "heap"
            t = tot.setdefault(cls, [0, 0, 0, 0])
            for i, v in enumerate((1, int(f[5]), int(f[9]), int(f[10]))):
                t[i] += v
    print(f"k={k} run={run} " + " ".join(
        f"{c}_lines={t[0]} {c}_hitm={t[1]} {c}_loads={t[2]} {c}_stores={t[3]}"
        for c, t in sorted(tot.items())))


def c2c_sum(st, runs, path):
    ns = {}
    with open(runs) as f:
        for line in f:
            r = dict(kv.split("=", 1) for kv in line.split())
            ns.setdefault(r["k"], []).append(float(r["ns"]))
    g = {}
    with open(path) as f:
        for line in f:
            r = dict(kv.split("=", 1) for kv in line.split())
            g.setdefault(r["k"], []).append(r)
    for k in ("1", "one", "256"):
        rows = g[k]
        hitm = [int(r.get("heap_hitm", 0)) + int(r.get("stack_hitm", 0)) for r in rows]
        share = [int(r.get("heap_hitm", 0)) / h for r, h in zip(rows, hitm)]
        lines = sorted({r.get("heap_lines", "0") + "+" + r.get("stack_lines", "0") for r in rows})
        per_item = statistics.median(share) * statistics.median(r["hitm"] for r in st[k])
        print(f"c2c k={k}: runs={len(rows)} ns={stat(ns[k])} lines_heap+stack={','.join(lines)}"
              f" hitm_samples={statistics.median(hitm):.0f} ({min(hitm)}-{max(hitm)})")
        print(f"   heap_share={stat([x * 100 for x in share])}%"
              f" heap_hitm_per_item={fmt(per_item)}")


def runs_of(path):
    res = {}
    with open(path) as f:
        for line in f:
            if line.startswith("part="):
                r = dict(kv.split("=", 1) for kv in line.split())
                res.setdefault(r["k"], []).append(r)
            elif ",cpu_core/" in line:
                f2 = line.split(",")
                last = res[r["k"]][-1]
                if last.setdefault("run_time", f2[3]) != f2[3]:
                    sys.exit(f"multiplexed: {line}")
                last[name(f2[2])] = int(f2[0]) / n
    return res


def total(path):
    st = runs_of(path)
    for k in ("1", "one", "16", "64", "256"):
        g = st[k]
        ns = [float(r["ns"]) for r in g]
        cols = {e: [r[e] for r in g] for e in order}
        ghz = [r["cycles"] / (2 * float(r["ns"])) for r in g]
        per_hitm = [float(r["ns"]) / r["hitm"] for r in g]
        print(f"stat k={k}: runs={len(g)} ns={stat(ns)} ghz={stat(ghz)}")
        print("   " + " ".join(f"{e}={stat(cols[e])}" for e in order)
              + f" ns_per_hitm={stat(per_hitm)}")
        if k == "1":
            for r, c in zip(g, ghz):
                print(f"   run={r['run']} ns={r['ns']} ghz={c:.2f} "
                      + " ".join(f"{e}={fmt(r[e])}" for e in order)
                      + f" ns_per_hitm={float(r['ns']) / r['hitm']:.1f}")
            print("   corr_with_ns: " + " ".join(
                f"{e}={statistics.correlation(ns, v):+.2f}"
                for e, v in list(cols.items()) + [("ghz", ghz)]))
    return st


def split(st, rec, path):
    ns = {}
    with open(rec) as f:
        for line in f:
            r = dict(kv.split("=", 1) for kv in line.split())
            ns.setdefault(r["k"], []).append(float(r["ns"]))
    sides = {}
    with open(path) as f:
        for line in f:
            r = dict(kv.split("=", 1) for kv in line.split())
            sides.setdefault((r["k"], r["side"]), []).append({e: int(r[e]) / n for e in order})
    for k in ("1", "one", "16", "64", "256"):
        print(f"split k={k}: runs={len(ns[k])} ns={stat(ns[k])}")
        for side in ("prod", "cons"):
            g = sides[(k, side)]
            print(f"   {side} " + " ".join(f"{e}={stat([r[e] for r in g])}" for e in order))
        share = []
        for e in ("hitm", "rfo"):
            v = [c[e] / (c[e] + p[e]) * 100 for p, c in zip(sides[(k, "prod")], sides[(k, "cons")])
                 if c[e] + p[e] > 0]
            share.append(f"{e}={statistics.median(v):.0f}% ({min(v):.0f}-{max(v):.0f}%)")
        print("   cons_share " + " ".join(share))
        vs = []
        for e in order:
            both = sum(statistics.median(r[e] for r in sides[(k, side)]) for side in ("prod", "cons"))
            vs.append(f"{e}={both / statistics.median(r[e] for r in st[k]):.2f}")
        print("   split_vs_stat " + " ".join(vs))


if sys.argv[1] == "fold":
    fold(sys.argv[2], sys.argv[3])
elif sys.argv[1] == "c2c":
    c2c(sys.argv[2], sys.argv[3])
else:
    st = total(sys.argv[2])
    split(st, sys.argv[3], sys.argv[4])
    c2c_sum(st, sys.argv[5], sys.argv[6])
```

</details>

<details>
<summary>Output</summary>

```bash
bash pmu.sh
# -> perf_event_paranoid=1
# -> ac_online=1
# -> cpu2 governor=powersave epp=balance_performance smt_siblings=1-2
# -> cpu4 governor=powersave epp=balance_performance smt_siblings=3-4
# -> loadavg_before=4.76 4.75 4.18
# -> part=tput k=1 run=1 n=100000000 ns=27.3 p_store=1 p_full=0.002906 c_store=1 c_empty=0.4493 ok=1
# -> part=tput k=one run=1 n=100000000 ns=5.48 p_store=1 p_full=0.4155 c_store=1 c_empty=0.1968 ok=1
# -> part=tput k=16 run=1 n=100000000 ns=2.32 p_store=0.0625 p_full=0.01633 c_store=0.0625 c_empty=0.1895 ok=1
# -> part=tput k=64 run=1 n=100000000 ns=1.84 p_store=0.01562 p_full=0.09867 c_store=0.01562 c_empty=0.003691 ok=1
# -> part=tput k=256 run=1 n=100000000 ns=1.31 p_store=0.003906 p_full=0.2722 c_store=0.003906 c_empty=0.004771 ok=1
# -> part=tput k=one run=2 n=100000000 ns=5.48 p_store=1 p_full=0.5157 c_store=1 c_empty=0.1489 ok=1
# -> part=tput k=16 run=2 n=100000000 ns=2.48 p_store=0.0625 p_full=0.0103 c_store=0.0625 c_empty=0.1836 ok=1
# -> part=tput k=64 run=2 n=100000000 ns=2.07 p_store=0.01562 p_full=0.07829 c_store=0.01562 c_empty=0.009207 ok=1
# -> part=tput k=256 run=2 n=100000000 ns=1.41 p_store=0.003906 p_full=0.3186 c_store=0.003906 c_empty=0.004161 ok=1
# -> part=tput k=1 run=2 n=100000000 ns=28.6 p_store=1 p_full=0.02881 c_store=1 c_empty=0.415 ok=1
# -> part=tput k=16 run=3 n=100000000 ns=2.51 p_store=0.0625 p_full=0.02324 c_store=0.0625 c_empty=0.1637 ok=1
# -> part=tput k=64 run=3 n=100000000 ns=1.70 p_store=0.01562 p_full=0.0666 c_store=0.01562 c_empty=0.00751 ok=1
# -> part=tput k=256 run=3 n=100000000 ns=1.27 p_store=0.003906 p_full=0.2903 c_store=0.003906 c_empty=0.007489 ok=1
# -> part=tput k=1 run=3 n=100000000 ns=26.8 p_store=1 p_full=0.002154 c_store=1 c_empty=0.4122 ok=1
# -> part=tput k=one run=3 n=100000000 ns=4.87 p_store=1 p_full=0.5386 c_store=1 c_empty=0.08984 ok=1
# -> part=tput k=64 run=4 n=100000000 ns=1.59 p_store=0.01562 p_full=0.03972 c_store=0.01562 c_empty=0.007932 ok=1
# -> part=tput k=256 run=4 n=100000000 ns=1.33 p_store=0.003906 p_full=0.2968 c_store=0.003906 c_empty=0.004175 ok=1
# -> part=tput k=1 run=4 n=100000000 ns=23.7 p_store=1 p_full=0.007684 c_store=1 c_empty=0.4503 ok=1
# -> part=tput k=one run=4 n=100000000 ns=5.02 p_store=1 p_full=0.5147 c_store=1 c_empty=0.1342 ok=1
# -> part=tput k=16 run=4 n=100000000 ns=2.28 p_store=0.0625 p_full=0.01518 c_store=0.0625 c_empty=0.1785 ok=1
# -> part=tput k=256 run=5 n=100000000 ns=1.30 p_store=0.003906 p_full=0.3245 c_store=0.003906 c_empty=0.002847 ok=1
# -> part=tput k=1 run=5 n=100000000 ns=21.6 p_store=1 p_full=0.003326 c_store=1 c_empty=0.6115 ok=1
# -> part=tput k=one run=5 n=100000000 ns=5.28 p_store=1 p_full=0.534 c_store=1 c_empty=0.1027 ok=1
# -> part=tput k=16 run=5 n=100000000 ns=2.43 p_store=0.0625 p_full=0.03555 c_store=0.0625 c_empty=0.0768 ok=1
# -> part=tput k=64 run=5 n=100000000 ns=1.65 p_store=0.01562 p_full=0.07058 c_store=0.01562 c_empty=0.006749 ok=1
# -> part=tput k=1 run=6 n=100000000 ns=28.5 p_store=1 p_full=0.001682 c_store=1 c_empty=0.4711 ok=1
# -> part=tput k=one run=6 n=100000000 ns=5.03 p_store=1 p_full=0.5455 c_store=1 c_empty=0.0997 ok=1
# -> part=tput k=16 run=6 n=100000000 ns=2.02 p_store=0.0625 p_full=0.01234 c_store=0.0625 c_empty=0.05648 ok=1
# -> part=tput k=64 run=6 n=100000000 ns=1.52 p_store=0.01562 p_full=0.04449 c_store=0.01562 c_empty=0.00464 ok=1
# -> part=tput k=256 run=6 n=100000000 ns=1.30 p_store=0.003906 p_full=0.2799 c_store=0.003906 c_empty=0.01184 ok=1
# -> part=tput k=one run=7 n=100000000 ns=5.06 p_store=1 p_full=0.5677 c_store=1 c_empty=0.1229 ok=1
# -> part=tput k=16 run=7 n=100000000 ns=2.35 p_store=0.0625 p_full=0.01586 c_store=0.0625 c_empty=0.1558 ok=1
# -> part=tput k=64 run=7 n=100000000 ns=1.53 p_store=0.01562 p_full=0.04221 c_store=0.01562 c_empty=0.01002 ok=1
# -> part=tput k=256 run=7 n=100000000 ns=1.23 p_store=0.003906 p_full=0.2906 c_store=0.003906 c_empty=0.002034 ok=1
# -> part=tput k=1 run=7 n=100000000 ns=28.5 p_store=1 p_full=0.002996 c_store=1 c_empty=0.4661 ok=1
# -> part=tput k=1 run=1 n=100000000 ns=26.5 p_store=1 p_full=0.002464 c_store=1 c_empty=0.4533 ok=1
# -> part=tput k=one run=1 n=100000000 ns=5.16 p_store=1 p_full=0.5264 c_store=1 c_empty=0.1229 ok=1
# -> part=tput k=16 run=1 n=100000000 ns=2.45 p_store=0.0625 p_full=0.05548 c_store=0.0625 c_empty=0.09032 ok=1
# -> part=tput k=64 run=1 n=100000000 ns=1.54 p_store=0.01562 p_full=0.05784 c_store=0.01562 c_empty=0.006358 ok=1
# -> part=tput k=256 run=1 n=100000000 ns=1.30 p_store=0.003906 p_full=0.2705 c_store=0.003906 c_empty=0.003375 ok=1
# -> part=tput k=one run=2 n=100000000 ns=5.93 p_store=1 p_full=0.5716 c_store=1 c_empty=0.1628 ok=1
# -> part=tput k=16 run=2 n=100000000 ns=2.19 p_store=0.0625 p_full=0.01441 c_store=0.0625 c_empty=0.07193 ok=1
# -> part=tput k=64 run=2 n=100000000 ns=1.51 p_store=0.01562 p_full=0.05784 c_store=0.01562 c_empty=0.00452 ok=1
# -> part=tput k=256 run=2 n=100000000 ns=1.28 p_store=0.003906 p_full=0.2815 c_store=0.003906 c_empty=0.004253 ok=1
# -> part=tput k=1 run=2 n=100000000 ns=21.0 p_store=1 p_full=0.003611 c_store=1 c_empty=0.6468 ok=1
# -> part=tput k=16 run=3 n=100000000 ns=2.42 p_store=0.0625 p_full=0.01413 c_store=0.0625 c_empty=0.1676 ok=1
# -> part=tput k=64 run=3 n=100000000 ns=1.56 p_store=0.01562 p_full=0.05391 c_store=0.01562 c_empty=0.01481 ok=1
# -> part=tput k=256 run=3 n=100000000 ns=1.33 p_store=0.003906 p_full=0.314 c_store=0.003906 c_empty=0.003209 ok=1
# -> part=tput k=1 run=3 n=100000000 ns=24.6 p_store=1 p_full=0.01819 c_store=1 c_empty=0.4662 ok=1
# -> part=tput k=one run=3 n=100000000 ns=6.90 p_store=1 p_full=0.4978 c_store=1 c_empty=0.1188 ok=1
# -> part=tput k=1 run=1 n=100000000 ns=20.1 p_store=1 p_full=0.2055 c_store=1 c_empty=0.2862 ok=1
# -> part=tput k=one run=1 n=100000000 ns=7.33 p_store=1 p_full=0.5204 c_store=1 c_empty=0.06688 ok=1
# -> part=tput k=256 run=1 n=100000000 ns=1.30 p_store=0.003906 p_full=0.08332 c_store=0.003906 c_empty=0.01009 ok=1
# -> part=tput k=one run=2 n=100000000 ns=7.09 p_store=1 p_full=0.4457 c_store=1 c_empty=0.1013 ok=1
# -> part=tput k=256 run=2 n=100000000 ns=1.30 p_store=0.003906 p_full=0.09406 c_store=0.003906 c_empty=0.01034 ok=1
# -> part=tput k=1 run=2 n=100000000 ns=19.8 p_store=1 p_full=0.05715 c_store=1 c_empty=0.3188 ok=1
# -> part=tput k=256 run=3 n=100000000 ns=1.30 p_store=0.003906 p_full=0.07233 c_store=0.003906 c_empty=0.007848 ok=1
# -> part=tput k=1 run=3 n=100000000 ns=25.2 p_store=1 p_full=0.003156 c_store=1 c_empty=0.4408 ok=1
# -> part=tput k=one run=3 n=100000000 ns=7.32 p_store=1 p_full=0.4969 c_store=1 c_empty=0.1272 ok=1
# -> loadavg_after=4.69 4.79 4.25
python3 pmu.py sum stat.txt rec.txt split.txt c2c_runs.txt c2c.txt
# -> stat k=1: runs=7 ns=27.3 (21.6-28.6) ghz=3.70 (3.43-3.80)
# ->    cycles=198.6 (158.6-216.5) instr=128.9 (128.0-132.0) hitm=0.642 (0.542-0.689) rfo=0.726 (0.621-0.776) ns_per_hitm=41.4 (39.9-45.1)
# ->    run=1 ns=27.3 ghz=3.80 cycles=207.5 instr=128.9 hitm=0.667 rfo=0.752 ns_per_hitm=40.9
# ->    run=2 ns=28.6 ghz=3.43 cycles=196.0 instr=128.6 hitm=0.635 rfo=0.724 ns_per_hitm=45.1
# ->    run=3 ns=26.8 ghz=3.70 cycles=198.6 instr=128.0 hitm=0.642 rfo=0.726 ns_per_hitm=41.8
# ->    run=4 ns=23.7 ghz=3.59 cycles=170.4 instr=128.8 hitm=0.575 rfo=0.666 ns_per_hitm=41.2
# ->    run=5 ns=21.6 ghz=3.67 cycles=158.6 instr=132.0 hitm=0.542 rfo=0.621 ns_per_hitm=39.9
# ->    run=6 ns=28.5 ghz=3.79 cycles=215.9 instr=129.4 hitm=0.688 rfo=0.775 ns_per_hitm=41.4
# ->    run=7 ns=28.5 ghz=3.80 cycles=216.5 instr=129.3 hitm=0.689 rfo=0.776 ns_per_hitm=41.4
# ->    corr_with_ns: cycles=+0.94 instr=-0.67 hitm=+0.93 rfo=+0.94 ghz=+0.14
# -> stat k=one: runs=7 ns=5.06 (4.87-5.48) ghz=3.69 (3.41-3.78)
# ->    cycles=37.4 (35.9-41.5) instr=44.8 (44.1-45.5) hitm=0.0935 (0.0874-0.105) rfo=0.220 (0.214-0.233) ns_per_hitm=54.3 (52.1-58.6)
# -> stat k=16: runs=7 ns=2.35 (2.02-2.51) ghz=3.38 (3.30-3.64)
# ->    cycles=16.2 (14.2-17.1) instr=34.8 (32.3-35.2) hitm=0.0428 (0.0378-0.0454) rfo=0.165 (0.161-0.168) ns_per_hitm=54.2 (51.9-60.2)
# -> stat k=64: runs=7 ns=1.65 (1.52-2.07) ghz=3.31 (2.58-3.63)
# ->    cycles=10.8 (10.5-11.1) instr=28.0 (27.5-28.5) hitm=0.0263 (0.0236-0.0300) rfo=0.142 (0.141-0.146) ns_per_hitm=64.4 (57.3-71.4)
# -> stat k=256: runs=7 ns=1.30 (1.23-1.41) ghz=3.46 (3.12-3.62)
# ->    cycles=8.93 (8.79-9.02) instr=31.1 (30.7-31.6) hitm=0.00899 (0.00863-0.00914) rfo=0.132 (0.131-0.132) ns_per_hitm=145.3 (136.9-154.2)
# -> split k=1: runs=3 ns=24.6 (21.0-26.5)
# ->    prod cycles=100.4 (88.0-112.7) instr=78.0 (78.0-78.3) hitm=0.00120 (0.00100-0.00240) rfo=0.669 (0.612-0.714)
# ->    cons cycles=78.5 (69.6-88.0) instr=50.9 (50.8-54.6) hitm=0.581 (0.533-0.628) rfo=0.00120 (0.00120-0.00300)
# ->    cons_share hitm=100% (100-100%) rfo=0% (0-0%)
# ->    split_vs_stat cycles=0.90 instr=1.00 hitm=0.91 rfo=0.92
# -> split k=one: runs=3 ns=5.93 (5.16-6.90)
# ->    prod cycles=23.0 (20.1-24.3) instr=25.1 (24.7-25.8) hitm=0.0348 (0.0302-0.0350) rfo=0.206 (0.195-0.228)
# ->    cons cycles=21.2 (18.4-22.9) instr=19.7 (19.7-20.2) hitm=0.0784 (0.0682-0.0997) rfo=0.0348 (0.0302-0.0350)
# ->    cons_share hitm=69% (69-74%) rfo=13% (13-15%)
# ->    split_vs_stat cycles=1.18 instr=1.00 hitm=1.21 rfo=1.09
# -> split k=16: runs=3 ns=2.42 (2.19-2.45)
# ->    prod cycles=8.40 (8.20-9.20) instr=16.4 (16.4-17.2) hitm=0.00680 (0.00680-0.0152) rfo=0.161 (0.145-0.164)
# ->    cons cycles=7.30 (6.60-8.00) instr=16.6 (16.2-18.2) hitm=0.0342 (0.0216-0.0386) rfo=0.00740 (0.00740-0.0156)
# ->    cons_share hitm=83% (59-85%) rfo=4% (4-10%)
# ->    split_vs_stat cycles=0.97 instr=0.95 hitm=0.96 rfo=1.02
# -> split k=64: runs=3 ns=1.54 (1.51-1.56)
# ->    prod cycles=5.40 (5.40-5.50) instr=14.1 (14.1-14.2) hitm=0.0106 (0.0106-0.0108) rfo=0.131 (0.130-0.133)
# ->    cons cycles=5.40 (5.20-5.60) instr=13.5 (13.5-13.7) hitm=0.0126 (0.0126-0.0166) rfo=0.0108 (0.0106-0.0108)
# ->    cons_share hitm=54% (54-61%) rfo=8% (7-8%)
# ->    split_vs_stat cycles=1.00 instr=0.99 hitm=0.88 rfo=1.00
# -> split k=256: runs=3 ns=1.30 (1.28-1.33)
# ->    prod cycles=4.40 (4.40-4.50) instr=17.6 (17.4-18.2) hitm=0.00500 (0.00480-0.00500) rfo=0.127 (0.127-0.127)
# ->    cons cycles=4.60 (4.10-4.80) instr=13.1 (13.1-13.2) hitm=0.00380 (0.00360-0.00420) rfo=0.00500 (0.00480-0.00500)
# ->    cons_share hitm=44% (42-46%) rfo=4% (4-4%)
# ->    split_vs_stat cycles=1.01 instr=0.99 hitm=0.98 rfo=1.00
# -> c2c k=1: runs=3 ns=20.1 (19.8-25.2) lines_heap+stack=128+2 hitm_samples=2795 (2767-3392)
# ->    heap_share=83.9 (81.8-86.3)% heap_hitm_per_item=0.538
# -> c2c k=one: runs=3 ns=7.32 (7.09-7.33) lines_heap+stack=116+6,119+5,120+5 hitm_samples=690 (670-760)
# ->    heap_share=54.5 (42.8-59.7)% heap_hitm_per_item=0.0509
# -> c2c k=256: runs=3 ns=1.30 (1.30-1.30) lines_heap+stack=0+4,1+4,5+3 hitm_samples=46 (42-62)
# ->    heap_share=1.61 (0-11.9)% heap_hitm_per_item=0.000145
```

</details>

Phần 1, throughput (trung vị của 7 lần chạy, min-max trong ngoặc):

<div align="center">

| Chế độ | ns mỗi phần tử | `vs_one` | Lần ghi `tail_` mỗi phần tử | `p_full` | `c_empty` |
|:---|---:|---:|---:|---:|---:|
| `one` | 4.65 (4.08-4.98) | 1.0 | 1.00 | 0.514 | 0.0950 |
| k = 1 | 24.8 (19.0-28.7) | 5.3 | 1.00 | 0.00197 | 0.412 |
| k = 16 | 2.19 (2.06-2.35) | 0.47 | 0.0625 | 0.0131 | 0.187 |
| k = 64 | 1.45 (1.35-1.50) | 0.31 | 0.0156 | 0.0529 | 0.00473 |
| k = 256 | 1.18 (1.12-1.23) | 0.25 | 0.00391 | 0.293 | 0.00347 |

</div>

- **Số lần ghi chỉ số mỗi phần tử đúng bằng $1/k$, ở cả hai bên và ở mọi lần chạy.** `k` chia hết 1024, producer đưa đủ `k` phần tử mỗi lần và consumer xin `k`. Chỗ trống và số phần tử vì vậy là bội của `k` ở mọi lúc, và mỗi lần gọi chuyển đủ `k` phần tử hoặc không chuyển gì.
- **Gom lô giảm giá từ 4.65 ns của `one` xuống 1.18 ns ở k = 256.** `vs_one` là 0.47 ở k = 16, 0.31 ở k = 64 và 0.25 ở k = 256.
- **`one` và k = 1 cùng ghi mỗi chỉ số một lần cho mỗi phần tử, nhưng ring ở hai trạng thái khác nhau.** Ở `one`, producer thấy ring đầy 0.514 lần mỗi phần tử, tức ring gần đầy, và mỗi phần tử tốn 4.65 ns. Ở k = 1, consumer thấy ring rỗng 0.412 lần mỗi phần tử, tức ring gần rỗng, và mỗi phần tử tốn 24.8 ns, dao động từ 19.0 tới 28.7 ns. Vì vậy các so sánh trong mục này lấy `one` làm mốc.

Phần lớn giá của k = 1 là giá chuyển cache line giữa hai core. Chạy một mình, việc của producer, bên chậm hơn, chỉ tốn 1.94 ns mỗi phần tử. 22.86 ns còn lại đến từ việc chạy trên hai core (`tput_minus_slower`). Ở k = 1, cả process đọc line đang bị core kia sửa 0.642 lần mỗi phần tử (`hitm`), so với 0.0935 ở `one`. Nó xin quyền sở hữu line 0.726 lần mỗi phần tử (`rfo`), so với 0.220. Phần 5 cho thấy ở k = 1, mọi lần đọc HITM là của consumer và mọi RFO là của producer (`cons_share` 100% và 0%).

Phần lớn lần đọc HITM rơi vào line của ô, không phải line chỉ số. Ở k = 1, `perf c2c` thấy 83.9% (81.8-86.3) mẫu đọc HITM nằm trên 128 line của mảng ô, ước lượng 0.538 lần mỗi phần tử. Nếu mỗi line 8 ô chỉ chuyển sang consumer một lần, con số này là $1/8 = 0.125$. Con số đo được lớn hơn nhiều, tức mỗi line chuyển qua lại nhiều lần. Điều này khớp với trạng thái gần rỗng: consumer đọc mỗi ô ngay sau khi producer ghi, trong lúc producer ghi tiếp các ô sau trên cùng line. Lab không ghi thứ tự các lần truy cập trên từng line. Ở `one`, line của ô chỉ gây 0.0509 lần đọc HITM mỗi phần tử.

Thời gian mỗi phần tử đi theo số lần đọc HITM. Ở phần 4, thời gian chia cho số lần đọc HITM (`ns_per_hitm`) là 39.9 tới 41.8 ns ở sáu lần chạy, và 45.1 ns ở lần chạy có đồng hồ thấp nhất (3.43 GHz). Qua 7 lần chạy, hệ số tương quan giữa thời gian và số lần đọc HITM là +0.93, còn giữa thời gian và đồng hồ chỉ là +0.14. Khoảng 40 ns gần với một lượt chuyển line ở [mesi.md mục 5.2](../../../../../memory/cache/coherence/mesi/mesi.md), 36.9 ns giữa CPU 1 và 3, cùng hai P-core với CPU 2 và 4 (mục 4.2). Điều này khớp với việc mỗi phần tử chờ các lần chuyển line đó lần lượt, nhưng lab không đo độ trễ của từng lần đọc.

Lab không chỉ ra vì sao `one` và k = 1 rơi vào hai trạng thái khác nhau. Ở k = 1, việc riêng của producer nhiều hơn của consumer: chạy một mình, producer tốn 1.94 ns mỗi phần tử, consumer 0.98 ns. Điều đó khớp với việc producer là bên chậm và ring cạn dần. Lab không chạy `one` ở phần 3, nên không so được việc riêng của hai bên ở `one`.

Lab cũng không chỉ ra vì sao mỗi lần chạy ở k = 1 dừng ở một mức chuyển line khác nhau. Ở phần 4, lần chạy nhanh nhất tốn 21.6 ns với 0.542 lần đọc HITM mỗi phần tử, còn lần chạy 6 và 7 tốn 28.5 ns với 0.688 và 0.689 lần. Giá mỗi lần đọc thì gần như không đổi, 39.9 và 41.4 ns. Lab không chạy đường `_n` ở trạng thái gần đầy. Vì vậy kết luận rằng trạng thái của ring quyết định giá dựa vào số lần chuyển line, không dựa vào một biến thể chỉ đổi một điểm.

Bên chậm hơn là bên mà bên kia phải chờ: `p_full` lớn thì producer chờ consumer, `c_empty` lớn thì consumer chờ producer. Bên chậm hơn đổi theo `k`:

<div align="center">

| Chế độ | `p_full` | `c_empty` | Bên chậm hơn | Một mình, producer và consumer (ns) | RFO của producer mỗi phần tử (phần 5) |
|:---|---:|---:|:---|---:|---:|
| `one` | 0.514 | 0.0950 | Consumer | Không đo | 0.206 |
| k = 1 | 0.00197 | 0.412 | Producer | 1.94 và 0.98 | 0.669 |
| k = 16 | 0.0131 | 0.187 | Producer | 0.80 và 0.95 | 0.161 |
| k = 64 | 0.0529 | 0.00473 | Consumer | 0.79 và 0.85 | 0.131 |
| k = 256 | 0.293 | 0.00347 | Consumer | 0.55 và 0.64 | 0.127 |

</div>

- **k = 16: producer chậm hơn, dù việc riêng của nó ít hơn.** Chạy một mình, producer nhanh hơn consumer (0.80 so với 0.95 ns), vậy mà consumer phải chờ (`c_empty` 0.187). Trên hai core, producer gửi 0.161 RFO mỗi phần tử, còn consumer chỉ gửi 4% tổng số RFO. Việc các RFO đó làm producer chậm đi là suy luận, vì lab không đo thời gian mỗi bên mất cho chúng.
- **k = 64 và 256: consumer chậm hơn.** Vòng riêng của consumer giờ dài hơn của producer, 0.85 so với 0.79 ns ở k = 64 và 0.64 so với 0.55 ns ở k = 256. Producer phải chờ: `p_full` là 0.0529 và 0.293. Ở k = 256, ring chỉ chứa 4 lô, và producer chỉ đẩy được khi consumer đã trả trọn một lô.

Từ k = 64, phần lớn thời gian mỗi phần tử là việc riêng của bên chậm hơn. Ở k = 64, một phần tử tốn 1.45 ns, và vòng riêng của consumer tốn 0.85 ns. Ở k = 256, hai số đó là 1.18 và 0.64 ns. Phần còn lại, 0.60 và 0.54 ns (`tput_minus_slower`), đến từ việc chạy trên hai core. Ở k = 256, cả process chỉ đọc HITM 0.00899 lần mỗi phần tử. Producer gửi 0.127 RFO mỗi phần tử, gần mức $1/8 = 0.125$ của một lần cho mỗi line 8 ô. Việc các RFO đúng là những lần đó là suy luận, vì lab không đo địa chỉ của chúng. Lab không tách được 0.54 ns còn lại tốn vào đâu. Vòng `alone` chỉ chép các vòng lặp chép của `try_push_n` và `try_pop_n`, nên nó là mức sàn của việc mỗi phần tử, không phải giá của lớp ring.

Phần 2, độ trễ khi producer làm một phần tử mỗi $T = 1000$ ns (ns, trung vị của 7 lần chạy, min-max trong ngoặc):

<div align="center">

| Lô `k` | Trung vị | Trung bình | Trung bình trừ k = 1 | `batch_wait` | p99 |
|---:|---:|---:|---:|---:|---:|
| 1 | 145 (134-156) | 151 (142-162) | +0 | 0 | 208 (185-215) |
| 8 | 3478 (3230-4139) | 3679 (3669-3702) | +3528 | 3500 | 7214 (7200-7217) |
| 64 | 31910 (31354-32178) | 31747 (31721-31765) | +31596 | 31500 | 63224 (63221-63231) |

</div>

Độ trễ trung bình tăng đúng theo kích thước lô. Phần tử thứ $j$ của một lô ($j = 0, 1, \ldots, k-1$) chờ $(k-1-j)T$ để phần tử cuối lô được làm xong. Trung bình trên cả lô là:

$$
\frac{1}{k}\sum_{j=0}^{k-1}(k-1-j)T = \frac{k-1}{2}T
$$

Chương trình in con số này ở cột `batch_wait`: 3500 ns với k = 8 và 31500 ns với k = 64. Độ trễ trung bình đo được lớn hơn ở k = 1 là 3528 ns và 31596 ns. p99 là 7214 ns với k = 8 và 63224 ns với k = 64, ngay trên mức $(k-1)T$. Phần tử đầu của mỗi lô chờ trọn $(k-1)T$, và các phần tử này chiếm $1/k$ số phần tử, nhiều hơn 1% trên cùng.

Trung vị không theo công thức gọn như vậy. Với `k` chẵn, nửa số phần tử của mỗi lô chờ nhiều nhất $(k/2-1)T$, nửa kia chờ ít nhất $(k/2)T$. Trung vị rơi vào khe rộng $T$ giữa hai bậc đó, và rơi vào chỗ nào trong khe là tùy lần chạy: 3230 tới 4139 ns với k = 8.

Phía consumer, mỗi lần gọi `try_pop_n` xin tối đa 1024 phần tử và lấy những gì đang có ([dòng 97-98](code/spsc_ring.hpp#L97-L98)), nên consumer không giữ phần tử nào lại. Độ trễ trong bảng đến từ producer, bên giữ phần tử lại tới khi đủ lô.

Ring của DPDK có cặp `head`, `tail` riêng cho mỗi phía ([`rte_ring_core.h`, dòng 68-70](https://github.com/DPDK/dpdk/blob/v23.11/lib/ring/rte_ring_core.h#L68-L70)), một cặp `prod` ([dòng 131-136](https://github.com/DPDK/dpdk/blob/v23.11/lib/ring/rte_ring_core.h#L131-L136)) và một cặp `cons` ([dòng 140-145](https://github.com/DPDK/dpdk/blob/v23.11/lib/ring/rte_ring_core.h#L140-L145)). `__rte_ring_do_enqueue_elem()` dời `head` của producer đi `n`, chép `n` phần tử, rồi gọi `__rte_ring_update_tail()` một lần để dời `tail` của producer ([`rte_ring_elem_pvt.h`, dòng 329-336](https://github.com/DPDK/dpdk/blob/v23.11/lib/ring/rte_ring_elem_pvt.h#L329-L336)). `tail` của producer chỉ dời sau khi chép xong, nên nó ứng với `tail_` ở đây, và cả burst được công bố bằng một lần ghi. Bài báo MCRingBuffer gom lô ở cả hai phía và nêu rõ giá của nó: "If the arrival rate of elements is too small, then the variables read and write will not advance since they do so only after a batchSize number of elements have been processed" (Lee, Bu, Chandranmenon, IPDPS 2010, mục II-B). Để không phần tử nào bị kẹt mãi, bài báo đề xuất "have the producer periodically inject unused elements to drive the control variables", và consumer bỏ các phần tử đó đi.

## 7. Chờ khi rỗng hoặc đầy

`try_push` và `try_pop` trả `false` ngay khi ring đầy hay rỗng. Người gọi phải tự chờ, theo một trong hai cách: quay vòng thử lại (spin), hoặc ngủ tới khi bên kia đánh thức. Mục 7.1 viết cách ngủ cho đúng, mục 7.2 so giá của hai cách.

### 7.1. Ngủ và đánh thức

Khi phần tử đến thưa, consumer nên ngủ lúc ring rỗng, và producer chỉ nên gọi system call đánh thức khi consumer đang ngủ. Cách làm thường gặp dùng một cờ `waiting` và futex. Futex word đã có ở [mutex.md mục 3.1](../../../../mutex/mutex.md), còn futex sẽ viết ở `multithread/futex/`. Ở đây chỉ cần một tính chất của `FUTEX_WAIT`: kernel khóa hash bucket của futex, đọc lại biến, và chỉ cho thread ngủ nếu biến vẫn giữ giá trị mong đợi ([`waitwake.c`, dòng 16-21](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L16-L21)).

Lab dưới đây dùng giao thức đó trong một vòng hỏi đáp. Server là consumer của ring yêu cầu. Khi ring rỗng, server báo ngủ, kiểm lại ring, rồi mới ngủ. Client là producer, và ngay sau khi push, nó đánh thức server nếu server đã báo ngủ. Hai đoạn dưới là code của server và của client trong lab, bỏ các bộ đếm và giá trị trả về:

```cpp
if (r.try_pop(v)) return;
do {
    waiting.store(1, std::memory_order_release);
    if constexpr (server_fence<V>) std::atomic_thread_fence(std::memory_order_seq_cst);
    if (r.try_pop(v)) {
        waiting.store(0, std::memory_order_relaxed);
        return;
    }
    futex(&waiting, FUTEX_WAIT_PRIVATE, 1);
    waiting.store(0, std::memory_order_relaxed);
} while (!r.try_pop(v));
```

```cpp
if constexpr (client_fence<V>) std::atomic_thread_fence(std::memory_order_seq_cst);
if (waiting.load(std::memory_order_acquire) == 1) {
    waiting.store(0, std::memory_order_relaxed);
    futex(&waiting, FUTEX_WAKE_PRIVATE, 1);
}
```

Mỗi bên ghi một biến rồi đọc biến của bên kia. Server ghi `waiting` rồi đọc `tail_` trong lần `try_pop` thứ hai. Client ghi `tail_` trong lần push rồi đọc `waiting`. Đây là phép thử store buffer ở [memory-order.md mục 2.2](../../../../memory-order/memory-order.md), và cặp release, acquire không chặn được kiểu "ghi rồi đọc" ([release.md mục 2](../../../../memory-order/types/release/release.md)). Không có fence, cả hai lần đọc có thể cùng thấy giá trị cũ:

<div align="center">

| Bước | Server | Client |
|:---|:---|:---|
| 1 | Ghi `waiting = 1`, giá trị còn nằm trong store buffer | Ghi `tail_` mới, giá trị còn nằm trong store buffer |
| 2 | `try_pop` đọc `tail_` cũ, thấy ring rỗng | Đọc `waiting` cũ là 0, không đánh thức |
| 3 | `FUTEX_WAIT` thấy `waiting` bằng 1 và cho server ngủ | Chờ câu trả lời |

</div>

Phép kiểm giá trị của futex không cứu được trường hợp này. Kernel chỉ kiểm `waiting`, và `waiting` vẫn là 1, đúng như server mong đợi. Phần tử mới đã nằm trong ring, nhưng không ai đánh thức server. Fence `seq_cst` giữa lần ghi và lần đọc ở cả hai bên chặn được kiểu "ghi rồi đọc" ([memory-order.md mục 5](../../../../memory-order/memory-order.md)), nên ít nhất một bên thấy lần ghi của bên kia ([seq_cst.md mục 6](../../../../memory-order/types/seq_cst/seq_cst.md)). Fence chỉ ở một bên thì không đủ: bên không có fence vẫn có thể đọc giá trị cũ trong lúc lần ghi của chính nó chưa hiện ra.

Chương trình dưới đây đo lỗi này. Client trên CPU 2 đẩy yêu cầu vào ring `req`, đánh thức server nếu cần, rồi spin trên ring `resp` chờ câu trả lời. Server trên CPU 4 lấy yêu cầu từ `req`, ngủ trên futex khi `req` rỗng, rồi đẩy yêu cầu trở lại vào `resp`. Năm bản chỉ khác nhau ở các dòng fence, và ở bản dùng `wait()` với `notify_one()` của C++20 (`wait_notify`). Trước mỗi lần pop, server chờ bận (busy wait) một khoảng giả ngẫu nhiên từ 0 tới `max_delay` ns, để lần báo ngủ của nó đôi khi trùng lúc client push. Mỗi bản chạy với `max_delay=0` và `max_delay=1000`, mỗi chế độ 5 lần, mỗi lần 200000 lượt khứ hồi.

Mỗi câu trả lời có hạn 1 ms tính từ lúc push. Tới hạn, client thử lấy câu trả lời thêm một lần rồi đọc `waiting`:

- **`lost`**: `waiting` vẫn là 1, tức server đã báo ngủ mà không ai đánh thức. Đây là một lần mất đánh thức.
- **`slow`**: `waiting` là 0, tức server chưa báo ngủ mà vẫn chưa trả lời.
- **`stall`**: ở bản `wait_notify`, lab không thấy trạng thái bên trong của thư viện, nên mọi lần tới hạn đều đếm là `stall`.

Trong mọi trường hợp, client đánh thức server rồi chờ tiếp. Server đếm kết quả của các bước chờ. `first` là lần `try_pop` đầu đã thấy yêu cầu, `recheck` là lần kiểm lại sau khi báo ngủ thấy yêu cầu. `slept` là lần `FUTEX_WAIT` đã ngủ rồi được đánh thức, `eagain` là lần `FUTEX_WAIT` trả về ngay vì `waiting` không còn là 1. `rq_wait_us` là tổng thời gian server sẵn sàng chạy nhưng phải chờ CPU 4. Dòng tổng kết của Output cộng 5 lần chạy, và in thêm các số của từng lần chạy.

<details>
<summary>Code (lost.cpp)</summary>

```cpp
// Lost wakeups in the sleep/wake handshake of an spsc_ring. A client on
// CPU 2 pushes request i into ring req, wakes the server if needed, then
// spins on ring resp for the answer. A server on CPU 4 pops a request
// (sleeping on a futex while req is empty), pushes it back into resp and
// loops. Only the fence lines and the wait/notify code differ:
//   release_acquire  server: waiting.store(1, release), check req again,
//                    futex wait; client: push, waiting.load(acquire) == 1
//                    -> store 0, futex wake
//   fence_server     plus a seq_cst fence on the server between its store
//                    and its second check
//   fence_client     plus a seq_cst fence on the client between its push
//                    and its load of waiting
//   fence_both       both fences
//   wait_notify      C++20 ev.wait(e) / ev.fetch_add(1) + ev.notify_one()
// Before each pop the server busy-waits a pseudo-random 0..max_delay ns (the
// same code in every variant; max_delay 0 skips it), so that its announce
// sometimes meets the client's push.
// The client gives each answer a deadline of 1 ms from its push. At the
// deadline it tries resp once more (the answer may have come while the
// client itself was off the CPU), then reads waiting: 1 means the server
// announced sleep and nobody woke it (lost), 0 means the server was only
// slow (slow). For wait_notify the library's state is not visible, so it
// counts stall. Either way it wakes the server and waits another 1 ms.
// Per run: round trips, lost, slow (or stall); how the server's waits for a
// request ended: the first try_pop found it (first), the second check after
// the announce found it (recheck), a futex wait returned 0 after a sleep
// (slept) or returned at once because waiting was no longer 1 (eagain); for
// wait_notify, first and the calls to ev.wait (waits); for the futex
// variants, how often a round that ended in a sleep or an eagain was
// followed by one that ended the same way or the other way (ss, se, es, ee:
// s = the round's last futex wait slept, e = it returned at once); the
// client's wake
// calls, the server thread's voluntary context switches (getrusage
// RUSAGE_THREAD) and its total time runnable but waiting for CPU 4 in us
// (run_delay, field 2 of /proc/thread-self/schedstat), the frequency of
// CPUs 2 and 4 in MHz (cpufreq's scaling_cur_freq, read by the server right
// after its loop), round-trip median and p99 in us.
// Build and run:
//   g++ -std=c++20 -O2 -Wall -Wextra -pthread lost.cpp -o lost
//   ./lost release_acquire 200000 1000 1   (variant, round trips, max_delay, run)
#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

#include "code/spsc_ring.hpp"

using ring = spsc_ring<uint64_t>;

enum variant { release_acquire, fence_server, fence_client, fence_both, wait_notify };

template <variant V>
constexpr bool server_fence = V == fence_server || V == fence_both;
template <variant V>
constexpr bool client_fence = V == fence_client || V == fence_both;

// Each on its own 64-byte line, away from the rings and from each other.
alignas(64) std::atomic<uint32_t> waiting{0};
alignas(64) std::atomic<uint32_t> ev{0};

// Kept by the client in its own locals.
struct counts {
    uint64_t lost = 0, slow = 0, stall = 0, wakes = 0;
};

// Kept by the server in its own locals. How a wait for one request ended.
enum ending { by_first, by_recheck, by_sleep, by_eagain };

struct outcomes {
    uint64_t first = 0, recheck = 0, slept = 0, eagain = 0, waits = 0;
    uint64_t next[4][4] = {};
};

long futex(std::atomic<uint32_t> *a, int op, uint32_t val) {
    return syscall(SYS_futex, reinterpret_cast<uint32_t *>(a), op, val, nullptr, nullptr, 0);
}

void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof set, &set) != 0) {
        std::fprintf(stderr, "cannot pin to CPU %d\n", cpu);
        std::exit(1);
    }
}

int64_t now_ns() {
    auto t = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(t).count();
}

// Server: returns when v holds the next request.
template <variant V>
ending server_get(ring &r, uint64_t &v, outcomes &o) {
    if constexpr (V == wait_notify) {
        for (bool at_first = true;; at_first = false) {
            uint32_t e = ev.load();
            if (r.try_pop(v)) {
                o.first += at_first;
                return at_first ? by_first : by_sleep;
            }
            ++o.waits;
            ev.wait(e);
        }
    } else {
        if (r.try_pop(v)) {
            ++o.first;
            return by_first;
        }
        ending how;
        do {
            waiting.store(1, std::memory_order_release);
            if constexpr (server_fence<V>) std::atomic_thread_fence(std::memory_order_seq_cst);
            if (r.try_pop(v)) {
                waiting.store(0, std::memory_order_relaxed);
                ++o.recheck;
                return by_recheck;
            }
            if (futex(&waiting, FUTEX_WAIT_PRIVATE, 1) == 0) {
                ++o.slept;
                how = by_sleep;
            } else {
                ++o.eagain;
                how = by_eagain;
            }
            waiting.store(0, std::memory_order_relaxed);
        } while (!r.try_pop(v));
        return how;
    }
}

// Client, right after its push: wakes the server if it announced sleep.
template <variant V>
void client_wake(counts &c) {
    if constexpr (V == wait_notify) {
        ev.fetch_add(1, std::memory_order_release);
        ev.notify_one();
    } else {
        if constexpr (client_fence<V>) std::atomic_thread_fence(std::memory_order_seq_cst);
        if (waiting.load(std::memory_order_acquire) == 1) {
            waiting.store(0, std::memory_order_relaxed);
            futex(&waiting, FUTEX_WAKE_PRIVATE, 1);
            ++c.wakes;
        }
    }
}

// Client, at a deadline: classifies the stall and wakes the server.
template <variant V>
void rescue(counts &c) {
    if constexpr (V == wait_notify) {
        ++c.stall;
        ev.fetch_add(1);
        ev.notify_one();
    } else {
        if (waiting.load() == 1)
            ++c.lost;
        else
            ++c.slow;
        waiting.store(0);
        futex(&waiting, FUTEX_WAKE_PRIVATE, 1);
    }
}

// The thread's total time runnable on a run queue but not running, in ns.
int64_t run_delay() {
    long long run = 0, delay = 0;
    FILE *f = std::fopen("/proc/thread-self/schedstat", "r");
    if (f == nullptr || std::fscanf(f, "%lld %lld", &run, &delay) != 2) {
        std::fprintf(stderr, "cannot read schedstat\n");
        std::exit(1);
    }
    std::fclose(f);
    return delay;
}

// The kernel's current frequency estimate of a CPU in MHz.
long cur_mhz(int cpu) {
    char path[80];
    std::snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", cpu);
    long khz = 0;
    FILE *f = std::fopen(path, "r");
    if (f == nullptr || std::fscanf(f, "%ld", &khz) != 1) {
        std::fprintf(stderr, "cannot read %s\n", path);
        std::exit(1);
    }
    std::fclose(f);
    return khz / 1000;
}

// Busy-waits a pseudo-random 0..max ns (xorshift64 state x).
void delay(uint64_t &x, int64_t max) {
    if (max == 0) return;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    int64_t until = now_ns() + static_cast<int64_t>(x % (max + 1));
    while (now_ns() < until) {
    }
}

template <variant V>
void run(const char *name, uint64_t n, int64_t max_delay, const char *id) {
    const int64_t deadline = 1000000;
    ring req(8), resp(8);
    std::vector<uint32_t> rt(n);
    counts c;
    outcomes o;
    long vcsw = 0, mhz2 = 0, mhz4 = 0;
    int64_t rq_wait = 0;
    pthread_barrier_t start;
    pthread_barrier_init(&start, nullptr, 2);
    std::thread tc([&] {
        pin(2);
        pthread_barrier_wait(&start);
        for (uint64_t i = 0; i < n; ++i) {
            int64_t t0 = now_ns();
            while (!req.try_push(i)) {
            }
            client_wake<V>(c);
            int64_t dl = t0 + deadline;
            uint64_t v;
            while (!resp.try_pop(v)) {
                int64_t t = now_ns();
                if (t >= dl) {
                    if (resp.try_pop(v)) break;
                    rescue<V>(c);
                    dl = t + deadline;
                }
            }
            rt[i] = now_ns() - t0;
        }
    });
    std::thread ts([&] {
        pin(4);
        pthread_barrier_wait(&start);
        rusage u0, u1;
        int64_t d0 = run_delay();
        getrusage(RUSAGE_THREAD, &u0);
        outcomes s;
        uint64_t x = 88172645463325252ULL;
        ending last = by_first;
        for (uint64_t i = 0; i < n; ++i) {
            uint64_t v;
            delay(x, max_delay);
            ending how = server_get<V>(req, v, s);
            ++s.next[last][how];
            last = how;
            while (!resp.try_push(v)) {
            }
        }
        getrusage(RUSAGE_THREAD, &u1);
        rq_wait = run_delay() - d0;
        vcsw = u1.ru_nvcsw - u0.ru_nvcsw;
        mhz2 = cur_mhz(2);
        mhz4 = cur_mhz(4);
        o = s;
    });
    tc.join();
    ts.join();
    pthread_barrier_destroy(&start);
    std::sort(rt.begin(), rt.end());
    double median = n % 2 ? rt[n / 2] : (rt[n / 2 - 1] + rt[n / 2]) / 2.0;
    std::printf("variant=%s max_delay=%lld run=%s n=%llu", name, static_cast<long long>(max_delay),
                id, static_cast<unsigned long long>(n));
    auto u = [](uint64_t k) { return static_cast<unsigned long long>(k); };
    if constexpr (V == wait_notify)
        std::printf(" stall=%llu first=%llu waits=%llu", u(c.stall), u(o.first), u(o.waits));
    else
        std::printf(" lost=%llu slow=%llu first=%llu recheck=%llu slept=%llu eagain=%llu"
                    " ss=%llu se=%llu es=%llu ee=%llu wakes=%llu",
                    u(c.lost), u(c.slow), u(o.first), u(o.recheck), u(o.slept), u(o.eagain),
                    u(o.next[by_sleep][by_sleep]), u(o.next[by_sleep][by_eagain]),
                    u(o.next[by_eagain][by_sleep]), u(o.next[by_eagain][by_eagain]), u(c.wakes));
    std::printf(" vcsw=%ld rq_wait_us=%lld mhz2=%ld mhz4=%ld median_us=%.2f p99_us=%.2f\n", vcsw,
                static_cast<long long>(rq_wait / 1000), mhz2, mhz4, median / 1000,
                rt[n * 99 / 100] / 1000.0);
}

int main(int argc, char **argv) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: lost VARIANT N MAX_DELAY RUN\n");
        return 2;
    }
    std::string v = argv[1];
    uint64_t n = std::strtoull(argv[2], nullptr, 10);
    int64_t d = std::strtoll(argv[3], nullptr, 10);
    if (v == "release_acquire")
        run<release_acquire>(argv[1], n, d, argv[4]);
    else if (v == "fence_server")
        run<fence_server>(argv[1], n, d, argv[4]);
    else if (v == "fence_client")
        run<fence_client>(argv[1], n, d, argv[4]);
    else if (v == "fence_both")
        run<fence_both>(argv[1], n, d, argv[4]);
    else if (v == "wait_notify")
        run<wait_notify>(argv[1], n, d, argv[4]);
    else
        return 2;
    return 0;
}
```

</details>

<details>
<summary>Code (lost_run.sh)</summary>

```bash
#!/bin/bash
# Runs lost, every run under the shared lab lock: 5 rounds; in each round
# the five variants with max_delay 0 ns, then the five with max_delay
# 1000 ns, 200000 round trips per run; each round starts one variant later
# than the round before. Prints the machine conditions first and the load
# average again at the end; result lines also go to lost_runs.txt. Build
# lost first, then run:
#   bash lost_run.sh
lock=/tmp/lab.lock
echo "ac_online=$(cat /sys/class/power_supply/AC*/online)"
for c in 2 4; do
    d=/sys/devices/system/cpu/cpu${c}
    echo "cpu${c} governor=$(cat ${d}/cpufreq/scaling_governor)" \
         "epp=$(cat ${d}/cpufreq/energy_performance_preference)" \
         "smt_siblings=$(cat ${d}/topology/thread_siblings_list)"
done
echo "loadavg_before=$(cut -d' ' -f1-3 /proc/loadavg)"
: > lost_runs.txt
vars=(release_acquire fence_server fence_client fence_both wait_notify)
for run in 1 2 3 4 5; do
    for delay in 0 1000; do
        for i in 0 1 2 3 4; do
            v=${vars[(i + run - 1) % 5]}
            flock "${lock}" ./lost "${v}" 200000 "${delay}" "${run}" | tee -a lost_runs.txt
        done
    done
done
echo "loadavg_after=$(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (lost_sum.py)</summary>

```python
# Summarizes lost_runs.txt written by lost_run.sh. Per max_delay and
# variant, over its runs: the number of runs and round trips and the sums of
# every count; then, in run order, lost (or stall), slow, the server's
# run-queue wait in us and, for the futex variants, the rounds that ended in
# a sleep per round (slept_share), the share of rounds after a sleep that
# ended in a sleep again (s_after_s) and of rounds after an eagain that
# ended in a sleep (s_after_e); for wait_notify the calls to ev.wait that
# came back without a voluntary context switch (waits - vcsw); last the
# median and min-max over runs of the run-queue wait in us, the round-trip
# median and p99 in us and the frequency of CPUs 2 and 4 in MHz. Run:
#   python3 lost_sum.py lost_runs.txt
import statistics
import sys


def stat(vals, fmt):
    return f"{fmt(statistics.median(vals))} ({fmt(min(vals))}-{fmt(max(vals))})"


def i0(x):
    return f"{x:.0f}"


def f2(x):
    return f"{x:.2f}"


groups = {}
with open(sys.argv[1]) as f:
    for line in f:
        r = dict(kv.split("=", 1) for kv in line.split())
        groups.setdefault((int(r["max_delay"]), r["variant"]), []).append(r)


def per_run(g, fn):
    return ",".join(fn(r) for r in g)


def share(r):
    return f"{int(r['slept']) / int(r['n']):.2f}"


def s_after_s(r):
    return f"{int(r['ss']) / max(int(r['ss']) + int(r['se']), 1):.2f}"


def s_after_e(r):
    return f"{int(r['es']) / max(int(r['es']) + int(r['ee']), 1):.2f}"


order = ("release_acquire", "fence_server", "fence_client", "fence_both", "wait_notify")
for d in sorted({k[0] for k in groups}):
    for v in order:
        g = sorted(groups[(d, v)], key=lambda r: int(r["run"]))
        n = sum(int(r["n"]) for r in g)
        if v == "wait_notify":
            keys = ("stall", "first", "waits", "vcsw")
        else:
            keys = ("lost", "slow", "first", "recheck", "slept", "eagain", "wakes", "vcsw")
        sums = " ".join(f"{k}={sum(int(r[k]) for r in g)}" for k in keys)
        print(f"max_delay={d} {v}: runs={len(g)} round_trips={n} {sums}")
        if v == "wait_notify":
            print(f"   stall_per_run={per_run(g, lambda r: r['stall'])}"
                  f" rq_wait_us_per_run={per_run(g, lambda r: r['rq_wait_us'])}"
                  f" no_switch_per_run={per_run(g, lambda r: str(int(r['waits']) - int(r['vcsw'])))}")
        else:
            print(f"   lost_per_run={per_run(g, lambda r: r['lost'])}"
                  f" slow_per_run={per_run(g, lambda r: r['slow'])}"
                  f" rq_wait_us_per_run={per_run(g, lambda r: r['rq_wait_us'])}")
            print(f"   slept_share_per_run={per_run(g, share)} s_after_s_per_run={per_run(g, s_after_s)}"
                  f" s_after_e_per_run={per_run(g, s_after_e)}")
        print(f"   rq_wait_us={stat([float(r['rq_wait_us']) for r in g], i0)}"
              f" median_us={stat([float(r['median_us']) for r in g], f2)}"
              f" p99_us={stat([float(r['p99_us']) for r in g], f2)}"
              f" mhz2={stat([float(r['mhz2']) for r in g], i0)}"
              f" mhz4={stat([float(r['mhz4']) for r in g], i0)}")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++20 -O2 -Wall -Wextra -pthread lost.cpp -o lost
bash lost_run.sh
# -> ac_online=1
# -> cpu2 governor=powersave epp=balance_performance smt_siblings=1-2
# -> cpu4 governor=powersave epp=balance_performance smt_siblings=3-4
# -> loadavg_before=4.07 3.92 3.55
# -> variant=release_acquire max_delay=0 run=1 n=200000 lost=1 slow=0 first=1 recheck=4 slept=189050 eagain=10945 ss=181911 se=7134 es=7135 ee=3810 wakes=199997 vcsw=189026 rq_wait_us=420 mhz2=4300 mhz4=3800 median_us=1.99 p99_us=3.80
# -> variant=fence_server max_delay=0 run=1 n=200000 lost=0 slow=0 first=1 recheck=8 slept=41731 eagain=158260 ss=15487 se=26241 es=26240 ee=132014 wakes=199999 vcsw=41709 rq_wait_us=244 mhz2=4300 mhz4=4000 median_us=0.33 p99_us=2.51
# -> variant=fence_client max_delay=0 run=1 n=200000 lost=0 slow=0 first=2 recheck=1 slept=195166 eagain=4831 ss=191421 se=3742 es=3744 ee=1087 wakes=199997 vcsw=195140 rq_wait_us=347 mhz2=4300 mhz4=3900 median_us=1.97 p99_us=3.07
# -> variant=fence_both max_delay=0 run=1 n=200000 lost=0 slow=0 first=2 recheck=29 slept=104503 eagain=95466 ss=62158 se=42330 es=42331 ee=53118 wakes=199998 vcsw=104490 rq_wait_us=659 mhz2=4199 mhz4=3900 median_us=1.85 p99_us=2.51
# -> variant=wait_notify max_delay=0 run=1 n=200000 stall=0 first=1 waits=199999 vcsw=69 rq_wait_us=7 mhz2=4045 mhz4=4510 median_us=0.28 p99_us=0.38
# -> variant=release_acquire max_delay=1000 run=1 n=200000 lost=6801 slow=4 first=176676 recheck=2431 slept=7093 eagain=13800 ss=187 se=425 es=530 ee=1001 wakes=14196 vcsw=7091 rq_wait_us=8058 mhz2=4200 mhz4=1994 median_us=0.66 p99_us=1004.21
# -> variant=fence_server max_delay=1000 run=1 n=200000 lost=335 slow=2 first=175994 recheck=9814 slept=656 eagain=13536 ss=2 se=33 es=34 ee=883 wakes=15039 vcsw=655 rq_wait_us=2563 mhz2=4200 mhz4=2000 median_us=0.62 p99_us=1.13
# -> variant=fence_client max_delay=1000 run=1 n=200000 lost=216 slow=0 first=174726 recheck=978 slept=913 eagain=23384 ss=14 se=92 es=89 ee=2804 wakes=24269 vcsw=913 rq_wait_us=121 mhz2=4263 mhz4=2000 median_us=0.64 p99_us=1.14
# -> variant=fence_both max_delay=1000 run=1 n=200000 lost=0 slow=0 first=173558 recheck=8170 slept=1060 eagain=17212 ss=15 se=75 es=208 ee=1128 wakes=25619 vcsw=1057 rq_wait_us=0 mhz2=4263 mhz4=4000 median_us=0.57 p99_us=1.09
# -> variant=wait_notify max_delay=1000 run=1 n=200000 stall=0 first=181109 waits=18891 vcsw=38 rq_wait_us=22 mhz2=4300 mhz4=4099 median_us=0.57 p99_us=1.07
# -> variant=fence_server max_delay=0 run=2 n=200000 lost=0 slow=0 first=0 recheck=21 slept=42786 eagain=157193 ss=10892 se=31892 es=31887 ee=125287 wakes=200000 vcsw=42784 rq_wait_us=680 mhz2=4325 mhz4=3965 median_us=0.33 p99_us=2.25
# -> variant=fence_client max_delay=0 run=2 n=200000 lost=0 slow=0 first=2 recheck=0 slept=193097 eagain=6901 ss=188448 se=4646 es=4646 ee=2255 wakes=199998 vcsw=193086 rq_wait_us=416 mhz2=4274 mhz4=3799 median_us=2.01 p99_us=3.17
# -> variant=fence_both max_delay=0 run=2 n=200000 lost=0 slow=0 first=1 recheck=11 slept=47815 eagain=152173 ss=20805 se=27008 es=27007 ee=125156 wakes=199999 vcsw=47815 rq_wait_us=97 mhz2=4300 mhz4=3911 median_us=0.28 p99_us=2.36
# -> variant=wait_notify max_delay=0 run=2 n=200000 stall=0 first=2 waits=199998 vcsw=87 rq_wait_us=8 mhz2=4159 mhz4=4600 median_us=0.36 p99_us=0.39
# -> variant=release_acquire max_delay=0 run=2 n=200000 lost=2 slow=0 first=1 recheck=1 slept=196325 eagain=3673 ss=193597 se=2726 es=2727 ee=946 wakes=199997 vcsw=196319 rq_wait_us=512 mhz2=4200 mhz4=3700 median_us=1.99 p99_us=3.21
# -> variant=fence_server max_delay=1000 run=2 n=200000 lost=558 slow=0 first=174339 recheck=8788 slept=900 eagain=15973 ss=3 se=48 es=36 ee=1330 wakes=17268 vcsw=900 rq_wait_us=3 mhz2=4162 mhz4=2000 median_us=0.63 p99_us=1.14
# -> variant=fence_client max_delay=1000 run=2 n=200000 lost=375 slow=0 first=175517 recheck=551 slept=858 eagain=23074 ss=16 se=82 es=68 ee=2657 wakes=23656 vcsw=858 rq_wait_us=0 mhz2=4200 mhz4=1991 median_us=0.63 p99_us=1.14
# -> variant=fence_both max_delay=1000 run=2 n=200000 lost=0 slow=0 first=173561 recheck=7713 slept=1132 eagain=17594 ss=15 se=95 es=194 ee=1210 wakes=26177 vcsw=1132 rq_wait_us=102 mhz2=4300 mhz4=4000 median_us=0.57 p99_us=1.10
# -> variant=wait_notify max_delay=1000 run=2 n=200000 stall=0 first=181261 waits=18741 vcsw=29 rq_wait_us=0 mhz2=4253 mhz4=4000 median_us=0.57 p99_us=1.07
# -> variant=release_acquire max_delay=1000 run=2 n=200000 lost=7400 slow=8 first=176583 recheck=1344 slept=7651 eagain=14422 ss=158 se=449 es=484 ee=1113 wakes=14712 vcsw=7650 rq_wait_us=13705 mhz2=4275 mhz4=1995 median_us=0.67 p99_us=1004.56
# -> variant=fence_client max_delay=0 run=3 n=200000 lost=0 slow=0 first=2 recheck=1 slept=192294 eagain=7703 ss=186398 se=5893 es=5893 ee=1810 wakes=199997 vcsw=192284 rq_wait_us=1018 mhz2=4299 mhz4=3862 median_us=1.97 p99_us=2.96
# -> variant=fence_both max_delay=0 run=3 n=200000 lost=0 slow=0 first=2 recheck=18 slept=45274 eagain=154706 ss=17192 se=28076 es=28080 ee=126612 wakes=199998 vcsw=45269 rq_wait_us=139 mhz2=4300 mhz4=3700 median_us=0.29 p99_us=2.61
# -> variant=wait_notify max_delay=0 run=3 n=200000 stall=0 first=1 waits=199999 vcsw=78 rq_wait_us=13 mhz2=4125 mhz4=4600 median_us=0.34 p99_us=0.39
# -> variant=release_acquire max_delay=0 run=3 n=200000 lost=2 slow=0 first=2 recheck=3 slept=194707 eagain=5288 ss=190599 se=4103 es=4103 ee=1185 wakes=199996 vcsw=194695 rq_wait_us=283 mhz2=4300 mhz4=3799 median_us=2.00 p99_us=3.36
# -> variant=fence_server max_delay=0 run=3 n=200000 lost=0 slow=0 first=0 recheck=22 slept=72536 eagain=127442 ss=42804 se=29719 es=29725 ee=97707 wakes=200000 vcsw=72536 rq_wait_us=1320 mhz2=4300 mhz4=3999 median_us=0.34 p99_us=2.57
# -> variant=fence_client max_delay=1000 run=3 n=200000 lost=378 slow=0 first=175554 recheck=535 slept=823 eagain=23088 ss=8 se=71 es=62 ee=2670 wakes=23612 vcsw=822 rq_wait_us=59 mhz2=4200 mhz4=2000 median_us=0.64 p99_us=1.13
# -> variant=fence_both max_delay=1000 run=3 n=200000 lost=0 slow=0 first=173651 recheck=8204 slept=611 eagain=17534 ss=6 se=50 es=131 ee=1277 wakes=24999 vcsw=611 rq_wait_us=10 mhz2=4225 mhz4=4000 median_us=0.57 p99_us=1.07
# -> variant=wait_notify max_delay=1000 run=3 n=200000 stall=0 first=181222 waits=18779 vcsw=46 rq_wait_us=37 mhz2=4295 mhz4=3999 median_us=0.57 p99_us=1.06
# -> variant=release_acquire max_delay=1000 run=3 n=200000 lost=7193 slow=14 first=176162 recheck=1073 slept=7496 eagain=15269 ss=201 se=395 es=609 ee=1145 wakes=15619 vcsw=7494 rq_wait_us=26908 mhz2=4175 mhz4=1999 median_us=0.66 p99_us=1004.68
# -> variant=fence_server max_delay=1000 run=3 n=200000 lost=865 slow=11 first=174630 recheck=8757 slept=1196 eagain=15417 ss=7 se=62 es=32 ee=1166 wakes=16722 vcsw=1196 rq_wait_us=15612 mhz2=4200 mhz4=1999 median_us=0.63 p99_us=1.18
# -> variant=fence_both max_delay=0 run=4 n=200000 lost=0 slow=0 first=2 recheck=19 slept=103122 eagain=96857 ss=62283 se=40825 es=40827 ee=56023 wakes=199998 vcsw=103117 rq_wait_us=318 mhz2=4362 mhz4=3936 median_us=1.76 p99_us=4.09
# -> variant=wait_notify max_delay=0 run=4 n=200000 stall=0 first=1 waits=199999 vcsw=80 rq_wait_us=25 mhz2=4152 mhz4=4600 median_us=0.28 p99_us=0.37
# -> variant=release_acquire max_delay=0 run=4 n=200000 lost=0 slow=0 first=1 recheck=3 slept=192489 eagain=7507 ss=186605 se=5881 es=5883 ee=1623 wakes=199998 vcsw=192478 rq_wait_us=583 mhz2=4299 mhz4=3800 median_us=1.98 p99_us=3.59
# -> variant=fence_server max_delay=0 run=4 n=200000 lost=0 slow=0 first=1 recheck=12 slept=41955 eagain=158033 ss=11293 se=30658 es=30660 ee=127363 wakes=199998 vcsw=41935 rq_wait_us=90 mhz2=4300 mhz4=4000 median_us=0.33 p99_us=2.59
# -> variant=fence_client max_delay=0 run=4 n=200000 lost=0 slow=0 first=3 recheck=1 slept=196873 eagain=3123 ss=194399 se=2471 es=2471 ee=651 wakes=199996 vcsw=196851 rq_wait_us=363 mhz2=4246 mhz4=3800 median_us=2.02 p99_us=3.10
# -> variant=fence_both max_delay=1000 run=4 n=200000 lost=0 slow=0 first=175785 recheck=7089 slept=430 eagain=16696 ss=5 se=34 es=114 ee=1237 wakes=23635 vcsw=429 rq_wait_us=4 mhz2=4200 mhz4=4000 median_us=0.57 p99_us=1.06
# -> variant=wait_notify max_delay=1000 run=4 n=200000 stall=0 first=181420 waits=18580 vcsw=43 rq_wait_us=11 mhz2=4237 mhz4=3939 median_us=0.57 p99_us=1.07
# -> variant=release_acquire max_delay=1000 run=4 n=200000 lost=7567 slow=35 first=176615 recheck=1088 slept=7821 eagain=14476 ss=237 se=314 es=564 ee=1057 wakes=14768 vcsw=7820 rq_wait_us=58040 mhz2=4200 mhz4=1993 median_us=0.66 p99_us=1004.73
# -> variant=fence_server max_delay=1000 run=4 n=200000 lost=279 slow=3 first=175045 recheck=8125 slept=652 eagain=16178 ss=4 se=38 es=51 ee=1012 wakes=17461 vcsw=652 rq_wait_us=4022 mhz2=4100 mhz4=1972 median_us=0.63 p99_us=1.12
# -> variant=fence_client max_delay=1000 run=4 n=200000 lost=163 slow=0 first=174789 recheck=680 slept=1567 eagain=22964 ss=25 se=165 es=126 ee=2643 wakes=24532 vcsw=1566 rq_wait_us=735 mhz2=4200 mhz4=2078 median_us=0.62 p99_us=1.44
# -> variant=wait_notify max_delay=0 run=5 n=200000 stall=0 first=1 waits=199999 vcsw=87 rq_wait_us=38 mhz2=4100 mhz4=4599 median_us=0.37 p99_us=0.40
# -> variant=release_acquire max_delay=0 run=5 n=200000 lost=1 slow=0 first=0 recheck=0 slept=195910 eagain=4090 ss=193093 se=2816 es=2816 ee=1274 wakes=199999 vcsw=195877 rq_wait_us=1499 mhz2=4199 mhz4=3700 median_us=2.01 p99_us=3.68
# -> variant=fence_server max_delay=0 run=5 n=200000 lost=0 slow=0 first=1 recheck=14 slept=45660 eagain=154325 ss=17545 se=28113 es=28112 ee=126200 wakes=199999 vcsw=45634 rq_wait_us=526 mhz2=4199 mhz4=3857 median_us=0.35 p99_us=2.62
# -> variant=fence_client max_delay=0 run=5 n=200000 lost=1 slow=0 first=2 recheck=2 slept=187299 eagain=12697 ss=183131 se=4163 es=4164 ee=8533 wakes=199996 vcsw=187280 rq_wait_us=413 mhz2=3899 mhz4=3526 median_us=2.12 p99_us=3.79
# -> variant=fence_both max_delay=0 run=5 n=200000 lost=0 slow=0 first=1 recheck=24 slept=56490 eagain=143486 ss=25165 se=31319 es=31320 ee=112146 wakes=199999 vcsw=56475 rq_wait_us=528 mhz2=3911 mhz4=3600 median_us=0.30 p99_us=2.63
# -> variant=wait_notify max_delay=1000 run=5 n=200000 stall=0 first=180272 waits=19728 vcsw=21 rq_wait_us=15 mhz2=3799 mhz4=3663 median_us=0.57 p99_us=1.07
# -> variant=release_acquire max_delay=1000 run=5 n=200000 lost=6684 slow=17 first=175808 recheck=1137 slept=6998 eagain=16057 ss=170 se=311 es=641 ee=1248 wakes=16423 vcsw=6997 rq_wait_us=61846 mhz2=4100 mhz4=1987 median_us=0.66 p99_us=1004.83
# -> variant=fence_server max_delay=1000 run=5 n=200000 lost=167 slow=0 first=175357 recheck=9831 slept=509 eagain=14303 ss=3 se=38 es=30 ee=1107 wakes=15771 vcsw=509 rq_wait_us=26 mhz2=4126 mhz4=2000 median_us=0.62 p99_us=1.12
# -> variant=fence_client max_delay=1000 run=5 n=200000 lost=38 slow=0 first=171732 recheck=742 slept=5230 eagain=22296 ss=106 se=583 es=465 ee=2506 wakes=27765 vcsw=5224 rq_wait_us=41 mhz2=4000 mhz4=3844 median_us=0.60 p99_us=2.10
# -> variant=fence_both max_delay=1000 run=5 n=200000 lost=0 slow=0 first=172567 recheck=8257 slept=1123 eagain=18053 ss=23 se=79 es=205 ee=1345 wakes=26905 vcsw=1117 rq_wait_us=13 mhz2=4200 mhz4=3941 median_us=0.57 p99_us=1.09
# -> loadavg_after=3.94 3.95 3.60
python3 lost_sum.py lost_runs.txt
# -> max_delay=0 release_acquire: runs=5 round_trips=1000000 lost=6 slow=0 first=5 recheck=11 slept=968481 eagain=31503 wakes=999987 vcsw=968395
# ->    lost_per_run=1,2,2,0,1 slow_per_run=0,0,0,0,0 rq_wait_us_per_run=420,512,283,583,1499
# ->    slept_share_per_run=0.95,0.98,0.97,0.96,0.98 s_after_s_per_run=0.96,0.99,0.98,0.97,0.99 s_after_e_per_run=0.65,0.74,0.78,0.78,0.69
# ->    rq_wait_us=512 (283-1499) median_us=1.99 (1.98-2.01) p99_us=3.59 (3.21-3.80) mhz2=4299 (4199-4300) mhz4=3799 (3700-3800)
# -> max_delay=0 fence_server: runs=5 round_trips=1000000 lost=0 slow=0 first=3 recheck=77 slept=244668 eagain=755253 wakes=999996 vcsw=244598
# ->    lost_per_run=0,0,0,0,0 slow_per_run=0,0,0,0,0 rq_wait_us_per_run=244,680,1320,90,526
# ->    slept_share_per_run=0.21,0.21,0.36,0.21,0.23 s_after_s_per_run=0.37,0.25,0.59,0.27,0.38 s_after_e_per_run=0.17,0.20,0.23,0.19,0.18
# ->    rq_wait_us=526 (90-1320) median_us=0.33 (0.33-0.35) p99_us=2.57 (2.25-2.62) mhz2=4300 (4199-4325) mhz4=3999 (3857-4000)
# -> max_delay=0 fence_client: runs=5 round_trips=1000000 lost=1 slow=0 first=11 recheck=5 slept=964729 eagain=35255 wakes=999984 vcsw=964641
# ->    lost_per_run=0,0,0,0,1 slow_per_run=0,0,0,0,0 rq_wait_us_per_run=347,416,1018,363,413
# ->    slept_share_per_run=0.98,0.97,0.96,0.98,0.94 s_after_s_per_run=0.98,0.98,0.97,0.99,0.98 s_after_e_per_run=0.77,0.67,0.77,0.79,0.33
# ->    rq_wait_us=413 (347-1018) median_us=2.01 (1.97-2.12) p99_us=3.10 (2.96-3.79) mhz2=4274 (3899-4300) mhz4=3800 (3526-3900)
# -> max_delay=0 fence_both: runs=5 round_trips=1000000 lost=0 slow=0 first=8 recheck=101 slept=357204 eagain=642688 wakes=999992 vcsw=357166
# ->    lost_per_run=0,0,0,0,0 slow_per_run=0,0,0,0,0 rq_wait_us_per_run=659,97,139,318,528
# ->    slept_share_per_run=0.52,0.24,0.23,0.52,0.28 s_after_s_per_run=0.59,0.44,0.38,0.60,0.45 s_after_e_per_run=0.44,0.18,0.18,0.42,0.22
# ->    rq_wait_us=318 (97-659) median_us=0.30 (0.28-1.85) p99_us=2.61 (2.36-4.09) mhz2=4300 (3911-4362) mhz4=3900 (3600-3936)
# -> max_delay=0 wait_notify: runs=5 round_trips=1000000 stall=0 first=6 waits=999994 vcsw=401
# ->    stall_per_run=0,0,0,0,0 rq_wait_us_per_run=7,8,13,25,38 no_switch_per_run=199930,199911,199921,199919,199912
# ->    rq_wait_us=13 (7-38) median_us=0.34 (0.28-0.37) p99_us=0.39 (0.37-0.40) mhz2=4125 (4045-4159) mhz4=4600 (4510-4600)
# -> max_delay=1000 release_acquire: runs=5 round_trips=1000000 lost=35645 slow=78 first=881844 recheck=7073 slept=37059 eagain=74024 wakes=75718 vcsw=37052
# ->    lost_per_run=6801,7400,7193,7567,6684 slow_per_run=4,8,14,35,17 rq_wait_us_per_run=8058,13705,26908,58040,61846
# ->    slept_share_per_run=0.04,0.04,0.04,0.04,0.03 s_after_s_per_run=0.31,0.26,0.34,0.43,0.35 s_after_e_per_run=0.35,0.30,0.35,0.35,0.34
# ->    rq_wait_us=26908 (8058-61846) median_us=0.66 (0.66-0.67) p99_us=1004.68 (1004.21-1004.83) mhz2=4200 (4100-4275) mhz4=1994 (1987-1999)
# -> max_delay=1000 fence_server: runs=5 round_trips=1000000 lost=2204 slow=16 first=875365 recheck=45315 slept=3913 eagain=75407 wakes=82261 vcsw=3912
# ->    lost_per_run=335,558,865,279,167 slow_per_run=2,0,11,3,0 rq_wait_us_per_run=2563,3,15612,4022,26
# ->    slept_share_per_run=0.00,0.00,0.01,0.00,0.00 s_after_s_per_run=0.06,0.06,0.10,0.10,0.07 s_after_e_per_run=0.04,0.03,0.03,0.05,0.03
# ->    rq_wait_us=2563 (3-15612) median_us=0.63 (0.62-0.63) p99_us=1.13 (1.12-1.18) mhz2=4162 (4100-4200) mhz4=2000 (1972-2000)
# -> max_delay=1000 fence_client: runs=5 round_trips=1000000 lost=1170 slow=0 first=872318 recheck=3486 slept=9391 eagain=114806 wakes=123834 vcsw=9383
# ->    lost_per_run=216,375,378,163,38 slow_per_run=0,0,0,0,0 rq_wait_us_per_run=121,0,59,735,41
# ->    slept_share_per_run=0.00,0.00,0.00,0.01,0.03 s_after_s_per_run=0.13,0.16,0.10,0.13,0.15 s_after_e_per_run=0.03,0.02,0.02,0.05,0.16
# ->    rq_wait_us=59 (0-735) median_us=0.63 (0.60-0.64) p99_us=1.14 (1.13-2.10) mhz2=4200 (4000-4263) mhz4=2000 (1991-3844)
# -> max_delay=1000 fence_both: runs=5 round_trips=1000000 lost=0 slow=0 first=869122 recheck=39433 slept=4356 eagain=87089 wakes=127335 vcsw=4346
# ->    lost_per_run=0,0,0,0,0 slow_per_run=0,0,0,0,0 rq_wait_us_per_run=0,102,10,4,13
# ->    slept_share_per_run=0.01,0.01,0.00,0.00,0.01 s_after_s_per_run=0.17,0.14,0.11,0.13,0.23 s_after_e_per_run=0.16,0.14,0.09,0.08,0.13
# ->    rq_wait_us=10 (0-102) median_us=0.57 (0.57-0.57) p99_us=1.09 (1.06-1.10) mhz2=4225 (4200-4300) mhz4=4000 (3941-4000)
# -> max_delay=1000 wait_notify: runs=5 round_trips=1000000 stall=0 first=905284 waits=94719 vcsw=177
# ->    stall_per_run=0,0,0,0,0 rq_wait_us_per_run=22,0,37,11,15 no_switch_per_run=18853,18712,18733,18537,19707
# ->    rq_wait_us=15 (0-37) median_us=0.57 (0.57-0.57) p99_us=1.07 (1.06-1.07) mhz2=4253 (3799-4300) mhz4=3999 (3663-4099)
```

</details>

Với `max_delay=1000` (cột `lost` là tổng của 5 lần chạy, p99 là trung vị và min-max của 5 lần chạy):

<div align="center">

| Bản | Fence | `lost` trong 1000000 lượt | `lost` từng lần chạy | p99 (µs) |
|:---|:---|---:|:---|---:|
| `release_acquire` | Không có | 35645 | 6801, 7400, 7193, 7567, 6684 | 1004.68 (1004.21-1004.83) |
| `fence_server` | Chỉ ở server | 2204 | 335, 558, 865, 279, 167 | 1.13 (1.12-1.18) |
| `fence_client` | Chỉ ở client | 1170 | 216, 375, 378, 163, 38 | 1.14 (1.13-2.10) |
| `fence_both` | Ở cả hai bên | 0 | 0, 0, 0, 0, 0 | 1.09 (1.06-1.10) |
| `wait_notify` | Trong libstdc++ | 0 (`stall`) | 0, 0, 0, 0, 0 | 1.07 (1.06-1.07) |

</div>

- **Có độ trễ thì `release_acquire` mất 35645 lần.** p99 của nó là 1004.68 µs, tức hơn 1% số lượt phải chờ tới hạn 1 ms. Fence chỉ ở server giảm số lần mất xuống 2204, fence chỉ ở client xuống 1170, nhưng không về 0.
- **Không có độ trễ thì lỗi hiếm hơn nhiều, nhưng vẫn xảy ra.** Với `max_delay=0`, `release_acquire` mất 6 lần trong 1000000 lượt (1, 2, 2, 0, 1 ở từng lần chạy), và `fence_client` mất 1 lần. `fence_server`, `fence_both` và `wait_notify` không mất lần nào.
- **Fence ở cả hai bên không mất lần nào, ở cả hai chế độ.** Con số 0 khớp với quy tắc của mô hình bộ nhớ, nhưng không chứng minh giao thức đúng: lab chỉ cho biết lỗi, nếu có, hiếm hơn mức 1000000 lượt thấy được. Lab cũng chỉ chạy trên x86-64, nơi fence `seq_cst` thành lệnh `lock orq $0x0,(%rsp)`. Trên ARM64 fence đó thành `DMB ISH` ([memory-order.md mục 5](../../../../memory-order/memory-order.md)), và lab không đo trên ARM64.

`slow` chỉ có ở `release_acquire` và `fence_server` khi có độ trễ, 78 và 16 lần. Ở từng lần chạy, `slow` đi cùng `rq_wait_us`. Mọi lần chạy dùng futex có `rq_wait_us` từ 2563 trở lên đều có `slow` từ 2 trở lên. Mọi lần chạy dùng futex có `rq_wait_us` tới 1499 đều có `slow` bằng 0. Điều này khớp với định nghĩa của `slow`: server chưa báo ngủ mà sau 1 ms vẫn chưa trả lời, tức nó không được chạy. Đây là liên hệ theo từng lần chạy, vì lab không ghi thời gian chờ CPU quanh từng lần tới hạn.

Với `max_delay=0`, tỉ lệ lượt server ngủ (`slept_share`) khác hẳn giữa các bản. Không có fence ở server, server ngủ ở 0.94 tới 0.98 số lượt của mỗi lần chạy, và trung vị của một lượt khứ hồi là khoảng 2 µs. Có fence ở server, tỉ lệ đó là 0.21-0.36 ở `fence_server` và 0.23-0.52 ở `fence_both`, và trung vị là khoảng 0.3 µs. Ở hai lần chạy của `fence_both` có tỉ lệ 0.52, hơn nửa số lượt có ngủ, và trung vị lên 1.85 và 1.76 µs.

Lần kiểm lại sau khi báo ngủ gần như không bao giờ quyết định gì. `recheck` chỉ là 11 ở `release_acquire`, 77 ở `fence_server`, 5 ở `fence_client` và 101 ở `fence_both`, trong 1000000 lượt. Thứ tách các bản là `eagain`: 755253 ở `fence_server` và 642688 ở `fence_both`, so với 31503 ở `release_acquire` và 35255 ở `fence_client`. Mỗi lượt được quyết định bởi thứ tự của hai việc: client ghi `waiting = 0` sau khi push, và kernel so `waiting` trong `FUTEX_WAIT`. Client ghi trước thì `FUTEX_WAIT` trả về ngay và server lấy yêu cầu. Kernel so trước thì server ngủ, và `FUTEX_WAKE` của client đánh thức nó. Fence ở server làm server tới phép so của kernel muộn hơn, nên lần ghi của client thắng nhiều hơn. Đây là suy luận, vì lab không đo thứ tự đó ở từng lượt.

Kết quả của các lượt đi thành chuỗi. Với `max_delay=0`, ở cả bốn bản dùng futex và cả 5 lần chạy của mỗi bản, một lượt sau lượt có ngủ thì ngủ thường hơn một lượt sau lượt `eagain` (`s_after_s` lớn hơn `s_after_e`). Lab không tìm ra điều gì quyết định tỉ lệ ngủ của từng lần chạy. Ở `fence_both`, hai lần chạy có tỉ lệ 0.52 có `rq_wait_us` 659 và 318, còn lần chạy có tỉ lệ 0.28 có 528. Số lần kiểm lại và tần số đọc được sau mỗi lần chạy cũng không xếp theo tỉ lệ đó.

`wait()` và `notify_one()` của C++20 làm phần này thay người dùng. Ở bản `wait_notify`, server đọc bộ đếm sự kiện `ev`, kiểm ring, rồi gọi `ev.wait()` với giá trị vừa đọc. Client push, tăng `ev`, rồi gọi `ev.notify_one()`. Chuẩn định nghĩa khi nào một lần chờ "is eligible to be unblocked" bởi một lần báo (N4861 [[atomics.wait]](https://timsong-cpp.github.io/cppwp/n4861/atomics.wait#4) đoạn 4). Gắn vào lab, có ba điều kiện:

- **Server đã chặn sau khi đọc giá trị do một lần ghi X tạo ra.** X là lần tăng `ev` gần nhất mà server đã thấy trước khi kiểm ring.
- **Lần client tăng `ev` cho yêu cầu mới, gọi là Y, đứng sau X trong thứ tự sửa đổi (modification order) của `ev`.**
- **Y xảy ra trước (happens before) lần client gọi `notify_one()`**, vì hai việc nằm trên cùng thread client theo thứ tự đó.

`notify_one()` "Unblocks the execution of at least one atomic waiting operation that is eligible to be unblocked ([atomics.wait]) by this call, if any such atomic waiting operations exist" ([[atomics.types.operations]](https://timsong-cpp.github.io/cppwp/n4861/atomics.types.operations#32) đoạn 32). Server là thread chờ duy nhất, nên lần chờ của nó được mở. Nếu lần đọc trong `wait()` đã thấy giá trị mới của `ev`, server không chặn: `wait()` "Evaluates load(order) and compares its value representation for equality against that of old", và "If they compare unequal, returns" ([[atomics.types.operations]](https://timsong-cpp.github.io/cppwp/n4861/atomics.types.operations#30) đoạn 30).

Trong libstdc++ 11, bên chờ tăng bộ đếm số thread đang chờ bằng một phép cộng `seq_cst` ([`atomic_wait.h`, dòng 210-211](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/atomic_wait.h#L210-L211)) rồi mới kiểm lại giá trị. Bên báo đọc bộ đếm đó bằng load `seq_cst` ([dòng 218-223](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/atomic_wait.h#L218-L223)), và chỉ gọi `FUTEX_WAKE` khi có thread đang chờ ([dòng 236-237](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/atomic_wait.h#L236-L237)).

Ở lab, bản `wait_notify` không kẹt lần nào, nhưng server gần như không ngủ. Với `max_delay=0`, server gọi `ev.wait()` 999994 lần trong 1000000 lượt, mà chỉ chuyển ngữ cảnh tự nguyện (voluntary context switch, `vcsw`) 401 lần. Một lần gọi trở về mà không ngủ khi vòng kiểm 16 lần của libstdc++ thấy `ev` đã đổi ([dòng 145-178](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/atomic_wait.h#L145-L178)), hoặc khi `FUTEX_WAIT` thấy `ev` đã đổi và trả về ngay. Lab không tách được hai trường hợp đó. Con số 0 của bản này vì vậy là bằng chứng yếu cho giao thức ngủ.

io_uring dùng đúng giao thức này giữa process và kernel. Với `IORING_SETUP_SQPOLL`, một kernel thread là consumer của hàng submission (SQ). Trước khi ngủ, nó bật cờ `IORING_SQ_NEED_WAKEUP`, chạy `smp_mb__after_atomic()` với comment "Ensure the store of the wakeup flag is not reordered with the load of the SQ tail", rồi kiểm lại SQ trước khi gọi `schedule()` ([`sqpoll.c`, dòng 280-302](https://github.com/torvalds/linux/blob/v6.8/io_uring/sqpoll.c#L280-L302)). Phía process, liburing 2.2 chạy `io_uring_smp_mb()`, một fence `seq_cst` ([`barrier.h`, dòng 77-78](https://github.com/axboe/liburing/blob/liburing-2.2/src/include/liburing/barrier.h#L77-L78)), trước khi đọc cờ: "Ensure the kernel can see the store to the SQ tail before we read the flags" ([`queue.c`, dòng 21-25](https://github.com/axboe/liburing/blob/liburing-2.2/src/queue.c#L21-L25)). Cờ bật thì process gọi `io_uring_enter()` với `IORING_ENTER_SQ_WAKEUP`, và kernel gọi `wake_up()` cho kernel thread ([`io_uring.c`, dòng 3644-3645](https://github.com/torvalds/linux/blob/v6.8/io_uring/io_uring.c#L3644-L3645)). Cả hai bên có rào đầy đủ giữa lần ghi và lần đọc, đúng như bản `fence_both`.

Phía đầy đối xứng với phía rỗng. Producer chờ khi ring đầy thì cần một cờ thứ hai, ví dụ `prod_waiting`, do producer ghi. Producer ghi `prod_waiting = 1` rồi kiểm lại `head_`. Consumer ghi `head_` trong lần pop rồi đọc `prod_waiting`. Đây cũng là kiểu "ghi rồi đọc" ở cả hai bên, nên cũng cần fence `seq_cst` ở cả hai bên. Mỗi bên chờ trên futex word của riêng nó. Lab không chạy phía đầy.

### 7.2. Giá của spin và ngủ

Chương trình dưới đây đo giá của bốn cách chờ khi ring rỗng. Producer trên CPU 2 làm một phần tử mỗi 50 µs, và giá trị của phần tử là thời điểm nó được làm. Consumer trên CPU 4 lấy từng phần tử và ghi lại độ trễ. Bốn cách chờ là spin với thân vòng lặp trống (`spin`), spin với một lệnh `pause` (`spin_pause`), ngủ trên futex theo giao thức `fence_both` ở mục 7.1 (`sleep_futex`), và `wait()` với `notify_one()` của C++20 (`sleep_wait`). Mỗi cách chạy 7 lần, mỗi lần 20000 phần tử.

Chương trình còn đo trạng thái của consumer và của CPU 4, tính cho mỗi phần tử:

- **`cpu` và `vcsw`**: thời gian CPU của consumer và số lần nó chuyển ngữ cảnh tự nguyện. `cpu_share` là `cpu` chia cho khoảng 50 µs giữa hai phần tử.
- **`rq_wait`**: thời gian consumer sẵn sàng chạy nhưng phải chờ CPU.
- **`C1E_n` và `C1E_us`**: số lần CPU 4 vào trạng thái nghỉ C1E và thời gian ở đó, đọc từ `cpuidle` của kernel. Các số này tính mọi lần CPU 4 vào trạng thái đó, dù thread nào chạy ở đó trước. Các trạng thái nghỉ khác có cột tương tự.

Hai lần đo thêm chạy riêng, để không làm nhiễu các lần chạy chính. Lần đo `pmu` đếm chu kỳ và số lệnh của chính thread consumer, để biết đồng hồ của nó khi chạy. Lần đo `rq` ghi thời gian chờ CPU của từng phần tử, để xem đuôi độ trễ đến từ đâu. Chế độ `pause` đo riêng một vòng 10000000 lệnh `pause` trên CPU 2, dưới `perf stat`.

<details>
<summary>Code (wait.cpp)</summary>

```cpp
// What waiting on an empty spsc_ring costs. A producer on CPU 2 makes one
// item every 50 us (busy pacing on steady_clock); the item's value is the
// steady_clock time in ns when it was made, and it is pushed at once. A
// consumer on CPU 4 pops each item and records now - value. Only the code
// that waits on an empty ring differs between modes:
//   spin         while (!r.try_pop(v)) {}
//   spin_pause   the same loop with one pause instruction in its body
//   sleep_futex  announce in `waiting`, seq_cst fence, check again, then
//                futex wait; the producer runs the same fence after its
//                push and wakes the consumer if `waiting` is 1
//   sleep_wait   C++20 wait/notify_one on an event counter `ev`
// Per run: latency median, p99 and max in ns; per item, the consumer
// thread's CPU time (user + system, getrusage RUSAGE_THREAD) in ns, its
// voluntary context switches, and its time runnable but waiting for CPU 4
// (run_delay, field 2 of /proc/thread-self/schedstat) in ns; the producer's
// mean interval and its run_delay per item (p_rq_wait) in ns; the frequency of CPU 4 in MHz read from cpufreq's
// scaling_cur_freq right after the last item; for sleep_futex the futex
// waits that slept and the producer's wake calls per item; for every idle
// state of CPU 4 (/sys/devices/system/cpu/cpu4/cpuidle/stateK), the entries
// per item (<name>_n) and the time in it per item in us (<name>_us), read by
// the consumer before its first and after its last item.
// An optional fourth argument adds one probe:
//   pmu  counts the consumer thread's cycles and instructions on the P-core
//        PMU (perf_event_open, user + kernel) and prints them per item, and
//        ghz = cycles / the thread's CPU time
//   rq   the consumer reads, after each item, its run_delay and the entries
//        of CPU 4 into C6 and C10 (files kept open); the producer reads its
//        run_delay right before it reads the clock for an item and right
//        after the push and wake-up. The consumer's window of item i runs
//        from pop k,
//        the last pop at or before the item was made, to its own pop; w is
//        the run_delay added in it. Item i waited on the run queue at most
//        min(w, latency) (rq_hi) and at least w - (made - pop k) (rq_lo),
//        and deep is 1 if C6 or C10 was entered in the window; the producer's
//        run_delay between its two reads, at most the latency, is p_rq.
//        Prints the median rq_hi over all items; for the slowest 1% of items
//        the share of their latency that is rq_lo, rq_hi and p_rq
//        (tail_rq_lo, tail_rq_hi, tail_p_rq) and how many of them have
//        deep = 1 (tail_deep, of n / 100)
// Mode pause times 10,000,000 pause instructions in a loop on CPU 2 and
// prints ns per iteration (loop overhead included) and the frequency of
// CPU 2 read the same way right after the loop.
// Build and run:
//   g++ -std=c++20 -O2 -Wall -Wextra -pthread wait.cpp -o wait
//   ./wait spin 20000 1      (mode, items, run [, pmu | rq])
//   ./wait pause 10000000 1  (mode, iterations, run)
#include <fcntl.h>
#include <immintrin.h>
#include <linux/futex.h>
#include <linux/perf_event.h>
#include <pthread.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "code/spsc_ring.hpp"

using ring = spsc_ring<uint64_t>;

enum mode { spin, spin_pause, sleep_futex, sleep_wait };
enum probe { none, pmu, rq };

// Each on its own 64-byte line, away from the ring and from each other.
alignas(64) std::atomic<uint32_t> waiting{0};
alignas(64) std::atomic<uint32_t> ev{0};

// Counted by the sleep_futex code: futex waits that returned 0 (the thread
// slept and was woken) and the producer's wake calls.
alignas(64) uint64_t slept = 0;
alignas(64) uint64_t wakes = 0;

long futex(std::atomic<uint32_t> *a, int op, uint32_t val) {
    return syscall(SYS_futex, reinterpret_cast<uint32_t *>(a), op, val, nullptr, nullptr, 0);
}

void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (pthread_setaffinity_np(pthread_self(), sizeof set, &set) != 0) {
        std::fprintf(stderr, "cannot pin to CPU %d\n", cpu);
        std::exit(1);
    }
}

int64_t now_ns() {
    auto t = std::chrono::steady_clock::now().time_since_epoch();
    return std::chrono::duration_cast<std::chrono::nanoseconds>(t).count();
}

// The consumer's wait for one item: returns when v holds it.
template <mode M>
void get(ring &r, uint64_t &v) {
    if constexpr (M == spin) {
        while (!r.try_pop(v)) {
        }
    } else if constexpr (M == spin_pause) {
        while (!r.try_pop(v)) _mm_pause();
    } else if constexpr (M == sleep_futex) {
        while (!r.try_pop(v)) {
            waiting.store(1, std::memory_order_release);
            std::atomic_thread_fence(std::memory_order_seq_cst);
            if (r.try_pop(v)) {
                waiting.store(0, std::memory_order_relaxed);
                return;
            }
            if (futex(&waiting, FUTEX_WAIT_PRIVATE, 1) == 0) ++slept;
            waiting.store(0, std::memory_order_relaxed);
        }
    } else {
        for (;;) {
            uint32_t e = ev.load();
            if (r.try_pop(v)) return;
            ev.wait(e);
        }
    }
}

// The producer's push of one item and its part of the wake-up.
template <mode M>
void put(ring &r, uint64_t v) {
    while (!r.try_push(v)) {
    }
    if constexpr (M == sleep_futex) {
        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (waiting.load(std::memory_order_acquire) == 1) {
            waiting.store(0, std::memory_order_relaxed);
            futex(&waiting, FUTEX_WAKE_PRIVATE, 1);
            ++wakes;
        }
    } else if constexpr (M == sleep_wait) {
        ev.fetch_add(1, std::memory_order_release);
        ev.notify_one();
    }
}

void fail(const char *what) {
    std::fprintf(stderr, "cannot read %s\n", what);
    std::exit(1);
}

// The first number in a file, read again from offset 0 of an open fd.
long long read_num(int fd) {
    char buf[128];
    ssize_t k = pread(fd, buf, sizeof buf - 1, 0);
    if (k <= 0) fail("counter file");
    buf[k] = 0;
    return std::strtoll(buf, nullptr, 10);
}

// Field 2 of a schedstat file, read again from offset 0 of an open fd.
int64_t read_delay(int fd) {
    char buf[128];
    ssize_t k = pread(fd, buf, sizeof buf - 1, 0);
    buf[k > 0 ? k : 0] = 0;
    long long d = 0;
    if (std::sscanf(buf, "%*d %lld", &d) != 1) fail("schedstat");
    return d;
}

// The thread's total time runnable on a run queue but not running, in ns.
int64_t run_delay() {
    long long run = 0, delay = 0;
    FILE *f = std::fopen("/proc/thread-self/schedstat", "r");
    if (f == nullptr || std::fscanf(f, "%lld %lld", &run, &delay) != 2) fail("schedstat");
    std::fclose(f);
    return delay;
}

// The kernel's current frequency estimate of a CPU in MHz.
long cur_mhz(int cpu) {
    char path[80];
    std::snprintf(path, sizeof path, "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", cpu);
    long khz = 0;
    FILE *f = std::fopen(path, "r");
    if (f == nullptr || std::fscanf(f, "%ld", &khz) != 1) fail(path);
    std::fclose(f);
    return khz / 1000;
}

// One idle state of CPU 4: its name and its usage and time files.
struct idle_state {
    std::string name;
    std::string dir;
};

std::vector<idle_state> idle_states() {
    std::vector<idle_state> s;
    for (int k = 0;; ++k) {
        std::string dir = "/sys/devices/system/cpu/cpu4/cpuidle/state" + std::to_string(k);
        FILE *f = std::fopen((dir + "/name").c_str(), "r");
        if (f == nullptr) break;
        char name[32] = {};
        if (std::fscanf(f, "%31s", name) != 1) fail("idle state name");
        std::fclose(f);
        s.push_back({name, dir});
    }
    return s;
}

long long read_file(const std::string &path) {
    int fd = open(path.c_str(), O_RDONLY);
    if (fd < 0) fail(path.c_str());
    long long v = read_num(fd);
    close(fd);
    return v;
}

// usage (entries) and time (us) of every state, in state order.
std::vector<long long> idle_snap(const std::vector<idle_state> &s) {
    std::vector<long long> v;
    for (auto &st : s) {
        v.push_back(read_file(st.dir + "/usage"));
        v.push_back(read_file(st.dir + "/time"));
    }
    return v;
}

int64_t cpu_ns(const rusage &u) {
    return (u.ru_utime.tv_sec + u.ru_stime.tv_sec) * 1000000000LL +
           (u.ru_utime.tv_usec + u.ru_stime.tv_usec) * 1000LL;
}

// A counter of the calling thread on the P-core PMU (type 4 here, read from
// /sys/bus/event_source/devices/cpu_core/type), user + kernel.
int counter(uint64_t config) {
    perf_event_attr a;
    std::memset(&a, 0, sizeof a);
    a.size = sizeof a;
    a.type = static_cast<uint32_t>(read_file("/sys/bus/event_source/devices/cpu_core/type"));
    a.config = config;
    a.disabled = 1;
    a.exclude_hv = 1;
    int fd = static_cast<int>(syscall(SYS_perf_event_open, &a, 0, -1, -1, 0));
    if (fd < 0) fail("perf_event_open");
    return fd;
}

uint64_t read_counter(int fd) {
    uint64_t v = 0;
    if (read(fd, &v, sizeof v) != sizeof v) fail("counter");
    return v;
}

template <mode M>
void run(const char *name, uint64_t n, const char *id, probe pr) {
    const int64_t gap = 50000;
    ring r(1024);
    std::vector<uint32_t> lat(n);
    std::vector<int64_t> made(pr == rq ? n : 0), popped(made.size()), delay(made.size());
    std::vector<long long> deep(made.size());
    std::vector<int64_t> pre(made.size()), post(made.size());
    std::vector<idle_state> states = idle_states();
    std::vector<long long> i0, i1;
    double interval = 0, cpu = 0, vcsw = 0, rq_wait = 0, p_rq_wait = 0;
    uint64_t cycles = 0, instr = 0;
    long mhz = 0;
    pthread_barrier_t start;
    pthread_barrier_init(&start, nullptr, 2);
    std::thread tp([&] {
        pin(2);
        int fs = pr == rq ? open("/proc/thread-self/schedstat", O_RDONLY) : -1;
        pthread_barrier_wait(&start);
        int64_t d0 = run_delay();
        int64_t t0 = now_ns();
        for (uint64_t i = 0; i < n; ++i) {
            int64_t t;
            while ((t = now_ns()) < t0 + static_cast<int64_t>(i) * gap) {
            }
            if (pr == rq) {
                pre[i] = read_delay(fs);
                t = now_ns();
            }
            put<M>(r, t);
            if (pr == rq) post[i] = read_delay(fs);
        }
        interval = static_cast<double>(now_ns() - t0) / n;
        p_rq_wait = static_cast<double>(run_delay() - d0) / n;
    });
    std::thread tc([&] {
        pin(4);
        int fc = -1, fi = -1, fs = -1, f6 = -1, f10 = -1;
        if (pr == pmu) {
            fc = counter(0x3c);
            fi = counter(0xc0);
        }
        if (pr == rq) {
            fs = open("/proc/thread-self/schedstat", O_RDONLY);
            for (auto &st : states) {
                if (st.name == "C6") f6 = open((st.dir + "/usage").c_str(), O_RDONLY);
                if (st.name == "C10") f10 = open((st.dir + "/usage").c_str(), O_RDONLY);
            }
            if (fs < 0 || f6 < 0 || f10 < 0) fail("rq probe files");
        }
        i0 = idle_snap(states);
        pthread_barrier_wait(&start);
        rusage u0, u1;
        int64_t d0 = run_delay();
        getrusage(RUSAGE_THREAD, &u0);
        if (pr == pmu) {
            ioctl(fc, PERF_EVENT_IOC_ENABLE, 0);
            ioctl(fi, PERF_EVENT_IOC_ENABLE, 0);
        }
        for (uint64_t i = 0; i < n; ++i) {
            uint64_t v;
            get<M>(r, v);
            int64_t t = now_ns();
            lat[i] = t - v;
            if (pr == rq) {
                made[i] = v;
                popped[i] = t;
                delay[i] = read_delay(fs);
                deep[i] = read_num(f6) + read_num(f10);
            }
        }
        if (pr == pmu) {
            ioctl(fc, PERF_EVENT_IOC_DISABLE, 0);
            ioctl(fi, PERF_EVENT_IOC_DISABLE, 0);
            cycles = read_counter(fc);
            instr = read_counter(fi);
        }
        getrusage(RUSAGE_THREAD, &u1);
        rq_wait = static_cast<double>(run_delay() - d0) / n;
        i1 = idle_snap(states);
        mhz = cur_mhz(4);
        cpu = static_cast<double>(cpu_ns(u1) - cpu_ns(u0)) / n;
        vcsw = static_cast<double>(u1.ru_nvcsw - u0.ru_nvcsw) / n;
    });
    tp.join();
    tc.join();
    pthread_barrier_destroy(&start);
    std::vector<uint32_t> by_item = lat;
    std::sort(lat.begin(), lat.end());
    double median = n % 2 ? lat[n / 2] : (lat[n / 2 - 1] + lat[n / 2]) / 2.0;
    std::printf("mode=%s run=%s n=%llu median=%.0f p99=%u max=%u cpu=%.0f vcsw=%.3f rq_wait=%.0f"
                " interval=%.0f p_rq_wait=%.0f mhz=%ld",
                name, id, static_cast<unsigned long long>(n), median, lat[n * 99 / 100],
                lat[n - 1], cpu, vcsw, rq_wait, interval, p_rq_wait, mhz);
    if constexpr (M == sleep_futex)
        std::printf(" slept=%.3f wakes=%.3f", static_cast<double>(slept) / n,
                    static_cast<double>(wakes) / n);
    for (size_t k = 0; k < states.size(); ++k)
        std::printf(" %s_n=%.3f %s_us=%.2f", states[k].name.c_str(),
                    static_cast<double>(i1[2 * k] - i0[2 * k]) / n, states[k].name.c_str(),
                    static_cast<double>(i1[2 * k + 1] - i0[2 * k + 1]) / n);
    if (pr == pmu)
        std::printf(" ghz=%.2f cyc=%.0f ins=%.0f", cycles / (cpu * n), static_cast<double>(cycles) / n,
                    static_cast<double>(instr) / n);
    if (pr == rq) {
        std::vector<int64_t> lo(n), hi(n);
        std::vector<int> dp(n);
        size_t k = 0;
        for (size_t i = 1; i < n; ++i) {
            while (k + 1 < i && popped[k + 1] <= made[i]) ++k;
            int64_t w = delay[i] - delay[k];
            hi[i] = std::min<int64_t>(w, by_item[i]);
            lo[i] = std::clamp<int64_t>(w - std::max<int64_t>(made[i] - popped[k], 0), 0, hi[i]);
            dp[i] = deep[i] > deep[k];
        }
        std::vector<size_t> idx(n);
        for (size_t i = 0; i < n; ++i) idx[i] = i;
        std::sort(idx.begin(), idx.end(), [&](size_t a, size_t b) { return by_item[a] > by_item[b]; });
        double tl = 0, tlo = 0, thi = 0, tp_rq = 0;
        int td = 0;
        for (size_t j = 0; j < n / 100; ++j) {
            size_t i = idx[j];
            tl += by_item[i];
            tlo += lo[i];
            thi += hi[i];
            tp_rq += std::min<int64_t>(post[i] - pre[i], by_item[i]);
            td += dp[i];
        }
        std::vector<int64_t> s = hi;
        std::sort(s.begin(), s.end());
        std::printf(" rq_med=%lld tail_rq_lo=%.2f tail_rq_hi=%.2f tail_p_rq=%.2f tail_deep=%d",
                    static_cast<long long>(s[n / 2]), tlo / tl, thi / tl, tp_rq / tl, td);
    }
    std::printf("\n");
}

void pause_loop(uint64_t n, const char *id) {
    pin(2);
    int64_t t0 = now_ns();
    for (uint64_t i = 0; i < n; ++i) _mm_pause();
    int64_t t1 = now_ns();
    long mhz = cur_mhz(2);
    std::printf("mode=pause run=%s n=%llu ns=%.1f mhz=%ld\n", id, static_cast<unsigned long long>(n),
                static_cast<double>(t1 - t0) / n, mhz);
}

int main(int argc, char **argv) {
    if (argc != 4 && argc != 5) {
        std::fprintf(stderr, "usage: wait spin|spin_pause|sleep_futex|sleep_wait|pause N RUN [pmu|rq]\n");
        return 2;
    }
    std::string m = argv[1];
    uint64_t n = std::strtoull(argv[2], nullptr, 10);
    probe pr = none;
    if (argc == 5) {
        std::string p = argv[4];
        if (p == "pmu")
            pr = pmu;
        else if (p == "rq")
            pr = rq;
        else
            return 2;
    }
    if (m == "spin")
        run<spin>(argv[1], n, argv[3], pr);
    else if (m == "spin_pause")
        run<spin_pause>(argv[1], n, argv[3], pr);
    else if (m == "sleep_futex")
        run<sleep_futex>(argv[1], n, argv[3], pr);
    else if (m == "sleep_wait")
        run<sleep_wait>(argv[1], n, argv[3], pr);
    else if (m == "pause")
        pause_loop(n, argv[3]);
    else
        return 2;
    return 0;
}
```

</details>

<details>
<summary>Code (wait_run.sh)</summary>

```bash
#!/bin/bash
# Runs wait, every run under the shared lab lock. Prints the machine
# conditions and the idle states of CPU 4 (name, exit latency and target
# residency in us, from the kernel's cpuidle table) first, the load average
# again at the end; result lines also go to wait_runs.txt.
#   main: 7 rounds of the four waiting modes with 20000 items each and of
#         the pause loop with 10000000 iterations, each round starting one
#         mode later; the pause loop runs under perf stat, whose cycles and
#         instructions are appended to its line
#   pmu:  5 rounds of the four waiting modes with the pmu probe
#   rq:   5 rounds of the two sleeping modes with the rq probe
# Every round of pmu and rq also starts one mode later.
# Build wait first, then run:
#   bash wait_run.sh
lock=/tmp/lab.lock
echo "ac_online=$(cat /sys/class/power_supply/AC*/online)"
for c in 2 4; do
    d=/sys/devices/system/cpu/cpu${c}
    echo "cpu${c} governor=$(cat ${d}/cpufreq/scaling_governor)" \
         "epp=$(cat ${d}/cpufreq/energy_performance_preference)" \
         "smt_siblings=$(cat ${d}/topology/thread_siblings_list)"
done
for s in /sys/devices/system/cpu/cpu4/cpuidle/state*; do
    echo "cpu4 idle $(cat ${s}/name) latency_us=$(cat ${s}/latency) residency_us=$(cat ${s}/residency)"
done
echo "loadavg_before=$(cut -d' ' -f1-3 /proc/loadavg)"
: > wait_runs.txt
modes=(spin spin_pause sleep_futex sleep_wait pause)
for run in 1 2 3 4 5 6 7; do
    for i in 0 1 2 3 4; do
        m=${modes[(i + run - 1) % 5]}
        if [ "${m}" = pause ]; then
            flock "${lock}" perf stat --no-scale -x, -o wait_perf.csv \
                -e cpu_core/cycles/,cpu_core/instructions/ -- ./wait pause 10000000 "${run}" > wait_line.txt
            echo "$(cat wait_line.txt) cycles=$(grep -F cpu_core/cycles/ wait_perf.csv | cut -d, -f1)" \
                 "instructions=$(grep -F cpu_core/instructions/ wait_perf.csv | cut -d, -f1)" | tee -a wait_runs.txt
        else
            flock "${lock}" ./wait "${m}" 20000 "${run}" | tee -a wait_runs.txt
        fi
    done
done
for run in 1 2 3 4 5; do
    for i in 0 1 2 3; do
        m=${modes[(i + run - 1) % 4]}
        flock "${lock}" ./wait "${m}" 20000 "${run}" pmu | sed 's/^/probe=pmu /' | tee -a wait_runs.txt
    done
done
sleeps=(sleep_futex sleep_wait)
for run in 1 2 3 4 5; do
    for i in 0 1; do
        m=${sleeps[(i + run - 1) % 2]}
        flock "${lock}" ./wait "${m}" 20000 "${run}" rq | sed 's/^/probe=rq /' | tee -a wait_runs.txt
    done
done
echo "loadavg_after=$(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (wait_sum.py)</summary>

```python
# Summarizes wait_runs.txt written by wait_run.sh; every value is the median
# over runs with the min-max in parentheses.
# main runs, per waiting mode: latency median, p99 and max in ns; the
# consumer's CPU time, voluntary context switches and run-queue wait per
# item; the producer's interval and run-queue wait per item; the CPU time as a share of the 50000 ns
# between items; the median latency and CPU time as ratios to spin; the
# frequency of CPU 4 in MHz; for sleep_futex the futex waits that slept and
# the wake calls per item; per idle state of CPU 4, entries per item (n) and
# us per item (us). For pause: ns per loop iteration, the frequency of CPU 2
# in MHz, cycles and instructions per iteration, and GHz = cycles / the
# loop's time.
# pmu runs, per mode: the consumer's GHz, cycles and instructions per item;
# for spin_pause also the loop iterations per item (instructions / 9, the
# instructions of one empty-ring iteration, so an upper bound) and the ns
# and cycles per iteration that follow from it. Then the split of the
# extra median latency of spin_pause over spin (main runs): half of one
# iteration (where in its iteration the consumer is when the item arrives,
# for the median item) and the rest.
# rq runs, per sleeping mode: latency median and p99, median rq_hi in ns,
# tail_rq_lo, tail_rq_hi, tail_p_rq and tail_deep. Run:
#   python3 wait_sum.py wait_runs.txt
import statistics
import sys


def stat(vals, fmt):
    return f"{fmt(statistics.median(vals))} ({fmt(min(vals))}-{fmt(max(vals))})"


def i0(x):
    return f"{x:.0f}"


def f1(x):
    return f"{x:.1f}"


def f2(x):
    return f"{x:.2f}"


def f3(x):
    return f"{x:.3f}"


runs = {}
with open(sys.argv[1]) as f:
    for line in f:
        r = dict(kv.split("=", 1) for kv in line.split())
        runs.setdefault((r.get("probe", "main"), r["mode"]), []).append(r)


def col(g, key):
    return [float(r[key]) for r in g]


states = [k[:-2] for k in runs[("main", "spin")][0] if k.endswith("_n")]
spin = runs[("main", "spin")]
print("main:")
for m in ("spin", "spin_pause", "sleep_futex", "sleep_wait"):
    g = runs[("main", m)]
    print(f"{m}: runs={len(g)} median={stat(col(g, 'median'), i0)}"
          f" p99={stat(col(g, 'p99'), i0)} max={stat(col(g, 'max'), i0)}")
    print(f"   cpu={stat(col(g, 'cpu'), i0)} vcsw={stat(col(g, 'vcsw'), f3)}"
          f" rq_wait={stat(col(g, 'rq_wait'), i0)} interval={stat(col(g, 'interval'), i0)}"
          f" p_rq_wait={stat(col(g, 'p_rq_wait'), i0)}")
    cpu = statistics.median(col(g, "cpu"))
    med = statistics.median(col(g, "median"))
    line = (f"   cpu_share={100 * cpu / 50000:.1f}%"
            f" median_vs_spin={med / statistics.median(col(spin, 'median')):.2f}"
            f" cpu_vs_spin={cpu / statistics.median(col(spin, 'cpu')):.3f}"
            f" mhz={stat(col(g, 'mhz'), i0)}")
    if m == "sleep_futex":
        line += f" slept={stat(col(g, 'slept'), f3)} wakes={stat(col(g, 'wakes'), f3)}"
    print(line)
    print("   " + " ".join(f"{s}_n={stat(col(g, s + '_n'), f3)} {s}_us={stat(col(g, s + '_us'), f1)}"
                          for s in states))
g = runs[("main", "pause")]
n = col(g, "n")
cyc = [c / k for c, k in zip(col(g, "cycles"), n)]
ins = [c / k for c, k in zip(col(g, "instructions"), n)]
ghz = [c / (t * k) for c, t, k in zip(col(g, "cycles"), col(g, "ns"), n)]
print(f"pause: runs={len(g)} ns={stat(col(g, 'ns'), i0)} mhz={stat(col(g, 'mhz'), i0)}"
      f" cycles={stat(cyc, i0)} instructions={stat(ins, f2)} ghz={stat(ghz, f2)}")
print("pmu:")
for m in ("spin", "spin_pause", "sleep_futex", "sleep_wait"):
    g = runs[("pmu", m)]
    line = (f"{m}: runs={len(g)} median={stat(col(g, 'median'), i0)} ghz={stat(col(g, 'ghz'), f2)}"
            f" cyc={stat(col(g, 'cyc'), i0)} ins={stat(col(g, 'ins'), i0)}")
    if m == "spin_pause":
        it = [x / 9 for x in col(g, "ins")]
        ns_it = [c / k for c, k in zip(col(g, "cpu"), it)]
        cyc_it = [c / k for c, k in zip(col(g, "cyc"), it)]
        line += f" iterations={stat(it, i0)} ns_per_iteration={stat(ns_it, i0)} cycles_per_iteration={stat(cyc_it, i0)}"
        half = statistics.median(ns_it) / 2
    print(line)
extra = statistics.median(col(runs[("main", "spin_pause")], "median")) - statistics.median(col(spin, "median"))
print(f"spin_pause_split: extra_median={extra:.0f} half_iteration={half:.0f} rest={extra - half:.0f}")
print("rq:")
for m in ("sleep_futex", "sleep_wait"):
    g = runs[("rq", m)]
    print(f"{m}: runs={len(g)} median={stat(col(g, 'median'), i0)} p99={stat(col(g, 'p99'), i0)}"
          f" rq_med={stat(col(g, 'rq_med'), i0)} tail_rq_lo={stat(col(g, 'tail_rq_lo'), f2)}"
          f" tail_rq_hi={stat(col(g, 'tail_rq_hi'), f2)} tail_p_rq={stat(col(g, 'tail_p_rq'), f2)}"
          f" tail_deep={stat(col(g, 'tail_deep'), i0)}")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++20 -O2 -Wall -Wextra -pthread wait.cpp -o wait
objdump -d --no-show-raw-insn -C -M intel wait | sed -n '/<run<(mode)1>.*lambda()#2.*>:$/,/^$/p' | grep -m1 -A10 pause | expand | sed 's/ *$//'
# ->     6120:       pause
# ->     6122:       mov    eax,DWORD PTR [rsi]
# ->     6124:       cmp    eax,DWORD PTR [rdx+0x84]
# ->     612a:       jne    6110 <run<(mode)1>(char const*, unsigned long, char const*, probe)::{lambda()#2}::operator()() const+0x1c0>
# ->     612c:       mov    ecx,DWORD PTR [rdx+0x40]
# ->     612f:       mov    DWORD PTR [rdx+0x84],ecx
# ->     6135:       cmp    eax,ecx
# ->     6137:       jne    6110 <run<(mode)1>(char const*, unsigned long, char const*, probe)::{lambda()#2}::operator()() const+0x1c0>
# ->     6139:       pause
# ->     613b:       jmp    6122 <run<(mode)1>(char const*, unsigned long, char const*, probe)::{lambda()#2}::operator()() const+0x1d2>
# ->     613d:       nop    DWORD PTR [rax]
cat /proc/sys/kernel/perf_event_paranoid
# -> 1
bash wait_run.sh
# -> ac_online=1
# -> cpu2 governor=powersave epp=balance_performance smt_siblings=1-2
# -> cpu4 governor=powersave epp=balance_performance smt_siblings=3-4
# -> cpu4 idle POLL latency_us=0 residency_us=0
# -> cpu4 idle C1E latency_us=1 residency_us=1
# -> cpu4 idle C6 latency_us=140 residency_us=420
# -> cpu4 idle C10 latency_us=310 residency_us=930
# -> loadavg_before=4.90 4.56 3.98
# -> mode=spin run=1 n=20000 median=181 p99=270 max=29156 cpu=50002 vcsw=0.000 rq_wait=3 interval=49998 p_rq_wait=28 mhz=3600 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00
# -> mode=spin_pause run=1 n=20000 median=293 p99=474 max=20831 cpu=49980 vcsw=0.000 rq_wait=3 interval=49998 p_rq_wait=26 mhz=1700 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00
# -> mode=sleep_futex run=1 n=20000 median=3071 p99=3160496 max=3956567 cpu=2023 vcsw=0.833 rq_wait=8713 interval=49998 p_rq_wait=25 mhz=1999 slept=0.833 wakes=0.833 POLL_n=0.000 POLL_us=0.01 C1E_n=0.848 C1E_us=35.27 C6_n=0.001 C6_us=0.02 C10_n=0.002 C10_us=0.08
# -> mode=sleep_wait run=1 n=20000 median=2899 p99=2566775 max=3725088 cpu=4344 vcsw=0.921 rq_wait=4077 interval=49998 p_rq_wait=26 mhz=1999 POLL_n=0.002 POLL_us=0.07 C1E_n=0.966 C1E_us=38.05 C6_n=0.000 C6_us=0.01 C10_n=0.000 C10_us=0.01
# -> mode=pause run=1 n=10000000 ns=121.1 mhz=1600 cycles=1672175460 instructions=55228739
# -> mode=spin_pause run=2 n=20000 median=291 p99=414 max=9133 cpu=49959 vcsw=0.000 rq_wait=4 interval=49998 p_rq_wait=29 mhz=1700 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00
# -> mode=sleep_futex run=2 n=20000 median=3096 p99=2785806 max=3968996 cpu=2454 vcsw=0.899 rq_wait=5254 interval=49998 p_rq_wait=2 mhz=1705 slept=0.899 wakes=0.899 POLL_n=0.004 POLL_us=0.17 C1E_n=0.829 C1E_us=34.91 C6_n=0.000 C6_us=0.01 C10_n=0.001 C10_us=0.03
# -> mode=sleep_wait run=2 n=20000 median=3092 p99=2712056 max=3963089 cpu=4344 vcsw=0.871 rq_wait=6791 interval=49998 p_rq_wait=28 mhz=2000 POLL_n=0.001 POLL_us=0.01 C1E_n=0.900 C1E_us=35.77 C6_n=0.000 C6_us=0.01 C10_n=0.000 C10_us=0.01
# -> mode=pause run=2 n=10000000 ns=120.4 mhz=1494 cycles=1668676902 instructions=52019170
# -> mode=spin run=2 n=20000 median=206 p99=288 max=43112 cpu=49993 vcsw=0.000 rq_wait=3 interval=49998 p_rq_wait=26 mhz=3500 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00
# -> mode=sleep_futex run=3 n=20000 median=2919 p99=1430728 max=3795567 cpu=2115 vcsw=0.930 rq_wait=3880 interval=49998 p_rq_wait=3 mhz=1900 slept=0.930 wakes=0.930 POLL_n=0.000 POLL_us=0.00 C1E_n=1.023 C1E_us=41.48 C6_n=0.000 C6_us=0.01 C10_n=0.000 C10_us=0.01
# -> mode=sleep_wait run=3 n=20000 median=3030 p99=2808965 max=3950498 cpu=4220 vcsw=0.887 rq_wait=5893 interval=49998 p_rq_wait=4 mhz=1884 POLL_n=0.001 POLL_us=0.03 C1E_n=0.873 C1E_us=33.74 C6_n=0.000 C6_us=0.00 C10_n=0.001 C10_us=0.03
# -> mode=pause run=3 n=10000000 ns=159.6 mhz=1700 cycles=1670689545 instructions=58423268
# -> mode=spin run=3 n=20000 median=193 p99=258 max=26861 cpu=49952 vcsw=0.000 rq_wait=2 interval=49998 p_rq_wait=4 mhz=3599 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00
# -> mode=spin_pause run=3 n=20000 median=320 p99=450 max=52125 cpu=49974 vcsw=0.000 rq_wait=4 interval=49998 p_rq_wait=2 mhz=1000 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00
# -> mode=sleep_wait run=4 n=20000 median=2972 p99=1843045 max=3945145 cpu=4652 vcsw=0.957 rq_wait=2257 interval=49998 p_rq_wait=3 mhz=1936 POLL_n=0.000 POLL_us=0.00 C1E_n=1.070 C1E_us=40.68 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00
# -> mode=pause run=4 n=10000000 ns=214.5 mhz=462 cycles=1669868069 instructions=60172347
# -> mode=spin run=4 n=20000 median=206 p99=315 max=59486 cpu=50186 vcsw=0.000 rq_wait=11 interval=49998 p_rq_wait=36 mhz=3600 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00
# -> mode=spin_pause run=4 n=20000 median=278 p99=376 max=65943 cpu=49959 vcsw=0.000 rq_wait=10 interval=49998 p_rq_wait=35 mhz=1599 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00
# -> mode=sleep_futex run=4 n=20000 median=2922 p99=2315083 max=3922843 cpu=2180 vcsw=0.940 rq_wait=3204 interval=49998 p_rq_wait=27 mhz=1906 slept=0.940 wakes=0.940 POLL_n=0.027 POLL_us=1.22 C1E_n=0.879 C1E_us=36.05 C6_n=0.001 C6_us=0.01 C10_n=0.002 C10_us=0.06
# -> mode=pause run=5 n=10000000 ns=214.5 mhz=500 cycles=1669127346 instructions=59766959
# -> mode=spin run=5 n=20000 median=203 p99=330 max=35291 cpu=49959 vcsw=0.000 rq_wait=2 interval=49998 p_rq_wait=29 mhz=3600 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00
# -> mode=spin_pause run=5 n=20000 median=329 p99=475 max=984789 cpu=49921 vcsw=0.000 rq_wait=3 interval=49998 p_rq_wait=5 mhz=1557 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00
# -> mode=sleep_futex run=5 n=20000 median=2932 p99=2670414 max=3922903 cpu=2089 vcsw=0.899 rq_wait=5274 interval=49998 p_rq_wait=22 mhz=1955 slept=0.899 wakes=0.899 POLL_n=0.001 POLL_us=0.02 C1E_n=0.851 C1E_us=33.48 C6_n=0.001 C6_us=0.02 C10_n=0.002 C10_us=0.07
# -> mode=sleep_wait run=5 n=20000 median=3049 p99=1319607 max=3655066 cpu=4517 vcsw=0.932 rq_wait=3627 interval=49998 p_rq_wait=3 mhz=1946 POLL_n=0.001 POLL_us=0.01 C1E_n=1.065 C1E_us=38.88 C6_n=0.000 C6_us=0.01 C10_n=0.000 C10_us=0.01
# -> mode=spin run=6 n=20000 median=199 p99=292 max=2336 cpu=49992 vcsw=0.000 rq_wait=3 interval=49998 p_rq_wait=27 mhz=3064 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00
# -> mode=spin_pause run=6 n=20000 median=308 p99=425 max=19128 cpu=49958 vcsw=0.000 rq_wait=2 interval=49998 p_rq_wait=2 mhz=1392 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00
# -> mode=sleep_futex run=6 n=20000 median=2947 p99=2902270 max=3956119 cpu=2098 vcsw=0.913 rq_wait=4426 interval=49998 p_rq_wait=27 mhz=3499 slept=0.913 wakes=0.913 POLL_n=0.000 POLL_us=0.00 C1E_n=0.863 C1E_us=34.74 C6_n=0.001 C6_us=0.03 C10_n=0.006 C10_us=0.15
# -> mode=sleep_wait run=6 n=20000 median=2964 p99=1604138 max=3952315 cpu=4566 vcsw=0.939 rq_wait=3267 interval=49998 p_rq_wait=4 mhz=2100 POLL_n=0.000 POLL_us=0.00 C1E_n=1.055 C1E_us=39.89 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00
# -> mode=pause run=6 n=10000000 ns=168.1 mhz=1600 cycles=1670941174 instructions=58555027
# -> mode=spin_pause run=7 n=20000 median=300 p99=445 max=726442 cpu=49960 vcsw=0.000 rq_wait=5 interval=49998 p_rq_wait=33 mhz=1300 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00
# -> mode=sleep_futex run=7 n=20000 median=2926 p99=2274671 max=3861017 cpu=2222 vcsw=0.934 rq_wait=3544 interval=49998 p_rq_wait=8 mhz=1999 slept=0.934 wakes=0.934 POLL_n=0.000 POLL_us=0.00 C1E_n=0.986 C1E_us=40.19 C6_n=0.000 C6_us=0.01 C10_n=0.003 C10_us=0.08
# -> mode=sleep_wait run=7 n=20000 median=2933 p99=1441751 max=3772382 cpu=4612 vcsw=0.951 rq_wait=2621 interval=49998 p_rq_wait=29 mhz=1980 POLL_n=0.004 POLL_us=0.14 C1E_n=1.047 C1E_us=40.07 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00
# -> mode=pause run=7 n=10000000 ns=208.4 mhz=1699 cycles=1671903727 instructions=62481184
# -> mode=spin run=7 n=20000 median=191 p99=258 max=2640 cpu=49989 vcsw=0.000 rq_wait=2 interval=49998 p_rq_wait=30 mhz=3696 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00
# -> probe=pmu mode=spin run=1 n=20000 median=193 p99=255 max=421370 cpu=49970 vcsw=0.000 rq_wait=4 interval=49998 p_rq_wait=27 mhz=3663 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 ghz=3.64 cyc=182102 ins=1174345
# -> probe=pmu mode=spin_pause run=1 n=20000 median=315 p99=465 max=469482 cpu=49976 vcsw=0.000 rq_wait=5 interval=49998 p_rq_wait=27 mhz=1402 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 ghz=1.32 cyc=66171 ins=4005
# -> probe=pmu mode=sleep_futex run=1 n=20000 median=4228 p99=26094 max=1623027 cpu=3669 vcsw=0.992 rq_wait=484 interval=49998 p_rq_wait=4 mhz=2000 slept=0.992 wakes=0.992 POLL_n=0.000 POLL_us=0.01 C1E_n=1.110 C1E_us=43.28 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.01 ghz=1.01 cyc=3694 ins=5911
# -> probe=pmu mode=sleep_wait run=1 n=20000 median=4267 p99=2214633 max=3961944 cpu=5673 vcsw=0.922 rq_wait=4038 interval=49998 p_rq_wait=3 mhz=1999 POLL_n=0.001 POLL_us=0.03 C1E_n=0.994 C1E_us=36.88 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 ghz=1.48 cyc=8394 ins=11707
# -> probe=pmu mode=spin_pause run=2 n=20000 median=322 p99=479 max=27506 cpu=49958 vcsw=0.000 rq_wait=9 interval=49998 p_rq_wait=29 mhz=1700 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 ghz=1.31 cyc=65284 ins=3733
# -> probe=pmu mode=sleep_futex run=2 n=20000 median=4188 p99=2000012 max=3890517 cpu=3420 vcsw=0.950 rq_wait=2626 interval=49998 p_rq_wait=29 mhz=2000 slept=0.950 wakes=0.950 POLL_n=0.000 POLL_us=0.00 C1E_n=1.068 C1E_us=40.77 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 ghz=1.03 cyc=3525 ins=5688
# -> probe=pmu mode=sleep_wait run=2 n=20000 median=4228 p99=2546915 max=3952183 cpu=5557 vcsw=0.947 rq_wait=2705 interval=49998 p_rq_wait=7 mhz=3499 POLL_n=0.000 POLL_us=0.00 C1E_n=0.953 C1E_us=34.26 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 ghz=1.67 cyc=9268 ins=12057
# -> probe=pmu mode=spin run=2 n=20000 median=181 p99=241 max=23304 cpu=49990 vcsw=0.000 rq_wait=3 interval=49998 p_rq_wait=28 mhz=3800 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 ghz=3.67 cyc=183615 ins=1184570
# -> probe=pmu mode=sleep_futex run=3 n=20000 median=4243 p99=2260619 max=3599866 cpu=3608 vcsw=0.936 rq_wait=3367 interval=49998 p_rq_wait=8 mhz=3771 slept=0.936 wakes=0.936 POLL_n=0.000 POLL_us=0.00 C1E_n=0.993 C1E_us=39.04 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 ghz=0.99 cyc=3583 ins=5607
# -> probe=pmu mode=sleep_wait run=3 n=20000 median=4322 p99=1083155 max=3886984 cpu=6230 vcsw=0.971 rq_wait=1541 interval=49998 p_rq_wait=5 mhz=2000 POLL_n=0.001 POLL_us=0.04 C1E_n=1.057 C1E_us=39.29 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 ghz=1.39 cyc=8677 ins=12155
# -> probe=pmu mode=spin run=3 n=20000 median=192 p99=250 max=12919 cpu=49973 vcsw=0.000 rq_wait=1 interval=49998 p_rq_wait=7 mhz=3700 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 ghz=3.64 cyc=181707 ins=1168555
# -> probe=pmu mode=spin_pause run=3 n=20000 median=315 p99=473 max=19202 cpu=49976 vcsw=0.000 rq_wait=2 interval=49998 p_rq_wait=31 mhz=1100 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 ghz=1.33 cyc=66678 ins=3798
# -> probe=pmu mode=sleep_wait run=4 n=20000 median=4268 p99=1738756 max=3826521 cpu=5634 vcsw=0.911 rq_wait=4640 interval=49998 p_rq_wait=27 mhz=1779 POLL_n=0.001 POLL_us=0.03 C1E_n=0.970 C1E_us=36.55 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 ghz=1.45 cyc=8171 ins=11554
# -> probe=pmu mode=spin run=4 n=20000 median=199 p99=259 max=21821 cpu=49984 vcsw=0.000 rq_wait=3 interval=49998 p_rq_wait=4 mhz=3600 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 ghz=3.63 cyc=181222 ins=1168763
# -> probe=pmu mode=spin_pause run=4 n=20000 median=317 p99=459 max=3239 cpu=49980 vcsw=0.000 rq_wait=3 interval=49998 p_rq_wait=28 mhz=1700 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 ghz=1.39 cyc=69419 ins=3968
# -> probe=pmu mode=sleep_futex run=4 n=20000 median=4187 p99=2059892 max=3686231 cpu=3388 vcsw=0.911 rq_wait=4733 interval=49998 p_rq_wait=3 mhz=1838 slept=0.911 wakes=0.911 POLL_n=0.000 POLL_us=0.00 C1E_n=0.948 C1E_us=36.47 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 ghz=1.14 cyc=3863 ins=5727
# -> probe=pmu mode=spin run=5 n=20000 median=183 p99=241 max=21271 cpu=49957 vcsw=0.000 rq_wait=2 interval=49998 p_rq_wait=3 mhz=3699 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 ghz=3.58 cyc=178701 ins=1151162
# -> probe=pmu mode=spin_pause run=5 n=20000 median=331 p99=462 max=534248 cpu=49966 vcsw=0.000 rq_wait=6 interval=49998 p_rq_wait=28 mhz=1000 POLL_n=0.000 POLL_us=0.00 C1E_n=0.000 C1E_us=0.00 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 ghz=1.21 cyc=60563 ins=3556
# -> probe=pmu mode=sleep_futex run=5 n=20000 median=4184 p99=257895 max=3108082 cpu=3527 vcsw=0.984 rq_wait=823 interval=49998 p_rq_wait=28 mhz=2000 slept=0.984 wakes=0.984 POLL_n=0.000 POLL_us=0.00 C1E_n=1.130 C1E_us=43.09 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 ghz=1.01 cyc=3549 ins=5762
# -> probe=pmu mode=sleep_wait run=5 n=20000 median=4300 p99=1440491 max=3956340 cpu=6038 vcsw=0.971 rq_wait=1524 interval=49998 p_rq_wait=27 mhz=1894 POLL_n=0.000 POLL_us=0.00 C1E_n=1.070 C1E_us=38.67 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 ghz=1.42 cyc=8569 ins=12147
# -> probe=rq mode=sleep_futex run=1 n=20000 median=2948 p99=820896 max=3929671 cpu=4568 vcsw=0.982 rq_wait=898 interval=49998 p_rq_wait=4 mhz=1979 slept=0.982 wakes=0.982 POLL_n=0.000 POLL_us=0.00 C1E_n=1.110 C1E_us=42.47 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 rq_med=0 tail_rq_lo=0.95 tail_rq_hi=1.00 tail_p_rq=0.00 tail_deep=0
# -> probe=rq mode=sleep_wait run=1 n=20000 median=2970 p99=1706070 max=3730260 cpu=6824 vcsw=0.950 rq_wait=2504 interval=49998 p_rq_wait=4 mhz=2000 POLL_n=0.000 POLL_us=0.00 C1E_n=1.083 C1E_us=38.37 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 rq_med=0 tail_rq_lo=0.97 tail_rq_hi=1.00 tail_p_rq=0.00 tail_deep=0
# -> probe=rq mode=sleep_wait run=2 n=20000 median=2945 p99=30290 max=3324772 cpu=6914 vcsw=0.990 rq_wait=486 interval=49998 p_rq_wait=48 mhz=1999 POLL_n=0.002 POLL_us=0.08 C1E_n=1.144 C1E_us=40.66 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 rq_med=0 tail_rq_lo=0.90 tail_rq_hi=1.00 tail_p_rq=0.00 tail_deep=0
# -> probe=rq mode=sleep_futex run=2 n=20000 median=2868 p99=2229469 max=3658526 cpu=4300 vcsw=0.941 rq_wait=2941 interval=49998 p_rq_wait=27 mhz=2000 slept=0.941 wakes=0.941 POLL_n=0.000 POLL_us=0.00 C1E_n=1.059 C1E_us=40.17 C6_n=0.001 C6_us=0.02 C10_n=0.001 C10_us=0.03 rq_med=0 tail_rq_lo=0.94 tail_rq_hi=1.00 tail_p_rq=0.00 tail_deep=0
# -> probe=rq mode=sleep_futex run=3 n=20000 median=2869 p99=2361126 max=3899106 cpu=4331 vcsw=0.907 rq_wait=4606 interval=49998 p_rq_wait=31 mhz=1996 slept=0.907 wakes=0.907 POLL_n=0.000 POLL_us=0.00 C1E_n=0.915 C1E_us=36.26 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 rq_med=0 tail_rq_lo=0.97 tail_rq_hi=1.00 tail_p_rq=0.00 tail_deep=0
# -> probe=rq mode=sleep_wait run=3 n=20000 median=2984 p99=1569458 max=3902697 cpu=7024 vcsw=0.927 rq_wait=3661 interval=49998 p_rq_wait=4 mhz=1999 POLL_n=0.000 POLL_us=0.00 C1E_n=0.997 C1E_us=37.18 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 rq_med=0 tail_rq_lo=0.96 tail_rq_hi=1.00 tail_p_rq=0.00 tail_deep=0
# -> probe=rq mode=sleep_wait run=4 n=20000 median=3009 p99=2910539 max=4001093 cpu=6256 vcsw=0.842 rq_wait=7799 interval=49998 p_rq_wait=27 mhz=2194 POLL_n=0.000 POLL_us=0.00 C1E_n=0.877 C1E_us=32.49 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 rq_med=0 tail_rq_lo=0.98 tail_rq_hi=1.00 tail_p_rq=0.00 tail_deep=0
# -> probe=rq mode=sleep_futex run=4 n=20000 median=2926 p99=2439575 max=3961647 cpu=4406 vcsw=0.899 rq_wait=5182 interval=49998 p_rq_wait=3 mhz=1727 slept=0.899 wakes=0.899 POLL_n=0.000 POLL_us=0.00 C1E_n=0.953 C1E_us=37.52 C6_n=0.000 C6_us=0.03 C10_n=0.000 C10_us=0.01 rq_med=0 tail_rq_lo=0.97 tail_rq_hi=1.00 tail_p_rq=0.00 tail_deep=0
# -> probe=rq mode=sleep_futex run=5 n=20000 median=2864 p99=1883141 max=3579523 cpu=4383 vcsw=0.925 rq_wait=3819 interval=49998 p_rq_wait=26 mhz=2000 slept=0.925 wakes=0.925 POLL_n=0.003 POLL_us=0.13 C1E_n=1.022 C1E_us=39.46 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 rq_med=0 tail_rq_lo=0.97 tail_rq_hi=1.00 tail_p_rq=0.00 tail_deep=0
# -> probe=rq mode=sleep_wait run=5 n=20000 median=3080 p99=3042709 max=3933228 cpu=6113 vcsw=0.825 rq_wait=8623 interval=49998 p_rq_wait=19 mhz=3776 POLL_n=0.000 POLL_us=0.01 C1E_n=0.779 C1E_us=29.02 C6_n=0.000 C6_us=0.00 C10_n=0.000 C10_us=0.00 rq_med=0 tail_rq_lo=0.98 tail_rq_hi=1.00 tail_p_rq=0.00 tail_deep=0
# -> loadavg_after=4.76 4.75 4.18
python3 wait_sum.py wait_runs.txt
# -> main:
# -> spin: runs=7 median=199 (181-206) p99=288 (258-330) max=29156 (2336-59486)
# ->    cpu=49992 (49952-50186) vcsw=0.000 (0.000-0.000) rq_wait=3 (2-11) interval=49998 (49998-49998) p_rq_wait=28 (4-36)
# ->    cpu_share=100.0% median_vs_spin=1.00 cpu_vs_spin=1.000 mhz=3600 (3064-3696)
# ->    POLL_n=0.000 (0.000-0.000) POLL_us=0.0 (0.0-0.0) C1E_n=0.000 (0.000-0.000) C1E_us=0.0 (0.0-0.0) C6_n=0.000 (0.000-0.000) C6_us=0.0 (0.0-0.0) C10_n=0.000 (0.000-0.000) C10_us=0.0 (0.0-0.0)
# -> spin_pause: runs=7 median=300 (278-329) p99=445 (376-475) max=52125 (9133-984789)
# ->    cpu=49959 (49921-49980) vcsw=0.000 (0.000-0.000) rq_wait=4 (2-10) interval=49998 (49998-49998) p_rq_wait=26 (2-35)
# ->    cpu_share=99.9% median_vs_spin=1.51 cpu_vs_spin=0.999 mhz=1557 (1000-1700)
# ->    POLL_n=0.000 (0.000-0.000) POLL_us=0.0 (0.0-0.0) C1E_n=0.000 (0.000-0.000) C1E_us=0.0 (0.0-0.0) C6_n=0.000 (0.000-0.000) C6_us=0.0 (0.0-0.0) C10_n=0.000 (0.000-0.000) C10_us=0.0 (0.0-0.0)
# -> sleep_futex: runs=7 median=2932 (2919-3096) p99=2670414 (1430728-3160496) max=3922903 (3795567-3968996)
# ->    cpu=2115 (2023-2454) vcsw=0.913 (0.833-0.940) rq_wait=4426 (3204-8713) interval=49998 (49998-49998) p_rq_wait=22 (2-27)
# ->    cpu_share=4.2% median_vs_spin=14.73 cpu_vs_spin=0.042 mhz=1955 (1705-3499) slept=0.913 (0.833-0.940) wakes=0.913 (0.833-0.940)
# ->    POLL_n=0.000 (0.000-0.027) POLL_us=0.0 (0.0-1.2) C1E_n=0.863 (0.829-1.023) C1E_us=35.3 (33.5-41.5) C6_n=0.001 (0.000-0.001) C6_us=0.0 (0.0-0.0) C10_n=0.002 (0.000-0.006) C10_us=0.1 (0.0-0.1)
# -> sleep_wait: runs=7 median=2972 (2899-3092) p99=1843045 (1319607-2808965) max=3945145 (3655066-3963089)
# ->    cpu=4517 (4220-4652) vcsw=0.932 (0.871-0.957) rq_wait=3627 (2257-6791) interval=49998 (49998-49998) p_rq_wait=4 (3-29)
# ->    cpu_share=9.0% median_vs_spin=14.93 cpu_vs_spin=0.090 mhz=1980 (1884-2100)
# ->    POLL_n=0.001 (0.000-0.004) POLL_us=0.0 (0.0-0.1) C1E_n=1.047 (0.873-1.070) C1E_us=38.9 (33.7-40.7) C6_n=0.000 (0.000-0.000) C6_us=0.0 (0.0-0.0) C10_n=0.000 (0.000-0.001) C10_us=0.0 (0.0-0.0)
# -> pause: runs=7 ns=168 (120-214) mhz=1600 (462-1700) cycles=167 (167-167) instructions=5.86 (5.20-6.25) ghz=0.99 (0.78-1.39)
# -> pmu:
# -> spin: runs=5 median=192 (181-199) ghz=3.64 (3.58-3.67) cyc=181707 (178701-183615) ins=1168763 (1151162-1184570)
# -> spin_pause: runs=5 median=317 (315-331) ghz=1.32 (1.21-1.39) cyc=66171 (60563-69419) ins=3798 (3556-4005) iterations=422 (395-445) ns_per_iteration=118 (112-126) cycles_per_iteration=157 (149-158)
# -> sleep_futex: runs=5 median=4188 (4184-4243) ghz=1.01 (0.99-1.14) cyc=3583 (3525-3863) ins=5727 (5607-5911)
# -> sleep_wait: runs=5 median=4268 (4228-4322) ghz=1.45 (1.39-1.67) cyc=8569 (8171-9268) ins=12057 (11554-12155)
# -> spin_pause_split: extra_median=101 half_iteration=59 rest=42
# -> rq:
# -> sleep_futex: runs=5 median=2869 (2864-2948) p99=2229469 (820896-2439575) rq_med=0 (0-0) tail_rq_lo=0.97 (0.94-0.97) tail_rq_hi=1.00 (1.00-1.00) tail_p_rq=0.00 (0.00-0.00) tail_deep=0 (0-0)
# -> sleep_wait: runs=5 median=2984 (2945-3080) p99=1706070 (30290-3042709) rq_med=0 (0-0) tail_rq_lo=0.97 (0.90-0.98) tail_rq_hi=1.00 (1.00-1.00) tail_p_rq=0.00 (0.00-0.00) tail_deep=0 (0-0)
```

</details>

Bảng dưới lấy trung vị của 7 lần chạy, min-max trong ngoặc:

<div align="center">

| Cách chờ | Trung vị (ns) | p99 (ns) | CPU mỗi phần tử (ns) | `cpu_share` | `vcsw` mỗi phần tử | `C1E_n` |
|:---|---:|---:|---:|---:|---:|---:|
| `spin` | 199 (181-206) | 288 (258-330) | 49992 (49952-50186) | 100.0% | 0.000 | 0.000 |
| `spin_pause` | 300 (278-329) | 445 (376-475) | 49959 (49921-49980) | 99.9% | 0.000 | 0.000 |
| `sleep_futex` | 2932 (2919-3096) | 2670414 (1430728-3160496) | 2115 (2023-2454) | 4.2% | 0.913 (0.833-0.940) | 0.863 (0.829-1.023) |
| `sleep_wait` | 2972 (2899-3092) | 1843045 (1319607-2808965) | 4517 (4220-4652) | 9.0% | 0.932 (0.871-0.957) | 1.047 (0.873-1.070) |

</div>

- **Spin giữ CPU suốt thời gian chờ.** Consumer `spin` tốn 49992 ns CPU cho mỗi phần tử, tức trọn khoảng 50 µs giữa hai phần tử. CPU 4 không vào trạng thái nghỉ nào. Đổi lại, độ trễ thấp nhất: trung vị 199 ns. Đồng hồ của consumer khi spin là 3.64 GHz, đếm bằng PMU.
- **`pause` không làm thread rời CPU.** `spin_pause` tốn 49959 ns CPU mỗi phần tử, ngang `spin`. Trung vị độ trễ tăng lên 300 ns, 1.51 lần `spin`, và đồng hồ của consumer chỉ còn 1.32 GHz. Theo PMU, một vòng chờ, gồm lệnh `pause` và 8 lệnh khác, tốn ít nhất 118 ns và 157 chu kỳ. Trong 101 ns chênh lệch giữa hai trung vị, 59 ns là nửa vòng chờ. Phần tử đến lúc consumer đang ở giữa một vòng, nên trung bình chờ nửa vòng tới lần kiểm kế tiếp. 42 ns còn lại khớp với việc phần còn lại của đường đi chạy ở 1.32 GHz thay vì 3.64 GHz, nhưng lab không đo riêng phần này. Trung vị của từng lần chạy dao động 278-329 ns, nên phép tách này chỉ là ước lượng.
- **Ngủ trả CPU, nhưng mỗi lần dậy tốn vài µs.** `sleep_futex` tốn 2115 ns CPU mỗi phần tử, 4.2% khoảng chờ, và ngủ 0.913 lần mỗi phần tử. Trung vị độ trễ lên 2932 ns. CPU 4 vào C1E 0.863 lần mỗi phần tử và ở đó 35.3 µs mỗi phần tử, còn C6 và C10 hiếm: 0.001 và 0.002 lần mỗi phần tử. Output in bảng trạng thái nghỉ của CPU 4: C1E thoát mất 1 µs, C6 140 µs và C10 310 µs. Đó là con số driver `intel_idle` khai cho CPU này ([`intel_idle.c`, dòng 921-948](https://github.com/torvalds/linux/blob/v6.8/drivers/idle/intel_idle.c#L921-L948), chọn ở [dòng 1532](https://github.com/torvalds/linux/blob/v6.8/drivers/idle/intel_idle.c#L1532)), không phải số lab đo ở từng lần thoát. Trong thời gian chạy, thread consumer chỉ đạt trung bình 1.01 GHz, đếm bằng PMU, so với 3.64 GHz khi spin.
- **`wait()` của libstdc++ spin trước khi ngủ.** `sleep_wait` tốn 4517 ns CPU mỗi phần tử, 9.0% khoảng chờ. Trước khi gọi `FUTEX_WAIT`, nó kiểm giá trị 16 lần, 12 lần đầu kèm `pause`, 4 lần sau kèm `sched_yield()` ([`atomic_wait.h`, dòng 145-178](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/atomic_wait.h#L145-L178)). Khoảng chờ 50 µs dài hơn nhiều so với 16 lần kiểm đó, nên consumer vẫn ngủ 0.932 lần mỗi phần tử.

Lab không tách 2932 ns của `sleep_futex` ra từng bước. Đường đi gồm system call `FUTEX_WAKE` của producer, kernel đánh thức consumer, CPU 4 thoát C1E, và consumer quay lại từ `FUTEX_WAIT`. Phần đo được là: phần tử ở trung vị không phải chờ CPU (`rq_med` 0), CPU 4 vào C1E 0.863 lần mỗi phần tử, và thread consumer chạy ở khoảng 1 GHz. Ở lần đo `pmu`, kernel còn phải lưu và khôi phục bộ đếm của thread ở mỗi lần chuyển ngữ cảnh, và trung vị lên 4188 ns. Vì vậy lab chỉ dùng lần đo đó cho đồng hồ, chu kỳ và số lệnh.

Đuôi độ trễ của hai cách ngủ là thời gian chờ CPU. p99 của `sleep_futex` là 2670414 ns (1430728-3160496), tức hơn 1 ms. Lần đo `rq` xét 1% phần tử chậm nhất. Ở các phần tử đó, thời gian consumer đã sẵn sàng chạy nhưng phải chờ CPU 4 chiếm từ 0.97 (cận dưới) tới 1.00 (cận trên) tổng độ trễ, ở cả hai cách ngủ. Thời gian producer chờ CPU không góp gì đo được vào đuôi (`tail_p_rq` 0.00), và CPU 4 không vào C6 hay C10 ở phần tử nào trong số đó (`tail_deep` 0). Lab không ghi thread nào giữ CPU 4 lúc đó. Đuôi vì vậy phụ thuộc vào những gì khác chạy trên CPU 4. Lab chạy khi tải một phút của máy là 4.90 trước và 4.76 sau, và p99 của cả 7 lần chạy chính của hai cách ngủ đều trên 1 ms.

Vòng `pause` riêng trên CPU 2 tốn 167 chu kỳ mỗi vòng ở cả 7 lần chạy, đếm bằng PMU. Thời gian mỗi vòng thì dao động, 168 ns (120-214), vì đồng hồ của chính vòng lặp là 0.99 GHz (0.78-1.39). Tần số đọc ngay sau vòng lặp, 1600 MHz, không khớp với đồng hồ đó, nên không dùng được để đổi ns sang chu kỳ. SDM của Intel chỉ ghi "The delay is finite and can be zero for some processors" (Vol. 2B, mục PAUSE). Sách tối ưu của Intel ghi độ trễ khoảng 10 chu kỳ ở các thế hệ trước và tới 140 chu kỳ ở vi kiến trúc Skylake Client (mục 2.7.4). CPU đo không phải Skylake Client, nên con số 140 không áp vào nó.

Chọn cách chờ theo độ dài khoảng chờ. Sách tối ưu của Intel viết rằng vòng chờ ngắn, "between tens and a few hundreds of cycles", thì nên chờ mà giữ CPU. Vòng chờ "thousands of cycles or more" thì nên nhường cho hệ điều hành, như futex trên Linux (mục 2.7.4). Ở lab với khoảng chờ 50 µs, ngủ đổi trung vị 199 ns lấy 2932 ns, và đổi 49992 ns CPU mỗi phần tử lấy 2115 ns. Cách lai là spin một lúc rồi mới ngủ, như `wait()` của libstdc++.

## 8. Mojo data pipe trong Chromium

**Bài toán.** Network service của Chromium chạy trong một process riêng, network process. Nó tải body của một HTTP response, và renderer cần đọc body đó như một dòng byte. Renderer chạy trong sandbox và phải được coi là có thể đã bị chiếm quyền ([shared_memory.md mục 7.1](../../../../process/ipc/shared_memory/shared_memory.md)). Interface `URLLoaderClient` đưa body cho renderer dưới dạng đầu consumer của một data pipe: `OnReceiveResponse(URLResponseHead head, handle<data_pipe_consumer>? body, ...)` ([`url_loader.mojom`, dòng 72-74](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/services/network/public/mojom/url_loader.mojom#72)). Network process tạo pipe với `capacity_num_bytes = GetDataPipeDefaultAllocationSize(DataPipeAllocationSize::kLargerSizeIfPossible)` ([`url_loader.cc`, dòng 1215-1224](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/services/network/url_loader.cc#1215)). Hàm đó trả `2 * 1024 * 1024` byte, tức 2 MiB, trừ trên ChromeOS và bản build 32 bit, nơi nó trả 512 KiB ([`loading_params.cc`, dòng 15-48](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/services/network/public/cpp/loading_params.cc#15)). Mỗi pipe có đúng một đầu ghi và một đầu đọc, nên đây là một ring SPSC giữa hai process. Khác với hai thread của một chương trình, mỗi đầu phải coi những gì đầu kia gửi tới là dữ liệu chưa kiểm ([shared_memory.md mục 6.2](../../../../process/ipc/shared_memory/shared_memory.md)).

**Cách làm.** Mojo là "a collection of runtime libraries providing a platform-agnostic abstraction of common IPC primitives", và data pipe là một trong các primitive đó ([`mojo/README.md`, dòng 25-28](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/README.md#25) và [dòng 68-69](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/README.md#68)). Ở bản này, data pipe được xây trên ipcz, "a fully cross-platform library for interprocess communication (IPC)" ([`third_party/ipcz/README.md`, dòng 4](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/ipcz/README.md#4)). Nó dùng hai khái niệm của ipcz:

- **Portal** là một đầu nhận gửi tin (messaging endpoint). Portal được tạo theo cặp, và "whatever goes into one portal comes out the other (its "peer")" ([`ipcz.h`, dòng 21-23](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/ipcz/include/ipcz/ipcz.h#21)). Thứ đặt vào một portal được lấy ra ở portal kia "in the same order" ([dòng 984-987](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/ipcz/include/ipcz/ipcz.h#984)).
- **Parcel** là "the unit of communication between portals". Một parcel chứa dữ liệu của ứng dụng, và có thể chứa cả handle ([`ipcz.h`, dòng 27-28](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/ipcz/include/ipcz/ipcz.h#27)).

`DataPipe` là một đầu của pipe, "wrapping a shared memory ring buffer and using ipcz portals to communicate read and write quantities end-to-end" ([`data_pipe.h`, dòng 30-32](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.h#30)). Cụ thể:

- **Bộ nhớ chung chỉ chứa byte.** `CreatePair()` mở một cặp portal và tạo một vùng shared memory `byte_capacity` byte. Nó gọi `Duplicate()` để có region cho đầu thứ hai, rồi map vùng đó cho từng đầu ([`data_pipe.cc`, dòng 145-188](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.cc#145)). Trong vùng không có chỉ số nào.
- **Vùng nhớ rộng đúng cỡ người gọi xin.** `MojoCreateDataPipeIpcz()` chép `capacity_num_bytes` của người gọi vào `byte_capacity`, và giá trị 0 giữ mặc định 64 KiB ([`core_ipcz.cc`, dòng 395-403](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/core_ipcz.cc#395)). `CreatePair()` tạo region đúng `byte_capacity` byte ([`data_pipe.cc`, dòng 155-156](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.cc#155)). Với body của response, vùng nhớ vì vậy là 2 MiB, hay 512 KiB trên ChromeOS và bản build 32 bit. Comment của `byte_capacity` gọi nó là "a best-effort limit" cho số byte chưa đọc ([`data_pipe.h`, dòng 55-57](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.h#55)), nhưng region thì có đúng cỡ đó.
- **Mỗi đầu giữ chỉ số riêng.** Mỗi đầu có một `RingBuffer data_` riêng, theo comment là "this data pipe endpoint's local cache of the buffer state" ([`data_pipe.h`, dòng 188-191](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.h#188)). Trạng thái của nó là `data_range_`, một `Range` gồm `offset` và `size` ([`ring_buffer.h`, dòng 169-175](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/ring_buffer.h#169) và [dòng 197-198](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/ring_buffer.h#197)). Lớp này "is not thread-safe and it makes no effort to synchronize access to the underlying buffer" ([dòng 23-25](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/ring_buffer.h#23)). Nhờ trường `size`, ring phân biệt được đầy với rỗng mà không chừa ô trống nào.
- **`lock_` chỉ khóa giữa các thread của một process.** `portal_`, `buffer_` và `data_` được khai báo `GUARDED_BY(lock_)` ([`data_pipe.h`, dòng 186-191](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.h#186)), với `lock_` là một `base::Lock` ([dòng 180](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.h#180)). Comment của `portal_` ghi rằng đối tượng "needs to maintain thread-safe access" ([dòng 182-185](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.h#182)). Lock này tuần tự hóa các thread của cùng một process khi chúng dùng chung một đầu. Nó không đồng bộ hai đầu với nhau: mỗi đầu có `lock_` riêng trong process của mình, và tiến độ của đầu kia chỉ đến qua số đếm.
- **Tiến độ đi qua portal dưới dạng số đếm 32 bit.** Ghi xong thì producer gửi số byte vừa ghi, đọc xong thì consumer gửi số byte vừa đọc. Mỗi số đếm đi trong một parcel riêng. Số 0 không được gửi, để "endpoints can reliably infer new (non-zero) data or capacity by the mere presence of one or more unread parcels" ([`data_pipe.cc`, dòng 47-62](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.cc#47)).
- **Mỗi thao tác nhận số đếm trước khi đụng tới ring.** `WriteData()` và `ReadData()` gọi `FlushUpdatesFromPeer()` trước khi đọc ghi `data_`. Hàm này cộng mọi số đếm đang chờ thành một số ([`DrainPeerUpdates()`, dòng 64-115](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.cc#64)). Sau đó producer gọi `data_.DiscardAll(n)` ("The consumer has consumed these bytes."), consumer gọi `data_.ExtendDataRange(n)` ("The producer has produced these bytes.") ([dòng 629-662](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.cc#629)).
- **Số đếm quá lớn bị từ chối.** `ExtendDataRange(n)` từ chối `n` lớn hơn chỗ trống, `DiscardAll(n)` từ chối `n` lớn hơn số byte đang có ([`ring_buffer.cc`, dòng 93-113](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/ring_buffer.cc#93)). Một số đếm sai từ process kia không đẩy được `data_range_` ra ngoài vùng nhớ.
- **Một đầu chuyển sang process khác cũng bị kiểm.** Đầu consumer được tạo trong network process, rồi mới được gửi sang renderer qua `OnReceiveResponse`. Ở process nhận, `DataPipe::Deserialize()` dựng lại đầu đó từ message. Nó kiểm cỡ header, loại đầu, region shared memory, cỡ phần tử (khác 0 và chia hết cỡ region), rồi map region ([`data_pipe.cc`, dòng 522-565](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.cc#522)). Dung lượng lấy từ cỡ của region nhận được, không lấy từ header ([dòng 545](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.cc#545) và [dòng 559](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.cc#559)). Cuối cùng `DeserializeRingBuffer()` lấy `lock_` rồi gọi `RingBuffer::Deserialize()` ([dòng 664-670](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.cc#664)). Hàm này từ chối `offset >= capacity` hay `size > capacity` ([`ring_buffer.cc`, dòng 120-129](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/ring_buffer.cc#120)). `DeserializeRingBuffer()` còn đòi `size` chia hết cho cỡ phần tử ([`data_pipe.cc`, dòng 666](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.cc#666)).
- **Ghi thẳng vào ring.** `BeginWriteData()` đưa cho người gọi một `DirectWriter` ([`data_pipe.cc`, dòng 268-289](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.cc#268)), lớp "exposes the first contiguous span of available capacity" ([`ring_buffer.h`, dòng 28-29](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/ring_buffer.h#28)). Chỗ trống vắt qua cuối vùng nhớ thì chỉ đoạn đầu được đưa ra.
- **Tín hiệu cho bên chờ dựa trên số đếm chưa đọc.** Người dùng pipe biết lúc nào đọc hay ghi được nhờ tín hiệu (signal) của handle. `GetSignals()` trả về "Mojo signals to reflect the effective state of this DataPipe and its control portal" ([`data_pipe.h`, dòng 161-165](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.h#161)). Đầu consumer bật readable, tức đọc được, khi portal có số đếm chưa đọc hay ring còn dữ liệu ([`data_pipe.cc`, dòng 595-608](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.cc#595)). Đầu producer bật writable, tức ghi được, khi ring còn chỗ trống hay portal có số đếm chưa đọc ([dòng 618-625](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.cc#618)).

Hình dưới vẽ hai đầu của pipe. Mỗi đầu giữ một `data_range_` riêng, và hai đầu nối với nhau bằng hai luồng số đếm, mỗi chiều một luồng:

<p align="center">
  <img src="images/data_pipe.svg" alt="Network process là producer, renderer là consumer. Hai bên chung một vùng shared memory 2 MiB chỉ chứa byte. Mỗi bên giữ data_range_ riêng. Số byte vừa ghi đi từ producer sang consumer qua portal, số byte vừa đọc đi theo chiều ngược lại">
</p>

Đây là ý bản sao chỉ số của mục 4 đi tới cùng. Trong ring SPSC thường, bản sao chỉ là lớp đệm trước chỉ số thật nằm trong bộ nhớ chung. Trong data pipe, bộ nhớ chung không có chỉ số thật nào. `data_range_` của mỗi đầu là bản sao của cả hai chỉ số, và việc đọc lại chỉ số được thay bằng việc nhận số đếm. Process kia đưa vào trạng thái của đầu này qua hai đường: các số đếm, và trạng thái gửi kèm khi một đầu được chuyển sang process khác. Cả hai đường đều qua phép kiểm ở trên.

Producer chép byte xong mới gửi số đếm, consumer nhận số đếm xong mới đọc byte. Thứ tự đó chỉ đủ nếu kênh số đếm đóng vai cặp release và acquire của mục 3.1. Consumer đã thấy số đếm thì phải thấy cả các byte ghi trước nó. Bản `counts` của chương trình đo ở cuối mục này gửi số đếm qua socketpair `AF_UNIX`, `SOCK_SEQPACKET`. Trên Linux v6.8, kênh đó có cặp ấy nhờ lock của hàng đợi nhận:

- **Gửi.** `send` đi vào `unix_seqpacket_sendmsg()`, hàm chuyển tiếp tới `unix_dgram_sendmsg()` ([`af_unix.c`, dòng 2307-2324](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2307-L2324)). Hàm này chép số đếm vào một `sk_buff` mới ([dòng 1972](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1972)), rồi gắn nó vào hàng đợi nhận của socket bên kia bằng `skb_queue_tail()` ([dòng 2097](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2097)). `skb_queue_tail()` gắn `sk_buff` giữa `spin_lock_irqsave()` và `spin_unlock_irqrestore()` trên lock của hàng đợi ([`skbuff.c`, dòng 3859-3866](https://github.com/torvalds/linux/blob/v6.8/net/core/skbuff.c#L3859-L3866)).
- **Nhận.** `recv` đi qua `unix_seqpacket_recvmsg()` và `unix_dgram_recvmsg()` ([`af_unix.c`, dòng 2326-2335](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2326-L2335) và [dòng 2459-2471](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2459-L2471)) tới `__unix_dgram_recvmsg()`. Hàm đó gọi `__skb_try_recv_datagram()` ([dòng 2364-2369](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2364-L2369)), và hàm này lấy `sk_buff` đầu hàng đợi dưới cùng lock ([`datagram.c`, dòng 263-266](https://github.com/torvalds/linux/blob/v6.8/net/core/datagram.c#L263-L266)). Số đếm được chép ra cho người gọi sau đó ([`af_unix.c`, dòng 2412](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2412)).

`memory-barriers.txt` xếp lock vào loại ACQUIRE và unlock vào loại RELEASE ([dòng 475-481](https://github.com/torvalds/linux/blob/v6.8/Documentation/memory-barriers.txt#L475-L481) và [dòng 490-496](https://github.com/torvalds/linux/blob/v6.8/Documentation/memory-barriers.txt#L490-L496)). Các thao tác bộ nhớ đứng trước một RELEASE xong trước nó, và các thao tác đứng sau một ACQUIRE xong sau nó ([dòng 2007-2024](https://github.com/torvalds/linux/blob/v6.8/Documentation/memory-barriers.txt#L2007-L2024)). Consumer chỉ lấy được `sk_buff` sau khi producer đã unlock hàng đợi. Lần `memcpy` vào ring của producer nằm trước lần unlock đó, còn lần đọc ring của consumer nằm sau lần lock khi nhận. Vì vậy consumer thấy đủ byte. Với portal của ipcz, note này giả định một thứ tự tương tự mà không lần theo code. Phần đó thuộc về note về Mojo, sẽ viết ở `multithread/process/ipc/mojo/`.

Chương trình dưới đây mô hình hóa `RingBuffer` với tên snake_case theo tên của Chromium (`ring_view`, `data_range`, `extend_data_range`, `discard_all`, `direct_writer`). Nó chạy một đầu producer và một đầu consumer trên ring 16 byte trong một thread. Mỗi chiều có một hàng đợi số đếm, đóng vai portal của ipcz. Đây là mô hình của thiết kế, không phải code của Chromium. Sau mỗi bước, chương trình in `data_range` của hai đầu dưới dạng `{offset, size}`, và các byte mỗi đầu coi là dữ liệu (`x`). Nó in thêm các số đếm đang chờ và 16 byte thật trong bộ nhớ.

<details>
<summary>Code (pipe_ring.hpp)</summary>

```cpp
// A model of the ring buffer of Chromium's Mojo data pipe (RingBuffer in
// mojo/core/ipcz_driver/ring_buffer.h and ring_buffer.cc, tag
// 155.0.8059.39), not Chromium code. Each endpoint keeps its own ring_view
// of one shared buffer. data_range {offset, size} is that endpoint's private
// idea of which bytes hold data: for the producer, the bytes it wrote that
// the consumer has not released yet; for the consumer, the bytes it was told
// about and has not read yet. No index is shared between the endpoints, only
// the bytes. Each side learns the other's progress from counts:
// extend_data_range(n) on the consumer, discard_all(n) on the producer.
// No locking, no atomics. Used by pipe_trace.cpp and pipe_speed.cpp.
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

struct span {
    uint8_t *data;
    size_t size;
};

// The bytes of a range: one span, or two when the range wraps past the end.
struct split_bytes {
    span first;
    span second;
};

// How many bytes one write or read copied into or out of each span.
struct chunks {
    size_t first = 0;
    size_t second = 0;
    size_t size() const { return first + second; }
};

class ring_view {
public:
    struct range {
        size_t offset = 0;
        size_t size = 0;
    };

    ring_view(uint8_t *mem, size_t cap) : mem_(mem), cap_(cap) {}

    size_t capacity() const { return cap_; }
    size_t data_size() const { return data_range_.size; }
    size_t available_capacity() const { return cap_ - data_range_.size; }
    range data_range() const { return data_range_; }

    // Like RingBuffer::Write: copies into the free range (the complement of
    // data_range), in two chunks when it wraps, then extends data_range.
    chunks write(const uint8_t *src, size_t n) {
        split_bytes b = map_range(complement_range(data_range_));
        chunks c;
        c.first = std::min(n, b.first.size);
        c.second = std::min(n - c.first, b.second.size);
        std::memcpy(b.first.data, src, c.first);
        std::memcpy(b.second.data, src + c.first, c.second);
        extend_data_range(c.size());
        return c;
    }

    // Like RingBuffer::Read: copies from data_range, in two chunks when it
    // wraps, then discards what it copied.
    chunks read(uint8_t *dst, size_t n) {
        split_bytes b = map_range(data_range_);
        chunks c;
        c.first = std::min(n, b.first.size);
        c.second = std::min(n - c.first, b.second.size);
        std::memcpy(dst, b.first.data, c.first);
        std::memcpy(dst + c.first, b.second.data, c.second);
        discard_all(c.size());
        return c;
    }

    // Like RingBuffer::DiscardAll: refuses n larger than the data.
    bool discard_all(size_t n) {
        if (n > data_size()) return false;
        data_range_ = {(data_range_.offset + n) % cap_, data_range_.size - n};
        return true;
    }

    // Like RingBuffer::ExtendDataRange: refuses n larger than the free space.
    bool extend_data_range(size_t n) {
        if (n > available_capacity()) return false;
        data_range_.size += n;
        return true;
    }

    // Like GetAvailableCapacityView: the first contiguous span of free bytes.
    span available_capacity_view() const {
        return map_range(complement_range(data_range_)).first;
    }

private:
    split_bytes map_range(range r) const {
        size_t first = std::min(r.size, cap_ - r.offset);
        return {{mem_ + r.offset, first}, {mem_, r.size - first}};
    }

    range complement_range(range r) const {
        size_t end = r.offset + r.size;
        return {end >= cap_ ? end - cap_ : end, cap_ - r.size};
    }

    uint8_t *const mem_;
    const size_t cap_;
    range data_range_;
};

// Like RingBuffer::DirectWriter (the two-phase write of BeginWriteData): the
// caller fills bytes() in place, then commit(n) makes its first n bytes data.
class direct_writer {
public:
    explicit direct_writer(ring_view &r) : r_(r), bytes_(r.available_capacity_view()) {}

    span bytes() const { return bytes_; }

    bool commit(size_t n) { return n <= bytes_.size && r_.extend_data_range(n); }

private:
    ring_view &r_;
    const span bytes_;
};
```

</details>

<details>
<summary>Code (pipe_trace.cpp)</summary>

```cpp
// Part 1 of a model of Chromium's Mojo data pipe (DataPipe in
// mojo/core/ipcz_driver/data_pipe.cc, tag 155.0.8059.39), not Chromium
// code. A producer and a consumer, each with its own ring_view of
// pipe_ring.hpp over one 16-byte buffer, run one after the other in a single
// thread. The counts each side sends wait in one queue per direction, the
// model of the ipcz portal. After every step the trace prints both views as
// {offset, size} and as a picture in the style of the ring_buffer.h comment
// (x = a byte the view counts as data), the memory, and the queued counts.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra pipe_trace.cpp -o pipe_trace && ./pipe_trace
#include <cstdio>
#include <cstring>
#include <deque>
#include <string>

#include "pipe_ring.hpp"

const size_t cap = 16;
uint8_t mem[cap];
std::deque<uint32_t> to_consumer, to_producer;

struct endpoint {
    bool is_producer;
    ring_view data;
    std::deque<uint32_t> &in;
    std::deque<uint32_t> &out;
};

endpoint prod{true, ring_view(mem, cap), to_producer, to_consumer};
endpoint cons{false, ring_view(mem, cap), to_consumer, to_producer};
bool inside = true;

// Like SendPeerUpdate: no count for 0 bytes.
void send_peer_update(endpoint &e, size_t n) {
    if (n == 0) return;
    e.out.push_back(static_cast<uint32_t>(n));
}

// Like DrainPeerUpdates and FlushUpdatesFromPeer: sums every queued count
// and applies the sum once. Chromium ignores the bool; the trace prints it.
std::string flush_updates_from_peer(endpoint &e) {
    size_t sum = 0;
    for (; !e.in.empty(); e.in.pop_front()) sum += e.in.front();
    if (sum == 0) return "flush nothing";
    bool ok = e.is_producer ? e.data.discard_all(sum) : e.data.extend_data_range(sum);
    return "flush " + std::to_string(sum) + (e.is_producer ? " discard_all " : " extend_data_range ") +
           (ok ? "true" : "false");
}

std::string picture(const ring_view &v) {
    std::string s(cap, '.');
    ring_view::range r = v.data_range();
    for (size_t i = 0; i < r.size; ++i) s[(r.offset + i) % cap] = 'x';
    return "[" + s + "]";
}

std::string queue(const std::deque<uint32_t> &q) {
    std::string s;
    for (uint32_t v : q) s += (s.empty() ? "" : ",") + std::to_string(v);
    return "[" + s + "]";
}

void show(int step, const std::string &what) {
    std::printf("%2d %s\n", step, what.c_str());
    for (const endpoint *e : {&prod, &cons}) {
        ring_view::range r = e->data.data_range();
        inside = inside && r.offset < cap && r.size <= cap;
        std::printf("   %s {%2zu,%2zu} %s %s %s\n", e->is_producer ? "producer" : "consumer",
                    r.offset, r.size, picture(e->data).c_str(),
                    e->is_producer ? "to_consumer" : "to_producer", queue(e->out).c_str());
    }
    std::printf("   memory            [%.*s]\n", static_cast<int>(cap), mem);
}

// Like WriteData: flush, write, one count for what was written.
std::string write_data(const char *src) {
    std::string f = flush_updates_from_peer(prod);
    chunks c = prod.data.write(reinterpret_cast<const uint8_t *>(src), std::strlen(src));
    send_peer_update(prod, c.size());
    return "producer WriteData \"" + std::string(src) + "\": " + f + ", chunks " +
           std::to_string(c.first) + "+" + std::to_string(c.second);
}

// Like ReadData: flush, read up to n bytes, one count for what was read.
std::string read_data(size_t n) {
    std::string f = flush_updates_from_peer(cons);
    uint8_t dst[cap];
    chunks c = cons.data.read(dst, n);
    send_peer_update(cons, c.size());
    return "consumer ReadData " + std::to_string(n) + ": " + f + ", chunks " +
           std::to_string(c.first) + "+" + std::to_string(c.second) + " \"" +
           std::string(reinterpret_cast<char *>(dst), c.size()) + "\"";
}

int main() {
    std::memset(mem, '_', cap);
    show(0, "start");
    show(1, write_data("ABCDEFGHIJKLM"));
    show(2, read_data(16));
    show(3, write_data("NOPQRSTU"));
    show(4, read_data(16));
    show(5, write_data("VWXYZa"));

    // Like BeginWriteData and EndWriteData: fill the span in place, commit.
    std::string f = flush_updates_from_peer(prod);
    size_t avail = prod.data.available_capacity();
    direct_writer w(prod.data);
    span s = w.bytes();
    std::memcpy(s.data, "bcdef", s.size);
    bool ok = w.commit(s.size);
    if (ok) send_peer_update(prod, s.size);
    show(6, "producer direct_writer: " + f + ", available_capacity " + std::to_string(avail) +
                ", bytes() at offset " + std::to_string(s.data - mem) + " size " +
                std::to_string(s.size) + ", commit " + (ok ? "true" : "false"));

    show(7, read_data(0));
    show(8, write_data(""));

    to_consumer.push_back(100);
    show(9, "a bad producer queues 100; consumer " + flush_updates_from_peer(cons));
    to_producer.push_back(20);
    show(10, "a bad consumer queues 20; producer " + flush_updates_from_peer(prod));

    show(11, read_data(16));
    show(12, "producer " + flush_updates_from_peer(prod));
    std::printf("every view stayed inside the buffer: %s\n", inside ? "yes" : "no");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra pipe_trace.cpp -o pipe_trace && ./pipe_trace
# ->  0 start
# ->    producer { 0, 0} [................] to_consumer []
# ->    consumer { 0, 0} [................] to_producer []
# ->    memory            [________________]
# ->  1 producer WriteData "ABCDEFGHIJKLM": flush nothing, chunks 13+0
# ->    producer { 0,13} [xxxxxxxxxxxxx...] to_consumer [13]
# ->    consumer { 0, 0} [................] to_producer []
# ->    memory            [ABCDEFGHIJKLM___]
# ->  2 consumer ReadData 16: flush 13 extend_data_range true, chunks 13+0 "ABCDEFGHIJKLM"
# ->    producer { 0,13} [xxxxxxxxxxxxx...] to_consumer []
# ->    consumer {13, 0} [................] to_producer [13]
# ->    memory            [ABCDEFGHIJKLM___]
# ->  3 producer WriteData "NOPQRSTU": flush 13 discard_all true, chunks 3+5
# ->    producer {13, 8} [xxxxx........xxx] to_consumer [8]
# ->    consumer {13, 0} [................] to_producer []
# ->    memory            [QRSTUFGHIJKLMNOP]
# ->  4 consumer ReadData 16: flush 8 extend_data_range true, chunks 3+5 "NOPQRSTU"
# ->    producer {13, 8} [xxxxx........xxx] to_consumer []
# ->    consumer { 5, 0} [................] to_producer [8]
# ->    memory            [QRSTUFGHIJKLMNOP]
# ->  5 producer WriteData "VWXYZa": flush 8 discard_all true, chunks 6+0
# ->    producer { 5, 6} [.....xxxxxx.....] to_consumer [6]
# ->    consumer { 5, 0} [................] to_producer []
# ->    memory            [QRSTUVWXYZaLMNOP]
# ->  6 producer direct_writer: flush nothing, available_capacity 10, bytes() at offset 11 size 5, commit true
# ->    producer { 5,11} [.....xxxxxxxxxxx] to_consumer [6,5]
# ->    consumer { 5, 0} [................] to_producer []
# ->    memory            [QRSTUVWXYZabcdef]
# ->  7 consumer ReadData 0: flush 11 extend_data_range true, chunks 0+0 ""
# ->    producer { 5,11} [.....xxxxxxxxxxx] to_consumer []
# ->    consumer { 5,11} [.....xxxxxxxxxxx] to_producer []
# ->    memory            [QRSTUVWXYZabcdef]
# ->  8 producer WriteData "": flush nothing, chunks 0+0
# ->    producer { 5,11} [.....xxxxxxxxxxx] to_consumer []
# ->    consumer { 5,11} [.....xxxxxxxxxxx] to_producer []
# ->    memory            [QRSTUVWXYZabcdef]
# ->  9 a bad producer queues 100; consumer flush 100 extend_data_range false
# ->    producer { 5,11} [.....xxxxxxxxxxx] to_consumer []
# ->    consumer { 5,11} [.....xxxxxxxxxxx] to_producer []
# ->    memory            [QRSTUVWXYZabcdef]
# -> 10 a bad consumer queues 20; producer flush 20 discard_all false
# ->    producer { 5,11} [.....xxxxxxxxxxx] to_consumer []
# ->    consumer { 5,11} [.....xxxxxxxxxxx] to_producer []
# ->    memory            [QRSTUVWXYZabcdef]
# -> 11 consumer ReadData 16: flush nothing, chunks 11+0 "VWXYZabcdef"
# ->    producer { 5,11} [.....xxxxxxxxxxx] to_consumer []
# ->    consumer { 0, 0} [................] to_producer [11]
# ->    memory            [QRSTUVWXYZabcdef]
# -> 12 producer flush 11 discard_all true
# ->    producer { 0, 0} [................] to_consumer []
# ->    consumer { 0, 0} [................] to_producer []
# ->    memory            [QRSTUVWXYZabcdef]
# -> every view stayed inside the buffer: yes
```

</details>

- **Bước 1-2.** Producer ghi 13 byte, có `{0,13}` và gửi số 13. Consumer vẫn thấy `{0, 0}` cho tới khi nhận số đếm ở bước 2, vì không có chỉ số chung nào để đọc thay. Ở bước 2, consumer đọc cả 13 byte, về `{13, 0}`, và gửi lại số 13.
- **Bước 3.** Producer nhận số 13 nên có `{13, 0}`, và chỗ trống của nó vắt qua cuối vùng nhớ. Lần ghi 8 byte vì vậy chia hai đoạn, `3+5`: `NOP` ở byte 13-15 và `QRSTU` ở byte 0-4. `{13, 8}` và hình `[xxxxx........xxx]` đúng là ví dụ `Range(13, 8)` trong comment của `ring_buffer.h` ([dòng 159-168](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/ring_buffer.h#159)).
- **Bước 6.** Producer còn 10 byte trống nhưng chúng vắt qua cuối vùng nhớ, nên `direct_writer` chỉ đưa ra đoạn đầu, bắt đầu ở byte 11 và dài 5 byte.
- **Bước 7-8.** Consumer cộng hai số đếm đang chờ, 6 và 5, thành một lần `extend_data_range` 11 byte. Lần đọc 0 byte và lần ghi 0 byte không gửi số đếm nào.
- **Bước 9-10.** Một producer sai gửi 100, một consumer sai gửi 20. `extend_data_range` và `discard_all` đều trả `false`, và cả hai đầu giữ nguyên `{5,11}`.
- **Bước 11-12.** Consumer đọc 11 byte còn lại, `VWXYZabcdef`, và cả hai đầu về `{0, 0}`. Dòng cuối xác nhận mọi `data_range` nằm trong vùng nhớ ở mọi bước.

Giá của thiết kế này là một tin nhắn cho mỗi lần ghi và mỗi lần đọc. Chương trình dưới đây đo giá đó bằng hai process trên CPU 2 và CPU 4, chung một ring 2 MiB trong memfd. Bản `shared` giữ hai bộ đếm byte trong vùng nhớ chung như một ring SPSC có bản sao chỉ số, và bên chờ spin với `pause`. Bản `counts` giữ `ring_view` riêng ở mỗi process, gửi số đếm 32 bit qua một socketpair `AF_UNIX`, `SOCK_SEQPACKET`, và bên chờ ngủ trong `recv`. Producer gửi 64 MiB theo từng đoạn `c` byte, với sáu cỡ đoạn từ 64 B tới 64 KiB, mỗi cỡ 7 lần. Consumer so hash của toàn bộ body với hash của producer. `run.sh` in trước cỡ cache của hai CPU.

Mỗi dòng kết quả in các số sau, tính cho mỗi MiB ở mỗi bên (`p_` là producer, `c_` là consumer):

- **`sent` và `recv`**: số lần gửi số đếm và số lần gọi `recv`.
- **`wait`**: số lần ghi hay đọc không chuyển được byte nào.
- **`vcsw`**: số lần process tự nhường CPU (voluntary context switch), gần bằng số lần ngủ.
- **`flush` và `bpf`**: số lần `flush_updates_from_peer` nhận được ít nhất một số đếm, và số byte trung bình mà các số đếm của một lần như vậy cộng lại.

`sum.py` in trung vị và min-max qua 7 lần chạy. `wall_us_per_chunk` là thời gian của mỗi đoạn, và `extra_us` là phần `counts` tốn hơn `shared` ở cùng cỡ đoạn. `busy` là thời gian CPU chia cho thời gian chạy. `calls_per_chunk` là số system call mỗi đoạn, còn `vcsw_per_chunk` là phần số đoạn mà bên đó ngủ trước khi xử lý.

<details>
<summary>Code (pipe_speed.cpp)</summary>

```cpp
// Part 2 of a model of Chromium's Mojo data pipe (tag 155.0.8059.39), not
// Chromium code. A "network process" (the producer, pinned to CPU 2) streams
// a body of b MiB to a "renderer" (the consumer, pinned to CPU 4) through a
// 2 MiB ring in a memfd_create mapping (MAP_SHARED, made before fork). The
// producer writes c bytes at a time, the consumer reads at most c bytes at a
// time. Two designs:
//   shared  the head and tail byte counters live in the mapping as
//           std::atomic (release and acquire, each side keeps a copy of the
//           other's counter); a side that can do nothing spins with pause.
//           No messages.
//   counts  the Mojo design: each process keeps its own ring_view of
//           pipe_ring.hpp and learns the other's progress only from 4-byte
//           counts on a socketpair(AF_UNIX, SOCK_SEQPACKET). Before each
//           write or read it drains every pending count (recv MSG_DONTWAIT
//           until EAGAIN), after a non-empty one it sends one count, and when
//           it can do nothing it sleeps in a blocking recv until a count comes.
// The producer makes the body with xorshift64; both sides hash it with the
// same multiply per 8 bytes; ok=1 when the two hashes match and the consumer
// got b MiB. The parent writes the whole ring once before fork, so the
// allocation of its pages is not timed (each child still maps them on first
// touch). Prints MiB/s (b MiB over the consumer's time from its first read
// to its last byte) and, per MiB, of each side: counts sent, recv calls,
// waits (writes or reads that moved nothing), voluntary context switches,
// CPU time in ms (getrusage, user + system, from the start signal to the
// end) and the flushes that got at least one count; then the bytes such a
// flush summed on average (b over those flushes).
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra pipe_speed.cpp -o pipe_speed
//   ./pipe_speed counts 4096 64 1     (design, c in bytes, b in MiB, run)
#include <errno.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>

#include "pipe_ring.hpp"

// GetDataPipeDefaultAllocationSize(kLargerSizeIfPossible) on 64-bit Linux.
const size_t cap = 2097152;

void die(const char *what) {
    std::fprintf(stderr, "%s: %s\n", what, std::strerror(errno));
    std::_Exit(1);
}

void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (sched_setaffinity(0, sizeof set, &set) != 0) die("sched_setaffinity");
}

int64_t now_ns() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

// c, cap and b are multiples of 8, so every write and read moves whole words.
void fill(uint8_t *p, size_t n, uint64_t &x) {
    for (size_t i = 0; i < n; i += 8) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        std::memcpy(p + i, &x, 8);
    }
}

uint64_t hash(uint64_t h, const uint8_t *p, size_t n) {
    for (size_t i = 0; i < n; i += 8) {
        uint64_t w;
        std::memcpy(&w, p + i, 8);
        h = (h ^ w) * 0x9e3779b97f4a7c15ull;
    }
    return h;
}

// What each process reports to the parent after its part.
struct side {
    uint64_t hash = 0;
    uint64_t bytes = 0;
    uint64_t sent = 0;
    uint64_t recvs = 0;
    uint64_t flushes = 0;
    uint64_t waits = 0;
    int64_t ns = 0;
    int64_t cpu_ns = 0;
    int64_t vcsw = 0;
};

// shared: the two counters, each on its own 64-byte line, after the ring.
struct counters {
    alignas(64) std::atomic<uint64_t> tail{0};
    alignas(64) std::atomic<uint64_t> head{0};
};

struct shared_producer {
    uint8_t *mem;
    counters *k;
    uint64_t tail = 0, head_copy = 0, sent = 0, recvs = 0, flushes = 0;

    size_t write(const uint8_t *src, size_t n) {
        if (cap - (tail - head_copy) < n) head_copy = k->head.load(std::memory_order_acquire);
        n = std::min<uint64_t>(n, cap - (tail - head_copy));
        size_t off = tail % cap, first = std::min(n, cap - off);
        std::memcpy(mem + off, src, first);
        std::memcpy(mem, src + first, n - first);
        if (n != 0) k->tail.store(tail += n, std::memory_order_release);
        return n;
    }
    void wait() {
        while (k->head.load(std::memory_order_acquire) == head_copy) __builtin_ia32_pause();
    }
    void wait_released() {
        while (k->head.load(std::memory_order_acquire) != tail) __builtin_ia32_pause();
    }
};

struct shared_consumer {
    uint8_t *mem;
    counters *k;
    uint64_t head = 0, tail_copy = 0, sent = 0, recvs = 0, flushes = 0;

    size_t read(uint8_t *dst, size_t n) {
        if (tail_copy - head < n) tail_copy = k->tail.load(std::memory_order_acquire);
        n = std::min<uint64_t>(n, tail_copy - head);
        size_t off = head % cap, first = std::min(n, cap - off);
        std::memcpy(dst, mem + off, first);
        std::memcpy(dst + first, mem, n - first);
        if (n != 0) k->head.store(head += n, std::memory_order_release);
        return n;
    }
    void wait() {
        while (k->tail.load(std::memory_order_acquire) == tail_copy) __builtin_ia32_pause();
    }
};

// counts: one endpoint of the Mojo model, producer or consumer.
struct counts_end {
    ring_view data;
    int fd;
    bool is_producer;
    uint64_t sent = 0, recvs = 0, flushes = 0;

    // Like SendPeerUpdate: no message for 0 bytes.
    void send_peer_update(size_t n) {
        if (n == 0) return;
        uint32_t v = static_cast<uint32_t>(n);
        if (send(fd, &v, sizeof v, MSG_NOSIGNAL) != sizeof v) die("send");
        ++sent;
    }
    // Like DrainPeerUpdates and FlushUpdatesFromPeer, results ignored as
    // there. With block, first sleeps in recv until one count arrives.
    void flush_updates_from_peer(bool block) {
        uint64_t sum = 0;
        int flags = block ? 0 : MSG_DONTWAIT;
        for (;;) {
            uint32_t v;
            ssize_t r = recv(fd, &v, sizeof v, flags);
            ++recvs;
            if (r == sizeof v) {
                sum += v;
                flags = MSG_DONTWAIT;
                continue;
            }
            if (r < 0 && errno == EAGAIN) break;
            die("recv");
        }
        if (sum == 0) return;
        ++flushes;
        if (is_producer)
            data.discard_all(sum);
        else
            data.extend_data_range(sum);
    }
    // Like WriteData and ReadData: flush, copy, one count for what moved.
    size_t write(const uint8_t *src, size_t n) {
        flush_updates_from_peer(false);
        size_t m = data.write(src, n).size();
        send_peer_update(m);
        return m;
    }
    size_t read(uint8_t *dst, size_t n) {
        flush_updates_from_peer(false);
        size_t m = data.read(dst, n).size();
        send_peer_update(m);
        return m;
    }
    void wait() { flush_updates_from_peer(true); }
    void wait_released() {
        while (data.data_size() != 0) flush_updates_from_peer(true);
    }
};

// The same producer and consumer loops for both designs.
template <typename E>
void produce(E &e, size_t c, uint64_t b, side &s) {
    std::vector<uint8_t> src(c);
    uint64_t x = 88172645463325252ull;
    for (uint64_t done = 0; done < b; done += c) {
        fill(src.data(), c, x);
        s.hash = hash(s.hash, src.data(), c);
        for (size_t off = 0; off < c;) {
            size_t n = e.write(src.data() + off, c - off);
            if (n == 0) {
                ++s.waits;
                e.wait();
                continue;
            }
            off += n;
        }
    }
    e.wait_released();
    s.bytes = b;
    s.sent = e.sent;
    s.recvs = e.recvs;
    s.flushes = e.flushes;
}

template <typename E>
void consume(E &e, size_t c, uint64_t b, side &s) {
    std::vector<uint8_t> dst(c);
    int64_t t0 = now_ns();
    while (s.bytes < b) {
        size_t n = e.read(dst.data(), c);
        if (n == 0) {
            ++s.waits;
            e.wait();
            continue;
        }
        s.hash = hash(s.hash, dst.data(), n);
        s.bytes += n;
    }
    s.ns = now_ns() - t0;
    s.sent = e.sent;
    s.recvs = e.recvs;
    s.flushes = e.flushes;
}

// Prints a count per MiB: whole numbers from 100 up, else 4 digits.
void put(const char *key, double v) {
    std::printf(v >= 100 ? " %s=%.0f" : " %s=%.4g", key, v);
}

int64_t cpu_ns(const rusage &r) {
    return (r.ru_utime.tv_sec + r.ru_stime.tv_sec) * 1000000000LL +
           (r.ru_utime.tv_usec + r.ru_stime.tv_usec) * 1000LL;
}

// Forks a child pinned to cpu. The child reports ready, waits until the
// parent closes go, runs part and writes its side into res.
template <typename F>
pid_t spawn(int cpu, int ready, int go[2], int res, int unused_fd, F part) {
    pid_t pid = fork();
    if (pid != 0) return pid;
    close(go[1]);
    close(unused_fd);
    pin(cpu);
    char ch = 0;
    if (write(ready, &ch, 1) != 1) die("write ready");
    if (read(go[0], &ch, 1) != 0) die("read go");
    rusage r0, r1;
    getrusage(RUSAGE_SELF, &r0);
    side s;
    part(s);
    getrusage(RUSAGE_SELF, &r1);
    s.cpu_ns = cpu_ns(r1) - cpu_ns(r0);
    s.vcsw = r1.ru_nvcsw - r0.ru_nvcsw;
    if (write(res, &s, sizeof s) != sizeof s) die("write res");
    _exit(0);
}

int main(int argc, char **argv) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: pipe_speed shared|counts C B_MIB RUN\n");
        return 2;
    }
    bool counts = std::strcmp(argv[1], "counts") == 0;
    size_t c = std::strtoul(argv[2], nullptr, 10);
    uint64_t b = std::strtoull(argv[3], nullptr, 10) << 20;
    if ((!counts && std::strcmp(argv[1], "shared") != 0) || c == 0 || c % 8 != 0 || b % c != 0)
        return 2;

    int mfd = memfd_create("pipe_ring", 0);
    if (mfd < 0 || ftruncate(mfd, cap + 4096) != 0) die("memfd");
    void *map = mmap(nullptr, cap + 4096, PROT_READ | PROT_WRITE, MAP_SHARED, mfd, 0);
    if (map == MAP_FAILED) die("mmap");
    uint8_t *mem = static_cast<uint8_t *>(map);
    std::memset(mem, 0, cap);
    counters *k = new (mem + cap) counters;

    int sv[2], ready[2], go[2], pres[2], cres[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv) != 0) die("socketpair");
    if (pipe(ready) != 0 || pipe(go) != 0 || pipe(pres) != 0 || pipe(cres) != 0) die("pipe");

    pid_t pp = spawn(2, ready[1], go, pres[1], sv[1], [&](side &s) {
        if (counts) {
            counts_end e{ring_view(mem, cap), sv[0], true};
            produce(e, c, b, s);
        } else {
            shared_producer e{mem, k};
            produce(e, c, b, s);
        }
    });
    pid_t cp = spawn(4, ready[1], go, cres[1], sv[0], [&](side &s) {
        if (counts) {
            counts_end e{ring_view(mem, cap), sv[1], false};
            consume(e, c, b, s);
        } else {
            shared_consumer e{mem, k};
            consume(e, c, b, s);
        }
    });
    if (pp < 0 || cp < 0) die("fork");
    close(sv[0]);
    close(sv[1]);
    char ch;
    if (read(ready[0], &ch, 1) != 1 || read(ready[0], &ch, 1) != 1) die("read ready");
    close(go[1]);

    side p, q;
    if (read(pres[0], &p, sizeof p) != sizeof p || read(cres[0], &q, sizeof q) != sizeof q)
        die("read res");
    int st1, st2;
    waitpid(pp, &st1, 0);
    waitpid(cp, &st2, 0);

    double mib = static_cast<double>(b) / (1 << 20);
    std::printf("design=%s c=%zu run=%s b_mib=%.0f mib_s=%.0f", argv[1], c, argv[4], mib,
                mib / (q.ns / 1e9));
    put("p_sent", p.sent / mib);
    put("c_sent", q.sent / mib);
    put("p_recv", p.recvs / mib);
    put("c_recv", q.recvs / mib);
    put("p_wait", p.waits / mib);
    put("c_wait", q.waits / mib);
    put("p_vcsw", p.vcsw / mib);
    put("c_vcsw", q.vcsw / mib);
    put("p_flush", p.flushes / mib);
    put("c_flush", q.flushes / mib);
    put("p_bpf", p.flushes ? static_cast<double>(b) / p.flushes : 0);
    put("c_bpf", q.flushes ? static_cast<double>(b) / q.flushes : 0);
    std::printf(" p_cpu=%.3g c_cpu=%.3g ok=%d\n", p.cpu_ns / 1e6 / mib, q.cpu_ns / 1e6 / mib,
                p.hash == q.hash && q.bytes == b && st1 == 0 && st2 == 0);
    return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# Runs pipe_speed, every run under the shared lab lock: 7 rounds of the
# twelve modes (shared and counts, c = 64, 4096, 8192, 16384, 32768, 65536
# bytes), b = 64 MiB. Each round starts one mode later than the round
# before. timeout kills a hung run with its two children. Prints the machine
# conditions and the caches of the two pinned CPUs (level, type, size, and
# in brackets the CPUs that share the cache) first and the load average
# again at the end; result lines also go to runs.txt. Build pipe_speed
# first, then run:
#   bash run.sh
lock=/tmp/lab.lock
echo "ac_online=$(cat /sys/class/power_supply/AC*/online)"
for c in 2 4; do
    d=/sys/devices/system/cpu/cpu${c}
    echo "cpu${c} governor=$(cat ${d}/cpufreq/scaling_governor)" \
         "epp=$(cat ${d}/cpufreq/energy_performance_preference)" \
         "smt_siblings=$(cat ${d}/topology/thread_siblings_list)"
    for i in ${d}/cache/index*; do
        echo "cpu${c} L$(cat ${i}/level) $(cat ${i}/type) $(cat ${i}/size)" \
             "($(cat ${i}/shared_cpu_list))"
    done
done
echo "loadavg_before=$(cut -d' ' -f1-3 /proc/loadavg)"
: > runs.txt
modes=("shared 64" "shared 4096" "shared 8192" "shared 16384" "shared 32768" "shared 65536"
       "counts 64" "counts 4096" "counts 8192" "counts 16384" "counts 32768" "counts 65536")
for run in 1 2 3 4 5 6 7; do
    for i in 0 1 2 3 4 5 6 7 8 9 10 11; do
        m=(${modes[(i + run - 1) % 12]})
        flock "${lock}" timeout 60 ./pipe_speed "${m[0]}" "${m[1]}" 64 "${run}" | tee -a runs.txt
    done
done
echo "loadavg_after=$(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# Summarizes runs.txt written by run.sh. Per design and c: the number of
# runs, how many passed the hash check (ok), the median and min-max of MiB/s,
# the ratio of that median to the median of shared at the same c, and the
# wall time per MiB in ms and per chunk of c bytes in us (from the median
# MiB/s). Then per side (p = producer, c = consumer) the median and min-max
# per MiB of counts sent, recv calls, waits, voluntary context switches,
# CPU ms and flushes that got a count, and the bytes per such flush; busy =
# CPU time / wall time (per run, then the median), the system calls per
# chunk (sent + recv) and the voluntary context switches per chunk (both from
# the medians). For counts, extra = its wall time per chunk minus that of
# shared at the same c. Run:
#   python3 sum.py runs.txt
import statistics
import sys


def fmt(x):
    if x == 0:
        return "0"
    return f"{x:.0f}" if x >= 100 else f"{x:#.3g}"


def stat(vals):
    return f"{fmt(statistics.median(vals))} ({fmt(min(vals))}-{fmt(max(vals))})"


modes = {}
with open(sys.argv[1]) as f:
    for line in f:
        r = {k: v for k, v in (kv.split("=", 1) for kv in line.split())}
        modes.setdefault((int(r["c"]), r["design"]), []).append(r)


def col(g, key):
    return [float(r[key]) for r in g]


for (c, design), g in sorted(modes.items(), key=lambda m: (m[0][0], m[0][1] == "counts")):
    mib_s = col(g, "mib_s")
    med = statistics.median(mib_s)
    base = statistics.median(col(modes[(c, "shared")], "mib_s"))
    ok = sum(r["ok"] == "1" for r in g)
    chunks = 2**20 / c
    us = 1e6 / med / chunks
    extra = f" extra_us={us - 1e6 / base / chunks:#.3g}" if design == "counts" else ""
    print(f"{design} c={c}: runs={len(g)} ok={ok} mib_s={stat(mib_s)}"
          f" vs_shared={med / base:#.2g} wall_ms={1000 / med:#.3g}"
          f" wall_us_per_chunk={us:#.3g}{extra}")
    for s in ("p", "c"):
        cols = " ".join(f"{k}={stat(col(g, s + '_' + k))}"
                        for k in ("sent", "recv", "wait", "vcsw", "cpu", "flush", "bpf"))
        busy = [float(r[s + "_cpu"]) * float(r["mib_s"]) / 1000 for r in g]
        calls = statistics.median(col(g, s + "_sent")) + statistics.median(col(g, s + "_recv"))
        vcsw = statistics.median(col(g, s + "_vcsw"))
        print(f"   {s}: {cols} busy={stat(busy)} calls_per_chunk={fmt(calls / chunks)}"
              f" vcsw_per_chunk={fmt(vcsw / chunks)}")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra pipe_speed.cpp -o pipe_speed
bash run.sh
# -> ac_online=1
# -> cpu2 governor=powersave epp=balance_performance smt_siblings=1-2
# -> cpu2 L1 Data 48K (1-2)
# -> cpu2 L1 Instruction 64K (1-2)
# -> cpu2 L2 Unified 2048K (1-2)
# -> cpu2 L3 Unified 24576K (0-19)
# -> cpu4 governor=powersave epp=balance_performance smt_siblings=3-4
# -> cpu4 L1 Data 48K (3-4)
# -> cpu4 L1 Instruction 64K (3-4)
# -> cpu4 L2 Unified 2048K (3-4)
# -> cpu4 L3 Unified 24576K (0-19)
# -> loadavg_before=4.07 3.92 3.55
# -> design=shared c=64 run=1 b_mib=64 mib_s=3313 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0.4688 c_wait=153 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.303 c_cpu=0.304 ok=1
# -> design=shared c=4096 run=1 b_mib=64 mib_s=3121 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=253 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.321 c_cpu=0.322 ok=1
# -> design=shared c=8192 run=1 b_mib=64 mib_s=2988 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=127 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.333 c_cpu=0.335 ok=1
# -> design=shared c=16384 run=1 b_mib=64 mib_s=3161 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=62.84 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.323 c_cpu=0.317 ok=1
# -> design=shared c=32768 run=1 b_mib=64 mib_s=3055 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=31.94 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.329 c_cpu=0.329 ok=1
# -> design=shared c=65536 run=1 b_mib=64 mib_s=3005 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=16 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.335 c_cpu=0.335 ok=1
# -> design=counts c=64 run=1 b_mib=64 mib_s=47 p_sent=16384 c_sent=16384 p_recv=32964 c_recv=32769 p_wait=54.47 c_wait=0.4531 p_vcsw=58.47 c_vcsw=0.4219 p_flush=10540 c_flush=10352 p_bpf=99.49 c_bpf=101 p_cpu=20.9 c_cpu=21.1 ok=1
# -> design=counts c=4096 run=1 b_mib=64 mib_s=1520 p_sent=256 c_sent=256 p_recv=512 c_recv=592 p_wait=0 c_wait=39.98 p_vcsw=0.01562 c_vcsw=39.38 p_flush=178 c_flush=224 p_bpf=5877 c_bpf=4683 p_cpu=0.659 c_cpu=0.611 ok=1
# -> design=counts c=8192 run=1 b_mib=64 mib_s=1974 p_sent=128 c_sent=128 p_recv=256 c_recv=373 p_wait=0 c_wait=58.7 p_vcsw=0.01562 c_vcsw=45.05 p_flush=80.66 c_flush=124 p_bpf=13001 c_bpf=8470 p_cpu=0.507 c_cpu=0.451 ok=1
# -> design=counts c=16384 run=1 b_mib=64 mib_s=2454 p_sent=64 c_sent=64 p_recv=128 c_recv=212 p_wait=0 c_wait=42.03 p_vcsw=0.01562 c_vcsw=35.31 p_flush=59.81 c_flush=63.5 p_bpf=17531 c_bpf=16513 p_cpu=0.409 c_cpu=0.356 ok=1
# -> design=counts c=32768 run=1 b_mib=64 mib_s=2670 p_sent=32 c_sent=32 p_recv=64.02 c_recv=86.81 p_wait=0 c_wait=11.41 p_vcsw=0.01562 c_vcsw=11.19 p_flush=30.75 c_flush=31.16 p_bpf=34100 c_bpf=33655 p_cpu=0.376 c_cpu=0.339 ok=1
# -> design=counts c=65536 run=1 b_mib=64 mib_s=2842 p_sent=16 c_sent=16 p_recv=32.02 c_recv=48.09 p_wait=0 c_wait=8.047 p_vcsw=0.01562 c_vcsw=8.047 p_flush=15.72 c_flush=15.75 p_bpf=66709 c_bpf=66576 p_cpu=0.354 c_cpu=0.294 ok=1
# -> design=shared c=4096 run=2 b_mib=64 mib_s=3198 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=254 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.314 c_cpu=0.314 ok=1
# -> design=shared c=8192 run=2 b_mib=64 mib_s=3224 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=127 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.311 c_cpu=0.311 ok=1
# -> design=shared c=16384 run=2 b_mib=64 mib_s=3146 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=63.88 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.319 c_cpu=0.319 ok=1
# -> design=shared c=32768 run=2 b_mib=64 mib_s=3118 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=31.95 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.322 c_cpu=0.322 ok=1
# -> design=shared c=65536 run=2 b_mib=64 mib_s=2563 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=16 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.391 c_cpu=0.391 ok=1
# -> design=counts c=64 run=2 b_mib=64 mib_s=47 p_sent=16384 c_sent=16384 p_recv=32999 c_recv=32768 p_wait=68.52 c_wait=0 p_vcsw=60.92 c_vcsw=0 p_flush=9001 c_flush=8797 p_bpf=116 c_bpf=119 p_cpu=21.2 c_cpu=21.3 ok=1
# -> design=counts c=4096 run=2 b_mib=64 mib_s=1480 p_sent=256 c_sent=256 p_recv=512 c_recv=603 p_wait=0 c_wait=45.33 p_vcsw=0.01562 c_vcsw=44.7 p_flush=171 c_flush=225 p_bpf=6130 c_bpf=4667 p_cpu=0.676 c_cpu=0.617 ok=1
# -> design=counts c=8192 run=2 b_mib=64 mib_s=1923 p_sent=128 c_sent=128 p_recv=282 c_recv=309 p_wait=12.86 c_wait=26.36 p_vcsw=4.266 c_vcsw=23.11 p_flush=99.09 c_flush=117 p_bpf=10582 c_bpf=8940 p_cpu=0.517 c_cpu=0.494 ok=1
# -> design=counts c=16384 run=2 b_mib=64 mib_s=2348 p_sent=64 c_sent=64 p_recv=128 c_recv=169 p_wait=0 c_wait=20.28 p_vcsw=0.01562 c_vcsw=18.45 p_flush=60.72 c_flush=62.62 p_bpf=17269 c_bpf=16744 p_cpu=0.427 c_cpu=0.399 ok=1
# -> design=counts c=32768 run=2 b_mib=64 mib_s=2623 p_sent=32 c_sent=32 p_recv=64.02 c_recv=128 p_wait=0 c_wait=31.8 p_vcsw=0.01562 c_vcsw=31.78 p_flush=31.88 c_flush=31.95 p_bpf=32897 c_bpf=32816 p_cpu=0.383 c_cpu=0.259 ok=1
# -> design=counts c=65536 run=2 b_mib=64 mib_s=2796 p_sent=16 c_sent=16 p_recv=32.02 c_recv=63.94 p_wait=0 c_wait=15.97 p_vcsw=0.01562 c_vcsw=15.97 p_flush=15.98 c_flush=16 p_bpf=65600 c_bpf=65536 p_cpu=0.359 c_cpu=0.209 ok=1
# -> design=shared c=64 run=2 b_mib=64 mib_s=2730 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=1.484 c_wait=381 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.368 c_cpu=0.368 ok=1
# -> design=shared c=8192 run=3 b_mib=64 mib_s=3111 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=127 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.312 c_cpu=0.323 ok=1
# -> design=shared c=16384 run=3 b_mib=64 mib_s=2992 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=63.77 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.335 c_cpu=0.336 ok=1
# -> design=shared c=32768 run=3 b_mib=64 mib_s=2882 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=31.98 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.348 c_cpu=0.348 ok=1
# -> design=shared c=65536 run=3 b_mib=64 mib_s=3079 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=15.98 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.326 c_cpu=0.326 ok=1
# -> design=counts c=64 run=3 b_mib=64 mib_s=47 p_sent=16384 c_sent=16384 p_recv=32943 c_recv=32768 p_wait=41.02 c_wait=0.2344 p_vcsw=42.56 c_vcsw=0.2188 p_flush=9563 c_flush=9395 p_bpf=110 c_bpf=112 p_cpu=21 c_cpu=21.1 ok=1
# -> design=counts c=4096 run=3 b_mib=64 mib_s=1518 p_sent=256 c_sent=256 p_recv=513 c_recv=575 p_wait=0.3281 c_wait=31.67 p_vcsw=0.3438 c_vcsw=31.47 p_flush=183 c_flush=221 p_bpf=5724 c_bpf=4754 p_cpu=0.66 c_cpu=0.613 ok=1
# -> design=counts c=8192 run=3 b_mib=64 mib_s=2019 p_sent=128 c_sent=128 p_recv=256 c_recv=374 p_wait=0 c_wait=59.03 p_vcsw=0.01562 c_vcsw=43.69 p_flush=81.66 c_flush=122 p_bpf=12841 c_bpf=8597 p_cpu=0.496 c_cpu=0.442 ok=1
# -> design=counts c=16384 run=3 b_mib=64 mib_s=2388 p_sent=64 c_sent=64 p_recv=128 c_recv=226 p_wait=0 c_wait=49.14 p_vcsw=0.01562 c_vcsw=40.91 p_flush=59.47 c_flush=63.94 p_bpf=17632 c_bpf=16400 p_cpu=0.42 c_cpu=0.352 ok=1
# -> design=counts c=32768 run=3 b_mib=64 mib_s=2546 p_sent=32 c_sent=32 p_recv=64.02 c_recv=115 p_wait=0 c_wait=25.36 p_vcsw=0.01562 c_vcsw=24.55 p_flush=31.08 c_flush=31.61 p_bpf=33740 c_bpf=33173 p_cpu=0.394 c_cpu=0.299 ok=1
# -> design=counts c=65536 run=3 b_mib=64 mib_s=2845 p_sent=16 c_sent=16 p_recv=32.02 c_recv=49.12 p_wait=0 c_wait=8.562 p_vcsw=0.01562 c_vcsw=8.562 p_flush=15.67 c_flush=15.7 p_bpf=66908 c_bpf=66775 p_cpu=0.354 c_cpu=0.289 ok=1
# -> design=shared c=64 run=3 b_mib=64 mib_s=1996 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=1075 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.502 c_cpu=0.502 ok=1
# -> design=shared c=4096 run=3 b_mib=64 mib_s=3269 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=254 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.307 c_cpu=0.307 ok=1
# -> design=shared c=16384 run=4 b_mib=64 mib_s=3171 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=63.67 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.316 c_cpu=0.316 ok=1
# -> design=shared c=32768 run=4 b_mib=64 mib_s=3058 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=31.92 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.328 c_cpu=0.328 ok=1
# -> design=shared c=65536 run=4 b_mib=64 mib_s=3073 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=15.98 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.327 c_cpu=0.327 ok=1
# -> design=counts c=64 run=4 b_mib=64 mib_s=48 p_sent=16384 c_sent=16384 p_recv=32962 c_recv=32771 p_wait=48.83 c_wait=1.531 p_vcsw=51.05 c_vcsw=1.547 p_flush=10941 c_flush=10763 p_bpf=95.84 c_bpf=97.43 p_cpu=20.9 c_cpu=21 ok=1
# -> design=counts c=4096 run=4 b_mib=64 mib_s=1514 p_sent=256 c_sent=256 p_recv=512 c_recv=586 p_wait=0 c_wait=37.19 p_vcsw=0.01562 c_vcsw=36.55 p_flush=182 c_flush=225 p_bpf=5757 c_bpf=4654 p_cpu=0.661 c_cpu=0.611 ok=1
# -> design=counts c=8192 run=4 b_mib=64 mib_s=2027 p_sent=128 c_sent=128 p_recv=256 c_recv=338 p_wait=0 c_wait=40.92 p_vcsw=0.03125 c_vcsw=35.94 p_flush=87.53 c_flush=120 p_bpf=11979 c_bpf=8703 p_cpu=0.494 c_cpu=0.444 ok=1
# -> design=counts c=16384 run=4 b_mib=64 mib_s=2373 p_sent=64 c_sent=64 p_recv=128 c_recv=181 p_wait=0 c_wait=26.55 p_vcsw=0.01562 c_vcsw=22.28 p_flush=59.28 c_flush=62.66 p_bpf=17688 c_bpf=16735 p_cpu=0.423 c_cpu=0.386 ok=1
# -> design=counts c=32768 run=4 b_mib=64 mib_s=2608 p_sent=32 c_sent=32 p_recv=64.02 c_recv=104 p_wait=0 c_wait=20.09 p_vcsw=0.01562 c_vcsw=19.59 p_flush=31.06 c_flush=31.42 p_bpf=33757 c_bpf=33371 p_cpu=0.385 c_cpu=0.311 ok=1
# -> design=counts c=65536 run=4 b_mib=64 mib_s=2671 p_sent=16 c_sent=16 p_recv=32.02 c_recv=63.97 p_wait=0 c_wait=15.98 p_vcsw=0.01562 c_vcsw=15.97 p_flush=16 c_flush=16 p_bpf=65536 c_bpf=65536 p_cpu=0.376 c_cpu=0.209 ok=1
# -> design=shared c=64 run=4 b_mib=64 mib_s=2024 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0.03125 c_wait=875 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.507 c_cpu=0.495 ok=1
# -> design=shared c=4096 run=4 b_mib=64 mib_s=3213 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=254 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.312 c_cpu=0.312 ok=1
# -> design=shared c=8192 run=4 b_mib=64 mib_s=3021 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=127 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.333 c_cpu=0.333 ok=1
# -> design=shared c=32768 run=5 b_mib=64 mib_s=2912 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=32 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.345 c_cpu=0.345 ok=1
# -> design=shared c=65536 run=5 b_mib=64 mib_s=2871 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=16 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.35 c_cpu=0.35 ok=1
# -> design=counts c=64 run=5 b_mib=64 mib_s=47 p_sent=16384 c_sent=16384 p_recv=32943 c_recv=32768 p_wait=30.52 c_wait=0.01562 p_vcsw=35.53 c_vcsw=0.01562 p_flush=10441 c_flush=10272 p_bpf=100 c_bpf=102 p_cpu=21.1 c_cpu=21.2 ok=1
# -> design=counts c=4096 run=5 b_mib=64 mib_s=1490 p_sent=256 c_sent=256 p_recv=515 c_recv=583 p_wait=1.578 c_wait=35.73 p_vcsw=1.594 c_vcsw=35.41 p_flush=184 c_flush=222 p_bpf=5708 c_bpf=4719 p_cpu=0.669 c_cpu=0.627 ok=1
# -> design=counts c=8192 run=5 b_mib=64 mib_s=1942 p_sent=128 c_sent=128 p_recv=256 c_recv=373 p_wait=0 c_wait=58.66 p_vcsw=0.01562 c_vcsw=47.08 p_flush=79.73 c_flush=124 p_bpf=13151 c_bpf=8459 p_cpu=0.516 c_cpu=0.46 ok=1
# -> design=counts c=16384 run=5 b_mib=64 mib_s=2342 p_sent=64 c_sent=64 p_recv=128 c_recv=224 p_wait=0 c_wait=48.12 p_vcsw=0.03125 c_vcsw=37.55 p_flush=59.11 c_flush=63.39 p_bpf=17740 c_bpf=16541 p_cpu=0.428 c_cpu=0.361 ok=1
# -> design=counts c=32768 run=5 b_mib=64 mib_s=2470 p_sent=32 c_sent=32 p_recv=64.02 c_recv=123 p_wait=0 c_wait=29.5 p_vcsw=0.01562 c_vcsw=29.27 p_flush=30.8 c_flush=30.95 p_bpf=34048 c_bpf=33876 p_cpu=0.406 c_cpu=0.283 ok=1
# -> design=counts c=65536 run=5 b_mib=64 mib_s=2657 p_sent=16 c_sent=16 p_recv=32.02 c_recv=63.94 p_wait=0 c_wait=15.97 p_vcsw=0.01562 c_vcsw=15.97 p_flush=15.98 c_flush=16 p_bpf=65600 c_bpf=65536 p_cpu=0.378 c_cpu=0.21 ok=1
# -> design=shared c=64 run=5 b_mib=64 mib_s=1817 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=1044 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.552 c_cpu=0.552 ok=1
# -> design=shared c=4096 run=5 b_mib=64 mib_s=3120 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=254 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.322 c_cpu=0.322 ok=1
# -> design=shared c=8192 run=5 b_mib=64 mib_s=3072 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=127 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.327 c_cpu=0.327 ok=1
# -> design=shared c=16384 run=5 b_mib=64 mib_s=3013 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=63.95 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.333 c_cpu=0.333 ok=1
# -> design=shared c=65536 run=6 b_mib=64 mib_s=2892 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=12.66 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.348 c_cpu=0.348 ok=1
# -> design=counts c=64 run=6 b_mib=64 mib_s=46 p_sent=16384 c_sent=16384 p_recv=32995 c_recv=32768 p_wait=58.8 c_wait=0.03125 p_vcsw=52.23 c_vcsw=0.04688 p_flush=10886 c_flush=10683 p_bpf=96.32 c_bpf=98.15 p_cpu=21.8 c_cpu=21.9 ok=1
# -> design=counts c=4096 run=6 b_mib=64 mib_s=1457 p_sent=256 c_sent=256 p_recv=512 c_recv=588 p_wait=0 c_wait=38.08 p_vcsw=0.01562 c_vcsw=37.56 p_flush=183 c_flush=226 p_bpf=5731 c_bpf=4646 p_cpu=0.687 c_cpu=0.641 ok=1
# -> design=counts c=8192 run=6 b_mib=64 mib_s=1874 p_sent=128 c_sent=128 p_recv=256 c_recv=374 p_wait=0 c_wait=58.77 p_vcsw=0.01562 c_vcsw=42.61 p_flush=84.44 c_flush=126 p_bpf=12418 c_bpf=8346 p_cpu=0.527 c_cpu=0.477 ok=1
# -> design=counts c=16384 run=6 b_mib=64 mib_s=2241 p_sent=64 c_sent=64 p_recv=128 c_recv=200 p_wait=0 c_wait=36.19 p_vcsw=0.01562 c_vcsw=30.97 p_flush=60.56 c_flush=62.27 p_bpf=17314 c_bpf=16840 p_cpu=0.44 c_cpu=0.397 ok=1
# -> design=counts c=32768 run=6 b_mib=64 mib_s=2487 p_sent=32 c_sent=32 p_recv=64.02 c_recv=128 p_wait=0 c_wait=31.94 p_vcsw=0.01562 c_vcsw=31.92 p_flush=31.95 c_flush=32 p_bpf=32816 c_bpf=32768 p_cpu=0.403 c_cpu=0.271 ok=1
# -> design=counts c=65536 run=6 b_mib=64 mib_s=2644 p_sent=16 c_sent=16 p_recv=32.02 c_recv=63.91 p_wait=0 c_wait=15.95 p_vcsw=0.01562 c_vcsw=15.95 p_flush=15.97 c_flush=15.98 p_bpf=65664 c_bpf=65600 p_cpu=0.38 c_cpu=0.212 ok=1
# -> design=shared c=64 run=6 b_mib=64 mib_s=2184 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=579 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.46 c_cpu=0.46 ok=1
# -> design=shared c=4096 run=6 b_mib=64 mib_s=2999 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=253 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.327 c_cpu=0.334 ok=1
# -> design=shared c=8192 run=6 b_mib=64 mib_s=3062 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=127 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.327 c_cpu=0.327 ok=1
# -> design=shared c=16384 run=6 b_mib=64 mib_s=2899 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=63.78 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.346 c_cpu=0.346 ok=1
# -> design=shared c=32768 run=6 b_mib=64 mib_s=2926 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=32 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.342 c_cpu=0.343 ok=1
# -> design=counts c=64 run=7 b_mib=64 mib_s=45 p_sent=16384 c_sent=16384 p_recv=32914 c_recv=32769 p_wait=34.45 c_wait=0.3906 p_vcsw=37.56 c_vcsw=0.3906 p_flush=9000 c_flush=8859 p_bpf=117 c_bpf=118 p_cpu=21.9 c_cpu=22 ok=1
# -> design=counts c=4096 run=7 b_mib=64 mib_s=1439 p_sent=256 c_sent=256 p_recv=512 c_recv=594 p_wait=0 c_wait=41.03 p_vcsw=0.01562 c_vcsw=40.23 p_flush=176 c_flush=223 p_bpf=5942 c_bpf=4709 p_cpu=0.696 c_cpu=0.644 ok=1
# -> design=counts c=8192 run=7 b_mib=64 mib_s=1789 p_sent=128 c_sent=128 p_recv=256 c_recv=382 p_wait=0 c_wait=62.89 p_vcsw=0.01562 c_vcsw=48.55 p_flush=79.61 c_flush=125 p_bpf=13172 c_bpf=8409 p_cpu=0.559 c_cpu=0.494 ok=1
# -> design=counts c=16384 run=7 b_mib=64 mib_s=2285 p_sent=64 c_sent=64 p_recv=128 c_recv=229 p_wait=0 c_wait=50.36 p_vcsw=0.01562 c_vcsw=39.08 p_flush=60.23 c_flush=63.98 p_bpf=17408 c_bpf=16388 p_cpu=0.439 c_cpu=0.377 ok=1
# -> design=counts c=32768 run=7 b_mib=64 mib_s=2481 p_sent=32 c_sent=32 p_recv=64.02 c_recv=127 p_wait=0 c_wait=31.5 p_vcsw=0.01562 c_vcsw=31.45 p_flush=31.75 c_flush=31.86 p_bpf=33026 c_bpf=32913 p_cpu=0.405 c_cpu=0.291 ok=1
# -> design=counts c=65536 run=7 b_mib=64 mib_s=2629 p_sent=16 c_sent=16 p_recv=32.02 c_recv=63.84 p_wait=0 c_wait=15.92 p_vcsw=0.01562 c_vcsw=15.92 p_flush=15.98 c_flush=16 p_bpf=65600 c_bpf=65536 p_cpu=0.382 c_cpu=0.229 ok=1
# -> design=shared c=64 run=7 b_mib=64 mib_s=1817 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=1078 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.551 c_cpu=0.551 ok=1
# -> design=shared c=4096 run=7 b_mib=64 mib_s=3041 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=252 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.33 c_cpu=0.33 ok=1
# -> design=shared c=8192 run=7 b_mib=64 mib_s=3004 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=127 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.334 c_cpu=0.334 ok=1
# -> design=shared c=16384 run=7 b_mib=64 mib_s=2927 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=63.81 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.342 c_cpu=0.342 ok=1
# -> design=shared c=32768 run=7 b_mib=64 mib_s=2944 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=32 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.341 c_cpu=0.341 ok=1
# -> design=shared c=65536 run=7 b_mib=64 mib_s=2864 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=15.98 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.35 c_cpu=0.35 ok=1
# -> loadavg_after=4.60 4.13 3.69
python3 sum.py runs.txt
# -> shared c=64: runs=7 ok=7 mib_s=2024 (1817-3313) vs_shared=1.0 wall_ms=0.494 wall_us_per_chunk=0.0302
# ->    p: sent=0 (0-0) recv=0 (0-0) wait=0 (0-1.48) vcsw=0 (0-0) cpu=0.502 (0.303-0.552) flush=0 (0-0) bpf=0 (0-0) busy=1.00 (1.00-1.03) calls_per_chunk=0 vcsw_per_chunk=0
# ->    c: sent=0 (0-0) recv=0 (0-0) wait=875 (153-1078) vcsw=0 (0-0) cpu=0.495 (0.304-0.552) flush=0 (0-0) bpf=0 (0-0) busy=1.00 (1.00-1.01) calls_per_chunk=0 vcsw_per_chunk=0
# -> counts c=64: runs=7 ok=7 mib_s=47.0 (45.0-48.0) vs_shared=0.023 wall_ms=21.3 wall_us_per_chunk=1.30 extra_us=1.27
# ->    p: sent=16384 (16384-16384) recv=32962 (32914-32999) wait=48.8 (30.5-68.5) vcsw=51.0 (35.5-60.9) cpu=21.1 (20.9-21.9) flush=10441 (9000-10941) bpf=100 (95.8-117) busy=0.992 (0.982-1.00) calls_per_chunk=3.01 vcsw_per_chunk=0.00312
# ->    c: sent=16384 (16384-16384) recv=32768 (32768-32771) wait=0.234 (0-1.53) vcsw=0.219 (0-1.55) cpu=21.2 (21.0-22.0) flush=10272 (8797-10763) bpf=102 (97.4-119) busy=0.996 (0.990-1.01) calls_per_chunk=3.00 vcsw_per_chunk=1.34e-05
# -> shared c=4096: runs=7 ok=7 mib_s=3121 (2999-3269) vs_shared=1.0 wall_ms=0.320 wall_us_per_chunk=1.25
# ->    p: sent=0 (0-0) recv=0 (0-0) wait=0 (0-0) vcsw=0 (0-0) cpu=0.321 (0.307-0.330) flush=0 (0-0) bpf=0 (0-0) busy=1.00 (0.981-1.00) calls_per_chunk=0 vcsw_per_chunk=0
# ->    c: sent=0 (0-0) recv=0 (0-0) wait=254 (252-254) vcsw=0 (0-0) cpu=0.322 (0.307-0.334) flush=0 (0-0) bpf=0 (0-0) busy=1.00 (1.00-1.00) calls_per_chunk=0 vcsw_per_chunk=0
# -> counts c=4096: runs=7 ok=7 mib_s=1490 (1439-1520) vs_shared=0.48 wall_ms=0.671 wall_us_per_chunk=2.62 extra_us=1.37
# ->    p: sent=256 (256-256) recv=512 (512-515) wait=0 (0-1.58) vcsw=0.0156 (0.0156-1.59) cpu=0.669 (0.659-0.696) flush=182 (171-184) bpf=5757 (5708-6130) busy=1.00 (0.997-1.00) calls_per_chunk=3.00 vcsw_per_chunk=6.10e-05
# ->    c: sent=256 (256-256) recv=588 (575-603) wait=38.1 (31.7-45.3) vcsw=37.6 (31.5-44.7) cpu=0.617 (0.611-0.644) flush=224 (221-226) bpf=4683 (4646-4754) busy=0.929 (0.913-0.934) calls_per_chunk=3.30 vcsw_per_chunk=0.147
# -> shared c=8192: runs=7 ok=7 mib_s=3062 (2988-3224) vs_shared=1.0 wall_ms=0.327 wall_us_per_chunk=2.55
# ->    p: sent=0 (0-0) recv=0 (0-0) wait=0 (0-0) vcsw=0 (0-0) cpu=0.327 (0.311-0.334) flush=0 (0-0) bpf=0 (0-0) busy=1.00 (0.971-1.01) calls_per_chunk=0 vcsw_per_chunk=0
# ->    c: sent=0 (0-0) recv=0 (0-0) wait=127 (127-127) vcsw=0 (0-0) cpu=0.327 (0.311-0.335) flush=0 (0-0) bpf=0 (0-0) busy=1.00 (1.00-1.01) calls_per_chunk=0 vcsw_per_chunk=0
# -> counts c=8192: runs=7 ok=7 mib_s=1942 (1789-2027) vs_shared=0.63 wall_ms=0.515 wall_us_per_chunk=4.02 extra_us=1.47
# ->    p: sent=128 (128-128) recv=256 (256-282) wait=0 (0-12.9) vcsw=0.0156 (0.0156-4.27) cpu=0.516 (0.494-0.559) flush=81.7 (79.6-99.1) bpf=12841 (10582-13172) busy=1.00 (0.988-1.00) calls_per_chunk=3.00 vcsw_per_chunk=0.000122
# ->    c: sent=128 (128-128) recv=373 (309-382) wait=58.7 (26.4-62.9) vcsw=43.7 (23.1-48.5) cpu=0.460 (0.442-0.494) flush=124 (117-126) bpf=8470 (8346-8940) busy=0.893 (0.884-0.950) calls_per_chunk=3.91 vcsw_per_chunk=0.341
# -> shared c=16384: runs=7 ok=7 mib_s=3013 (2899-3171) vs_shared=1.0 wall_ms=0.332 wall_us_per_chunk=5.19
# ->    p: sent=0 (0-0) recv=0 (0-0) wait=0 (0-0) vcsw=0 (0-0) cpu=0.333 (0.316-0.346) flush=0 (0-0) bpf=0 (0-0) busy=1.00 (1.00-1.02) calls_per_chunk=0 vcsw_per_chunk=0
# ->    c: sent=0 (0-0) recv=0 (0-0) wait=63.8 (62.8-64.0) vcsw=0 (0-0) cpu=0.333 (0.316-0.346) flush=0 (0-0) bpf=0 (0-0) busy=1.00 (1.00-1.01) calls_per_chunk=0 vcsw_per_chunk=0
# -> counts c=16384: runs=7 ok=7 mib_s=2348 (2241-2454) vs_shared=0.78 wall_ms=0.426 wall_us_per_chunk=6.65 extra_us=1.47
# ->    p: sent=64.0 (64.0-64.0) recv=128 (128-128) wait=0 (0-0) vcsw=0.0156 (0.0156-0.0312) cpu=0.427 (0.409-0.440) flush=59.8 (59.1-60.7) bpf=17531 (17269-17740) busy=1.00 (0.986-1.00) calls_per_chunk=3.00 vcsw_per_chunk=0.000244
# ->    c: sent=64.0 (64.0-64.0) recv=212 (169-229) wait=42.0 (20.3-50.4) vcsw=35.3 (18.4-40.9) cpu=0.377 (0.352-0.399) flush=63.4 (62.3-64.0) bpf=16541 (16388-16840) busy=0.874 (0.841-0.937) calls_per_chunk=4.31 vcsw_per_chunk=0.552
# -> shared c=32768: runs=7 ok=7 mib_s=2944 (2882-3118) vs_shared=1.0 wall_ms=0.340 wall_us_per_chunk=10.6
# ->    p: sent=0 (0-0) recv=0 (0-0) wait=0 (0-0) vcsw=0 (0-0) cpu=0.341 (0.322-0.348) flush=0 (0-0) bpf=0 (0-0) busy=1.00 (1.00-1.01) calls_per_chunk=0 vcsw_per_chunk=0
# ->    c: sent=0 (0-0) recv=0 (0-0) wait=32.0 (31.9-32.0) vcsw=0 (0-0) cpu=0.341 (0.322-0.348) flush=0 (0-0) bpf=0 (0-0) busy=1.00 (1.00-1.01) calls_per_chunk=0 vcsw_per_chunk=0
# -> counts c=32768: runs=7 ok=7 mib_s=2546 (2470-2670) vs_shared=0.86 wall_ms=0.393 wall_us_per_chunk=12.3 extra_us=1.66
# ->    p: sent=32.0 (32.0-32.0) recv=64.0 (64.0-64.0) wait=0 (0-0) vcsw=0.0156 (0.0156-0.0156) cpu=0.394 (0.376-0.406) flush=31.1 (30.8-31.9) bpf=33740 (32816-34100) busy=1.00 (1.00-1.00) calls_per_chunk=3.00 vcsw_per_chunk=0.000488
# ->    c: sent=32.0 (32.0-32.0) recv=123 (86.8-128) wait=29.5 (11.4-31.9) vcsw=29.3 (11.2-31.9) cpu=0.291 (0.259-0.339) flush=31.6 (30.9-32.0) bpf=33173 (32768-33876) busy=0.722 (0.674-0.905) calls_per_chunk=4.84 vcsw_per_chunk=0.915
# -> shared c=65536: runs=7 ok=7 mib_s=2892 (2563-3079) vs_shared=1.0 wall_ms=0.346 wall_us_per_chunk=21.6
# ->    p: sent=0 (0-0) recv=0 (0-0) wait=0 (0-0) vcsw=0 (0-0) cpu=0.348 (0.326-0.391) flush=0 (0-0) bpf=0 (0-0) busy=1.00 (1.00-1.01) calls_per_chunk=0 vcsw_per_chunk=0
# ->    c: sent=0 (0-0) recv=0 (0-0) wait=16.0 (12.7-16.0) vcsw=0 (0-0) cpu=0.348 (0.326-0.391) flush=0 (0-0) bpf=0 (0-0) busy=1.00 (1.00-1.01) calls_per_chunk=0 vcsw_per_chunk=0
# -> counts c=65536: runs=7 ok=7 mib_s=2671 (2629-2845) vs_shared=0.92 wall_ms=0.374 wall_us_per_chunk=23.4 extra_us=1.79
# ->    p: sent=16.0 (16.0-16.0) recv=32.0 (32.0-32.0) wait=0 (0-0) vcsw=0.0156 (0.0156-0.0156) cpu=0.376 (0.354-0.382) flush=16.0 (15.7-16.0) bpf=65600 (65536-66908) busy=1.00 (1.00-1.01) calls_per_chunk=3.00 vcsw_per_chunk=0.000976
# ->    c: sent=16.0 (16.0-16.0) recv=63.9 (48.1-64.0) wait=15.9 (8.05-16.0) vcsw=15.9 (8.05-16.0) cpu=0.212 (0.209-0.294) flush=16.0 (15.7-16.0) bpf=65536 (65536-66775) busy=0.584 (0.558-0.836) calls_per_chunk=4.99 vcsw_per_chunk=0.997
```

</details>

Mọi lần chạy đều khớp hash (`ok=7` ở mọi dòng tổng kết). Bảng dưới lấy từ các dòng tổng kết, với min-max của 7 lần chạy trong ngoặc:

<div align="center">

| Cỡ đoạn `c` | `shared` (MiB/s) | `counts` (MiB/s) | `vs_shared` | `extra_us` (µs mỗi đoạn) | `vcsw_per_chunk` của consumer `counts` |
|:---|---:|---:|---:|---:|---:|
| 64 B | 2024 (1817-3313) | 47.0 (45.0-48.0) | 0.023 | 1.27 | 0.0000134 |
| 4 KiB | 3121 (2999-3269) | 1490 (1439-1520) | 0.48 | 1.37 | 0.147 |
| 8 KiB | 3062 (2988-3224) | 1942 (1789-2027) | 0.63 | 1.47 | 0.341 |
| 16 KiB | 3013 (2899-3171) | 2348 (2241-2454) | 0.78 | 1.47 | 0.552 |
| 32 KiB | 2944 (2882-3118) | 2546 (2470-2670) | 0.86 | 1.66 | 0.915 |
| 64 KiB | 2892 (2563-3079) | 2671 (2629-2845) | 0.92 | 1.79 | 0.997 |

</div>

- **Giá thêm đi theo tin nhắn, không theo byte.** Ở mọi cỡ đoạn, producer gọi 3 system call mỗi đoạn: một `send` và hai `recv` (`calls_per_chunk` 3.00 hay 3.01). Ở 64 B và 4 KiB, `counts` tốn thêm 1.27 và 1.37 µs mỗi đoạn, gần bằng nhau. Từ 8 KiB, phần thêm tăng dần tới 1.79 µs ở 64 KiB. Cùng lúc đó, consumer ngủ trước ngày càng nhiều đoạn, từ 0.341 tới 0.997 số đoạn. Lần đo PMU ở dưới cho thấy phần tăng này đi cùng việc consumer ngủ.
- **Đoạn lớn mới đáng.** Ở 64 B, giá tin nhắn gần như là toàn bộ thời gian của mỗi đoạn: `wall_us_per_chunk` là 1.30, so với 0.0302 của `shared`. Vì vậy `counts` chỉ đạt 47.0 MiB/s. Ở 64 KiB, cùng loại giá đó chia cho nhiều byte hơn, và `counts` đạt 0.92 tốc độ của `shared`.
- **Hai bản chờ theo hai cách.** Ở `shared`, consumer spin và chiếm CPU suốt lần chạy (`busy` 1.00, `vcsw` 0). Ở `counts`, consumer ngủ trong `recv`, và chỉ dùng CPU trong 0.929 thời gian chạy ở 4 KiB, 0.584 ở 64 KiB (`busy`).
- **`shared` nhanh nhất ở 4 KiB.** Trung vị giảm dần từ 3121 MiB/s ở 4 KiB xuống 2892 MiB/s ở 64 KiB. Khoảng min-max của hai cỡ kề nhau thì chồng lên nhau. Từ 4 KiB, consumer chờ trước gần mọi đoạn (`c_wait` gần bằng số đoạn mỗi MiB), nên producer là bên chậm và quyết định tốc độ.
- **Ở 64 B, producer của `counts` là bên phải chờ.** Mỗi MiB, producer có 48.8 lần ghi không chuyển được byte nào (`p_wait`). Consumer chỉ có 0.234 lần đọc như vậy (`c_wait`). Hai bên gom số đếm như nhau: một lần nhận được số đếm cộng trung bình 100 byte ở producer và 102 byte ở consumer (`bpf`). Cách gom số đếm vì vậy không quyết định bên nào phải chờ.

Lần đo thứ hai đếm sự kiện PMU để biết thời gian của mỗi bên đi đâu. `perf record` lấy mẫu sáu sự kiện của P-core trong hai process con, và `pmu.py` cộng mẫu riêng cho từng process. Số đếm vì vậy là số ước lượng: số mẫu nhân chu kỳ lấy mẫu (period), cộng qua 5 lần chạy. Mỗi lần chạy chuyển 1024 MiB để có đủ mẫu, trừ `counts` ở 64 B vẫn chuyển 64 MiB. Lấy mẫu làm chương trình chậm đi, nên MiB/s của lần đo này không dùng cho bảng trên. `throttled` là số lần kernel dừng một sự kiện vì vượt giới hạn tốc độ lấy mẫu. Con số này là 0 ở mọi chế độ, trừ `counts` ở 64 B với 1 lần.

Hai biến thể được tạo bằng `sed`, và Output in `diff` của từng cái. `swap` chỉ đổi CPU của hai bên: producer chạy trên CPU 4, consumer trên CPU 2. `poll` chỉ đổi cách chờ: bên không làm được gì gọi lại `recv` không chặn thay vì ngủ. Ở 4 KiB và 64 KiB chỉ consumer phải chờ, nên `poll` chỉ đổi cách chờ của consumer.

<div align="center">

| Cột | Sự kiện | Intel mô tả |
|:---|:---|:---|
| `cycles_u`, `cycles_k` | `cycles` ở user mode và kernel mode | Số chu kỳ của core |
| `instructions_u`, `instructions_k` | `instructions` ở user mode và kernel mode | Số lệnh chạy xong |
| `l1d_in` | [`l1d.replacement`](https://github.com/torvalds/linux/blob/v6.8/tools/perf/pmu-events/arch/x86/meteorlake/cache.json#L11) | *"Counts the number of cache lines replaced in L1 data cache."* |
| `l2_in` | [`l2_lines_in.all`](https://github.com/torvalds/linux/blob/v6.8/tools/perf/pmu-events/arch/x86/meteorlake/cache.json#L68) | *"L2 cache lines filling L2"* |

</div>

Phần `per_chunk` tính cho mỗi đoạn. `extra` là số chu kỳ mỗi đoạn mà producer của `counts` tốn hơn producer của `shared` ở cùng cỡ đoạn. Phần `per_KiB` tính cho mỗi KiB. `memmove_u` là phần `cycles_u` rơi vào `__memmove_avx_unaligned_erms` của glibc, hàm làm mọi lần chép vào và ra khỏi ring. `body_u` là phần còn lại: `fill`, `hash`, các vòng lặp, vòng spin và các hàm bọc system call của libc. Một line cho mỗi 64 byte là 16 line mỗi KiB. `ghz` là số chu kỳ của bên đó chia cho thời gian CPU của nó.

<details>
<summary>Code (pmu.sh)</summary>

```bash
#!/bin/bash
# PMU runs of pipe_speed and its two variants swap and poll, every run under
# the shared lab lock, 5 rounds of eleven modes, each round starting one mode
# later. perf record samples six events of the P-core PMU (cpu_core) in the
# two children: cycles and instructions in user (/u) and kernel (/k) mode,
# one sample per 1000003 cycles and per 2000003 instructions, and two cache
# events, one sample per 50021 lines: l1d.replacement (lines brought into
# the L1 data cache) and l2_lines_in.all (lines brought into L2). The long
# periods keep each event under the kernel's sample rate limit
# (perf_event_max_sample_rate, printed before and after). Each run keeps
# its perf.data in pmu/; its result line, with the program name in front,
# goes to pmu_runs.txt. b = 1024 MiB except counts at 64 B (64 MiB, as in
# run.sh). Build pipe_speed, swap and poll first, then run:
#   bash pmu.sh
lock=/tmp/lab.lock
echo "perf_event_paranoid=$(cat /proc/sys/kernel/perf_event_paranoid)"
echo "ac_online=$(cat /sys/class/power_supply/AC*/online)"
for c in 2 4; do
    d=/sys/devices/system/cpu/cpu${c}
    echo "cpu${c} governor=$(cat ${d}/cpufreq/scaling_governor)" \
         "epp=$(cat ${d}/cpufreq/energy_performance_preference)" \
         "smt_siblings=$(cat ${d}/topology/thread_siblings_list)"
done
echo "max_sample_rate_before=$(cat /proc/sys/kernel/perf_event_max_sample_rate)"
echo "loadavg_before=$(cut -d' ' -f1-3 /proc/loadavg)"
ev=cpu_core/cycles,period=1000003/u,cpu_core/cycles,period=1000003/k
ev=${ev},cpu_core/instructions,period=2000003/u,cpu_core/instructions,period=2000003/k
ev=${ev},cpu_core/l1d.replacement,period=50021/,cpu_core/l2_lines_in.all,period=50021/
mkdir -p pmu
: > pmu_runs.txt
modes=("pipe_speed shared 4096 1024" "pipe_speed shared 8192 1024" "pipe_speed shared 16384 1024"
       "pipe_speed shared 32768 1024" "pipe_speed shared 65536 1024"
       "pipe_speed counts 4096 1024" "pipe_speed counts 65536 1024"
       "poll counts 4096 1024" "poll counts 65536 1024"
       "pipe_speed counts 64 64" "swap counts 64 64")
for run in 1 2 3 4 5; do
    for i in 0 1 2 3 4 5 6 7 8 9 10; do
        m=(${modes[(i + run - 1) % 11]})
        f=pmu/${m[0]}_${m[1]}_${m[2]}_${run}.data
        line=$(flock "${lock}" timeout 60 perf record -q -o "${f}" -e "${ev}" -- \
               ./${m[0]} "${m[1]}" "${m[2]}" "${m[3]}" "${run}" 2>/dev/null)
        echo "prog=${m[0]} ${line}" | tee -a pmu_runs.txt
    done
done
echo "max_sample_rate_after=$(cat /proc/sys/kernel/perf_event_max_sample_rate)"
echo "loadavg_after=$(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (pmu.py)</summary>

```python
# Summarizes pmu_runs.txt and the perf.data files written by pmu.sh. For
# each program, design and c: the runs, how many passed the hash check, the
# median and min-max of MiB/s of these sampled runs, and throttled, the
# times the kernel stopped an event for exceeding the sample rate limit (0
# means no sample was lost that way). Then per side (p = producer, c =
# consumer; a process is the producer when it has samples in produce<>, the
# consumer when it has samples in consume<>) the event counts estimated as
# samples x period, summed over the runs: GHz = cycles (user + kernel) / CPU
# time of the side (its *_cpu column times b); per chunk the cycles and
# instructions in user and kernel mode and all cycles; per KiB the user
# cycles, split into memmove (glibc __memmove_*) and the rest (body: fill,
# hash, the loops, spinning, the libc system call wrappers), and the lines
# brought into L1d and into L2; the median waits per MiB and bytes per
# flush from the result lines. For
# the producer of counts (both programs), extra = its cycles per chunk minus
# those of the producer of pipe_speed shared at the same c. Run:
#   python3 pmu.py pmu_runs.txt
import collections
import statistics
import subprocess
import sys


def fmt(x):
    if x == 0:
        return "0"
    return f"{x:.0f}" if x >= 100 else f"{x:#.3g}"


def sampled(data):
    out = subprocess.run(["perf", "script", "-i", data, "-F", "pid,event,period,ip,sym"],
                         capture_output=True, text=True).stdout
    stats = subprocess.run(["perf", "report", "-i", data, "--stats"],
                           capture_output=True, text=True).stdout
    throttled = sum(int(s.split()[2]) for s in stats.splitlines()
                    if s.split()[:2] == ["THROTTLE", "events:"])
    side = {}
    counts = collections.Counter()
    for s in out.splitlines():
        w = s.split()
        if len(w) < 3:
            continue
        ev = w[2].split("/")[1].split(",")[0]
        mode = w[2].rstrip(":").split("/")[2]
        counts[(w[0], ev + "_" + mode if mode else ev)] += int(w[1])
        if ev == "cycles" and mode == "u" and "memmove" in s:
            counts[(w[0], "memmove_u")] += int(w[1])
        if "produce<" in s:
            side[w[0]] = "p"
        if "consume<" in s:
            side[w[0]] = "c"
    tot = collections.Counter()
    for (pid, ev), v in counts.items():
        if pid in side:
            tot[(side[pid], ev)] += v
    return tot, throttled


modes = {}
with open(sys.argv[1]) as f:
    for line in f:
        r = dict(kv.split("=", 1) for kv in line.split())
        modes.setdefault((r["prog"], r["design"], int(r["c"])), []).append(r)

res = {}
for (prog, design, c), g in modes.items():
    tot = collections.Counter()
    cpu_ms = collections.Counter()
    nbytes = 0
    throttled = 0
    for r in g:
        t, n = sampled(f"pmu/{prog}_{design}_{c}_{r['run']}.data")
        tot.update(t)
        throttled += n
        for s in ("p", "c"):
            cpu_ms[s] += float(r[s + "_cpu"]) * float(r["b_mib"])
        nbytes += float(r["b_mib"]) * 2**20
    res[(prog, design, c)] = (tot, cpu_ms, nbytes, throttled)

for (prog, design, c), g in modes.items():
    tot, cpu_ms, nbytes, throttled = res[(prog, design, c)]
    mib_s = [float(r["mib_s"]) for r in g]
    ok = sum(r["ok"] == "1" for r in g)
    b_mib = "/".join(sorted({r["b_mib"] for r in g}))
    print(f"{prog} {design} c={c} b_mib={b_mib}: runs={len(g)} ok={ok}"
          f" mib_s={fmt(statistics.median(mib_s))} ({fmt(min(mib_s))}-{fmt(max(mib_s))})"
          f" throttled={throttled}")
    chunks = nbytes / c
    kib = nbytes / 1024
    for s in ("p", "c"):
        cycles = tot[(s, "cycles_u")] + tot[(s, "cycles_k")]
        ghz = cycles / cpu_ms[s] / 1e6
        per_chunk = " ".join(f"{ev}={fmt(tot[(s, ev)] / chunks)}"
                             for ev in ("cycles_u", "cycles_k", "instructions_u", "instructions_k"))
        body = tot[(s, "cycles_u")] - tot[(s, "memmove_u")]
        per_kib = (f"cycles_u={fmt(tot[(s, 'cycles_u')] / kib)} memmove_u={fmt(tot[(s, 'memmove_u')] / kib)}"
                   f" body_u={fmt(body / kib)} l1d_in={fmt(tot[(s, 'l1d.replacement')] / kib)}"
                   f" l2_in={fmt(tot[(s, 'l2_lines_in.all')] / kib)}")
        extra = ""
        base = res.get(("pipe_speed", "shared", c))
        if s == "p" and design == "counts" and base:
            bt, _, bbytes, _ = base
            extra = f" extra={fmt(cycles / chunks - (bt[('p', 'cycles_u')] + bt[('p', 'cycles_k')]) / (bbytes / c))}"
        wait = statistics.median(float(r[s + "_wait"]) for r in g)
        bpf = statistics.median(float(r[s + "_bpf"]) for r in g)
        print(f"   {s}: ghz={ghz:.2f} per_chunk: {per_chunk} cycles={fmt(cycles / chunks)}{extra}"
              f" per_KiB: {per_kib} wait={fmt(wait)} bpf={fmt(bpf)}")
```

</details>

<details>
<summary>Output</summary>

```bash
sed -e 's/spawn(2, /spawn(4, /;t' -e 's/spawn(4, /spawn(2, /' pipe_speed.cpp > swap.cpp
diff pipe_speed.cpp swap.cpp
# -> 308c308
# -> <     pid_t pp = spawn(2, ready[1], go, pres[1], sv[1], [&](side &s) {
# -> ---
# -> >     pid_t pp = spawn(4, ready[1], go, pres[1], sv[1], [&](side &s) {
# -> 317c317
# -> <     pid_t cp = spawn(4, ready[1], go, cres[1], sv[0], [&](side &s) {
# -> ---
# -> >     pid_t cp = spawn(2, ready[1], go, cres[1], sv[0], [&](side &s) {
sed 's/wait() { flush_updates_from_peer(true); }/wait() { flush_updates_from_peer(false); }/' pipe_speed.cpp > poll.cpp
diff pipe_speed.cpp poll.cpp
# -> 201c201
# -> <     void wait() { flush_updates_from_peer(true); }
# -> ---
# -> >     void wait() { flush_updates_from_peer(false); }
g++ -std=c++17 -O2 -Wall -Wextra pipe_speed.cpp -o pipe_speed
g++ -std=c++17 -O2 -Wall -Wextra swap.cpp -o swap
g++ -std=c++17 -O2 -Wall -Wextra poll.cpp -o poll
bash pmu.sh
# -> perf_event_paranoid=1
# -> ac_online=1
# -> cpu2 governor=powersave epp=balance_performance smt_siblings=1-2
# -> cpu4 governor=powersave epp=balance_performance smt_siblings=3-4
# -> max_sample_rate_before=7000
# -> loadavg_before=5.00 4.67 4.07
# -> prog=pipe_speed design=shared c=4096 run=1 b_mib=1024 mib_s=2654 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0.0009766 c_wait=251 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.379 c_cpu=0.377 ok=1
# -> prog=pipe_speed design=shared c=8192 run=1 b_mib=1024 mib_s=2484 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=127 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.402 c_cpu=0.403 ok=1
# -> prog=pipe_speed design=shared c=16384 run=1 b_mib=1024 mib_s=2693 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=63.75 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.368 c_cpu=0.371 ok=1
# -> prog=pipe_speed design=shared c=32768 run=1 b_mib=1024 mib_s=2739 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=32 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.365 c_cpu=0.365 ok=1
# -> prog=pipe_speed design=shared c=65536 run=1 b_mib=1024 mib_s=2714 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=16 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.368 c_cpu=0.369 ok=1
# -> prog=pipe_speed design=counts c=4096 run=1 b_mib=1024 mib_s=1409 p_sent=256 c_sent=256 p_recv=512 c_recv=549 p_wait=0 c_wait=18.45 p_vcsw=0.0009766 c_vcsw=18.22 p_flush=184 c_flush=203 p_bpf=5690 c_bpf=5158 p_cpu=0.71 c_cpu=0.673 ok=1
# -> prog=pipe_speed design=counts c=65536 run=1 b_mib=1024 mib_s=2466 p_sent=16 c_sent=16 p_recv=32 c_recv=63.64 p_wait=0.0009766 c_wait=15.82 p_vcsw=0.001953 c_vcsw=15.8 p_flush=15.94 c_flush=15.94 p_bpf=65777 c_bpf=65769 p_cpu=0.404 c_cpu=0.266 ok=1
# -> prog=poll design=counts c=4096 run=1 b_mib=1024 mib_s=1419 p_sent=256 c_sent=256 p_recv=512 c_recv=1117 p_wait=0 c_wait=302 p_vcsw=0.0009766 c_vcsw=0 p_flush=149 c_flush=255 p_bpf=7043 c_bpf=4112 p_cpu=0.704 c_cpu=0.705 ok=1
# -> prog=poll design=counts c=65536 run=1 b_mib=1024 mib_s=2616 p_sent=16 c_sent=16 p_recv=32 c_recv=1051 p_wait=0 c_wait=509 p_vcsw=0.0009766 c_vcsw=0 p_flush=16 c_flush=16 p_bpf=65544 c_bpf=65540 p_cpu=0.382 c_cpu=0.382 ok=1
# -> prog=pipe_speed design=counts c=64 run=1 b_mib=64 mib_s=43 p_sent=16384 c_sent=16384 p_recv=32943 c_recv=32768 p_wait=63.59 c_wait=0 p_vcsw=66.17 c_vcsw=0.01562 p_flush=5328 c_flush=5169 p_bpf=197 c_bpf=203 p_cpu=22.8 c_cpu=23 ok=1
# -> prog=swap design=counts c=64 run=1 b_mib=64 mib_s=44 p_sent=16384 c_sent=16384 p_recv=32768 c_recv=32966 p_wait=0 c_wait=98.98 p_vcsw=0.03125 c_vcsw=93.58 p_flush=4327 c_flush=4495 p_bpf=242 c_bpf=233 p_cpu=22.9 c_cpu=22.7 ok=1
# -> prog=pipe_speed design=shared c=8192 run=2 b_mib=1024 mib_s=2801 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=127 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.357 c_cpu=0.357 ok=1
# -> prog=pipe_speed design=shared c=16384 run=2 b_mib=1024 mib_s=2829 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=63.73 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.353 c_cpu=0.354 ok=1
# -> prog=pipe_speed design=shared c=32768 run=2 b_mib=1024 mib_s=2812 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=31.97 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.356 c_cpu=0.356 ok=1
# -> prog=pipe_speed design=shared c=65536 run=2 b_mib=1024 mib_s=2734 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=15.94 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.366 c_cpu=0.366 ok=1
# -> prog=pipe_speed design=counts c=4096 run=2 b_mib=1024 mib_s=1435 p_sent=256 c_sent=256 p_recv=512 c_recv=552 p_wait=0 c_wait=20.12 p_vcsw=0.0009766 c_vcsw=19.84 p_flush=184 c_flush=206 p_bpf=5707 c_bpf=5093 p_cpu=0.696 c_cpu=0.661 ok=1
# -> prog=pipe_speed design=counts c=65536 run=2 b_mib=1024 mib_s=2539 p_sent=16 c_sent=16 p_recv=32 c_recv=63.9 p_wait=0 c_wait=15.95 p_vcsw=0.0009766 c_vcsw=15.95 p_flush=15.99 c_flush=15.99 p_bpf=65596 c_bpf=65592 p_cpu=0.394 c_cpu=0.251 ok=1
# -> prog=poll design=counts c=4096 run=2 b_mib=1024 mib_s=1436 p_sent=256 c_sent=256 p_recv=512 c_recv=1077 p_wait=0 c_wait=283 p_vcsw=0.0009766 c_vcsw=0 p_flush=152 c_flush=254 p_bpf=6911 c_bpf=4120 p_cpu=0.696 c_cpu=0.697 ok=1
# -> prog=poll design=counts c=65536 run=2 b_mib=1024 mib_s=2591 p_sent=16 c_sent=16 p_recv=32 c_recv=1030 p_wait=0 c_wait=499 p_vcsw=0.0009766 c_vcsw=0 p_flush=16 c_flush=16 p_bpf=65544 c_bpf=65536 p_cpu=0.386 c_cpu=0.386 ok=1
# -> prog=pipe_speed design=counts c=64 run=2 b_mib=64 mib_s=44 p_sent=16384 c_sent=16384 p_recv=33007 c_recv=32775 p_wait=84.3 c_wait=3.719 p_vcsw=79.81 c_vcsw=3.703 p_flush=6134 c_flush=5928 p_bpf=171 c_bpf=177 p_cpu=22.7 c_cpu=22.9 ok=1
# -> prog=swap design=counts c=64 run=2 b_mib=64 mib_s=43 p_sent=16384 c_sent=16384 p_recv=32768 c_recv=33041 p_wait=0 c_wait=136 p_vcsw=0.03125 c_vcsw=133 p_flush=4586 c_flush=4812 p_bpf=229 c_bpf=218 p_cpu=23.3 c_cpu=22.9 ok=1
# -> prog=pipe_speed design=shared c=4096 run=2 b_mib=1024 mib_s=2849 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0.5127 c_wait=245 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.351 c_cpu=0.351 ok=1
# -> prog=pipe_speed design=shared c=16384 run=3 b_mib=1024 mib_s=2836 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=63.8 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.353 c_cpu=0.353 ok=1
# -> prog=pipe_speed design=shared c=32768 run=3 b_mib=1024 mib_s=2812 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=31.99 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.356 c_cpu=0.356 ok=1
# -> prog=pipe_speed design=shared c=65536 run=3 b_mib=1024 mib_s=2691 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=16 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.372 c_cpu=0.372 ok=1
# -> prog=pipe_speed design=counts c=4096 run=3 b_mib=1024 mib_s=1394 p_sent=256 c_sent=256 p_recv=512 c_recv=550 p_wait=0 c_wait=18.77 p_vcsw=0.0009766 c_vcsw=18.41 p_flush=188 c_flush=208 p_bpf=5592 c_bpf=5052 p_cpu=0.717 c_cpu=0.684 ok=1
# -> prog=pipe_speed design=counts c=65536 run=3 b_mib=1024 mib_s=2509 p_sent=16 c_sent=16 p_recv=32 c_recv=63.94 p_wait=0 c_wait=15.97 p_vcsw=0.0009766 c_vcsw=15.96 p_flush=15.99 c_flush=15.99 p_bpf=65580 c_bpf=65576 p_cpu=0.399 c_cpu=0.255 ok=1
# -> prog=poll design=counts c=4096 run=3 b_mib=1024 mib_s=1433 p_sent=256 c_sent=256 p_recv=512 c_recv=1090 p_wait=0 c_wait=289 p_vcsw=0.0009766 c_vcsw=0 p_flush=151 c_flush=255 p_bpf=6964 c_bpf=4113 p_cpu=0.697 c_cpu=0.698 ok=1
# -> prog=poll design=counts c=65536 run=3 b_mib=1024 mib_s=2643 p_sent=16 c_sent=16 p_recv=32 c_recv=1029 p_wait=0 c_wait=499 p_vcsw=0.00293 c_vcsw=0.003906 p_flush=15.99 c_flush=15.99 p_bpf=65580 c_bpf=65568 p_cpu=0.378 c_cpu=0.378 ok=1
# -> prog=pipe_speed design=counts c=64 run=3 b_mib=64 mib_s=44 p_sent=16384 c_sent=16384 p_recv=32959 c_recv=32769 p_wait=57.38 c_wait=0.4062 p_vcsw=57.02 c_vcsw=0.4219 p_flush=4309 c_flush=4143 p_bpf=243 c_bpf=253 p_cpu=22.6 c_cpu=22.8 ok=1
# -> prog=swap design=counts c=64 run=3 b_mib=64 mib_s=43 p_sent=16384 c_sent=16384 p_recv=32768 c_recv=33031 p_wait=0 c_wait=131 p_vcsw=0.03125 c_vcsw=129 p_flush=4310 c_flush=4538 p_bpf=243 c_bpf=231 p_cpu=23.2 c_cpu=22.8 ok=1
# -> prog=pipe_speed design=shared c=4096 run=3 b_mib=1024 mib_s=2977 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=251 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.336 c_cpu=0.336 ok=1
# -> prog=pipe_speed design=shared c=8192 run=3 b_mib=1024 mib_s=2916 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=126 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.343 c_cpu=0.343 ok=1
# -> prog=pipe_speed design=shared c=32768 run=4 b_mib=1024 mib_s=2875 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=31.21 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.348 c_cpu=0.348 ok=1
# -> prog=pipe_speed design=shared c=65536 run=4 b_mib=1024 mib_s=2703 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=15.99 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.37 c_cpu=0.37 ok=1
# -> prog=pipe_speed design=counts c=4096 run=4 b_mib=1024 mib_s=1409 p_sent=256 c_sent=256 p_recv=512 c_recv=545 p_wait=0 c_wait=16.31 p_vcsw=0.0009766 c_vcsw=16.11 p_flush=196 c_flush=214 p_bpf=5337 c_bpf=4907 p_cpu=0.71 c_cpu=0.679 ok=1
# -> prog=pipe_speed design=counts c=65536 run=4 b_mib=1024 mib_s=2531 p_sent=16 c_sent=16 p_recv=32 c_recv=63.41 p_wait=0 c_wait=15.71 p_vcsw=0.0009766 c_vcsw=15.65 p_flush=15.97 c_flush=15.97 p_bpf=65668 c_bpf=65648 p_cpu=0.395 c_cpu=0.27 ok=1
# -> prog=poll design=counts c=4096 run=4 b_mib=1024 mib_s=1383 p_sent=256 c_sent=256 p_recv=512 c_recv=1156 p_wait=0 c_wait=322 p_vcsw=0.0009766 c_vcsw=0 p_flush=141 c_flush=255 p_bpf=7438 c_bpf=4110 p_cpu=0.723 c_cpu=0.723 ok=1
# -> prog=poll design=counts c=65536 run=4 b_mib=1024 mib_s=2604 p_sent=16 c_sent=16 p_recv=32 c_recv=1038 p_wait=0 c_wait=503 p_vcsw=0.0009766 c_vcsw=0 p_flush=15.99 c_flush=16 p_bpf=65560 c_bpf=65556 p_cpu=0.384 c_cpu=0.384 ok=1
# -> prog=pipe_speed design=counts c=64 run=4 b_mib=64 mib_s=43 p_sent=16384 c_sent=16384 p_recv=32887 c_recv=32768 p_wait=39.2 c_wait=0.125 p_vcsw=41.22 c_vcsw=0.125 p_flush=5556 c_flush=5447 p_bpf=189 c_bpf=193 p_cpu=23.3 c_cpu=23.4 ok=1
# -> prog=swap design=counts c=64 run=4 b_mib=64 mib_s=42 p_sent=16384 c_sent=16384 p_recv=32768 c_recv=33040 p_wait=0 c_wait=136 p_vcsw=0.03125 c_vcsw=128 p_flush=4745 c_flush=4968 p_bpf=221 c_bpf=211 p_cpu=23.9 c_cpu=23.4 ok=1
# -> prog=pipe_speed design=shared c=4096 run=4 b_mib=1024 mib_s=2840 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=251 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.352 c_cpu=0.352 ok=1
# -> prog=pipe_speed design=shared c=8192 run=4 b_mib=1024 mib_s=2791 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=127 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.358 c_cpu=0.358 ok=1
# -> prog=pipe_speed design=shared c=16384 run=4 b_mib=1024 mib_s=2678 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=63.72 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.37 c_cpu=0.374 ok=1
# -> prog=pipe_speed design=shared c=65536 run=5 b_mib=1024 mib_s=2498 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=16 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.4 c_cpu=0.4 ok=1
# -> prog=pipe_speed design=counts c=4096 run=5 b_mib=1024 mib_s=1351 p_sent=256 c_sent=256 p_recv=512 c_recv=545 p_wait=0 c_wait=16.55 p_vcsw=0.0009766 c_vcsw=16.27 p_flush=197 c_flush=215 p_bpf=5316 c_bpf=4882 p_cpu=0.74 c_cpu=0.709 ok=1
# -> prog=pipe_speed design=counts c=65536 run=5 b_mib=1024 mib_s=2344 p_sent=16 c_sent=16 p_recv=32 c_recv=63.77 p_wait=0 c_wait=15.88 p_vcsw=0.0009766 c_vcsw=15.88 p_flush=15.94 c_flush=15.95 p_bpf=65765 c_bpf=65753 p_cpu=0.427 c_cpu=0.271 ok=1
# -> prog=poll design=counts c=4096 run=5 b_mib=1024 mib_s=1261 p_sent=256 c_sent=256 p_recv=512 c_recv=1015 p_wait=0 c_wait=251 p_vcsw=0.001953 c_vcsw=0 p_flush=173 c_flush=253 p_bpf=6069 c_bpf=4139 p_cpu=0.792 c_cpu=0.793 ok=1
# -> prog=poll design=counts c=65536 run=5 b_mib=1024 mib_s=2239 p_sent=16 c_sent=16 p_recv=32.83 c_recv=854 p_wait=0.4141 c_wait=411 p_vcsw=0.0009766 c_vcsw=0 p_flush=15.97 c_flush=15.97 p_bpf=65668 c_bpf=65676 p_cpu=0.446 c_cpu=0.447 ok=1
# -> prog=pipe_speed design=counts c=64 run=5 b_mib=64 mib_s=39 p_sent=16384 c_sent=16384 p_recv=33024 c_recv=32768 p_wait=110 c_wait=0 p_vcsw=112 c_vcsw=0.03125 p_flush=4783 c_flush=4559 p_bpf=219 c_bpf=230 p_cpu=25.4 c_cpu=25.8 ok=1
# -> prog=swap design=counts c=64 run=5 b_mib=64 mib_s=41 p_sent=16384 c_sent=16384 p_recv=32768 c_recv=32947 p_wait=0 c_wait=89.7 p_vcsw=0.03125 c_vcsw=86.59 p_flush=4795 c_flush=4949 p_bpf=219 c_bpf=212 p_cpu=24.5 c_cpu=24.2 ok=1
# -> prog=pipe_speed design=shared c=4096 run=5 b_mib=1024 mib_s=2792 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=251 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.358 c_cpu=0.358 ok=1
# -> prog=pipe_speed design=shared c=8192 run=5 b_mib=1024 mib_s=2780 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=126 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.36 c_cpu=0.36 ok=1
# -> prog=pipe_speed design=shared c=16384 run=5 b_mib=1024 mib_s=2742 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=63.8 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.365 c_cpu=0.365 ok=1
# -> prog=pipe_speed design=shared c=32768 run=5 b_mib=1024 mib_s=2751 p_sent=0 c_sent=0 p_recv=0 c_recv=0 p_wait=0 c_wait=31.47 p_vcsw=0 c_vcsw=0 p_flush=0 c_flush=0 p_bpf=0 c_bpf=0 p_cpu=0.364 c_cpu=0.364 ok=1
# -> max_sample_rate_after=7000
# -> loadavg_after=5.25 4.88 4.25
python3 pmu.py pmu_runs.txt
# -> pipe_speed shared c=4096 b_mib=1024: runs=5 ok=5 mib_s=2840 (2654-2977) throttled=0
# ->    p: ghz=3.77 per_chunk: cycles_u=5177 cycles_k=49.6 instructions_u=9811 instructions_k=30.5 cycles=5227 per_KiB: cycles_u=1294 memmove_u=21.2 body_u=1273 l1d_in=16.3 l2_in=16.5 wait=0 bpf=0
# ->    c: ghz=4.02 per_chunk: cycles_u=5521 cycles_k=44.3 instructions_u=2733 instructions_k=22.9 cycles=5565 per_KiB: cycles_u=1380 memmove_u=403 body_u=977 l1d_in=17.0 l2_in=18.3 wait=251 bpf=0
# -> pipe_speed shared c=8192 b_mib=1024: runs=5 ok=5 mib_s=2791 (2484-2916) throttled=0
# ->    p: ghz=3.80 per_chunk: cycles_u=10703 cycles_k=107 instructions_u=19531 instructions_k=61.0 cycles=10809 per_KiB: cycles_u=1338 memmove_u=63.5 body_u=1274 l1d_in=16.3 l2_in=16.4 wait=0 bpf=0
# ->    c: ghz=4.05 per_chunk: cycles_u=11418 cycles_k=91.6 instructions_u=5347 instructions_k=45.8 cycles=11510 per_KiB: cycles_u=1427 memmove_u=413 body_u=1014 l1d_in=16.6 l2_in=17.3 wait=127 bpf=0
# -> pipe_speed shared c=16384 b_mib=1024: runs=5 ok=5 mib_s=2742 (2678-2836) throttled=0
# ->    p: ghz=3.88 per_chunk: cycles_u=21710 cycles_k=220 instructions_u=38971 instructions_k=122 cycles=21930 per_KiB: cycles_u=1357 memmove_u=71.5 body_u=1285 l1d_in=16.4 l2_in=16.4 wait=0 bpf=0
# ->    c: ghz=3.93 per_chunk: cycles_u=22113 cycles_k=177 instructions_u=10565 instructions_k=91.6 cycles=22290 per_KiB: cycles_u=1382 memmove_u=394 body_u=988 l1d_in=16.5 l2_in=16.9 wait=63.8 bpf=0
# -> pipe_speed shared c=32768 b_mib=1024: runs=5 ok=5 mib_s=2812 (2739-2875) throttled=0
# ->    p: ghz=3.98 per_chunk: cycles_u=44061 cycles_k=409 instructions_u=77881 instructions_k=244 cycles=44470 per_KiB: cycles_u=1377 memmove_u=73.1 body_u=1304 l1d_in=22.5 l2_in=16.3 wait=0 bpf=0
# ->    c: ghz=4.04 per_chunk: cycles_u=44830 cycles_k=366 instructions_u=21118 instructions_k=183 cycles=45197 per_KiB: cycles_u=1401 memmove_u=293 body_u=1108 l1d_in=33.6 l2_in=16.6 wait=32.0 bpf=0
# -> pipe_speed shared c=65536 b_mib=1024: runs=5 ok=5 mib_s=2703 (2498-2734) throttled=0
# ->    p: ghz=3.87 per_chunk: cycles_u=89722 cycles_k=928 instructions_u=155640 instructions_k=610 cycles=90650 per_KiB: cycles_u=1402 memmove_u=113 body_u=1288 l1d_in=63.8 l2_in=16.2 wait=0 bpf=0
# ->    c: ghz=4.02 per_chunk: cycles_u=93506 cycles_k=806 instructions_u=42285 instructions_k=366 cycles=94312 per_KiB: cycles_u=1461 memmove_u=232 body_u=1229 l1d_in=48.6 l2_in=16.5 wait=16.0 bpf=0
# -> pipe_speed counts c=4096 b_mib=1024: runs=5 ok=5 mib_s=1409 (1351-1435) throttled=0
# ->    p: ghz=3.86 per_chunk: cycles_u=5585 cycles_k=5180 instructions_u=9918 instructions_k=6541 cycles=10764 extra=5537 per_KiB: cycles_u=1396 memmove_u=34.9 body_u=1361 l1d_in=25.7 l2_in=31.2 wait=0 bpf=5592
# ->    c: ghz=3.39 per_chunk: cycles_u=3880 cycles_k=5145 instructions_u=2762 instructions_k=7063 cycles=9026 per_KiB: cycles_u=970 memmove_u=355 body_u=615 l1d_in=29.1 l2_in=31.9 wait=18.4 bpf=5052
# -> pipe_speed counts c=65536 b_mib=1024: runs=5 ok=5 mib_s=2509 (2344-2539) throttled=0
# ->    p: ghz=3.90 per_chunk: cycles_u=89966 cycles_k=8496 instructions_u=155762 instructions_k=7959 cycles=98462 extra=7813 per_KiB: cycles_u=1406 memmove_u=105 body_u=1301 l1d_in=68.8 l2_in=18.4 wait=0 bpf=65668
# ->    c: ghz=3.26 per_chunk: cycles_u=43250 cycles_k=10254 instructions_u=41260 instructions_k=13867 cycles=53504 per_KiB: cycles_u=676 memmove_u=148 body_u=528 l1d_in=54.9 l2_in=18.6 wait=15.9 bpf=65648
# -> poll counts c=4096 b_mib=1024: runs=5 ok=5 mib_s=1419 (1261-1436) throttled=0
# ->    p: ghz=3.82 per_chunk: cycles_u=5597 cycles_k=5186 instructions_u=9912 instructions_k=6508 cycles=10783 extra=5557 per_KiB: cycles_u=1399 memmove_u=35.9 body_u=1363 l1d_in=25.2 l2_in=29.6 wait=0 bpf=6964
# ->    c: ghz=3.57 per_chunk: cycles_u=4237 cycles_k=5842 instructions_u=2917 instructions_k=8420 cycles=10078 per_KiB: cycles_u=1059 memmove_u=390 body_u=669 l1d_in=26.6 l2_in=32.9 wait=289 bpf=4113
# -> poll counts c=65536 b_mib=1024: runs=5 ok=5 mib_s=2604 (2239-2643) throttled=0
# ->    p: ghz=3.89 per_chunk: cycles_u=89636 cycles_k=6555 instructions_u=155762 instructions_k=6982 cycles=96192 extra=5542 per_KiB: cycles_u=1401 memmove_u=101 body_u=1299 l1d_in=68.0 l2_in=17.6 wait=0 bpf=65560
# ->    c: ghz=3.49 per_chunk: cycles_u=52466 cycles_k=33838 instructions_u=45557 instructions_k=60693 cycles=86304 per_KiB: cycles_u=820 memmove_u=183 body_u=637 l1d_in=52.6 l2_in=19.2 wait=499 bpf=65556
# -> pipe_speed counts c=64 b_mib=64: runs=5 ok=5 mib_s=43.0 (39.0-44.0) throttled=1
# ->    p: ghz=3.70 per_chunk: cycles_u=417 cycles_k=4863 instructions_u=317 instructions_k=6632 cycles=5280 per_KiB: cycles_u=6674 memmove_u=146 body_u=6528 l1d_in=537 l2_in=568 wait=63.6 bpf=197
# ->    c: ghz=3.53 per_chunk: cycles_u=391 cycles_k=4689 instructions_u=206 instructions_k=6567 cycles=5080 per_KiB: cycles_u=6256 memmove_u=162 body_u=6094 l1d_in=521 l2_in=567 wait=0.125 bpf=203
# -> swap counts c=64 b_mib=64: runs=5 ok=5 mib_s=43.0 (41.0-44.0) throttled=0
# ->    p: ghz=3.55 per_chunk: cycles_u=414 cycles_k=4696 instructions_u=316 instructions_k=6573 cycles=5110 per_KiB: cycles_u=6631 memmove_u=168 body_u=6464 l1d_in=519 l2_in=565 wait=0 bpf=229
# ->    c: ghz=3.72 per_chunk: cycles_u=393 cycles_k=4874 instructions_u=207 instructions_k=6663 cycles=5267 per_KiB: cycles_u=6281 memmove_u=204 body_u=6076 l1d_in=545 l2_in=566 wait=131 bpf=218
```

</details>

- **Phần thêm ở 64 KiB là giá đánh thức consumer.** Ở bản `poll`, consumer không ngủ. Producer khi đó tốn thêm 5557 chu kỳ mỗi đoạn ở 4 KiB và 5542 ở 64 KiB, gần như bằng nhau (`extra`). Ở bản thường, consumer ngủ trước gần mọi đoạn 64 KiB, và phần thêm lên 7813 chu kỳ. Phần lớn phần chênh nằm trong kernel: producer tốn 8496 chu kỳ kernel mỗi đoạn, so với 6555 ở bản `poll`. `poll` chỉ bỏ việc consumer ngủ, nên phần chênh khớp với việc `send` của producer phải đánh thức consumer. perf không có symbol của kernel trên máy đo, nên lab không chỉ ra được hàm nào tốn các chu kỳ đó.
- **Từ 32 KiB, `src` không còn nằm gọn trong L1d.** Lần đo đầu in cỡ cache: mỗi P-core có L1d 48 KiB và L2 2048 KiB, chỉ chia với SMT sibling của nó. Tới 16 KiB, producer của `shared` đưa vào L1d 16.3-16.4 line mỗi KiB, khớp với mỗi line của ring vào L1d một lần. Ở 32 KiB con số này là 22.5, ở 64 KiB là 63.8. Con số 63.8 khớp với line của ring một lần cộng line của `src` ba lần, mỗi lượt qua `src` một lần: `fill` ghi, `hash` đọc, `memcpy` đọc. `src` 64 KiB không vừa L1d 48 KiB, nên mỗi lượt lại lấy nó từ L2. `l2_in` giữ ở 16.2-16.5 ở mọi cỡ đoạn, khớp với việc chỉ line của ring đến L2 từ ngoài core.
- **Phần chậm thêm nằm trong `memmove`.** Chu kỳ user mỗi KiB của producer tăng từ 1294 ở 4 KiB lên 1402 ở 64 KiB. Phần `memmove_u` tăng từ 21.2 lên 113, còn `body_u`, gồm `fill` và `hash`, gần như giữ nguyên (1273 và 1288). Bước đầu, từ 4 lên 8 KiB, không đi kèm line nào thêm. `memmove_u` tăng từ 21.2 lên 63.5, trong khi `l1d_in` vẫn là 16.3 và `l2_in` là 16.5 và 16.4. Lab không tìm ra nguyên nhân của bước này.
- **Ở 64 B, bên phải chờ đi theo CPU, không theo vai trò.** Mỗi đoạn, producer chạy 317 lệnh ở user mode và 6632 lệnh ở kernel mode, consumer chạy 206 và 6567. Producer trên CPU 2 chạy ở 3.70 GHz, consumer trên CPU 4 ở 3.53 GHz, và producer phải chờ (`wait` 63.6 mỗi MiB, consumer 0.125). Ở bản `swap`, producer trên CPU 4 chạy ở 3.55 GHz, consumer trên CPU 2 ở 3.72 GHz, và giờ consumer phải chờ (131 mỗi MiB, producer 0). Đồng hồ thấp không phải tính chất cố định của CPU 4. Ở `shared` 4 KiB, consumer spin trên CPU 4 chạy ở 4.02 GHz, còn producer trên CPU 2 ở 3.77 GHz. Lab không cho thấy vì sao CPU 4 chạy chậm hơn trong các lần đo ở 64 B.

Các con số là của mô hình, không phải của Chromium. Portal của ipcz không phải socket, và giá của một parcel ipcz không được đo. Mô hình không có `lock_` của mỗi đầu, không có lúc một đầu đóng, và phần đo tốc độ không có số đếm sai nào. Sáu cỡ đoạn là đầu vào của mô hình, không phải cỡ network process thật sự ghi. `shared` ở 64 B dao động rộng nhất, 1817-3313 MiB/s. Lần chạy nhanh nhất cũng là lần consumer ít thấy ring rỗng nhất (`c_wait` 153 mỗi MiB, trung vị 875), và lab không đo thêm để biết vì sao.

## 9. Sai lầm thường gặp

- **Khai báo chỉ số là `uint32_t` thường.** Compiler giả định không thread nào khác ghi chỉ số. Ở lab, vòng chờ của producer thành lệnh `jmp` về chính nó, còn consumer bỏ hẳn phép kiểm rỗng và đọc ô mà không chờ producer. Lớp ring với cùng lỗi đó chạy đúng ở lab, nhưng ThreadSanitizer vẫn báo 3 data race (mục 3.2). Dùng `std::atomic<uint32_t>`.
- **Bỏ release hay acquire vì chạy trên x86-64 vẫn đúng.** Trên x86-64, mã máy gần như không đổi, và 5 lần chạy của mỗi bản không sai phần tử nào. ThreadSanitizer vẫn báo race ở 10 trên 10 lần chạy, và trên ARM64 `stlr`, `ldar` thành `str`, `ldr` (mục 3.3). Giữ cả hai cặp, và chạy thử dưới ThreadSanitizer.
- **Gọi `pop()` khi `front()` chưa trả về phần tử.** `head` vượt qua `tail_copy_`, và phép so `tail_copy_ == h` không bao giờ khớp lại. Từ đó về sau, consumer tin bản sao cũ. Ở lab mục 4.1, `front()` trả một ô ở cả bảy lần gọi, kể cả trên ring rỗng. Sau một lần push, `gone` là 7 trong khi `made` chỉ là 1. folly so bằng `>=` vì đúng lý do này. Chỉ gọi `pop()` sau khi `front()` trả về một phần tử, hoặc dùng `try_pop`.
- **Đặt bản sao chỉ số vào line của bên kia.** Mỗi lần dùng bản sao lại kéo line của bên kia về. Ở lab, ring chậm từ 8.2 ns lên 27.4 ns mỗi phần tử, chậm hơn cả hai ring không có bản sao (mục 5.1). Đặt mỗi bản sao cạnh chỉ số của chính thread dùng nó, hoặc ở một line riêng như `copies_apart`.
- **Đặt `cap`, `mask`, `slots` chung line với `tail`.** Mỗi pop đọc các trường này từ line mà mỗi push ghi. Ở lab, ring chậm từ 8.2 ns lên 16.0 ns mỗi phần tử (mục 5.1). Để các trường chỉ đọc ở một line riêng.
- **Gom lô ở producer khi phần tử đến thưa.** Phần tử phải chờ đủ lô mới được công bố. Với một phần tử mỗi $T = 1000$ ns, lô 8 phần tử làm độ trễ trung bình tăng 3528 ns, lô 64 phần tử tăng 31596 ns (mục 6). Chỉ gom lô khi phần tử đến dày, hoặc gửi lô chưa đủ khi đã chờ quá một ngưỡng thời gian.
- **Cho consumer ngủ trên futex mà chỉ dùng release và acquire.** Hai bên có thể cùng đọc giá trị cũ, và bên ngủ không được đánh thức. Khi consumer chờ bận ngẫu nhiên 0 tới 1000 ns trước mỗi lần pop, lab mất 35645 lần đánh thức trong 1000000 lượt. Fence chỉ ở consumer vẫn mất 2204 lần, chỉ ở producer mất 1170 lần (mục 7.1). Đặt fence `seq_cst` giữa lần ghi và lần đọc ở cả hai bên, hoặc dùng `wait()` và `notify_one()` của C++20.
- **Thêm `pause` vào vòng spin để tiết kiệm CPU.** `pause` không làm thread rời CPU. Ở lab, consumer vẫn tốn 49959 ns CPU cho mỗi khoảng 50 µs, còn trung vị độ trễ tăng từ 199 lên 300 ns (mục 7.2). Khoảng chờ dài thì cho thread ngủ.

## 10. Tóm tắt nhanh (cheat sheet)

- **Sở hữu ô.** `0 <= tail - head <= cap`. Consumer sở hữu `[head, tail)`, producer sở hữu `[tail, head + cap)`. Ghi `tail` chuyển một ô sang consumer, ghi `head` trả một ô về producer (mục 2.1).
- **Lớp ring.** Ô là bộ nhớ thô: push dựng phần tử bằng placement new, pop hủy nó. `front()` rồi `pop()` cho consumer dùng phần tử tại chỗ. Copy và move trong lô phải `noexcept`. `cap` là lũy thừa của 2. Lớp chỉ dùng giữa các thread của một process (mục 2.2).
- **Memory order.** Chỉ số của mình đọc `relaxed`, chỉ số bên kia đọc `acquire`, chỉ số của mình ghi `release`. Chỉ số phải là `std::atomic`. Kiểm bằng ThreadSanitizer, vì chạy thử trên x86-64 không lộ lỗi thiếu order (mục 3).
- **Bản sao chỉ số.** Kiểm đầy và rỗng bằng bản sao, chỉ đọc chỉ số thật khi bản sao báo đầy hay rỗng. Bản sao cũ chỉ báo thiếu chỗ, không báo thừa. Bản sao bớt lần đọc của bên chậm, còn bên nhanh vẫn đọc lại ở mỗi lần thử (mục 4).
- **Bố cục.** Ba line: trường chỉ đọc, nhóm của producer (`tail_`, `head_copy_`), nhóm của consumer (`head_`, `tail_copy_`). Khi hai bên chạy hết tốc độ, cho mỗi bản sao một line riêng thì nhanh hơn: 2.90 so với 8.2 ns mỗi phần tử. Đổi lại, ring chiếm 320 thay vì 192 byte. Ở lab, khoảng cách 64 byte là đủ, 128 byte không nhanh hơn (mục 4.2 và 5).
- **Theo lô.** Một lần ghi chỉ số cho cả lô: từ 4.65 ns của `try_push` và `try_pop` xuống 1.18 ns mỗi phần tử với lô 256. Lô ở producer cộng vào độ trễ trung bình $(k-1)/2$ lần thời gian giữa hai phần tử (mục 6).
- **Chờ.** Spin cho độ trễ thấp nhất nhưng giữ trọn CPU, và `pause` không đổi điều đó. Ngủ thì dùng cờ `waiting` với futex và fence `seq_cst` ở cả hai bên, vì fence ở một bên vẫn mất lần đánh thức. Hoặc dùng `wait()` và `notify_one()` của C++20 (mục 7).
- **Giữa hai process.** Mojo data pipe để byte trong shared memory và chỉ số ở riêng mỗi đầu. Tiến độ đi bằng số đếm 32 bit. Số đếm nhận được và trạng thái của một đầu được chuyển sang process khác đều bị kiểm. Mỗi đoạn tốn thêm một tin nhắn mỗi chiều, cộng một lần đánh thức khi bên kia ngủ, nên đoạn lớn mới đáng (mục 8).

## 11. Nguồn tham khảo

- E. Rigtorp, *SPSCQueue v1.1*, 2021, mã nguồn. [`include/rigtorp/SPSCQueue.h`, dòng 158-180](https://github.com/rigtorp/SPSCQueue/blob/v1.1/include/rigtorp/SPSCQueue.h#L158-L180) (`front()` và `pop()`), [dòng 203-204](https://github.com/rigtorp/SPSCQueue/blob/v1.1/include/rigtorp/SPSCQueue.h#L203-L204) (đệm hai đầu mảng ô) và [dòng 215-221](https://github.com/rigtorp/SPSCQueue/blob/v1.1/include/rigtorp/SPSCQueue.h#L215-L221) (mỗi chỉ số và mỗi bản sao một line riêng).
- Meta, *folly v2026.10.05.00*, 2026, mã nguồn. [`folly/ProducerConsumerQueue.h`, dòng 81-88](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/ProducerConsumerQueue.h#L81-L88) (bản sao chỉ số luôn là ước lượng thấp), [dòng 86-88](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/ProducerConsumerQueue.h#L86-L88) (lần đọc chỉ số thật là hiếm) và [dòng 93-99](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/ProducerConsumerQueue.h#L93-L99) (so bằng `>=`). [`ProducerConsumerQueue.h`, dòng 173-184](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/ProducerConsumerQueue.h#L173-L184) (`sizeGuess()`), [dòng 204-210](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/ProducerConsumerQueue.h#L204-L210) và [dòng 270-271](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/ProducerConsumerQueue.h#L270-L271) (`Side`). [`folly/lang/Align.h`, dòng 172-187](https://github.com/facebook/folly/blob/v2026.10.05.00/folly/lang/Align.h#L172-L187) (khoảng cách 128 byte).
- P. P. C. Lee, T. Bu, G. Chandranmenon, *A Lock-Free, Cache-Efficient Multi-Core Synchronization Mechanism for Line-Rate Network Traffic Monitoring*, IPDPS 2010, mục II-B, trang 4-5 (bản sao `localRead`, `localWrite` và cập nhật chỉ số theo lô). [cse.cuhk.edu.hk](https://www.cse.cuhk.edu.hk/~pclee/www/pubs/ipdps10.pdf)
- Linux kernel, *Linux v6.8*, 2024, mã nguồn và tài liệu. [`kernel/events/ring_buffer.c`, dòng 83-108](https://github.com/torvalds/linux/blob/v6.8/kernel/events/ring_buffer.c#L83-L108) (bốn rào của ring perf). [`Documentation/memory-barriers.txt`, dòng 475-481](https://github.com/torvalds/linux/blob/v6.8/Documentation/memory-barriers.txt#L475-L481) và [dòng 490-496](https://github.com/torvalds/linux/blob/v6.8/Documentation/memory-barriers.txt#L490-L496) (lock là ACQUIRE, unlock là RELEASE), [dòng 686-687](https://github.com/torvalds/linux/blob/v6.8/Documentation/memory-barriers.txt#L686-L687) và [dòng 713-719](https://github.com/torvalds/linux/blob/v6.8/Documentation/memory-barriers.txt#L713-L719) (control dependency), [dòng 2007-2024](https://github.com/torvalds/linux/blob/v6.8/Documentation/memory-barriers.txt#L2007-L2024) (thứ tự quanh ACQUIRE và RELEASE). [`io_uring/sqpoll.c`, dòng 280-302](https://github.com/torvalds/linux/blob/v6.8/io_uring/sqpoll.c#L280-L302) (`IORING_SQ_NEED_WAKEUP`). [`io_uring/io_uring.c`, dòng 3644-3645](https://github.com/torvalds/linux/blob/v6.8/io_uring/io_uring.c#L3644-L3645) (`IORING_ENTER_SQ_WAKEUP`). [`kernel/futex/waitwake.c`, dòng 16-21](https://github.com/torvalds/linux/blob/v6.8/kernel/futex/waitwake.c#L16-L21) (`futex_wait()` đọc lại giá trị dưới lock). [`net/unix/af_unix.c`, dòng 1972](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1972), [dòng 2097](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2097), [dòng 2307-2324](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2307-L2324), [dòng 2326-2335](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2326-L2335), [dòng 2364-2369](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2364-L2369), [dòng 2412](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2412) và [dòng 2459-2471](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2459-L2471) (gửi và nhận trên socket `SOCK_SEQPACKET`). [`net/core/skbuff.c`, dòng 3859-3866](https://github.com/torvalds/linux/blob/v6.8/net/core/skbuff.c#L3859-L3866) (`skb_queue_tail()`). [`net/core/datagram.c`, dòng 263-266](https://github.com/torvalds/linux/blob/v6.8/net/core/datagram.c#L263-L266) (lấy `sk_buff` dưới lock của hàng đợi). [`drivers/idle/intel_idle.c`, dòng 921-948](https://github.com/torvalds/linux/blob/v6.8/drivers/idle/intel_idle.c#L921-L948) và [dòng 1532](https://github.com/torvalds/linux/blob/v6.8/drivers/idle/intel_idle.c#L1532) (độ trễ thoát của các trạng thái nghỉ). [`tools/perf/pmu-events/arch/x86/meteorlake/cache.json`](https://github.com/torvalds/linux/blob/v6.8/tools/perf/pmu-events/arch/x86/meteorlake/cache.json), [`memory.json`](https://github.com/torvalds/linux/blob/v6.8/tools/perf/pmu-events/arch/x86/meteorlake/memory.json) và [`pipeline.json`](https://github.com/torvalds/linux/blob/v6.8/tools/perf/pmu-events/arch/x86/meteorlake/pipeline.json) (tên và mô tả các sự kiện PMU).
- J. Axboe, *liburing 2.2*, 2022, mã nguồn. [`src/queue.c`, dòng 21-25](https://github.com/axboe/liburing/blob/liburing-2.2/src/queue.c#L21-L25) (fence trước khi đọc cờ). [`src/include/liburing/barrier.h`, dòng 77-78](https://github.com/axboe/liburing/blob/liburing-2.2/src/include/liburing/barrier.h#L77-L78) (`io_uring_smp_mb()`).
- DPDK, *DPDK v23.11*, 2023, mã nguồn. [`lib/ring/rte_ring_core.h`, dòng 68-70](https://github.com/DPDK/dpdk/blob/v23.11/lib/ring/rte_ring_core.h#L68-L70) (cặp `head`, `tail` của mỗi phía), [dòng 131-136](https://github.com/DPDK/dpdk/blob/v23.11/lib/ring/rte_ring_core.h#L131-L136) (`prod`) và [dòng 140-145](https://github.com/DPDK/dpdk/blob/v23.11/lib/ring/rte_ring_core.h#L140-L145) (`cons`). [`lib/ring/rte_ring_elem_pvt.h`, dòng 329-336](https://github.com/DPDK/dpdk/blob/v23.11/lib/ring/rte_ring_elem_pvt.h#L329-L336) (công bố cả burst bằng một lần cập nhật `tail`).
- GNU Project, *GCC 11.4 libstdc++*, 2023, mã nguồn. [`include/bits/atomic_wait.h`, dòng 145-178](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/atomic_wait.h#L145-L178) (kiểm 16 lần trước khi ngủ), [dòng 210-211](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/atomic_wait.h#L210-L211) và [dòng 218-223](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/atomic_wait.h#L218-L223) (bộ đếm thread đang chờ, cộng và đọc bằng `seq_cst`), [dòng 236-237](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/atomic_wait.h#L236-L237) (chỉ gọi `FUTEX_WAKE` khi có thread đang chờ).
- GNU Project, *Using the GNU Compiler Collection, GCC 11.4*, 2023, mục Options That Control Optimization. [`-ffinite-loops`](https://gcc.gnu.org/onlinedocs/gcc-11.4.0/gcc/Optimize-Options.html#index-ffinite-loops)
- R. Smith (biên tập), N4861, *Working Draft, Standard for Programming Language C++*, 2020. [[dcl.type.cv]](https://timsong-cpp.github.io/cppwp/n4861/dcl.type.cv#4) đoạn 4 (sửa một đối tượng const là undefined behavior). [[atomics.types.operations]](https://timsong-cpp.github.io/cppwp/n4861/atomics.types.operations#4) đoạn 4 (`is_always_lock_free`), [đoạn 30](https://timsong-cpp.github.io/cppwp/n4861/atomics.types.operations#30) (`wait()`) và [đoạn 32](https://timsong-cpp.github.io/cppwp/n4861/atomics.types.operations#32) (`notify_one()`). [[atomics.wait]](https://timsong-cpp.github.io/cppwp/n4861/atomics.wait#4) đoạn 4 (điều kiện để lần chờ "eligible to be unblocked"). [[hardware.interference]](https://timsong-cpp.github.io/cppwp/n4861/hardware.interference#1) đoạn 1 (`hardware_destructive_interference_size`).
- Intel, *Intel 64 and IA-32 Architectures Software Developer's Manual, Volume 2B*, 253667-093US, 2026, mục PAUSE (Spin Loop Hint). [intel.com](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html)
- Intel, *Intel 64 and IA-32 Architectures Optimization Reference Manual, Volume 1*, 248966-051US, 2026, mục 2.7.4 (độ trễ của `PAUSE`, chờ giữ CPU hay nhường cho hệ điều hành) và 3.7.3 (L2 Streamer). Mục 11.3.1 và User/Source Coding Rule 18 (biến đồng bộ cách nhau 128 byte hay ở line riêng), mục 11.4.6 (chỗ đặt biến đồng bộ). [cdrdv2.intel.com](https://cdrdv2.intel.com/v1/dl/getContent/671488)
- Chromium, *Chromium 155.0.8059.39*, 2026, mã nguồn và tài liệu. [`mojo/README.md`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/README.md#25) (Mojo và data pipe). [`third_party/ipcz/README.md`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/ipcz/README.md#4) và [`third_party/ipcz/include/ipcz/ipcz.h`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/third_party/ipcz/include/ipcz/ipcz.h#21) (ipcz, portal, parcel). [`mojo/core/core_ipcz.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/core_ipcz.cc#395) (cỡ của data pipe). [`mojo/core/ipcz_driver/data_pipe.h`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.h#30), [`data_pipe.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/data_pipe.cc#47), [`ring_buffer.h`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/ring_buffer.h#23) và [`ring_buffer.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/ring_buffer.cc#93) (data pipe). [`services/network/public/mojom/url_loader.mojom`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/services/network/public/mojom/url_loader.mojom#72), [`services/network/url_loader.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/services/network/url_loader.cc#1215) và [`services/network/public/cpp/loading_params.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/services/network/public/cpp/loading_params.cc#15) (body của response, cỡ pipe).
