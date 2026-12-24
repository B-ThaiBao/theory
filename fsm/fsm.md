# Finite-state machine (FSM)

Những điểm cần nắm về FSM, dưới góc độ người cài đặt nó trong code.

## Mục lục

1. [Định nghĩa](#1-định-nghĩa)
2. [Giá trị của FSM](#2-giá-trị-của-fsm)
3. [Deterministic, non-deterministic, và "đầy đủ"](#3-deterministic-non-deterministic-và-đầy-đủ)
4. [Moore và Mealy](#4-moore-và-mealy)
5. [Internal transition và self-transition](#5-internal-transition-và-self-transition)
6. [Stack-based FSM](#6-stack-based-fsm)
7. [Ba dạng biểu diễn](#7-ba-dạng-biểu-diễn)
8. [Giới hạn của FSM](#8-giới-hạn-của-fsm)
9. [Tiêu chí tách và gộp state](#9-tiêu-chí-tách-và-gộp-state)
10. [Statechart](#10-statechart)
11. [Run-to-completion](#11-run-to-completion)
12. [Tính thuần tuý của guard](#12-tính-thuần-tuý-của-guard)
13. [Cách cài đặt trong C++](#13-cách-cài-đặt-trong-c)
14. [FSM trong môi trường đa luồng](#14-fsm-trong-môi-trường-đa-luồng)
15. [Phân tích tĩnh và kiểm thử](#15-phân-tích-tĩnh-và-kiểm-thử)
16. [DriveFSM trong MetaDefender Drive](#16-drivefsm-trong-metadefender-drive)
17. [Cạm bẫy](#17-cạm-bẫy)
18. [Checklist trước khi merge](#18-checklist-trước-khi-merge)
19. [Trường hợp không nên dùng FSM](#19-trường-hợp-không-nên-dùng-fsm)
20. [Nguồn tham khảo](#20-nguồn-tham-khảo)

## 1. Định nghĩa

Một **finite-state machine** là mô hình mà hệ thống luôn ở **đúng một** trong số hữu hạn trạng thái, và đổi trạng thái khi nhận input. Việc đổi đó gọi là **transition**. Một FSM được xác định bởi ba thứ: danh sách trạng thái, trạng thái khởi đầu, và các input kích hoạt từng transition.

Trong code chỉ có đúng ba thành phần:

```cpp
enum class State { Idle, Loading, Done, Error };
enum class Event { Start, Ok, Fail, Reset };
std::optional<State> next(State current, Event e);
```

Đặc trưng quan trọng nhất: **chỉ cần biết đang ở trạng thái nào là đủ để biết event nào được phép**. Không cần biết đã đi qua những đâu. Mọi thứ cần nhớ phải được mã hoá vào trạng thái — nếu bạn thấy mình thêm biến phụ để quyết định transition, biến đó đã trở thành phần của trạng thái dù có khai báo vậy hay không.

## 2. Giá trị của FSM

Giá trị chính của FSM là xoá các tổ hợp trạng thái không hợp lệ. Không dùng FSM thì trạng thái vẫn tồn tại, chỉ là nằm rải rác trong các cờ:

```cpp
bool isLoading, isPaused, hasError, isCancelled, isDone;
```

Năm cờ là 32 tổ hợp, hợp lệ khoảng 5. Còn 27 tổ hợp vô nghĩa mà code vẫn rơi vào được (`isDone && isLoading`). Khai báo một `enum class State` 5 giá trị làm chúng **không biểu diễn được**.

Đây là lợi ích chính, lớn hơn mọi lợi ích về hiệu năng hay cấu trúc. Dấu hiệu bạn đang có FSM ngầm chưa khai báo: điều kiện kiểu `if (!isLoading && !isPaused && !hasError)` bị copy ở nhiều chỗ và chỉ một nửa được cập nhật khi thêm tính năng.

## 3. Deterministic, non-deterministic, và "đầy đủ"

- **Deterministic**: mỗi cặp (state, event) có **nhiều nhất một** transition.
- **Non-deterministic**: có thể nhiều hơn một. Mọi máy non-deterministic đều có một máy deterministic tương đương, nên nó không mạnh hơn — chỉ gọn hơn khi viết.

Trong máy điều khiển thiết bị, non-deterministic luôn là **bug**, không phải tính năng.

Tính chất thứ hai hay bị gộp vào nhưng độc lập — **đầy đủ (complete)**: mỗi cặp (state, event) có **ít nhất một** transition. Máy có thể deterministic mà không đầy đủ (ô trống), hoặc đầy đủ mà không deterministic (ô hai giá trị).

Ô trống không phải lỗi — nhiều ô trống là có ý. Lỗi là **ô trống mà không ai biết nó trống**. Vì thế trả `optional` chứ đừng trả về trạng thái cũ:

```cpp
State next(State s, Event e);                  // sai: lẫn "bỏ qua có ý" với "không hợp lệ"
std::optional<State> next(State s, Event e);   // đúng
```

## 4. Moore và Mealy

Moore gắn hành động vào state, Mealy gắn hành động vào cạnh. Sách vở nói Moore có "output phụ thuộc state", Mealy có "output phụ thuộc state và input". Trong code, **output chính là hành động được chạy**, nên câu hỏi thật là:

> Hành động này gắn với việc **đang ở state đó**, hay gắn với việc **đi bằng cạnh đó**?

Một câu để phân biệt nhanh:

> **`entry` action không biết bạn đến từ đâu. Transition action thì biết.**

**Ví dụ.** State `Loading` có hai đường vào: từ `Idle` (bấm Start) và từ `Error` (bấm Retry). Spinner phải hiện trong cả hai trường hợp.

Làm kiểu Mealy — gắn vào từng cạnh:

```cpp
void onStart() { showSpinner(); beginRequest(); }   // cạnh Idle  --Start--> Loading
void onRetry() { showSpinner(); beginRequest(); }   // cạnh Error --Retry--> Loading
```

Lặp code, và ngày mai thêm đường vào thứ ba từ `Timeout` là quên `showSpinner()`.

Làm kiểu Moore — gắn vào state:

```cpp
struct Loading {
    void onEnter() { showSpinner(); beginRequest(); }   // mọi đường vào đều chạy
    void onExit()  { hideSpinner(); }                   // mọi đường ra đều chạy
};
```

Thêm bao nhiêu đường vào cũng không quên được, vì không phải nhớ gì cả.

**Chiều ngược lại.** Có việc chỉ đúng cho **một** cạnh:

```cpp
void onRetry() { metrics.count("user_retried"); }
```

`Loading::onEnter()` không làm được việc này, vì nó không phân biệt được mình đến từ `Idle` hay từ `Error`. Đây đúng là việc của transition action.

**Quy tắc chọn:**

| Câu hỏi | Đặt ở đâu |
|---|---|
| Phải xảy ra **dù đến từ đâu**? | `entry` |
| Phải xảy ra **dù đi đâu tiếp**? | `exit` |
| Chỉ đúng cho **một đường đi cụ thể**? | transition action |

Cặp `entry` cấp phát / `exit` giải phóng chính là **RAII lấy state làm scope** — đó là lý do tài nguyên nên đặt ở entry/exit chứ không rải trên các cạnh.

**Thứ tự thực thi** khi đi `Idle --Start--> Loading`:

```text
1. exit action của Idle
2. transition action của cạnh Start
3. entry action của Loading
```

Hệ thống thật gần như luôn trộn cả hai kiểu, và đó là thiết kế đúng. Ví dụ trong `DriveFSM` (mục 16): observer là kiểu **Moore** — hàm `Notify(newState)` chỉ nhìn state mới, không biết event nào đưa tới, nên vào `IDLE` bằng `Done` hay `Cancel` đều cho cùng kết quả. Còn handler truyền vào `Request(event, handler)` là kiểu **Mealy** — nó gắn với đúng một cặp (state, event).

## 5. Internal transition và self-transition

Self-transition chạy lại exit và entry, internal transition thì không.

```text
internal:        A --e-->    (ở lại A, KHÔNG chạy exit/entry)
self-transition: A --e--> A  (rời A rồi vào lại: chạy exit RỒI entry)
```

Nếu `A` có entry action cấp phát tài nguyên, self-transition **cấp phát lại mỗi lần**. Khi ý bạn là "xử lý event này mà không thay đổi gì" thì phải dùng internal. Nhiều thư viện mặc định là self-transition — kiểm tra trước khi dùng.

## 6. Stack-based FSM

Nếu ở một state, cùng một event có thể đi tới A hoặc B tuỳ ngữ cảnh, thì FSM phẳng không diễn tả được — bạn sẽ phải nhân bản state để mang theo ngữ cảnh.

Cách chữa là **stack-based FSM**: giữ một stack trạng thái, `push` khi vào state mới và `pop` để quay lại **state trước đó, bất kể nó là gì**.

```cpp
std::vector<State> stack;                 // đỉnh là state đang hoạt động
void push(State s) { stack.push_back(s); }
void pop()         { stack.pop_back();   }   // quay về đúng chỗ vừa rời
```

Điển hình dùng cho màn hình/menu lồng nhau, hoặc trạng thái ngắt-rồi-quay-lại: đang ở `Settings`, có cảnh báo chen vào, xử lý xong `pop` về đúng `Settings` mà không cần khai báo cạnh riêng cho từng đường về.

Lưu ý: stack là **state ẩn**. Máy không còn tính chất "chỉ cần biết đang ở đâu" nữa — hành vi phụ thuộc cả nội dung stack. Khi verify hoặc khi lưu trạng thái xuống đĩa, phải tính cả stack.

## 7. Ba dạng biểu diễn

| Dạng | Dùng để |
|---|---|
| Sơ đồ | nhìn hình dạng tổng thể; quá 15–20 state là không đọc được |
| **Bảng** `state × event` | **review** — ô trống lộ ra ngay |
| Danh sách `state, event -> state` | gần code nhất, diff được trong git, sinh tự động được |

Bảng là dạng **duy nhất** khiến thiếu sót trở nên hiển nhiên; mắt người không phát hiện được một cạnh thiếu trong sơ đồ. Khi review FSM, luôn yêu cầu bảng — sơ đồ để hiểu, bảng để duyệt.

Thực hành tốt: giữ **bảng hoặc danh sách làm nguồn chân lý**, sinh sơ đồ ra như artifact cho người đọc. Đừng để sơ đồ là nguồn chân lý, nó sẽ lệch với code sau hai sprint.

## 8. Giới hạn của FSM

> Nếu số thứ cần nhớ **bị chặn bởi một hằng số biết trước** thì FSM làm được. Nếu nó phụ thuộc dữ liệu vào một cách không chặn thì không.

Ví dụ cụ thể — nhận dạng token JSON (`{`, `}`, string, number) là việc FSM làm hoàn hảo. Nhưng kiểm tra ngoặc **lồng nhau cân bằng** thì không, vì độ sâu không giới hạn. Phải thêm một biến đếm hoặc một stack:

```cpp
if (c == '{') ++depth;
if (c == '}') { if (--depth == 0) state = Done; }
```

Thêm `depth` là đã ra khỏi FSM thuần. Hoàn toàn ổn, miễn là biết mình đã ra — cái mất là không còn liệt kê hết trạng thái được và không verify vét cạn được.

Cùng lý lẽ đó: **không parse được HTML/XML bằng regex thuần**. Không phải vì HTML lộn xộn, mà vì lồng nhau không chặn nằm ngoài khả năng của FSM.

Liên quan: regex và FSM là cùng một thứ, nhưng "regex" trong PCRE/Perl/Python/JS có thêm **backreference** (`(a+)\1`) và **lookaround** — những thứ này vượt ra ngoài FSM, phải backtrack, và có thể nổ theo hàm mũ (lỗ hổng **ReDoS**). RE2 từ chối các tính năng đó đúng để giữ đảm bảo thời gian tuyến tính.

## 9. Tiêu chí tách và gộp state

Có tiêu chí khách quan, không phải cảm tính:

> Hai tình huống **gộp được** thành một state khi và chỉ khi **không tồn tại chuỗi event nào** khiến chúng hành xử khác nhau. Tìm được một chuỗi phân biệt thì buộc phải tách.

Đây là hệ quả của định lý Myhill–Nerode: số state tối thiểu của một FSM đúng đắn bằng đúng số lớp hành vi phân biệt được của bài toán.

Dùng khi review: hai state có **hàng bảng transition giống nhau y hệt** thì hoặc nên gộp, hoặc bạn đang thiếu transition phân biệt chúng — cả hai đều là phát hiện đáng giá. Và muốn thêm state mới thì phải chỉ ra được chuỗi event phân biệt nó với mọi state hiện có; không chỉ ra được thì state đó dư.

## 10. Statechart

FSM phẳng nổ rất nhanh ở quy mô thật. Hai mở rộng giải quyết **hai vấn đề khác nhau**:

**Phân cấp (composite state)** giảm **số cạnh** phải khai báo. Vẽ `abort` từ biên composite là nó áp dụng cho mọi substate:

```text
┌─ Active ───────────────────────┐
│  ┌───────┐ next  ┌───────┐     │
│  │ Step1 │──────▶│ Step2 │     │
│  └───────┘       └───────┘     │
└──────────┬─────────────────────┘
           │ abort   ← một cạnh, áp dụng cho MỌI substate
           ▼
       ┌────────┐
       │ Failed │
       └────────┘
```

Không có phân cấp, `abort` phải vẽ từ từng substate — `n` substate là `n` cạnh trùng lặp, và mỗi lần thêm substate là một cạnh dễ quên. Đây là câu trả lời cho "cancel từ bất kỳ đâu".

**Vùng song song (orthogonal region)** giảm **số state** phải khai báo. Nhiều region chạy đồng thời, state hoạt động là một tập:

```text
┌─ Running ──────────────────────────────────┐
│  region công việc  ┊  region kết nối       │
│  ┌──────┐┌──────┐  ┊  ┌────────┐┌────────┐ │
│  │ Idle ││ Busy │  ┊  │ Online ││Offline │ │
│  └──────┘└──────┘  ┊  └────────┘└────────┘ │
└────────────────────────────────────────────┘
```

Hai region `m` và `n` state biểu diễn `m×n` tổ hợp bằng `m+n` khai báo. FSM phẳng buộc bạn khai báo tích Descartes bằng tay. Hai lưu ý: event được **broadcast** tới mọi region và thứ tự chạy các action đó thường không được đặc tả (đừng dựa vào nó); và **cấm transition cắt qua biên region** — cần liên lạc thì dùng event.

## 11. Run-to-completion

Run-to-completion là ngữ nghĩa quan trọng nhất.

> Một event chỉ được lấy ra khỏi hàng đợi khi máy đang ở cấu hình **ổn định**. Một bước xử lý (exit → action → entry) **không thể bị ngắt** bởi event khác.

Ba hệ quả trực tiếp lên code:

```cpp
// 1. Action phát sinh event phải ĐẨY HÀNG ĐỢI, không gọi trực tiếp
void onEnterError() { machine.handle(Event::Reset); }   // SAI — đệ quy, state rách
void onEnterError() { machine.post(Event::Reset);   }   // ĐÚNG
```

**2.** Action phải **ngắn**. Transition action chạy 30 giây làm máy không phản hồi 30 giây — `Cancel` không vào được.

**3.** Nếu chỉ một thread chạy các bước thì **không cần lock bên trong máy** — toàn bộ đồng bộ dồn vào hàng đợi.

Vì thế thiết kế FSM chuẩn công nghiệp gần như luôn là **một thread + hàng đợi event thread-safe** (mô hình actor).

Một chi tiết dễ sập bẫy: khi có phân cấp, một event có thể khớp transition ở nhiều mức lồng, và quy tắc ưu tiên **ngược nhau giữa hai chuẩn** — UML 2.x cho transition ở mức **lồng sâu hơn** thắng, Harel/STATEMATE cho mức **ngoài hơn** thắng. Kiểm tra ngữ nghĩa của thư viện đang dùng, đừng suy đoán.

## 12. Tính thuần tuý của guard

```text
State --event [guard] / action--> State'
```

> Guard **không được có side-effect**, không I/O, và phải rẻ.

Lý do: thứ tự đánh giá guard giữa các transition xung đột thường không được đặc tả; một guard có thể được đánh giá rồi transition đó **vẫn không được chọn**; và trong máy phân cấp guard ở nhiều mức có thể đều được đánh giá. Guard có side-effect thì hành vi phụ thuộc chi tiết cài đặt của framework.

Cách ép nguyên tắc này vào cấu trúc dữ liệu là tách hẳn hai cột:

```cpp
struct Transition {
    State from; Event ev;
    std::function<bool()> guard;      // thuần tuý — chỉ đọc
    std::function<void()> action;     // side-effect nằm ở đây
    State to;
};
```

Anti-pattern có tên riêng: **guard-as-action** — đặt chính công việc vào guard rồi dùng kết quả của nó chọn nhánh. Hệ quả là "transition thất bại" vẫn để lại side-effect. Xem mục 16.

Liên quan: biến ngữ cảnh nào ảnh hưởng guard thì **thuộc không gian trạng thái**, dù không khai báo là state. Một `int` counter thêm 4 tỉ tổ hợp. Muốn verify được thì trừu tượng hoá miền giá trị — thay `int retry_count` bằng `enum { None, Some, Maxed }`.

## 13. Cách cài đặt trong C++

| Cách | Đồ thị là dữ liệu | Data riêng theo state | Check compile-time | Ghi chú |
|---|---|---|---|---|
| `enum` + `switch` | ✗ | ✗ | một phần | nhanh nhất, nhưng đồ thị không tồn tại như đối tượng |
| **Bảng tĩnh** | ✅ | ✗ | ✗ | mặc định nên chọn cho FSM nghiệp vụ |
| State pattern | ✗ | ✅ | ✗ | tốt khi mỗi state có nhiều hành vi riêng |
| `std::variant` + `visit` | ✗ | ✅ | ✅ | compiler chặn việc đọc data sai state |
| Coroutine (C++20) | ✗ | ✅ | ✗ | gọn cho giao thức tuyến tính, không cho máy điều khiển |
| Sinh code | ✅ | tuỳ | ✅ | Ragel, re2c, Qt SCXML |

Bảng tĩnh là mặc định nên chọn:

```cpp
struct Row { State from; Event ev; State to; };

constexpr Row kTable[] = {
    { State::Idle,    Event::Start, State::Loading },
    { State::Loading, Event::Ok,    State::Done    },
    { State::Loading, Event::Fail,  State::Error   },
    { State::Done,    Event::Reset, State::Idle    },
    { State::Error,   Event::Reset, State::Idle    },
};
```

Điểm mấu chốt là cột đầu của bảng so sánh: **nếu đồ thị không phải dữ liệu thì mọi bug loại "thiếu transition" chỉ lộ ra ở runtime**, và bạn không viết được kiểm tra tĩnh ở mục 15.

`std::variant` đáng chú ý ở chỗ nó cho **data riêng theo state mà compiler đảm bảo**:

```cpp
struct Idle {};
struct Loading { int retries; };     // retries chỉ tồn tại khi đang Loading
using State = std::variant<Idle, Loading, Done>;
```

Thư viện đáng biết: **Boost.SML** (header-only, DSL bảng transition, phần lớn ở compile-time), **tinyfsm** (nhẹ, cho embedded), **Qt SCXML** (sinh C++ từ `.scxml`, có phân cấp và song song).

## 14. FSM trong môi trường đa luồng

Đây là nơi phần lớn bug thật xảy ra. Vấn đề chính: transition action mất vài phút (copy file, upload) mà máy vẫn phải phản hồi `Pause`/`Cancel`.

**Cách 1 — đưa việc ra khỏi máy** (khuyến nghị):

```cpp
void onEnterProcessing() {
    std::thread([this] { doHeavyWork(); post(Event::Done); }).detach();
}
```

Máy luôn rảnh nhận `Cancel`. Worker kiểm tra trạng thái để dừng sớm.

**Cách 2 — chia nhỏ việc, xin phép từng đơn vị:**

```cpp
while (hasMoreChunks()) {
    if (!machine.request(Event::Process))   // Process là self-transition
        std::this_thread::sleep_for(1s);    // bị từ chối → đang pause
}
```

Pause/Resume không cần cờ riêng, chỉ là máy bắt đầu từ chối `Process`. Cách này cần cho phép nhiều self-transition chạy song song, tức là một **reader-writer lock** với self-transition là reader:

```cpp
if (isSelfTransition(_state, e)) {
    ++_counter;                 // TĂNG TRƯỚC khi nhả khoá
    g.unlock();
    action(e);                  // chạy dài, không giữ lock
    --_counter;
    return true;
}
while (_counter != 0)           // writer chờ reader drain xong
    std::this_thread::sleep_for(10ms);
```

Đảm bảo mua được: khi `request(Pause)` trở về, chắc chắn **không còn đơn vị công việc nào đang chạy dở** — cần thiết nếu transition kéo theo giải phóng tài nguyên. Ba điều phải nhớ:

- **Tăng counter trước khi nhả khoá.** Nhả trước rồi tăng là có race.
- **Cấm gọi `request` lồng nhau** trong action self-transition: action chạy với counter khác 0, gọi tiếp sẽ chặn ở mutex mà counter không bao giờ giảm → deadlock. Cancel phát ra từ trong action phải `std::thread(...).detach()`.
- Writer **giữ mutex trong lúc chờ** để reader mới không chen vào, nhờ đó drain đảm bảo kết thúc.

So với hàng đợi ở mục 11: cách này cho throughput cao hơn nhưng phải tự lo reentrancy.

**Timeout thì cài bằng event**, đừng cho máy tự kiểm tra thời gian:

```cpp
void onEnterWaiting() { _timer.start(30s, [this]{ post(Event::Timeout); }); }
void onExitWaiting()  { _timer.cancel(); }
```

Timeout thành một cạnh bình thường trong bảng — review được, test được, và không đường nào bỏ sót việc huỷ timer vì huỷ nằm ở `exit`.

## 15. Phân tích tĩnh và kiểm thử

Phân tích tĩnh đi trước, test đi sau. Nếu đồ thị là dữ liệu, năm kiểm tra sau viết được trong khoảng 50 dòng và bắt được phần lớn lỗi thiết kế:

| Kiểm tra | Cách làm | Bắt được |
|---|---|---|
| Không tới được | BFS từ state đầu | state chết code |
| **Ngõ cụt** | không có cạnh ra, và không phải final | **treo vĩnh viễn** |
| Không deterministic | trùng khoá `(state, event)` | hành vi mơ hồ |
| Ma trận đầy đủ | in bảng, đếm ô trống | event bị bỏ qua ngoài ý định |
| Event chết | event khai báo mà không có trong bảng | code chết |

```cpp
// Ngõ cụt
for (State s : kAllStates) {
    bool hasExit = std::any_of(std::begin(kTable), std::end(kTable),
                               [s](const Row& r) { return r.from == s; });
    if (!hasExit && !isFinal(s)) FAIL() << "dead-end: " << name(s);
}
```

Về mức phủ: **transition coverage là mức tối thiểu đáng nhận**. State coverage yếu một cách đánh lừa — thăm hết state vẫn có thể bỏ sót phần lớn cạnh. Với bảng là dữ liệu, đo rất dễ: đánh dấu từng dòng bảng khi được dùng, cuối test assert không còn dòng nào chưa đánh dấu.

Property test trên chuỗi event ngẫu nhiên (kể cả event không hợp lệ) là cách rẻ và hiệu quả cao. Các bất biến nên assert:

```text
□ state hiện tại luôn nằm trong tập đã khai báo
□ request bị từ chối ⟹ state KHÔNG đổi
□ request bị từ chối ⟹ không có side-effect quan sát được
□ tài nguyên của state X chỉ tồn tại khi đang ở X
□ counter/refcount về 0 khi máy ở trạng thái nghỉ
```

Bất biến thứ ba là bất biến mà guard-as-action **vi phạm**.

## 16. `DriveFSM` trong MetaDefender Drive

> **Phân tích chi tiết:** [`drive_fsm/drive_fsm.md`](drive_fsm/drive_fsm.md) — bảng chuyển tiếp đầy đủ 19 state, trace đầu-cuối một lần transfer, mô hình luồng, 12 phát hiện và đề xuất sửa xếp theo rủi ro. Bản sao source ở [`drive_fsm/code/`](drive_fsm/code/).

Phần dưới đây chỉ nêu những điểm mang tính bài học chung.

FSM production, C++17, 19 state / 56 transition / 67 call-site. Nguồn: `mdd-drive-backend/FSM/`.

**Điểm hay.** Bảng transition là một object JSON `{ state: { event: nextState } }` tách hoàn toàn khỏi hành vi — đúng pattern "đồ thị là dữ liệu". Máy có một hub: mọi thao tác nặng đều qua `IDLE`, nên nó đồng thời là **lock nghiệp vụ toàn cục** (đang scan thì không transfer được). Self-request + counter là ca thật của reader-writer ở mục 14, cho 5 worker copy song song mà `Pause` vẫn an toàn.

**Guard-as-action.** Handler chạy *trong* lúc chọn nhánh, và kết quả của nó ghép vào tên event:

```cpp
std::string o = output(handler());           // handler CHẠY ở đây
if (!o.empty()) request_name += "_" + o;     // TriggerScan → TriggerScan_1 hoặc _0
```

Hệ quả phải nhớ khi đọc code này: **request thất bại không có nghĩa là không có gì xảy ra**.

**Observer = exit action cài bằng tay.** Mỗi observer khai báo tập state mà nó "sống" trong đó, và tự huỷ tài nguyên khi state mới không thuộc tập đó:

```cpp
void Notify(State const* s) override {
    if (!IsSubscribed(s)) { _transferFile = nullptr; }
}
```

Hàm chỉ nhìn state mới, không biết event nào đưa tới — thuần kiểu Moore. Nếu máy có phân cấp thật (mục 10), ba observer này chỉ là `exit` action của ba composite state.

**Bốn lỗi mà phân tích tĩnh ở mục 15 bắt được:**

| Lỗi | Kiểm tra phát hiện |
|---|---|
| `PAUSE_VAULT_DEPUTY` có cạnh vào (`Pause`) nhưng không cạnh ra nào → vào là kẹt | ngõ cụt |
| Hằng `eDeputy = "Deputy"` khai báo mà không có trong bảng lẫn call-site | event chết |
| Handler `TriggerCustomScan` đăng ký cho `FORENSIC_COLLECTION`, nhưng event đó không đi qua FSM → không bao giờ chạy | event chết |
| `UPDATE_ENGINE` chặn cả `TriggerScan` và `TriggerScanWithWorkflow` nhưng chỉ giải thích cho cái đầu | ma trận đầy đủ |

Lỗi cuối đáng học. Khớp tên event dùng so tiền tố `key.substr(0, name.size()) == name`, đúng cho việc `TriggerScan_1` khớp request `TriggerScan` (key **dài hơn** name) nhưng **không đối xứng**: key `"TriggerScan"` (11 ký tự) với name `"TriggerScanWithWorkflow"` (23 ký tự) thì `substr(0,23)` clamp về `"TriggerScan"` ≠ name → không khớp.

Cùng cơ chế gây khớp nhầm chiều ngược: gọi `Request("Cancel")` khi đang ở `SCAN` sẽ khớp tiền tố với event `CancelScan` → handler **chạy**, rồi tra khớp chính xác thất bại → trả `false` mà state không đổi.

> Bài học: **event phải là enum, không phải chuỗi**. So khớp chuỗi bằng tiền tố là nguồn khớp nhầm âm thầm.

## 17. Cạm bẫy

- **Boolean soup** — `n` cờ là `2ⁿ` tổ hợp; FSM ngầm chưa khai báo.
- **Nổ state** — nhiều chiều độc lập thì dùng vùng song song, đừng khai báo tích Descartes bằng tay.
- **Việc chạy dài trong transition action** — máy không phản hồi, `Cancel` bị chặn.
- **Guard có side-effect** — mục 12.
- **Gọi vào máy từ trong action** — reentrancy; phải `post()`, không `dispatch()`.
- **Không có transaction** — action gồm hai bước mà bước hai thất bại thì FSM **không** rollback bước một. Cần nguyên tử thì tách thành hai transition với một state trung gian.
- **Event là chuỗi** — mất kiểm tra kiểu, khớp nhầm tiền tố, không exhaustive-check được.
- **Self-transition khi ý là internal** — entry/exit chạy lại ngoài ý muốn.
- **Không log transition** — máy không log là máy không debug được ở production. Log `(from, event, to)` cho mọi transition thành công **và** mọi request bị từ chối; cái thứ hai thường quan trọng hơn.
- **Persist state mà không version** — ghi **tên** state chứ đừng ghi số thứ tự enum (thêm một giá trị vào giữa enum là đổi hết ý nghĩa dữ liệu cũ), và quyết định trước: crash lúc đang `Processing` thì khởi động lại nạp vào `Processing` hay về `Idle`?

## 18. Checklist trước khi merge

```text
□ Bảng state × event tồn tại dưới dạng DỮ LIỆU, không chỉ trong switch
□ In được ma trận đầy đủ; mọi ô trống là CÓ Ý và ghi rõ lý do
□ Có test tự động: không-tới-được / ngõ-cụt / không-deterministic / event-chết
□ State final hợp lệ được đánh dấu, phân biệt với ngõ cụt
□ Guard thuần tuý — không side-effect, không I/O, rẻ
□ Không transition action nào chạy dài; việc dài chạy ở thread khác + post event
□ Action phát sinh event thì POST, không gọi trực tiếp vào máy
□ Event là enum, không phải chuỗi
□ Ngữ nghĩa ưu tiên transition (inner/outer-first) đã kiểm tra với thư viện đang dùng
□ Internal vs self-transition dùng đúng chỗ — entry/exit có chạy lại không?
□ Timeout cài bằng event, huỷ timer nằm ở exit action
□ Mọi transition và mọi request bị từ chối đều được log
□ Test phủ TOÀN BỘ transition, không chỉ toàn bộ state
□ Property test: chuỗi event ngẫu nhiên + bất biến "từ chối ⟹ không đổi state"
□ Nếu state được persist: ghi tên, có version và đường migration
```

## 19. Trường hợp không nên dùng FSM

| Tình huống | Vì sao |
|---|---|
| 2 state, 1 transition | một `bool` là đủ |
| Số state phụ thuộc dữ liệu runtime | không còn hữu hạn |
| Logic chủ yếu là tính toán, không phải điều khiển | FSM không giúp gì |
| Bảng gần như đầy và mọi ô giống nhau | không có ràng buộc thứ tự ⟹ không phải state machine, chỉ là enum bị bọc ceremony |

Dấu hiệu cuối là dấu hiệu lạm dụng rõ nhất: nếu từ state nào cũng đi được tới state nào bằng cùng bộ event, FSM không mã hoá thông tin gì.

## 20. Nguồn tham khảo

- https://en.wikipedia.org/wiki/Finite-state_machine
- https://en.wikipedia.org/wiki/Moore_machine — https://en.wikipedia.org/wiki/Mealy_machine
- https://gamedevelopment.tutsplus.com/tutorials/finite-state-machines-theory-and-implementation--gamedev-11867 — stack-based FSM
- https://docs.rhino.metaswitch.com/ocdoc/books/fsmtool/1.1.0/fsmtool-user-guide/about-fsm-and-the-fsm-tool.html
- https://www.w3.org/TR/scxml/ — SCXML, thuật toán chọn transition viết bằng pseudocode ngay trong spec
- Harel, *Statecharts: A Visual Formalism for Complex Systems* (1987) — nguồn gốc của phân cấp và vùng song song
- https://boost-ext.github.io/sml/ — Boost.SML
- Confluence nội bộ: [Finite-state machine (FSM)](https://opswat.atlassian.net/wiki/spaces/Drive/pages/2274263906/Finite-state+machine+FSM)
