# Aho-Corasick

> Note này đọc sau [trie.md](../trie/trie.md): Aho-Corasick là một trie của các mẫu, thêm hai loại cạnh. Điều đáng ngạc nhiên nhất: thời gian quét gần như không đổi khi số mẫu tăng. Quét 4 MiB văn bản tiếng Anh với 10 mẫu mất 11.4 ms, với 60 630 mẫu mất 15.1 ms. Gọi `find()` cho từng mẫu thì mất từ 9 ms tới 83 giây.
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc `2.35`, GCC `11.4` (x86-64), CPU Intel Core Ultra 7 165H. Văn bản đo là 4 MiB đầu của các file `/usr/share/doc/*/copyright`, mẫu là các từ trong `/usr/share/dict/american-english`. Phần MDD dùng exiftool `12.40` và osslsigncode `2.2` của Ubuntu, chạy trên các file PE trong `/usr/share/dotnet`. Mỗi chương trình đo nằm ngay trong note, trong hai khối bấm để mở: Code và Output. Code MDD được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/), giữ đúng số dòng của bản gốc. Code Chromium được link tới gitiles ở tag `155.0.8059.39`.

## 1. Ý chính cần nắm

**Aho-Corasick** là thuật toán tìm mọi lần xuất hiện của nhiều mẫu (pattern) trong một văn bản, chỉ với một lượt đọc văn bản. Các mẫu được dựng thành một trie. Mỗi node có thêm một failure link: khi ký tự kế tiếp không đi tiếp được trên trie, automaton nhảy sang node của hậu tố dài nhất vẫn còn là tiền tố của một mẫu, thay vì quay lại đầu.

> Văn bản dài $n$ chỉ được đọc một lần, và mỗi ký tự tốn một bước, dù có bao nhiêu mẫu. Số mẫu chỉ làm tăng thời gian dựng automaton và bộ nhớ, không làm tăng thời gian quét.

Ba điều quan trọng nhất:

- **Là gì**: một automaton gồm trie của các mẫu, failure link và output link (mục 3). Automaton được dựng một lần, theo chiều rộng (mục 4).
- **Để làm gì**: tìm nhiều chuỗi cố định cùng lúc, như từ khóa trong văn bản, signature trong file, tên công ty trong metadata hay điều kiện trên URL. MDD có thể dùng nó thay vòng regex của kiểm tra COO (mục 6). Chromium dùng nó để khớp URL với blocklist (mục 7).
- **Vì sao phải hiểu kỹ**: gọi `find()` hay regex cho từng mẫu thì chi phí tăng theo số mẫu (mục 5). Thay một cài đặt cũ bằng Aho-Corasick cũng phải giữ đúng từng quy tắc của cài đặt cũ, như thứ tự ưu tiên hay cách xử lý chữ hoa (mục 6.2).

## 2. Bài toán tìm nhiều mẫu

Cho $k$ mẫu có tổng độ dài $m$ và một văn bản dài $n$. Cần tìm mọi cặp (vị trí, mẫu) mà mẫu xuất hiện tại vị trí đó. Bảng dưới so bốn cách làm:

<div align="center">

| Cách làm | Mỗi ký tự văn bản bị đọc | Tổng thời gian |
|:---|:---|:---|
| Gọi `find()` cho từng mẫu | $k$ lần, mỗi mẫu một lượt | $O(n \cdot k)$ trở lên |
| Regex `(a\|b\|c...)` | tùy engine, thường thử từng nhánh | engine backtracking có thể tệ hơn $O(n \cdot k)$ |
| Đi trie từ mọi vị trí bắt đầu | tới độ sâu của trie, ở mỗi vị trí | $O(n \cdot L)$, $L$ là độ dài mẫu dài nhất |
| Aho-Corasick | đúng một lần | $O(n + m + z)$, $z$ là số kết quả |

</div>

Cách thứ ba đã dùng trie như ở [trie.md](../trie/trie.md), nhưng lãng phí. Khi đang khớp dở `she` và gặp một ký tự không đi tiếp được, nó bỏ hết rồi bắt đầu lại từ vị trí kế tiếp. Trong khi đó phần `he` vừa đọc có thể chính là đầu của mẫu khác. Failure link giữ lại đúng phần đó.

## 3. Automaton Aho-Corasick

Hình dưới là automaton của bốn mẫu trong bài báo gốc: `he`, `she`, `his`, `hers`:

<p align="center">
  <img src="images/ac_automaton.svg" alt="Automaton Aho-Corasick của he, she, his, hers: trie, bốn failure link khác gốc và output link she tới he">
</p>

### 3.1. Trie của các mẫu

Bước đầu là chèn mọi mẫu vào một trie, đúng như mục 3.1 của [trie.md](../trie/trie.md). Mỗi node ứng với một tiền tố của ít nhất một mẫu. Node nào là cuối một mẫu thì đánh dấu mẫu đó. Bốn mẫu trên cho 10 node, kể cả gốc.

### 3.2. Failure link

Failure link của node $u$ trỏ tới node của **hậu tố thật dài nhất** của chuỗi $u$ mà cũng là một node trong trie. Hậu tố thật (proper suffix) là hậu tố ngắn hơn chính chuỗi đó.

<div align="center">

| Node | Các hậu tố thật | Hậu tố dài nhất có trong trie | Failure link |
|:---|:---|:---|:---|
| `sh` | `h` | `h` | `h` |
| `she` | `he`, `e` | `he` | `he` |
| `his` | `is`, `s` | `s` | `s` |
| `hers` | `ers`, `rs`, `s` | `s` | `s` |
| `her` | `er`, `r` | không có | gốc |

</div>

Ý nghĩa: khi automaton đang ở `she`, ba ký tự cuối vừa đọc là `s`, `h`, `e`. Nếu ký tự kế tiếp không đi tiếp được từ `she`, cách giữ được nhiều nhất là coi như vừa đọc `he`, vì `he` là phần dài nhất còn có thể dẫn tới một mẫu.

### 3.3. Output link

Đứng ở một node, các mẫu vừa kết thúc tại vị trí hiện tại gồm mẫu của chính node đó, cộng mọi mẫu nằm trên chuỗi failure link của nó. Ở `she`, cả `she` lẫn `he` đều vừa kết thúc. Output link của một node trỏ tới node gần nhất trên chuỗi failure là cuối một mẫu. Báo kết quả vì vậy chỉ cần đi theo output link, không phải đi cả chuỗi failure. Với bốn mẫu trên, chỉ `she` có output link, trỏ tới `he`.

### 3.4. Quét văn bản

Quét đọc từng ký tự. Từ node hiện tại, có cạnh trie cho ký tự đó thì đi theo cạnh. Không có thì đi theo failure link và thử lại, cho tới khi đi được hoặc về tới gốc. Sau mỗi ký tự, báo mẫu của node hiện tại và các mẫu trên output link. Quét chuỗi `ushers`:

<div align="center">

| Ký tự | Đang ở | Việc làm | Tới | Báo |
|:---:|:---|:---|:---|:---|
| `u` | gốc | gốc không có cạnh `u` | gốc | |
| `s` | gốc | cạnh `s` | `s` | |
| `h` | `s` | cạnh `h` | `sh` | |
| `e` | `sh` | cạnh `e` | `she` | `she`, rồi `he` qua output link |
| `r` | `she` | `she` không có cạnh `r`, theo failure tới `he`, đi cạnh `r` | `her` | |
| `s` | `her` | cạnh `s` | `hers` | `hers` |

</div>

Ở ký tự `r`, cách đi trie từ mọi vị trí sẽ bỏ `she` và bắt đầu lại từ `h`. Failure link đưa automaton thẳng tới `he`, nên chuỗi `he` không phải đọc lại.

Chương trình dưới đây dựng automaton của bốn mẫu, in failure link của từng node, rồi quét `ushers`:

<details>
<summary>Code</summary>

```cpp
// Aho-Corasick on the four patterns of the original paper: builds the trie, the failure links and
// the output links, then scans "ushers" and prints every step.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra ac_basic.cpp -o /tmp/ac_basic && /tmp/ac_basic
#include <cstdio>
#include <map>
#include <queue>
#include <string>
#include <vector>

struct node {
    std::map<char, int> next;
    int fail = 0;
    int pattern = -1;
    int link = -1;
    std::string text;
};

static std::vector<node> t(1);
static std::vector<std::string> patterns;

void add(const std::string& p) {
    int s = 0;
    for (char c : p) {
        auto it = t[s].next.find(c);
        if (it == t[s].next.end()) {
            t.push_back({});
            t.back().text = t[s].text + c;
            it = t[s].next.emplace(c, int(t.size()) - 1).first;
        }
        s = it->second;
    }
    t[s].pattern = int(patterns.size());
    patterns.push_back(p);
}

// Breadth-first: a node's failure link points to a shallower node, so it is ready before its children.
void build() {
    std::queue<int> q;
    for (const auto& [c, child] : t[0].next) q.push(child);
    while (!q.empty()) {
        int s = q.front();
        q.pop();
        for (const auto& [c, child] : t[s].next) {
            int f = t[s].fail;
            while (f != 0 && !t[f].next.count(c)) f = t[f].fail;
            auto it = t[f].next.find(c);
            t[child].fail = (it != t[f].next.end() && it->second != child) ? it->second : 0;
            int g = t[child].fail;
            t[child].link = t[g].pattern != -1 ? g : t[g].link;
            q.push(child);
        }
    }
}

static std::string name(int s) { return s == 0 ? "root" : t[s].text; }

int main() {
    for (const char* p : {"he", "she", "his", "hers"}) add(p);
    build();
    std::printf("%zu nodes\n", t.size());
    for (size_t s = 1; s < t.size(); ++s)
        std::printf("  %-5s fail -> %s%s%s\n", name(s).c_str(), name(t[s].fail).c_str(),
                    t[s].pattern != -1 ? ", ends a pattern" : "",
                    t[s].link != -1 ? (", output link -> " + name(t[s].link)).c_str() : "");

    const std::string text = "ushers";
    int s = 0;
    for (size_t i = 0; i < text.size(); ++i) {
        char c = text[i];
        std::string path = name(s);
        while (s != 0 && !t[s].next.count(c)) {
            s = t[s].fail;
            path += " -> " + name(s);
        }
        auto it = t[s].next.find(c);
        s = it != t[s].next.end() ? it->second : 0;
        std::string found;
        for (int o = t[s].pattern != -1 ? s : t[s].link; o != -1; o = t[o].link)
            found += " " + patterns[t[o].pattern];
        std::printf("  read '%c' at %zu: %s, then %s%s%s\n", c, i, path.c_str(), name(s).c_str(),
                    found.empty() ? "" : ", found", found.c_str());
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra ac_basic.cpp -o /tmp/ac_basic && /tmp/ac_basic
# -> 10 nodes
# ->   h     fail -> root
# ->   he    fail -> root, ends a pattern
# ->   s     fail -> root
# ->   sh    fail -> h
# ->   she   fail -> he, ends a pattern, output link -> he
# ->   hi    fail -> root
# ->   his   fail -> s, ends a pattern
# ->   her   fail -> root
# ->   hers  fail -> s, ends a pattern
# ->   read 'u' at 0: root, then root
# ->   read 's' at 1: root, then s
# ->   read 'h' at 2: s, then sh
# ->   read 'e' at 3: sh, then she, found she he
# ->   read 'r' at 4: she -> he, then her
# ->   read 's' at 5: her, then hers, found hers
```

</details>

## 4. Dựng automaton

Failure link được tính theo chiều rộng (BFS), từ gốc xuống. Gọi $\mathrm{fail}(u)$ là failure link của $u$ và $\mathrm{goto}(u, c)$ là con của $u$ theo cạnh $c$. Với node con $v = \mathrm{goto}(u, c)$:

$$
\begin{aligned}
f &= \mathrm{fail}(u) \\
\text{while } f \ne \text{root} \text{ and } \mathrm{goto}(f, c) \text{ undefined} &: f = \mathrm{fail}(f) \\
\mathrm{fail}(v) &= \mathrm{goto}(f, c) \text{ if defined, else root}
\end{aligned}
$$

Quy tắc dựa trên một nhận xét: hậu tố dài nhất của $v = u + c$ phải là một hậu tố của $u$ cộng thêm $c$. Vì vậy chỉ cần thử các hậu tố của $u$ theo thứ tự dài tới ngắn, tức chuỗi $\mathrm{fail}(u)$, $\mathrm{fail}(\mathrm{fail}(u))$, và lấy cái đầu tiên đi tiếp được bằng $c$.

Thứ tự BFS là bắt buộc. $\mathrm{fail}(u)$ luôn nông hơn $u$, nên khi xử lý con của $u$, failure link của mọi node nông hơn đã có sẵn. Đi theo chiều sâu (DFS) thì có thể cần failure link của một node chưa được tính. Output link được tính cùng lúc: nếu $\mathrm{fail}(v)$ là cuối một mẫu thì output link của $v$ là $\mathrm{fail}(v)$, nếu không thì bằng output link của $\mathrm{fail}(v)$.

Ví dụ với `she`: cha là `sh`, $\mathrm{fail}(\texttt{sh}) = \texttt{h}$, và `h` có cạnh `e`. Vậy $\mathrm{fail}(\texttt{she}) = \texttt{he}$. Vì `he` là cuối một mẫu, output link của `she` là `he`.

## 5. Độ phức tạp và dạng DFA

Dựng trie tốn $O(m)$ bước, với $m$ là tổng độ dài các mẫu. Quét văn bản tốn $O(n + z)$, với $z$ là số kết quả báo ra:

$$
T_\text{build} = O(m \cdot \sigma), \qquad T_\text{scan} = O(n + z)
$$

Ở đây $\sigma$ là chi phí tìm một cạnh trong node, phụ thuộc cách lưu cạnh như ở mục 2.2 của [trie.md](../trie/trie.md). Quét chỉ là $O(n)$ dù có vòng `while` đi theo failure link, vì một lý do đơn giản. Mỗi ký tự đọc làm độ sâu của node hiện tại tăng nhiều nhất 1. Mỗi bước theo failure link làm độ sâu giảm ít nhất 1. Tổng số bước giảm vì vậy không vượt quá tổng số bước tăng, tức $n$.

Vòng `while` vẫn tốn thời gian ở từng ký tự. Có thể bỏ hẳn nó bằng cách tính sẵn mọi chuyển trạng thái: với mỗi node $u$ và mỗi ký tự $c$ không có cạnh, gán $\delta(u, c) = \delta(\mathrm{fail}(u), c)$. Automaton khi đó thành một DFA: mỗi ký tự đúng một lần tra bảng. Đổi lại, mỗi node cần một hàng đủ mọi ký tự. Nếu mỗi node còn lưu sẵn số mẫu kết thúc trên chuỗi failure của nó, thì đếm kết quả cũng chỉ tốn $O(1)$ mỗi ký tự.

Chương trình dưới đây đếm mọi lần xuất hiện của $K$ từ trong 4 MiB văn bản tiếng Anh thật. Nó làm hai cách: một vòng `find()` cho mỗi từ, và một DFA Aho-Corasick trên 27 ký hiệu, gồm 26 chữ cái và một lớp cho mọi byte khác. Hai cách phải ra cùng số kết quả:

<details>
<summary>Code</summary>

```cpp
// Counts every occurrence of K dictionary words in real English text, once with one std::string::find
// loop per word and once with an Aho-Corasick automaton, for growing K.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra ac_bench.cpp -o /tmp/ac_bench
//   cat /usr/share/doc/*/copyright | head -c 4194304 > text.txt
//   /tmp/ac_bench /usr/share/dict/american-english text.txt
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <queue>
#include <random>
#include <sstream>
#include <string>
#include <vector>

using clk = std::chrono::steady_clock;

static double ms_since(clk::time_point t0) {
    return std::chrono::duration<double, std::milli>(clk::now() - t0).count();
}

// 26 letters, plus one class for every other byte. No pattern contains that class.
static int sym(unsigned char c) { return c >= 'a' && c <= 'z' ? c - 'a' : 26; }

struct automaton {
    std::vector<std::array<int, 27>> go;
    std::vector<int> fail;
    std::vector<uint32_t> ends;

    explicit automaton(const std::vector<std::string>& patterns) {
        add_node();
        for (const auto& p : patterns) {
            int s = 0;
            for (unsigned char c : p) {
                if (go[s][sym(c)] == -1) {
                    int n = add_node();
                    go[s][sym(c)] = n;
                }
                s = go[s][sym(c)];
            }
            ++ends[s];
        }
        // Breadth-first, so fail[s] is complete before s. A missing edge takes the edge of fail[s]:
        // the automaton becomes a DFA and the scan never walks a failure chain.
        std::queue<int> q;
        for (int c = 0; c < 27; ++c) {
            int child = go[0][c];
            if (child == -1) {
                go[0][c] = 0;
            } else {
                fail[child] = 0;
                q.push(child);
            }
        }
        while (!q.empty()) {
            int s = q.front();
            q.pop();
            ends[s] += ends[fail[s]];
            for (int c = 0; c < 27; ++c) {
                int child = go[s][c];
                if (child == -1) {
                    go[s][c] = go[fail[s]][c];
                } else {
                    fail[child] = go[fail[s]][c];
                    q.push(child);
                }
            }
        }
    }

    int add_node() {
        std::array<int, 27> row;
        row.fill(-1);
        go.push_back(row);
        fail.push_back(0);
        ends.push_back(0);
        return int(go.size()) - 1;
    }

    uint64_t count(const std::string& text) const {
        uint64_t n = 0;
        int s = 0;
        for (unsigned char c : text) {
            s = go[s][sym(c)];
            n += ends[s];
        }
        return n;
    }
};

static uint64_t naive(const std::vector<std::string>& patterns, const std::string& text) {
    uint64_t n = 0;
    for (const auto& p : patterns)
        for (size_t at = text.find(p); at != std::string::npos; at = text.find(p, at + 1)) ++n;
    return n;
}

int main(int argc, char** argv) {
    if (argc < 3) return 1;
    std::vector<std::string> words;
    std::ifstream dict(argv[1]);
    for (std::string w; std::getline(dict, w);)
        if (w.size() >= 5 && std::all_of(w.begin(), w.end(), [](char c) { return c >= 'a' && c <= 'z'; }))
            words.push_back(w);
    std::shuffle(words.begin(), words.end(), std::mt19937(1));

    std::ifstream in(argv[2], std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    std::string text = ss.str();
    for (char& c : text)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    std::printf("text: %zu bytes, %zu dictionary words of 5 or more letters\n", text.size(), words.size());

    for (size_t k : {10ul, 100ul, 1000ul, 10000ul, words.size()}) {
        std::vector<std::string> pats(words.begin(), words.begin() + k);
        auto t0 = clk::now();
        automaton a(pats);
        double build = ms_since(t0);
        t0 = clk::now();
        uint64_t found = a.count(text);
        double scan = ms_since(t0);
        std::printf("K=%-6zu nodes %7zu  table %6.1f MiB  build %7.1f ms  scan %6.1f ms  matches %8llu", k,
                    a.go.size(), a.go.size() * sizeof(a.go[0]) / 1048576.0, build, scan, (unsigned long long)found);
        t0 = clk::now();
        uint64_t check = naive(pats, text);
        std::printf("  naive %8.1f ms  %s\n", ms_since(t0), check == found ? "same count" : "DIFFERENT");
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra ac_bench.cpp -o /tmp/ac_bench
cat /usr/share/doc/*/copyright | head -c 4194304 > text.txt
/tmp/ac_bench /usr/share/dict/american-english text.txt
# -> text: 4194304 bytes, 60630 dictionary words of 5 or more letters
# -> K=10     nodes      93  table    0.0 MiB  build     0.0 ms  scan   11.4 ms  matches        0  naive      9.0 ms  same count
# -> K=100    nodes     700  table    0.1 MiB  build     0.1 ms  scan   10.7 ms  matches      917  naive    117.2 ms  same count
# -> K=1000   nodes    5960  table    0.6 MiB  build     0.7 ms  scan   11.5 ms  matches     4705  naive   1328.7 ms  same count
# -> K=10000  nodes   42703  table    4.4 MiB  build     6.4 ms  scan   13.8 ms  matches    66493  naive  13077.1 ms  same count
# -> K=60630  nodes  144491  table   14.9 MiB  build    28.3 ms  scan   15.1 ms  matches   418488  naive  83106.5 ms  same count
```

</details>

<div align="center">

| Số mẫu $K$ | Node | Bảng DFA (MiB) | Dựng (ms) | Quét Aho-Corasick (ms) | `find()` từng mẫu (ms) | Kết quả |
|---:|---:|---:|---:|---:|---:|---:|
| 10 | 93 | 0.0 | 0.0 | 11.4 | 9.0 | 0 |
| 100 | 700 | 0.1 | 0.1 | 10.7 | 117.2 | 917 |
| 1 000 | 5 960 | 0.6 | 0.7 | 11.5 | 1 328.7 | 4 705 |
| 10 000 | 42 703 | 4.4 | 6.4 | 13.8 | 13 077.1 | 66 493 |
| 60 630 | 144 491 | 14.9 | 28.3 | 15.1 | 83 106.5 | 418 488 |

</div>

Ba điều rút ra:

- **Thời gian quét gần như không đổi.** Số mẫu tăng 6 000 lần, thời gian quét chỉ từ 11.4 lên 15.1 ms. Mỗi ký tự vẫn đúng một lần tra bảng. Thời gian tăng nhẹ vì bảng lớn dần, từ 0.0 lên 14.9 MiB.
- **`find()` từng mẫu tăng tuyến tính**, khoảng 1.3 ms cho mỗi mẫu trên 4 MiB. Với 10 mẫu nó còn nhanh hơn Aho-Corasick, vì `find()` dò ký tự đầu bằng `memchr`. Từ 100 mẫu trở lên thì Aho-Corasick thắng, tới 5 500 lần ở 60 630 mẫu.
- **Bảng DFA tốn bộ nhớ theo số node nhân số ký hiệu.** 27 ký hiệu cho 144 491 node cần 14.9 MiB. Cùng số node mà mỗi hàng có 256 ô, một ô cho mỗi giá trị byte, thì cần 141.1 MiB. Vì vậy DFA đầy đủ hợp với bảng chữ cái nhỏ. Bảng chữ cái lớn thì giữ failure link và lưu cạnh thưa, như Chromium ở mục 7.3.

## 6. Thay regex trong COO của MDD

**Bài toán.** COO (Country of Origin), hay COO engine, là phần kiểm tra trong MDD xem một file PE do công ty nào làm, và công ty đó thuộc nước nào. Nếu nước đó nằm trong forbidden list của cấu hình, kết quả scan của file được gắn thêm cờ COO ([`session.cpp`, dòng 1425-1430](code/mdd/session.cpp#L1425-L1430)). Để biết công ty, MDD lấy ba chuỗi cho mỗi file:

- `LegalCopyright` và `CompanyName` trong version info, bằng `exiftool -j` ([`coo_exiftool.sh`](code/mdd/coo_exiftool.sh#L3) và [`OsUtils_unix.cpp`, dòng 239-275](code/mdd/OsUtils_unix.cpp#L239-L275)).
- Tên tổ chức `/O=` trong chữ ký Authenticode, bằng `osslsigncode verify` rồi một regex ([`coo_osslsigncode.sh`](code/mdd/coo_osslsigncode.sh#L4) và [`OsUtils_unix.cpp`, dòng 277-325](code/mdd/OsUtils_unix.cpp#L277-L325)).

Sau đó `CreateCooObj()` so ba chuỗi với 116 entry của [`coo_data.json`](code/mdd/coo/coo_data.json) ([`ScannedResult.h`, dòng 381-420](code/mdd/ScannedResult.h#L381-L420)). Mỗi entry có một pattern như `.*Microsoft.*`. Entry đầu tiên khớp với một trong ba chuỗi cho ra công ty và quốc gia ([dòng 391-408](code/mdd/ScannedResult.h#L391-L408)):

```cpp
auto cooDb = Coo::Instance()->GetCooDb();
for (auto entry : cooDb.array_items()) {
    regex keyRgx(entry["pattern"].string_value(), std::regex::icase);
    smatch matches; // Regex groups
    for (auto pattern : patterns) {
        auto found = std::regex_match(pattern, matches, keyRgx);

        if (found) {
            companyName = entry["company_name"].string_value();
            coo = entry["coo"].string_value();
            break;
        }
    }

    if (companyName != "Unknown" || coo != "Unknown") {
        break;
    }
}
```

Vòng này dựng lại 116 `std::regex` cho mỗi file, rồi chạy tới 348 lần `regex_match`. Nhưng cả 116 pattern đều có dạng `.*chuỗi.*`. Pattern duy nhất có ký tự đặc biệt là `.*JD\.com.*`, và ký tự đó đã được escape thành chữ thường ([`coo_data.json`, dòng 362-367](code/mdd/coo/coo_data.json#L362-L367)). Vì vậy bài toán thật là tìm 116 chuỗi con, không phân biệt hoa thường, trong ba chuỗi ngắn: đúng việc của Aho-Corasick.

**Cách làm.** Dựng một automaton Aho-Corasick từ 116 chuỗi một lần, khi `Coo::Instance()` đọc database ([`coo.h`, dòng 14-24](code/mdd/coo/coo.h#L14-L24)). Mỗi file chỉ còn quét ba chuỗi qua automaton, rồi lấy entry có số thứ tự nhỏ nhất trong các entry khớp:

<p align="center">
  <img src="images/coo_flow.svg" alt="Luồng COO của một file PE: exiftool và osslsigncode lấy ba chuỗi, so với 116 entry bằng vòng regex hoặc bằng Aho-Corasick">
</p>

### 6.1. Automaton cho 116 entry

Automaton là một DFA như ở mục 5, nhưng trên đủ 256 giá trị byte. Hai điểm khác là chữ hoa ASCII được gộp về chữ thường trước khi tra bảng, và mỗi state giữ `best`, số thứ tự nhỏ nhất của entry kết thúc tại state đó hoặc trên chuỗi failure của nó. Hàm quét một chuỗi:

```cpp
int first_entry(const std::string& s) const {
    if (s.find_first_of("\r\n") != std::string::npos) return INT_MAX;
    int st = 0, found = INT_MAX;
    for (unsigned char c : s) {
        st = go[st][fold(c)];
        found = std::min(found, best[st]);
    }
    return found;
}
```

Kết quả của một file là giá trị nhỏ nhất của `first_entry()` trên ba chuỗi. Giá trị đó trỏ thẳng vào entry trong database, nên `company_name` và `coo` lấy ra đúng như vòng regex. Automaton của 116 entry có 753 state, dựng một lần trong khoảng 2.4 ms.

### 6.2. Giữ nguyên hành vi của regex

Một cài đặt thay thế phải cho đúng kết quả cũ trên mọi đầu vào, kể cả những trường hợp lạ. Vòng regex có ba quy tắc ngầm, và automaton giữ cả ba:

<div align="center">

| Quy tắc của vòng regex | Ví dụ | Automaton làm gì |
|:---|:---|:---|
| Entry đứng trước thắng | `Intellifusion, Intel` ra entry thứ 2 (`Intellifusion`, China), không ra entry thứ 27 (`Intel`) | `best` giữ số thứ tự nhỏ nhất |
| `.` không khớp ký tự xuống dòng, nên `regex_match` trượt mọi chuỗi có `\r` hay `\n` | `Microsoft\nCorporation` ra Unknown | Chuỗi có `\r` hay `\n` bị bỏ qua |
| `icase` chỉ gộp chữ ASCII | `Telefónica` khớp, `TELEFÓNICA` không | Chỉ gộp `A` tới `Z` |

</div>

Quy tắc thứ hai đến từ ngữ pháp ECMAScript mà `std::regex` dùng mặc định: dấu `.` khớp mọi ký tự trừ ký tự xuống dòng. `regex_match` lại đòi khớp cả chuỗi. Vì vậy `.*Microsoft.*` trượt ngay khi `LegalCopyright` có hai dòng. Quy tắc thứ ba đến từ việc `std::regex` gộp hoa thường từng byte một. Chữ có dấu chiếm hai byte trong UTF-8, nên không được gộp. Ba quy tắc này có lẽ không phải ý đồ của người viết, nhưng thay cài đặt thì không phải lúc đổi hành vi.

Database còn ba cặp entry trùng nhau (`Tencent`, `Google`, `SoftBank`), và hai cặp mà mẫu này nằm trong mẫu kia (`Intel` trong `Intellifusion`, `HP` trong `HPE`). Cả hai trường hợp đều được quy tắc "entry đứng trước thắng" xử lý.

### 6.3. Đo trên file PE thật

Chương trình dưới đây làm đúng các bước của MDD trên 3 282 file PE trong `/usr/share/dotnet`. Đầu tiên nó chạy `exiftool -j` và `osslsigncode verify` như hai script của MDD. Sau đó nó đọc ba chuỗi và bỏ qua file không có `/O=` trong chữ ký, như `EvaluateCoo::Process()` ([`ScannedResult.h`, dòng 356-368](code/mdd/ScannedResult.h#L356-L368)). Cuối cùng nó so vòng regex, chép đúng từ MDD, với automaton. Nó cũng so hai cách trên 932 chuỗi tự sinh từ 116 entry: chữ hoa, chữ thường, có xuống dòng, chen giữa câu và bị cắt đôi:

<details>
<summary>Code</summary>

```cpp
// Replaces the regex loop of MDD's COO check (EvaluateCoo::CreateCooObj) with one Aho-Corasick
// automaton, then checks that both pick the same company and country, on real PE files and on
// generated strings.
// Build and run: see the Output block, which first runs exiftool and osslsigncode like MDD does.
#include <algorithm>
#include <array>
#include <chrono>
#include <climits>
#include <cstdio>
#include <fstream>
#include <map>
#include <queue>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

using clk = std::chrono::steady_clock;

struct entry {
    std::string company, pattern, coo;
};

struct verdict {
    std::string company = "Unknown", coo = "Unknown";
    bool operator==(const verdict& o) const { return company == o.company && coo == o.coo; }
};

static std::string slurp(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

static void put_utf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
        out += char(cp);
    } else if (cp < 0x800) {
        out += char(0xc0 | cp >> 6);
        out += char(0x80 | (cp & 0x3f));
    } else if (cp < 0x10000) {
        out += char(0xe0 | cp >> 12);
        out += char(0x80 | (cp >> 6 & 0x3f));
        out += char(0x80 | (cp & 0x3f));
    } else {
        out += char(0xf0 | cp >> 18);
        out += char(0x80 | (cp >> 12 & 0x3f));
        out += char(0x80 | (cp >> 6 & 0x3f));
        out += char(0x80 | (cp & 0x3f));
    }
}

// Reads the JSON string that starts at s[i] == '"'. Returns the index after the closing quote.
static size_t json_string(const std::string& s, size_t i, std::string& out) {
    out.clear();
    for (++i; i < s.size() && s[i] != '"'; ++i) {
        if (s[i] != '\\') {
            out += s[i];
            continue;
        }
        char e = s[++i];
        if (e == 'n') out += '\n';
        else if (e == 'r') out += '\r';
        else if (e == 't') out += '\t';
        else if (e == 'b') out += '\b';
        else if (e == 'f') out += '\f';
        else if (e == 'u') {
            unsigned cp = std::stoul(s.substr(i + 1, 4), nullptr, 16);
            i += 4;
            if (cp >= 0xd800 && cp < 0xdc00 && s.compare(i + 1, 2, "\\u") == 0) {
                unsigned lo = std::stoul(s.substr(i + 3, 4), nullptr, 16);
                cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
                i += 6;
            }
            put_utf8(out, cp);
        } else {
            out += e;
        }
    }
    return i + 1;
}

// The string value of "key" in a flat JSON object, or "" when the key is missing or not a string,
// like json11's string_value().
static std::string field(const std::string& obj, const std::string& key) {
    size_t k = obj.find("\"" + key + "\"");
    if (k == std::string::npos) return "";
    size_t v = obj.find_first_not_of(" \t\r\n", obj.find(':', k) + 1);
    std::string out;
    if (obj[v] == '"') json_string(obj, v, out);
    return out;
}

static std::vector<entry> read_db(const std::string& path) {
    std::string s = slurp(path);
    std::vector<entry> db;
    for (size_t i = s.find('{'); i != std::string::npos; i = s.find('{', i)) {
        size_t end = i;
        std::string tmp;
        while (s[end] != '}') end = s[end] == '"' ? json_string(s, end, tmp) : end + 1;
        std::string obj = s.substr(i, end - i + 1);
        db.push_back({field(obj, "company_name"), field(obj, "pattern"), field(obj, "coo")});
        i = end;
    }
    return db;
}

// Today's code, ScannedResult.h lines 391-408: one std::regex per entry, built again for every file.
static verdict regex_loop(const std::vector<entry>& db, const std::vector<std::string>& strings) {
    verdict v;
    for (const auto& e : db) {
        std::regex key(e.pattern, std::regex::icase);
        std::smatch matches;
        for (const auto& s : strings) {
            if (std::regex_match(s, matches, key)) {
                v = {e.company, e.coo};
                break;
            }
        }
        if (v.company != "Unknown" || v.coo != "Unknown") break;
    }
    return v;
}

static unsigned char fold(unsigned char c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

// Line breaks and bytes outside ASCII are printed as escapes.
static std::string printable(const std::string& s) {
    std::string out;
    char buf[8];
    for (unsigned char c : s) {
        if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c >= 0x80) std::snprintf(buf, sizeof buf, "\\x%02x", c), out += buf;
        else out += char(c);
    }
    return out;
}

struct coo_matcher {
    std::vector<std::array<int, 256>> go;
    std::vector<int> best;

    // Each pattern must be ".*literal.*". best[s] is the lowest entry index among the literals that
    // end at s or at any state on its failure chain, so the first entry of the list wins.
    explicit coo_matcher(const std::vector<entry>& db) {
        add_state();
        for (int i = 0; i < int(db.size()); ++i) {
            const std::string& p = db[i].pattern;
            if (p.size() < 4 || p.compare(0, 2, ".*") || p.compare(p.size() - 2, 2, ".*"))
                throw std::runtime_error("not .*literal.*: " + p);
            int s = 0;
            for (size_t j = 2; j < p.size() - 2; ++j) {
                if (std::string(".*+?()[]{}|^$").find(p[j]) != std::string::npos)
                    throw std::runtime_error("regex syntax in " + p);
                unsigned char c = fold(p[j] == '\\' ? p[++j] : p[j]);
                if (go[s][c] == -1) {
                    int n = add_state();
                    go[s][c] = n;
                }
                s = go[s][c];
            }
            best[s] = std::min(best[s], i);
        }
        std::vector<int> fail(go.size(), 0);
        std::queue<int> q;
        for (int c = 0; c < 256; ++c) {
            if (go[0][c] == -1) go[0][c] = 0;
            else q.push(go[0][c]);
        }
        while (!q.empty()) {
            int s = q.front();
            q.pop();
            best[s] = std::min(best[s], best[fail[s]]);
            for (int c = 0; c < 256; ++c) {
                int child = go[s][c];
                if (child == -1) {
                    go[s][c] = go[fail[s]][c];
                } else {
                    fail[child] = go[fail[s]][c];
                    q.push(child);
                }
            }
        }
    }

    int add_state() {
        std::array<int, 256> row;
        row.fill(-1);
        go.push_back(row);
        best.push_back(INT_MAX);
        return int(go.size()) - 1;
    }

    // regex_match(".*X.*") fails on any string with a line break, because '.' never matches one.
    int first_entry(const std::string& s) const {
        if (s.find_first_of("\r\n") != std::string::npos) return INT_MAX;
        int st = 0, found = INT_MAX;
        for (unsigned char c : s) {
            st = go[st][fold(c)];
            found = std::min(found, best[st]);
        }
        return found;
    }

    verdict match(const std::vector<entry>& db, const std::vector<std::string>& strings) const {
        int found = INT_MAX;
        for (const auto& s : strings) found = std::min(found, first_entry(s));
        verdict v;
        if (found != INT_MAX) v = {db[found].company, db[found].coo};
        return v;
    }
};

int main(int argc, char** argv) {
    if (argc < 3) return 1;
    std::vector<entry> db = read_db(argv[1]);
    auto t0 = clk::now();
    coo_matcher ac(db);
    double build_us = std::chrono::duration<double, std::micro>(clk::now() - t0).count();
    std::printf("%zu entries, automaton %zu states, built in %.0f us\n", db.size(), ac.go.size(), build_us);

    std::string dir = argv[2];
    std::ifstream list(dir + "/files.txt");
    std::vector<std::vector<std::string>> files;
    size_t total = 0;
    const std::regex org(R"(\/O=([\w\d\s\.\,]*)\/)");
    for (std::string path; std::getline(list, path);) {
        ++total;
        std::string pe = slurp(dir + "/" + std::to_string(total) + ".json");
        std::string sig = slurp(dir + "/" + std::to_string(total) + ".sig");
        std::smatch m;
        if (pe.empty() || pe[0] != '[' || !std::regex_search(sig, m, org)) continue;
        files.push_back({field(pe, "LegalCopyright"), field(pe, "CompanyName"), m[1].str()});
    }
    std::printf("PE files: %zu, skipped without /O= in the signature: %zu, evaluated: %zu\n", total,
                total - files.size(), files.size());

    std::vector<verdict> by_regex, by_ac;
    t0 = clk::now();
    for (const auto& f : files) by_regex.push_back(regex_loop(db, f));
    double regex_us = std::chrono::duration<double, std::micro>(clk::now() - t0).count() / files.size();
    t0 = clk::now();
    for (const auto& f : files) by_ac.push_back(ac.match(db, f));
    double ac_us = std::chrono::duration<double, std::micro>(clk::now() - t0).count() / files.size();
    std::map<std::string, size_t> companies;
    size_t same = 0;
    for (size_t i = 0; i < files.size(); ++i) {
        same += by_regex[i] == by_ac[i];
        ++companies[by_ac[i].company + " (" + by_ac[i].coo + ")"];
    }
    std::printf("same verdict: %zu of %zu, time per file: regex loop %.1f us, Aho-Corasick %.2f us\n", same,
                files.size(), regex_us, ac_us);
    for (const auto& [name, n] : companies) std::printf("  %s: %zu files\n", printable(name).c_str(), n);

    std::vector<std::string> generated = {"TELEF\xc3\x93NICA", "AM\xc3\x89RICA M\xc3\x93VIL", "Intellifusion, Intel",
                                          "GraphPad Software"};
    for (const auto& e : db) {
        std::string lit;
        for (size_t j = 2; j + 2 < e.pattern.size(); ++j) lit += e.pattern[j] == '\\' ? e.pattern[++j] : e.pattern[j];
        std::string upper = lit, lower = lit;
        for (char& c : upper)
            if (c >= 'a' && c <= 'z') c = char(c - 32);
        for (char& c : lower) c = char(fold((unsigned char)c));
        generated.insert(generated.end(), {lit, upper, lower, "Copyright (C) 2024 " + lit + " Inc.", "x" + lit + "y",
                                           lit + "\n", "first line\r\n" + lit,
                                           lit.substr(0, lit.size() / 2) + " " + lit.substr(lit.size() / 2)});
    }
    size_t gen_same = 0, gen_matched = 0;
    for (const auto& s : generated) {
        verdict a = regex_loop(db, {s}), b = ac.match(db, {s});
        gen_same += a == b;
        gen_matched += a.company != "Unknown";
    }
    std::printf("generated strings: %zu, same verdict: %zu, matched an entry: %zu\n", generated.size(), gen_same,
                gen_matched);
    for (const char* s : {"Telef\xc3\xb3nica", "TELEF\xc3\x93NICA", "Intellifusion, Intel", "GraphPad Software",
                          "Microsoft Corporation", "Microsoft\nCorporation"}) {
        verdict v = ac.match(db, {s});
        std::printf("  %-26s -> %s (%s)\n", printable(s).c_str(), printable(v.company).c_str(), printable(v.coo).c_str());
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra coo_ac.cpp -o /tmp/coo_ac
mkdir -p pe && find /usr/share/dotnet -type f \( -name '*.dll' -o -name '*.exe' \) | LC_ALL=C sort > pe/files.txt
time (n=0; while read -r f; do n=$((n + 1)); exiftool -j "$f" > pe/$n.json; osslsigncode verify -CAfile /etc/ssl/certs/ca-certificates.crt -TSA-CAfile /etc/ssl/certs/ca-certificates.crt "$f" > pe/$n.sig 2>&1; done < pe/files.txt)
# ->
# -> real	6m28,154s
# -> user	5m33,508s
# -> sys	0m53,418s
/tmp/coo_ac code/mdd/coo/coo_data.json pe
# -> 116 entries, automaton 753 states, built in 2358 us
# -> PE files: 3282, skipped without /O= in the signature: 1238, evaluated: 2044
# -> same verdict: 2044 of 2044, time per file: regex loop 78.0 us, Aho-Corasick 0.32 us
# ->   Microsoft (United States): 2031 files
# ->   Unknown (Unknown): 13 files
# -> generated strings: 932, same verdict: 932, matched an entry: 583
# ->   Telef\xc3\xb3nica          -> Telef\xc3\xb3nica (Spain)
# ->   TELEF\xc3\x93NICA          -> Unknown (Unknown)
# ->   Intellifusion, Intel       -> Intellifusion (China)
# ->   GraphPad Software          -> HP (United States)
# ->   Microsoft Corporation      -> Microsoft (United States)
# ->   Microsoft\nCorporation     -> Unknown (Unknown)
```

</details>

<div align="center">

| Đại lượng | Giá trị |
|:---|---:|
| File PE | 3 282 |
| File có `/O=` trong chữ ký, được so | 2 044 |
| Cùng kết quả, file thật | 2 044 / 2 044 |
| Cùng kết quả, chuỗi tự sinh | 932 / 932 |
| exiftool và osslsigncode, mỗi file | 118 ms |
| Vòng regex, mỗi file | 78.0 µs |
| Aho-Corasick, mỗi file | 0.32 µs |

</div>

Automaton cho cùng kết quả với vòng regex ở mọi file và mọi chuỗi thử, và nhanh hơn 244 lần. 2 031 file ra Microsoft (United States). 13 file còn lại do `.NET Foundation` ký và có `CompanyName` là `Newtonsoft` hay tên tác giả, không khớp entry nào nên ra Unknown. Output còn cho thấy một hệ quả của việc tìm chuỗi con: `GraphPad Software` ra `HP` (United States), vì `GraphPad` chứa `hp`. Vòng regex cũng cho đúng kết quả này, và automaton giữ nguyên nó.

Con số quan trọng hơn nằm ở dòng trên. Lệnh `time` cho hai process ngoài là 6 phút 28 giây trên 3 282 file, tức 118 ms mỗi file, gấp khoảng 1 500 lần vòng regex. Thay regex bằng Aho-Corasick chỉ bớt 0.07% thời gian COO của một file. Lợi ích thật nằm ở chỗ khác. Chi phí so khớp không còn tăng theo số entry, vì vòng regex dựng lại mọi regex cho mỗi file. Kết quả cũng không còn phụ thuộc vào cách `std::regex` xử lý `.` và `icase`, vì mọi quy tắc đã được viết ra tường minh. Muốn COO nhanh hơn rõ rệt thì phải bỏ hai process ngoài, tức đọc version info và chữ ký ngay trong MDD.

## 7. Aho-Corasick trong Chromium

**Bài toán.** Chính sách URLBlocklist cho admin chặn URL theo danh sách filter như `github.com` hay `example.com/admin` ([`url_blocklist_manager.cc`, dòng 253](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/policy/core/browser/url_list/url_blocklist_manager.cc#253)). Filter `github.com` chặn host đó và mọi subdomain, như `api.github.com`, nhưng không chặn `notgithub.com`. Mỗi lần mở URL, Chrome phải biết filter nào khớp. Thử từng filter thì chi phí tăng theo số filter. Các điều kiện cũng có nhiều loại: host kết thúc bằng, host bắt đầu bằng, host đúng bằng, path bắt đầu bằng.

**Cách làm.** `URLMatcher` biến mọi điều kiện thành một bài toán duy nhất: tìm chuỗi con. Nó chèn các byte đánh dấu vào URL, nên "kết thúc bằng" hay "bắt đầu bằng" cũng thành "chứa chuỗi con" (mục 7.1). Sau đó `SubstringSetMatcher`, một Aho-Corasick với node 12 byte, tìm mọi pattern trong một lượt (mục 7.2).

### 7.1. Byte đánh dấu trong URL

`URLMatcherConditionFactory` dùng năm byte từ `0xFF` tới `0xFB` làm dấu, vì chúng không bao giờ có trong một URL đã chuẩn hóa ([`url_matcher.cc`, dòng 255-259](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/url_matcher/url_matcher.cc#255)). Chuỗi đem quét là `0xFF`, host có thêm dấu chấm ở đầu và cuối, `0xFE`, path, `0xFD`, query, `0xFB` ([dòng 269-276](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/url_matcher/url_matcher.cc#269)):

<p align="center">
  <img src="images/url_markers.svg" alt="URL https://api.github.com/settings sau khi chèn byte đánh dấu, và vị trí khớp của bốn loại điều kiện">
</p>

Mỗi loại điều kiện thành một pattern có dấu ở đúng chỗ ([dòng 278-384](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/url_matcher/url_matcher.cc#278)):

<div align="center">

| Điều kiện | Pattern | Vì sao đúng |
|:---|:---|:---|
| Host bắt đầu bằng `api` | `0xFF` `.api` | Chỉ khớp ngay sau dấu đầu URL |
| Host kết thúc bằng `github.com` | `github.com.` `0xFE` | Chỉ khớp ngay trước dấu hết host |
| Host đúng bằng `api.github.com` | `0xFF` `.api.github.com.` `0xFE` | Bị chặn cả hai đầu |
| Path bắt đầu bằng `/settings` | `0xFE` `/settings` | Chỉ khớp ngay sau dấu hết host |

</div>

Filter của URLBlocklist còn thêm dấu chấm ở đầu host để chỉ khớp ở ranh giới nhãn ([`url_util.cc`, dòng 390-394](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/url_matcher/url_util.cc#390)). Filter `github.com` thành pattern `.github.com.` `0xFE`. Chuỗi của `api.github.com` chứa pattern đó, còn chuỗi `.notgithub.com.` `0xFE` thì không, vì trước `github` là `t` chứ không phải dấu chấm. Đây cũng là bài toán ranh giới nhãn mà HSTS preload giải bằng cách khác (mục 7.3 của [trie.md](../trie/trie.md)).

`MatchURL()` chạy Aho-Corasick trên chuỗi này, lấy tập ID của mọi pattern khớp, rồi mới xét từng nhóm điều kiện ([dòng 914-967](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/url_matcher/url_matcher.cc#914)). Mỗi nhóm điều kiện chỉ đăng ký một pattern làm trigger, thường là pattern ít gặp nhất, nên chỉ những nhóm có trigger khớp mới bị xét đủ ([dòng 1055](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/url_matcher/url_matcher.cc#1055)).

### 7.2. Node 12 byte của SubstringSetMatcher

`SubstringSetMatcher` là Aho-Corasick với failure link và output link như mục 3, nhưng node được nén còn 12 byte. Mỗi cạnh gói trong 4 byte: 9 bit nhãn và 23 bit ID của node đích ([`substring_set_matcher.h`, dòng 128-132](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/substring_set_matcher/substring_set_matcher.h#128)). Node gồm bốn trường, tổng 12 byte ([dòng 162-317](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/substring_set_matcher/substring_set_matcher.h#162)):

<div align="center">

| Phần | Kích thước | Nội dung |
|:---|---:|:---|
| Vùng cạnh | 8 byte | hai cạnh inline, hoặc con trỏ tới mảng cạnh trên heap |
| `has_outputs_` | 1 byte | node có báo kết quả không, để bỏ qua nhanh |
| `num_free_edges_` | 1 byte | số ô cạnh còn trống |
| `edges_capacity_` | 2 byte | 0 khi dùng hai cạnh inline |

</div>

Nhãn 9 bit chứa được 256 giá trị byte và vài nhãn đặc biệt. Failure link, output link và ID của pattern đều được lưu như một cạnh có nhãn `0x100`, `0x101`, `0x102` ([dòng 144-160](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/substring_set_matcher/substring_set_matcher.h#144)). Node không có thông tin nào thì không tốn chỗ cho nó. Failure link trỏ về gốc, trường hợp phổ biến nhất, cũng không được lưu. Phần lớn node chỉ có một hai cạnh, nên vừa đủ hai ô inline. Node nhiều cạnh hơn mới dùng mảng heap, nhân đôi mỗi khi đầy ([`substring_set_matcher.cc`, dòng 430-489](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/substring_set_matcher/substring_set_matcher.cc#430)). Failure link luôn được đặt ở ô đầu tiên, vì lần quét nào cũng đọc nó.

Các bước còn lại giống mục 3 và 4. `Build()` sắp xếp pattern, tính trước đúng số node để `reserve` một lần ([dòng 182-215](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/substring_set_matcher/substring_set_matcher.cc#182)), rồi dựng failure link và output link theo BFS ([dòng 264-335](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/substring_set_matcher/substring_set_matcher.cc#264)). `Match()` quét văn bản và gom ID qua output link ([dòng 102-136](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/substring_set_matcher/substring_set_matcher.cc#102)). `AnyMatch()` dừng ở kết quả đầu tiên mà không cấp phát gì ([dòng 138-172](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/substring_set_matcher/substring_set_matcher.cc#138)).

### 7.3. Kích thước và tốc độ

Chương trình dưới đây port `SubstringSetMatcher` với đúng node 12 byte, và dựng pattern như URLBlocklist từ 94 778 domain của danh sách HSTS ở [trie.md](../trie/trie.md). URL thử gồm `www.` cộng domain, và `not` ghép liền trước domain. Chương trình so automaton với cách gọi `find()` cho từng pattern, và so bộ nhớ với một trie mà mỗi node giữ cạnh trong `std::map`:

<details>
<summary>Code</summary>

```cpp
// Turns domains into URLBlocklist patterns the way components/url_matcher does, matches URLs with a
// port of base::SubstringSetMatcher (Aho-Corasick with 12-byte nodes), and compares it with one find()
// per pattern and with an Aho-Corasick that keeps its edges in a std::map.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra url_ac.cpp -o /tmp/url_ac
//   curl -s "https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/http/transport_security_state_static.json?format=TEXT" | base64 -d > hsts.json
//   /tmp/url_ac hsts.json
#include <malloc.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <queue>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using clk = std::chrono::steady_clock;

static double heap_mib() {
    struct mallinfo2 m = mallinfo2();
    return (m.uordblks + m.hblkhd) / 1048576.0;
}

// The marker bytes of URLMatcherConditionFactory: they never occur in a canonical URL.
static const std::string begin_of_url = "\xff", end_of_domain = "\xfe", end_of_path = "\xfd", end_of_url = "\xfb";

// Filter "github.com" means the host and every subdomain: ".github.com." followed by the end of the host.
static std::string filter_pattern(const std::string& domain) { return "." + domain + "." + end_of_domain; }

static std::string canonical(const std::string& host, const std::string& path) {
    return begin_of_url + "." + host + "." + end_of_domain + path + end_of_path + end_of_url;
}

class substring_set_matcher {
    struct edge {
        uint32_t label : 9;
        uint32_t node_id : 23;
    };
    static constexpr uint32_t invalid = (1u << 23) - 1, failure_label = 0x100, output_label = 0x101,
                              match_label = 0x102, empty_label = 0x103;

  public:
    // 12 bytes: two edges inline, or a pointer to a heap array of edges. The failure link, the output
    // link and the pattern ID are stored as edges with labels above 255.
    class alignas(edge) node {
      public:
        union storage {
            edge* edges;
            edge inline_edges[2];
        } e_;
        bool outputs_ = false;
        uint8_t free_ = 2;
        uint16_t capacity_ = 0;

        node() { e_.inline_edges[0].label = e_.inline_edges[1].label = empty_label; }
        ~node() {
            if (capacity_) delete[] e_.edges;
        }
        node(node&& o) noexcept { *this = std::move(o); }
        node& operator=(node&& o) noexcept {
            if (capacity_) delete[] e_.edges;
            e_ = o.e_;
            outputs_ = o.outputs_;
            free_ = o.free_;
            capacity_ = o.capacity_;
            o.capacity_ = 0;
            return *this;
        }
        const edge* edges() const { return capacity_ ? e_.edges : e_.inline_edges; }
        unsigned num_edges() const { return (capacity_ ? capacity_ : 2) - free_; }
        uint32_t get(uint32_t label) const {
            for (unsigned i = 0; i < num_edges(); ++i)
                if (edges()[i].label == label) return edges()[i].node_id;
            return invalid;
        }
        void set(uint32_t label, uint32_t id) {
            if (free_ == 0) grow(capacity_ ? capacity_ : 2);
            edge* es = capacity_ ? e_.edges : e_.inline_edges;
            es[num_edges()] = edge{label, id};
            if (label == failure_label) std::swap(es[0], es[num_edges()]);
            --free_;
        }
        uint32_t failure() const { return edges()[0].label == failure_label ? edges()[0].node_id : 0; }

      private:
        void grow(unsigned old_capacity) {
            unsigned cap = std::min(old_capacity * 2, empty_label + 1);
            edge* fresh = new edge[cap];
            std::memcpy(fresh, edges(), sizeof(edge) * old_capacity);
            for (unsigned i = old_capacity; i < cap; ++i) fresh[i].label = empty_label;
            if (capacity_) delete[] e_.edges;
            e_.edges = fresh;
            capacity_ = uint16_t(cap);
            free_ = uint8_t(cap - old_capacity);
        }
    } __attribute__((packed));

    std::vector<node> tree;

    explicit substring_set_matcher(std::vector<std::pair<std::string, uint32_t>> patterns) {
        std::sort(patterns.begin(), patterns.end());
        size_t size = 1;
        for (size_t i = 0; i < patterns.size(); ++i) {
            size_t common = 0;
            if (i) {
                const std::string &a = patterns[i - 1].first, &b = patterns[i].first;
                while (common < std::min(a.size(), b.size()) && a[common] == b[common]) ++common;
            }
            size += patterns[i].first.size() - common;
        }
        tree.reserve(size);
        tree.emplace_back();
        for (const auto& [p, id] : patterns) {
            uint32_t s = 0;
            size_t i = 0;
            for (; i < p.size() && tree[s].get((unsigned char)p[i]) != invalid; ++i) s = tree[s].get((unsigned char)p[i]);
            for (; i < p.size(); ++i) {
                tree.emplace_back();
                tree[s].set((unsigned char)p[i], uint32_t(tree.size() - 1));
                s = uint32_t(tree.size() - 1);
            }
            if (tree[s].get(match_label) == invalid) tree[s].set(match_label, id), tree[s].outputs_ = true;
        }
        std::queue<uint32_t> q;
        for (unsigned i = 0; i < tree[0].num_edges(); ++i)
            if (tree[0].edges()[i].label < failure_label) q.push(tree[0].edges()[i].node_id);
        while (!q.empty()) {
            uint32_t s = q.front();
            q.pop();
            for (unsigned i = 0; i < tree[s].num_edges(); ++i) {
                edge e = tree[s].edges()[i];
                if (e.label >= failure_label) continue;
                uint32_t f = tree[s].failure(), cand = tree[f].get(e.label);
                while (cand == invalid && f != 0) f = tree[f].failure(), cand = tree[f].get(e.label);
                if (cand == invalid) cand = 0;
                else tree[e.node_id].set(failure_label, cand);
                uint32_t out = tree[cand].get(match_label) != invalid ? cand : tree[cand].get(output_label);
                if (out != invalid) tree[e.node_id].set(output_label, out), tree[e.node_id].outputs_ = true;
                q.push(e.node_id);
            }
        }
    }

    void match(const std::string& text, std::set<uint32_t>& found) const {
        uint32_t s = 0;
        for (unsigned char c : text) {
            uint32_t child = tree[s].get(c);
            while (child == invalid && s != 0) s = tree[s].failure(), child = tree[s].get(c);
            s = child == invalid ? 0 : child;
            if (!tree[s].outputs_) continue;
            uint32_t m = tree[s].get(match_label);
            if (m != invalid) found.insert(m);
            for (uint32_t o = tree[s].get(output_label); o != invalid; o = tree[o].get(output_label))
                found.insert(tree[o].get(match_label));
        }
    }
};

// The textbook layout, used only to compare memory: every node owns a std::map of edges.
struct map_trie {
    struct node {
        std::map<unsigned char, uint32_t> next;
        uint32_t fail = 0, out = UINT32_MAX, id = UINT32_MAX;
    };
    std::vector<node> tree{1};
    explicit map_trie(const std::vector<std::pair<std::string, uint32_t>>& patterns) {
        for (const auto& [p, id] : patterns) {
            uint32_t s = 0;
            for (unsigned char c : p) {
                auto it = tree[s].next.find(c);
                if (it == tree[s].next.end()) {
                    tree.emplace_back();
                    it = tree[s].next.emplace(c, uint32_t(tree.size() - 1)).first;
                }
                s = it->second;
            }
            tree[s].id = id;
        }
    }
};

int main(int argc, char** argv) {
    if (argc < 2) return 1;
    std::ifstream in(argv[1]);
    std::vector<std::string> domains;
    for (std::string line; std::getline(in, line);) {
        size_t k = line.find("\"name\": \"");
        if (k != std::string::npos) domains.push_back(line.substr(k + 9, line.find('"', k + 9) - k - 9));
    }
    std::printf("%zu domains, filter github.com -> pattern \".github.com.\\xfe\"\n", domains.size());

    for (size_t k : {1000ul, domains.size()}) {
        std::vector<std::pair<std::string, uint32_t>> patterns;
        for (size_t i = 0; i < k; ++i) patterns.emplace_back(filter_pattern(domains[i]), uint32_t(i));

        double h0 = heap_mib();
        auto t0 = clk::now();
        substring_set_matcher ac(patterns);
        double build_ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
        double packed = heap_mib() - h0;
        double h1 = heap_mib();
        map_trie plain(patterns);
        double mapped = heap_mib() - h1;

        std::vector<std::string> urls;
        for (size_t i = 0; i < k; ++i) {
            urls.push_back(canonical("www." + domains[i], "/index.html"));
            urls.push_back(canonical("not" + domains[i], "/"));
        }
        size_t blocked = 0;
        t0 = clk::now();
        std::vector<std::set<uint32_t>> by_ac(urls.size());
        for (size_t i = 0; i < urls.size(); ++i) ac.match(urls[i], by_ac[i]), blocked += !by_ac[i].empty();
        double ac_us = std::chrono::duration<double, std::micro>(clk::now() - t0).count() / urls.size();

        size_t sample = std::min<size_t>(urls.size(), 2000), same = 0;
        t0 = clk::now();
        for (size_t i = 0; i < sample; ++i) {
            std::set<uint32_t> found;
            for (const auto& [p, id] : patterns)
                if (urls[i].find(p) != std::string::npos) found.insert(id);
            same += found == by_ac[i];
        }
        double naive_us = std::chrono::duration<double, std::micro>(clk::now() - t0).count() / sample;

        std::printf("%zu filters: %zu nodes of %zu bytes, heap %.2f MiB (std::map edges: %.2f MiB), build %.1f ms\n", k,
                    ac.tree.size(), sizeof(substring_set_matcher::node), packed, mapped, build_ms);
        std::printf("  %zu URLs, %zu blocked; per URL: Aho-Corasick %.2f us, one find per pattern %.1f us"
                    " (same matches on %zu of %zu URLs)\n",
                    urls.size(), blocked, ac_us, naive_us, same, sample);
    }

    std::vector<std::pair<std::string, uint32_t>> patterns;
    for (size_t i = 0; i < domains.size(); ++i) patterns.emplace_back(filter_pattern(domains[i]), uint32_t(i));
    substring_set_matcher ac(patterns);
    for (const char* host : {"github.com", "api.github.com", "notgithub.com", "web.dev"}) {
        std::set<uint32_t> found;
        ac.match(canonical(host, "/"), found);
        std::string names;
        for (uint32_t id : found) names += " " + domains[id];
        std::printf("  https://%s/ -> %s\n", host, found.empty() ? "not blocked" : ("blocked by" + names).c_str());
    }
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra url_ac.cpp -o /tmp/url_ac
curl -s "https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/net/http/transport_security_state_static.json?format=TEXT" | base64 -d > hsts.json
/tmp/url_ac hsts.json
# -> 94778 domains, filter github.com -> pattern ".github.com.\xfe"
# -> 1000 filters: 13425 nodes of 12 bytes, heap 0.17 MiB (std::map edges: 1.61 MiB), build 1.0 ms
# ->   2000 URLs, 1188 blocked; per URL: Aho-Corasick 0.18 us, one find per pattern 20.6 us (same matches on 2000 of 2000 URLs)
# -> 94778 filters: 1094772 nodes of 12 bytes, heap 13.34 MiB (std::map edges: 178.12 MiB), build 85.1 ms
# ->   189556 URLs, 95059 blocked; per URL: Aho-Corasick 0.34 us, one find per pattern 2090.7 us (same matches on 2000 of 2000 URLs)
# ->   https://github.com/ -> blocked by github.com
# ->   https://api.github.com/ -> blocked by github.com
# ->   https://notgithub.com/ -> not blocked
# ->   https://web.dev/ -> blocked by dev
```

</details>

<div align="center">

| Đại lượng | 1 000 filter | 94 778 filter |
|:---|---:|---:|
| Node | 13 425 | 1 094 772 |
| Heap, node 12 byte | 0.17 MiB | 13.34 MiB |
| Heap, cạnh trong `std::map` | 1.61 MiB | 178.12 MiB |
| Dựng automaton | 1.0 ms | 85.1 ms |
| Mỗi URL, Aho-Corasick | 0.18 µs | 0.34 µs |
| Mỗi URL, `find()` từng pattern | 20.6 µs | 2 090.7 µs |

</div>

Hai cách cho cùng tập filter khớp trên 2 000 URL đem so. `api.github.com` bị chặn bởi `github.com`, còn `notgithub.com` thì không. Node 12 byte làm automaton nhỏ hơn 9 tới 13 lần so với trie dùng `std::map`, vì `std::map` tốn một node cây trên heap cho mỗi cạnh. Khi số filter tăng 95 lần, thời gian tra một URL chỉ tăng từ 0.18 lên 0.34 µs, còn cách gọi `find()` tăng khoảng 100 lần.

## 8. Sai lầm thường gặp

- **Gọi `find()` hay regex cho từng mẫu.** Chi phí tăng theo số mẫu. 60 630 mẫu trên 4 MiB tốn 83 giây, Aho-Corasick tốn 15.1 ms (mục 5).
- **Quên output link.** Chỉ báo mẫu của node hiện tại thì bỏ sót `he` khi đang ở `she` (mục 3.3).
- **Tính failure link theo chiều sâu.** Failure link của một node cần failure link của các node nông hơn. Chỉ thứ tự BFS bảo đảm chúng đã có (mục 4).
- **Dùng DFA đầy đủ cho bảng chữ cái lớn.** 144 491 node với hàng 256 ô cần 141.1 MiB, với hàng 27 ô chỉ cần 14.9 MiB (mục 5).
- **Dựng lại regex cho mỗi lần so.** COO của MDD dựng 116 regex cho mỗi file. Với tập chuỗi cố định, dựng automaton một lần là đủ (mục 6).
- **Thay cài đặt mà không giữ hành vi cũ.** Vòng regex của COO cho entry đứng trước thắng, trượt mọi chuỗi có xuống dòng và chỉ gộp chữ hoa ASCII. Cài đặt mới phải giữ cả ba, và phải được so trên dữ liệu thật trước khi thay (mục 6.2).
- **Dùng mẫu quá ngắn.** Entry `HP` khớp `GraphPad Software`, vì `GraphPad` chứa `hp`. Tìm chuỗi con không biết ranh giới từ (mục 6.3).
- **Tối ưu trước khi đo.** Bỏ regex chỉ bớt 0.07% thời gian COO của một file, vì exiftool và osslsigncode tốn 118 ms (mục 6.3).
- **Khớp chuỗi con ở chỗ cần khớp ranh giới.** `github.com` là chuỗi con của `notgithub.com`. Chromium thêm dấu chấm đầu host và byte đánh dấu để pattern chỉ khớp đúng chỗ (mục 7.1).
- **Để mỗi node giữ cạnh trong `std::map` khi tập mẫu lớn.** 94 778 filter cần 178 MiB với `std::map`, 13.3 MiB với node 12 byte (mục 7.3).

## 9. Tóm tắt nhanh (cheat sheet)

- **Aho-Corasick**: trie của các mẫu, cộng failure link và output link. Quét văn bản một lần, $O(n + z)$, không phụ thuộc số mẫu.
- **Failure link**: hậu tố thật dài nhất cũng là một node của trie. Tính theo BFS, $\mathrm{fail}(u + c) = \mathrm{goto}(f, c)$ với $f$ là node đầu tiên trên chuỗi failure của $u$ có cạnh $c$.
- **Output link**: node gần nhất trên chuỗi failure là cuối một mẫu. Báo kết quả bằng cách đi theo nó.
- **DFA**: tính sẵn $\delta(u, c) = \delta(\mathrm{fail}(u), c)$ để mỗi ký tự là một lần tra bảng. Hợp với bảng chữ cái nhỏ.
- **Số đo**: 4 MiB, 60 630 mẫu, Aho-Corasick 15.1 ms, `find()` từng mẫu 83 giây. Với 10 mẫu, `find()` còn nhanh hơn.
- **COO của MDD**: 116 pattern `.*chuỗi.*` thành một automaton 753 state. Mỗi file 0.32 µs thay vì 78.0 µs, cùng kết quả trên 2 044 file thật. Phải giữ quy tắc entry đứng trước thắng, chuỗi có xuống dòng không khớp, `icase` chỉ cho ASCII. Thời gian COO thật nằm ở exiftool và osslsigncode, 118 ms mỗi file.
- **Chromium**: byte đánh dấu biến mọi điều kiện URL thành chuỗi con. `SubstringSetMatcher` dùng node 12 byte, cạnh 32 bit, failure link và output link lưu như cạnh đặc biệt. 94 778 filter cần 13.3 MiB, 0.34 µs mỗi URL.

## 10. Nguồn tham khảo

- A. V. Aho, M. J. Corasick, [Efficient string matching: an aid to bibliographic search](https://doi.org/10.1145/360825.360855), Communications of the ACM 18(6), 1975. Bài báo gốc, có ví dụ `he`, `she`, `his`, `hers`.
- Stanford CS166, [Aho-Corasick](http://web.stanford.edu/class/archive/cs/cs166/cs166.1166/lectures/02/Small02.pdf). Bài giảng mà comment trong `substring_set_matcher.h` dẫn tới.
- cppreference: [Modified ECMAScript regular expression grammar](https://en.cppreference.com/w/cpp/regex/ecmascript) (dấu `.` không khớp ký tự xuống dòng), [`std::regex_match`](https://en.cppreference.com/w/cpp/regex/regex_match).
- Chromium tag `155.0.8059.39`: [`base/substring_set_matcher/substring_set_matcher.h`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/substring_set_matcher/substring_set_matcher.h), [`base/substring_set_matcher/substring_set_matcher.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/base/substring_set_matcher/substring_set_matcher.cc), [`components/url_matcher/url_matcher.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/url_matcher/url_matcher.cc), [`components/url_matcher/url_util.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/url_matcher/url_util.cc), [`components/policy/core/browser/url_list/url_blocklist_manager.cc`](https://chromium.googlesource.com/chromium/src/+/refs/tags/155.0.8059.39/components/policy/core/browser/url_list/url_blocklist_manager.cc).
- MDD: submodule `mdd-drive-backend` commit `40d78b2f` (nhánh `v4.4.12`): `ScannedResult.h`, `session.cpp`, `coo/coo.h`, `coo/coo_data.json`. Submodule `xplat` commit `4b7830ab`: `utils/os_spec/OsUtils_unix.cpp`. Repo `mdd-drive-root` commit `62063f14`: `scripts/prod-scripts/coo_exiftool.sh`, `scripts/prod-scripts/coo_osslsigncode.sh`. Bản chép nguyên văn, cả file và đúng từng byte, nằm trong [`code/mdd/`](code/mdd/).
