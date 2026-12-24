# Ring buffer (circular buffer)

> Note này đọc sau [producer-consumer.md](../producer-consumer.md). Mục 2.1 của note đó dùng ring buffer làm bộ đệm có giới hạn (bounded buffer) với ba biến `head`, `tail`, `count`. Lời giải ở mục 3 của note đó bảo vệ cả ba bằng một mutex. Note này đi vào chính cấu trúc đó: cách phân biệt đầy với rỗng, chỉ số chạy tự do (free-running index), đọc ghi cả lô, việc phải làm khi ring đầy, và điều kiện để bỏ được mutex. Mục 5 cần thêm [atomic.md](../../atomic/atomic.md) và cặp release, acquire của [memory-order.md](../../memory-order/memory-order.md). Mục 6.2 dùng số đo của [mesi.md](../../../memory/cache/coherence/mesi/mesi.md). Bốn loại ring theo số producer và consumer có note riêng trong `multithread/producer-consumer/ring-buffer/types/`. Ring SPSC nằm ở [spsc.md](types/spsc/spsc.md), ring MPSC ở [mpsc.md](types/mpsc/mpsc.md), hai loại còn lại sẽ viết sau.
>
> Điều đáng ngạc nhiên nhất: một ring chạy đúng suốt $2^{32}$ lần push đầu vẫn có thể hỏng ngay sau đó. Ring 6 ô dùng chỉ số `uint32_t` chạy tự do. Ngay sau khi chỉ số tràn qua $2^{32}$, ring ghi đè 3 bản ghi chưa đọc, trong khi phép kiểm đầy và rỗng vẫn đúng. Ở tốc độ một triệu push mỗi giây, lỗi đó chỉ hiện ra sau khoảng 72 phút chạy. Cùng chương trình với ring 8 ô không sai lần nào (mục 2.3).
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc 2.35, GCC 11.4 với libstdc++ 11, binutils 2.38 (x86-64), Python 3.10, CPU Intel Core Ultra 7 165H với 22 CPU (P-core là CPU 0-11). Lab đo thời gian ghim thread vào P-core và giữ một file khóa chung bằng `flock` để không chạy chồng lên nhau. Mỗi lab đo thời gian in điều kiện đo trong Output: máy cắm sạc hay chạy pin, governor `powersave`, EPP `balance_performance`, tải của máy. Kết luận về thời gian chỉ đúng cho các điều kiện đó. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output.

## 1. Ý chính cần nắm

**Ring buffer** (bộ đệm vòng, còn gọi là circular buffer) là một hàng đợi FIFO nằm trên một mảng cố định `cap` ô. Producer ghi vào ô `tail` rồi tăng `tail`. Consumer đọc ô `head` rồi tăng `head`. Tới cuối mảng thì vị trí quay về ô 0. Phần tử không bao giờ bị dời chỗ, nên push và pop tốn thời gian hằng số và không cấp phát bộ nhớ.

> Ring buffer chỉ là hai chỉ số chạy vòng trên một mảng, và mọi chi tiết khác là hệ quả của vòng đó. Ring rỗng và ring đầy đều có `head == tail`. Một lô dữ liệu có thể bị cắt làm hai ở cuối mảng. Ring đầy thì producer phải chờ, từ chối hay ghi đè. Với đúng một producer và một consumer, mỗi chỉ số chỉ có một thread ghi, nên hai bên chạy song song mà không cần lock.

Ba điều quan trọng nhất:

- **Là gì**: mảng `cap` ô, hai chỉ số `head` và `tail`, và một cách phân biệt đầy với rỗng (mục 2). Bốn cách là thêm biến `count`, chừa một ô trống, để chỉ số chạy tự do, hoặc giữ chỉ số trong `[0, 2*cap)`. Khi `cap` là lũy thừa của 2, ô của chỉ số `i` là `i & (cap - 1)`. Ở lab mục 2.4, vòng push dùng mask nhanh hơn vòng push dùng `i % cap` 4.9 lần.
- **Để làm gì**: hàng đợi có giới hạn giữa hai bên chạy khác tốc độ, như pipe, log của kernel, hàng gói tin giữa hai core, hay hàng lệnh giữa process và kernel. Ring chỉ cấp phát một lần lúc tạo. Lab ở mục 6.1 chạy 10 triệu lượt push và pop mà không gọi `operator new` lần nào, trong khi `std::deque` gọi 156250 lần.
- **Vì sao một producer và một consumer không cần lock**: producer chỉ ghi `tail`, consumer chỉ ghi `head`, nên không có biến nào bị hai thread cùng đọc rồi ghi (mục 5.1). Thêm producer thứ hai mà không lock thì `tail` có hai thread ghi. Ở lab mục 5.3, consumer vẫn nhận đủ 2000000 gói ở cả 5 lần chạy, nhưng chỉ 323183-396291 gói trong số đó là gói mới.

## 2. Cấu trúc

### 2.1. Mảng và hai chỉ số

Ring buffer gồm một mảng `buf` có `cap` ô và hai chỉ số. `tail` là ô producer ghi tiếp theo, `head` là ô consumer đọc tiếp theo. Push ghi phần tử vào `buf[tail]` rồi tăng `tail`. Pop đọc `buf[head]` rồi tăng `head`. Ở dạng đơn giản nhất, chỉ số nào tới `cap` thì quay về 0. Các phần tử đang chờ nằm từ `head` tới ngay trước `tail`, theo chiều tăng của chỉ số.

Hình dưới vẽ cùng một mảng 8 ô theo hai cách. Bên trái là mảng như nằm trong bộ nhớ, bên phải là cách đọc nó thành vòng. Ring đang chứa 4 phần tử: phần tử vào trước nhất ở ô 6, phần tử mới nhất ở ô 1.

<p align="center">
  <img src="images/ring_layout.svg" alt="Mảng 8 ô vẽ thành hàng và thành vòng, head ở ô 6, tail ở ô 2, bốn phần tử nằm ở ô 6, 7, 0 và 1">
</p>

Trong bộ nhớ, bốn phần tử bị cắt làm hai đoạn: ô 6-7 ở cuối mảng và ô 0-1 ở đầu mảng. Nhìn thành vòng thì chúng liền nhau, vì sau ô 7 là ô 0. Hàng đợi trên mảng không vòng phải dời cả dãy phần tử lên một ô mỗi lần pop, hoặc để phần đầu mảng trống dần. Ring tránh cả hai việc đó, vì nó chỉ dời chỉ số, không dời phần tử.

> Tên `head` và `tail` không thống nhất giữa các codebase. Note này theo [producer-consumer.md](../producer-consumer.md): producer ghi `tail`, consumer ghi `head`. Pipe của Linux đặt tên ngược lại: `head` là "the point of buffer production", `tail` là "the point of buffer consumption" ([`pipe_fs_i.h`, dòng 39-40](https://elixir.bootlin.com/linux/v6.8/source/include/linux/pipe_fs_i.h#L39)). Tài liệu circular buffer của kernel cũng vậy ([`circular-buffers.rst`, dòng 41-45](https://elixir.bootlin.com/linux/v6.8/source/Documentation/core-api/circular-buffers.rst#L41)). Đọc code ring của người khác, việc đầu tiên là xem tên nào thuộc producer.

### 2.2. Phân biệt đầy và rỗng

Khi chỉ số luôn nằm trong khoảng 0 tới `cap - 1`, `head == tail` có hai nghĩa. Ring rỗng thì hai chỉ số bằng nhau. Ring đầy thì `tail` đã đi trọn một vòng và đuổi kịp `head`, nên hai chỉ số cũng bằng nhau. Chỉ nhìn hai chỉ số thì không phân biệt được hai trạng thái này, và có bốn cách thêm thông tin:

<div align="center">

| Cách | Ô dùng được | Rỗng khi | Đầy khi | Biến cả hai bên cùng ghi |
|:---|---:|:---|:---|:---|
| Thêm biến `count` | `cap` | `count == 0` | `count == cap` | `count` |
| Chừa một ô trống | `cap - 1` | `head == tail` | `(tail + 1) % cap == head` | Không có |
| Chỉ số chạy tự do | `cap` | `tail == head` | `tail - head == cap` | Không có |
| Chỉ số trong `[0, 2*cap)` | `cap` | `tail == head` | `(tail + 2*cap - head) % (2*cap) == cap` | Không có |

</div>

- **Thêm `count`.** Đây là cách của producer-consumer.md. Push tăng `count`, pop giảm `count`, nên cả hai bên cùng ghi một biến. Có mutex thì không sao. Bỏ mutex thì mỗi lần đổi `count` phải là một phép đọc, sửa, ghi nguyên tử (atomic read-modify-write).
- **Chừa một ô trống.** Push bị từ chối khi ghi thêm sẽ làm `tail` bằng `head`, nên `head == tail` chỉ còn nghĩa là rỗng. Linux ghi đúng lý do này cạnh macro `CIRC_SPACE`: "We always leave one free char as a completely full buffer has head == tail, which is the same as empty" ([`circ_buf.h`, dòng 18-21](https://elixir.bootlin.com/linux/v6.8/source/include/linux/circ_buf.h#L18)).
- **Chỉ số chạy tự do.** `head` và `tail` đếm tổng số lần pop và push từ đầu, không bao giờ quay về 0. Ô của chỉ số `i` là `i % cap`. Số phần tử đang chờ là `tail - head`, nên rỗng và đầy là hai giá trị khác nhau, 0 và `cap`. kfifo của Linux dùng cách này: hai chỉ số tên là `in` và `out`, và số ô còn trống là `(mask + 1) - (in - out)` ([`kfifo.c`, dòng 19-21](https://elixir.bootlin.com/linux/v6.8/source/lib/kfifo.c#L19)). Mục 2.3 giải thích vì sao phép trừ vẫn đúng khi chỉ số tràn.
- **Chỉ số trong `[0, 2*cap)`.** Mỗi chỉ số đi hai vòng mảng rồi mới quay về 0, và tăng bằng một phép so sánh: `i + 1 == 2*cap ? 0 : i + 1`. Ô của chỉ số `i` là `i` khi `i < cap`, và `i - cap` khi ngược lại. Ring rỗng khi hai chỉ số bằng nhau, và đầy khi `tail` đi trước `head` đúng `cap` bước trên vòng `2*cap`. Chỉ số không bao giờ tràn, nên cách này đúng với mọi `cap`. Lab ở mục 2.3 gọi nó là ring `mirror`, vì vòng thứ hai như bản soi gương của vòng đầu.

Ba cách sau `count` có chung một hệ quả quan trọng cho thread: producer chỉ ghi `tail`, consumer chỉ ghi `head`. Mục 5.1 dựa vào đúng điều này để bỏ lock.

Chương trình dưới đây chạy cùng một kịch bản trên bốn thiết kế ring 4 ô. Producer là một camera, đẩy khung hình 1 tới 6 và dừng ở lần bị từ chối đầu tiên. Sau đó consumer, một bộ mã hóa, lấy khung hình ra tới khi ring báo rỗng. Ba thiết kế đầu là ba cách đầu của bảng trên. `free_ring` tính ô bằng `i & 3`, cho cùng kết quả với `i % 4` (mục 2.4 giải thích vì sao). Thiết kế thứ tư, `naive_ring`, chỉ có `head` và `tail` trong khoảng 0-3 và tính số phần tử bằng `(tail - head + 4) % 4`. Chương trình chạy một thread nên kết quả cố định. Nó kiểm logic đầy và rỗng, không kiểm chạy song song:

<details>
<summary>Code</summary>

```cpp
// A 4-slot ring that keeps only head and tail in [0, 4) cannot tell full
// from empty. Three fixes: a count, one slot left empty, free-running indices.
// The camera pushes frames 1..6, then the encoder pops until the ring refuses.
// One thread, so the run is deterministic. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra full_empty.cpp -o full_empty && ./full_empty
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

constexpr int slots = 4;

// head, tail in [0, 4) plus a count of stored frames
struct count_ring {
    int buf[slots] = {};
    int head = 0, tail = 0, count = 0;
    bool push(int frame) {
        if (count == slots) return false;
        buf[tail] = frame;
        tail = (tail + 1) % slots;
        ++count;
        return true;
    }
    bool pop(int &frame) {
        if (count == 0) return false;
        frame = buf[head];
        head = (head + 1) % slots;
        --count;
        return true;
    }
    int size() const { return count; }
    std::string state() const {
        char s[64];
        std::snprintf(s, sizeof s, "head=%d tail=%d count=%d size=%d",
                      head, tail, count, size());
        return s;
    }
};

// head, tail in [0, 4); one slot always stays empty
struct gap_ring {
    int buf[slots] = {};
    int head = 0, tail = 0;
    bool push(int frame) {
        if ((tail + 1) % slots == head) return false;
        buf[tail] = frame;
        tail = (tail + 1) % slots;
        return true;
    }
    bool pop(int &frame) {
        if (head == tail) return false;
        frame = buf[head];
        head = (head + 1) % slots;
        return true;
    }
    int size() const { return (tail - head + slots) % slots; }
    std::string state() const {
        char s[64];
        std::snprintf(s, sizeof s, "head=%d tail=%d size=%d", head, tail, size());
        return s;
    }
};

// head, tail only grow; the slot is index & 3
struct free_ring {
    int buf[slots] = {};
    uint32_t head = 0, tail = 0;
    bool push(int frame) {
        if (tail - head == slots) return false;
        buf[tail & (slots - 1)] = frame;
        ++tail;
        return true;
    }
    bool pop(int &frame) {
        if (tail == head) return false;
        frame = buf[head & (slots - 1)];
        ++head;
        return true;
    }
    int size() const { return static_cast<int>(tail - head); }
    std::string state() const {
        char s[64];
        std::snprintf(s, sizeof s, "head=%u tail=%u size=%d", head, tail, size());
        return s;
    }
};

// head, tail in [0, 4) and nothing else
struct naive_ring {
    int buf[slots] = {};
    int head = 0, tail = 0;
    int size() const { return (tail - head + slots) % slots; }
    bool push(int frame) {
        if (size() == slots) return false;
        buf[tail] = frame;
        tail = (tail + 1) % slots;
        return true;
    }
    bool pop(int &frame) {
        if (size() == 0) return false;
        frame = buf[head];
        head = (head + 1) % slots;
        return true;
    }
    std::string state() const {
        char s[64];
        std::snprintf(s, sizeof s, "head=%d tail=%d size=%d", head, tail, size());
        return s;
    }
};

static std::string join(const std::vector<int> &frames) {
    if (frames.empty()) return "none";
    std::string s;
    for (int f : frames) s += (s.empty() ? "" : " ") + std::to_string(f);
    return s;
}

template <typename ring>
static void run(const char *name) {
    ring r;
    std::vector<int> accepted, popped, lost;
    std::printf("== %s\n", name);
    for (int frame = 1; frame <= 6; ++frame) {
        bool ok = r.push(frame);
        std::printf("push frame %d: %-8s %s\n", frame, ok ? "accepted" : "refused",
                    r.state().c_str());
        if (!ok) break;
        accepted.push_back(frame);
    }
    int frame = 0;
    while (r.pop(frame)) {
        popped.push_back(frame);
        std::printf("pop  frame %d: %s\n", frame, r.state().c_str());
    }
    std::printf("pop refused:    %s\n", r.state().c_str());
    for (int f : accepted) {
        bool seen = false;
        for (int p : popped) seen = seen || p == f;
        if (!seen) lost.push_back(f);
    }
    std::printf("accepted: %s | popped: %s | lost: %s\n", join(accepted).c_str(),
                join(popped).c_str(), join(lost).c_str());
}

int main() {
    run<count_ring>("count_ring");
    std::printf("\n");
    run<gap_ring>("gap_ring");
    std::printf("\n");
    run<free_ring>("free_ring");
    std::printf("\n");
    run<naive_ring>("naive_ring");
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra full_empty.cpp -o full_empty && ./full_empty
# -> == count_ring
# -> push frame 1: accepted head=0 tail=1 count=1 size=1
# -> push frame 2: accepted head=0 tail=2 count=2 size=2
# -> push frame 3: accepted head=0 tail=3 count=3 size=3
# -> push frame 4: accepted head=0 tail=0 count=4 size=4
# -> push frame 5: refused  head=0 tail=0 count=4 size=4
# -> pop  frame 1: head=1 tail=0 count=3 size=3
# -> pop  frame 2: head=2 tail=0 count=2 size=2
# -> pop  frame 3: head=3 tail=0 count=1 size=1
# -> pop  frame 4: head=0 tail=0 count=0 size=0
# -> pop refused:    head=0 tail=0 count=0 size=0
# -> accepted: 1 2 3 4 | popped: 1 2 3 4 | lost: none
# ->
# -> == gap_ring
# -> push frame 1: accepted head=0 tail=1 size=1
# -> push frame 2: accepted head=0 tail=2 size=2
# -> push frame 3: accepted head=0 tail=3 size=3
# -> push frame 4: refused  head=0 tail=3 size=3
# -> pop  frame 1: head=1 tail=3 size=2
# -> pop  frame 2: head=2 tail=3 size=1
# -> pop  frame 3: head=3 tail=3 size=0
# -> pop refused:    head=3 tail=3 size=0
# -> accepted: 1 2 3 | popped: 1 2 3 | lost: none
# ->
# -> == free_ring
# -> push frame 1: accepted head=0 tail=1 size=1
# -> push frame 2: accepted head=0 tail=2 size=2
# -> push frame 3: accepted head=0 tail=3 size=3
# -> push frame 4: accepted head=0 tail=4 size=4
# -> push frame 5: refused  head=0 tail=4 size=4
# -> pop  frame 1: head=1 tail=4 size=3
# -> pop  frame 2: head=2 tail=4 size=2
# -> pop  frame 3: head=3 tail=4 size=1
# -> pop  frame 4: head=4 tail=4 size=0
# -> pop refused:    head=4 tail=4 size=0
# -> accepted: 1 2 3 4 | popped: 1 2 3 4 | lost: none
# ->
# -> == naive_ring
# -> push frame 1: accepted head=0 tail=1 size=1
# -> push frame 2: accepted head=0 tail=2 size=2
# -> push frame 3: accepted head=0 tail=3 size=3
# -> push frame 4: accepted head=0 tail=0 size=0
# -> push frame 5: accepted head=0 tail=1 size=1
# -> push frame 6: accepted head=0 tail=2 size=2
# -> pop  frame 5: head=1 tail=2 size=1
# -> pop  frame 6: head=2 tail=2 size=0
# -> pop refused:    head=2 tail=2 size=0
# -> accepted: 1 2 3 4 5 6 | popped: 5 6 | lost: 1 2 3 4
```

</details>

Output đọc như sau. Trong ba thiết kế quay chỉ số về 0, push đặt `tail = (tail + 1) % 4` và pop đặt `head = (head + 1) % 4`:

- **`count_ring`.** Sau khung 4, `tail` quay về 0, nên `head == tail == 0`, giống hệt lúc rỗng ban đầu. Chỉ có `count=4` cho biết ring đầy, và khung 5 bị từ chối. Pop hết thì `head` và `tail` lại cùng bằng 0, lần này nghĩa là rỗng.
- **`gap_ring`.** Ring giữ tối đa 3 khung trong 4 ô. Khung 4 bị từ chối, vì `(3 + 1) % 4` bằng 0, đúng bằng `head`: ghi thêm sẽ làm `tail` bằng `head`. Pop dừng ở `head=3 tail=3`, không phải 0, vì chỉ có 3 khung đi qua ring.
- **`free_ring`.** Sau khung 4, `tail=4` và `head=0`, nên `tail - head == 4` và khung 5 bị từ chối. Pop hết thì cả hai chỉ số bằng 4. Chỉ số không quay về 0, chỉ có ô quay: khung 1 nằm ở ô `0 & 3` = 0, khung 4 ở ô `3 & 3` = 3.
- **`naive_ring`.** Biểu thức `(tail - head + 4) % 4` chỉ ra được 0 tới 3, nên phép kiểm đầy `size == 4` không bao giờ đúng. Sau khung 4, ring chứa 4 khung nhưng báo `size=0`. Khung 5 được nhận và ghi đè khung 1 ở ô 0, khung 6 ghi đè khung 2 ở ô 1. Pop chỉ lấy ra khung 5 và 6 rồi dừng ở `head=2 tail=2`. Khung 3 và 4 vẫn nằm ở ô 2 và 3, nhưng không lần pop nào tới được chúng. Dòng cuối tổng kết: nhận 6, lấy ra 2, mất 4, và camera không gặp lần từ chối nào.

### 2.3. Chỉ số chạy tự do

Với chỉ số chạy tự do, `head` và `tail` là số nguyên không dấu. Mục này xét chỉ số `uint32_t`. Sau $2^{32}$ lần push, `tail` tràn về 0 trong khi `head` có thể chưa tràn. Phép kiểm đầy và rỗng vẫn đúng, vì phép trừ không dấu tính theo modulo $2^{32}$. Gọi $T$, $H$ là số lần push và pop thật, còn $t = T \bmod 2^{32}$ và $h = H \bmod 2^{32}$ là giá trị nằm trong biến:

$$(t - h) \bmod 2^{32} = (T - H) \bmod 2^{32} = T - H$$

Đẳng thức thứ hai đúng khi $0 \le T - H < 2^{32}$. Số phần tử thật $T - H$ nằm trong khoảng 0 tới `cap`, và `cap` nhỏ hơn $2^{32}$, nên `tail - head` luôn ra đúng số đó.

Lập luận trên cần phép trừ chạy trên chính kiểu không dấu của chỉ số, và điều đó chỉ đúng khi kiểu chỉ số rộng ít nhất bằng `unsigned int`, như `uint32_t` trên x86-64. C++ áp dụng các phép chuyển kiểu số học thông thường (usual arithmetic conversions) cho hai toán hạng của `-` ([N4861 expr.add, đoạn 1](https://timsong-cpp.github.io/cppwp/n4861/expr.add#1)). Các phép này nâng (integral promotion) mọi kiểu hẹp hơn `int`, như `uint8_t` hay `uint16_t`, lên `int` ([expr.arith.conv, đoạn 1.5](https://timsong-cpp.github.io/cppwp/n4861/expr.arith.conv#1.5) và [conv.prom, đoạn 1](https://timsong-cpp.github.io/cppwp/n4861/conv.prom#1)). Với chỉ số `uint16_t`, `tail - head` vì vậy là phép trừ trên `int`, và ra số âm ngay sau khi `tail` tràn mà `head` chưa tràn. Phép kiểm đầy `tail - head == cap` khi đó không đúng được, nên ring nhận tiếp và ghi đè. Cách sửa là ép kết quả về kiểu chỉ số: `uint16_t(tail - head)`.

Chương trình dưới đây in phép trừ đó với `head = 65530` và `tail = 5`, cả hai kiểu `uint16_t`. Sau đó nó push bản ghi 1 tới 20 vào ring 16 ô có chỉ số `uint16_t` chạy tự do bắt đầu ở 65530, không pop xen giữa, với hai phép kiểm đầy. Bản `promoted` so `tail - head == 16` trên `int`, bản `cast` so `uint16_t(tail - head) == 16`. Cuối cùng nó pop tới khi `tail == head`, và so từng lần push và pop với một `std::deque`:

<details>
<summary>Code</summary>

```cpp
// uint16_t ring indices: tail - head is computed in int after integral
// promotion, so after the 2^16 wrap it is negative and a full check
// "tail - head == cap" never fires. Casting the difference back to
// uint16_t restores the modular distance. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra promote.cpp -o promote && ./promote
#include <cstdint>
#include <cstdio>
#include <deque>
#include <type_traits>

constexpr int cap = 16;

// Push records 1..20 into a cap-16 ring with free-running uint16_t indices,
// then pop until tail == head; check every step against a std::deque.
void run(const char *name, bool cast) {
    uint32_t buf[cap] = {};
    uint16_t owner[cap] = {};
    bool used[cap] = {};
    std::deque<uint32_t> ref;
    uint16_t head = 65530, tail = 65530;
    int accepted = 0, refused = 0, overwrites = 0, wrong_pops = 0;
    bool shown = false;

    for (uint32_t record = 1; record <= 20; ++record) {
        const bool full = cast ? uint16_t(tail - head) == cap : tail - head == cap;
        if (!shown && uint16_t(tail - head) == cap) {
            std::printf("%s: record %u at tail=%u head=%u: tail - head = %d, "
                        "uint16_t(tail - head) = %u\n", name, record, tail, head,
                        tail - head, uint16_t(tail - head));
            shown = true;
        }
        if (full) {
            ++refused;
            continue;
        }
        const int slot = tail & 15;
        if (used[slot] && uint16_t(owner[slot] - head) < uint16_t(tail - head))
            ++overwrites;
        buf[slot] = record;
        owner[slot] = tail;
        used[slot] = true;
        ref.push_back(record);
        ++tail;
        ++accepted;
    }
    std::printf("%s: accepted %d, refused %d, overwrites %d\n",
                name, accepted, refused, overwrites);

    std::printf("%s: popped", name);
    while (tail != head) {
        const uint32_t got = buf[head & 15];
        std::printf(" %u", got);
        if (got != ref.front())
            ++wrong_pops;
        ref.pop_front();
        ++head;
    }
    std::printf("\n%s: wrong pops %d\n", name, wrong_pops);
}

int main() {
    uint16_t head = 65530, tail = 5;
    std::printf("head=%u tail=%u\n", head, tail);
    std::printf("tail - head = %d\n", tail - head);
    std::printf("decltype(tail - head) is int: %s\n",
                std::is_same_v<decltype(tail - head), int> ? "yes" : "no");
    std::printf("uint16_t(tail - head) = %u\n", uint16_t(tail - head));
    std::printf("sizeof(int) = %zu\n", sizeof(int));

    run("promoted", false);
    run("cast", true);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra promote.cpp -o promote && ./promote
# -> head=65530 tail=5
# -> tail - head = -65525
# -> decltype(tail - head) is int: yes
# -> uint16_t(tail - head) = 11
# -> sizeof(int) = 4
# -> promoted: record 17 at tail=10 head=65530: tail - head = -65520, uint16_t(tail - head) = 16
# -> promoted: accepted 20, refused 0, overwrites 4
# -> promoted: popped 17 18 19 20 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20
# -> promoted: wrong pops 4
# -> cast: record 17 at tail=10 head=65530: tail - head = -65520, uint16_t(tail - head) = 16
# -> cast: accepted 16, refused 4, overwrites 0
# -> cast: popped 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16
# -> cast: wrong pops 0
```

</details>

Output đọc như sau:

- **Phép trừ.** `tail - head` là 5 - 65530 = -65525, tính trên `int`, và dòng `decltype(tail - head) is int: yes` xác nhận kiểu đó. Ép về `uint16_t` thì ra 11 = -65525 + 65536, đúng số phần tử từ chỉ số 65530 qua mốc tràn tới 5. Dòng `sizeof(int) = 4` cho thấy `int` rộng hơn `uint16_t`, nên phép nâng kiểu xảy ra. Build với `-Wall -Wextra` không in cảnh báo nào.
- **Lần push gặp ring đầy.** Dòng `record 17 at tail=10 head=65530` là lần push thứ 17, khi 16 bản ghi nằm ở chỉ số 65530-65535 và 0-9. Khoảng cách `uint16_t(tail - head)` là 16, nhưng hiệu trên `int` là 10 - 65530 = -65520.
- **`promoted`.** -65520 khác 16, nên phép kiểm không báo đầy, và ring nhận cả 20 bản ghi. Bản ghi 17-20 vào chỉ số 10-13, tức ô 10-13, cũng là ô của chỉ số 65530-65533 đang giữ bản ghi 1-4 chưa đọc: 4 lần ghi đè. Pop từ chỉ số 65530 ra 17 18 19 20, rồi 5 tới 16, rồi lại 17 18 19 20. So với mô hình là 4 lần pop sai: bản ghi 1-4 mất, bản ghi 17-20 bị đọc hai lần.
- **`cast`.** `uint16_t(tail - head)` bằng 16 ở bản ghi 17, nên bản ghi 17-20 bị từ chối: nhận 16, từ chối 4, không ghi đè. Pop ra 1 tới 16 đúng thứ tự.

Phép tính ô thì khác. Ô đúng của phần tử có chỉ số thật $T$ là $T \bmod \mathrm{cap}$, còn chương trình tính $t \bmod \mathrm{cap} = (T \bmod 2^{32}) \bmod \mathrm{cap}$. Hai giá trị này bằng nhau với mọi $T$ khi và chỉ khi `cap` chia hết $2^{32}$, tức `cap` là lũy thừa của 2. Nếu không, mỗi lần chỉ số tràn, dãy ô lùi lại $r = 2^{32} \bmod \mathrm{cap}$ ô. Vì vậy $r$ chỉ số đầu tiên sau mốc tràn rơi vào ô của phần tử đứng trước chúng $r$ vị trí. Nếu phần tử đó chưa được đọc, tức ring đang chứa từ $r$ phần tử trở lên, thì nó bị ghi đè. Ví dụ với `cap` 6 thì $r = 4$: chỉ số thật $2^{32}$ thuộc ô $2^{32} \bmod 6 = 4$, nhưng biến chỉ chứa 0, nên chương trình tính ra ô 0. Ô 0 lúc đó giữ phần tử có chỉ số `0xFFFFFFFC`, đứng trước 4 vị trí.

Chương trình dưới đây giữ id bản ghi log trong một ring có chỉ số `uint32_t` chạy tự do, với ô là `index % cap`. Hai chỉ số bắt đầu ở `0xFFFFFFF0`, 16 bước trước mốc tràn, để lần tràn đến ngay. Chương trình chạy 12 vòng, mỗi vòng push tới khi đầy rồi pop nửa ring, và so từng lần pop với một `std::deque` làm mô hình. Đầu vào thay đổi là `cap`, 6 rồi 8. Lần chạy thứ ba, `mirror 6`, dùng ring 6 ô có chỉ số trong `[0, 12)` của mục 2.2, bắt đầu từ `head = tail = 0`. Nó giữ nguyên lịch push và pop, id bản ghi và mô hình:

<details>
<summary>Code</summary>

```cpp
// Free-running uint32_t head and tail stay correct across the 2^32 wrap when
// the capacity is a power of two, and break at the wrap when it is not.
// A ring of log record ids; head and tail start at 0xFFFFFFF0; slot = index % cap.
// The mirror ring keeps head and tail in [0, 2 * cap) and works for any cap.
// Both run 12 rounds of "push until full, pop cap/2", checked against a std::deque.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra index_wrap.cpp -o index_wrap
//   ./index_wrap 6 && ./index_wrap 8 && ./index_wrap mirror 6
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <vector>

// head and tail grow freely; occupancy = tail - head; slot = index % cap
void run_free(uint32_t cap) {
    const uint64_t wrap_rem = (uint64_t(1) << 32) % cap;
    std::printf("capacity %u, 2^32 mod %u = %llu\n", cap, cap,
                (unsigned long long)wrap_rem);

    std::printf("index       slot\n");
    for (uint32_t i = 0xFFFFFFFAu, n = 0; n < 12; ++i, ++n)
        std::printf("0x%08X  %u\n", i, i % cap);

    std::vector<uint32_t> buf(cap, 0), owner(cap, 0);
    std::vector<bool> used(cap, false);
    std::deque<uint32_t> ref;
    uint32_t head = 0xFFFFFFF0u, tail = 0xFFFFFFF0u;
    uint32_t next_record = 1;
    unsigned pushes = 0, pops = 0, overwrites = 0, wrong_pops = 0;
    bool shown_wrap = false;

    for (int round = 1; round <= 12; ++round) {
        while (tail - head != cap) {
            const uint32_t slot = tail % cap;
            const uint32_t record = next_record++;
            if (used[slot] && uint32_t(owner[slot] - head) < uint32_t(tail - head)) {
                ++overwrites;
                std::printf("round %d: occupancy %u, push of index 0x%08X (record %u) "
                            "to slot %u overwrites unread index 0x%08X (record %u)\n",
                            round, tail - head, tail, record, slot, owner[slot], buf[slot]);
            }
            buf[slot] = record;
            owner[slot] = tail;
            used[slot] = true;
            ref.push_back(record);
            ++tail;
            ++pushes;
            if (!shown_wrap && tail < head) {
                std::printf("round %d: tail wrapped, head not: tail=0x%08X head=0x%08X "
                            "tail-head=%u\n", round, tail, head, tail - head);
                shown_wrap = true;
            }
        }
        for (uint32_t n = 0; n < cap / 2; ++n) {
            const uint32_t slot = head % cap;
            const uint32_t got = buf[slot];
            const uint32_t want = ref.front();
            ref.pop_front();
            if (got != want) {
                ++wrong_pops;
                std::printf("round %d: pop of index 0x%08X from slot %u returns "
                            "record %u, expected record %u\n",
                            round, head, slot, got, want);
            }
            ++head;
            ++pops;
        }
    }
    std::printf("pushes %u, pops %u, overwrites %u, wrong pops %u\n",
                pushes, pops, overwrites, wrong_pops);
    if (wrap_rem != 0) {
        const double secs = 18446744073709551616.0 / 1e9;
        std::printf("2^64 operations at 1e9 per second take %.1f years\n",
                    secs / (365.25 * 86400.0));
    }
}

// head and tail stay in [0, 2 * cap): one extra lap tells full from empty
void run_mirror(uint32_t cap) {
    const uint32_t laps = 2 * cap;
    auto next = [laps](uint32_t i) { return i + 1 == laps ? 0 : i + 1; };
    auto slot_of = [cap](uint32_t i) { return i < cap ? i : i - cap; };
    auto dist = [laps](uint32_t from, uint32_t to) { return (to + laps - from) % laps; };
    std::printf("mirror, capacity %u, indices in [0, %u)\n", cap, laps);

    std::printf("index  slot\n");
    for (uint32_t i = laps - 3, n = 0; n < 6; i = next(i), ++n)
        std::printf("%5u  %u\n", i, slot_of(i));

    std::vector<uint32_t> buf(cap, 0), owner(cap, 0);
    std::vector<bool> used(cap, false);
    std::deque<uint32_t> ref;
    uint32_t head = 0, tail = 0;
    uint32_t next_record = 1;
    unsigned pushes = 0, pops = 0, overwrites = 0, wrong_pops = 0;
    bool shown_wrap = false;

    for (int round = 1; round <= 12; ++round) {
        while (dist(head, tail) != cap) {
            const uint32_t slot = slot_of(tail);
            const uint32_t record = next_record++;
            if (used[slot] && dist(head, owner[slot]) < dist(head, tail)) {
                ++overwrites;
                std::printf("round %d: push of index %u (record %u) to slot %u "
                            "overwrites unread index %u (record %u)\n",
                            round, tail, record, slot, owner[slot], buf[slot]);
            }
            buf[slot] = record;
            owner[slot] = tail;
            used[slot] = true;
            ref.push_back(record);
            tail = next(tail);
            ++pushes;
            if (!shown_wrap && tail < head) {
                std::printf("round %d: tail wrapped, head not: tail=%u head=%u "
                            "distance=%u\n", round, tail, head, dist(head, tail));
                shown_wrap = true;
            }
        }
        for (uint32_t n = 0; n < cap / 2; ++n) {
            const uint32_t slot = slot_of(head);
            const uint32_t got = buf[slot];
            const uint32_t want = ref.front();
            ref.pop_front();
            if (got != want) {
                ++wrong_pops;
                std::printf("round %d: pop of index %u from slot %u returns "
                            "record %u, expected record %u\n",
                            round, head, slot, got, want);
            }
            head = next(head);
            ++pops;
        }
    }
    std::printf("pushes %u, pops %u, overwrites %u, wrong pops %u\n",
                pushes, pops, overwrites, wrong_pops);
}

int main(int argc, char **argv) {
    if (argc == 2) {
        run_free(uint32_t(std::strtoul(argv[1], nullptr, 10)));
        return 0;
    }
    if (argc == 3 && std::strcmp(argv[1], "mirror") == 0) {
        run_mirror(uint32_t(std::strtoul(argv[2], nullptr, 10)));
        return 0;
    }
    std::fprintf(stderr, "usage: %s <capacity> | %s mirror <capacity>\n", argv[0], argv[0]);
    return 1;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra index_wrap.cpp -o index_wrap
./index_wrap 6
# -> capacity 6, 2^32 mod 6 = 4
# -> index       slot
# -> 0xFFFFFFFA  4
# -> 0xFFFFFFFB  5
# -> 0xFFFFFFFC  0
# -> 0xFFFFFFFD  1
# -> 0xFFFFFFFE  2
# -> 0xFFFFFFFF  3
# -> 0x00000000  0
# -> 0x00000001  1
# -> 0x00000002  2
# -> 0x00000003  3
# -> 0x00000004  4
# -> 0x00000005  5
# -> round 5: tail wrapped, head not: tail=0x00000000 head=0xFFFFFFFC tail-head=4
# -> round 5: occupancy 4, push of index 0x00000000 (record 17) to slot 0 overwrites unread index 0xFFFFFFFC (record 13)
# -> round 5: occupancy 5, push of index 0x00000001 (record 18) to slot 1 overwrites unread index 0xFFFFFFFD (record 14)
# -> round 5: pop of index 0xFFFFFFFC from slot 0 returns record 17, expected record 13
# -> round 5: pop of index 0xFFFFFFFD from slot 1 returns record 18, expected record 14
# -> round 6: occupancy 4, push of index 0x00000003 (record 20) to slot 3 overwrites unread index 0xFFFFFFFF (record 16)
# -> round 6: pop of index 0xFFFFFFFF from slot 3 returns record 20, expected record 16
# -> pushes 39, pops 36, overwrites 3, wrong pops 3
# -> 2^64 operations at 1e9 per second take 584.5 years
./index_wrap 8
# -> capacity 8, 2^32 mod 8 = 0
# -> index       slot
# -> 0xFFFFFFFA  2
# -> 0xFFFFFFFB  3
# -> 0xFFFFFFFC  4
# -> 0xFFFFFFFD  5
# -> 0xFFFFFFFE  6
# -> 0xFFFFFFFF  7
# -> 0x00000000  0
# -> 0x00000001  1
# -> 0x00000002  2
# -> 0x00000003  3
# -> 0x00000004  4
# -> 0x00000005  5
# -> round 3: tail wrapped, head not: tail=0x00000000 head=0xFFFFFFF8 tail-head=8
# -> pushes 52, pops 48, overwrites 0, wrong pops 0
./index_wrap mirror 6
# -> mirror, capacity 6, indices in [0, 12)
# -> index  slot
# ->     9  3
# ->    10  4
# ->    11  5
# ->     0  0
# ->     1  1
# ->     2  2
# -> round 3: tail wrapped, head not: tail=0 head=6 distance=6
# -> pushes 39, pops 36, overwrites 0, wrong pops 0
```

</details>

Output đọc như sau:

- **Hai số dư.** `2^32 mod 6 = 4` và `2^32 mod 8 = 0`. Chỉ với `cap` 8, dãy ô của chỉ số đi tiếp liền mạch qua mốc tràn.
- **`cap` 8.** Bảng cho ô 2-7 với `0xFFFFFFFA`-`0xFFFFFFFF`, rồi ô 0-5 với `0x00000000`-`0x00000005`, đúng như khi chỉ số đếm tiếp. Dòng `tail wrapped, head not` là lúc `tail` đã tràn mà `head` chưa: giá trị thô ngược thứ tự, nhưng `tail - head` vẫn ra 8, đúng là ring đầy. 52 push và 48 pop, 0 lần ghi đè, 0 lần pop sai. 52 = 8 + 11 × 4 vì vòng đầu push 8, mỗi vòng sau push 4. 48 = 12 × 4.
- **`cap` 6, lúc tràn.** `0xFFFFFFFF` ở ô 3, chỉ số kế tiếp `0x00000000` về ô 0. Ô 4 và 5 bị bỏ qua, tức dãy ô lùi $r = 4$ ô. Lúc `tail` tràn, `tail - head` vẫn ra đúng 4 phần tử đang chờ.
- **`cap` 6, ba lần ghi đè.** Mỗi chỉ số từ `0x00000000` tới `0x00000003` rơi vào ô của phần tử đứng trước nó 4 vị trí, từ `0xFFFFFFFC` tới `0xFFFFFFFF`. Ở vòng 5, bản ghi 17 được push với chỉ số `0x00000000` lúc ring đang chứa 4 phần tử, nên ghi đè bản ghi 13. Bản ghi 18 (chỉ số `0x00000001`) được push lúc ring chứa 5 phần tử, và ghi đè bản ghi 14. Pop của vòng 5 trả về 17 và 18 thay cho 13 và 14, rồi đọc đúng bản ghi 15. Sang vòng 6, chỉ số `0x00000002` rơi vào ô 2, nhưng bản ghi 15 ở ô đó đã được đọc ở vòng 5, nên không có dòng ghi đè nào. Bản ghi 20 (chỉ số `0x00000003`) được push lúc ring chứa 4 phần tử, và ghi đè bản ghi 16.
- **`cap` 6, tổng kết.** 3 lần ghi đè, 3 lần pop sai. Bản ghi 13, 14 và 16 mất. Bản ghi 17, 18 và 20 bị đọc hai lần, vì các lần pop sau của chỉ số `0x00000000`, `0x00000001` và `0x00000003` lại trả về chúng. Từ chỉ số `0x00000004`, phần tử đứng trước 4 vị trí cũng đã qua mốc tràn và nằm ở ô khác, nên ring đúng trở lại tới lần tràn sau. 39 push = 6 + 11 × 3, 36 pop = 12 × 3.
- **`mirror 6`.** Bảng cho chỉ số 9, 10, 11 ở ô 3, 4, 5, rồi chỉ số quay về 0, 1, 2 ở ô 0, 1, 2. Chỉ số quay về 0 ở 12, một bội số của `cap`, nên dãy ô không bao giờ lùi. Dòng `tail=0 head=6 distance=6` là lúc `tail` đã quay về 0 mà `head` chưa: khoảng cách vẫn ra 6, đúng là ring đầy. Ring này chạy cùng 39 push và 36 pop như ring `cap` 6 ở trên, với 0 lần ghi đè và 0 lần pop sai.
- **Chỉ số 64 bit.** $2^{64}$ thao tác ở tốc độ $10^{9}$ thao tác mỗi giây mất 584.5 năm, nên chỉ số `uint64_t` không bao giờ tràn trong thực tế. $2^{64}$ chia 6 vẫn dư 4, nên lỗi vẫn còn đó, chỉ là không bao giờ tới.

Có bốn cách tránh lỗi này. Cách thứ nhất là làm tròn `cap` lên lũy thừa của 2 (mục 2.4). Ba cách còn lại giữ được `cap` tùy ý. Đó là dùng chỉ số 64 bit, giữ chỉ số trong `[0, 2*cap)` như ring `mirror`, hoặc giữ chỉ số trong khoảng 0 tới `cap - 1` như hai cách đầu ở mục 2.2. Ring `mirror` của lab tính khoảng cách bằng `%` theo vòng `2*cap`, và `%` trên một giá trị lúc chạy là một lệnh `div` (mục 2.4). Một phép so sánh cho cùng khoảng cách mà không cần `div`: `tail >= head ? tail - head : tail + 2*cap - head`.

Lần tràn đầu tiên đến sau $2^{32}$ = 4294967296 lần push. Ở một triệu push mỗi giây, đó là 4295 giây, khoảng 72 phút. Test bắt đầu chỉ số từ 0 và chạy ngắn hơn thế không gặp lần tràn nào, nên không thấy lỗi này. Muốn thấy sớm thì khởi tạo hai chỉ số gần mốc tràn, như lab ở trên.

### 2.4. Sức chứa lũy thừa của 2

Khi `cap` là lũy thừa của 2, `i % cap` bằng `i & (cap - 1)`. Phép chia lấy dư thành phép AND với một mask. Mục 2.3 cho thấy đây cũng là điều kiện để ring dùng chỉ số 32 bit chạy tự do vẫn đúng qua mốc tràn. Chương trình dưới đây viết bốn hàm tính ô: hai hàm nhận `cap` hay mask lúc chạy, hai hàm dùng hằng số 6 và 8. Lệnh `objdump` in mã máy GCC sinh ra cho từng hàm:

<details>
<summary>Code</summary>

```cpp
// How GCC computes a ring slot: % by a runtime capacity, & by a mask,
// % by the constant 6, % by the constant 8. Build and disassemble:
//   g++ -std=c++17 -O2 -Wall -Wextra -c slot_fns.cpp
//   objdump -d --no-show-raw-insn -M intel -C slot_fns.o | sed -n 's/ *$//; /^0000/,$p'
#include <cstdint>

uint32_t slot_mod(uint32_t i, uint32_t cap) { return i % cap; }
uint32_t slot_mask(uint32_t i, uint32_t mask) { return i & mask; }
uint32_t slot_mod6(uint32_t i) { return i % 6; }
uint32_t slot_mod8(uint32_t i) { return i % 8; }
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -c slot_fns.cpp
objdump -d --no-show-raw-insn -M intel -C slot_fns.o | sed -n 's/ *$//; /^0000/,$p'
# -> 0000000000000000 <slot_mod(unsigned int, unsigned int)>:
# ->    0:	endbr64
# ->    4:	mov    eax,edi
# ->    6:	xor    edx,edx
# ->    8:	div    esi
# ->    a:	mov    eax,edx
# ->    c:	ret
# ->    d:	nop    DWORD PTR [rax]
# ->
# -> 0000000000000010 <slot_mask(unsigned int, unsigned int)>:
# ->   10:	endbr64
# ->   14:	mov    eax,edi
# ->   16:	and    eax,esi
# ->   18:	ret
# ->   19:	nop    DWORD PTR [rax+0x0]
# ->
# -> 0000000000000020 <slot_mod6(unsigned int)>:
# ->   20:	endbr64
# ->   24:	mov    eax,edi
# ->   26:	mov    edx,0xaaaaaaab
# ->   2b:	imul   rax,rdx
# ->   2f:	shr    rax,0x22
# ->   33:	lea    edx,[rax+rax*2]
# ->   36:	mov    eax,edi
# ->   38:	add    edx,edx
# ->   3a:	sub    eax,edx
# ->   3c:	ret
# ->   3d:	nop    DWORD PTR [rax]
# ->
# -> 0000000000000040 <slot_mod8(unsigned int)>:
# ->   40:	endbr64
# ->   44:	mov    eax,edi
# ->   46:	and    eax,0x7
# ->   49:	ret
```

</details>

- **`slot_mod`.** `cap` chưa biết lúc compile, nên `i % cap` thành lệnh `div esi` thật. Số dư nằm trong `edx` và được chép sang `eax`.
- **`slot_mask`.** Một lệnh `and eax,esi`.
- **`slot_mod6`.** Không có `div`. GCC nhân với `0xaaaaaaab`, tức $2^{34}/6$ làm tròn lên, rồi dịch phải `0x22` = 34 bit để được `i / 6`. Sau đó nó tính `i - 6 × (i / 6)` bằng `lea` (nhân 3), `add` (nhân 2) và `sub`. Hằng số không phải lũy thừa của 2 tránh được `div`, nhưng vẫn cần một phép nhân, một phép dịch và ba lệnh cộng trừ.
- **`slot_mod8`.** `and eax,0x7`. Với hằng số lũy thừa của 2, compiler tự đổi `%` thành mask. Mask viết tay chỉ có ích khi `cap` là giá trị lúc chạy, như ở `slot_mod` so với `slot_mask`.

Tài liệu circular buffer của Linux nói đúng điều này: "if the buffer is of a power-of-2 size, then a much quicker bitwise-AND instruction can be used instead" ([`circular-buffers.rst`, dòng 68-69](https://elixir.bootlin.com/linux/v6.8/source/Documentation/core-api/circular-buffers.rst#L68)).

Chương trình thứ hai đo giá của `div` trong một vòng push. Mỗi lần chạy push 200 triệu số thứ tự gói tin vào mảng 1024 phần tử `uint64_t`. Chế độ `mod` tính ô bằng `tail % cap` với `cap` = 1000, chế độ `mask` tính bằng `tail & mask` với `mask` = 1023. Hai giá trị được đọc từ biến `volatile`, nên compiler không biến chúng thành hằng số. Hai vòng đo là hai hàm không inline `push_mod` và `push_mask`, và Output in mã máy của chúng trước. Mỗi chế độ chạy 5 lần, xen kẽ, ghim vào CPU 2:

<details>
<summary>Code (slot_cost.cpp)</summary>

```cpp
// Cost of the slot computation in a ring push loop: tail % 1000 (the
// capacity is read at run time, so GCC emits div) versus tail & 1023.
// Each run times 200,000,000 pushes of packet sequence numbers into a
// buffer of 1024 uint64_t and prints ns per push and a checksum.
// The two loops are the non-inlined functions push_mod and push_mask.
// Build, show their machine code, then run (run.sh pins it to CPU 2 and
// interleaves the modes):
//   g++ -std=c++17 -O2 -Wall -Wextra slot_cost.cpp -o slot_cost
//   objdump -d --no-show-raw-insn -M intel -C slot_cost | sed -n 's/ *$//; /^[0-9a-f]* <push_m/,/ret$/p'
//   ./slot_cost mod 1 && ./slot_cost mask 1
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>

constexpr uint64_t pushes = 200000000;
volatile uint32_t ring_cap = 1000;
volatile uint32_t ring_mask = 1023;
uint64_t buf[1024];

__attribute__((noinline)) void push_mod(uint32_t cap) {
    uint32_t tail = 0;
    uint64_t seq = 1;
    for (uint64_t n = 0; n < pushes; ++n) {
        buf[tail % cap] = seq;
        ++tail;
        seq += 3;
    }
}

__attribute__((noinline)) void push_mask(uint32_t mask) {
    uint32_t tail = 0;
    uint64_t seq = 1;
    for (uint64_t n = 0; n < pushes; ++n) {
        buf[tail & mask] = seq;
        ++tail;
        seq += 3;
    }
}

int main(int argc, char **argv) {
    if (argc != 3 || (std::strcmp(argv[1], "mod") && std::strcmp(argv[1], "mask"))) {
        std::fprintf(stderr, "usage: %s <mod|mask> <run>\n", argv[0]);
        return 1;
    }
    const bool mod = std::strcmp(argv[1], "mod") == 0;
    const uint32_t cap = ring_cap;
    const uint32_t mask = ring_mask;
    const auto start = std::chrono::steady_clock::now();
    if (mod)
        push_mod(cap);
    else
        push_mask(mask);
    const auto stop = std::chrono::steady_clock::now();
    const double ns = std::chrono::duration<double, std::nano>(stop - start).count();
    uint64_t sum = 0;
    for (uint64_t v : buf)
        sum += v;
    std::printf("%s run %s: %.2f ns per push, checksum %llu\n", argv[1], argv[2],
                ns / double(pushes), (unsigned long long)sum);
    return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
# Runs slot_cost 5 times per mode, interleaved (mod 1, mask 1, mod 2, ...),
# pinned to CPU 2, each run under the shared lab lock; the result lines go
# to runs.txt, which is emptied first.
# Usage: bash run.sh
lock=${LOCK:-/tmp/lab.lock}
echo "ac online: $(cat /sys/class/power_supply/AC*/online)"
echo "cpu2 governor: $(cat /sys/devices/system/cpu/cpu2/cpufreq/scaling_governor)"
echo "cpu2 epp: $(cat /sys/devices/system/cpu/cpu2/cpufreq/energy_performance_preference)"
echo "cpu2 siblings: $(cat /sys/devices/system/cpu/cpu2/topology/thread_siblings_list)"
echo "loadavg before: $(cut -d' ' -f1-3 /proc/loadavg)"
: > runs.txt
for run in 1 2 3 4 5; do
    for mode in mod mask; do
        flock "${lock}" taskset -c 2 ./slot_cost "${mode}" "${run}" | tee -a runs.txt
    done
done
echo "loadavg after: $(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# Summarises runs.txt from run.sh: per mode the number of runs, the median
# and the min-max of ns per push, then the ratio and the difference of
# the medians.
# Usage: python3 sum.py runs.txt
import statistics
import sys

per_mode = {}
with open(sys.argv[1]) as runs:
    for line in runs:
        words = line.split()
        per_mode.setdefault(words[0], []).append(float(words[3]))

for mode in ("mod", "mask"):
    ns = per_mode[mode]
    print(f"{mode}: {len(ns)} runs, median {statistics.median(ns):.2f} ns per push, "
          f"min-max {min(ns):.2f}-{max(ns):.2f} ns")
ratio = statistics.median(per_mode["mod"]) / statistics.median(per_mode["mask"])
print(f"median mod / median mask = {ratio:.1f}")
diff = statistics.median(per_mode["mod"]) - statistics.median(per_mode["mask"])
print(f"median mod - median mask = {diff:.2f} ns per push")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra slot_cost.cpp -o slot_cost
objdump -d --no-show-raw-insn -M intel -C slot_cost | sed -n 's/ *$//; /^[0-9a-f]* <push_m/,/ret$/p'
# -> 00000000000012c0 <push_mod(unsigned int)>:
# ->     12c0:	endbr64
# ->     12c4:	mov    esi,0x1
# ->     12c9:	xor    ecx,ecx
# ->     12cb:	lea    r8,[rip+0x2d6e]        # 4040 <buf>
# ->     12d2:	nop    WORD PTR [rax+rax*1+0x0]
# ->     12d8:	mov    eax,ecx
# ->     12da:	xor    edx,edx
# ->     12dc:	add    ecx,0x1
# ->     12df:	div    edi
# ->     12e1:	mov    QWORD PTR [r8+rdx*8],rsi
# ->     12e5:	add    rsi,0x3
# ->     12e9:	cmp    ecx,0xbebc200
# ->     12ef:	jne    12d8 <push_mod(unsigned int)+0x18>
# ->     12f1:	ret
# -> 0000000000001300 <push_mask(unsigned int)>:
# ->     1300:	endbr64
# ->     1304:	mov    edx,0x1
# ->     1309:	xor    eax,eax
# ->     130b:	lea    rsi,[rip+0x2d2e]        # 4040 <buf>
# ->     1312:	nop    WORD PTR [rax+rax*1+0x0]
# ->     1318:	mov    ecx,edi
# ->     131a:	and    ecx,eax
# ->     131c:	add    eax,0x1
# ->     131f:	mov    QWORD PTR [rsi+rcx*8],rdx
# ->     1323:	add    rdx,0x3
# ->     1327:	cmp    eax,0xbebc200
# ->     132c:	jne    1318 <push_mask(unsigned int)+0x18>
# ->     132e:	ret
bash run.sh
# -> ac online: 1
# -> cpu2 governor: powersave
# -> cpu2 epp: balance_performance
# -> cpu2 siblings: 1-2
# -> loadavg before: 2.24 2.58 2.86
# -> mod run 1: 1.28 ns per push, checksum 599998499500
# -> mask run 1: 0.26 ns per push, checksum 614398426624
# -> mod run 2: 1.28 ns per push, checksum 599998499500
# -> mask run 2: 0.26 ns per push, checksum 614398426624
# -> mod run 3: 1.27 ns per push, checksum 599998499500
# -> mask run 3: 0.26 ns per push, checksum 614398426624
# -> mod run 4: 1.27 ns per push, checksum 599998499500
# -> mask run 4: 0.26 ns per push, checksum 614398426624
# -> mod run 5: 1.26 ns per push, checksum 599998499500
# -> mask run 5: 0.26 ns per push, checksum 614398426624
# -> loadavg after: 2.24 2.58 2.86
python3 sum.py runs.txt
# -> mod: 5 runs, median 1.27 ns per push, min-max 1.26-1.28 ns
# -> mask: 5 runs, median 0.26 ns per push, min-max 0.26-0.26 ns
# -> median mod / median mask = 4.9
# -> median mod - median mask = 1.01 ns per push
```

</details>

Output đọc như sau:

- **Mã máy.** Vòng lặp của `push_mod` là 8 lệnh, từ `12d8` tới `12ef`. `xor edx,edx` xóa nửa trên của số bị chia, `div edi` chia `tail` cho `cap`, và số dư trong `rdx` là ô của lệnh ghi `mov QWORD PTR [r8+rdx*8],rsi`. Vòng lặp của `push_mask` là 7 lệnh, từ `1318` tới `132c`, với `mov ecx,edi` và `and ecx,eax` thay cho `xor` và `div`. Phần còn lại giống nhau: `add ...,0x1` là `++tail`, `add ...,0x3` là `seq += 3`, còn `cmp ...,0xbebc200` (200000000) và `jne` khép vòng lặp.
- **Điều kiện.** Máy cắm sạc, governor `powersave` với EPP `balance_performance`, tải 2.24 cả trước và sau. Dòng `cpu2 siblings: 1-2` cho thấy CPU 1 và CPU 2 là hai hyperthread của cùng một P-core, dùng chung các đơn vị thực thi. CPU 1 không được giữ rảnh, nên việc chạy trên đó có thể làm vòng đo chậm đi. Hai chế độ chạy xen kẽ, để thay đổi của tải rơi vào cả hai như nhau.
- **Thời gian.** Thời gian một push là thời gian của cả thân vòng lặp: tính ô, một lệnh ghi 8 byte, hai lệnh cộng, một phép so sánh và một lệnh nhảy. `mask` cho 0.26 ns ở cả 5 lần chạy. `mod` có trung vị 1.27 ns (1.26-1.28 ns). Hai vòng lặp chỉ khác nhau ở phép tính ô, và `sum.py` in hiệu hai trung vị là 1.01 ns mỗi push, tỉ lệ là 4.9.
- **Throughput, không phải độ trễ.** Vòng lặp sau không chờ kết quả `div` của vòng trước, vì `tail` kế tiếp chỉ là `tail + 1`. Core có thể bắt đầu lệnh `div` sau trước khi lệnh trước xong, nên 1.01 ns là chi phí của `div` khi các vòng lặp chạy chồng lên nhau. Lab không đo độ trễ của một lệnh `div`. Xung nhịp cũng không được đo, nên số đo không đổi ra chu kỳ.
- **Checksum.** `mod` 599998499500 là tổng giá trị cuối cùng trong ô 0-999, tức 1000 + 3 × (199999000 + ... + 199999999). `mask` 614398426624 là tổng tương tự trên ô 0-1023, tức 1024 + 3 × (199998976 + ... + 199999999). Hai số giống nhau ở mọi lần chạy, nên lần chạy nào cũng làm đủ việc.

Mask rẻ hơn `div`, và ring dùng chỉ số 32 bit chạy tự do chỉ đúng qua mốc tràn khi `cap` là lũy thừa của 2 (mục 2.3). Vì vậy kfifo của Linux làm tròn sức chứa lên lũy thừa của 2 bằng `roundup_pow_of_two()` khi cấp phát. Comment cạnh đó ghi rằng kỹ thuật "let the indices wrap" chỉ đúng trong trường hợp này ([`kfifo.c`, dòng 28-31](https://elixir.bootlin.com/linux/v6.8/source/lib/kfifo.c#L28)). Các macro của `circ_buf.h` thì không làm tròn. Tài liệu gọi chúng là macro "for handling power-of-2 circular buffers" ([`circular-buffers.rst`, dòng 71](https://elixir.bootlin.com/linux/v6.8/source/Documentation/core-api/circular-buffers.rst#L71)), và chúng tính bằng `& ((size)-1)` ([`circ_buf.h`, dòng 16](https://elixir.bootlin.com/linux/v6.8/source/include/linux/circ_buf.h#L16)), nên người gọi phải tự đưa kích thước lũy thừa của 2. C++20 có sẵn hàm `std::bit_ceil` cho việc làm tròn này ([N4861, bit.pow.two](https://timsong-cpp.github.io/cppwp/n4861/bit.pow.two#6)). Giá phải trả là bộ nhớ: xin $2^k + 1$ ô thì nhận $2^{k+1}$ ô, gần gấp đôi.

Ring giữ chỉ số trong khoảng 0 tới `cap - 1` như hai cách đầu ở mục 2.2, hay trong `[0, 2*cap)` như ring `mirror`, thì không cần lũy thừa của 2. Mỗi lần tăng chỉ số dùng một phép so sánh: tới giới hạn thì đặt lại về 0, không cần `%`. Chỉ số khi đó không bao giờ tràn.

## 3. Thao tác

### 3.1. Push và pop

Code dưới đây là ring 8 ô với chỉ số chạy tự do, chưa có thread:

```cpp
struct ring {
    uint64_t buf[8];
    uint32_t head = 0, tail = 0;

    bool push(uint64_t v) {
        if (tail - head == 8) return false;
        buf[tail & 7] = v;
        ++tail;
        return true;
    }
    bool pop(uint64_t &v) {
        if (tail == head) return false;
        v = buf[head & 7];
        ++head;
        return true;
    }
};
```

Push làm ba bước theo thứ tự: kiểm còn chỗ, ghi ô, rồi mới tăng `tail`. Pop cũng vậy: kiểm có phần tử, đọc ô, rồi mới tăng `head`. Khi chỉ có một thread, thứ tự này chưa quan trọng. Khi producer và consumer là hai thread, tăng `tail` là cách producer báo ô đã có dữ liệu, và tăng `head` là cách consumer báo ô đã đọc xong (mục 5.1).

Pop chỉ tăng `head`, không xóa ô. Giá trị cũ còn nằm trong mảng tới lần ghi sau, như lab ở mục 4.2 in ra. Khi xem bộ nhớ của ring lúc debug, ô nằm ngoài khoảng từ `head` tới `tail` chứa dữ liệu cũ, không phải dữ liệu đang chờ.

### 3.2. Đọc ghi cả lô

Ring byte, như bộ đệm nhận của driver cổng serial, thường được ghi và đọc theo lô nhiều byte. Lô dài hơn chỗ trống chỉ được nhận tới hết chỗ trống. Dòng đầu của code dưới cắt `n` xuống còn `cap - (tail - head)`. Hàm ghi trả về `n` sau khi cắt để báo số byte đã ghi, như hàm `write` của lab bên dưới. Lô bắt đầu ở ô `off = tail & mask`, với `mask = cap - 1`. Nếu lô dài hơn `cap - off` byte, nó vắt qua cuối mảng và phải chép thành hai đoạn liền:

```cpp
n = std::min<size_t>(n, cap - (tail - head));
size_t off = tail & mask;
size_t first = std::min<size_t>(n, cap - off);
memcpy(buf + off, src, first);
memcpy(buf, src + first, n - first);
tail += n;
```

Đoạn đầu đi từ `off` tới cuối mảng, đoạn sau đi tiếp từ ô 0. Lô không vắt qua cuối mảng thì `n - first` bằng 0, và lệnh `memcpy` thứ hai không chép gì. `tail` chỉ tăng sau khi cả hai lệnh `memcpy` xong, vì tăng `tail` là cách báo các ô đã có dữ liệu (mục 3.1). Đọc cả lô thì làm đối xứng, với `head` thay cho `tail`.

`__kfifo_in()` của Linux làm đúng các bước này. Nó cắt lô theo chỗ trống rồi trả về số byte đã ghi ([`kfifo.c`, dòng 118-124](https://elixir.bootlin.com/linux/v6.8/source/lib/kfifo.c#L118)). Hàm chép `kfifo_copy_in()` mà nó gọi tách hai đoạn như trên, và chú thích ngay sau hai lệnh `memcpy` ghi rằng dữ liệu phải xong trước khi tăng chỉ số ([`kfifo.c`, dòng 102-110](https://elixir.bootlin.com/linux/v6.8/source/lib/kfifo.c#L102)).

Hình dưới là lần ghi vắt qua cuối mảng đầu tiên trong lab bên dưới. Ring 16 byte có `tail` ở ô 15, và lô 6 byte được chép theo hai cách:

<p align="center">
  <img src="images/two_segments.svg" alt="Lô 6 byte ghi vào ring 16 byte từ ô 15: chép hai đoạn thì ô 15 và ô 0-4 nhận đúng dữ liệu, chép một đoạn thì 5 byte rơi ra sau mảng">
</p>

Chép hai đoạn thì byte `0f` vào ô 15 và năm byte `10`-`14` vào ô 0-4. Chép một đoạn từ ô 15 thì năm byte sau rơi ra vùng nhớ ngay sau mảng, còn ô 0-4 giữ byte cũ. Consumer vẫn tách hai đoạn đúng cách, nên nó đọc ô 0-4 và nhận byte cũ.

Chương trình dưới đây giả lập một driver cổng serial làm producer, ghi byte nhận được vào ring 16 byte, và một consumer lấy byte ra. Hai việc chạy xen kẽ trong một thread, 1000000 thao tác, mỗi lô dài 1 tới 16 byte theo `std::mt19937` với seed 12345. Byte thứ `k` của luồng dữ liệu có giá trị `k & 0xFF`, nên consumer kiểm được từng byte. Bản sai `write_one_copy` chép cả lô bằng một `memcpy`. Mảng được đặt ngay trước một vùng `guard` cùng cỡ, để phần tràn rơi vào vùng đó thay vì làm hỏng bộ nhớ khác:

<details>
<summary>Code</summary>

```cpp
// A batch copy into or out of a byte ring can cross the end of the array, so
// it must be split into two contiguous segments (two memcpy). A serial-port
// driver writes received bytes into a 16-byte ring, a reader takes them out
// (both simulated in one thread, alternating calls). The broken variant copies
// each write as one segment from the slot offset. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra two_segments.cpp -o two_segments && ./two_segments
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <random>

constexpr uint32_t ring_size = 16;
constexpr uint32_t mask = ring_size - 1;
constexpr int total_ops = 1000000;

struct ring_mem {
    uint8_t buf[ring_size];
    uint8_t guard[ring_size];
};

struct uart_ring {
    ring_mem mem{};
    uint32_t head = 0;
    uint32_t tail = 0;
    bool one_copy = false;
    long split_writes = 0;
    long split_reads = 0;
    long spill_writes = 0;
    long spill_bytes = 0;

    size_t write(const uint8_t *src, size_t n) {
        n = std::min<size_t>(n, ring_size - (tail - head));
        size_t off = tail & mask;
        size_t first = std::min<size_t>(n, ring_size - off);
        if (one_copy) {
            // write_one_copy: no split; the 32-byte object keeps the copy in bounds
            uint8_t *base = reinterpret_cast<uint8_t *>(&mem);
            std::memcpy(base + off, src, n);
            if (off + n > ring_size) {
                spill_writes++;
                spill_bytes += off + n - ring_size;
            }
        } else {
            std::memcpy(mem.buf + off, src, first);
            std::memcpy(mem.buf, src + first, n - first);
            if (n > first) split_writes++;
        }
        tail += n;
        return n;
    }

    size_t read(uint8_t *dst, size_t n) {
        n = std::min<size_t>(n, tail - head);
        size_t off = head & mask;
        size_t first = std::min<size_t>(n, ring_size - off);
        std::memcpy(dst, mem.buf + off, first);
        std::memcpy(dst + first, mem.buf, n - first);
        if (n > first) split_reads++;
        head += n;
        return n;
    }
};

struct pending_write {
    uint64_t start;
    uint64_t len;
    int op;
};

static const char *unit(size_t n) { return n == 1 ? "byte" : "bytes"; }

static void print_buf(const char *label, const uart_ring &rx) {
    std::printf("%s", label);
    for (uint32_t i = 0; i < ring_size; i++) std::printf(" %02x", rx.mem.buf[i]);
    std::printf("\n");
}

static void print_bytes(const char *label, const uint8_t *data, size_t n) {
    std::printf("%s", label);
    for (size_t i = 0; i < n; i++) std::printf(" %02x", data[i]);
    std::printf("\n");
}

static void run(bool one_copy) {
    std::mt19937 rng(12345);
    std::uniform_int_distribution<int> batch(1, ring_size);
    uart_ring rx;
    rx.one_copy = one_copy;
    std::deque<uint8_t> model;
    std::deque<pending_write> writes;
    uint64_t written = 0, read_pos = 0;
    long bad_stream = 0, bad_model = 0;
    bool traced = false;
    uint64_t trace_end = 0;
    bool first_bad_seen = false;
    bool stale[ring_size] = {};
    long stale_reads = 0, stale_equal = 0, bad_fresh = 0;
    uint8_t src[ring_size], dst[ring_size];

    std::printf("== %s ==\n", one_copy ? "broken: write_one_copy" : "correct: two segments");
    for (int op = 0; op < total_ops; op++) {
        size_t want = batch(rng);
        if (op % 2 == 0) {
            for (size_t i = 0; i < want; i++) src[i] = (written + i) & 0xFF;
            uint32_t head0 = rx.head, tail0 = rx.tail;
            long spills0 = rx.spill_writes;
            size_t n = rx.write(src, want);
            size_t off = tail0 & mask;
            size_t first = std::min<size_t>(n, ring_size - off);
            if (n > 0) writes.push_back({written, n, op});
            for (size_t i = off; i < off + first; i++) stale[i] = false;
            for (size_t i = 0; i < n - first; i++) stale[i] = one_copy;
            for (size_t i = 0; i < n; i++) model.push_back(src[i]);
            if (!one_copy && !traced && n > first) {
                traced = true;
                trace_end = written + n;
                std::printf("first split write: op %d, asked %zu bytes, accepted %zu bytes\n", op, want, n);
                std::printf("  head %u, tail %u, off %zu, first %zu %s, second %zu %s\n",
                            head0, tail0, off, first, unit(first), n - first, unit(n - first));
                std::printf("  memcpy 1: buf[%zu..%zu] <- stream bytes %llu..%llu\n", off, off + first - 1,
                            (unsigned long long)written, (unsigned long long)(written + first - 1));
                std::printf("  memcpy 2: buf[0..%zu] <- stream bytes %llu..%llu\n", n - first - 1,
                            (unsigned long long)(written + first), (unsigned long long)(written + n - 1));
                print_buf("  buf after write:", rx);
            }
            if (one_copy && spills0 == 0 && rx.spill_writes == 1) {
                std::printf("first spill write: op %d, head %u, tail %u, off %zu, one memcpy of %zu bytes "
                            "to object bytes %zu..%zu\n",
                            op, head0, tail0, off, n, off, off + n - 1);
                std::printf("  %zu bytes for slots 0..%zu landed in guard[0..%zu]\n", n - first, n - first - 1,
                            n - first - 1);
                print_buf("  buf after write:", rx);
                print_bytes("  guard after write:", rx.mem.guard, n - first);
            }
            written += n;
        } else {
            uint32_t head0 = rx.head, tail0 = rx.tail;
            size_t n = rx.read(dst, want);
            size_t off = head0 & mask;
            size_t first = std::min<size_t>(n, ring_size - off);
            if (!one_copy && traced && read_pos < trace_end && n > 0) {
                std::printf("read op %d: head %u, tail %u, off %zu, first %zu %s, second %zu %s, stream bytes %llu..%llu\n",
                            op, head0, tail0, off, first, unit(first), n - first, unit(n - first),
                            (unsigned long long)read_pos,
                            (unsigned long long)(read_pos + n - 1));
                print_bytes("  bytes read:", dst, n);
            }
            for (size_t i = 0; i < n; i++) {
                uint64_t pos = read_pos + i;
                uint8_t expected = pos & 0xFF;
                bool from_stale = stale[(head0 + i) & mask];
                if (from_stale) {
                    stale_reads++;
                    if (dst[i] == expected) stale_equal++;
                } else if (dst[i] != expected) {
                    bad_fresh++;
                }
                if (dst[i] != model.front()) bad_model++;
                model.pop_front();
                if (dst[i] != expected) {
                    bad_stream++;
                    if (!first_bad_seen) {
                        first_bad_seen = true;
                        while (writes.front().start + writes.front().len <= pos) writes.pop_front();
                        std::printf("first mismatch: read op %d, stream byte %llu, expected %02x, read %02x, "
                                    "written by write op %d\n",
                                    op, (unsigned long long)pos, expected, dst[i], writes.front().op);
                    }
                }
            }
            read_pos += n;
            while (!writes.empty() && writes.front().start + writes.front().len <= read_pos) writes.pop_front();
        }
    }
    std::printf("operations: %d (%d writes, %d reads)\n", total_ops, total_ops / 2, total_ops / 2);
    std::printf("bytes written: %llu, bytes read: %llu, bytes left in ring: %u\n",
                (unsigned long long)written, (unsigned long long)read_pos, rx.tail - rx.head);
    if (one_copy) {
        std::printf("writes that spilled into guard: %ld of %d (%.2f %%)\n", rx.spill_writes, total_ops / 2,
                    100.0 * rx.spill_writes / (total_ops / 2));
        std::printf("bytes written into guard: %ld\n", rx.spill_bytes);
        std::printf("bytes read from a slot the spill should have filled: %ld (%ld equal to expected by chance)\n",
                    stale_reads, stale_equal);
        std::printf("mismatched bytes read from other slots: %ld\n", bad_fresh);
    } else {
        std::printf("writes split in two segments: %ld of %d (%.2f %%)\n", rx.split_writes, total_ops / 2,
                    100.0 * rx.split_writes / (total_ops / 2));
    }
    std::printf("reads split in two segments: %ld of %d (%.2f %%)\n", rx.split_reads, total_ops / 2,
                100.0 * rx.split_reads / (total_ops / 2));
    std::printf("mismatched bytes: %ld vs stream position, %ld vs deque model (of %llu bytes read)\n",
                bad_stream, bad_model, (unsigned long long)read_pos);
}

int main() {
    run(false);
    std::printf("\n");
    run(true);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra two_segments.cpp -o two_segments && ./two_segments
# -> == correct: two segments ==
# -> first split write: op 2, asked 6 bytes, accepted 6 bytes
# ->   head 15, tail 15, off 15, first 1 byte, second 5 bytes
# ->   memcpy 1: buf[15..15] <- stream bytes 15..15
# ->   memcpy 2: buf[0..4] <- stream bytes 16..20
# ->   buf after write: 10 11 12 13 14 05 06 07 08 09 0a 0b 0c 0d 0e 0f
# -> read op 3: head 15, tail 21, off 15, first 1 byte, second 2 bytes, stream bytes 15..17
# ->   bytes read: 0f 10 11
# -> read op 5: head 18, tail 24, off 2, first 1 byte, second 0 bytes, stream bytes 18..18
# ->   bytes read: 12
# -> read op 7: head 19, tail 28, off 3, first 9 bytes, second 0 bytes, stream bytes 19..27
# ->   bytes read: 13 14 15 16 17 18 19 1a 1b
# -> operations: 1000000 (500000 writes, 500000 reads)
# -> bytes written: 3534984, bytes read: 3534983, bytes left in ring: 1
# -> writes split in two segments: 189540 of 500000 (37.91 %)
# -> reads split in two segments: 189366 of 500000 (37.87 %)
# -> mismatched bytes: 0 vs stream position, 0 vs deque model (of 3534983 bytes read)
# ->
# -> == broken: write_one_copy ==
# -> first spill write: op 2, head 15, tail 15, off 15, one memcpy of 6 bytes to object bytes 15..20
# ->   5 bytes for slots 0..4 landed in guard[0..4]
# ->   buf after write: 00 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f
# ->   guard after write: 10 11 12 13 14
# -> first mismatch: read op 3, stream byte 16, expected 10, read 00, written by write op 2
# -> operations: 1000000 (500000 writes, 500000 reads)
# -> bytes written: 3534984, bytes read: 3534983, bytes left in ring: 1
# -> writes that spilled into guard: 189540 of 500000 (37.91 %)
# -> bytes written into guard: 945060
# -> bytes read from a slot the spill should have filled: 945060 (3351 equal to expected by chance)
# -> mismatched bytes read from other slots: 0
# -> reads split in two segments: 189366 of 500000 (37.87 %)
# -> mismatched bytes: 941709 vs stream position, 941709 vs deque model (of 3534983 bytes read)
```

</details>

Output đọc như sau:

- **Lần ghi tách đầu tiên.** Thao tác 0 và 1 ghi rồi đọc 15 byte, nên thao tác 2 bắt đầu ở `head = tail = 15`, `off = 15`. Lô 6 byte chỉ còn chỗ cho 1 byte trước cuối mảng. `memcpy` thứ nhất đặt byte 15 của luồng vào `buf[15]`, `memcpy` thứ hai đặt byte 16-20 vào `buf[0..4]`. Bản in mảng có `10 11 12 13 14` ở ô 0-4 và `0f` ở ô 15. Ô 5-14 vẫn giữ byte 5-14 của thao tác 0, đã đọc xong.
- **Các thao tác đọc tiếp.** Thao tác 3 là một lần đọc, và nó cũng phải tách: 1 byte từ ô 15, 2 byte từ ô 0-1, ra `0f 10 11`. Thao tác 5 ra `12`. Thao tác 7 ra `13 14`, rồi tới các byte của lần ghi sau.
- **Tổng của bản đúng.** 500000 lần ghi chép 3534984 byte, 500000 lần đọc lấy ra 3534983 byte. Hiệu 1 byte là byte còn trong ring lúc kết thúc. 189540 lần ghi (37.91%) và 189366 lần đọc (37.87%) vắt qua cuối mảng, nên nhánh hai đoạn chạy thường xuyên, không phải ca hiếm. Mọi byte đọc ra đều khớp cả giá trị `k & 0xFF` lẫn mô hình `std::deque`.
- **Bản sai.** Cùng seed nên cùng độ dài lô, cùng dãy `head` và `tail`. Lần ghi vắt qua cuối mảng đầu tiên vẫn là thao tác 2. Một `memcpy` 6 byte đặt byte 16-20 vào `guard[0..4]`, còn `buf[0..4]` giữ `00 01 02 03 04` của thao tác 0. Ngay thao tác đọc 3, ô 0 trả về `00` thay cho `10`.
- **Tổng của bản sai.** 189540 lần ghi tràn vào `guard`, đúng bằng số lần bản đúng phải tách, và đặt 945060 byte vào đó. Về sau consumer lấy ra đúng 945060 byte từ các ô lẽ ra nhận phần tràn. Trong số này, 941709 byte sai và 3351 byte trùng giá trị đúng. Byte cũ trong ô là byte của một vị trí cũ hơn trong luồng. Byte ở vị trí `k` có giá trị `k & 0xFF`, nên byte cũ chỉ trùng byte đúng khi hai vị trí cách nhau một bội số của 256. Không ô nào khác bị sai.

Có API không tự chép mà trả cho producer một con trỏ vào chỗ trống, để producer ghi thẳng vào ring. Chỗ trống vắt qua cuối mảng không liền trong bộ nhớ, nên API như vậy chỉ trả đoạn liền đầu tiên, từ vị trí ghi tới cuối mảng, như `DirectWriter` của `RingBuffer` trong Chromium ([`ring_buffer.h`, dòng 28-29](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/ring_buffer.h#28)).

## 4. Chính sách khi ring đầy

### 4.1. Chờ, từ chối hay ghi đè

Ring đầy mà producer còn phần tử thì có ba chính sách giữ nguyên sức chứa của ring:

<div align="center">

| Chính sách | Push khi ring đầy | Phần tử bị mất | Consumer biết mất qua |
|:---|:---|:---|:---|
| Chờ | Producer ngủ tới khi có chỗ | Không có | Không cần |
| Từ chối | Trả về `false`, hay `EAGAIN` với fd non-blocking (`O_NONBLOCK`) | Phần tử mới nhất | Bộ đếm của producer |
| Ghi đè | Bỏ phần tử cũ nhất bằng cách tăng `head` | Phần tử cũ nhất | Khoảng trống trong số thứ tự |

</div>

- **Chờ** không mất gì, nhưng producer bị kéo chậm theo consumer. Đây là backpressure, và lời giải bằng mutex với condition variable nằm ở [producer-consumer.md mục 3](../producer-consumer.md).
- **Từ chối** hợp với producer không được phép chờ, như hàm xử lý ngắt hay thread nhận gói tin. Phần tử bị mất là phần tử mới.
- **Ghi đè** hợp với log và trace, nơi sự kiện mới quan trọng hơn sự kiện cũ. Ghi đè nghĩa là producer tự tăng `head`. Khi đó `head` có hai thread ghi, nên ring ghi đè mất tính chất mỗi chỉ số chỉ có một thread ghi của mục 5.1.

Chương trình dưới đây cho một producer ghi 20 bản ghi log kiểu kernel vào ring 8 ô. Consumer là `reader` trong code. Mỗi bản ghi mang số thứ tự `seq` 64 bit, từ 1 tới 20. Cứ sau 4 bản ghi, consumer đọc một bản ghi. Sau bản ghi 20, consumer lấy hết phần còn lại. Producer nhanh hơn consumer nên ring đầy, và chương trình chạy cùng lịch đó với hai chính sách. `reject` từ chối bản ghi mới và đếm nó vào `refused`. `overwrite` bỏ bản ghi cũ nhất bằng cách tăng `head`, và đếm vào `overwritten`. Consumer giữ `expected_seq` và báo khoảng trống mỗi khi đọc được `seq` lớn hơn:

<details>
<summary>Code</summary>

```cpp
// When a ring is full the writer must block, refuse or overwrite. This program
// runs the same kernel-style log through an 8-slot ring twice: "reject" refuses
// a record when the ring is full, "overwrite" drops the oldest record to make
// room. Each record carries a 64-bit seq, so the reader finds lost records
// from gaps. After every 4th record the reader reads one; after record 20 it
// drains the ring. One thread, so the run is deterministic. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra full_policies.cpp -o full_policies && ./full_policies
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

constexpr uint32_t slots = 8;
constexpr uint32_t mask = slots - 1;
constexpr uint64_t total = 20;

const char *messages[] = {
    "usb 1-2: port reset",
    "eth0: link up 1000 Mbps",
    "sda: write cache flush",
    "cpu3: temperature above threshold",
};

struct record {
    uint64_t seq;
    const char *text;
};

enum class policy { reject, overwrite };

struct ring {
    record buf[slots];
    uint32_t head = 0;  // next record to read
    uint32_t tail = 0;  // next slot to write
    uint64_t overwritten = 0;
    uint32_t size() const { return tail - head; }

    // returns false when refused; *dropped gets the overwritten seq, or 0
    bool push(const record &rec, policy pol, uint64_t *dropped) {
        *dropped = 0;
        if (size() == slots) {
            if (pol == policy::reject) return false;
            *dropped = buf[head & mask].seq;
            ++head;
            ++overwritten;
        }
        buf[tail & mask] = rec;
        ++tail;
        return true;
    }
    bool pop(record &rec) {
        if (size() == 0) return false;
        rec = buf[head & mask];
        ++head;
        return true;
    }
};

std::string join(const std::vector<uint64_t> &seqs) {
    std::string out;
    for (uint64_t s : seqs) out += (out.empty() ? "" : " ") + std::to_string(s);
    return out.empty() ? "-" : out;
}

std::string ranges(const std::vector<uint64_t> &seqs) {
    std::string out;
    for (size_t i = 0; i < seqs.size();) {
        size_t j = i;
        while (j + 1 < seqs.size() && seqs[j + 1] == seqs[j] + 1) ++j;
        out += out.empty() ? "" : ", ";
        out += std::to_string(seqs[i]);
        if (j > i) out += "-" + std::to_string(seqs[j]);
        i = j + 1;
    }
    return out.empty() ? "none" : out;
}

struct reader {
    uint64_t expected_seq = 1;
    std::vector<uint64_t> read, seen_lost;

    bool read_one(ring &r) {
        record rec;
        if (!r.pop(rec)) return false;
        std::printf("  read  seq %2llu %-41s| head %2u tail %2u occ %u\n",
                    (unsigned long long)rec.seq, rec.text, r.head, r.tail, r.size());
        if (rec.seq > expected_seq) {
            uint64_t first = expected_seq, last = rec.seq - 1;
            std::printf("        gap: lost seq %llu-%llu (%llu records)\n",
                        (unsigned long long)first, (unsigned long long)last,
                        (unsigned long long)(last - first + 1));
            for (uint64_t s = first; s <= last; ++s) seen_lost.push_back(s);
        }
        read.push_back(rec.seq);
        expected_seq = rec.seq + 1;
        return true;
    }
};

void run(policy pol) {
    const char *name = pol == policy::reject ? "reject" : "overwrite";
    std::printf("policy %s: %u slots, %llu records\n", name, slots,
                (unsigned long long)total);
    ring r;
    reader rd;
    std::vector<uint64_t> refused, dropped;
    for (uint64_t batch = 1; batch <= total; batch += 4) {
        std::vector<uint64_t> stored, lost_now;
        for (uint64_t seq = batch; seq < batch + 4; ++seq) {
            record rec{seq, messages[(seq - 1) % 4]};
            uint64_t old = 0;
            if (r.push(rec, pol, &old)) {
                stored.push_back(seq);
                if (old) {
                    lost_now.push_back(old);
                    dropped.push_back(old);
                }
            } else {
                lost_now.push_back(seq);
                refused.push_back(seq);
            }
        }
        std::string what = "stored " + join(stored);
        if (!lost_now.empty())
            what += (pol == policy::reject ? ", refused " : ", overwrote ") + join(lost_now);
        std::printf("  write seq %2llu-%-2llu %-38s| head %2u tail %2u occ %u\n",
                    (unsigned long long)batch, (unsigned long long)(batch + 3),
                    what.c_str(), r.head, r.tail, r.size());
        if (batch + 3 < total) {
            rd.read_one(r);
        } else {
            std::vector<uint64_t> held;
            for (uint32_t i = r.head; i != r.tail; ++i) held.push_back(r.buf[i & mask].seq);
            std::printf("  ring before drain holds seq %s\n", join(held).c_str());
            while (rd.read_one(r)) {
            }
        }
    }
    const std::vector<uint64_t> &lost = pol == policy::reject ? refused : dropped;
    uint64_t counter = pol == policy::reject ? refused.size() : r.overwritten;
    std::vector<uint64_t> unseen;
    for (uint64_t s : lost) {
        bool seen = false;
        for (uint64_t g : rd.seen_lost) seen = seen || g == s;
        if (!seen) unseen.push_back(s);
    }
    std::printf("  written %llu, read %zu\n", (unsigned long long)total, rd.read.size());
    std::printf("  lost seq seen by the reader: %s (%zu records)\n",
                ranges(rd.seen_lost).c_str(), rd.seen_lost.size());
    std::printf("  lost seq the reader cannot see: %s (%zu records)\n",
                ranges(unseen).c_str(), unseen.size());
    std::printf("  %s counter %llu: seq %s\n",
                pol == policy::reject ? "refused" : "overwritten",
                (unsigned long long)counter, ranges(lost).c_str());
    std::printf("  check: written %llu = read %zu + %s %llu -> %s\n",
                (unsigned long long)total, rd.read.size(),
                pol == policy::reject ? "refused" : "overwritten",
                (unsigned long long)counter,
                total == rd.read.size() + counter ? "ok" : "MISMATCH");
}

int main() {
    run(policy::reject);
    run(policy::overwrite);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra full_policies.cpp -o full_policies && ./full_policies
# -> policy reject: 8 slots, 20 records
# ->   write seq  1-4  stored 1 2 3 4                        | head  0 tail  4 occ 4
# ->   read  seq  1 usb 1-2: port reset                      | head  1 tail  4 occ 3
# ->   write seq  5-8  stored 5 6 7 8                        | head  1 tail  8 occ 7
# ->   read  seq  2 eth0: link up 1000 Mbps                  | head  2 tail  8 occ 6
# ->   write seq  9-12 stored 9 10, refused 11 12            | head  2 tail 10 occ 8
# ->   read  seq  3 sda: write cache flush                   | head  3 tail 10 occ 7
# ->   write seq 13-16 stored 13, refused 14 15 16           | head  3 tail 11 occ 8
# ->   read  seq  4 cpu3: temperature above threshold        | head  4 tail 11 occ 7
# ->   write seq 17-20 stored 17, refused 18 19 20           | head  4 tail 12 occ 8
# ->   ring before drain holds seq 5 6 7 8 9 10 13 17
# ->   read  seq  5 usb 1-2: port reset                      | head  5 tail 12 occ 7
# ->   read  seq  6 eth0: link up 1000 Mbps                  | head  6 tail 12 occ 6
# ->   read  seq  7 sda: write cache flush                   | head  7 tail 12 occ 5
# ->   read  seq  8 cpu3: temperature above threshold        | head  8 tail 12 occ 4
# ->   read  seq  9 usb 1-2: port reset                      | head  9 tail 12 occ 3
# ->   read  seq 10 eth0: link up 1000 Mbps                  | head 10 tail 12 occ 2
# ->   read  seq 13 usb 1-2: port reset                      | head 11 tail 12 occ 1
# ->         gap: lost seq 11-12 (2 records)
# ->   read  seq 17 usb 1-2: port reset                      | head 12 tail 12 occ 0
# ->         gap: lost seq 14-16 (3 records)
# ->   written 20, read 12
# ->   lost seq seen by the reader: 11-12, 14-16 (5 records)
# ->   lost seq the reader cannot see: 18-20 (3 records)
# ->   refused counter 8: seq 11-12, 14-16, 18-20
# ->   check: written 20 = read 12 + refused 8 -> ok
# -> policy overwrite: 8 slots, 20 records
# ->   write seq  1-4  stored 1 2 3 4                        | head  0 tail  4 occ 4
# ->   read  seq  1 usb 1-2: port reset                      | head  1 tail  4 occ 3
# ->   write seq  5-8  stored 5 6 7 8                        | head  1 tail  8 occ 7
# ->   read  seq  2 eth0: link up 1000 Mbps                  | head  2 tail  8 occ 6
# ->   write seq  9-12 stored 9 10 11 12, overwrote 3 4      | head  4 tail 12 occ 8
# ->   read  seq  5 usb 1-2: port reset                      | head  5 tail 12 occ 7
# ->         gap: lost seq 3-4 (2 records)
# ->   write seq 13-16 stored 13 14 15 16, overwrote 6 7 8   | head  8 tail 16 occ 8
# ->   read  seq  9 usb 1-2: port reset                      | head  9 tail 16 occ 7
# ->         gap: lost seq 6-8 (3 records)
# ->   write seq 17-20 stored 17 18 19 20, overwrote 10 11 12| head 12 tail 20 occ 8
# ->   ring before drain holds seq 13 14 15 16 17 18 19 20
# ->   read  seq 13 usb 1-2: port reset                      | head 13 tail 20 occ 7
# ->         gap: lost seq 10-12 (3 records)
# ->   read  seq 14 eth0: link up 1000 Mbps                  | head 14 tail 20 occ 6
# ->   read  seq 15 sda: write cache flush                   | head 15 tail 20 occ 5
# ->   read  seq 16 cpu3: temperature above threshold        | head 16 tail 20 occ 4
# ->   read  seq 17 usb 1-2: port reset                      | head 17 tail 20 occ 3
# ->   read  seq 18 eth0: link up 1000 Mbps                  | head 18 tail 20 occ 2
# ->   read  seq 19 sda: write cache flush                   | head 19 tail 20 occ 1
# ->   read  seq 20 cpu3: temperature above threshold        | head 20 tail 20 occ 0
# ->   written 20, read 12
# ->   lost seq seen by the reader: 3-4, 6-8, 10-12 (8 records)
# ->   lost seq the reader cannot see: none (0 records)
# ->   overwritten counter 8: seq 3-4, 6-8, 10-12
# ->   check: written 20 = read 12 + overwritten 8 -> ok
```

</details>

Output đọc như sau:

- **Cùng số bản ghi mất.** Cả hai chính sách mất 8 trên 20 bản ghi, consumer nhận 12. Con số 8 do lịch quyết định. 20 bản ghi đến, consumer lấy 4 bản ghi trước lúc lấy hết, và ring giữ 8, nên 20 - 4 - 8 = 8 bản ghi không có chỗ.
- **`reject` mất bản ghi mới.** Mất 11-12, 14-16 và 18-20, mỗi bản ghi đến đúng lúc ring đầy (`occ 8`). Trước lúc lấy hết, ring giữ 5-10, 13 và 17: các bản ghi cũ chờ lâu, cộng 13 và 17 lọt vào sau mỗi lần đọc giải phóng một ô.
- **`overwrite` mất bản ghi cũ.** Mất 3-4, 6-8 và 10-12, mỗi bản ghi nằm ở `head` đúng lúc một bản ghi mới đến khi ring đầy. Trong một lượt ghi, `head` nhảy theo số bản ghi bị ghi đè (2 lên 4, 5 lên 8, 9 lên 12), dù trong lượt đó consumer không đọc bản ghi nào. Trước lúc lấy hết, ring giữ đúng 8 bản ghi cuối, 13-20.
- **Consumer thấy được bao nhiêu.** Với `overwrite`, consumer thấy cả 8 bản ghi mất qua các khoảng trống 3-4, 6-8 và 10-12. Sau mỗi lần mất luôn có một bản ghi mới hơn còn sống để lộ khoảng trống. Với `reject`, nó chỉ thấy 5 (khoảng trống 11-12 và 14-16). Bản ghi 18-20 bị từ chối sau bản ghi được nhận cuối cùng là 17, nên không bản ghi nào đến sau để lộ khoảng trống. Chỉ bộ đếm `refused` của producer tính đủ 8.
- **Cột chỉ số.** Phần `| head tail occ` là chỉ số chạy tự do sau mỗi bước, với `occ = tail - head`. `occ` không bao giờ quá 8. `tail` chỉ tăng theo bản ghi được nhận: 12 với `reject`, 20 với `overwrite`.

Kernel chọn ghi đè cho log: khi ring của printk đầy, descriptor (phần mô tả bản ghi) cũ nhất bị vô hiệu hóa để lấy chỗ cho bản ghi mới ([`printk_ringbuffer.c`, dòng 72-78](https://elixir.bootlin.com/linux/v6.8/source/kernel/printk/printk_ringbuffer.c#L72)). Consumer đọc qua `/dev/kmsg` mà bị ghi đè mất bản ghi thì lần `read()` sau trả về `EPIPE`, và số thứ tự 64 bit cho biết mất bao nhiêu ([`dev-kmsg`, dòng 41-48](https://elixir.bootlin.com/linux/v6.8/source/Documentation/ABI/testing/dev-kmsg#L41)).

Lab trên chạy trong một thread. Khi consumer chạy song song với producer, lần ghi đè có thể trúng đúng bản ghi consumer đang chép, và consumer nhận một bản ghi nửa cũ nửa mới (torn read). Vì vậy consumer kiểm lại số thứ tự sau khi chép, và bỏ bản ghi nếu số đó đã đổi. `prb_read()` của printk làm đúng bước này ([`printk_ringbuffer.c`, dòng 1830-1831](https://elixir.bootlin.com/linux/v6.8/source/kernel/printk/printk_ringbuffer.c#L1830)).

### 4.2. Đổi sức chứa

Cách thứ tư khi ring đầy là mở rộng ring. Ring có sức chứa cố định, nên muốn đổi sức chứa thì cấp phát mảng mới và chép phần tử sang, đúng thứ tự. Đổi sức chứa gồm cả thu nhỏ, và ring không thu nhỏ được xuống dưới số phần tử đang chứa.

Khi ring đang vòng, phần tử nằm thành hai đoạn, nên phải chép hai đoạn: từ `head` tới cuối mảng cũ, rồi từ ô 0 tới `tail`. Sau khi chép, `head = 0` và `tail` bằng số phần tử. Chép nguyên mảng cũ vào đầu mảng mới và giữ `head`, `tail` thì sai, vì ô của một chỉ số đổi theo `cap`. Với `cap` 8, chỉ số 11 nằm ở ô 3. Với `cap` 16, nó nằm ở ô 11.

Lab bên dưới tạo một ring 8 ô đang vòng: push gói 1-8, pop gói 1-5, rồi push gói 9-11. Khi đó `head` = 5, `tail` = 11, gói 6 7 8 nằm ở ô 5-7 và gói 9 10 11 ở ô 0-2. Hình dưới cho thấy hai cách mở rộng ring đó lên 16 ô. Chép hai đoạn đặt gói 6 tới 11 liền nhau ở ô 0-5. Chép nguyên mảng và giữ `head` 5, `tail` 11 thì pop đọc ô 5-10 và ra 6 7 8 0 0 0:

<p align="center">
  <img src="images/grow_unwrap.svg" alt="Ring 8 ô chứa 6 7 8 ở ô 5-7 và 9 10 11 ở ô 0-2. Mở rộng đúng thì 6 tới 11 nằm liền ở ô 0-5, chép nguyên mảng thì pop ra 6 7 8 0 0 0">
</p>

Chương trình dưới đây cho một driver mạng xếp id gói tin vào ring 8 ô, với chỉ số `uint32_t` chạy tự do và mask 7, rồi đưa ring tới đúng trạng thái trên. Chương trình mở rộng ring lên 16 ô hai lần, một lần chép hai đoạn, một lần chép nguyên mảng. Sau đó nó thử thu nhỏ ring còn 4 ô:

<details>
<summary>Code</summary>

```cpp
// Growing a wrapped ring needs an unwrap copy in two segments: [head..end of
// the array), then [0..tail). Copying the old array as it is into a bigger one
// breaks the order, and shrinking below the queued count must be refused.
// A network driver queues packet ids in an 8-slot ring with free-running
// head and tail. One thread, so the run is deterministic. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra grow.cpp -o grow && ./grow
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

struct ring {
    std::vector<int> buf;
    uint32_t head = 0;  // next packet to pop
    uint32_t tail = 0;  // next slot to fill
    uint32_t mask;
    explicit ring(uint32_t cap) : buf(cap), mask(cap - 1) {}
    uint32_t cap() const { return mask + 1; }
    uint32_t size() const { return tail - head; }
    bool push(int id) {
        if (size() == cap()) return false;
        buf[tail & mask] = id;
        ++tail;
        return true;
    }
    bool pop(int &id) {
        if (size() == 0) return false;
        id = buf[head & mask];
        ++head;
        return true;
    }
};

void show(const ring &r) {
    std::string line;
    for (uint32_t slot = 0; slot < r.cap(); ++slot) {
        bool live = ((slot - r.head) & r.mask) < r.size();
        line += " " + std::to_string(slot) + ":" + std::to_string(r.buf[slot]) + (live ? "*" : "");
    }
    std::printf("  slots%s\n", line.c_str());
    std::printf("  head %u (slot %u) tail %u (slot %u) occ %u, * = queued\n",
                r.head, r.head & r.mask, r.tail, r.tail & r.mask, r.size());
}

std::vector<int> drain(ring &r) {
    std::vector<int> out;
    int id;
    while (r.pop(id)) out.push_back(id);
    return out;
}

std::string join(const std::vector<int> &ids) {
    std::string out;
    for (int id : ids) out += (out.empty() ? "" : " ") + std::to_string(id);
    return out.empty() ? "-" : out;
}

std::vector<int> queued(const ring &r) {
    std::vector<int> out;
    for (uint32_t i = r.head; i != r.tail; ++i) out.push_back(r.buf[i & r.mask]);
    return out;
}

// copy [head..end) then [0..tail) into slots 0.. of a new array
bool resize_unwrap(ring &r, uint32_t new_cap) {
    uint32_t n = r.size();
    if (n > new_cap) {
        std::printf("  refused: %u packets queued, %u slots\n", n, new_cap);
        return false;
    }
    std::vector<int> fresh(new_cap);
    uint32_t start = r.head & r.mask;
    uint32_t first = std::min(n, r.cap() - start);
    int copies = 0;
    std::memcpy(fresh.data(), r.buf.data() + start, first * sizeof(int));
    ++copies;
    if (n > first) {
        std::memcpy(fresh.data() + first, r.buf.data(), (n - first) * sizeof(int));
        ++copies;
    }
    std::printf("  memcpy calls %d: %u packets from slots %u..%u", copies, first, start,
                start + first - 1);
    if (n > first) std::printf(", %u from slots 0..%u", n - first, n - first - 1);
    std::printf("\n");
    r.buf.swap(fresh);
    r.mask = new_cap - 1;
    r.head = 0;
    r.tail = n;
    return true;
}

// copy the old array as it is into slots 0..cap-1 of a bigger array
void grow_naive(ring &r, uint32_t new_cap) {
    std::vector<int> fresh(new_cap);
    std::memcpy(fresh.data(), r.buf.data(), r.cap() * sizeof(int));
    std::printf("  memcpy calls 1: slots 0..%u as they are, head and tail kept\n", r.cap() - 1);
    r.buf.swap(fresh);
    r.mask = new_cap - 1;
}

ring wrapped() {
    ring r(8);
    int id;
    for (int p = 1; p <= 8; ++p) r.push(p);
    for (int i = 0; i < 5; ++i) r.pop(id);
    for (int p = 9; p <= 11; ++p) r.push(p);
    return r;
}

void compare(const std::vector<int> &before, const std::vector<int> &after) {
    int wrong = 0;
    std::vector<int> lost;
    for (size_t i = 0; i < after.size(); ++i)
        if (i >= before.size() || after[i] != before[i]) ++wrong;
    for (int id : before)
        if (std::find(after.begin(), after.end(), id) == after.end()) lost.push_back(id);
    std::printf("  popped %zu, wrong position %d, lost %s\n", after.size(), wrong,
                join(lost).c_str());
}

int main() {
    std::printf("wrapped ring: push 1..8, pop 5, push 9..11\n");
    ring r = wrapped();
    show(r);
    std::vector<int> before = queued(r);
    std::printf("  queued in order: %s\n", join(before).c_str());

    std::printf("grow_unwrap(16)\n");
    resize_unwrap(r, 16);
    show(r);
    std::vector<int> out = drain(r);
    std::printf("  pop all: %s\n", join(out).c_str());
    compare(before, out);

    std::printf("grow_naive(16) on the same wrapped ring\n");
    r = wrapped();
    grow_naive(r, 16);
    show(r);
    out = drain(r);
    std::printf("  pop all: %s\n", join(out).c_str());
    compare(before, out);

    std::printf("shrink(4) on the same wrapped ring\n");
    r = wrapped();
    resize_unwrap(r, 4);
    int id;
    std::vector<int> popped;
    for (int i = 0; i < 3; ++i) {
        r.pop(id);
        popped.push_back(id);
    }
    std::printf("  pop 3: %s\n", join(popped).c_str());
    show(r);
    before = queued(r);
    std::printf("shrink(4) again\n");
    resize_unwrap(r, 4);
    show(r);
    out = drain(r);
    std::printf("  pop all: %s\n", join(out).c_str());
    compare(before, out);
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra grow.cpp -o grow && ./grow
# -> wrapped ring: push 1..8, pop 5, push 9..11
# ->   slots 0:9* 1:10* 2:11* 3:4 4:5 5:6* 6:7* 7:8*
# ->   head 5 (slot 5) tail 11 (slot 3) occ 6, * = queued
# ->   queued in order: 6 7 8 9 10 11
# -> grow_unwrap(16)
# ->   memcpy calls 2: 3 packets from slots 5..7, 3 from slots 0..2
# ->   slots 0:6* 1:7* 2:8* 3:9* 4:10* 5:11* 6:0 7:0 8:0 9:0 10:0 11:0 12:0 13:0 14:0 15:0
# ->   head 0 (slot 0) tail 6 (slot 6) occ 6, * = queued
# ->   pop all: 6 7 8 9 10 11
# ->   popped 6, wrong position 0, lost -
# -> grow_naive(16) on the same wrapped ring
# ->   memcpy calls 1: slots 0..7 as they are, head and tail kept
# ->   slots 0:9 1:10 2:11 3:4 4:5 5:6* 6:7* 7:8* 8:0* 9:0* 10:0* 11:0 12:0 13:0 14:0 15:0
# ->   head 5 (slot 5) tail 11 (slot 11) occ 6, * = queued
# ->   pop all: 6 7 8 0 0 0
# ->   popped 6, wrong position 3, lost 9 10 11
# -> shrink(4) on the same wrapped ring
# ->   refused: 6 packets queued, 4 slots
# ->   pop 3: 6 7 8
# ->   slots 0:9* 1:10* 2:11* 3:4 4:5 5:6 6:7 7:8
# ->   head 8 (slot 0) tail 11 (slot 3) occ 3, * = queued
# -> shrink(4) again
# ->   memcpy calls 1: 3 packets from slots 0..2
# ->   slots 0:9* 1:10* 2:11* 3:0
# ->   head 0 (slot 0) tail 3 (slot 3) occ 3, * = queued
# ->   pop all: 9 10 11
# ->   popped 3, wrong position 0, lost -
```

</details>

Output đọc như sau:

- **Ring đang vòng.** Dấu `*` đánh dấu 6 ô đang chờ: 5, 6, 7, 0, 1, 2. Ô 3 và 4 vẫn giữ 4 và 5, vì pop chỉ tăng `head`, không xóa ô (mục 3.1).
- **`grow_unwrap(16)`.** Hai lần `memcpy` cho 6 gói: 3 gói từ ô 5-7, tức từ `head & mask` tới cuối mảng cũ, rồi 3 gói từ ô 0-2. Ring mới có `head` 0, `tail` 6, các gói nằm ở ô 0-5 đúng thứ tự, và pop ra `6 7 8 9 10 11`.
- **`grow_naive(16)`.** Chép ô 0-7 như cũ và giữ `head` 5, `tail` 11. Với mask 15, ô của chỉ số `i` là `i & 15` chứ không còn là `i & 7`. Pop đọc ô 5-10, được 6 7 8 rồi `0 0 0` từ ô 8-10 mà lần chép không ghi tới (mảng mới khởi tạo bằng 0). Ba số 0 đó là 3 lần pop sai vị trí. Gói 9 10 11 vẫn nằm ở ô 0-2, nhưng các ô này nằm ngoài khoảng ô 5-10 mà pop đọc, nên lần pop hết không lấy ra chúng.
- **`shrink(4)`.** Thu nhỏ khi còn 6 gói đang chờ bị từ chối, vì 4 ô không chứa nổi 6 gói. Pop 3 gói (6 7 8) xong thì ring còn 3 gói, và lần `shrink(4)` thứ hai thành công. Lần này chỉ cần 1 `memcpy`: sau 3 lần pop, `head` = 8 rơi vào ô 0, nên 3 gói nằm liền ở ô 0-2. Cùng một hàm chép hai đoạn khi phần tử vòng qua cuối mảng và một đoạn khi không.

Pipe của Linux đổi sức chứa đúng theo cách này, với mỗi ô là một `struct pipe_buffer` trỏ tới một page chứa dữ liệu ([`pipe_fs_i.h`, dòng 18-19](https://elixir.bootlin.com/linux/v6.8/source/include/linux/pipe_fs_i.h#L18)). `pipe_resize_ring()` trả về `EBUSY` khi số ô mới nhỏ hơn số ô đang chứa dữ liệu, và chép ring đang vòng bằng hai lệnh `memcpy` rồi đặt lại hai chỉ số về đầu mảng mới ([`fs/pipe.c`, dòng 1290-1317](https://elixir.bootlin.com/linux/v6.8/source/fs/pipe.c#L1290)). [pipe.md mục 5](../../process/ipc/pipe/pipe.md) đo các giới hạn này từ phía chương trình gọi `fcntl(F_SETPIPE_SZ)`.

## 5. Nhiều producer và consumer

### 5.1. Một producer, một consumer

Khi chỉ có một producer và một consumer, ring không cần lock, miễn là nó không dùng biến `count` chung (mục 2.2). Lý do nằm ở việc thread nào ghi biến nào:

<div align="center">

| Biến | Thread ghi | Thread đọc |
|:---|:---|:---|
| `tail` | Producer | Producer và consumer |
| `head` | Consumer | Consumer và producer |
| Ô `buf[i]` | Producer, khi ô nằm ngoài khoảng đang chờ | Consumer, khi ô nằm trong khoảng đang chờ |

</div>

Mỗi biến chỉ có một thread ghi, nên không có phép đọc rồi ghi nào của hai thread chồng lên nhau trên cùng một biến. Việc còn lại là thứ tự. Consumer thấy `tail` mới thì phải thấy cả dữ liệu producer đã ghi vào ô trước đó. Producer thấy `head` mới thì consumer phải đọc xong ô đó rồi. C++ diễn đạt hai điều này bằng cặp release và acquire:

```cpp
bool push(uint64_t v) {
    uint32_t t = tail.load(std::memory_order_relaxed);
    if (t - head.load(std::memory_order_acquire) == cap) return false;
    buf[t & mask] = v;
    tail.store(t + 1, std::memory_order_release);
    return true;
}

bool pop(uint64_t &v) {
    uint32_t h = head.load(std::memory_order_relaxed);
    if (tail.load(std::memory_order_acquire) == h) return false;
    v = buf[h & mask];
    head.store(h + 1, std::memory_order_release);
    return true;
}
```

- **Chỉ số của mình đọc bằng `relaxed`.** Không thread nào khác ghi nó. Theo quy tắc coherence, thread vừa ghi một biến atomic thì các lần đọc sau của nó thấy giá trị đó hoặc một giá trị mới hơn ([memory-order.md mục 3.1](../../memory-order/memory-order.md)). Vì vậy nó đọc lại đúng giá trị chính nó ghi lần trước.
- **Producer công bố ô bằng `tail`.** Lệnh ghi ô đứng trước `tail.store` với `release`. Consumer đọc `tail` bằng `acquire` trước khi đọc ô. Consumer thấy `t + 1` thì lần ghi ô xảy ra trước lần đọc ô (happens-before, [memory-order.md mục 3.2](../../memory-order/memory-order.md)).
- **Consumer trả ô bằng `head`.** Lệnh đọc ô đứng trước `head.store` với `release`. Producer đọc `head` bằng `acquire` trước khi ghi lại ô đó, nên không ghi vào ô consumer còn đang đọc.
- **`head` và `tail` là `std::atomic<uint32_t>`.** Kiểu này lock-free trên x86-64 ([atomic.md mục 3.4](../../atomic/atomic.md)). Cách chọn memory order nói chung nằm ở [memory-order.md mục 6](../../memory-order/memory-order.md).

Nếu `tail.store` dùng `relaxed`, phần cứng x86-64 vẫn giữ thứ tự hai lần ghi, nhưng compiler được dời lệnh ghi ô ra sau lệnh lưu `tail` ([memory-order.md mục 2.1](../../memory-order/memory-order.md)). ThreadSanitizer cũng báo data race giữa lần ghi ô và lần đọc ô, như lab message passing ở [memory-order.md mục 3.2](../../memory-order/memory-order.md).

Tài liệu circular buffer của Linux nêu đúng điều kiện này: mỗi lúc chỉ một producer ghi vào và chỉ một consumer lấy ra, "but the two sides can operate simultaneously" ([`circular-buffers.rst`, dòng 146-148](https://elixir.bootlin.com/linux/v6.8/source/Documentation/core-api/circular-buffers.rst#L146)). Lamport đã viết một ring như vậy năm 1983, với `HEAD` và `TAIL` là hai số nguyên chạy tự do lấy modulo m làm vị trí. PUT và GET chạy song song, và mỗi bên chỉ tăng chỉ số của mình bằng một thao tác nguyên tử ([mục 3.4, hình 6](https://lamport.azurewebsites.net/pubs/spec.pdf)).

io_uring dùng quy tắc này giữa process và kernel: process là producer của hàng submission (SQ), kernel là producer của hàng completion (CQ). Header ghi rõ kernel điều khiển head của SQ và tail của CQ, còn process điều khiển tail của SQ và head của CQ ([`io_uring_types.h`, dòng 116-121](https://elixir.bootlin.com/linux/v6.8/source/include/linux/io_uring_types.h#L116)).

Không có lock không có nghĩa là miễn phí. Mỗi push đọc `head` mà consumer vừa ghi, mỗi pop đọc `tail` mà producer vừa ghi, nên cache line của hai chỉ số đi qua lại giữa hai core (mục 6.2).

Cài đặt đầy đủ của ring SPSC, gồm bản sao chỉ số, cách đặt chỉ số vào cache line và ca lỗi khi sai memory order chạy thật, nằm ở [spsc.md mục 2 tới 5](types/spsc/spsc.md).

### 5.2. Bốn loại ring

Số producer và consumer quyết định chỉ số nào có nhiều thread ghi. Một chỉ số có hai thread ghi thì chuỗi "đọc chỉ số, dùng ô, ghi chỉ số + 1" không còn an toàn. Hai thread có thể đọc cùng một giá trị và dùng cùng một ô. Vì vậy các thread phải giành ô bằng một phép đọc, sửa, ghi nguyên tử trên chỉ số, như CAS (compare-and-swap, [cas.md](../../atomic/cas/cas.md)) hay `fetch_add` ([atomic.md mục 3.2](../../atomic/atomic.md)). Mục 5.3 cho thấy ring mất gói và giao gói cũ ra sao khi bỏ qua bước này. Theo số producer và consumer, ring chia thành bốn loại:

<div align="center">

| Loại | Producer | Consumer | Chỉ số có nhiều thread ghi | Cần thêm |
|:---|---:|---:|:---|:---|
| SPSC (single producer, single consumer) | 1 | 1 | Không có | Release và acquire trên hai chỉ số |
| SPMC (single producer, multiple consumer) | 1 | Nhiều | `head` | Consumer giành ô bằng phép nguyên tử như CAS |
| MPSC (multiple producer, single consumer) | Nhiều | 1 | `tail` | Producer giành ô bằng CAS hay `fetch_add`, rồi báo ô đã ghi xong |
| MPMC (multiple producer, multiple consumer) | Nhiều | Nhiều | Cả hai | Cả hai việc trên |

</div>

Với nhiều producer, giành ô và ghi ô là hai bước tách rời. Producer A giành được ô 5, producer B giành ô 6 và ghi xong trước A. Nếu consumer chỉ nhìn chỉ số mà producer dùng để giành ô, chỉ số này đã lên 7, nên consumer có thể đọc ô 5 khi A chưa ghi xong. Vì vậy ring nhiều producer cần hai thứ: một chỗ để giành ô (reserve) và một chỗ để công bố ô đã ghi xong (publish), theo đúng thứ tự. Nhiều consumer thì đối xứng: consumer giành ô để đọc, và producer chỉ được ghi lại ô khi consumer đã đọc xong.

`rte_ring` của DPDK làm đúng như vậy, với một cặp `head`, `tail` riêng cho mỗi phía ([`rte_ring_core.h`, dòng 68-70](https://github.com/DPDK/dpdk/blob/v23.11/lib/ring/rte_ring_core.h#L68)): ở phía producer, `prod.head` dùng để giành ô và `prod.tail` dùng để công bố. Producer giành ô bằng CAS trên `prod.head` ([`rte_ring_c11_pvt.h`, dòng 95-103](https://github.com/DPDK/dpdk/blob/v23.11/lib/ring/rte_ring_c11_pvt.h#L95)), ghi ô, chờ các producer giành ô trước nó công bố xong, rồi mới lưu `prod.tail` bằng store release ([dòng 20-28](https://github.com/DPDK/dpdk/blob/v23.11/lib/ring/rte_ring_c11_pvt.h#L20)).

Thuật toán của từng loại nằm trong note riêng. Ring SPSC nằm ở [spsc.md](types/spsc/spsc.md). Ring MPSC nằm ở [mpsc.md](types/mpsc/mpsc.md), với hai cách công bố: theo thứ tự giành ô như `rte_ring`, hay bằng cờ trên từng ô. Hai loại còn lại sẽ viết sau, ở `multithread/producer-consumer/ring-buffer/types/spmc/` và `multithread/producer-consumer/ring-buffer/types/mpmc/`.

> Với mọi số producer và consumer, một mutex bọc cả ring luôn đúng, như lời giải ở [producer-consumer.md mục 3](../producer-consumer.md). Khi chỉ một phía có nhiều thread, chỉ cần khóa phía đó. Comment của kfifo ghi: "For multiple writer and one reader there is only a need to lock the writer" ([`kfifo.h`, dòng 30-36](https://elixir.bootlin.com/linux/v6.8/source/include/linux/kfifo.h#L30)). Lab ở mục 5.3 đo cách này.

### 5.3. Hai producer trên ring SPSC

Ring SPSC chỉ đúng khi mỗi chỉ số có một thread ghi, và code của nó không có bước nào phát hiện khi điều kiện này bị vi phạm. Ở lab dưới đây, hai producer cùng gọi `push` của mục 5.1 mà không lock. Cả 5 lần chạy đều kết thúc bình thường và không báo lỗi, nhưng trong 2000000 gói consumer nhận, chỉ 323183-396291 gói là gói mới. Phần còn lại là gói cũ, gói lặp hay ô chưa từng được ghi.

Chương trình dưới đây dùng đúng `push` và `pop` của mục 5.1, trên ring 1024 ô với chỉ số `uint32_t` chạy tự do. Producer là các thread bắt gói (capture thread), consumer là một thread nhận gói. Mỗi gói là `(id << 32) | seq`, với `id` là số của thread bắt gói và `seq` chạy từ 1 tới 1000000. Push bị từ chối thì thread bắt gói thử lại tới khi được, nên tổng số gói được gửi là 1000000 với một thread bắt gói và 2000000 với hai. Chương trình có ba chế độ:

- `one`: một thread bắt gói.
- `two`: hai thread bắt gói cùng gọi `push`, không lock.
- `two_locked`: hai thread bắt gói giữ chung một mutex quanh `push`, consumer không lock.

Thread bắt gói chạy trên CPU 2 và CPU 6, consumer trên CPU 4. Consumer dừng khi đã lấy đủ tổng số gói được gửi. Nếu chưa xong sau 3 s, một watchdog dừng mọi thread. Consumer phân loại từng gói theo các `seq` đã nhận của từng thread bắt gói. Nó còn đếm hai điều chỉ để quan sát, không làm đổi cách `pop` chạy: số lần `tail` lùi, và số lần pop vẫn lấy ô dù `tail` vừa đọc nằm sau `head`. `run.sh` in điều kiện đo rồi chạy 5 vòng, mỗi vòng đủ ba chế độ, và `sum.py` tính trung vị cùng khoảng min-max:

<details>
<summary>Code (two_producers.cpp)</summary>

```cpp
// A lock-free single-producer single-consumer ring of 1024 packet slots, fed
// by capture threads that push packets (producer id << 32 | seq, seq =
// 1..1000000 per capture thread, retried until push succeeds) and drained by
// one consumer thread that classifies every packet it takes.
//   one        one capture thread calls push
//   two        two capture threads call the same push, no lock
//   two_locked two capture threads hold one mutex around push
//              (the consumer takes no lock)
// Capture threads run on CPUs 2 and 6, the consumer on CPU 4. The consumer
// stops after taking as many packets as were pushed in total; otherwise a
// watchdog stops every thread 3 s after the start.
// Per packet taken: zero (slot never written), new (seq not seen yet; a jump
// forward adds to gaps and missing), old_or_dup (seq at or below one already
// taken). Observed only: tail_backward (tail lower than on the consumer's
// previous look), behind (a pop that went ahead although the tail it loaded
// was behind head), push_full and pop_empty (refused attempts). Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread two_producers.cpp -o two_producers
//   ./two_producers two 1
#include <immintrin.h>
#include <pthread.h>
#include <sched.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

using clock_type = std::chrono::steady_clock;

constexpr uint32_t cap = 1024;
constexpr uint32_t mask = cap - 1;
constexpr uint32_t per_producer = 1000000;

struct ring {
    alignas(64) std::atomic<uint32_t> head{0};  // next index to read
    alignas(64) std::atomic<uint32_t> tail{0};  // next index to write
    alignas(64) uint64_t buf[cap] = {};

    bool push(uint64_t v) {
        uint32_t t = tail.load(std::memory_order_relaxed);
        if (t - head.load(std::memory_order_acquire) == cap) return false;
        buf[t & mask] = v;
        tail.store(t + 1, std::memory_order_release);
        return true;
    }

    // Same as the plain pop; t_seen only reports the tail it loaded.
    bool pop(uint64_t &v, uint32_t &t_seen) {
        uint32_t h = head.load(std::memory_order_relaxed);
        t_seen = tail.load(std::memory_order_acquire);
        if (t_seen == h) return false;
        v = buf[h & mask];
        head.store(h + 1, std::memory_order_release);
        return true;
    }
};

ring packets;
std::mutex push_lock;
std::atomic<bool> go{false};
std::atomic<bool> stop{false};
std::atomic<int> ready{0};
std::atomic<int> done{0};
bool stopped[3];  // consumer, capture 1, capture 2: left through the watchdog

void start_on(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof set, &set);
    ready.fetch_add(1, std::memory_order_release);
    while (!go.load(std::memory_order_acquire)) _mm_pause();
}

void capture(uint32_t id, int cpu, bool locked, uint32_t &sent, uint64_t &push_full) {
    start_on(cpu);
    for (uint32_t seq = 1; seq <= per_producer; ++seq) {
        uint64_t packet = (static_cast<uint64_t>(id) << 32) | seq;
        for (;;) {
            bool ok;
            if (locked) {
                std::lock_guard<std::mutex> guard(push_lock);
                ok = packets.push(packet);
            } else {
                ok = packets.push(packet);
            }
            if (ok) break;
            ++push_full;
            if (stop.load(std::memory_order_relaxed)) {
                stopped[id] = true;
                done.fetch_add(1, std::memory_order_release);
                return;
            }
            _mm_pause();
        }
        sent = seq;
    }
    done.fetch_add(1, std::memory_order_release);
}

struct tally {
    uint32_t expected[3] = {0, 1, 1};
    uint64_t received = 0, fresh = 0, old_or_dup = 0, zero = 0, missing = 0, gaps = 0;
    uint64_t tail_backward = 0, behind = 0, pop_empty = 0;
    clock_type::time_point end;
};

void consume(uint64_t total, tally &c) {
    start_on(4);
    uint32_t last_t = 0;
    while (c.received < total) {
        uint64_t packet;
        uint32_t t;
        uint32_t h = static_cast<uint32_t>(c.received);  // head: only we move it
        bool ok = packets.pop(packet, t);
        if (static_cast<int32_t>(t - last_t) < 0) ++c.tail_backward;
        last_t = t;
        if (!ok) {
            ++c.pop_empty;
            if (stop.load(std::memory_order_relaxed)) {
                stopped[0] = true;
                break;
            }
            continue;
        }
        if (t - h > cap) ++c.behind;
        ++c.received;
        if (packet == 0) {
            ++c.zero;
            continue;
        }
        uint32_t id = static_cast<uint32_t>(packet >> 32);
        uint32_t seq = static_cast<uint32_t>(packet);
        uint32_t &e = c.expected[id];
        if (seq < e) {
            ++c.old_or_dup;
            continue;
        }
        ++c.fresh;
        if (seq > e) {
            ++c.gaps;
            c.missing += seq - e;
        }
        e = seq + 1;
    }
    c.end = clock_type::now();
    done.fetch_add(1, std::memory_order_release);
}

int main(int argc, char **argv) {
    if (argc != 3 || (std::strcmp(argv[1], "one") != 0 &&
                      std::strcmp(argv[1], "two") != 0 &&
                      std::strcmp(argv[1], "two_locked") != 0)) {
        std::fprintf(stderr, "usage: two_producers <one|two|two_locked> <run>\n");
        return 2;
    }
    const char *mode = argv[1];
    const int producers = std::strcmp(mode, "one") == 0 ? 1 : 2;
    const bool locked = std::strcmp(mode, "two_locked") == 0;
    const uint64_t total = static_cast<uint64_t>(producers) * per_producer;

    uint32_t sent[3] = {0, 0, 0};
    uint64_t push_full[3] = {0, 0, 0};
    tally c;
    std::thread consumer(consume, total, std::ref(c));
    std::thread capture_1(capture, 1u, 2, locked, std::ref(sent[1]), std::ref(push_full[1]));
    std::thread capture_2;
    if (producers == 2)
        capture_2 = std::thread(capture, 2u, 6, locked, std::ref(sent[2]),
                                std::ref(push_full[2]));

    while (ready.load(std::memory_order_acquire) < producers + 1) _mm_pause();
    auto start = clock_type::now();
    go.store(true, std::memory_order_release);
    bool watchdog = false;
    while (done.load(std::memory_order_acquire) < producers + 1) {
        if (clock_type::now() - start >= std::chrono::seconds(3)) {
            stop.store(true, std::memory_order_relaxed);
            watchdog = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    capture_1.join();
    if (capture_2.joinable()) capture_2.join();
    consumer.join();

    uint64_t total_sent = 0, total_full = 0;
    for (int id = 1; id <= producers; ++id) {
        total_sent += sent[id];
        total_full += push_full[id];
        c.missing += sent[id] - (c.expected[id] - 1);  // after the last one taken
    }
    std::string waiting;
    const char *names[3] = {"consumer_empty", "capture_1_full", "capture_2_full"};
    for (int i = 0; i < 3; ++i)
        if (stopped[i]) waiting += (waiting.empty() ? "" : ",") + std::string(names[i]);
    if (waiting.empty()) waiting = "none";
    bool sums_ok = c.fresh + c.missing == total_sent &&
                   c.received == c.fresh + c.old_or_dup + c.zero;
    double ms = std::chrono::duration<double, std::milli>(c.end - start).count();
    double ns_per_item = c.received ? ms * 1e6 / static_cast<double>(c.received) : 0.0;
    std::printf("mode=%s run=%s sent=%llu received=%llu new=%llu old_or_dup=%llu "
                "zero=%llu missing=%llu gaps=%llu tail_backward=%llu behind=%llu "
                "push_full=%llu pop_empty=%llu head=%u tail=%u end=%s waiting=%s "
                "sums=%s elapsed_ms=%.1f ns_per_item=%.1f\n",
                mode, argv[2], static_cast<unsigned long long>(total_sent),
                static_cast<unsigned long long>(c.received),
                static_cast<unsigned long long>(c.fresh),
                static_cast<unsigned long long>(c.old_or_dup),
                static_cast<unsigned long long>(c.zero),
                static_cast<unsigned long long>(c.missing),
                static_cast<unsigned long long>(c.gaps),
                static_cast<unsigned long long>(c.tail_backward),
                static_cast<unsigned long long>(c.behind),
                static_cast<unsigned long long>(total_full),
                static_cast<unsigned long long>(c.pop_empty),
                packets.head.load(), packets.tail.load(),
                watchdog ? "watchdog" : "all_taken", waiting.c_str(),
                sums_ok ? "ok" : "broken", ms, ns_per_item);
    return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# Prints the test conditions, then runs two_producers in 5 interleaved rounds
# of (one, two, two_locked) under the shared lab lock, appending one line per
# run to runs.txt. Build two_producers first, then run:
#   bash run.sh
lock=${LOCK:-/tmp/lab.lock}
echo "ac_online=$(cat /sys/class/power_supply/AC*/online)"
for cpu in 2 4 6; do
    dir=/sys/devices/system/cpu/cpu${cpu}
    echo "cpu${cpu} governor=$(cat ${dir}/cpufreq/scaling_governor)" \
         "epp=$(cat ${dir}/cpufreq/energy_performance_preference)" \
         "smt_siblings=$(cat ${dir}/topology/thread_siblings_list)"
done
echo "loadavg before: $(cut -d' ' -f1-3 /proc/loadavg)"
: > runs.txt
for run in 1 2 3 4 5; do
    for mode in one two two_locked; do
        flock "${lock}" ./two_producers "${mode}" "${run}" | tee -a runs.txt
    done
done
echo "loadavg after: $(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# Summarizes runs.txt written by run.sh. Per mode: the number of runs, how
# many ended with every packet taken and how many by the watchdog, and how
# many had no error (new == sent, old_or_dup, zero and missing all 0). For
# one and two_locked: median (min-max) of ns per item and the ratio of the
# medians; for two: median (min-max) of new, old_or_dup, missing,
# tail_backward and behind. Run:
#   python3 sum.py runs.txt
import statistics
import sys

modes = ["one", "two", "two_locked"]
runs = {m: [] for m in modes}
with open(sys.argv[1]) as f:
    for line in f:
        fields = dict(kv.split("=", 1) for kv in line.split())
        runs[fields["mode"]].append(fields)


def clean(r):
    return (r["new"] == r["sent"] and r["old_or_dup"] == "0"
            and r["zero"] == "0" and r["missing"] == "0")


def spread(values, fmt):
    med = statistics.median(values)
    return f"{fmt(med)} ({fmt(min(values))}-{fmt(max(values))})"


def num(v):
    # a median of an even number of runs can end in .5 or .05
    return f"{v:.2f}".rstrip("0").rstrip(".")


medians = {}
for m in modes:
    rs = runs[m]
    taken = sum(r["end"] == "all_taken" for r in rs)
    print(f"{m}: runs={len(rs)} all_taken={taken} watchdog={len(rs) - taken} "
          f"no_error={sum(clean(r) for r in rs)}")
    if m == "two":
        for key, unit in [("new", "packets"), ("old_or_dup", "packets"),
                          ("missing", "packets"), ("tail_backward", "looks"),
                          ("behind", "pops")]:
            print(f"  {key}: {spread([int(r[key]) for r in rs], num)} {unit}")
    else:
        ns = [float(r["ns_per_item"]) for r in rs]
        medians[m] = statistics.median(ns)
        print(f"  ns per item: {spread(ns, lambda v: num(v) + ' ns')}")
print(f"two_locked / one (medians of ns per item): "
      f"{medians['two_locked'] / medians['one']:.1f}")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread two_producers.cpp -o two_producers
bash run.sh
# -> ac_online=1
# -> cpu2 governor=powersave epp=balance_performance smt_siblings=1-2
# -> cpu4 governor=powersave epp=balance_performance smt_siblings=3-4
# -> cpu6 governor=powersave epp=balance_performance smt_siblings=6-7
# -> loadavg before: 2.68 2.66 2.86
# -> mode=one run=1 sent=1000000 received=1000000 new=1000000 old_or_dup=0 zero=0 missing=0 gaps=0 tail_backward=0 behind=0 push_full=18135 pop_empty=547218 head=1000000 tail=1000000 end=all_taken waiting=none sums=ok elapsed_ms=22.9 ns_per_item=22.9
# -> mode=two run=1 sent=2000000 received=2000000 new=396291 old_or_dup=1599340 zero=4369 missing=1603709 gaps=2468 tail_backward=109055 behind=1999893 push_full=0 pop_empty=81 head=2000000 tail=1016541 end=all_taken waiting=none sums=ok elapsed_ms=36.8 ns_per_item=18.4
# -> mode=two_locked run=1 sent=2000000 received=2000000 new=2000000 old_or_dup=0 zero=0 missing=0 gaps=0 tail_backward=0 behind=0 push_full=0 pop_empty=243631210 head=2000000 tail=2000000 end=all_taken waiting=none sums=ok elapsed_ms=506.3 ns_per_item=253.2
# -> mode=one run=2 sent=1000000 received=1000000 new=1000000 old_or_dup=0 zero=0 missing=0 gaps=0 tail_backward=0 behind=0 push_full=18756 pop_empty=2683 head=1000000 tail=1000000 end=all_taken waiting=none sums=ok elapsed_ms=6.2 ns_per_item=6.2
# -> mode=two run=2 sent=2000000 received=2000000 new=337563 old_or_dup=1657136 zero=5301 missing=1662437 gaps=2368 tail_backward=125908 behind=1999937 push_full=0 pop_empty=86 head=2000000 tail=1062290 end=all_taken waiting=none sums=ok elapsed_ms=30.6 ns_per_item=15.3
# -> mode=two_locked run=2 sent=2000000 received=2000000 new=2000000 old_or_dup=0 zero=0 missing=0 gaps=0 tail_backward=0 behind=0 push_full=0 pop_empty=249463475 head=2000000 tail=2000000 end=all_taken waiting=none sums=ok elapsed_ms=519.5 ns_per_item=259.8
# -> mode=one run=3 sent=1000000 received=1000000 new=1000000 old_or_dup=0 zero=0 missing=0 gaps=0 tail_backward=0 behind=0 push_full=5467 pop_empty=133465 head=1000000 tail=1000000 end=all_taken waiting=none sums=ok elapsed_ms=10.2 ns_per_item=10.2
# -> mode=two run=3 sent=2000000 received=2000000 new=346207 old_or_dup=1648402 zero=5391 missing=1653793 gaps=2570 tail_backward=95933 behind=1999947 push_full=0 pop_empty=180 head=2000000 tail=1003609 end=all_taken waiting=none sums=ok elapsed_ms=32.8 ns_per_item=16.4
# -> mode=two_locked run=3 sent=2000000 received=2000000 new=2000000 old_or_dup=0 zero=0 missing=0 gaps=0 tail_backward=0 behind=0 push_full=0 pop_empty=235749038 head=2000000 tail=2000000 end=all_taken waiting=none sums=ok elapsed_ms=476.7 ns_per_item=238.4
# -> mode=one run=4 sent=1000000 received=1000000 new=1000000 old_or_dup=0 zero=0 missing=0 gaps=0 tail_backward=0 behind=0 push_full=1684 pop_empty=315408 head=1000000 tail=1000000 end=all_taken waiting=none sums=ok elapsed_ms=22.4 ns_per_item=22.4
# -> mode=two run=4 sent=2000000 received=2000000 new=342349 old_or_dup=1649967 zero=7684 missing=1657651 gaps=2739 tail_backward=90975 behind=1999932 push_full=0 pop_empty=73 head=2000000 tail=1023697 end=all_taken waiting=none sums=ok elapsed_ms=33.9 ns_per_item=17.0
# -> mode=two_locked run=4 sent=2000000 received=2000000 new=2000000 old_or_dup=0 zero=0 missing=0 gaps=0 tail_backward=0 behind=0 push_full=0 pop_empty=254531169 head=2000000 tail=2000000 end=all_taken waiting=none sums=ok elapsed_ms=521.7 ns_per_item=260.9
# -> mode=one run=5 sent=1000000 received=1000000 new=1000000 old_or_dup=0 zero=0 missing=0 gaps=0 tail_backward=0 behind=0 push_full=28747 pop_empty=29326 head=1000000 tail=1000000 end=all_taken waiting=none sums=ok elapsed_ms=7.5 ns_per_item=7.5
# -> mode=two run=5 sent=2000000 received=2000000 new=323183 old_or_dup=1672050 zero=4767 missing=1676817 gaps=2738 tail_backward=107320 behind=1999973 push_full=0 pop_empty=159 head=2000000 tail=1005749 end=all_taken waiting=none sums=ok elapsed_ms=29.2 ns_per_item=14.6
# -> mode=two_locked run=5 sent=2000000 received=2000000 new=2000000 old_or_dup=0 zero=0 missing=0 gaps=0 tail_backward=0 behind=0 push_full=0 pop_empty=256410814 head=2000000 tail=2000000 end=all_taken waiting=none sums=ok elapsed_ms=517.1 ns_per_item=258.6
# -> loadavg after: 2.86 2.70 2.87
python3 sum.py runs.txt
# -> one: runs=5 all_taken=5 watchdog=0 no_error=5
# ->   ns per item: 10.2 ns (6.2 ns-22.9 ns)
# -> two: runs=5 all_taken=5 watchdog=0 no_error=0
# ->   new: 342349 (323183-396291) packets
# ->   old_or_dup: 1649967 (1599340-1672050) packets
# ->   missing: 1657651 (1603709-1676817) packets
# ->   tail_backward: 107320 (90975-125908) looks
# ->   behind: 1999937 (1999893-1999973) pops
# -> two_locked: runs=5 all_taken=5 watchdog=0 no_error=5
# ->   ns per item: 258.6 ns (238.4 ns-260.9 ns)
# -> two_locked / one (medians of ns per item): 25.4
```

</details>

Mỗi dòng của Output có các cột sau:

<div align="center">

| Cột | Ý nghĩa |
|:---|:---|
| `sent`, `received` | Số lần push thành công, số lần pop thành công |
| `new` | Số gói có `seq` lớn hơn mọi `seq` đã nhận của cùng thread bắt gói |
| `old_or_dup` | Số gói có `seq` không lớn hơn một `seq` đã nhận, tức gói cũ hay gói lặp |
| `zero` | Số lần pop lấy một ô còn giá trị 0, tức ô chưa từng được ghi |
| `missing` | Số gói đã gửi mà không đến như gói mới, bằng `sent - new` |
| `gaps` | Số lần dãy `seq` của một thread bắt gói nhảy cóc |
| `tail_backward` | Số lần consumer thấy `tail` nhỏ hơn lần nhìn trước |
| `behind` | Số lần pop vẫn lấy ô dù `tail` vừa đọc nằm sau `head` |
| `push_full`, `pop_empty` | Số lần push thấy ring đầy, số lần pop thấy ring rỗng |
| `head`, `tail` | Giá trị cuối của hai chỉ số |
| `end`, `waiting` | `all_taken` khi consumer lấy đủ số gói, `watchdog` khi watchdog phải dừng. `waiting` ghi thread bị dừng |
| `sums` | `ok` khi `new + missing = sent` và `received = new + old_or_dup + zero` |

</div>

Output đọc như sau:

- **Điều kiện.** Máy cắm sạc, CPU 2, 4 và 6 chạy governor `powersave` với EPP `balance_performance`. Tải 2.68 trước và 2.86 sau trên 22 CPU. Cột `smt_siblings` cho thấy ba CPU nằm trên ba core khác nhau, với các cặp hyperthread 1-2, 3-4 và 6-7. CPU 1, 3 và 7 không được giữ rảnh. Mỗi lần chạy giữ file khóa chung của các lab đo thời gian (`flock` trong `run.sh`), nên không lab đo thời gian nào khác chạy cùng lúc.
- **`one` đúng cả 5 lần.** `sent`, `received` và `new` đều là 1000000. `old_or_dup`, `zero`, `missing`, `tail_backward` và `behind` bằng 0, và cuối cùng `head = tail = 1000000`. `tail` chỉ có một thread ghi, và thread đó luôn lưu `t + 1` sau khi chính nó đọc `t`, nên `tail` chỉ tăng.
- **Thời gian của `one`.** Trung vị là 10.2 ns mỗi gói (6.2-22.9 ns). Thời gian đi theo số lần consumer thấy ring rỗng. Xếp theo `pop_empty`, năm lần chạy cho 2683 lần rỗng và 6.2 ns, 29326 và 7.5 ns, 133465 và 10.2 ns, 315408 và 22.4 ns, 547218 và 22.9 ns. Consumer càng phải chờ thread bắt gói thì lần chạy càng chậm, nên ở các lần chậm, thread bắt gói quyết định tốc độ.
- **`two_locked` đúng cả 5 lần.** `sent`, `received` và `new` đều là 2000000. `old_or_dup`, `zero`, `missing`, `tail_backward`, `behind` và `push_full` bằng 0, và `head = tail = 2000000`. Mutex biến chuỗi đọc `tail`, ghi ô, lưu `tail` thành việc của một thread tại một thời điểm, nên `tail` lại chỉ có một thread ghi. Consumer không cần lock, vì `head` vốn chỉ có một thread ghi.
- **Giá của mutex.** Trung vị là 258.6 ns mỗi gói (238.4-260.9 ns), và `sum.py` in tỉ lệ so với `one` là 25.4. Consumer thấy ring rỗng 235749038-256410814 lần mỗi lần chạy, còn push không lần nào thấy ring đầy. Vậy consumer chờ, và push có lock quyết định tốc độ. Mỗi push phải lấy và trả một mutex dùng chung giữa CPU 2 và CPU 6.
- **`two` kết thúc bình thường ở cả 5 lần.** Mọi lần đều có `end=all_taken`, `waiting=none` và `sums=ok`. `sent`, `received` và `head` cuối đều là 2000000, và không lần nào cần watchdog.
- **`two` giao gói cũ.** Trong 2000000 gói consumer nhận, `new` chỉ là 323183-396291 (trung vị 342349). `old_or_dup` là 1599340-1672050, và `zero` là 4369-7684. `missing` là 1603709-1676817, trong 2368-2739 lần nhảy cóc (`gaps`). Vì `sent = received`, hai đẳng thức của `sums` cho `missing = old_or_dup + zero`, ví dụ lần 1 có 1599340 + 4369 = 1603709. Mỗi gói cũ hay ô 0 mà consumer nhận đứng thay chỗ một gói không đến như gói mới.
- **Consumer chạy trước `tail`.** `behind` là 1999893-1999973. Ở gần như mọi lần pop, `tail` consumer vừa đọc nằm sau `head`, và pop vẫn lấy ô vì nó chỉ kiểm `tail == head`. Số lần pop không như vậy chỉ là 2000000 - 1999973 = 27 tới 2000000 - 1999893 = 107 mỗi lần chạy. Consumer thấy `tail` lùi 90975-125908 lần mỗi lần chạy (`tail_backward`). `tail` cuối chỉ là 1003609-1062290, dù cả 2000000 lần push đều lưu một giá trị `tail`.
- **Push không lần nào thấy đầy.** `push_full` bằng 0 ở cả 5 lần, còn `pop_empty` chỉ là 73-180. Khi `tail` nằm sau `head`, hiệu `t - head` theo kiểu `uint32_t` gần $2^{32}$ chứ không bằng 1024, nên phép kiểm đầy không đúng. Hai thread bắt gói cứ ghi, consumer cứ lấy, và lần chạy kết thúc khi consumer lấy đủ 2000000 gói. Phần lớn gói lấy ra là gói cũ, nên `ns_per_item` của `two` (14.6-18.4 ns) không phải tốc độ giao gói.

Code cho phép hai con đường làm mất gói dưới đây. Chúng là suy luận từ code và các bộ đếm, không phải số đo. Không bộ đếm nào đếm riêng từng con đường, nên lab không cho biết con đường nào chiếm phần lớn.

1. **Hai push dùng cùng một ô.** Thread 1 đọc `tail = 500` và qua phép kiểm đầy. Thread 2 cũng đọc `tail = 500` và cũng qua. Cả hai ghi vào ô `500 & 1023`, lần ghi sau đè lần ghi trước, rồi cả hai lưu `tail = 501`. Hai lần push đều được đếm trong `sent`, nhưng một gói đã mất. Gói kế tiếp được nhận của thread đó hiện ra thành một lần nhảy cóc (`gaps`, `missing`).
2. **Một push lưu `tail` cũ.** Thread 1 đọc `tail = 500` và ghi ô, nhưng lần lưu `tail` của nó bị chậm lại. Trong lúc đó thread 2 push ở 500-504 (`tail = 505`), và consumer pop 500-502 (`head = 503`). Lần lưu `tail = 501` của thread 1 giờ mới tới, nên `tail` lùi xuống dưới `head`. Pop thấy `tail = 501` khác `head = 503`, nên vẫn đọc ô 503 và tăng `head`. Từ ô 505 trở đi, consumer đọc các ô chưa được ghi ở vòng này, tức gói của vòng trước (`old_or_dup`), hay 0 nếu ô chưa từng được ghi (`zero`). Hai thread bắt gói thì ghi tiếp từ 501, vào các ô consumer đã đi qua ở vòng này.

Con đường thứ hai khớp với các bộ đếm còn lại của `two`. `head` chỉ tăng khi `tail != head`, nên `head` chỉ vượt được `tail` sau khi `tail` lùi. Khi đã vượt, pop lấy ô ở mọi lần, trừ khi `tail` rơi đúng vào `head`, và điều đó chỉ xảy ra 73-180 lần mỗi lần chạy (`pop_empty`). Vì vậy `behind` gần bằng số lần pop và `push_full` bằng 0. `zero` lớn hơn 1024 vì consumer ở trước `tail` có thể đi hết một vòng ring trước khi các thread bắt gói ghi tới mọi ô. Ở vòng sau, nó đọc lại các ô chưa ghi đó. Cả hai con đường đều làm một lần push lưu một `tail` không thêm ô mới nào. Con đường thứ nhất lưu cùng một giá trị hai lần, con đường thứ hai lưu một giá trị cũ. Đó là lý do `tail` cuối chỉ là 1003609-1062290 sau 2000000 lần push thành công.

Trong C++, hai thread bắt gói cùng ghi một ô `buf` là data race. Consumer đọc một ô đang được ghi mà chưa được công bố cũng vậy. Data race là hành vi không xác định (undefined behavior, [memory-order.md mục 3.3](../../memory-order/memory-order.md)). Output chỉ cho biết compiler và CPU của lab đã làm gì. Đổi số producer hay số consumer là đổi loại ring (mục 5.2), không phải đổi một tham số.

## 6. Hiệu năng

### 6.1. So sánh với deque và list

Ring cấp phát mảng một lần lúc tạo. Ở lab dưới đây, một lượt push và pop của ring tốn 1.3 ns, của `std::deque` 2.7 ns và của `std::list` 19.0 ns, tính theo trung vị của 5 lần chạy. Sau khi tạo, push và pop của ring chỉ ghi hay đọc một ô và tăng một chỉ số. `std::deque` và `std::list` cũng làm được hàng đợi FIFO, nhưng chúng cấp phát bộ nhớ trong lúc chạy.

Chương trình dưới đây giữ 64 mẫu nhiệt độ kiểu `long` trong một hàng đợi, và chạy ở trạng thái ổn định: 10 triệu lần thêm một mẫu (`push_back`) rồi lấy một mẫu (`pop_front`). `operator new` và `operator delete` được thay bằng bản đếm số lần gọi trong pha đo. Ring có 128 ô trong một `std::vector` cấp phát trước pha đo, với chỉ số `uint32_t` chạy tự do và mask 127. Ring không kiểm đầy hay rỗng, vì hàng luôn giữ đúng 64 mẫu. Ba container chạy 5 vòng xen kẽ, ghim vào CPU 2:

<details>
<summary>Code (fifo_cost.cpp)</summary>

```cpp
// A FIFO of sensor samples in steady state: a ring buffer, std::deque and
// std::list each take one sample in and one out 10,000,000 times while
// holding 64 samples. A replacement operator new/delete counts the heap
// calls of the measured phase. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra fifo_cost.cpp -o fifo_cost
//   ./fifo_cost <ring|deque|list> <run>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <list>
#include <new>
#include <vector>

constexpr int prefill = 64;
constexpr long iterations = 10000000;

// heap counters, only active during the measured phase
static bool counting = false;
static long new_calls = 0;
static long delete_calls = 0;
static long bytes_requested = 0;
constexpr int hist_slots = 8;
static std::size_t hist_size[hist_slots];
static long hist_count[hist_slots];

static void record_new(std::size_t size) {
    if (!counting) return;
    ++new_calls;
    bytes_requested += static_cast<long>(size);
    for (int i = 0; i < hist_slots; ++i) {
        if (hist_count[i] == 0) hist_size[i] = size;
        if (hist_size[i] == size) {
            ++hist_count[i];
            return;
        }
    }
}

static void *checked_alloc(std::size_t size) {
    record_new(size);
    void *mem = std::malloc(size ? size : 1);
    if (!mem) throw std::bad_alloc();
    return mem;
}

static void *aligned_alloc_checked(std::size_t size, std::align_val_t align) {
    record_new(size);
    std::size_t al = static_cast<std::size_t>(align);
    std::size_t rounded = (size + al - 1) / al * al;
    void *mem = std::aligned_alloc(al, rounded ? rounded : al);
    if (!mem) throw std::bad_alloc();
    return mem;
}

static void release(void *mem) {
    if (!mem) return;
    if (counting) ++delete_calls;
    std::free(mem);
}

void *operator new(std::size_t size) { return checked_alloc(size); }
void *operator new[](std::size_t size) { return checked_alloc(size); }
void *operator new(std::size_t size, const std::nothrow_t &) noexcept {
    try { return checked_alloc(size); } catch (...) { return nullptr; }
}
void *operator new[](std::size_t size, const std::nothrow_t &) noexcept {
    try { return checked_alloc(size); } catch (...) { return nullptr; }
}
void *operator new(std::size_t size, std::align_val_t align) {
    return aligned_alloc_checked(size, align);
}
void *operator new[](std::size_t size, std::align_val_t align) {
    return aligned_alloc_checked(size, align);
}
void operator delete(void *mem) noexcept { release(mem); }
void operator delete[](void *mem) noexcept { release(mem); }
void operator delete(void *mem, std::size_t) noexcept { release(mem); }
void operator delete[](void *mem, std::size_t) noexcept { release(mem); }
void operator delete(void *mem, const std::nothrow_t &) noexcept { release(mem); }
void operator delete[](void *mem, const std::nothrow_t &) noexcept { release(mem); }
void operator delete(void *mem, std::align_val_t) noexcept { release(mem); }
void operator delete[](void *mem, std::align_val_t) noexcept { release(mem); }
void operator delete(void *mem, std::size_t, std::align_val_t) noexcept { release(mem); }
void operator delete[](void *mem, std::size_t, std::align_val_t) noexcept { release(mem); }

// ring of 128 slots with free-running indices
struct sample_ring {
    std::vector<long> slots = std::vector<long>(128);
    uint32_t head = 0, tail = 0;
    static constexpr uint32_t mask = 127;
    void push(long sample) { slots[tail++ & mask] = sample; }
    long pop() { return slots[head++ & mask]; }
};

struct sample_deque {
    std::deque<long> samples;
    void push(long sample) { samples.push_back(sample); }
    long pop() {
        long sample = samples.front();
        samples.pop_front();
        return sample;
    }
};

struct sample_list {
    std::list<long> samples;
    void push(long sample) { samples.push_back(sample); }
    long pop() {
        long sample = samples.front();
        samples.pop_front();
        return sample;
    }
};

// temperature in millidegrees, varying a little per reading
static long reading(long i) { return 21000 + (i * 7919) % 1000; }

template <typename queue>
static void measure(const char *name, int run) {
    queue fifo;
    for (long i = 0; i < prefill; ++i) fifo.push(reading(i));

    counting = true;
    auto start = std::chrono::steady_clock::now();
    uint64_t checksum = 0;
    for (long i = prefill; i < prefill + iterations; ++i) {
        fifo.push(reading(i));
        checksum += static_cast<uint64_t>(fifo.pop());
    }
    auto stop = std::chrono::steady_clock::now();
    counting = false;

    double ns = std::chrono::duration<double, std::nano>(stop - start).count();
    char sizes[256] = "none";
    int used = 0;
    for (int i = 0; i < hist_slots && hist_count[i] > 0; ++i)
        used += std::snprintf(sizes + used, sizeof sizes - used, "%s%zux%ld",
                              i ? "," : "", hist_size[i], hist_count[i]);
    std::printf("%-5s run=%d ns_per_op=%.1f new=%ld delete=%ld bytes=%ld "
                "sizes=%s checksum=%llu\n",
                name, run, ns / iterations, new_calls, delete_calls,
                bytes_requested, sizes,
                static_cast<unsigned long long>(checksum));
}

int main(int argc, char **argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: fifo_cost <ring|deque|list> <run>\n");
        return 2;
    }
    int run = std::atoi(argv[2]);
    if (std::strcmp(argv[1], "ring") == 0) measure<sample_ring>("ring", run);
    else if (std::strcmp(argv[1], "deque") == 0) measure<sample_deque>("deque", run);
    else if (std::strcmp(argv[1], "list") == 0) measure<sample_list>("list", run);
    else {
        std::fprintf(stderr, "unknown container: %s\n", argv[1]);
        return 2;
    }
    return 0;
}
```

</details>

<details>
<summary>Code (run.sh)</summary>

```bash
#!/bin/bash
# Prints the run conditions, then 5 interleaved rounds of ring, deque, list,
# each pinned to CPU 2 under the shared lab lock, appending to runs.txt.
# Run: bash run.sh   (LOCK may point to another lock file)
lock=${LOCK:-/tmp/lab.lock}
echo "ac_online=$(cat /sys/class/power_supply/AC*/online)"
echo "cpu2_governor=$(cat /sys/devices/system/cpu/cpu2/cpufreq/scaling_governor)"
echo "cpu2_epp=$(cat /sys/devices/system/cpu/cpu2/cpufreq/energy_performance_preference)"
echo "loadavg_before=$(cut -d' ' -f1-3 /proc/loadavg)"
: > runs.txt
for run in 1 2 3 4 5; do
    for container in ring deque list; do
        flock "${lock}" taskset -c 2 ./fifo_cost "${container}" "${run}" | tee -a runs.txt
    done
done
echo "loadavg_after=$(cut -d' ' -f1-3 /proc/loadavg)"
```

</details>

<details>
<summary>Code (sum.py)</summary>

```python
# Summarises runs.txt from fifo_cost: per container the runs, median and
# min-max ns per push+pop, allocations per 1,000,000 push+pop, bytes
# requested per push+pop, and each median relative to the ring's median.
# Run: python3 sum.py runs.txt
import statistics
import sys

ITERATIONS = 10_000_000
rows = {}
for line in open(sys.argv[1]):
    name, *fields = line.split()
    values = dict(field.split("=", 1) for field in fields)
    rows.setdefault(name, []).append(values)

ring_median = statistics.median(float(v["ns_per_op"]) for v in rows["ring"])
for name in ("ring", "deque", "list"):
    runs = rows[name]
    ns = [float(v["ns_per_op"]) for v in runs]
    news = {int(v["new"]) for v in runs}
    byte_counts = {int(v["bytes"]) for v in runs}
    median = statistics.median(ns)
    allocs = ", ".join(f"{n * 1_000_000 / ITERATIONS:.0f}" for n in sorted(news))
    per_op = ", ".join(f"{b / ITERATIONS:g}" for b in sorted(byte_counts))
    print(f"{name:<5} runs={len(runs)} median={median:.1f} ns "
          f"min-max={min(ns):.1f}-{max(ns):.1f} ns "
          f"allocs_per_1M={allocs} bytes_per_op={per_op} B "
          f"vs_ring={median / ring_median:.1f}x")
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra fifo_cost.cpp -o fifo_cost
bash run.sh
# -> ac_online=1
# -> cpu2_governor=powersave
# -> cpu2_epp=balance_performance
# -> loadavg_before=5.49 5.52 4.60
# -> ring  run=1 ns_per_op=1.3 new=0 delete=0 bytes=0 sizes=none checksum=214995000000
# -> deque run=1 ns_per_op=2.6 new=156250 delete=156250 bytes=80000000 sizes=512x156250 checksum=214995000000
# -> list  run=1 ns_per_op=19.7 new=10000000 delete=10000000 bytes=240000000 sizes=24x10000000 checksum=214995000000
# -> ring  run=2 ns_per_op=1.2 new=0 delete=0 bytes=0 sizes=none checksum=214995000000
# -> deque run=2 ns_per_op=2.7 new=156250 delete=156250 bytes=80000000 sizes=512x156250 checksum=214995000000
# -> list  run=2 ns_per_op=21.6 new=10000000 delete=10000000 bytes=240000000 sizes=24x10000000 checksum=214995000000
# -> ring  run=3 ns_per_op=1.4 new=0 delete=0 bytes=0 sizes=none checksum=214995000000
# -> deque run=3 ns_per_op=3.7 new=156250 delete=156250 bytes=80000000 sizes=512x156250 checksum=214995000000
# -> list  run=3 ns_per_op=18.7 new=10000000 delete=10000000 bytes=240000000 sizes=24x10000000 checksum=214995000000
# -> ring  run=4 ns_per_op=1.5 new=0 delete=0 bytes=0 sizes=none checksum=214995000000
# -> deque run=4 ns_per_op=4.1 new=156250 delete=156250 bytes=80000000 sizes=512x156250 checksum=214995000000
# -> list  run=4 ns_per_op=19.0 new=10000000 delete=10000000 bytes=240000000 sizes=24x10000000 checksum=214995000000
# -> ring  run=5 ns_per_op=1.2 new=0 delete=0 bytes=0 sizes=none checksum=214995000000
# -> deque run=5 ns_per_op=2.4 new=156250 delete=156250 bytes=80000000 sizes=512x156250 checksum=214995000000
# -> list  run=5 ns_per_op=17.0 new=10000000 delete=10000000 bytes=240000000 sizes=24x10000000 checksum=214995000000
# -> loadavg_after=5.53 5.53 4.60
python3 sum.py runs.txt
# -> ring  runs=5 median=1.3 ns min-max=1.2-1.5 ns allocs_per_1M=0 bytes_per_op=0 B vs_ring=1.0x
# -> deque runs=5 median=2.7 ns min-max=2.4-4.1 ns allocs_per_1M=15625 bytes_per_op=8 B vs_ring=2.1x
# -> list  runs=5 median=19.0 ns min-max=17.0-21.6 ns allocs_per_1M=1000000 bytes_per_op=24 B vs_ring=14.6x
```

</details>

Output đọc như sau:

- **Điều kiện.** Máy cắm sạc, CPU 2 chạy governor `powersave` với EPP `balance_performance`, nên xung nhịp không cố định. Tải 5.49 trước và 5.53 sau trên 22 CPU.
- **Checksum 214995000000 ở mọi dòng.** Mẫu thứ `i` là `21000 + (i * 7919) % 1000`. 64 mẫu luôn nằm chờ trong hàng, nên các mẫu lấy ra là mẫu 0 tới 9999999. 7919 và 1000 không có ước chung, nên mỗi số dư 0-999 xuất hiện 10000 lần. Tổng là 10000000 × 21000 + 10000 × 499500 = 214995000000. Ba container trả về cùng các mẫu theo cùng thứ tự.
- **Ring: `new=0 delete=0`.** 128 ô được cấp phát trong constructor, trước pha đo. 1.3 ns mỗi lượt gồm cả vòng lặp, công thức tạo mẫu và phép cộng checksum, nên đó là mốc để so hai container kia.
- **deque: 156250 lần cấp phát 512 byte, và từng ấy lần giải phóng.** libstdc++ chia `std::deque` thành các khối 512 byte ([`stl_deque.h`, dòng 91-98](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/stl_deque.h#L91)), tức 64 `long` mỗi khối. Lần push lấp ô cuối của khối cấp phát khối kế tiếp ([`deque.tcc`, dòng 496-497](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/deque.tcc#L496)). Lần pop lấy ô cuối của khối giải phóng khối đó ([dòng 577-583](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/deque.tcc#L577)). 10000000 / 64 = 156250. Hàng chỉ giữ 64 phần tử, nhưng phần tử trôi dần về phía sau, nên deque mượn và trả khối liên tục.
- **list: 10000000 lần cấp phát 24 byte.** Mỗi node gồm hai con trỏ và một `long`, 8 + 8 + 8 = 24 byte. Mỗi push cấp phát một node, mỗi pop giải phóng một node.
- **Thời gian mỗi lượt push và pop.** Trung vị của 5 lần chạy: ring 1.3 ns (1.2-1.5), deque 2.7 ns (2.4-4.1), list 19.0 ns (17.0-21.6). Thứ tự ring, deque, list đúng ở mọi vòng. deque tốn thêm hai lần kiểm cuối khối mỗi lượt, một trong `push_back` ([`stl_deque.h`, dòng 1498-1499](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/stl_deque.h#L1498)) và một trong `pop_front` ([dòng 1535-1536](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/stl_deque.h#L1535)), cộng một cặp `malloc`, `free` 512 byte mỗi 64 lượt. list tốn một cặp `malloc`, `free` mỗi lượt, cộng việc nối và gỡ node. Lab không đo phần chi phí mà bản đếm của `operator new` và `operator delete` thêm vào. list gọi hai hàm này mỗi lượt, deque mỗi 64 lượt, còn ring không gọi lần nào.

### 6.2. Cache line của hai chỉ số

Ring SPSC không có lock, nhưng hai thread vẫn dùng chung dữ liệu. Mỗi push đọc `head` mà consumer vừa ghi, mỗi pop đọc `tail` mà producer vừa ghi. Mỗi lần đọc như vậy kéo cache line chứa chỉ số đó từ core kia sang. [mesi.md mục 8.3](../../../memory/cache/coherence/mesi/mesi.md) đo chi phí này trên ring 1024 ô. Hai chỉ số chung một cache line tốn 9.2 ns mỗi phần tử, mỗi chỉ số một line tốn 6.7 ns, và khoảng min-max của hai cách này chồng nhau. Tách line chỉ giúp ít, vì đây là chia sẻ thật: mỗi bên vẫn phải đọc chỉ số mà bên kia vừa ghi. Khi mỗi bên giữ thêm bản sao chỉ số của bên kia và chỉ đọc chỉ số thật lúc bản sao báo đầy hay rỗng, con số còn 2.3 ns. Cách giữ bản sao chỉ số nằm ở [spsc.md mục 4](types/spsc/spsc.md), cách đặt chỉ số vào cache line ở mục 5 của note đó.

## 7. Sai lầm thường gặp

- **Chỉ có `head` và `tail` quay vòng, không cách nào phân biệt đầy với rỗng.** Ring đầy báo rỗng, nhận tiếp và ghi đè phần tử chưa đọc mà producer không hay biết. Lab mất 4 trên 6 khung hình (mục 2.2). Thêm `count`, chừa một ô trống, dùng chỉ số chạy tự do, hoặc giữ chỉ số trong `[0, 2*cap)`.
- **Dùng chỉ số `uint32_t` chạy tự do với `cap` không phải lũy thừa của 2.** Ring đúng tới lần chỉ số tràn $2^{32}$, rồi ghi đè phần tử chưa đọc. Lab với 6 ô mất 3 bản ghi ở lần tràn (mục 2.3). Làm tròn `cap` lên lũy thừa của 2, dùng chỉ số 64 bit, hoặc giữ chỉ số trong `[0, 2*cap)`.
- **Trừ hai chỉ số `uint16_t` mà không ép kiểu lại.** Hai toán hạng được đổi sang `int` trước phép trừ. Khi `tail` đã tràn mà `head` chưa, `tail - head` là số âm, nên phép kiểm đầy không đúng. Lab ghi đè 4 bản ghi chưa đọc (mục 2.3). Viết `uint16_t(tail - head)`, hoặc dùng chỉ số rộng ít nhất bằng `unsigned int`.
- **Tính ô bằng `%` với `cap` chỉ biết lúc chạy.** GCC sinh lệnh `div`, và vòng push của lab chậm hơn bản dùng mask 4.9 lần (mục 2.4). Dùng `cap` lũy thừa của 2 và tính ô bằng `& (cap - 1)`.
- **Chép cả lô bằng một `memcpy`.** Lô vắt qua cuối mảng thì phần sau ghi ra ngoài mảng, còn consumer đọc byte cũ. Ở lab, 37.91% số lần ghi vắt qua cuối mảng, và 941709 byte đọc ra sai (mục 3.2). Chép hai đoạn: tới cuối mảng, rồi từ ô 0.
- **Chọn từ chối mà consumer chỉ dựa vào số thứ tự.** Bản ghi bị từ chối sau bản ghi được nhận cuối cùng không để lại khoảng trống nào. Lab mất 8 bản ghi nhưng consumer chỉ thấy 5 (mục 4.1). Producer phải đếm số bản ghi bị từ chối và cho consumer biết.
- **Mở rộng ring bằng cách chép nguyên mảng.** Ô của một chỉ số đổi theo `cap`, nên pop đọc ô chưa ghi và bỏ sót phần đã vòng. Lab đọc ra `6 7 8 0 0 0` thay cho `6 7 8 9 10 11` (mục 4.2). Chép hai đoạn bắt đầu từ `head`, rồi đặt `head = 0`.
- **Dùng biến `count` chung khi bỏ lock.** Cả hai bên cùng đọc rồi ghi `count`, nên các lần cập nhật đè nhau như ở [atomic.md mục 2.1](../../atomic/atomic.md). Dùng một trong ba cách còn lại ở mục 2.2, để mỗi biến chỉ có một thread ghi.
- **Cho producer thứ hai dùng ring SPSC.** Hai thread có thể đọc cùng `tail` và ghi cùng ô, và `tail` có thể lùi xuống dưới `head`. Ring không báo lỗi. Ở lab, consumer nhận đủ 2000000 gói nhưng chỉ 323183-396291 gói là gói mới (mục 5.3). Khóa phía producer, hoặc dùng ring MPSC ([mpsc.md](types/mpsc/mpsc.md)).
- **Đọc chỉ số thật của bên kia ở mỗi lần push và pop.** Mỗi lần đọc kéo cache line của chỉ số đó từ core kia sang. Tách hai chỉ số ra hai line chỉ giảm từ 9.2 ns xuống 6.7 ns mỗi phần tử. Giữ bản sao chỉ số của bên kia và chỉ đọc chỉ số thật khi bản sao báo đầy hay rỗng thì còn 2.3 ns (mục 6.2).

## 8. Tóm tắt nhanh (cheat sheet)

- **Cấu trúc.** Mảng `cap` ô, `tail` là ô ghi tiếp theo, `head` là ô đọc tiếp theo. Push ghi `buf[tail & mask]` rồi tăng `tail`. Pop đọc `buf[head & mask]` rồi tăng `head`, không xóa ô (mục 2.1, 3.1).
- **Đầy và rỗng.** `count` dùng đủ `cap` ô nhưng cả hai bên cùng ghi `count`. Chừa một ô thì dùng `cap - 1` ô, đầy khi `(tail + 1) % cap == head`. Chỉ số chạy tự do dùng đủ `cap` ô, số phần tử là `tail - head`. Chỉ số trong `[0, 2*cap)` dùng đủ `cap` ô và không bao giờ tràn (mục 2.2).
- **Chỉ số chạy tự do.** Với chỉ số rộng ít nhất bằng `unsigned int`, `tail - head` không dấu đúng qua mốc tràn với mọi `cap`. Chỉ số `uint8_t` hay `uint16_t` bị đổi sang `int` trước phép trừ, nên phải ép kết quả về kiểu của chỉ số, như `uint16_t(tail - head)`. Ô `i % cap` chỉ đúng qua mốc tràn khi `cap` là lũy thừa của 2. Nếu không, dãy ô lùi $2^{32} \bmod \mathrm{cap}$ ô ở mỗi lần tràn. Chỉ số 64 bit tràn sau 584.5 năm ở $10^{9}$ thao tác mỗi giây (mục 2.3).
- **Lũy thừa của 2.** `i & (cap - 1)` thay `i % cap`, tức lệnh `and` thay lệnh `div`. Làm tròn lên bằng `roundup_pow_of_two()` trong kernel hay `std::bit_ceil` trong C++20 (mục 2.4).
- **Cả lô.** Cắt `n` theo chỗ trống, `off = tail & mask`, `first = min(n, cap - off)`. Chép `first` byte vào `off`, rồi `n - first` byte vào ô 0. Tăng `tail` sau cả hai lần chép (mục 3.2).
- **Khi đầy.** Chờ thì không mất gì, producer chậm theo consumer. Từ chối thì mất phần tử mới, producer phải đếm. Ghi đè thì mất phần tử cũ, producer cũng ghi `head`, consumer thấy mất qua số thứ tự và kiểm lại số thứ tự sau khi chép (mục 4.1).
- **Đổi sức chứa.** Chép đoạn từ `head` tới cuối mảng, rồi đoạn từ ô 0 tới `tail`. Đặt `head = 0` và `tail` bằng số phần tử. Thu nhỏ xuống dưới số phần tử đang chứa thì từ chối (mục 4.2).
- **Thread.** Một producer, một consumer: không cần lock, ghi ô rồi `store` release chỉ số, `load` acquire chỉ số rồi đọc ô (mục 5.1). Phía nào có nhiều thread thì khóa phía đó, hoặc dùng thuật toán của loại ring tương ứng (mục 5.2). Ring SPSC không phát hiện producer thứ hai, và ở lab nó giao gói cũ thay cho gói mới (mục 5.3).
- **Hiệu năng.** Ring không cấp phát khi chạy. Ở lab, một lượt push và pop tốn 1.3 ns, so với 2.7 ns của `std::deque` và 19.0 ns của `std::list` (mục 6.1). Giữa hai core, giữ bản sao chỉ số của bên kia để bớt số lần đọc chỉ số thật (mục 6.2).

## 9. Nguồn tham khảo

- L. Lamport, *Specifying Concurrent Program Modules*, ACM Transactions on Programming Languages and Systems 5(2), 1983, mục 3.4 *A Queue* và hình 6, trang 202-205. Ring buffer với `HEAD` và `TAIL` chạy tự do, một PUT và một GET chạy song song. [lamport.azurewebsites.net](https://lamport.azurewebsites.net/pubs/spec.pdf)
- D. Howells, P. E. McKenney, *Circular Buffers*, Linux v6.8, 2024, dòng 41-45 (tên `head`, `tail`), 68-71 (phép AND thay phép chia, macro cho kích thước lũy thừa của 2) và 146-148 (một producer và một consumer chạy song song). [Documentation/core-api/circular-buffers.rst](https://elixir.bootlin.com/linux/v6.8/source/Documentation/core-api/circular-buffers.rst)
- Linux kernel, *Linux v6.8*, 2024, circular buffer: [`include/linux/circ_buf.h`](https://elixir.bootlin.com/linux/v6.8/source/include/linux/circ_buf.h) (chừa một ô trống, phép AND).
- Linux kernel, *Linux v6.8*, 2024, kfifo: [`include/linux/kfifo.h`](https://elixir.bootlin.com/linux/v6.8/source/include/linux/kfifo.h) (lock khi một phía có nhiều thread) và [`lib/kfifo.c`](https://elixir.bootlin.com/linux/v6.8/source/lib/kfifo.c) (chỉ số chạy tự do, làm tròn lên lũy thừa của 2, cắt lô theo chỗ trống, chép hai đoạn).
- Linux kernel, *Linux v6.8*, 2024, pipe và io_uring: [`include/linux/pipe_fs_i.h`](https://elixir.bootlin.com/linux/v6.8/source/include/linux/pipe_fs_i.h) (tên `head`, `tail` của pipe, `struct pipe_buffer`), [`fs/pipe.c`](https://elixir.bootlin.com/linux/v6.8/source/fs/pipe.c) (`pipe_resize_ring()`), [`include/linux/io_uring_types.h`](https://elixir.bootlin.com/linux/v6.8/source/include/linux/io_uring_types.h) (process hay kernel ghi chỉ số nào của SQ và CQ).
- Linux kernel, *Linux v6.8*, 2024, log của kernel: [`kernel/printk/printk_ringbuffer.c`](https://elixir.bootlin.com/linux/v6.8/source/kernel/printk/printk_ringbuffer.c) (ghi đè descriptor cũ nhất, `prb_read()` kiểm lại số thứ tự sau khi chép).
- K. Sievers, */dev/kmsg*, 2012, bản trong Linux v6.8, dòng 41-48 (`EPIPE` khi bản ghi bị ghi đè, số thứ tự 64 bit). [Documentation/ABI/testing/dev-kmsg](https://elixir.bootlin.com/linux/v6.8/source/Documentation/ABI/testing/dev-kmsg)
- DPDK, *DPDK v23.11*, 2023, thư viện ring: [`lib/ring/rte_ring_core.h`](https://github.com/DPDK/dpdk/blob/v23.11/lib/ring/rte_ring_core.h) (cặp `head`, `tail` của mỗi phía), [`lib/ring/rte_ring_c11_pvt.h`](https://github.com/DPDK/dpdk/blob/v23.11/lib/ring/rte_ring_c11_pvt.h) (giành ô bằng CAS trên `prod.head`, công bố theo thứ tự bằng `prod.tail`).
- Chromium, *Chromium 155.0.8059.39*, 2026, [`mojo/core/ipcz_driver/ring_buffer.h`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/mojo/core/ipcz_driver/ring_buffer.h), dòng 28-29 (`DirectWriter` chỉ đưa ra đoạn chỗ trống liền đầu tiên).
- GNU Project, *GCC 11.4 libstdc++*, 2023: [`include/bits/stl_deque.h`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/stl_deque.h) (khối 512 byte của `std::deque`, phép kiểm cuối khối trong `push_back` và `pop_front`), [`include/bits/deque.tcc`](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/include/bits/deque.tcc) (cấp phát và giải phóng khối).
- R. Smith (biên tập), N4861, *Working Draft, Standard for Programming Language C++*, 2020. [[bit.pow.two]](https://timsong-cpp.github.io/cppwp/n4861/bit.pow.two#6) đoạn 3 và 6 (`std::bit_ceil`). [[expr.add]](https://timsong-cpp.github.io/cppwp/n4861/expr.add#1) đoạn 1, [[expr.arith.conv]](https://timsong-cpp.github.io/cppwp/n4861/expr.arith.conv#1.5) đoạn 1.5 và [[conv.prom]](https://timsong-cpp.github.io/cppwp/n4861/conv.prom#1) đoạn 1 (hai toán hạng hẹp hơn `int` được đổi sang `int` trước phép trừ).
