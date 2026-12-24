# Socket cho IPC (Unix domain socket)

> Note này đọc sau [IPC](../ipc.md) và [Socket](../../../../network/socket/socket.md#3-socket-và-file-descriptor): socket là một file descriptor, và `connect()`, `accept()`, `send()`, `recv()` dùng chung cho mọi loại socket. Ở đây chỉ bàn socket họ `AF_UNIX`, loại socket chỉ nối các process trên cùng một máy. Điều đáng ngạc nhiên nhất: Unix socket không phải "TCP không có mạng". `connect()` không bắt tay mà tạo luôn socket phía server, `SOCK_DGRAM` không làm mất message mà chặn bên gửi, và kernel chuyển được cả file descriptor lẫn danh tính của process bên kia.
>
> Môi trường đo. Mọi lab chức năng chạy trong một máy ảo QEMU: Ubuntu 24.04.5, kernel `6.8.0-147-generic`, glibc 2.39, GCC 13.3, systemd 255.4, dbus 1.14.10, bash 5.2.21, sudo 1.9.15p5, strace 6.8, 2 vCPU, 2048 MiB RAM. Lab đo thời gian ở mục 9 chạy trên máy thật: Ubuntu 22.04.5, kernel `6.8.0-40-generic`, glibc 2.35, GCC 11.4.0, Intel Core Ultra 7 165H, các process đo ghim vào P-core. Link tới source kernel trỏ tới Linux v6.8. Ba chỗ trỏ tới source của kernel Ubuntu `6.8.0-147` chạy lab, vì ở đó source này khác v6.8. Đó là garbage collector ở mục 7.3, mà upstream viết lại ở Linux 6.10, chỗ đặt phép kiểm `ETOOMANYREFS` ở mục 7.2, và cách đọc byte `MSG_OOB` ở mục 3.4.

## 1. Ý chính cần nắm

> **Unix socket là một hàng đợi skb nối hai socket trên cùng một máy.** Mỗi skb (`struct sk_buff`) là một khối bộ nhớ kernel chứa dữ liệu của một lần gửi, hoặc một phần nếu lần gửi lớn. Bên gửi cấp phát skb và chép dữ liệu vào. Kernel nối skb vào hàng đợi nhận của socket bên kia. Bên nhận chép dữ liệu ra rồi giải phóng skb. Không có stack TCP/IP, không có gói tin, không có bắt tay. Mọi hành vi riêng của nó, từ backlog, `EAGAIN` của `SOCK_DGRAM` tới truyền fd, đều giải thích được bằng hàng đợi đó.

- **Là gì.** Một socket họ `AF_UNIX`, có ba kiểu `SOCK_STREAM`, `SOCK_DGRAM`, `SOCK_SEQPACKET`, và ba loại địa chỉ: đường dẫn trong filesystem, tên abstract trong network namespace, hoặc không tên. Server gọi `bind()`, `listen()`, `accept()`. Client gọi `connect()`. Hai process họ hàng thì dùng `socketpair()`.
- **Để làm gì.** Kênh hỏi đáp giữa một daemon và nhiều client trên cùng máy, như `scand` và các client UI trong các lab ở đây. Hai việc mà pipe hay shared memory không làm được: chuyển file descriptor sang process khác (`SCM_RIGHTS`), và cho server biết chắc uid, pid của client (`SO_PEERCRED`). systemd, D-Bus, logind đều dựa trên hai việc này (mục 11).
- **Vì sao không dùng pipe.** Pipe chỉ một chiều, không có nhiều client, không giữ ranh giới message, và ghi vào pipe không còn bên đọc thì process bị `SIGPIPE`. Unix socket hai chiều, có `listen()`/`accept()`, có kiểu giữ ranh giới message, và `send()` với `MSG_NOSIGNAL` trả lỗi `EPIPE` thay vì gửi signal. Trên máy đo, một lượt hỏi đáp 64 byte qua socket stream chậm hơn pipe khoảng 0.9 µs, còn khi ghi 64 KiB mỗi lần thì socket stream nhanh gấp khoảng 3 lần pipe mặc định. Ở 4 KiB mỗi lần ghi thì pipe nhanh hơn (mục 9).

## 2. Địa chỉ của Unix socket

Unix socket có ba loại địa chỉ. Loại địa chỉ quyết định ai tìm được socket, kernel kiểm quyền gì, và còn gì lại sau khi socket đóng.

<div align="center">

| Loại | Byte đầu của `sun_path` | Kernel tìm socket bằng | Kiểm quyền khi `connect()` | Sau khi socket đóng |
|:---|:---|:---|:---|:---|
| Pathname | khác 0: `/run/scand/control.sock` | inode của file socket, một bảng chung cho cả máy | quyền ghi trên file, quyền search trên thư mục | file socket vẫn còn |
| Abstract | 0: `\0scand.control` | tên, trong bảng riêng của network namespace | không có | không còn gì |
| Không tên (unnamed) | không có | không tìm được | không áp dụng | không còn gì |

</div>

### 2.1. Cấu trúc sockaddr_un

`struct sockaddr_un` gồm `sun_family` hai byte và mảng `sun_path` 108 byte, tổng 110 byte ([include/uapi/linux/un.h L7-L12](https://github.com/torvalds/linux/blob/v6.8/include/uapi/linux/un.h#L7-L12)). Kernel không đọc cả 110 byte. Nó chỉ chép `addrlen` byte mà caller truyền vào `bind()` hay `connect()`, vào một vùng `sockaddr_storage` 128 byte ([net/socket.c L247-L256](https://github.com/torvalds/linux/blob/v6.8/net/socket.c#L247-L256)). Rồi `unix_bind` xét `addrlen` và byte đầu của `sun_path` theo thứ tự sau ([af_unix.c L1306-L1326](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1306-L1326)):

1. `addrlen` bằng 2, tức chỉ có `sun_family`, và `sun_family` là `AF_UNIX`: kernel tự đặt tên (autobind, mục 2.4).
2. `addrlen` nhỏ hơn 2, lớn hơn 110, hoặc `sun_family` khác `AF_UNIX`: `EINVAL` (`unix_validate_addr`, [L279-L289](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L279-L289)).
3. Byte đầu khác 0: địa chỉ pathname. `unix_mkname_bsd` ghi một byte NUL ngay sau `addrlen` byte đã chép, rồi tính lại độ dài bằng `strlen(sun_path) + 3` ([L291-L314](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L291-L314)). Vì vậy caller tính NUL vào `addrlen` hay không, hay truyền luôn 110, kernel đều lưu cùng một tên.
4. Byte đầu bằng 0: địa chỉ abstract. Tên là đúng `addrlen - 2` byte sau `sun_family`, kể cả các byte NUL phía sau. Kernel không gọi `strlen` và không thêm NUL ([L250-L262](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L250-L262)).

Chương trình dưới đây in layout của `struct sockaddr_un` và các byte của địa chỉ `/run/scand/control.sock`. Sau đó mỗi dòng đổi đúng một đầu vào của `bind()` hay `connect()` và in kết quả. Cuối cùng nó in `getsockname()` và `getpeername()` của từng loại socket:

<details>
<summary>Code</summary>

```cpp
// Layout of struct sockaddr_un and the kernel's addrlen rules for bind(),
// connect() and getsockname()/getpeername() on AF_UNIX sockets.
// Build and run (needs /run/scand owned by the caller):
//   g++ -std=c++17 -O2 -Wall -Wextra addr_bytes.cpp -o addr_bytes
//   sudo install -d -o lab -g lab /run/scand && ./addr_bytes
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

static const char *err_name(int e) {
    switch (e) {
    case EINVAL: return "EINVAL";
    case EADDRINUSE: return "EADDRINUSE";
    case ECONNREFUSED: return "ECONNREFUSED";
    case ENOENT: return "ENOENT";
    case ENOTCONN: return "ENOTCONN";
    case EPROTOTYPE: return "EPROTOTYPE";
    default: return strerror(e);
    }
}

static const int path_off = offsetof(sockaddr_un, sun_path);

// Print a name the way /proc/net/unix does: every NUL byte becomes '@'.
// A pathname name drops its trailing NUL. Long names are shortened.
static std::string proc_style(const sockaddr_un &a, socklen_t len) {
    if (len <= (socklen_t)path_off) return "(unnamed)";
    int n = len - path_off;
    if (a.sun_path[0] != 0 && a.sun_path[n - 1] == 0) n--;
    std::string s;
    for (int i = 0; i < n; i++) s += a.sun_path[i] ? a.sun_path[i] : '@';
    if (s.size() > 40)
        s = s.substr(0, 22) + "..." + s.substr(s.size() - 8) +
            " (" + std::to_string(s.size()) + " chars)";
    return s;
}

static std::string result(int rc) {
    return rc == 0 ? "ok" : err_name(errno);
}

static std::string own_name(int fd) {
    sockaddr_un a{};
    socklen_t len = sizeof(a);
    if (getsockname(fd, (sockaddr *)&a, &len) != 0) return err_name(errno);
    return std::to_string(len) + "  " + proc_style(a, len);
}

static std::string peer_name(int fd) {
    sockaddr_un a{};
    socklen_t len = sizeof(a);
    if (getpeername(fd, (sockaddr *)&a, &len) != 0) return err_name(errno);
    return std::to_string(len) + "  " + proc_style(a, len);
}

static sockaddr_un make_path(const std::string &p) {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    memcpy(a.sun_path, p.data(), std::min(p.size(), sizeof(a.sun_path)));
    return a;
}

static sockaddr_un make_abstract(const std::string &name) {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    memcpy(a.sun_path + 1, name.data(), name.size());
    return a;
}

static void row(const char *no, const char *input, int addrlen, int fd, int rc) {
    std::string name = rc == 0 ? own_name(fd) : "-";
    printf("%-3s %-38s %7d  %-12s %s\n", no, input, addrlen, result(rc).c_str(),
           name.c_str());
}

static int bind_row(const char *no, const char *input, const void *addr, int addrlen,
                    int type = SOCK_STREAM) {
    int fd = socket(AF_UNIX, type, 0);
    int rc = bind(fd, (const sockaddr *)addr, addrlen);
    row(no, input, addrlen, fd, rc);
    return fd;
}

// Type and Path columns of the /proc/net/unix line whose Inode is ino.
static std::string proc_line(int fd) {
    struct stat st;
    fstat(fd, &st);
    std::ifstream f("/proc/net/unix");
    std::string line;
    while (std::getline(f, line)) {
        char type[8], path[256] = "";
        unsigned long ino;
        if (sscanf(line.c_str(), "%*s %*s %*s %*s %7s %*s %lu %255s", type, &ino,
                   path) >= 2 && ino == st.st_ino) {
            std::string p = path;
            if (p.size() > 40)
                p = p.substr(0, 22) + "..." + p.substr(p.size() - 8) + " (" +
                    std::to_string(p.size()) + " chars)";
            return std::string("Type ") + type + "  Path " + p;
        }
    }
    return "not found";
}

int main() {
    const std::string ctl = "/run/scand/control.sock";
    printf("sizeof(struct sockaddr_un)            = %zu\n", sizeof(sockaddr_un));
    printf("offsetof(struct sockaddr_un, sun_path) = %d\n", path_off);
    printf("sizeof(sun_path)                       = %zu\n", sizeof(sockaddr_un::sun_path));
    printf("sizeof(struct sockaddr_storage)        = %zu\n\n", sizeof(sockaddr_storage));

    sockaddr_un a = make_path(ctl);
    int len1 = path_off + (int)ctl.size() + 1;
    printf("bind() address for %s, addrlen = %d + %zu + 1 = %d\n", ctl.c_str(),
           path_off, ctl.size(), len1);
    const unsigned char *b = (const unsigned char *)&a;
    for (int off = 0; off < len1; off += 16) {
        printf("  %02x:", off);
        for (int i = off; i < off + 16 && i < len1; i++) printf(" %02x", b[i]);
        printf("\n");
    }
    printf("\n%-3s %-38s %7s  %-12s %s\n", "row", "input", "addrlen", "bind",
           "getsockname: len  name");

    // Pathname rows: the file is removed before each row.
    unlink(ctl.c_str());
    int f1 = bind_row("1", "path, strlen + NUL", &a, len1);
    close(f1); unlink(ctl.c_str());
    int f2 = bind_row("2", "path, strlen, no NUL", &a, path_off + (int)ctl.size());
    close(f2); unlink(ctl.c_str());
    int f3 = bind_row("3", "path, sizeof(sockaddr_un)", &a, sizeof(sockaddr_un));
    close(f3); unlink(ctl.c_str());

    std::string long_path = "/run/scand/control-";
    while (long_path.size() < 108 - 5) long_path += "0123456789abcdef"[long_path.size() % 16];
    long_path += ".sock";
    sockaddr_un lp = make_path(long_path);
    unlink(long_path.c_str());
    int f4 = bind_row("4", "path of 108 bytes, no NUL in sun_path", &lp, sizeof(sockaddr_un));
    {
        sockaddr_storage ss{};
        socklen_t l110 = sizeof(sockaddr_un), l128 = sizeof(ss);
        getsockname(f4, (sockaddr *)&ss, &l110);
        getsockname(f4, (sockaddr *)&ss, &l128);
        struct stat st;
        int s = stat(long_path.c_str(), &st);
        printf("    strlen(path) = %zu, stat(path): %s\n", long_path.size(),
               s == 0 ? "ok" : err_name(errno));
        printf("    getsockname buffer 110 -> len %u; buffer 128 -> len %u, byte[110] = 0x%02x\n",
               l110, l128, ((unsigned char *)&ss)[110]);
    }
    close(f4); unlink(long_path.c_str());

    sockaddr_storage big{};
    memcpy(&big, &a, sizeof(a));
    int f5 = bind_row("5", "path in sockaddr_storage, sizeof + 1", &big, sizeof(sockaddr_un) + 1);
    close(f5); unlink(ctl.c_str());

    int f6 = bind_row("6", "family only", &a, path_off);
    {
        sockaddr_un n{};
        socklen_t l = sizeof(n);
        getsockname(f6, (sockaddr *)&n, &l);
        printf("    autobind name bytes:");
        for (socklen_t i = 0; i < l; i++) printf(" %02x", ((unsigned char *)&n)[i]);
        printf("\n");
    }
    int f7 = bind_row("7", "addrlen 1", &a, 1);
    close(f7);
    sockaddr_un inet = a;
    inet.sun_family = AF_INET;
    int f8 = bind_row("8", "path, sun_family = AF_INET", &inet, len1);
    close(f8);

    const std::string name = "scand.control";
    sockaddr_un ab = make_abstract(name);
    int len9 = path_off + 1 + (int)name.size();
    int f9 = bind_row("9", "abstract, 2 + 1 + strlen", &ab, len9);
    int f10 = bind_row("10", "abstract, sizeof(sockaddr_un)", &ab, sizeof(sockaddr_un));
    int f11 = bind_row("11", "row 9 name again, SOCK_STREAM", &ab, len9);
    close(f11);
    int f12 = bind_row("12", "row 9 name, SOCK_DGRAM", &ab, len9, SOCK_DGRAM);

    sockaddr_un other = make_abstract("scand.other");
    int rc = bind(f9, (sockaddr *)&other, path_off + 1 + 11);
    row("13a", "bind row 9 socket again, @scand.other", path_off + 1 + 11, f9, rc);
    printf("    row 9 socket name is still: %s\n", own_name(f9).c_str());

    const std::string upd = "/run/scand/update.sock", ui = "/run/scand/ui.sock";
    unlink(upd.c_str()); unlink(ui.c_str());
    sockaddr_un ua = make_path(upd), ia = make_path(ui);
    int f13 = bind_row("13b", "path update.sock, fresh socket", &ua, path_off + (int)upd.size() + 1);
    rc = bind(f13, (sockaddr *)&ia, path_off + (int)ui.size() + 1);
    row("13c", "bind it again, path ui.sock", path_off + (int)ui.size() + 1, f13, rc);
    struct stat st;
    int s = stat(ui.c_str(), &st);
    printf("    stat(%s) after row 13c: %s\n", ui.c_str(), s == 0 ? "exists" : err_name(errno));
    rc = bind(f13, (sockaddr *)&ua, path_off + (int)upd.size() + 1);
    row("13d", "bind it again, same path update.sock", path_off + (int)upd.size() + 1, f13, rc);
    close(f13); unlink(upd.c_str());

    printf("\n/proc/net/unix columns for the bound sockets:\n");
    printf("  row 6:  %s\n", proc_line(f6).c_str());
    printf("  row 9:  %s\n", proc_line(f9).c_str());
    printf("  row 10: %s\n", proc_line(f10).c_str());
    printf("  row 12: %s\n", proc_line(f12).c_str());
    close(f6);

    printf("\n%-3s %-38s %7s  %-12s %s\n", "row", "connect (SOCK_STREAM client)", "addrlen",
           "connect", "getpeername: len  name");
    listen(f9, 4);
    close(f10);
    int c = socket(AF_UNIX, SOCK_STREAM, 0);
    rc = connect(c, (sockaddr *)&ab, len9);
    printf("%-3s %-38s %7d  %-12s %s\n", "c1", "@scand.control, row 9 length", len9,
           result(rc).c_str(), rc == 0 ? peer_name(c).c_str() : "-");
    close(c);
    c = socket(AF_UNIX, SOCK_STREAM, 0);
    rc = connect(c, (sockaddr *)&ab, sizeof(sockaddr_un));
    printf("%-3s %-38s %7zu  %-12s %s\n", "c2", "@scand.control, sizeof(sockaddr_un)",
           sizeof(sockaddr_un), result(rc).c_str(), rc == 0 ? peer_name(c).c_str() : "-");
    close(c);
    close(f9);
    c = socket(AF_UNIX, SOCK_STREAM, 0);
    rc = connect(c, (sockaddr *)&ab, len9);
    printf("%-3s %-38s %7d  %-12s %s\n", "c3", "@scand.control, only DGRAM row 12 left", len9,
           result(rc).c_str(), rc == 0 ? peer_name(c).c_str() : "-");
    close(c);
    close(f12);

    printf("\n%-28s %-28s %s\n", "socket", "getsockname: len  name",
           "getpeername: len  name");
    int u = socket(AF_UNIX, SOCK_STREAM, 0);
    printf("%-28s %-28s %s\n", "unbound", own_name(u).c_str(), peer_name(u).c_str());
    close(u);
    int sp[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sp);
    printf("%-28s %-28s %s\n", "socketpair end 0", own_name(sp[0]).c_str(), peer_name(sp[0]).c_str());
    printf("%-28s %-28s %s\n", "socketpair end 1", own_name(sp[1]).c_str(), peer_name(sp[1]).c_str());
    close(sp[0]); close(sp[1]);
    unlink(ctl.c_str());
    int l = socket(AF_UNIX, SOCK_STREAM, 0);
    bind(l, (sockaddr *)&a, len1);
    listen(l, 4);
    c = socket(AF_UNIX, SOCK_STREAM, 0);
    connect(c, (sockaddr *)&a, len1);
    int acc = accept(l, nullptr, nullptr);
    printf("%-28s %-28s %s\n", "listener", own_name(l).c_str(), peer_name(l).c_str());
    printf("%-28s %-28s %s\n", "client after connect()", own_name(c).c_str(), peer_name(c).c_str());
    printf("%-28s %-28s %s\n", "accepted socket", own_name(acc).c_str(), peer_name(acc).c_str());
    close(acc); close(c); close(l);
    unlink(ctl.c_str());
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra addr_bytes.cpp -o addr_bytes
sudo install -d -o lab -g lab /run/scand && ./addr_bytes
# -> sizeof(struct sockaddr_un)            = 110
# -> offsetof(struct sockaddr_un, sun_path) = 2
# -> sizeof(sun_path)                       = 108
# -> sizeof(struct sockaddr_storage)        = 128
# ->
# -> bind() address for /run/scand/control.sock, addrlen = 2 + 23 + 1 = 26
# ->   00: 01 00 2f 72 75 6e 2f 73 63 61 6e 64 2f 63 6f 6e
# ->   10: 74 72 6f 6c 2e 73 6f 63 6b 00
# ->
# -> row input                                  addrlen  bind         getsockname: len  name
# -> 1   path, strlen + NUL                          26  ok           26  /run/scand/control.sock
# -> 2   path, strlen, no NUL                        25  ok           26  /run/scand/control.sock
# -> 3   path, sizeof(sockaddr_un)                  110  ok           26  /run/scand/control.sock
# -> 4   path of 108 bytes, no NUL in sun_path      110  ok           111  /run/scand/control-345...456.sock (108 chars)
# ->     strlen(path) = 108, stat(path): ok
# ->     getsockname buffer 110 -> len 111; buffer 128 -> len 111, byte[110] = 0x00
# -> 5   path in sockaddr_storage, sizeof + 1       111  EINVAL       -
# -> 6   family only                                  2  ok           8  @020d4
# ->     autobind name bytes: 01 00 00 30 32 30 64 34
# -> 7   addrlen 1                                    1  EINVAL       -
# -> 8   path, sun_family = AF_INET                  26  EINVAL       -
# -> 9   abstract, 2 + 1 + strlen                    16  ok           16  @scand.control
# -> 10  abstract, sizeof(sockaddr_un)              110  ok           110  @scand.control@@@@@@@@...@@@@@@@@ (108 chars)
# -> 11  row 9 name again, SOCK_STREAM               16  EADDRINUSE   -
# -> 12  row 9 name, SOCK_DGRAM                      16  ok           16  @scand.control
# -> 13a bind row 9 socket again, @scand.other       14  EINVAL       -
# ->     row 9 socket name is still: 16  @scand.control
# -> 13b path update.sock, fresh socket              25  ok           25  /run/scand/update.sock
# -> 13c bind it again, path ui.sock                 21  EINVAL       -
# ->     stat(/run/scand/ui.sock) after row 13c: ENOENT
# -> 13d bind it again, same path update.sock        25  EADDRINUSE   -
# ->
# -> /proc/net/unix columns for the bound sockets:
# ->   row 6:  Type 0001  Path @020d4
# ->   row 9:  Type 0001  Path @scand.control
# ->   row 10: Type 0001  Path @scand.control@@@@@@@@...@@@@@@@@ (108 chars)
# ->   row 12: Type 0002  Path @scand.control
# ->
# -> row connect (SOCK_STREAM client)           addrlen  connect      getpeername: len  name
# -> c1  @scand.control, row 9 length                16  ok           16  @scand.control
# -> c2  @scand.control, sizeof(sockaddr_un)        110  ECONNREFUSED -
# -> c3  @scand.control, only DGRAM row 12 left      16  ECONNREFUSED -
# ->
# -> socket                       getsockname: len  name       getpeername: len  name
# -> unbound                      2  (unnamed)                 ENOTCONN
# -> socketpair end 0             2  (unnamed)                 2  (unnamed)
# -> socketpair end 1             2  (unnamed)                 2  (unnamed)
# -> listener                     26  /run/scand/control.sock  ENOTCONN
# -> client after connect()       2  (unnamed)                 26  /run/scand/control.sock
# -> accepted socket              26  /run/scand/control.sock  2  (unnamed)
```

</details>

Các byte kernel nhận cho `bind()` ở đầu output:

<div align="center">

| Offset | Độ dài | Byte | Ý nghĩa |
|:---|---:|:---|:---|
| `0x00` | 2 | `01 00` | `sun_family = AF_UNIX` (1), little-endian |
| `0x02` | 23 | `2f 72 75 6e ... 63 6b` | `/run/scand/control.sock` |
| `0x19` | 1 | `00` | NUL kết thúc, được tính vào `addrlen` = 26 |

</div>

Các độ dài trong bảng output được tính lại bằng lệnh sau:

```bash
python3 -c '
p="/run/scand/control.sock"; print("ctl", len(p), 2+len(p)+1, 2+len(p))
print("abs", len("scand.control"), 2+1+len("scand.control"), "other", 2+1+len("scand.other"))
print("ui", 2+len("/run/scand/ui.sock")+1, "upd", 2+len("/run/scand/update.sock")+1)
print("row4 getsockname", 108+2+1, "autobind", 2+6)
print("row10 path column", 110-2, "trailing @", 110-2-1-13)'
# -> ctl 23 26 25
# -> abs 13 16 other 14
# -> ui 21 upd 25
# -> row4 getsockname 111 autobind 8
# -> row10 path column 108 trailing @ 94
```

Bảng dưới đây gom các dòng về pathname. Các dòng abstract (9-12, c1-c3) được giải thích ở mục 2.3, dòng 6 ở mục 2.4.

<div align="center">

| Dòng | Đầu vào đổi | Kết quả | Dòng source quyết định |
|:---|:---|:---|:---|
| 1 | `addrlen` = 2 + 23 + 1 = 26 | ok, tên dài 26 | [`unix_mkname_bsd` L307, L313](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L307-L313) |
| 2 | `addrlen` = 25, không tính NUL | ok, kernel tính lại thành 26 | [L307](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L307) thêm NUL, [L313](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L313) tính lại |
| 3 | `addrlen` = 110 | ok, kernel tính lại thành 26 | `strlen` dừng ở NUL đầu tiên |
| 4 | đường dẫn 108 byte, không có NUL | ok, tên dài 111 | [L307](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L307) ghi NUL vào byte thứ 111 |
| 5 | `addrlen` = 111 | `EINVAL` | [`unix_validate_addr` L281-L283](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L281-L283) |
| 7 | `addrlen` = 1 | `EINVAL` | [L281](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L281) |
| 8 | `sun_family = AF_INET` | `EINVAL` | [L285-L286](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L285-L286) |
| 13c | socket đã bind, bind tiếp sang đường dẫn mới | `EINVAL`, file vừa tạo bị xóa | [`unix_bind_bsd` L1236-L1255](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1236-L1255) |
| 13d | socket đã bind, bind lại đúng đường dẫn của nó | `EADDRINUSE` | [L1260](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1260) |

</div>

Hai dòng cần chú ý:

- **Dòng 4 là bẫy 108 byte.** Đường dẫn dài đúng 108 byte lấp kín `sun_path` và không còn chỗ cho NUL. Kernel vẫn nhận, vì nó ghi NUL vào byte thứ 111 của vùng `sockaddr_storage` 128 byte, ngoài `struct sockaddr_un` (comment ở [L298-L306](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L298-L306)). `getsockname()` sau đó trả độ dài 111, lớn hơn `sizeof(struct sockaddr_un)`. Code nào lấy độ dài trả về rồi ghi `sun_path[len - 2] = 0` vào một biến 110 byte sẽ ghi tràn ra ngoài. Mục BUGS của [unix(7)](https://manpages.ubuntu.com/manpages/noble/man7/unix.7.html#bugs) nói đúng trường hợp này. Giữ đường dẫn từ 107 byte trở xuống thì không gặp nó.
- **Dòng 13c và 13d bind lại một socket đã có tên.** `unix_bind_bsd` tạo file trước rồi mới kiểm socket đã có tên chưa ([L1218-L1237](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1218-L1237)). Với đường dẫn mới, file được tạo, kernel thấy socket đã có tên, trả `EINVAL` và xóa file vừa tạo. Với đường dẫn đang có, bước tạo file thất bại trước với `EEXIST`, và [L1260](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1260) đổi nó thành `EADDRINUSE`.

### 2.2. Địa chỉ pathname

`bind()` với địa chỉ pathname tạo một inode kiểu socket (`S_IFSOCK`) trong filesystem, như `mknod(2)` ([`vfs_mknod`, af_unix.c L1230](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1230)). File không chứa dữ liệu. Nó chỉ là cái tên để `connect()` tìm ra socket qua inode. Kernel quyết định bốn thuộc tính của file như sau:

- **Mode** là `0777 & ~umask` của process gọi `bind()`. Inode của socket trong sockfs luôn có mode 0777 ([net/socket.c L640-L643](https://github.com/torvalds/linux/blob/v6.8/net/socket.c#L640-L643)), và `unix_bind_bsd` trừ umask ra ([af_unix.c L1198-L1199](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1198-L1199)). Với umask mặc định 0022, file có mode 0755, nên user khác không có quyền ghi.
- **Owner** là fsuid và fsgid của process gọi `bind()`, như mọi file mới.
- **Tạo được hay không** do thư mục cha quyết định: cần quyền ghi và search trên thư mục ([`may_create`, fs/namei.c L3016-L3027](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L3016-L3027)). Vì vậy thư mục socket của một daemon thường do root tạo rồi giao cho user của daemon.
- **Thời gian sống** dài hơn socket. `close()` và cả việc process thoát chỉ gỡ socket khỏi bảng tìm kiếm và bỏ tham chiếu tới dentry, không xóa file ([`unix_release_sock` L611-L665](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L611-L665)). Lần `bind()` sau vào cùng đường dẫn nhận `EADDRINUSE` ([L1260](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1260)). Daemon phải `unlink()` đường dẫn trước khi `bind()`.

`connect()` tới một địa chỉ pathname đi qua `unix_find_bsd`, với năm bước kiểm theo đúng thứ tự này ([af_unix.c L1057-L1099](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1057-L1099)):

1. `kern_path(..., LOOKUP_FOLLOW)` đi theo đường dẫn như mọi lời gọi mở file. Mỗi thư mục trên đường cần quyền search (`x`) ([`may_lookup`, fs/namei.c L1715-L1727](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L1715-L1727)). Thiếu tên thì `ENOENT`. Symlink được đi theo.
2. `path_permission(&path, MAY_WRITE)`: caller cần quyền ghi trên chính file socket, không thì `EACCES`.
3. File không phải socket: `ECONNREFUSED`.
4. Không có socket nào còn sống gắn với inode đó, như file còn sót sau khi daemon chết: `ECONNREFUSED`.
5. Kiểu socket khác nhau, ví dụ client `SOCK_SEQPACKET` gọi tới listener `SOCK_STREAM`: `EPROTOTYPE`.

Sau năm bước đó, `unix_stream_connect` còn trả `ECONNREFUSED` nếu socket tìm được chưa gọi `listen()` ([L1533-L1535](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1533-L1535)).

Chương trình dưới đây chạy `scand` bằng root. Phần đầu in file mà `bind()` tạo ra với ba giá trị umask, và cho thấy file còn lại sau khi socket đóng và sau khi process thoát. Phần sau là bảng `connect()`: mỗi dòng fork một client chạy dưới user `ui` (uid 1001), đổi đúng một mode hay một đích bằng `chmod`, rồi in errno:

<details>
<summary>Code</summary>

```cpp
// Pathname Unix sockets: the file bind() creates, its lifetime, and the
// permission and type checks connect() makes. scand runs as root; clients run
// as the user "ui" in a forked child.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra path_rules.cpp -o path_rules
//   id -u ui >/dev/null 2>&1 || sudo useradd -M -s /usr/sbin/nologin ui
//   sudo ./path_rules
#include <grp.h>
#include <pwd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

static const char *err_name(int e) {
    switch (e) {
    case 0: return "ok";
    case EACCES: return "EACCES";
    case EADDRINUSE: return "EADDRINUSE";
    case ECONNREFUSED: return "ECONNREFUSED";
    case ENOENT: return "ENOENT";
    case EPROTOTYPE: return "EPROTOTYPE";
    default: return strerror(e);
    }
}

static const char *dir = "/run/scand";

static void must(bool ok, const char *what) {
    if (!ok) { perror(what); _exit(254); }
}
static uid_t ui_uid;
static gid_t ui_gid;

static void drop_to(uid_t uid, gid_t gid) {
    must(setgroups(0, nullptr) == 0 && setresgid(gid, gid, gid) == 0 &&
         setresuid(uid, uid, uid) == 0, "drop privileges");
}

static sockaddr_un addr_of(const std::string &p, socklen_t &len) {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, p.c_str(), sizeof(a.sun_path) - 1);
    len = offsetof(sockaddr_un, sun_path) + p.size() + 1;
    return a;
}

static int bind_to(int fd, const std::string &p) {
    socklen_t len;
    sockaddr_un a = addr_of(p, len);
    return bind(fd, (sockaddr *)&a, len) == 0 ? 0 : errno;
}

// One line in the style of "ls -ln": type+permissions, links, uid, gid, size, name.
static std::string ls_ln(const std::string &p) {
    struct stat st;
    if (lstat(p.c_str(), &st) != 0) return std::string("lstat: ") + err_name(errno);
    char m[11] = "----------";
    if (S_ISSOCK(st.st_mode)) m[0] = 's';
    else if (S_ISDIR(st.st_mode)) m[0] = 'd';
    else if (S_ISLNK(st.st_mode)) m[0] = 'l';
    const char *rwx = "rwxrwxrwx";
    for (int i = 0; i < 9; i++)
        if (st.st_mode & (0400 >> i)) m[i + 1] = rwx[i];
    char buf[200];
    snprintf(buf, sizeof(buf), "%s %lu %u %u %lld %s", m, (unsigned long)st.st_nlink,
             st.st_uid, st.st_gid, (long long)st.st_size, p.c_str() + strlen(dir) + 1);
    return buf;
}

// Permission bits of the file a path resolves to (symlinks followed), or "-".
static std::string mode_of(const std::string &p) {
    struct stat st;
    if (stat(p.c_str(), &st) != 0) return "-";
    char buf[8];
    snprintf(buf, sizeof(buf), "%04o", (unsigned)(st.st_mode & 07777));
    return buf;
}

// Fork, drop to uid (unless 0), connect a socket of the given type; return errno or 0.
static int connect_as(uid_t uid, gid_t gid, const std::string &p, int type) {
    pid_t pid = fork();
    if (pid == 0) {
        if (uid != 0) drop_to(uid, gid);
        int fd = socket(AF_UNIX, type, 0);
        socklen_t len;
        sockaddr_un a = addr_of(p, len);
        _exit(connect(fd, (sockaddr *)&a, len) == 0 ? 0 : errno);
    }
    int status;
    waitpid(pid, &status, 0);
    return WEXITSTATUS(status);
}

static void conn_row(const char *no, const char *what, const std::string &p, uid_t uid,
                     int type = SOCK_STREAM, gid_t gid = 0) {
    int e = connect_as(uid, uid ? ui_gid : gid, p, type);
    printf("%-3s %-34s %-4s  %-4s  %-4u  %s\n", no, what, mode_of(dir).c_str(),
           mode_of(p).c_str(), uid, err_name(e));
}

int main() {
    passwd *pw = getpwnam("ui");
    if (!pw) { fprintf(stderr, "user ui missing\n"); return 1; }
    ui_uid = pw->pw_uid;
    ui_gid = pw->pw_gid;
    mkdir(dir, 0755);
    must(chown(dir, 0, 0) == 0, "chown");
    chmod(dir, 0755);
    printf("scand uid %u, client user ui uid %u gid %u, directory %s\n\n", getuid(), ui_uid,
           ui_gid, dir);

    const std::string ctl = std::string(dir) + "/control.sock";
    printf("bind() creates (caller uid, umask -> ls -ln of the new file):\n");
    for (mode_t um : {022, 077, 000}) {
        unlink(ctl.c_str());
        umask(um);
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        int e = bind_to(fd, ctl);
        printf("  uid %-4u umask %04o  bind %-3s %s\n", getuid(), (unsigned)um, err_name(e),
               ls_ln(ctl).c_str());
        close(fd);
    }
    umask(022);
    const std::string ui_dir = std::string(dir) + "/ui";
    const std::string reply = ui_dir + "/reply.sock";
    mkdir(ui_dir.c_str(), 0755);
    must(chown(ui_dir.c_str(), ui_uid, ui_gid) == 0, "chown");
    unlink(reply.c_str());
    pid_t pid = fork();
    if (pid == 0) {
        drop_to(ui_uid, ui_gid);
        int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
        _exit(bind_to(fd, reply));
    }
    int status;
    waitpid(pid, &status, 0);
    printf("  uid %-4u umask %04o  bind %-3s %s\n", ui_uid, 022u,
           err_name(WEXITSTATUS(status)), ls_ln(reply).c_str());
    unlink(reply.c_str());
    rmdir(ui_dir.c_str());
    const std::string ui_sock = std::string(dir) + "/ui.sock";
    pid = fork();
    if (pid == 0) {
        drop_to(ui_uid, ui_gid);
        int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
        _exit(bind_to(fd, ui_sock));
    }
    waitpid(pid, &status, 0);
    printf("  uid %-4u umask %04o  bind %s  (%s in %s, dir %s owned by 0)\n", ui_uid, 022u,
           err_name(WEXITSTATUS(status)), ui_sock.c_str() + strlen(dir) + 1, dir,
           mode_of(dir).c_str());

    printf("\nlifetime of the file (umask 0022):\n");
    unlink(ctl.c_str());
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    bind_to(fd, ctl);
    listen(fd, 4);
    close(fd);
    printf("  after close() of the listener:    %s\n", ls_ln(ctl).c_str());
    unlink(ctl.c_str());
    pid = fork();
    if (pid == 0) {
        int s = socket(AF_UNIX, SOCK_STREAM, 0);
        bind_to(s, ctl);
        listen(s, 4);
        _exit(0);
    }
    waitpid(pid, &status, 0);
    printf("  after the scand process exited:   %s\n", ls_ln(ctl).c_str());
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    printf("  bind() on the existing path:      %s\n", err_name(bind_to(fd, ctl)));
    unlink(ctl.c_str());
    printf("  bind() again after unlink():      %s\n", err_name(bind_to(fd, ctl)));
    close(fd);

    // The live listener for the connect table.
    unlink(ctl.c_str());
    int lst = socket(AF_UNIX, SOCK_STREAM, 0);
    bind_to(lst, ctl);
    listen(lst, 16);
    const std::string missing = std::string(dir) + "/missing.sock";
    const std::string pidfile = std::string(dir) + "/scand.pid";
    const std::string old = std::string(dir) + "/old.sock";
    const std::string notify = std::string(dir) + "/notify.sock";
    const std::string link = std::string(dir) + "/control.link";
    unlink(pidfile.c_str()); unlink(old.c_str()); unlink(notify.c_str()); unlink(link.c_str());
    int pf = open(pidfile.c_str(), O_CREAT | O_WRONLY, 0644);
    must(write(pf, "4242\n", 5) == 5, "write");
    close(pf);
    int o = socket(AF_UNIX, SOCK_STREAM, 0);
    bind_to(o, old);
    listen(o, 4);
    close(o);
    int nb = socket(AF_UNIX, SOCK_STREAM, 0);
    bind_to(nb, notify);
    must(symlink("control.sock", link.c_str()) == 0, "symlink");

    printf("\nconnect() table (dir = mode of %s, file = mode of the target):\n", dir);
    printf("%-3s %-34s %-4s  %-4s  %-4s  %s\n", "row", "target", "dir", "file", "uid", "result");
    chmod(ctl.c_str(), 0777);
    conn_row("1", "control.sock", ctl, ui_uid);
    chmod(ctl.c_str(), 0755);
    conn_row("2", "control.sock", ctl, ui_uid);
    chmod(ctl.c_str(), 0777);
    chmod(dir, 0700);
    conn_row("3", "control.sock", ctl, ui_uid);
    chmod(dir, 0744);
    conn_row("4", "control.sock", ctl, ui_uid);
    chmod(dir, 0711);
    conn_row("5", "control.sock", ctl, ui_uid);
    chmod(dir, 0755);
    conn_row("6", "missing.sock (no such file)", missing, ui_uid);
    chmod(pidfile.c_str(), 0666);
    conn_row("7", "scand.pid (regular file)", pidfile, ui_uid);
    chmod(pidfile.c_str(), 0644);
    conn_row("7b", "scand.pid (regular file)", pidfile, ui_uid);
    chmod(old.c_str(), 0777);
    conn_row("8", "old.sock (listener closed)", old, ui_uid);
    chmod(notify.c_str(), 0777);
    conn_row("9", "notify.sock (bound, no listen)", notify, ui_uid);
    conn_row("10", "control.sock, SOCK_SEQPACKET", ctl, ui_uid, SOCK_SEQPACKET);
    conn_row("11", "control.link -> control.sock", link, ui_uid);
    chmod(ctl.c_str(), 0000);
    conn_row("12", "control.sock", ctl, 0);
    conn_row("12b", "control.sock", ctl, ui_uid);
    printf("    symlink itself: %s\n", ls_ln(link).c_str());

    close(lst); close(nb);
    for (const std::string &p : {ctl, pidfile, old, notify, link}) unlink(p.c_str());
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra path_rules.cpp -o path_rules
id -u ui >/dev/null 2>&1 || sudo useradd -M -s /usr/sbin/nologin ui
sudo ./path_rules
# -> scand uid 0, client user ui uid 1001 gid 1001, directory /run/scand
# ->
# -> bind() creates (caller uid, umask -> ls -ln of the new file):
# ->   uid 0    umask 0022  bind ok  srwxr-xr-x 1 0 0 0 control.sock
# ->   uid 0    umask 0077  bind ok  srwx------ 1 0 0 0 control.sock
# ->   uid 0    umask 0000  bind ok  srwxrwxrwx 1 0 0 0 control.sock
# ->   uid 1001 umask 0022  bind ok  srwxr-xr-x 1 1001 1001 0 ui/reply.sock
# ->   uid 1001 umask 0022  bind EACCES  (ui.sock in /run/scand, dir 0755 owned by 0)
# ->
# -> lifetime of the file (umask 0022):
# ->   after close() of the listener:    srwxr-xr-x 1 0 0 0 control.sock
# ->   after the scand process exited:   srwxr-xr-x 1 0 0 0 control.sock
# ->   bind() on the existing path:      EADDRINUSE
# ->   bind() again after unlink():      ok
# ->
# -> connect() table (dir = mode of /run/scand, file = mode of the target):
# -> row target                             dir   file  uid   result
# -> 1   control.sock                       0755  0777  1001  ok
# -> 2   control.sock                       0755  0755  1001  EACCES
# -> 3   control.sock                       0700  0777  1001  EACCES
# -> 4   control.sock                       0744  0777  1001  EACCES
# -> 5   control.sock                       0711  0777  1001  ok
# -> 6   missing.sock (no such file)        0755  -     1001  ENOENT
# -> 7   scand.pid (regular file)           0755  0666  1001  ECONNREFUSED
# -> 7b  scand.pid (regular file)           0755  0644  1001  EACCES
# -> 8   old.sock (listener closed)         0755  0777  1001  ECONNREFUSED
# -> 9   notify.sock (bound, no listen)     0755  0777  1001  ECONNREFUSED
# -> 10  control.sock, SOCK_SEQPACKET       0755  0777  1001  EPROTOTYPE
# -> 11  control.link -> control.sock       0755  0777  1001  ok
# -> 12  control.sock                       0755  0000  0     ok
# -> 12b control.sock                       0755  0000  1001  EACCES
# ->     symlink itself: lrwxrwxrwx 1 0 0 12 control.link
```

</details>

<div align="center">

| Dòng | Đầu vào đổi so với dòng 1 | Kết quả | Bước quyết định |
|:---|:---|:---|:---|
| 1 | socket 0777, thư mục 0755 | ok | |
| 2 | socket 0755 | `EACCES` | bước 2, [L1070](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1070) |
| 3 | thư mục 0700 | `EACCES` | bước 1, thiếu `x` |
| 4 | thư mục 0744 | `EACCES` | bước 1: `r` mà không có `x` |
| 5 | thư mục 0711 | ok | `x` đủ để đi qua thư mục |
| 6 | đường dẫn không tồn tại | `ENOENT` | bước 1 |
| 7 | file thường, mode 0666 | `ECONNREFUSED` | bước 3, [L1074-L1077](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1074-L1077) |
| 7b | file thường, mode 0644 | `EACCES` | bước 2 chạy trước bước 3 |
| 8 | file socket còn sót, listener đã đóng | `ECONNREFUSED` | bước 4, [L1079-L1081](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1079-L1081) |
| 9 | socket đã bind nhưng chưa `listen()` | `ECONNREFUSED` | [L1533-L1535](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1533-L1535) |
| 10 | client `SOCK_SEQPACKET` | `EPROTOTYPE` | bước 5, [L1083-L1087](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1083-L1087) |
| 11 | symlink trỏ tới socket | ok | bước 1 đi theo symlink |
| 12 | client là root, socket mode 0000 | ok | `CAP_DAC_OVERRIDE` ([fs/namei.c L437-L440](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L437-L440)) |
| 12b | client là `ui`, socket mode 0000 | `EACCES` | bước 2 |

</div>

Ba điều rút ra từ bảng:

- **Daemon chạy root với umask mặc định tạo socket mà user khác không kết nối được** (dòng 2). Muốn mở cho một nhóm thì `chmod`/`chown` file sau `bind()`, hoặc đặt umask trước `bind()`. Muốn đóng với mọi user khác thì để thư mục 0700 (dòng 3).
- **`ECONNREFUSED` gộp ba tình huống khác nhau**: file không phải socket (dòng 7), file còn sót (dòng 8), socket chưa `listen()` (dòng 9). Client không phân biệt được chúng qua errno.
- **Errno của cùng một file phụ thuộc mode của file đó** (dòng 7 và 7b), vì bước kiểm quyền chạy trước bước kiểm kiểu. Root bỏ qua bước kiểm quyền nhờ `CAP_DAC_OVERRIDE` (dòng 12), xem [Linux capabilities](../../../../os/linux/capabilities/capabilities.md).

### 2.3. Địa chỉ abstract

Địa chỉ abstract có byte đầu của `sun_path` bằng 0. Tên không nằm trong filesystem mà nằm trong bảng `net->unx.table` của network namespace mà socket thuộc về. `unix_find_abstract` chỉ băm tên rồi tìm trong bảng đó, không có bước kiểm quyền file nào ([af_unix.c L1101-L1118](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1101-L1118)). Từ hai điều này suy ra bốn tính chất mà chương trình ở mục 2.1 và chương trình dưới đây kiểm:

- **Độ dài là một phần của tên.** Kernel so cả độ dài lẫn từng byte ([`__unix_find_socket_byname` L369-L383](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L369-L383)). Ở mục 2.1, dòng 9 bind `\0scand.control` với `addrlen` 16. Dòng 10 bind cùng 13 ký tự nhưng với `addrlen` 110, và kernel coi đó là một tên khác gồm 94 byte NUL ở cuối. Dòng c2 kết nối tới tên của dòng 9 với `addrlen` 110 và nhận `ECONNREFUSED`. Client tính `addrlen` bằng `sizeof(struct sockaddr_un)` cho địa chỉ abstract sẽ nhận `ECONNREFUSED` khi server bind tên với `addrlen` = `offsetof + 1 + strlen`.
- **Kiểu socket nằm trong hàm băm.** `unix_abstract_hash` XOR kiểu socket vào giá trị băm ([L148-L159](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L148-L159)). Vì vậy cùng một tên không bind được cho hai socket `SOCK_STREAM` (dòng 11, `EADDRINUSE`), nhưng bind được cho một socket `SOCK_STREAM` và một socket `SOCK_DGRAM` cùng lúc (dòng 12). Client stream tìm tên chỉ có socket dgram giữ thì không thấy gì và nhận `ECONNREFUSED` (dòng c3), không nhận `EPROTOTYPE` như với pathname ở mục 2.2.
- **Không kiểm quyền file.** Chỉ còn các hook LSM `security_unix_stream_connect` ([L1588](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1588)) và `security_unix_may_send` ([L1400](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1400), [L2050](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2050)), nơi AppArmor hay SELinux có thể từ chối. Mọi process không bị LSM giới hạn trong cùng network namespace kết nối được, kể cả khi server chạy root. Server dùng tên abstract phải tự kiểm bên kia bằng `SO_PEERCRED` (mục 6.1).
- **Tên biến mất cùng socket.** Khi tham chiếu cuối cùng tới socket đóng, `unix_release_sock` gỡ tên khỏi bảng ([L611](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L611)). Không có file sót lại, nên không cần `unlink()` trước `bind()`.

Chương trình dưới đây cho `scand` (root) nghe cùng lúc trên `@scand.control` và `/run/scand/control.sock`. Mỗi dòng fork một client chạy dưới user `ui`. Ở một số dòng, client tạo network namespace mới bằng `unshare(CLONE_NEWNET)` trước khi kết nối:

<details>
<summary>Code</summary>

```cpp
// Abstract Unix socket names: no file and no permission check, one name table
// per network namespace. Contrast with a pathname socket in the same table.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra abstract_rules.cpp -o abstract_rules
//   id -u ui >/dev/null 2>&1 || sudo useradd -M -s /usr/sbin/nologin ui
//   sudo ./abstract_rules
#include <dirent.h>
#include <grp.h>
#include <pwd.h>
#include <sched.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

static const char *err_name(int e) {
    switch (e) {
    case 0: return "ok";
    case EACCES: return "EACCES";
    case ECONNREFUSED: return "ECONNREFUSED";
    case ENOENT: return "ENOENT";
    default: return strerror(e);
    }
}

static void must(bool ok, const char *what) {
    if (!ok) { perror(what); _exit(254); }
}

static const char *dir = "/run/scand";
static const std::string ctl = "/run/scand/control.sock";
static const std::string abs_name = "scand.control";

// '@' marks the leading NUL of an abstract name, as in /proc/net/unix.
static sockaddr_un addr_of(const std::string &name, socklen_t &len) {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (name[0] == '@') {
        memcpy(a.sun_path + 1, name.data() + 1, name.size() - 1);
        len = offsetof(sockaddr_un, sun_path) + name.size();
    } else {
        memcpy(a.sun_path, name.data(), name.size());
        len = offsetof(sockaddr_un, sun_path) + name.size() + 1;
    }
    return a;
}

static int listen_on(const std::string &name) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    socklen_t len;
    sockaddr_un a = addr_of(name, len);
    must(bind(fd, (sockaddr *)&a, len) == 0, "bind");
    must(listen(fd, 16) == 0, "listen");
    return fd;
}

static std::string netns_id() {
    char buf[64] = "";
    ssize_t n = readlink("/proc/self/ns/net", buf, sizeof(buf) - 1);
    if (n > 0) buf[n] = 0;
    return buf;
}

// Lines of /proc/net/unix (the caller's network namespace) whose path has "scand".
static int proc_scand_lines() {
    std::ifstream f("/proc/net/unix");
    std::string line;
    int n = 0;
    while (std::getline(f, line))
        if (line.find("scand") != std::string::npos) n++;
    return n;
}

static int abs_fd = -1, path_fd = -1;

// Child: optionally enter a new network namespace, drop to uid, connect.
// After a successful connect scand accepts and closes the connection.
static void conn_row(const char *no, uid_t uid, gid_t gid, bool new_netns, const std::string &target) {
    int pfd[2];
    must(pipe(pfd) == 0, "pipe");
    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        if (new_netns) must(unshare(CLONE_NEWNET) == 0, "unshare");
        if (uid != 0)
            must(setgroups(0, nullptr) == 0 && setresgid(gid, gid, gid) == 0 &&
                 setresuid(uid, uid, uid) == 0, "drop privileges");
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        socklen_t len;
        sockaddr_un a = addr_of(target, len);
        int e = connect(fd, (sockaddr *)&a, len) == 0 ? 0 : errno;
        char buf[128];
        int n = snprintf(buf, sizeof(buf), "%s %d", netns_id().c_str(), proc_scand_lines());
        must(write(pfd[1], buf, n) == n, "write");
        _exit(e);
    }
    close(pfd[1]);
    char buf[128] = "";
    ssize_t n = read(pfd[0], buf, sizeof(buf) - 1);
    if (n > 0) buf[n] = 0;
    close(pfd[0]);
    int status;
    waitpid(pid, &status, 0);
    char ns[64] = "";
    int lines = -1;
    sscanf(buf, "%63s %d", ns, &lines);
    struct stat st;
    std::string mode = "-";
    if (target[0] != '@' && stat(target.c_str(), &st) == 0) {
        char m[8];
        snprintf(m, sizeof(m), "%04o", (unsigned)(st.st_mode & 07777));
        mode = m;
    }
    printf("%-3s %-5u %-18s %-24s %-5s %-6d %s\n", no, uid, ns, target.c_str(), mode.c_str(),
           lines, err_name(WEXITSTATUS(status)));
    if (WEXITSTATUS(status) == 0)
        close(accept(target[0] == '@' ? abs_fd : path_fd, nullptr, nullptr));
}

static void show_cmd(const char *cmd) {
    printf("$ %s\n", cmd);
    FILE *p = popen(cmd, "r");
    char line[512];
    while (p && fgets(line, sizeof(line), p)) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == ' ')) line[--n] = 0;
        printf("  %s\n", line);
    }
    if (p) pclose(p);
}

int main() {
    passwd *pw = getpwnam("ui");
    if (!pw) { fprintf(stderr, "user ui missing\n"); return 1; }
    uid_t ui = pw->pw_uid;
    gid_t ui_gid = pw->pw_gid;
    mkdir(dir, 0755);
    must(chown(dir, 0, 0) == 0 && chmod(dir, 0755) == 0, "dir");
    unlink(ctl.c_str());
    umask(022);

    abs_fd = listen_on("@" + abs_name);
    path_fd = listen_on(ctl);
    printf("scand (uid %u, netns %s) listens on @%s and %s\n", getuid(), netns_id().c_str(),
           abs_name.c_str(), ctl.c_str());
    printf("lines with \"scand\" in this namespace's /proc/net/unix: %d\n\n", proc_scand_lines());

    printf("%-3s %-5s %-18s %-24s %-5s %-6s %s\n", "row", "uid", "client netns", "target",
           "mode", "lines", "connect");
    must(chmod(ctl.c_str(), 0700) == 0, "chmod");
    conn_row("1", ui, ui_gid, false, "@" + abs_name);
    conn_row("2", ui, ui_gid, false, ctl);
    must(chmod(ctl.c_str(), 0777) == 0, "chmod");
    conn_row("3", ui, ui_gid, false, ctl);
    conn_row("4", ui, ui_gid, true, "@" + abs_name);
    conn_row("5", ui, ui_gid, true, ctl);
    conn_row("6", 0, 0, true, "@" + abs_name);
    printf("(lines = lines with \"scand\" in /proc/net/unix as seen by the client after connect)\n\n");

    show_cmd("sudo -u lab grep -E '^Num|scand' /proc/net/unix");
    show_cmd("ss -xl | grep -E '^Netid|scand'");

    close(abs_fd);
    close(path_fd);
    printf("\nafter scand closed both listeners:\n");
    conn_row("7", 0, 0, false, "@" + abs_name);
    conn_row("8", 0, 0, false, ctl);
    printf("lines with \"scand\" in /proc/net/unix: %d\n", proc_scand_lines());
    show_cmd("ls -ln /run/scand");
    unlink(ctl.c_str());
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra abstract_rules.cpp -o abstract_rules
id -u ui >/dev/null 2>&1 || sudo useradd -M -s /usr/sbin/nologin ui
sudo ./abstract_rules
# -> scand (uid 0, netns net:[4026531840]) listens on @scand.control and /run/scand/control.sock
# -> lines with "scand" in this namespace's /proc/net/unix: 2
# ->
# -> row uid   client netns       target                   mode  lines  connect
# -> 1   1001  net:[4026531840]   @scand.control           -     3      ok
# -> 2   1001  net:[4026531840]   /run/scand/control.sock  0700  2      EACCES
# -> 3   1001  net:[4026531840]   /run/scand/control.sock  0777  3      ok
# -> 4   1001  net:[4026532259]   @scand.control           -     0      ECONNREFUSED
# -> 5   1001  net:[4026532317]   /run/scand/control.sock  0777  1      ok
# -> 6   0     net:[4026532373]   @scand.control           -     0      ECONNREFUSED
# -> (lines = lines with "scand" in /proc/net/unix as seen by the client after connect)
# ->
# -> $ sudo -u lab grep -E '^Num|scand' /proc/net/unix
# ->   Num       RefCount Protocol Flags    Type St Inode Path
# ->   0000000000000000: 00000002 00000000 00010000 0001 01 14020 /run/scand/control.sock
# ->   0000000000000000: 00000002 00000000 00010000 0001 01 14019 @scand.control
# -> $ ss -xl | grep -E '^Netid|scand'
# ->   Netid State  Recv-Q Send-Q                                   Local Address:Port  Peer Address:PortProcess
# ->   u_str LISTEN 0      16                             /run/scand/control.sock 14020            * 0
# ->   u_str LISTEN 0      16                                      @scand.control 14019            * 0
# ->
# -> after scand closed both listeners:
# -> 7   0     net:[4026531840]   @scand.control           -     0      ECONNREFUSED
# -> 8   0     net:[4026531840]   /run/scand/control.sock  0777  0      ECONNREFUSED
# -> lines with "scand" in /proc/net/unix: 0
# -> $ ls -ln /run/scand
# ->   total 0
# ->   srwxrwxrwx 1 0 0 0 Dec 10 03:16 control.sock
```

</details>

<div align="center">

| Dòng | Đầu vào đổi | Kết quả | Lý do |
|:---|:---|:---|:---|
| 1 | abstract, client `ui`, cùng namespace | ok | không có bước kiểm quyền file |
| 2 | pathname, socket mode 0700 | `EACCES` | [`unix_find_bsd` L1070](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1070) |
| 3 | pathname, socket mode 0777 | ok | |
| 4 | abstract, client ở namespace mới | `ECONNREFUSED` | bảng của namespace mới rỗng, [L1110-L1111](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1110-L1111) |
| 5 | pathname, client ở namespace mới | ok | bảng `bsd_socket_buckets` chung cho cả máy, [L124-L125](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L124-L125) |
| 6 | abstract, namespace mới, client root | `ECONNREFUSED` | như dòng 4: thiếu tên, không phải thiếu quyền |
| 7 | abstract, listener đã đóng | `ECONNREFUSED` | tên đã bị gỡ |
| 8 | pathname, listener đã đóng | `ECONNREFUSED` | file còn, socket không còn |

</div>

Cột `lines` đếm số dòng có chữ `scand` trong `/proc/net/unix` mà client thấy. Ở dòng 1 và 3 nó là 3: hai listener cộng socket phía server của chính kết nối này, chưa được `accept()` (mục 5.1). Ở dòng 5, client ở namespace mới thấy 1 dòng. Socket phía server được tạo bằng namespace của client ([L1500](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1500)), nên nó nằm trong namespace của client, không nằm trong namespace của `scand`.

> **Tên abstract không để lại file sót, nhưng thêm hai rủi ro.** Không có file nên không có quyền file để kiểm (dòng 1), và tên chỉ thấy được trong một network namespace (dòng 4). Một container dùng chung network namespace với host thấy mọi tên abstract của host.

### 2.4. Socket không tên và autobind

Socket không tên là socket chưa có địa chỉ. Hai đầu của `socketpair()` không tên, và client sau `connect()` cũng không tên, vì `connect()` không đặt tên cho client. `getsockname()` trên socket không tên trả độ dài 2, chỉ có `sun_family` ([`unix_getname` L1758-L1761](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1758-L1761)). Bảng cuối của output ở mục 2.1 cho thấy tên và peer của từng loại socket:

<div align="center">

| Socket | `getsockname()` | `getpeername()` |
|:---|:---|:---|
| Chưa bind | không tên (2) | `ENOTCONN` |
| Hai đầu `socketpair()` | không tên (2) | không tên (2) |
| Listener | `/run/scand/control.sock` (26) | `ENOTCONN` |
| Client sau `connect()` | không tên (2) | `/run/scand/control.sock` (26) |
| Socket trả về từ `accept()` | `/run/scand/control.sock` (26) | không tên (2) |

</div>

Socket do `accept()` trả về mang địa chỉ của listener, vì `unix_stream_connect` chép địa chỉ của listener vào socket phía server lúc tạo nó ([L1622-L1627](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1622-L1627)).

Autobind là cách kernel tự đặt một tên abstract cho socket. Nó xảy ra trong hai trường hợp:

- `bind()` với `addrlen` bằng 2 (dòng 6 ở mục 2.1). `unix_autobind` chọn một số ngẫu nhiên và ghi tên gồm một byte NUL và 5 chữ số hex, độ dài 8 ([L1134-L1193](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1134-L1193)). Output in các byte `01 00 00 30 32 30 64 34`, tức `@020d4`. Hết số thì trả `ENOSPC`.
- Socket chưa có tên bật `SO_PASSCRED` rồi gọi `connect()` hay gửi datagram ([L1485-L1490](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1485-L1490)). Mục 6.3 giải thích vì sao.

Autobind quan trọng với `SOCK_DGRAM`. Client datagram không có tên gửi được tới server, nhưng `recvfrom()` của server nhận địa chỉ nguồn rỗng, độ dài 0 (mục 6.3), nên server không có địa chỉ để trả lời. Client datagram muốn nhận trả lời phải `bind()` một tên trước khi gửi, hoặc hai bên dùng `socketpair()`.

### 2.5. /proc/net/unix và ss -x

Hai công cụ liệt kê Unix socket đọc cùng trạng thái kernel theo hai đường. `/proc/net/unix` do `unix_seq_show` in ra từng dòng ([af_unix.c L3278-L3322](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L3278-L3322)). `ss -x` hỏi qua netlink, và `net/unix/diag.c` điền câu trả lời ([L124-L181](https://github.com/torvalds/linux/blob/v6.8/net/unix/diag.c#L124-L181)). Cả hai chỉ liệt kê socket trong network namespace của process đọc.

Chương trình dưới đây giữ mở bảy fd ở các trạng thái đã biết. Đó là listener (backlog 4), client 1 cùng socket phía server của nó, và client 2. Client 1 đã được `accept()` và còn 5 byte chưa đọc. Client 2 đã `connect()` nhưng server chưa `accept()`. Ba fd còn lại là một socket datagram abstract và hai đầu một `socketpair()` kiểu `SOCK_SEQPACKET`. Trong lúc chúng còn mở, chương trình in fd, inode, `SIOCINQ`, `SIOCOUTQ` của từng socket, rồi in các dòng tương ứng của `/proc/net/unix` và `ss -xap`:

<details>
<summary>Code</summary>

```cpp
// Unix sockets in known states, and how /proc/net/unix and ss -x show them:
// a listener with one accepted and one not yet accepted connection, a bound
// abstract datagram socket, and a SOCK_SEQPACKET socketpair. All fds are
// close-on-exec, so the ss and grep children do not show up as holders.
// Build and run (as user lab):
//   g++ -std=c++17 -O2 -Wall -Wextra proc_fields.cpp -o proc_fields
//   sudo install -d -o lab -g lab /run/scand && ./proc_fields
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <linux/sockios.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>
#include <string>

static void must(bool ok, const char *what) {
    if (!ok) { perror(what); _exit(1); }
}

static sockaddr_un addr_of(const char *name, socklen_t &len) {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (name[0] == '@') {
        memcpy(a.sun_path + 1, name + 1, strlen(name) - 1);
        len = offsetof(sockaddr_un, sun_path) + strlen(name);
    } else {
        strcpy(a.sun_path, name);
        len = offsetof(sockaddr_un, sun_path) + strlen(name) + 1;
    }
    return a;
}

static unsigned long ino_of(int fd) {
    struct stat st;
    fstat(fd, &st);
    return st.st_ino;
}

static void show_cmd(const char *cmd) {
    printf("$ %s\n", cmd);
    FILE *p = popen(cmd, "r");
    char line[512];
    while (p && fgets(line, sizeof(line), p)) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == ' ')) line[--n] = 0;
        printf("  %s\n", line);
    }
    if (p) pclose(p);
}

int main() {
    const char *ctl = "/run/scand/control.sock";
    socklen_t len;
    unlink(ctl);
    int lst = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un a = addr_of(ctl, len);
    must(bind(lst, (sockaddr *)&a, len) == 0 && listen(lst, 4) == 0, "listen");

    int c1 = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    must(connect(c1, (sockaddr *)&a, len) == 0, "connect c1");
    int s1 = accept4(lst, nullptr, nullptr, SOCK_CLOEXEC);
    must(s1 >= 0, "accept");
    int c2 = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    must(connect(c2, (sockaddr *)&a, len) == 0, "connect c2");
    must(write(c1, "PING\n", 5) == 5, "write");

    int nt = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    sockaddr_un n = addr_of("@scand.notify", len);
    must(bind(nt, (sockaddr *)&n, len) == 0, "bind notify");

    int sp[2];
    must(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sp) == 0, "socketpair");

    struct { const char *what; int fd; } socks[] = {
        {"listener /run/scand/control.sock, backlog 4", lst},
        {"client 1, connected, sent 5 bytes", c1},
        {"server side of client 1 (accept())", s1},
        {"client 2, connected, never accepted", c2},
        {"@scand.notify, SOCK_DGRAM, bound", nt},
        {"socketpair SOCK_SEQPACKET end 0", sp[0]},
        {"socketpair SOCK_SEQPACKET end 1", sp[1]},
    };
    std::set<unsigned long> inodes;
    printf("%-44s %3s  %-6s %-6s %s\n", "socket", "fd", "inode", "INQ", "OUTQ");
    for (auto &s : socks) {
        int inq = 0, outq = 0;
        std::string in = ioctl(s.fd, SIOCINQ, &inq) == 0 ? std::to_string(inq)
                                                          : (errno == EINVAL ? "EINVAL" : "error");
        ioctl(s.fd, SIOCOUTQ, &outq);
        inodes.insert(ino_of(s.fd));
        printf("%-44s %3d  %-6lu %-6s %d\n", s.what, s.fd, ino_of(s.fd), in.c_str(), outq);
    }

    printf("\n/proc/net/unix lines with one of these inodes or \"scand\" in the path (uid %u):\n",
           getuid());
    std::ifstream f("/proc/net/unix");
    std::string line;
    std::getline(f, line);
    printf("  %s\n", line.c_str());
    while (std::getline(f, line)) {
        unsigned long ino = 0;
        sscanf(line.c_str(), "%*s %*s %*s %*s %*s %*s %lu", &ino);
        if (inodes.count(ino) || line.find("scand") != std::string::npos)
            printf("  %s\n", line.c_str());
    }
    show_cmd("sudo awk '/scand/ && $1 != \"0000000000000000:\" {n++} END {print n+0, \"scand lines with a non-zero Num when root reads the file\"}' /proc/net/unix");
    printf("\n");
    show_cmd("ss -xap | grep -E '^Netid|scand|proc_fields'");

    for (int fd : {lst, c1, s1, c2, nt, sp[0], sp[1]}) close(fd);
    unlink(ctl);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra proc_fields.cpp -o proc_fields
sudo install -d -o lab -g lab /run/scand && ./proc_fields
# -> socket                                        fd  inode  INQ    OUTQ
# -> listener /run/scand/control.sock, backlog 4    3  18882  EINVAL 0
# -> client 1, connected, sent 5 bytes              4  18883  0      768
# -> server side of client 1 (accept())             5  18884  5      0
# -> client 2, connected, never accepted            6  18885  0      0
# -> @scand.notify, SOCK_DGRAM, bound               7  18886  0      0
# -> socketpair SOCK_SEQPACKET end 0                8  18887  0      0
# -> socketpair SOCK_SEQPACKET end 1                9  18888  0      0
# ->
# -> /proc/net/unix lines with one of these inodes or "scand" in the path (uid 1000):
# ->   Num       RefCount Protocol Flags    Type St Inode Path
# ->   0000000000000000: 00000002 00000000 00010000 0001 01 18882 /run/scand/control.sock
# ->   0000000000000000: 00000003 00000000 00000000 0005 03 18887
# ->   0000000000000000: 00000003 00000000 00000000 0001 03 18885
# ->   0000000000000000: 00000003 00000000 00000000 0001 03 18884 /run/scand/control.sock
# ->   0000000000000000: 00000003 00000000 00000000 0001 03 18883
# ->   0000000000000000: 00000003 00000000 00000000 0001 02     0 /run/scand/control.sock
# ->   0000000000000000: 00000003 00000000 00000000 0005 03 18888
# ->   0000000000000000: 00000002 00000000 00000000 0002 01 18886 @scand.notify
# -> $ sudo awk '/scand/ && $1 != "0000000000000000:" {n++} END {print n+0, "scand lines with a non-zero Num when root reads the file"}' /proc/net/unix
# ->   4 scand lines with a non-zero Num when root reads the file
# ->
# -> $ ss -xap | grep -E '^Netid|scand|proc_fields'
# ->   Netid State  Recv-Q Send-Q                                          Local Address:Port  Peer Address:Port Process
# ->   u_str LISTEN 1      4                                     /run/scand/control.sock 18882            * 0     users:(("proc_fields",pid=3317,fd=3))
# ->   u_seq ESTAB  0      0                                                           * 18887            * 18888 users:(("proc_fields",pid=3317,fd=8))
# ->   u_str ESTAB  0      0                                                           * 18885            * 0     users:(("proc_fields",pid=3317,fd=6))
# ->   u_str ESTAB  5      0                                     /run/scand/control.sock 18884            * 18883 users:(("proc_fields",pid=3317,fd=5))
# ->   u_str ESTAB  0      768                                                         * 18883            * 18884 users:(("proc_fields",pid=3317,fd=4))
# ->   u_seq ESTAB  0      0                                                           * 18888            * 18887 users:(("proc_fields",pid=3317,fd=9))
# ->   u_dgr UNCONN 0      0                                               @scand.notify 18886            * 0     users:(("proc_fields",pid=3317,fd=7))
```

</details>

Các cột của `/proc/net/unix`, theo format `"%pK: %08X %08X %08X %04X %02X %5lu"` ở [L3289](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L3289):

<div align="center">

| Cột | Nội dung | Giá trị trong output |
|:---|:---|:---|
| `Num` | địa chỉ kernel của `struct sock`, in bằng `%pK` | toàn số 0 với user thường vì `kernel.kptr_restrict = 1`, root thấy giá trị thật |
| `RefCount` | số tham chiếu tới `struct sock` | 2: chính nó ([net/core/sock.c L3505](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L3505)) và bảng băm (`sk_add_node`, [af_unix.c L321-L325](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L321-L325), [include/net/sock.h L810-L814](https://github.com/torvalds/linux/blob/v6.8/include/net/sock.h#L810-L814)). 3: thêm con trỏ `peer` của socket bên kia ([L1596-L1597](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1596-L1597), [L1634-L1637](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1634-L1637)) |
| `Protocol` | luôn 0 với `AF_UNIX` | `00000000` |
| `Flags` | `__SO_ACCEPTCON` (`1 << 16`) khi socket đang `listen()` | `00010000` chỉ ở listener |
| `Type` | `0001` stream, `0002` dgram, `0005` seqpacket | đủ ba loại |
| `St` | có `struct socket`: 3 (`SS_CONNECTED`) nếu `TCP_ESTABLISHED`, không thì 1 (`SS_UNCONNECTED`). Chưa có `struct socket`: 2 (`SS_CONNECTING`) nếu `TCP_ESTABLISHED`, không thì 4 ([L3295-L3297](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L3295-L3297)) | `01` ở listener, `02` ở socket chưa `accept()` |
| `Inode` | inode của socket trong sockfs, 0 khi chưa có `struct socket` | `0` ở socket chưa `accept()` |
| `Path` | tên đã bind. Với abstract, byte NUL đầu và mọi byte NUL khác in thành `@` | rỗng với socket không tên |

</div>

Giá trị `kernel.kptr_restrict` của VM:

```bash
sysctl kernel.kptr_restrict
# -> kernel.kptr_restrict = 1
```

Các cột của `ss -x`, do [`sk_diag_show_rqlen`, diag.c L102-L115](https://github.com/torvalds/linux/blob/v6.8/net/unix/diag.c#L102-L115) và các hàm bên cạnh điền:

<div align="center">

| Cột | Listener | Socket khác | Giá trị trong output |
|:---|:---|:---|:---|
| `Netid` | `u_str` | `u_str`, `u_dgr`, `u_seq` theo kiểu | đủ ba loại |
| `State` | `LISTEN` | `ESTAB` khi đã nối, `UNCONN` khi chưa | |
| `Recv-Q` | số kết nối chờ `accept()` | số byte chưa đọc (`unix_inq_len`) | listener 1, socket phía server của client 1 là 5 |
| `Send-Q` | backlog truyền cho `listen()` | bộ nhớ skb tính cho socket gửi (`sk_wmem_alloc`), không phải số byte | listener 4, client 1 là 768 |
| `Local Address:Port` | tên và inode | `*` nếu không tên, kèm inode | `* 18883` |
| `Peer Address:Port` | `* 0` | inode của socket bên kia | `* 18884` và `* 18883` trỏ vào nhau |

</div>

Dòng đáng chú ý nhất là kết nối chưa được `accept()`. `/proc/net/unix` có một dòng với `Inode 0`, `St 02` và đường dẫn của listener. Đó là socket phía server mà `connect()` đã tạo sẵn (mục 5.1). Nó chưa có `struct socket` nên inode là 0. `ss -x` không có dòng này, vì `sk_diag_dump` bỏ qua socket có inode 0 ([diag.c L183-L196](https://github.com/torvalds/linux/blob/v6.8/net/unix/diag.c#L183-L196)). Client 2, đầu kia của kết nối đó, có peer `* 0` trong `ss`. Vì vậy `/proc/net/unix` có 8 dòng cho 7 fd, còn `ss` chỉ có 7.

`Send-Q` 768 của client 1 không phải số byte. Client đã gửi 5 byte, và 768 là truesize của skb chứa 5 byte đó. Mục 4.2 giải thích con số này.

## 3. Ba kiểu socket

Ba kiểu socket của `AF_UNIX` dùng chung một đường đi dữ liệu: mỗi lần gửi tạo skb và nối vào hàng đợi nhận của socket bên kia (mục 4). Chúng khác nhau ở cách kết nối và ở chỗ một lần đọc cắt dữ liệu. `SOCK_SEQPACKET` kết nối như `SOCK_STREAM` nhưng gửi và nhận bằng đúng hàm của `SOCK_DGRAM`: `unix_seqpacket_sendmsg` gọi `unix_dgram_sendmsg`, `unix_seqpacket_recvmsg` gọi `unix_dgram_recvmsg` ([af_unix.c L2307-L2334](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2307-L2334)).

<div align="center">

| | `SOCK_STREAM` | `SOCK_SEQPACKET` | `SOCK_DGRAM` |
|:---|:---|:---|:---|
| Kết nối | `listen()`, `accept()`, `connect()` | như stream | không cần. `sendto()` tới một địa chỉ, hoặc `connect()` để cố định bên nhận |
| Một lần đọc trả | byte của nhiều lần gửi nối nhau | đúng một message | đúng một message |
| Phần message không vừa bộ đệm | giữ lại cho lần đọc sau | bị bỏ, `MSG_TRUNC` | bị bỏ, `MSG_TRUNC` |
| Cỡ một lần gửi | không giới hạn, cắt thành nhiều skb | tối đa `SO_SNDBUF - 32` byte | tối đa `SO_SNDBUF - 32` byte |
| Khi bên kia đóng | `recv()` trả 0 | `recv()` trả 0 | không có EOF |

</div>

Ba kiểu cũng tính bộ nhớ theo cùng một quy tắc, và mục 3.2, 3.3 dựa vào quy tắc này. Mỗi lần gửi cấp ít nhất một skb. truesize của skb gồm dữ liệu, `struct sk_buff` và `skb_shared_info`, ít nhất 768 byte cho một datagram nhỏ trên kernel của lab. Nó được cộng vào `sk_wmem_alloc` của bên gửi cho tới khi bên nhận giải phóng skb. Khi tổng đó đạt `SO_SNDBUF`, bên gửi chặn hoặc nhận `EAGAIN`. Mục 4.2 tính các con số này.

### 3.1. Ranh giới message

Chương trình dưới đây cho một client UI gửi ba yêu cầu tới `scand` qua một `socketpair()` của từng kiểu, trước khi bên đọc bắt đầu đọc. Nó cho thấy chỗ `recv()` cắt dữ liệu, tác dụng của bộ đệm 4 byte và cờ `MSG_TRUNC`, cách đo cỡ message kế tiếp, một lần `send()` 0 byte, và lần `close()` của bên ghi:

<details>
<summary>Code</summary>

```cpp
// Three requests from a UI client to scand over a socketpair of each type:
// where recv() cuts the byte stream, what a short buffer, MSG_TRUNC, a
// zero-length send and the writer's close look like to the reader.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra boundaries.cpp -o boundaries && ./boundaries
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static const char* err_name(int e) {
    switch (e) {
    case EAGAIN: return "EAGAIN";
    case EINVAL: return "EINVAL";
    case ECONNREFUSED: return "ECONNREFUSED";
    case ECONNRESET: return "ECONNRESET";
    default: return "other";
    }
}

struct sock_type { int type; const char* name; };
static const sock_type types[] = {
    {SOCK_STREAM, "stream"}, {SOCK_DGRAM, "dgram"}, {SOCK_SEQPACKET, "seqpacket"}};
static const char* requests[] = {"scan /media/usb0", "status", "cancel 42"};

// Show a return value: the count, or -1 and the errno name.
static std::string ret_str(ssize_t n, int e) {
    if (n >= 0) return std::to_string(n);
    return std::string("-1 ") + err_name(e);
}

// recvmsg() into a buffer of 'len' bytes; returns the count, fills bytes and out flags.
static ssize_t recv_one(int fd, size_t len, int flags, std::string& bytes, int& out_flags, int& e) {
    char buf[64];
    iovec iov{buf, len};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    ssize_t n = recvmsg(fd, &msg, flags | MSG_DONTWAIT);
    e = errno;
    out_flags = msg.msg_flags;
    size_t copied = n < 0 ? 0 : (size_t(n) < len ? size_t(n) : len);
    bytes.assign(buf, copied);
    return n;
}

static void make_pair(int type, int sv[2]) {
    if (socketpair(AF_UNIX, type, 0, sv) != 0) { perror("socketpair"); _exit(1); }
}

static void send_requests(int fd) {
    for (const char* r : requests) send(fd, r, strlen(r), 0);
}

int main() {
    printf("writer: 3 send() calls queued before the first recv(): \"%s\" (%zu), \"%s\" (%zu), \"%s\" (%zu)\n",
           requests[0], strlen(requests[0]), requests[1], strlen(requests[1]),
           requests[2], strlen(requests[2]));
    printf("reader: recvmsg(..., MSG_DONTWAIT) until it fails\n\n");

    printf("[1] 64-byte buffer, flags 0\n");
    printf("%-10s %-4s %-10s %s\n", "type", "call", "ret", "bytes");
    for (const auto& t : types) {
        int sv[2];
        make_pair(t.type, sv);
        send_requests(sv[0]);
        for (int call = 1;; ++call) {
            std::string bytes; int fl, e;
            ssize_t n = recv_one(sv[1], 64, 0, bytes, fl, e);
            printf("%-10s %-4d %-10s %s\n", t.name, call, ret_str(n, e).c_str(),
                   n > 0 ? ("\"" + bytes + "\"").c_str() : "-");
            if (n < 0) break;
        }
        close(sv[0]); close(sv[1]);
    }

    printf("\n[2] first recv with a 4-byte buffer, then a 64-byte recv\n");
    printf("%-10s %-9s %-4s %-9s %-7s %-6s %s\n", "type", "flags_in", "ret", "copied", "TRUNC", "next", "next bytes");
    for (int in_flags : {0, int(MSG_TRUNC)}) {
        for (const auto& t : types) {
            int sv[2];
            make_pair(t.type, sv);
            send_requests(sv[0]);
            std::string bytes, next; int fl, fl2, e, e2;
            ssize_t n = recv_one(sv[1], 4, in_flags, bytes, fl, e);
            ssize_t m = recv_one(sv[1], 64, 0, next, fl2, e2);
            printf("%-10s %-9s %-4s %-9s %-7s %-6s \"%s\"\n", t.name, in_flags ? "MSG_TRUNC" : "0",
                   ret_str(n, e).c_str(), ("\"" + bytes + "\"").c_str(),
                   (fl & MSG_TRUNC) ? "set" : "clear", ret_str(m, e2).c_str(), next.c_str());
            close(sv[0]); close(sv[1]);
        }
    }

    printf("\n[3] sizing the next message before reading it\n");
    printf("%-10s %-28s %s\n", "type", "recv(NULL,0,PEEK|TRUNC)", "ioctl(FIONREAD)");
    for (const auto& t : types) {
        int sv[2];
        make_pair(t.type, sv);
        send_requests(sv[0]);
        ssize_t n = recv(sv[1], nullptr, 0, MSG_PEEK | MSG_TRUNC | MSG_DONTWAIT);
        int e = errno;
        int avail = -1;
        ioctl(sv[1], FIONREAD, &avail);
        printf("%-10s %-28s %d\n", t.name, ret_str(n, e).c_str(), avail);
        close(sv[0]); close(sv[1]);
    }

    printf("\n[4] zero-length send(), then \"status\", then the writer closes\n");
    printf("%-10s %-9s %-4s %-12s %-8s %s\n", "type", "step", "sent", "reader recv", "FIONREAD", "poll revents");
    for (const auto& t : types) {
        int sv[2];
        make_pair(t.type, sv);
        auto show_reader = [&](const char* step, const std::string& sent) {
            int avail = -1;
            ioctl(sv[1], FIONREAD, &avail);
            pollfd p{sv[1], POLLIN | POLLRDHUP, 0};
            poll(&p, 1, 0);
            std::string ev;
            if (p.revents & POLLIN) ev += "IN ";
            if (p.revents & POLLHUP) ev += "HUP ";
            if (p.revents & POLLRDHUP) ev += "RDHUP ";
            if (ev.empty()) ev = "- ";
            ev.pop_back();
            std::string bytes; int fl, e;
            ssize_t n = recv_one(sv[1], 64, 0, bytes, fl, e);
            std::string rs = ret_str(n, e);
            if (n > 0) rs += " \"" + bytes + "\"";
            printf("%-10s %-9s %-4s %-12s %-8d %s\n", t.name, step, sent.c_str(), rs.c_str(),
                   avail, ev.c_str());
        };
        ssize_t r = send(sv[0], "", 0, 0);
        show_reader("send 0", ret_str(r, errno));
        r = send(sv[0], "status", 6, 0);
        show_reader("send 6", ret_str(r, errno));
        close(sv[0]);
        show_reader("close", "-");
        close(sv[1]);
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra boundaries.cpp -o boundaries && ./boundaries
# -> writer: 3 send() calls queued before the first recv(): "scan /media/usb0" (16), "status" (6), "cancel 42" (9)
# -> reader: recvmsg(..., MSG_DONTWAIT) until it fails
# ->
# -> [1] 64-byte buffer, flags 0
# -> type       call ret        bytes
# -> stream     1    31         "scan /media/usb0statuscancel 42"
# -> stream     2    -1 EAGAIN  -
# -> dgram      1    16         "scan /media/usb0"
# -> dgram      2    6          "status"
# -> dgram      3    9          "cancel 42"
# -> dgram      4    -1 EAGAIN  -
# -> seqpacket  1    16         "scan /media/usb0"
# -> seqpacket  2    6          "status"
# -> seqpacket  3    9          "cancel 42"
# -> seqpacket  4    -1 EAGAIN  -
# ->
# -> [2] first recv with a 4-byte buffer, then a 64-byte recv
# -> type       flags_in  ret  copied    TRUNC   next   next bytes
# -> stream     0         4    "scan"    clear   27     " /media/usb0statuscancel 42"
# -> dgram      0         4    "scan"    set     6      "status"
# -> seqpacket  0         4    "scan"    set     6      "status"
# -> stream     MSG_TRUNC 4    "scan"    clear   27     " /media/usb0statuscancel 42"
# -> dgram      MSG_TRUNC 16   "scan"    set     6      "status"
# -> seqpacket  MSG_TRUNC 16   "scan"    set     6      "status"
# ->
# -> [3] sizing the next message before reading it
# -> type       recv(NULL,0,PEEK|TRUNC)      ioctl(FIONREAD)
# -> stream     0                            31
# -> dgram      16                           16
# -> seqpacket  16                           31
# ->
# -> [4] zero-length send(), then "status", then the writer closes
# -> type       step      sent reader recv  FIONREAD poll revents
# -> stream     send 0    0    -1 EAGAIN    0        -
# -> stream     send 6    6    6 "status"   6        IN
# -> stream     close     -    0            0        IN HUP RDHUP
# -> dgram      send 0    0    0            0        IN
# -> dgram      send 6    6    6 "status"   6        IN
# -> dgram      close     -    -1 EAGAIN    0        -
# -> seqpacket  send 0    0    0            0        IN
# -> seqpacket  send 6    6    6 "status"   6        IN
# -> seqpacket  close     -    0            0        IN HUP RDHUP
```

</details>

Kết quả của khối [1] và [2] đến từ hai vòng đọc khác nhau trong kernel:

- **Stream đọc liên tiếp qua nhiều skb.** `unix_stream_read_generic` lặp qua hàng đợi và chép `min(độ dài còn lại của skb, chỗ trống trong bộ đệm)` từ mỗi skb ([L2767](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2767), [L2804-L2811](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2804-L2811)). Ba lần gửi 16, 6, 9 byte ra một lần đọc 31 byte. Với bộ đệm 4 byte, kernel ghi số byte đã đọc vào `UNIXCB(skb).consumed` và giữ skb lại, nên lần đọc sau nhận 27 byte còn lại.
- **Datagram và seqpacket lấy đúng một skb mỗi lần.** `__unix_dgram_recvmsg` lấy skb đầu hàng đợi và chép tối đa độ dài của nó. Bộ đệm nhỏ hơn message thì kernel bật `MSG_TRUNC` trong `msg_flags` và giải phóng skb dù mới chép một phần ([L2407-L2410](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2407-L2410), [L2453](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2453)). 12 byte còn lại của `"scan /media/usb0"` mất hẳn.
- **`MSG_TRUNC` trong tham số `flags` của `recv()` có nghĩa khác: `recv()` trả độ dài thật của message.** Datagram và seqpacket trả 16 dù chỉ chép 4 byte ([L2448](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2448)). Stream bỏ qua cờ này.

Khối [3] là hai cách đo cỡ message trước khi đọc, và chúng không cho cùng kết quả:

<div align="center">

| Cách đo | Stream | Datagram | Seqpacket |
|:---|---:|---:|---:|
| `recv(fd, NULL, 0, MSG_PEEK \| MSG_TRUNC)` | 0 | 16 | 16 |
| `ioctl(FIONREAD)` | 31 | 16 | 31 |

</div>

`FIONREAD` (cùng số với `SIOCINQ`) gọi `unix_inq_len`. Hàm này cộng độ dài mọi skb trong hàng đợi cho cả `SOCK_STREAM` lẫn `SOCK_SEQPACKET`, và chỉ trả độ dài skb đầu cho `SOCK_DGRAM` ([L2970-L2992](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2970-L2992)). Code cấp bộ đệm cho seqpacket theo `FIONREAD` nhận một số lớn hơn message kế tiếp. Muốn biết cỡ đúng một message thì dùng `MSG_PEEK | MSG_TRUNC`.

Khối [4] cho thấy một message rỗng và EOF trả cùng giá trị trên seqpacket:

- **Stream `send()` 0 byte không gửi gì.** `unix_stream_sendmsg` tạo skb trong vòng `while (sent < len)`, vòng này không chạy khi `len` bằng 0 ([L2215](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2215)).
- **Datagram và seqpacket gửi một skb rỗng.** Bên đọc thấy `POLLIN` và `recv()` trả 0.
- **Khi bên ghi đóng**, `unix_release_sock` bật `SHUTDOWN_MASK` ở socket bên kia, nhưng chỉ cho stream và seqpacket ([L638-L648](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L638-L648)). `recv()` trả 0 và `poll()` báo `IN HUP RDHUP`. Với seqpacket, giá trị 0 giống hệt message rỗng ở trên. Chỉ `poll()` phân biệt được: message rỗng cho `IN`, EOF cho `IN HUP RDHUP`.
- **Datagram không có EOF.** Với `SOCK_DGRAM`, `unix_release_sock` không đặt `sk_shutdown` hay `sk_err` cho socket bên kia ([L638-L648](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L638-L648)). Vì vậy `recv()` không chặn nhận `EAGAIN` mãi, còn `recv()` chặn chờ tới khi có datagram khác tới.

Phép tính trong output:

```bash
python3 -c 'print(16+6+9, 31-4)'
# -> 31 27
```

Cách `recv()` báo kết quả trên socket mạng nằm ở [receive.md mục 2](../../../../network/socket/receive/receive.md#2-thứ-recv-trả-về). Điểm khác của Unix socket là bảng `FIONREAD` ở trên và message rỗng của seqpacket.

### 3.2. Hàng đợi của SOCK_DGRAM

Unix datagram không làm mất message. Khi không còn chỗ, kernel từ chối bên gửi bằng `EAGAIN`, hoặc cho bên gửi ngủ nếu socket chặn. Đây là khác biệt lớn nhất với UDP, nơi datagram bị bỏ khi bộ đệm nhận đầy ([receive.md mục 3](../../../../network/socket/receive/receive.md#3-bộ-đệm-nhận)). Bên gửi gặp một trong hai giới hạn, giới hạn nào tới trước:

1. **Độ dài hàng đợi của bên nhận.** `unix_dgram_sendmsg` từ chối khi hàng đợi nhận đã có nhiều skb hơn `sk_max_ack_backlog`: `skb_queue_len > sk_max_ack_backlog`, phép so sánh `>` ([L226-L235](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L226-L235), [L2059-L2086](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2059-L2086)). Phép kiểm chạy trước khi nối skb vào, nên hàng đợi giới hạn `N` nhận được `N + 1` datagram. `sk_max_ack_backlog` được chép từ sysctl `net.unix.max_dgram_qlen` một lần, lúc socket bên nhận được tạo ([L981](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L981)). Sysctl này riêng cho từng network namespace, mặc định 10 ([L3540](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L3540)).
2. **Bộ đệm gửi của chính bên gửi.** Mỗi datagram là một skb tính vào `sk_wmem_alloc` của bên gửi cho tới khi bên nhận đọc nó. `sock_alloc_send_pskb` chỉ cấp skb mới khi tổng đó còn nhỏ hơn `sk_sndbuf` ([net/core/sock.c L2753-L2790](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L2753-L2790)). Một datagram 13 byte tốn 768 byte truesize (mục 4.2).

Khi bên nhận cũng có peer là chính bên gửi, như hai đầu `socketpair()`, giới hạn thứ nhất không áp dụng: điều kiện ở [L2059-L2061](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2059-L2061) chỉ xét hàng đợi khi `unix_peer(other) != sk`. Client chỉ `connect()` một chiều tới server vẫn gặp giới hạn này.

Chương trình dưới đây cho `scand` bind một socket datagram ở `/run/scand/notify.sock` rồi không đọc nữa. Các update agent gửi datagram `"progress NNNN"` 13 byte theo hai kiểu: một socket gửi mọi datagram, hoặc mỗi datagram một socket mới. Chương trình đo bên gửi chặn có và không có `SO_SNDTIMEO`, rồi lặp lại phép đếm trong một network namespace mới với sysctl đã đổi. Ở khối [3], `scand` đọc một datagram sau 1000 ms:

<details>
<summary>Code</summary>

```cpp
// scand binds a datagram socket at /run/scand/notify.sock and stops reading;
// update agents send numbered "progress NNNN" datagrams. Shows which limit
// stops the senders (receiver queue length or sender SO_SNDBUF), how a
// blocking sender waits, and that nothing queued is lost.
// Build and run (the netns part as root in a fresh network namespace):
//   sudo install -d -o lab -g lab -m 755 /run/scand
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread dgram_queue.cpp -o dgram_queue
//   ./dgram_queue && sudo unshare -n ./dgram_queue netns
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>
#include <linux/sockios.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static const char* notify_path = "/run/scand/notify.sock";
static const char* qlen_file = "/proc/sys/net/unix/max_dgram_qlen";

static const char* err_name(int e) {
    switch (e) {
    case 0: return "-";
    case EAGAIN: return "EAGAIN";
    case EMSGSIZE: return "EMSGSIZE";
    case ECONNREFUSED: return "ECONNREFUSED";
    default: return "other";
    }
}

static std::string read_qlen() {
    std::ifstream f(qlen_file);
    std::string v;
    f >> v;
    return v;
}

static double now_ms() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static sockaddr_un notify_addr() {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    strcpy(a.sun_path, notify_path);
    return a;
}

static int make_receiver() {
    sockaddr_un a = notify_addr();
    unlink(notify_path);
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0 || bind(fd, (sockaddr*)&a, sizeof a) != 0) { perror("receiver"); _exit(1); }
    return fd;
}

static int send_progress(int fd, int seq, int flags) {
    char msg[32];
    int len = snprintf(msg, sizeof msg, "progress %04d", seq);
    sockaddr_un a = notify_addr();
    return sendto(fd, msg, len, flags, (sockaddr*)&a, sizeof a) < 0 ? errno : 0;
}

static int outq(int fd) { int v = -1; ioctl(fd, SIOCOUTQ, &v); return v; }

struct fill_result { int accepted; int err; int sender_outq; int sndbuf; };

static int get_sndbuf(int fd) {
    int v = 0;
    socklen_t len = sizeof v;
    getsockopt(fd, SOL_SOCKET, SO_SNDBUF, &v, &len);
    return v;
}

// One sender socket sends until the first error; set_sndbuf 0 keeps the default.
static fill_result fill_one_socket(int first_seq, int set_sndbuf) {
    int s = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (set_sndbuf) setsockopt(s, SOL_SOCKET, SO_SNDBUF, &set_sndbuf, sizeof set_sndbuf);
    fill_result r{0, 0, 0, get_sndbuf(s)};
    while ((r.err = send_progress(s, first_seq + r.accepted, MSG_DONTWAIT)) == 0) ++r.accepted;
    r.sender_outq = outq(s);
    close(s);
    return r;
}

// Every datagram comes from a new sender socket (one agent per message).
static fill_result fill_new_sockets(int first_seq) {
    fill_result r{0, 0, 0, 0};
    for (;;) {
        int s = socket(AF_UNIX, SOCK_DGRAM, 0);
        r.sndbuf = get_sndbuf(s);
        r.err = send_progress(s, first_seq + r.accepted, MSG_DONTWAIT);
        r.sender_outq = outq(s);
        close(s);
        if (r.err) return r;
        ++r.accepted;
    }
}

struct drain_result { int count; int first; int last; int gaps; };

static drain_result drain(int fd) {
    drain_result d{0, -1, -1, 0};
    char buf[64];
    ssize_t n;
    while ((n = recv(fd, buf, sizeof buf - 1, MSG_DONTWAIT)) > 0) {
        buf[n] = 0;
        int seq = atoi(buf + 9);
        if (d.count == 0) d.first = seq;
        else if (seq != d.last + 1) ++d.gaps;
        d.last = seq;
        ++d.count;
    }
    return d;
}

static void print_fill_header() {
    printf("%-24s %-9s %-8s %-7s %-8s %-7s %-5s %-5s %s\n", "sender model", "SO_SNDBUF", "accepted",
           "error", "SIOCOUTQ", "drained", "first", "last", "gaps");
}

static void print_fill(const char* model, fill_result f, drain_result d) {
    printf("%-24s %-9d %-8d %-7s %-8d %-7d %-5d %-5d %d\n", model, f.sndbuf, f.accepted,
           err_name(f.err), f.sender_outq, d.count, d.first, d.last, d.gaps);
}

static void stats(const char* what, std::vector<double> v) {
    std::sort(v.begin(), v.end());
    printf("%s: runs %zu, median %.0f ms, min %.0f ms, max %.0f ms\n", what, v.size(),
           v[v.size() / 2], v.front(), v.back());
}

// Connected socketpair: each end is the other's peer. Count 1-byte datagrams.
static void count_socketpair() {
    int sv[2];
    socketpair(AF_UNIX, SOCK_DGRAM, 0, sv);
    int sndbuf = get_sndbuf(sv[0]);
    int sent = 0, truesize = 0, e = 0;
    for (;;) {
        if (send(sv[0], "x", 1, MSG_DONTWAIT) < 0) { e = errno; break; }
        if (++sent == 1) truesize = outq(sv[0]);
    }
    int expected = (int)std::ceil((double)sndbuf / truesize);
    printf("SO_SNDBUF %d, SIOCOUTQ after 1 datagram %d, after the last %d\n", sndbuf, truesize,
           outq(sv[0]));
    printf("accepted %d, then %s; expected ceil(%d / %d) = %d\n", sent, err_name(e), sndbuf,
           truesize, expected);
    close(sv[0]);
    close(sv[1]);
}

static void initial_netns() {
    printf("netns: initial  net.unix.max_dgram_qlen = %s\n", read_qlen().c_str());
    printf("receiver %s never reads; datagram \"progress NNNN\" = 13 bytes; MSG_DONTWAIT\n",
           notify_path);

    printf("\n[1] fill the receiver queue until the first error, then drain it\n");
    print_fill_header();
    int rx = make_receiver();
    fill_result f = fill_one_socket(1, 0);
    print_fill("one socket", f, drain(rx));
    f = fill_one_socket(1, 1 << 20);
    print_fill("one socket, 1 MiB asked", f, drain(rx));
    f = fill_new_sockets(1);
    print_fill("new socket per datagram", f, drain(rx));

    printf("\n[2] blocking sendto() with SO_SNDTIMEO 300 ms, queue full (filled as above)\n");
    fill_new_sockets(1);
    std::vector<double> waits;
    for (int run = 1; run <= 5; ++run) {
        int s = socket(AF_UNIX, SOCK_DGRAM, 0);
        timeval tv{0, 300000};
        setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        double t0 = now_ms();
        int e = send_progress(s, 9000 + run, 0);
        double ms = now_ms() - t0;
        waits.push_back(ms);
        printf("run %d: sendto -> %s after %.0f ms\n", run, err_name(e), ms);
        close(s);
    }
    stats("SO_SNDTIMEO 300 ms", waits);

    printf("\n[3] blocking sendto() without timeout; scand reads one datagram after 1000 ms\n");
    std::vector<double> wakes;
    for (int run = 1; run <= 5; ++run) {
        int s = socket(AF_UNIX, SOCK_DGRAM, 0);
        double t0 = now_ms();
        std::thread reader([rx] {
            usleep(1000 * 1000);
            char buf[64];
            recv(rx, buf, sizeof buf, 0);
        });
        int e = send_progress(s, 9100 + run, 0);
        double ms = now_ms() - t0;
        reader.join();
        wakes.push_back(ms);
        printf("run %d: sendto -> %s after %.0f ms\n", run, e ? err_name(e) : "13 bytes", ms);
        close(s);
    }
    stats("woken by one recv", wakes);
    drain_result d = drain(rx);
    printf("after [2] and [3]: drained %d, first %d, last %d\n", d.count, d.first, d.last);
    close(rx);
    unlink(notify_path);

    printf("\n[4] connected socketpair(SOCK_DGRAM), 1-byte datagrams, MSG_DONTWAIT, nobody reads\n");
    count_socketpair();
}

static void print_netns_row(const char* receiver, fill_result f, drain_result d) {
    printf("%-30s %-11s %-8d %-7s %-7d %-5d %-5d %d\n", receiver, read_qlen().c_str(), f.accepted,
           err_name(f.err), d.count, d.first, d.last, d.gaps);
}

static void fresh_netns() {
    printf("netns: fresh (unshare -n)  net.unix.max_dgram_qlen = %s\n", read_qlen().c_str());
    printf("[5] queue length is taken when the receiver socket is created (new socket per datagram)\n");
    printf("%-30s %-11s %-8s %-7s %-7s %-5s %-5s %s\n", "receiver", "sysctl now", "accepted",
           "error", "drained", "first", "last", "gaps");
    int rx_a = make_receiver();
    fill_result f = fill_new_sockets(1);
    print_netns_row("created, sysctl unchanged", f, drain(rx_a));
    close(rx_a);

    int rx_b = make_receiver();
    std::ofstream(qlen_file) << "4\n";
    f = fill_new_sockets(1);
    print_netns_row("created, then sysctl set to 4", f, drain(rx_b));
    close(rx_b);

    int rx_c = make_receiver();
    f = fill_new_sockets(1);
    print_netns_row("created after the change", f, drain(rx_c));
    close(rx_c);
    unlink(notify_path);

    printf("[6] connected socketpair(SOCK_DGRAM) in this netns, sysctl %s, 1-byte datagrams\n",
           read_qlen().c_str());
    count_socketpair();
}

int main(int argc, char** argv) {
    if (argc > 1 && strcmp(argv[1], "netns") == 0) fresh_netns();
    else initial_netns();
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
sudo install -d -o lab -g lab -m 755 /run/scand
g++ -std=c++17 -O2 -Wall -Wextra -pthread dgram_queue.cpp -o dgram_queue
./dgram_queue && sudo unshare -n ./dgram_queue netns
# -> netns: initial  net.unix.max_dgram_qlen = 512
# -> receiver /run/scand/notify.sock never reads; datagram "progress NNNN" = 13 bytes; MSG_DONTWAIT
# ->
# -> [1] fill the receiver queue until the first error, then drain it
# -> sender model             SO_SNDBUF accepted error   SIOCOUTQ drained first last  gaps
# -> one socket               212992    278      EAGAIN  213504   278     1     278   0
# -> one socket, 1 MiB asked  425984    513      EAGAIN  393984   513     1     513   0
# -> new socket per datagram  212992    513      EAGAIN  0        513     1     513   0
# ->
# -> [2] blocking sendto() with SO_SNDTIMEO 300 ms, queue full (filled as above)
# -> run 1: sendto -> EAGAIN after 302 ms
# -> run 2: sendto -> EAGAIN after 304 ms
# -> run 3: sendto -> EAGAIN after 304 ms
# -> run 4: sendto -> EAGAIN after 304 ms
# -> run 5: sendto -> EAGAIN after 304 ms
# -> SO_SNDTIMEO 300 ms: runs 5, median 304 ms, min 302 ms, max 304 ms
# ->
# -> [3] blocking sendto() without timeout; scand reads one datagram after 1000 ms
# -> run 1: sendto -> 13 bytes after 1001 ms
# -> run 2: sendto -> 13 bytes after 1000 ms
# -> run 3: sendto -> 13 bytes after 1001 ms
# -> run 4: sendto -> 13 bytes after 1001 ms
# -> run 5: sendto -> 13 bytes after 1000 ms
# -> woken by one recv: runs 5, median 1001 ms, min 1000 ms, max 1001 ms
# -> after [2] and [3]: drained 513, first 6, last 9105
# ->
# -> [4] connected socketpair(SOCK_DGRAM), 1-byte datagrams, MSG_DONTWAIT, nobody reads
# -> SO_SNDBUF 212992, SIOCOUTQ after 1 datagram 768, after the last 213504
# -> accepted 278, then EAGAIN; expected ceil(212992 / 768) = 278
# -> netns: fresh (unshare -n)  net.unix.max_dgram_qlen = 10
# -> [5] queue length is taken when the receiver socket is created (new socket per datagram)
# -> receiver                       sysctl now  accepted error   drained first last  gaps
# -> created, sysctl unchanged      10          11       EAGAIN  11      1     11    0
# -> created, then sysctl set to 4  4           11       EAGAIN  11      1     11    0
# -> created after the change       4           5        EAGAIN  5       1     5     0
# -> [6] connected socketpair(SOCK_DGRAM) in this netns, sysctl 4, 1-byte datagrams
# -> SO_SNDBUF 212992, SIOCOUTQ after 1 datagram 768, after the last 213504
# -> accepted 278, then EAGAIN; expected ceil(212992 / 768) = 278
```

</details>

Các phép tính trong output:

```bash
python3 - <<'EOF'
import math
print(math.ceil(212992 / 768), 278 * 768, 512 + 1, 10 + 1, 4 + 1)
print(2 * min(1 << 20, 212992), math.ceil(425984 / 768), 513 * 768)
print(513 - 5 + 5)
EOF
# -> 278 213504 513 11 5
# -> 425984 555 393984
# -> 513
```

<div align="center">

| Đầu vào đổi | Số datagram nhận | Giới hạn gặp | Dòng source quyết định |
|:---|---:|:---|:---|
| một socket gửi, `SO_SNDBUF` mặc định 212992 | 278 | bộ đệm gửi: `⌈212992 / 768⌉` | [sock.c L2771](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L2771) |
| một socket gửi, `SO_SNDBUF` 1 MiB (kernel chặn ở `wmem_max` 212992 rồi nhân đôi thành 425984, mục 3.3) | 513 | hàng đợi nhận: 512 + 1 | [af_unix.c L231-L235](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L231-L235) |
| mỗi datagram một socket mới | 513 | hàng đợi nhận | như trên |
| namespace mới, sysctl 10 | 11 | hàng đợi nhận: 10 + 1 | [L3540](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L3540) |
| socket nhận tạo trước khi đổi sysctl thành 4 | 11 | giá trị cũ đã chép vào socket | [L981](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L981) |
| socket nhận tạo sau khi đổi sysctl thành 4 | 5 | 4 + 1 | [L981](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L981) |
| `socketpair()` đã nối, sysctl 512 hay 4 | 278 | chỉ bộ đệm gửi | [L2059-L2061](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2059-L2061) |

</div>

Ba kết quả cần nhớ:

- **Một client gửi liên tục gặp `SO_SNDBUF` của chính nó trước, ở 278 datagram, không phải ở 513.** Datagram 13 byte vẫn tốn 768 byte bộ nhớ, nên 212992 byte chỉ đủ cho 278 datagram. Tăng `max_dgram_qlen` không giúp client này.
- **Không datagram nào mất.** Cột `drained`, `first`, `last` và `gaps` cho thấy mọi datagram đã được nhận đều tới đủ và đúng thứ tự. Dòng cuối của khối [3] cũng vậy: khối [3] đọc 5 datagram đầu (1-5) và gửi thêm 5 (9101-9105), nên hàng đợi vẫn có 513 - 5 + 5 = 513 datagram, bắt đầu từ 6.
- **Bên gửi chặn được đánh thức bởi bên đọc, không phải bởi timer.** Ở khối [3], `__unix_dgram_recvmsg` lấy một skb ra rồi đánh thức hàng chờ `peer_wait` ([L2394-L2397](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2394-L2397)), và `sendto()` xong sau 1000-1001 ms, đúng lúc bên đọc đọc. Ở khối [2], `SO_SNDTIMEO` 300 ms hết hạn sau 302-304 ms (5 lần, trung vị 304 ms). Phần dư 2-4 ms khớp với cách timer của kernel làm tròn thời điểm hết hạn lên để không bao giờ chạy sớm ([calc_index, kernel/time/timer.c L516-L530](https://github.com/torvalds/linux/blob/v6.8/kernel/time/timer.c#L516-L530)).

Kernel trong VM có `CONFIG_HZ=1000`, tức mỗi jiffy 1 ms. Mục 5.2 và mục 7.3 dùng lại con số này:

```bash
grep '^CONFIG_HZ=' /boot/config-$(uname -r)
# -> CONFIG_HZ=1000
```

Giá trị 512 trong máy đo không phải mặc định của kernel. Một network namespace mới có 10 (khối [5]). Không file sysctl nào đặt nó. PID 1 tự ghi 512 lúc boot, trong hàm `bump_unix_max_dgram_qlen` của systemd, và chỉ ghi khi giá trị hiện tại nhỏ hơn ([src/core/main.c L1375-L1396](https://github.com/systemd/systemd/blob/v255.4/src/core/main.c#L1375-L1396), hằng số ở [src/basic/constants.h L53-L54](https://github.com/systemd/systemd/blob/v255.4/src/basic/constants.h#L53-L54)). Script dưới đây tìm nguồn của con số này:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Where net.unix.max_dgram_qlen = 512 comes from: no sysctl file sets it, the
# string lives in PID 1 (systemd). Run: bash qlen_origin.sh
sysctl net.unix.max_dgram_qlen
grep -rs max_dgram_qlen /etc/sysctl.d /usr/lib/sysctl.d /run/sysctl.d /etc/sysctl.conf ||
    echo "no sysctl.d or sysctl.conf line mentions max_dgram_qlen"
dpkg-query -W -f='${Package} ${Version}\n' systemd
strings /usr/lib/systemd/systemd | grep -i max_dgram
echo "PID 1 journal lines of this boot: $(sudo journalctl -b _PID=1 -o cat | wc -l), mentioning dgram: $(sudo journalctl -b _PID=1 -o cat | grep -ci dgram)"
```

</details>

<details>
<summary>Output</summary>

```bash
bash qlen_origin.sh
# -> net.unix.max_dgram_qlen = 512
# -> no sysctl.d or sysctl.conf line mentions max_dgram_qlen
# -> systemd 255.4-1ubuntu8.18
# -> net/unix/max_dgram_qlen
# -> /proc/sys/net/unix/max_dgram_qlen
# -> bump_unix_max_dgram_qlen
# -> PID 1 journal lines of this boot: 554, mentioning dgram: 0
```

</details>

> **Namespace tạo sau lúc boot không được systemd nâng giá trị.** Một service chạy với `PrivateNetwork=` hay một container có network namespace riêng thấy `max_dgram_qlen` bằng 10. Socket datagram của nó nhận tối đa 11 datagram chưa đọc từ các client khác nhau.

### 3.3. Giới hạn kích thước message

Một lần gửi trên `SOCK_DGRAM` hay `SOCK_SEQPACKET` không được dài quá `sk_sndbuf - 32` byte. `unix_dgram_sendmsg` kiểm điều này trước khi cấp phát gì và trả `EMSGSIZE` ([af_unix.c L1946-L1948](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1946-L1948)). Số 32 là hằng số viết thẳng trong source. `SO_SNDBUF` không lưu đúng giá trị truyền vào: kernel lấy `min(val, net.core.wmem_max)` rồi nhân đôi ([net/core/sock.c L1226-L1241](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L1226-L1241)).

Chương trình dưới đây gửi đúng `SO_SNDBUF - 32` byte rồi thêm một byte trên một `socketpair()` mới cho mỗi dòng, với ba giá trị `SO_SNDBUF`. Dòng cuối gửi 1 MiB trên stream:

<details>
<summary>Code</summary>

```cpp
// The largest message a UI client can send to scand in one datagram or
// seqpacket send(): SO_SNDBUF - 32 bytes. Shows how SO_SNDBUF is stored, and
// that a stream socket has no such limit (a large send() is cut short instead).
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra msg_size.cpp -o msg_size && ./msg_size
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>
#include <linux/sockios.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

static const char* err_name(int e) {
    switch (e) {
    case EAGAIN: return "EAGAIN";
    case EMSGSIZE: return "EMSGSIZE";
    case ENOBUFS: return "ENOBUFS";
    case ENOMEM: return "ENOMEM";
    default: return "other";
    }
}

static std::string ret_str(ssize_t n, int e) {
    if (n >= 0) return std::to_string(n);
    return std::string("-1 ") + err_name(e);
}

static std::string read_sysctl(const char* path) {
    std::ifstream f(path);
    std::string v;
    f >> v;
    return v;
}

static int get_sndbuf(int fd) {
    int v = 0;
    socklen_t len = sizeof v;
    getsockopt(fd, SOL_SOCKET, SO_SNDBUF, &v, &len);
    return v;
}

static std::vector<char> buf(1 << 20, 'x');

// One send() of 'len' bytes on a fresh socketpair, then one recv() of up to 1 MiB.
static void row(int type, const char* type_name, int set_sndbuf, int delta) {
    int sv[2];
    socketpair(AF_UNIX, type, 0, sv);
    if (set_sndbuf > 0) setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &set_sndbuf, sizeof set_sndbuf);
    int sndbuf = get_sndbuf(sv[0]);
    size_t len = sndbuf - 32 + delta;
    ssize_t n = send(sv[0], buf.data(), len, MSG_DONTWAIT);
    std::string sent = ret_str(n, errno);
    std::string got = "-";
    if (n > 0) got = ret_str(recv(sv[1], buf.data(), buf.size(), MSG_DONTWAIT), errno);
    printf("%-10s %-10s %-9d %-14s %-7zu %-12s %s\n", type_name,
           set_sndbuf ? std::to_string(set_sndbuf).c_str() : "default", sndbuf,
           delta ? "SO_SNDBUF - 31" : "SO_SNDBUF - 32", len, sent.c_str(), got.c_str());
    close(sv[0]);
    close(sv[1]);
}

int main() {
    printf("net.core.wmem_default = %s, net.core.wmem_max = %s\n",
           read_sysctl("/proc/sys/net/core/wmem_default").c_str(),
           read_sysctl("/proc/sys/net/core/wmem_max").c_str());
    printf("one send(MSG_DONTWAIT) on a fresh socketpair, then one recv() into a 1 MiB buffer\n\n");
    printf("%-10s %-10s %-9s %-14s %-7s %-12s %s\n", "type", "setsockopt", "read back",
           "send length", "bytes", "send ret", "recv ret");
    for (int set : {0, 4096, 1 << 20}) {
        row(SOCK_DGRAM, "dgram", set, 0);
        row(SOCK_DGRAM, "dgram", set, 1);
        row(SOCK_SEQPACKET, "seqpacket", set, 0);
        row(SOCK_SEQPACKET, "seqpacket", set, 1);
    }

    printf("\nstream: one send() of 1048576 bytes with MSG_DONTWAIT, nobody reads\n");
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    ssize_t n = send(sv[0], buf.data(), buf.size(), MSG_DONTWAIT);
    std::string sent = ret_str(n, errno);
    int outq = 0, inq = 0;
    ioctl(sv[0], SIOCOUTQ, &outq);
    ioctl(sv[1], SIOCINQ, &inq);
    ssize_t again = send(sv[0], buf.data(), buf.size(), MSG_DONTWAIT);
    std::string sent2 = ret_str(again, errno);
    printf("SO_SNDBUF %d, send ret %s, writer SIOCOUTQ %d, reader SIOCINQ %d, next send ret %s\n",
           get_sndbuf(sv[0]), sent.c_str(), outq, inq, sent2.c_str());
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra msg_size.cpp -o msg_size && ./msg_size
# -> net.core.wmem_default = 212992, net.core.wmem_max = 212992
# -> one send(MSG_DONTWAIT) on a fresh socketpair, then one recv() into a 1 MiB buffer
# ->
# -> type       setsockopt read back send length    bytes   send ret     recv ret
# -> dgram      default    212992    SO_SNDBUF - 32 212960  212960       212960
# -> dgram      default    212992    SO_SNDBUF - 31 212961  -1 EMSGSIZE  -
# -> seqpacket  default    212992    SO_SNDBUF - 32 212960  212960       212960
# -> seqpacket  default    212992    SO_SNDBUF - 31 212961  -1 EMSGSIZE  -
# -> dgram      4096       8192      SO_SNDBUF - 32 8160    8160         8160
# -> dgram      4096       8192      SO_SNDBUF - 31 8161    -1 EMSGSIZE  -
# -> seqpacket  4096       8192      SO_SNDBUF - 32 8160    8160         8160
# -> seqpacket  4096       8192      SO_SNDBUF - 31 8161    -1 EMSGSIZE  -
# -> dgram      1048576    425984    SO_SNDBUF - 32 425952  425952       425952
# -> dgram      1048576    425984    SO_SNDBUF - 31 425953  -1 EMSGSIZE  -
# -> seqpacket  1048576    425984    SO_SNDBUF - 32 425952  425952       425952
# -> seqpacket  1048576    425984    SO_SNDBUF - 31 425953  -1 EMSGSIZE  -
# ->
# -> stream: one send() of 1048576 bytes with MSG_DONTWAIT, nobody reads
# -> SO_SNDBUF 212992, send ret 219264, writer SIOCOUTQ 222720, reader SIOCINQ 219264, next send ret -1 EAGAIN
```

</details>

```bash
python3 - <<'EOF'
print(212992 - 32, 2 * 4096, 8192 - 32, 2 * min(1 << 20, 212992), 425984 - 32)
print((212992 >> 1) - 64, (4096 - 320) + 32768, (4096 - 320) + 256 + 320 + 32768)
print([k for k in range(10) if k * 37120 < 212992], 6 * 36544, 6 * 37120)
EOF
# -> 212960 8192 8160 425984 425952
# -> 106432 36544 37120
# -> [0, 1, 2, 3, 4, 5] 219264 222720
```

<div align="center">

| `SO_SNDBUF` đặt vào | Đọc lại | Message lớn nhất | Một byte nữa |
|:---|---:|---:|:---|
| mặc định | 212992 | 212960 | `EMSGSIZE` |
| 4096 | 8192 | 8160 | `EMSGSIZE` |
| 1048576 | 425984 (gấp đôi `wmem_max`) | 425952 | `EMSGSIZE` |

</div>

Bên nhận đọc trọn 212960 byte trong một lần `recv()`. Bên nhận không kiểm `sk_rcvbuf`, vì skb Unix chỉ tính vào bộ nhớ của bên gửi: `sock_alloc_send_pskb` gọi `skb_set_owner_w` cho socket gửi ([net/core/sock.c L2786](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L2786)), và `af_unix.c` không gọi `skb_set_owner_r` (mục 4.1). Muốn message lớn hơn 425952 byte thì phải nâng `net.core.wmem_max`, hoặc dùng `SO_SNDBUFFORCE`, tùy chọn bỏ qua `wmem_max` nhưng cần `CAP_NET_ADMIN` ([net/core/sock.c L1245-L1256](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L1245-L1256)).

Stream không có `EMSGSIZE`. `unix_stream_sendmsg` cắt dữ liệu thành các skb, mỗi skb tối đa `min((sk_sndbuf >> 1) - 64, SKB_MAX_HEAD(0) + UNIX_SKB_FRAGS_SZ)` byte ([L2223-L2235](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2223-L2235)). `SKB_MAX_HEAD(0)` = 4096 - 320 = 3776 là phần đầu lớn nhất vừa một page, sau khi trừ 320 byte `SKB_DATA_ALIGN(sizeof(struct skb_shared_info))` ([include/linux/skbuff.h L255-L267](https://github.com/torvalds/linux/blob/v6.8/include/linux/skbuff.h#L255-L267)), với 320 là cỡ in ở mục 4.2. `UNIX_SKB_FRAGS_SZ` = 32768 là phần page tối đa của một skb ([L2120](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2120)). Với `sk_sndbuf` 212992, giới hạn `(sk_sndbuf >> 1) - 64` = 106432 không chặn, nên mỗi skb chứa 3776 + 32768 = 36544 byte, truesize 36544 + 256 (`struct sk_buff`) + 320 = 37120. `sock_alloc_send_pskb` chỉ kiểm `sk_wmem_alloc < sk_sndbuf` trước khi cấp ([net/core/sock.c L2771](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L2771)). Sau 5 skb, tổng truesize là 185600, còn nhỏ hơn 212992, nên skb thứ sáu vẫn được cấp và tổng 222720 vượt `SO_SNDBUF`. Vì vậy một lần `send()` 1 MiB không chặn gửi được 6 skb, tức 219264 byte, rồi trả số byte đã gửi ([L2304](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2304)). Lần gửi sau nhận `EAGAIN`. Code gửi trên stream phải xử lý trường hợp gửi thiếu này, như với mọi socket stream ([send.md mục 2](../../../../network/socket/send/send.md#2-lúc-send-trả-về)).

### 3.4. Ranh giới do dữ liệu SCM

Mục 3.1 nói stream nối byte của nhiều lần gửi. Có ba ngoại lệ. Hai ngoại lệ đầu đến từ dữ liệu điều khiển (SCM) gắn vào skb, ngoại lệ thứ ba là byte `MSG_OOB`:

- **Credentials khác nhau.** skb mang pid, uid, gid của bên gửi khi lúc gửi, một trong hai bên đã bật `SO_PASSCRED` hay `SO_PASSPIDFD`, hoặc bên nhận còn là embryo (mục 6.3). Nếu bên đọc bật `SO_PASSCRED` lúc đọc, lần đọc dừng ở skb đầu tiên có credentials khác skb trước, theo comment "Never glue messages from different writers" ([L2742-L2752](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2742-L2752)).
- **skb mang fd.** Lần đọc dừng ngay sau skb có `SCM_RIGHTS` ([L2799-L2811](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2799-L2811)). Dữ liệu gửi trước fd vẫn bị nối vào trước nó.
- **Byte `MSG_OOB`.** Kernel của lab có `CONFIG_AF_UNIX_OOB=y` (dòng đầu của Output dưới đây). `send(..., MSG_OOB)` gửi byte cuối thành một skb riêng và đánh dấu nó là `oob_skb` của bên nhận ([L2123-L2171](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2123-L2171)). Lần đọc thường dừng trước skb đó, vì `manage_oob` không cho đi qua nó khi lần đọc đã chép được dữ liệu ([L2587-L2612](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2587-L2612)). Lần đọc thường kế tiếp bỏ qua byte đó, nên nó không bao giờ xuất hiện trong dòng dữ liệu thường.

Chương trình dưới đây ghi mọi thứ trước khi bên đọc gọi `recvmsg()` với bộ đệm 256 byte. Phần [1] cho process cha và một process con cùng ghi vào một fd socket, với `SO_PASSCRED` của bên đọc tắt, bật trước khi ghi, hoặc bật sau khi ghi. Hai dòng cuối của phần [1] cũng bật sau khi ghi, nhưng lần lượt cho bên ghi bật `SO_PASSCRED`, và cho hai bên ghi qua một kết nối tới `@scand.control` mà `scand` chưa `accept()`. Phần [2] gửi dữ liệu có và không có fd. Phần [3] gửi `"AB"`, rồi `"C"` với `MSG_OOB`, rồi `"DE"`:

<details>
<summary>Code</summary>

```cpp
// What makes one recvmsg() on a Unix stream socket stop before the buffer is
// full: a change of writer (only when the reader asked for credentials) and
// an fd passed with SCM_RIGHTS. All writes are queued before the first read.
// Part [1] also turns SO_PASSCRED on in the reader only after the writes when
// the writer's socket has SO_PASSCRED, and when the writes reach a connection
// of @scand.control that is not accepted yet. Part [3] sends one byte with
// MSG_OOB between normal data and shows what poll() and recv() report.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra scm_split.cpp -o scm_split && ./scm_split
#include <cerrno>
#include <climits>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static const char* err_name(int e) {
    switch (e) {
    case EAGAIN: return "EAGAIN";
    case EINVAL: return "EINVAL";
    default: return "other";
    }
}

static pid_t parent_pid, child_pid;

static std::string who(pid_t pid) {
    if (pid == parent_pid) return std::to_string(pid) + " (parent)";
    if (pid == child_pid) return std::to_string(pid) + " (child)";
    return std::to_string(pid);
}

// Send 'text' with an optional fd in SCM_RIGHTS.
static void send_text(int fd, const char* text, int pass_fd) {
    iovec iov{(void*)text, strlen(text)};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(int))];
    if (pass_fd >= 0) {
        msg.msg_control = ctl;
        msg.msg_controllen = sizeof ctl;
        cmsghdr* c = CMSG_FIRSTHDR(&msg);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &pass_fd, sizeof(int));
    }
    if (sendmsg(fd, &msg, 0) < 0) perror("sendmsg");
}

// recvmsg() into 256 bytes until EAGAIN; print bytes, credentials and fds of each read.
static void read_all(int fd, const char* row) {
    for (int call = 1;; ++call) {
        char buf[256];
        iovec iov{buf, sizeof buf};
        alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(ucred)) + CMSG_SPACE(4 * sizeof(int))];
        msghdr msg{};
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = ctl;
        msg.msg_controllen = sizeof ctl;
        ssize_t n = recvmsg(fd, &msg, MSG_DONTWAIT);
        if (n < 0) {
            printf("%-22s %-4d -1 %s\n", row, call, err_name(errno));
            return;
        }
        std::string control;
        for (cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
            if (c->cmsg_type == SCM_CREDENTIALS) {
                ucred u;
                memcpy(&u, CMSG_DATA(c), sizeof u);
                control += "SCM_CREDENTIALS pid " + who(u.pid) + " uid " + std::to_string(u.uid);
            } else if (c->cmsg_type == SCM_RIGHTS) {
                int count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
                control += "SCM_RIGHTS";
                for (int i = 0; i < count; ++i) {
                    int rfd;
                    memcpy(&rfd, CMSG_DATA(c) + i * sizeof(int), sizeof(int));
                    char link[PATH_MAX];
                    std::string proc = "/proc/self/fd/" + std::to_string(rfd);
                    ssize_t l = readlink(proc.c_str(), link, sizeof link - 1);
                    link[l < 0 ? 0 : l] = 0;
                    control += std::string(" fd -> ") + link;
                    close(rfd);
                }
            }
        }
        std::string bytes = "\"" + std::string(buf, n) + "\"";
        if (control.empty()) control = "-";
        printf("%-22s %-4d %-4zd %-31s %s\n", row, call, n, bytes.c_str(), control.c_str());
    }
}

static void set_passcred(int fd) {
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &one, sizeof one);
}

// Parent writes, then a forked child writes on the same socket fd.
static void two_writers(int fd) {
    send_text(fd, "parent: status", -1);
    child_pid = fork();
    if (child_pid == 0) {
        send_text(fd, "child: status", -1);
        _exit(0);
    }
    waitpid(child_pid, nullptr, 0);
}

// Abstract address @scand.control: a leading 0 byte, no terminating 0.
static socklen_t control_addr(sockaddr_un* a) {
    static const char name[] = "scand.control";
    *a = sockaddr_un{};
    a->sun_family = AF_UNIX;
    memcpy(a->sun_path + 1, name, sizeof name - 1);
    return offsetof(sockaddr_un, sun_path) + 1 + sizeof name - 1;
}

// Both writers write on a connected client before scand calls accept();
// scand turns SO_PASSCRED on in the accepted socket and reads.
static void before_accept(const char* row) {
    sockaddr_un a;
    socklen_t len = control_addr(&a);
    int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (bind(lfd, (sockaddr*)&a, len) != 0 || listen(lfd, 8) != 0) { perror("listen"); _exit(1); }
    int cfd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (connect(cfd, (sockaddr*)&a, len) != 0) { perror("connect"); _exit(1); }
    two_writers(cfd);
    int afd = accept(lfd, nullptr, nullptr);
    set_passcred(afd);
    read_all(afd, row);
    close(afd);
    close(cfd);
    close(lfd);
}

static std::string revents_name(short r) {
    std::string s;
    if (r & POLLIN) s += " IN";
    if (r & POLLOUT) s += " OUT";
    if (r & POLLPRI) s += " PRI";
    if (r & POLLERR) s += " ERR";
    if (r & POLLHUP) s += " HUP";
    return s.empty() ? "-" : s.substr(1);
}

static void oob_poll(int fd, const char* row, int step) {
    pollfd p{fd, POLLIN | POLLPRI, 0};
    int n = poll(&p, 1, 0);
    printf("%-22s %-4d %-4d %-31s %s\n", row, step, n, "-", revents_name(p.revents).c_str());
}

static void oob_recv(int fd, const char* row, int step, int flags) {
    char buf[64];
    ssize_t n = recv(fd, buf, sizeof buf, flags | MSG_DONTWAIT);
    if (n < 0) {
        printf("%-22s %-4d -1 %s\n", row, step, err_name(errno));
        return;
    }
    std::string bytes = "\"" + std::string(buf, n) + "\"";
    printf("%-22s %-4d %-4zd %-31s %s\n", row, step, n, bytes.c_str(), "-");
}

int main() {
    parent_pid = getpid();
    printf("[1] two writers share one stream socket fd: parent sends \"parent: status\" (14),\n");
    printf("    a forked child sends \"child: status\" (13); then one reader, recvmsg() of 256 bytes\n");
    printf("%-22s %-4s %-4s %-31s %s\n", "reader SO_PASSCRED", "read", "ret", "bytes", "control messages");
    for (int mode = 0; mode < 4; ++mode) {
        int sv[2];
        socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        if (mode == 1) set_passcred(sv[1]);
        if (mode == 3) set_passcred(sv[0]);
        two_writers(sv[0]);
        if (mode == 2 || mode == 3) set_passcred(sv[1]);
        const char* rows[] = {"off", "on before the writes", "on after the writes",
                              "on after, writer on"};
        read_all(sv[1], rows[mode]);
        close(sv[0]);
        close(sv[1]);
    }
    before_accept("on after, pre-accept()");
    printf("writer on: the writers' fd has SO_PASSCRED too; pre-accept(): the writers use a client\n");
    printf("of @scand.control before scand calls accept(), the reader is the accepted socket\n");

    int fd1 = open("/etc/hostname", O_RDONLY);
    int fd2 = open("/etc/fstab", O_RDONLY);
    printf("\n[2] SCM_RIGHTS on a stream socket, SO_PASSCRED off, recvmsg() of 256 bytes\n");
    printf("%-22s %-4s %-4s %-31s %s\n", "writes", "read", "ret", "bytes", "control messages");
    {
        int sv[2];
        socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        send_text(sv[0], "A", -1);
        send_text(sv[0], "B", fd1);
        send_text(sv[0], "C", -1);
        read_all(sv[1], "A, B+fd1, C");
        close(sv[0]);
        close(sv[1]);
    }
    {
        int sv[2];
        socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        send_text(sv[0], "A", fd1);
        send_text(sv[0], "B", fd2);
        read_all(sv[1], "A+fd1, B+fd2");
        close(sv[0]);
        close(sv[1]);
    }
    printf("fd1 = /etc/hostname, fd2 = /etc/fstab, opened by the writer; the reader prints readlink()\n");

    printf("\n[3] MSG_OOB on a stream socket, SO_PASSCRED off: the writer sends \"AB\", then \"C\" with\n");
    printf("    MSG_OOB, then \"DE\"; the reader polls IN|PRI (timeout 0) and recv()s 64 bytes, MSG_DONTWAIT\n");
    printf("%-22s %-4s %-4s %-31s %s\n", "call", "step", "ret", "bytes", "revents");
    {
        int sv[2];
        socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        send(sv[0], "AB", 2, 0);
        send(sv[0], "C", 1, MSG_OOB);
        send(sv[0], "DE", 2, 0);
        oob_poll(sv[1], "poll(IN|PRI)", 1);
        oob_recv(sv[1], "recv()", 2, 0);
        oob_recv(sv[1], "recv()", 3, 0);
        oob_recv(sv[1], "recv()", 4, 0);
        oob_recv(sv[1], "recv(MSG_OOB)", 5, MSG_OOB);
        oob_poll(sv[1], "poll(IN|PRI)", 6);
        close(sv[0]);
        close(sv[1]);
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
grep '^CONFIG_AF_UNIX_OOB=' /boot/config-$(uname -r)
g++ -std=c++17 -O2 -Wall -Wextra scm_split.cpp -o scm_split && ./scm_split
# -> CONFIG_AF_UNIX_OOB=y
# -> [1] two writers share one stream socket fd: parent sends "parent: status" (14),
# ->     a forked child sends "child: status" (13); then one reader, recvmsg() of 256 bytes
# -> reader SO_PASSCRED     read ret  bytes                           control messages
# -> off                    1    27   "parent: statuschild: status"   -
# -> off                    2    -1 EAGAIN
# -> on before the writes   1    14   "parent: status"                SCM_CREDENTIALS pid 1621 (parent) uid 1000
# -> on before the writes   2    13   "child: status"                 SCM_CREDENTIALS pid 1623 (child) uid 1000
# -> on before the writes   3    -1 EAGAIN
# -> on after the writes    1    27   "parent: statuschild: status"   SCM_CREDENTIALS pid 0 uid 65534
# -> on after the writes    2    -1 EAGAIN
# -> on after, writer on    1    14   "parent: status"                SCM_CREDENTIALS pid 1621 (parent) uid 1000
# -> on after, writer on    2    13   "child: status"                 SCM_CREDENTIALS pid 1625 (child) uid 1000
# -> on after, writer on    3    -1 EAGAIN
# -> on after, pre-accept() 1    14   "parent: status"                SCM_CREDENTIALS pid 1621 (parent) uid 1000
# -> on after, pre-accept() 2    13   "child: status"                 SCM_CREDENTIALS pid 1626 (child) uid 1000
# -> on after, pre-accept() 3    -1 EAGAIN
# -> writer on: the writers' fd has SO_PASSCRED too; pre-accept(): the writers use a client
# -> of @scand.control before scand calls accept(), the reader is the accepted socket
# ->
# -> [2] SCM_RIGHTS on a stream socket, SO_PASSCRED off, recvmsg() of 256 bytes
# -> writes                 read ret  bytes                           control messages
# -> A, B+fd1, C            1    2    "AB"                            SCM_RIGHTS fd -> /etc/hostname
# -> A, B+fd1, C            2    1    "C"                             -
# -> A, B+fd1, C            3    -1 EAGAIN
# -> A+fd1, B+fd2           1    1    "A"                             SCM_RIGHTS fd -> /etc/hostname
# -> A+fd1, B+fd2           2    1    "B"                             SCM_RIGHTS fd -> /etc/fstab
# -> A+fd1, B+fd2           3    -1 EAGAIN
# -> fd1 = /etc/hostname, fd2 = /etc/fstab, opened by the writer; the reader prints readlink()
# ->
# -> [3] MSG_OOB on a stream socket, SO_PASSCRED off: the writer sends "AB", then "C" with
# ->     MSG_OOB, then "DE"; the reader polls IN|PRI (timeout 0) and recv()s 64 bytes, MSG_DONTWAIT
# -> call                   step ret  bytes                           revents
# -> poll(IN|PRI)           1    1    -                               IN PRI
# -> recv()                 2    2    "AB"                            -
# -> recv()                 3    2    "DE"                            -
# -> recv()                 4    -1 EAGAIN
# -> recv(MSG_OOB)          5    -1 EINVAL
# -> poll(IN|PRI)           6    0    -                               -
```

</details>

<div align="center">

| Đầu vào đổi | Lần đọc 1 | Lần đọc 2 | Dòng source |
|:---|:---|:---|:---|
| hai bên ghi, `SO_PASSCRED` tắt | 27 byte của cả hai | `EAGAIN` | [L2742-L2752](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2742-L2752) không kiểm |
| hai bên ghi, `SO_PASSCRED` bật trước khi ghi | 14 byte, pid cha | 13 byte, pid con | [L1856-L1865](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1856-L1865), [L2742-L2745](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2742-L2745) |
| hai bên ghi, `SO_PASSCRED` bật sau khi ghi | 27 byte, pid 0, uid 65534 | `EAGAIN` | credentials gắn lúc gửi |
| như trên, bên ghi cũng bật `SO_PASSCRED` | 14 byte, pid cha | 13 byte, pid con | bên gửi có cờ, [L1844](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1844) |
| như trên, ghi trước `accept()` | 14 byte, pid cha | 13 byte, pid con | bên nhận là embryo, [L1846](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1846) |
| `A`, `B` kèm fd, `C` | `AB` và fd | `C` | [L2810-L2811](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2810-L2811) |
| `A` kèm fd1, `B` kèm fd2 | `A` và fd1 | `B` và fd2 | [L2810-L2811](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2810-L2811) |
| `AB`, `C` với `MSG_OOB`, `DE` | `AB` | `DE` | `manage_oob`, [L2597-L2608](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2597-L2608) |

</div>

Dòng thứ ba đáng chú ý. Credentials được gắn vào skb lúc gửi, trong `maybe_add_creds` ([L1856-L1865](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1856-L1865)). Ở dòng thứ ba không điều kiện nào của mục 6.3 đúng lúc ghi, nên hai skb đã nằm trong hàng đợi không có pid, và uid là `INVALID_UID` mà `scm_send` đặt sẵn ([include/net/scm.h L84-L85](https://github.com/torvalds/linux/blob/v6.8/include/net/scm.h#L84-L85)). Chúng bằng nhau nên bị nối lại. Bên đọc vẫn nhận `SCM_CREDENTIALS`, nhưng với pid 0 và uid 65534: `from_kuid_munged` đổi uid không có ánh xạ thành `overflowuid` ([include/net/scm.h L173-L180](https://github.com/torvalds/linux/blob/v6.8/include/net/scm.h#L173-L180), [kernel/user_namespace.c L455-L463](https://github.com/torvalds/linux/blob/v6.8/kernel/user_namespace.c#L455-L463)). Hai dòng kế tiếp có pid thật dù bên đọc bật sau, vì bên ghi có cờ, hoặc vì bên nhận còn là embryo lúc ghi. Server dùng credentials theo từng message phải bật `SO_PASSCRED` trước khi client gửi gì.

Hai dòng cuối là quy tắc cho giao thức truyền fd trên stream: fd đi cùng skb của lần gửi chứa nó, và lần đọc kết thúc ở skb đó. Bên đọc vẫn phải tự ghép khung message theo độ dài, như ở [anonymous_pipe.md mục 4.3](../pipe/types/anonymous_pipe/anonymous_pipe.md#43-đóng-khung-message), vì phần dữ liệu trước fd có thể nằm chung một lần đọc với nó.

Phần [3] cho thấy byte `MSG_OOB`. `poll()` báo `IN PRI`, vì còn `oob_skb` chưa đọc ([L3107-L3110](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L3107-L3110)). Lần `recv()` đầu dừng ở `"AB"`, lần sau trả `"DE"`, và `"C"` không xuất hiện. Sau đó `recv(MSG_OOB)` trả `EINVAL`, và `poll()` không còn `PRI`. Source của kernel Ubuntu chạy lab xóa `oob_skb` khi lần đọc thường bỏ qua byte OOB ([af_unix.c L2688-L2695](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/net/unix/af_unix.c?h=Ubuntu-6.8.0-147.147#n2688)). Upstream thêm thay đổi này ở Linux 6.9 ([commit *af_unix: Clear stale u->oob_skb.*](https://github.com/torvalds/linux/commit/b46f4eaa4f0ec38909fb0072eea3aeddb32f954e)). Theo source v6.8 gốc, `oob_skb` còn lại, và `recv(MSG_OOB)` sẽ trả `"C"`. Cũng theo source của kernel chạy lab, `recv(MSG_OOB)` trả `EINVAL` khi không còn `oob_skb` ([L2619-L2623](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/net/unix/af_unix.c?h=Ubuntu-6.8.0-147.147#n2619)), nên muốn đọc byte OOB thì phải gọi nó trước khi lần đọc thường đi qua byte đó.

## 4. Đường đi của dữ liệu

Ba kiểu Unix socket chuyển dữ liệu theo cùng một cách: bên gửi tạo skb, bên nhận đọc rồi giải phóng skb. Không có gói tin, checksum hay ACK. Cách làm này có ba hệ quả mà pipe không có. Bộ nhớ của dữ liệu chờ đọc tính cho bên gửi. Một lần ghi nhỏ vẫn tốn trọn một skb. Bên gửi chờ chỗ trống chỉ được đánh thức khi bên nhận đã giải phóng ba phần tư bộ đệm gửi (mục 4.3).

### 4.1. Từ send() tới recv()

Hình dưới đây cho thấy một lần `send()` 100 byte của UI client tới `scand` trên kết nối stream, lúc hàng đợi của `scand` đã có hai skb chưa đọc:

<p align="center">
  <img src="images/data_path.svg" alt="Một lần send() 100 byte trên Unix socket stream: cấp skb tính vào socket gửi, chép dữ liệu, nối skb vào hàng đợi của socket nhận, bên nhận chép ra rồi giải phóng skb và trả bộ nhớ cho bên gửi">
</p>

Năm bước trong hình, theo `unix_stream_sendmsg` ([af_unix.c L2175-L2305](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2175-L2305)) và `unix_stream_read_generic` ([L2624-L2842](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2624-L2842)):

1. **Cấp skb và tính vào bên gửi.** `sock_alloc_send_pskb` cấp một skb rồi gọi `skb_set_owner_w`, hàm này cộng `skb->truesize` vào `sk_wmem_alloc` của socket gửi ([net/core/sock.c L2503-L2522](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L2503-L2522)). truesize là toàn bộ bộ nhớ của skb: `struct sk_buff`, vùng dữ liệu đã làm tròn và `skb_shared_info`. Với 100 byte, truesize là 768 (mục 4.2).
2. **Chép dữ liệu vào skb.** `skb_copy_datagram_from_iter` chép từ `buf` của process gửi ([L2261](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2261)). Đây là lần chép thứ nhất.
3. **Nối vào hàng đợi của socket bên kia.** Bên gửi khóa socket bên kia và kiểm nó chưa đóng, chưa `shutdown()` chiều đọc ([L2268-L2272](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2268-L2272)). Rồi nó gắn credentials nếu bên kia bật `SO_PASSCRED`, gọi `skb_queue_tail(&other->sk_receive_queue, skb)` và `other->sk_data_ready(other)` ([L2274-L2278](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2274-L2278)). `sk_data_ready` đánh thức process đang chờ trong `recv()` hay `poll()` ở bên nhận.
4. **Bên nhận chép ra.** `recv()` chép từ skb ở đầu hàng đợi vào `buf` của nó và cộng số byte đã chép vào `UNIXCB(skb).consumed` ([L2795](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2795)). Đây là lần chép thứ hai. Một lần `recv()` trên stream đi tiếp qua nhiều skb, tới khi đầy `buf` hay hết hàng đợi.
5. **skb đọc hết thì được giải phóng.** skb còn byte chưa đọc thì ở lại hàng đợi ([L2804-L2805](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2804-L2805)). skb đã đọc hết bị gỡ khỏi hàng đợi và giải phóng ([L2807-L2808](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2807-L2808)). Destructor của nó là `unix_destruct_scm` ([L1837](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1837)), hàm này gọi `sock_wfree` ([net/unix/scm.c L139-L151](https://github.com/torvalds/linux/blob/v6.8/net/unix/scm.c#L139-L151)). `sock_wfree` trừ truesize khỏi `sk_wmem_alloc` của socket gửi rồi gọi `unix_write_space` ([sock.c L2457-L2489](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L2457-L2489)). `unix_write_space` chỉ đánh thức bên gửi khi `sk_wmem_alloc` còn không quá một phần tư `sk_sndbuf` ([af_unix.c L535-L554](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L535-L554)).

`SOCK_DGRAM` và `SOCK_SEQPACKET` đi qua `unix_dgram_sendmsg` với cùng các bước. Có hai chỗ khác: mỗi message đúng một skb, và bước 3 kiểm thêm độ dài hàng đợi của bên nhận (mục 3.2).

Đường đi này dẫn tới hai điều khác hẳn pipe:

- **Dữ liệu chờ đọc tính vào bộ đệm gửi, không tính vào bộ đệm nhận.** skb nằm trong `sk_receive_queue` của bên nhận, nhưng bộ nhớ của nó tính cho bên gửi. Số byte chờ đọc trên một kết nối bị giới hạn bởi `SO_SNDBUF` của bên gửi. `SO_RCVBUF` của bên nhận không giới hạn gì: [af_unix.c](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c) của Linux 6.8 không gọi `skb_set_owner_r` và không đọc `sk_rcvbuf` ở chỗ nào. Mục 4.3 đo được `sk_rmem_alloc` của bên nhận bằng 0 khi hàng đợi của nó có 1000 byte.
- **Mỗi lần gửi là ít nhất một skb mới.** Không có bước gộp lần ghi nhỏ vào skb trước đó. Pipe thì gộp: `pipe_write` thêm lần ghi ngắn hơn một trang vào trang cuối nếu trang đó còn chỗ ([fs/pipe.c L481-L505](https://github.com/torvalds/linux/blob/v6.8/fs/pipe.c#L481-L505)).

<div align="center">

| Đặc điểm | Pipe | Unix socket stream |
|:---|:---|:---|
| Dữ liệu chờ đọc nằm ở | vòng `pipe_buffer` của chính pipe | `sk_receive_queue` của socket nhận |
| Bộ nhớ tính cho | pipe, theo trang | socket gửi, theo truesize của từng skb |
| Giới hạn mặc định | 16 trang, 65536 byte dữ liệu | `SO_SNDBUF` của bên gửi, 212992 byte truesize |
| Một lần ghi 1 byte tốn | 1 byte trong trang cuối | một skb 768 byte |
| Số lần chép | 2 | 2 |
| Bên ghi bị chặn được đánh thức khi | bên đọc đọc từ pipe đang đầy ([L411-L412](https://github.com/torvalds/linux/blob/v6.8/fs/pipe.c#L411-L412)) | `sk_wmem_alloc` còn tối đa `sk_sndbuf / 4` |

</div>

### 4.2. Bộ đệm gửi

`sock_alloc_send_pskb` chỉ cấp skb mới khi `sk_wmem_alloc` của socket gửi còn nhỏ hơn `sk_sndbuf` ([net/core/sock.c L2771](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L2771)). Nếu không, socket không chặn nhận `EAGAIN`, socket chặn thì ngủ tới khi `unix_write_space` đánh thức nó. Phép so sánh dùng truesize, không dùng số byte dữ liệu. Vì vậy bộ đệm gửi chứa được bao nhiêu dữ liệu tùy vào cỡ của từng lần ghi.

Một skb gồm `struct sk_buff`, phần đầu (linear data) cấp bằng kmalloc cùng `skb_shared_info` ở cuối, và có thể có thêm các page riêng (page fragment) cho dữ liệu lớn. truesize của một skb nhỏ đến từ kmalloc. Unix socket cấp skb với cờ `GFP_KERNEL_ACCOUNT` ([af_unix.c L979](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L979)). Cờ `__GFP_ACCOUNT` làm `kmalloc_reserve` bỏ qua cache riêng cho phần đầu skb nhỏ và xin thẳng kmalloc, với kích thước làm tròn lên cỡ cache kế tiếp ([net/core/skbuff.c L550-L598](https://github.com/torvalds/linux/blob/v6.8/net/core/skbuff.c#L550-L598)). Các cache được dùng là `kmalloc-cg-*`, dành cho bộ nhớ tính vào cgroup ([include/linux/slab.h L384-L418](https://github.com/torvalds/linux/blob/v6.8/include/linux/slab.h#L384-L418)). Với một skb chứa 100 byte:

1. Vùng dữ liệu cần `SKB_DATA_ALIGN(100)` = 128 byte, cộng 320 byte `skb_shared_info` ở cuối (cỡ in ở dưới): 448 byte ([include/linux/skbuff.h L254-L263](https://github.com/torvalds/linux/blob/v6.8/include/linux/skbuff.h#L254-L263)).
2. Không có cache `kmalloc-cg` 448 byte (danh sách ở dưới), nên kmalloc cấp 512 byte.
3. truesize = 512 + 256, trong đó 256 là `struct sk_buff` đã căn ([L270-L273](https://github.com/torvalds/linux/blob/v6.8/include/linux/skbuff.h#L270-L273)). Kết quả 768.

Mọi lần ghi từ 1 tới 192 byte đều rơi vào cache 512 byte, nên đều tốn 768 byte. Lần ghi 193 byte cần 576 byte, rơi vào cache 1024 byte, và tốn 1280. Lệnh đầu dưới đây gửi một lần trên một `socketpair()` mới rồi đọc `SIOCOUTQ` của bên gửi, tức `sk_wmem_alloc`. Bốn lệnh sau in hai tùy chọn build của kernel mà phép tính dùng (memcg bật, cache line 64 byte), cỡ `struct sk_buff` (232 byte, căn lên 256), các cache `kmalloc-cg-*`, và cỡ của `sk_buff`, `skb_shared_info` theo BTF của kernel. `bpftool` có trong gói `linux-tools-6.8.0-147-generic`:

```bash
python3 - <<'EOF'
import socket, fcntl, struct, termios
SIOCOUTQ = termios.TIOCOUTQ
for n in (1, 5, 192, 193, 704, 705):
    a, b = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
    a.send(b"x" * n)
    q = struct.unpack("i", fcntl.ioctl(a.fileno(), SIOCOUTQ, b"\0\0\0\0"))[0]
    print("send", n, "bytes -> SIOCOUTQ", q)
EOF
# -> send 1 bytes -> SIOCOUTQ 768
# -> send 5 bytes -> SIOCOUTQ 768
# -> send 192 bytes -> SIOCOUTQ 768
# -> send 193 bytes -> SIOCOUTQ 1280
# -> send 704 bytes -> SIOCOUTQ 1280
# -> send 705 bytes -> SIOCOUTQ 2304
grep -E 'CONFIG_MEMCG_KMEM=|CONFIG_X86_L1_CACHE_SHIFT' /boot/config-$(uname -r)
# -> CONFIG_MEMCG_KMEM=y
# -> CONFIG_X86_L1_CACHE_SHIFT=6
sudo cat /sys/kernel/slab/skbuff_head_cache/object_size
# -> 232
sudo awk '$1 ~ /^kmalloc-cg-[0-9]+k?$/ {print $1, $4}' /proc/slabinfo
# -> kmalloc-cg-8k 8192
# -> kmalloc-cg-4k 4096
# -> kmalloc-cg-2k 2048
# -> kmalloc-cg-1k 1024
# -> kmalloc-cg-512 512
# -> kmalloc-cg-256 256
# -> kmalloc-cg-192 192
# -> kmalloc-cg-128 128
# -> kmalloc-cg-96 96
# -> kmalloc-cg-64 64
# -> kmalloc-cg-32 32
# -> kmalloc-cg-16 16
# -> kmalloc-cg-8 8
bpftool btf dump file /sys/kernel/btf/vmlinux | grep -E "^\[[0-9]+\] STRUCT '(sk_buff|skb_shared_info)' "
# -> [3951] STRUCT 'sk_buff' size=232 vlen=28
# -> [15740] STRUCT 'skb_shared_info' size=320 vlen=14
```

Chương trình dưới đây cho một client gửi tới `scand` bằng các lần `send()` không chặn cùng một cỡ, không ai đọc, tới khi gặp `EAGAIN`. Nó đếm số lần gửi, đọc `SIOCINQ` ở bên nhận và `SIOCOUTQ` ở bên gửi, và in bên cạnh kết quả của mô hình truesize ở trên. Cuối cùng nó theo từng lần ghi 65536 byte, và đếm số lần ghi 1 byte vào một pipe:

<details>
<summary>Code</summary>

```cpp
// How much a Unix stream send buffer holds when scand's client writes in
// small pieces: every send() becomes at least one skb, and SO_SNDBUF counts
// skb->truesize, not payload. A model of truesize on this kernel predicts the
// counts; a pipe is shown for comparison.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra small_writes.cpp -o small_writes && ./small_writes
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <vector>
#include <linux/sockios.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

// Sizes of this kernel (guest): sizeof(struct sk_buff) 232 -> 256 after
// SKB_DATA_ALIGN, sizeof(struct skb_shared_info) 320, 4 KiB pages, and the
// kmalloc caches listed in /proc/slabinfo.
static const int skb_struct = 256, shinfo = 320, page = 4096;
static const int kmalloc_sizes[] = {8, 16, 32, 64, 96, 128, 192, 256, 512, 1024, 2048, 4096};
static const int max_head = page - shinfo;  // SKB_MAX_HEAD(0)
static const int frags_sz = 32768;          // UNIX_SKB_FRAGS_SZ

static int align_up(int v, int a) { return (v + a - 1) / a * a; }

// truesize of the linear part: kmalloc size of SKB_HEAD_ALIGN(len), plus struct sk_buff.
static int head_truesize(int header_len) {
    int obj = align_up(header_len, 64) + shinfo;
    int alloc = *std::find_if(std::begin(kmalloc_sizes), std::end(kmalloc_sizes),
                              [obj](int k) { return k >= obj; });
    return alloc + skb_struct;
}

// truesize of the page frags, as alloc_skb_with_frags() picks the page orders.
static int frag_truesize(int data_len) {
    int order = 3, total = 0;
    while (data_len) {
        while (order && align_up(data_len, page) < (page << order)) --order;
        total += page << order;
        data_len -= std::min(data_len, page << order);
    }
    return total;
}

struct skb_shape { int len; int truesize; };

// One skb of unix_stream_sendmsg(): its payload and truesize.
static skb_shape next_skb(int remaining, int sndbuf) {
    int size = std::min({remaining, (sndbuf >> 1) - 64, max_head + frags_sz});
    int data_len = std::max(0, size - max_head);
    data_len = std::min(size, align_up(data_len, page));
    return {size, head_truesize(size - data_len) + frag_truesize(data_len)};
}

struct fill { int calls; long payload; long outq; };

// sock_alloc_send_pskb() lets an skb be allocated while wmem_alloc - 1 < sndbuf.
static fill model(int sndbuf, int size) {
    fill f{0, 0, 0};
    for (;;) {
        int sent = 0;
        while (sent < size) {
            if (f.outq >= sndbuf) {
                if (sent) ++f.calls;
                return f;
            }
            skb_shape s = next_skb(size - sent, sndbuf);
            f.outq += s.truesize;
            f.payload += s.len;
            sent += s.len;
        }
        ++f.calls;
    }
}

static int ioctl_int(int fd, unsigned long req) { int v = -1; ioctl(fd, req, &v); return v; }

static int get_sndbuf(int fd) {
    int v = 0;
    socklen_t len = sizeof v;
    getsockopt(fd, SOL_SOCKET, SO_SNDBUF, &v, &len);
    return v;
}

static std::vector<char> data(65536, 'x');

// Non-blocking send() of 'size' bytes until EAGAIN; nobody reads.
// show 1: queue state after the first call; show 2: every call.
static fill measure(int size, int set_sndbuf, int show) {
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    if (set_sndbuf) setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &set_sndbuf, sizeof set_sndbuf);
    fill f{0, 0, 0};
    for (;;) {
        ssize_t n = send(sv[0], data.data(), size, MSG_DONTWAIT);
        if (n < 0) {
            if (show == 2) printf("  call %d: -1 %s\n", f.calls + 1, errno == EAGAIN ? "EAGAIN" : "other");
            break;
        }
        ++f.calls;
        if (show == 2) printf("  call %d: ret %zd, SIOCOUTQ %d\n", f.calls, n, ioctl_int(sv[0], SIOCOUTQ));
        if (show == 1 && f.calls == 1)
            printf("after the first %d-byte send(): writer SIOCOUTQ %d, reader SIOCINQ %d\n", size,
                   ioctl_int(sv[0], SIOCOUTQ), ioctl_int(sv[1], SIOCINQ));
    }
    f.payload = ioctl_int(sv[1], SIOCINQ);
    f.outq = ioctl_int(sv[0], SIOCOUTQ);
    close(sv[0]);
    close(sv[1]);
    return f;
}

static void row(int size, int set_sndbuf, int sndbuf) {
    fill m = measure(size, set_sndbuf, 0);
    fill e = model(sndbuf, size);
    printf("%-6d %-9d %-6d %-8ld %-8ld %-7.1f | %-6d %-8ld %ld\n", size, sndbuf, m.calls, m.payload,
           m.outq, 100.0 * m.payload / m.outq, e.calls, e.payload, e.outq);
}

int main() {
    int probe[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, probe);
    int sndbuf = get_sndbuf(probe[0]);
    printf("stream socketpair, writer SO_SNDBUF %d, send(MSG_DONTWAIT) until EAGAIN, nobody reads\n",
           sndbuf);
    printf("model: skb sizes and truesize as computed above, allocation while wmem < SO_SNDBUF\n");
    measure(1, 0, 1);
    printf("\n");
    printf("%-6s %-9s %-6s %-8s %-8s %-7s | %-6s %-8s %s\n", "size", "SO_SNDBUF", "calls", "SIOCINQ",
           "SIOCOUTQ", "payload%", "model:", "SIOCINQ", "SIOCOUTQ");
    for (int size : {1, 64, 192, 193, 1024, 4096, 65536}) row(size, 0, sndbuf);
    int small = 16384;
    setsockopt(probe[0], SOL_SOCKET, SO_SNDBUF, &small, sizeof small);
    printf("setsockopt(SO_SNDBUF, %d) reads back %d\n", small, get_sndbuf(probe[0]));
    row(1, small, get_sndbuf(probe[0]));
    close(probe[0]);
    close(probe[1]);

    printf("\n65536-byte writes, one line per send() call:\n");
    measure(65536, 0, 2);
    printf("model skbs of a 65536-byte write: ");
    for (int left = 65536; left > 0;) {
        skb_shape s = next_skb(left, sndbuf);
        printf("%d bytes (truesize %d)%s", s.len, s.truesize, left > s.len ? " + " : "\n");
        left -= s.len;
    }

    int p[2];
    if (pipe2(p, O_NONBLOCK) != 0) return 1;
    int count = 0;
    while (write(p[1], "x", 1) == 1) ++count;
    printf("\npipe: F_GETPIPE_SZ %d, 1-byte writes before %s: %d, FIONREAD %d\n",
           fcntl(p[1], F_GETPIPE_SZ), errno == EAGAIN ? "EAGAIN" : "other", count,
           ioctl_int(p[0], FIONREAD));
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra small_writes.cpp -o small_writes && ./small_writes
# -> stream socketpair, writer SO_SNDBUF 212992, send(MSG_DONTWAIT) until EAGAIN, nobody reads
# -> model: skb sizes and truesize as computed above, allocation while wmem < SO_SNDBUF
# -> after the first 1-byte send(): writer SIOCOUTQ 768, reader SIOCINQ 1
# ->
# -> size   SO_SNDBUF calls  SIOCINQ  SIOCOUTQ payload% | model: SIOCINQ  SIOCOUTQ
# -> 1      212992    278    278      213504   0.1     | 278    278      213504
# -> 64     212992    278    17792    213504   8.3     | 278    17792    213504
# -> 192    212992    278    53376    213504   25.0    | 278    53376    213504
# -> 193    212992    167    32231    213760   15.1    | 167    32231    213760
# -> 1024   212992    93     95232    214272   44.4    | 93     95232    214272
# -> 4096   212992    44     180224   214016   84.2    | 44     180224   214016
# -> 65536  212992    4      233152   238336   97.8    | 4      233152   238336
# -> setsockopt(SO_SNDBUF, 16384) reads back 32768
# -> 1      32768     43     43       33024    0.1     | 43     43       33024
# ->
# -> 65536-byte writes, one line per send() call:
# ->   call 1: ret 65536, SIOCOUTQ 67072
# ->   call 2: ret 65536, SIOCOUTQ 134144
# ->   call 3: ret 65536, SIOCOUTQ 201216
# ->   call 4: ret 36544, SIOCOUTQ 238336
# ->   call 5: -1 EAGAIN
# -> model skbs of a 65536-byte write: 36544 bytes (truesize 37120) + 28992 bytes (truesize 29952)
# ->
# -> pipe: F_GETPIPE_SZ 65536, 1-byte writes before EAGAIN: 65536, FIONREAD 65536
```

</details>

<div align="center">

| Cỡ một lần ghi | truesize mỗi skb | Số lần ghi tới `EAGAIN` | Byte dữ liệu chờ đọc | Phần trăm là dữ liệu |
|---:|---:|---:|---:|---:|
| 1 | 768 | 278 | 278 | 0.1 |
| 192 | 768 | 278 | 53376 | 25.0 |
| 193 | 1280 | 167 | 32231 | 15.1 |
| 1024 | 2304 | 93 | 95232 | 44.4 |
| 4096 | 4864 | 44 | 180224 | 84.2 |
| 65536 | 37120 + 29952 | 3 lần đủ, lần 4 gửi 36544 | 233152 | 97.8 |
| 1, trên pipe | không có skb | 65536 | 65536 | 100 |

</div>

Các truesize, số lần ghi trong bảng và phần mất đi khi thêm một byte được tính lại bằng lệnh sau:

```bash
python3 - <<'EOF'
import math
for name, ts in (("1..192 B", 512 + 256), ("193 B", 1024 + 256), ("1024 B", 2048 + 256), ("4096 B", 512 + 256 + 4096)):
    print(name, "truesize", ts, "writes", math.ceil(212992 / ts))
print(37120 + 29952, 3 * 67072, 3 * 67072 + 37120, 3 * 65536 + 36544)
print(math.ceil(32768 / 768), 43 * 768, 167 * 193)
print("192 B -> 193 B: messages", round(1 - 167 / 278, 3), "data bytes", round(1 - 32231 / 53376, 3))
EOF
# -> 1..192 B truesize 768 writes 278
# -> 193 B truesize 1280 writes 167
# -> 1024 B truesize 2304 writes 93
# -> 4096 B truesize 4864 writes 44
# -> 67072 201216 238336 233152
# -> 43 33024 32231
# -> 192 B -> 193 B: messages 0.399 data bytes 0.396
```

Bốn điều rút ra từ bảng:

- **Bộ đệm gửi mặc định chứa 278 message nhỏ, bất kể message dài 1 hay 192 byte.** `⌈212992 / 768⌉` = 278. Pipe 64 KiB nhận 65536 lần ghi 1 byte, vì các lần ghi được gộp vào cùng một trang.
- **Thêm một byte có thể bớt 40 % số message chứa được.** Message 192 byte cho 278 lần ghi, message 193 byte chỉ còn 167: 1 - 167/278 ≈ 0.40. Tính theo byte dữ liệu chờ đọc thì cũng mất khoảng 40 %, từ 53376 xuống 32231.
- **Lần ghi 4096 byte không nằm trong phần đầu skb.** Phần đầu chứa tối đa `SKB_MAX_HEAD(0)` = 3776 byte (mục 3.3), nên cả 4096 byte vào một page riêng và phần đầu để trống ([L2223-L2235](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2223-L2235)). truesize = 512 + 256 + 4096 = 4864.
- **Lần ghi 65536 byte thành hai skb.** Một skb stream chứa tối đa `min(sk_sndbuf / 2 - 64, 3776 + UNIX_SKB_FRAGS_SZ)` = 36544 byte, trong đó `UNIX_SKB_FRAGS_SZ` = 32768 là phần page tối đa của một skb ([L2120](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2120), mục 3.3). Vì vậy 65536 byte thành 36544 + 28992. Ba lần ghi đầu tốn 201216 byte, vẫn nhỏ hơn 212992. Lần ghi thứ tư cấp được một skb rồi dừng, trả 36544 (mục 3.3).

Muốn bộ đệm chứa nhiều message nhỏ hơn thì gom chúng thành một lần `send()` hay `writev()`. Một lần gọi 4096 byte tốn 4864 byte, còn 40 lần gọi 100 byte, tổng 4000 byte, tốn 40 × 768 = 30720 byte. `SO_SNDBUF` lớn hơn cũng giúp, nhưng `setsockopt` chặn giá trị ở `net.core.wmem_max` rồi nhân đôi ([net/core/sock.c L1232-L1240](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L1232-L1240)). Dòng cuối của bảng output đặt 16384, đọc lại 32768, chứa 43 lần ghi 1 byte. Mục 3.3 in `wmem_max` 212992 của VM, và đặt 1 MiB thì đọc lại 425984. Datagram còn tốn hơn stream cho cùng cỡ, vì mỗi message là một skb mà phần đầu chứa tới 16064 byte: message 4096 byte tốn 8448 byte (mục 9.2).

### 4.3. Đọc trạng thái hàng đợi

Bốn cách xem hàng đợi của một kết nối, mỗi cách đọc một số khác:

<div align="center">

| Cách đọc | Gọi trên | Trả về | Hàm trong kernel |
|:---|:---|:---|:---|
| `ioctl(fd, SIOCINQ)`, cùng số với `FIONREAD` | bên nhận | số byte dữ liệu chưa đọc. Với `SOCK_DGRAM`: độ dài datagram đầu hàng đợi | `unix_inq_len`, [L2970-L2991](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2970-L2991) |
| `ioctl(fd, SIOCOUTQ)` | bên gửi | tổng truesize các skb chưa giải phóng | `unix_outq_len`, [L2994-L2997](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2994-L2997) |
| `poll()` | bất kỳ bên nào | `POLLIN` nếu hàng đợi không rỗng, `POLLOUT` nếu `unix_writable`; datagram và seqpacket còn xét hàng đợi của bên kia (mục 8.3) | `unix_poll` cho stream, [L3084-L3125](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L3084-L3125); `unix_dgram_poll` cho datagram và seqpacket, [L3127-L3188](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L3127-L3188) |
| `ss -x -m` | process khác | `Recv-Q`, `Send-Q` như hai `ioctl` trên, và `skmem` | `sk_diag_show_rqlen`, [diag.c L102-L115](https://github.com/torvalds/linux/blob/v6.8/net/unix/diag.c#L102-L115) |

</div>

Chương trình dưới đây cho UI client gửi 10 lần 100 byte tới `scand` qua một `socketpair()` stream, rồi in hai `ioctl`, `poll()` và dòng `ss -x -m` của cả hai đầu. Nó in lại sau khi `scand` đọc 950 byte. Phần [3] cho client ghi tới khi đầy, rồi `scand` đọc từng 100 byte cho tới khi client có lại `POLLOUT`:

<details>
<summary>Code</summary>

```cpp
// Where the bytes a UI client queued for scand are counted: SIOCOUTQ and
// SIOCINQ on both ends of a stream socketpair, poll() revents, and the
// skmem fields that ss reports, before and after the reader takes 950 bytes.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra queue_state.cpp -o queue_state && ./queue_state
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <linux/sockios.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

static int sv[2];  // sv[0]: UI client (writer), sv[1]: scand (reader)

static int ioctl_int(int fd, unsigned long req) { int v = -1; ioctl(fd, req, &v); return v; }

static std::string revents(int fd) {
    pollfd p{fd, POLLIN | POLLOUT, 0};
    poll(&p, 1, 0);
    std::string s;
    if (p.revents & POLLIN) s += "IN ";
    if (p.revents & POLLOUT) s += "OUT ";
    if (s.empty()) s = "- ";
    s.pop_back();
    return s;
}

static unsigned long inode_of(int fd) {
    struct stat st;
    fstat(fd, &st);
    return st.st_ino;
}

static void show(const char* when) {
    printf("%s\n", when);
    printf("  %-8s %-8s %-8s %s\n", "end", "SIOCOUTQ", "SIOCINQ", "poll revents");
    const char* names[] = {"writer", "reader"};
    for (int i = 0; i < 2; ++i)
        printf("  %-8s %-8d %-8d %s\n", names[i], ioctl_int(sv[i], SIOCOUTQ),
               ioctl_int(sv[i], SIOCINQ), revents(sv[i]).c_str());
    // ss -x -m -H prints one line per socket: netid state Recv-Q Send-Q addr inode peer-addr
    // peer-inode skmem; pick the two ends by inode, writer line first.
    char cmd[320];
    snprintf(cmd, sizeof cmd,
             "ss -x -m -H | awk '$6==%lu{e=\"writer\"} $6==%lu{e=\"reader\"} "
             "e{printf \"  ss %%-6s Recv-Q %%-4s Send-Q %%-4s %%s\\n\", e, $3, $4, $9; e=\"\"}' | sort -k2,2r",
             inode_of(sv[0]), inode_of(sv[1]));
    fflush(stdout);
    if (system(cmd) != 0) printf("  ss failed\n");
}

int main() {
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    int sndbuf = 0;
    socklen_t len = sizeof sndbuf;
    getsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &sndbuf, &len);
    printf("stream socketpair, writer SO_SNDBUF %d; inode writer %lu, reader %lu\n", sndbuf,
           inode_of(sv[0]), inode_of(sv[1]));

    char buf[1024] = {};
    for (int i = 0; i < 10; ++i) send(sv[0], buf, 100, MSG_DONTWAIT);
    show("[1] after 10 send() calls of 100 bytes, nothing read");

    ssize_t n = recv(sv[1], buf, 950, MSG_DONTWAIT);
    printf("\nreader recv(950) returned %zd\n", n);
    show("[2] after the reader took 950 bytes");

    int writes = 0;
    while (send(sv[0], buf, 100, MSG_DONTWAIT) == 100) ++writes;
    printf("\n[3] writer adds 100-byte writes until %s (%d more); POLLOUT needs (SIOCOUTQ + 1) * 4 <= %d\n",
           errno == EAGAIN ? "EAGAIN" : "other", writes, sndbuf);
    printf("  writer SIOCOUTQ %d, writer revents %s\n", ioctl_int(sv[0], SIOCOUTQ),
           revents(sv[0]).c_str());
    int reads = 0;
    while (revents(sv[0]).find("OUT") == std::string::npos) {
        recv(sv[1], buf, 100, MSG_DONTWAIT);
        ++reads;
    }
    printf("  after %d reads of 100 bytes: writer SIOCOUTQ %d, writer revents %s\n", reads,
           ioctl_int(sv[0], SIOCOUTQ), revents(sv[0]).c_str());
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra queue_state.cpp -o queue_state && ./queue_state
# -> stream socketpair, writer SO_SNDBUF 212992; inode writer 24754, reader 24755
# -> [1] after 10 send() calls of 100 bytes, nothing read
# ->   end      SIOCOUTQ SIOCINQ  poll revents
# ->   writer   7680     0        OUT
# ->   reader   0        1000     IN OUT
# ->   ss writer Recv-Q 0    Send-Q 7680 skmem:(r0,rb212992,t7680,tb212992,f0,w0,o0,bl0,d0)
# ->   ss reader Recv-Q 1000 Send-Q 0    skmem:(r0,rb212992,t0,tb212992,f0,w0,o0,bl0,d0)
# ->
# -> reader recv(950) returned 950
# -> [2] after the reader took 950 bytes
# ->   end      SIOCOUTQ SIOCINQ  poll revents
# ->   writer   768      0        OUT
# ->   reader   0        50       IN OUT
# ->   ss writer Recv-Q 0    Send-Q 768  skmem:(r0,rb212992,t768,tb212992,f0,w0,o0,bl0,d0)
# ->   ss reader Recv-Q 50   Send-Q 0    skmem:(r0,rb212992,t0,tb212992,f0,w0,o0,bl0,d0)
# ->
# -> [3] writer adds 100-byte writes until EAGAIN (277 more); POLLOUT needs (SIOCOUTQ + 1) * 4 <= 212992
# ->   writer SIOCOUTQ 213504, writer revents -
# ->   after 209 reads of 100 bytes: writer SIOCOUTQ 52992, writer revents OUT
```

</details>

```bash
python3 - <<'EOF'
print(10 * 768, 7680 - 9 * 768, 1000 - 950)
print(212992 // 4 - 1, (212992 // 4 - 1) // 768, 69 * 768, 1 + 277, 278 - 69, 278 * 768)
EOF
# -> 7680 768 50
# -> 53247 69 52992 278 209 213504
```

Khối [1] là hình ở mục 4.1 với mười skb. Hàng đợi nằm ở `scand`, nhưng bộ nhớ ghi ở client:

- **Client: `SIOCOUTQ` 7680, `ss` ghi `t7680`.** Mười skb, mỗi skb 768 byte truesize. `Send-Q` của `ss` là cùng con số, nên nó không phải số byte dữ liệu.
- **`scand`: `SIOCINQ` 1000, nhưng `r0`.** `r` là `sk_rmem_alloc`, phần bộ nhớ tính cho bên nhận. `af_unix.c` của Linux 6.8 không có chỗ nào tăng nó. `rb212992` là `SO_RCVBUF`, một con số `af_unix.c` không đọc.
- **`f0 w0 o0 bl0 d0`.** Đây là `sk_forward_alloc`, `sk_wmem_queued`, `sk_omem_alloc`, độ dài backlog và `sk_drops` ([net/core/sock.c L3758-L3766](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L3758-L3766)), các trường kế toán bộ nhớ kiểu TCP và bộ đếm gói bị bỏ. [af_unix.c](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c) của Linux 6.8 không đụng tới trường nào trong số đó, nên với Unix socket chúng ở 0 và không cho biết gì.

Khối [2] cho thấy skb đọc dở vẫn tính cho bên gửi. `recv(950)` đọc hết 9 skb và 50 byte của skb thứ mười. Chín skb được giải phóng, skb thứ mười chỉ tăng `consumed` và ở lại hàng đợi. `SIOCOUTQ` của client giảm từ 7680 xuống 768, không xuống 0. Đây cũng là lý do `Send-Q` 768 xuất hiện ở mục 2.5 khi client mới gửi 5 byte.

Khối [3] đo ngưỡng `POLLOUT`. `unix_writable` so `sk_wmem_alloc << 2` với `sk_sndbuf` ([L535-L539](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L535-L539)). Giá trị đếm này lớn hơn `SIOCOUTQ` 1 đơn vị: `sk_wmem_alloc` bắt đầu từ 1 lúc tạo socket ([net/core/sock.c L2151](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L2151)), và `SIOCOUTQ` trả nó trừ 1 ([include/net/sock.h L2294-L2297](https://github.com/torvalds/linux/blob/v6.8/include/net/sock.h#L2294-L2297)). Điều kiện là `(SIOCOUTQ + 1) × 4 ≤ 212992`, tức `SIOCOUTQ` tối đa 53247, tức tối đa 69 skb 768 byte. Client đầy ở 278 skb (213504 byte) và có lại `POLLOUT` sau đúng 209 lần đọc, lúc `SIOCOUTQ` xuống 52992.

> **Bên gửi chờ `POLLOUT` chỉ thức dậy khi bên nhận đã giải phóng ba phần tư bộ đệm.** Khối [3] đo điều này với `poll()`, khi dữ liệu chỉ đi một chiều. Lúc bên kia còn mở, chỉ `unix_write_space` đánh thức hàng chờ của socket gửi. Bên kia đóng hay `shutdown()` thì `sk_state_change` cũng đánh thức hàng chờ đó ([L646](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L646), [L2958](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2958)). `sock_wfree` gọi hàm này sau mỗi skb được giải phóng, nhưng hàm bỏ qua mọi lần chưa qua ngưỡng. Pipe thì đánh thức bên ghi ngay khi bên đọc đọc từ pipe đang đầy. Với bên gửi chậm hơn bên nhận, sự khác biệt này không đáng kể. Với hai bên chạy đều nhau, bên gửi Unix socket ngủ và thức theo từng đợt lớn (mục 9.2).

## 5. Kết nối và hàng đợi listen

`connect()` trên Unix socket stream không bắt tay. Nó chạy xong trong system call của client: tạo luôn socket phía server, nối hai socket với nhau, rồi đặt một skb vào hàng đợi của listener. `accept()` chỉ lấy socket đã tạo sẵn đó ra. Mọi chi tiết của backlog và lỗi `connect()` đi ra từ cách làm này. `SOCK_SEQPACKET` dùng cùng `unix_stream_connect` và `unix_accept`.

### 5.1. Đường đi của connect()

Hình dưới đây cho thấy trạng thái trong kernel sau khi UI client `connect()` tới `scand` và gửi `"status"`, lúc `scand` chưa gọi `accept()`:

<p align="center">
  <img src="images/connect_embryo.svg" alt="connect() tạo socket phía server trong system call của client, nối hai socket và đặt một skb trỏ tới socket đó vào hàng đợi của listener; accept() lấy skb ra và trả fd mới">
</p>

Các số trong hình theo thứ tự của `unix_stream_connect` ([af_unix.c L1465-L1661](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1465-L1661)) và `unix_accept` ([L1693-L1737](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1693-L1737)):

1. **Tạo socket phía server trước khi khóa gì.** `connect()` cấp socket phía server của kết nối, từ đây gọi là embryo như trong source, cùng một skb 1 byte tính cho embryo ([L1500](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1500), [L1510](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1510)). Embryo được tạo trong network namespace của client và ghi credentials của client lúc này (`init_peercred`, [L1600](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1600)). Mục 6.1 dùng lại điều này.
2. **Tìm và kiểm listener.** Kernel tìm listener theo địa chỉ như mục 2.2 và mục 2.3, rồi khóa nó. `af_unix.c` dùng lại các hằng số trạng thái của TCP cho `sk_state`, nhưng không có stack TCP nào chạy. Listener phải ở trạng thái `TCP_LISTEN` và chưa `shutdown(SHUT_RD)`, nếu không là `ECONNREFUSED` ([L1533-L1537](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1533-L1537)). Rồi kernel kiểm hàng đợi của listener (mục 5.2).
3. **Nối hai socket.** Sau khi kiểm trạng thái của chính client ([L1563-L1577](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1563-L1577)), kernel đặt `unix_peer` của embryo là client và `unix_peer` của client là embryo ([L1597](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1597), [L1637](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1637)). Embryo nhận địa chỉ của listener ([L1622-L1627](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1622-L1627)). skb 1 byte, với `skb->sk` trỏ tới embryo, vào hàng đợi của listener, và `scand` được đánh thức ([L1642-L1646](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1642-L1646)).
4. **Client gửi được ngay.** `connect()` trả 0 khi client đã ở `TCP_ESTABLISHED` ([L1633](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1633)). `send()` đưa skb vào hàng đợi của `unix_peer`, tức của embryo, không phải của listener.
5. **`accept()` lấy embryo ra.** `unix_accept` lấy skb đầu hàng đợi của listener, đọc `skb->sk`, giải phóng skb, và gắn embryo vào file của fd mới ([L1713-L1731](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1713-L1731)). Nó cũng đánh thức một client đang chờ chỗ trong hàng đợi ([L1724](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1724)).

Hàng đợi của listener chỉ chứa skb 1 byte, mỗi skb là một kết nối chờ `accept()`. Dữ liệu client gửi trước `accept()` nằm ở hàng đợi của embryo, và không làm tăng `Recv-Q` của listener.

Chương trình dưới đây cho `scand` listen ở `/run/scand/control.sock` với backlog nhỏ và các UI client kết nối vào. Phần A đếm số client vào được khi `scand` không `accept()`. Phần B cho client gửi trước `accept()`. Phần C cho một client chặn trong `connect()` khi hàng đợi đầy, và kết thúc lần chờ theo bốn cách: timeout, `accept()`, `listen()` lại, và signal. Phần D đổi backlog. Phần E gây các lỗi của `connect()` và đóng listener:

<details>
<summary>Code</summary>

```cpp
// How a Unix stream listener queues connections: the backlog rule, data sent
// before accept(), blocking connect() on a full queue, the backlog clamp, and
// the errors around a listener that is shut down or closed.
// Build and run (needs /run/scand owned by the caller):
//   g++ -std=c++17 -O2 -Wall -Wextra connect_queue.cpp -o connect_queue
//   sudo install -d -o lab -g lab /run/scand && ./connect_queue
#include <linux/sockios.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static const char *control_path = "/run/scand/control.sock";

static const char *err_name(int e) {
    switch (e) {
    case 0: return "0";
    case EAGAIN: return "EAGAIN";
    case EINPROGRESS: return "EINPROGRESS";
    case EINTR: return "EINTR";
    case EISCONN: return "EISCONN";
    case EINVAL: return "EINVAL";
    case ECONNREFUSED: return "ECONNREFUSED";
    case ECONNRESET: return "ECONNRESET";
    case EPIPE: return "EPIPE";
    case ENOENT: return "ENOENT";
    case ENOTCONN: return "ENOTCONN";
    default: return strerror(e);
    }
}

static double now_ms() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static sockaddr_un addr_of(const char *path) {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, path, sizeof(a.sun_path) - 1);
    return a;
}

static void die(const char *what) {
    perror(what);
    exit(1);
}

// scand: a fresh listener on control_path.
static int make_listener(int backlog) {
    unlink(control_path);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un a = addr_of(control_path);
    if (fd < 0 || bind(fd, (sockaddr *)&a, sizeof(a)) != 0) die("bind");
    if (listen(fd, backlog) != 0) die("listen");
    return fd;
}

static int ui_socket(bool nonblock) {
    int fd = socket(AF_UNIX, SOCK_STREAM | (nonblock ? SOCK_NONBLOCK : 0), 0);
    if (fd < 0) die("socket");
    return fd;
}

// Returns 0 or the errno of connect().
static int try_connect(int fd, const char *path = control_path) {
    sockaddr_un a = addr_of(path);
    return connect(fd, (sockaddr *)&a, sizeof(a)) == 0 ? 0 : errno;
}

// UI clients that connect without blocking; every connect must succeed.
static std::vector<int> fill_queue(int n) {
    std::vector<int> fds;
    for (int i = 0; i < n; i++) {
        int fd = ui_socket(true);
        if (try_connect(fd) != 0) die("fill_queue");
        fds.push_back(fd);
    }
    return fds;
}

static void close_all(std::vector<int> &fds) {
    for (int fd : fds) close(fd);
    fds.clear();
}

struct queues {
    long recv_q = -1;
    long send_q = -1;
};

// Recv-Q and Send-Q of the listener, as `ss -xl` prints them.
static queues listener_queues() {
    queues q;
    FILE *p = popen("ss -xlH src /run/scand/control.sock", "r");
    if (!p) return q;
    char line[512];
    if (fgets(line, sizeof(line), p)) {
        char netid[32], state[32];
        if (sscanf(line, "%31s %31s %ld %ld", netid, state, &q.recv_q, &q.send_q) != 4)
            q = queues{};
    }
    pclose(p);
    return q;
}

static std::string ss_text() {
    queues q = listener_queues();
    if (q.recv_q < 0) return "not listed";
    return "Recv-Q " + std::to_string(q.recv_q) + "  Send-Q " + std::to_string(q.send_q);
}

static std::string revents_text(short r) {
    static const struct { short bit; const char *name; } bits[] = {
        {POLLIN, "POLLIN"}, {POLLOUT, "POLLOUT"}, {POLLERR, "POLLERR"},
        {POLLHUP, "POLLHUP"}, {POLLRDHUP, "POLLRDHUP"}};
    std::string s;
    for (auto &b : bits)
        if (r & b.bit) s += (s.empty() ? "" : "|") + std::string(b.name);
    return s.empty() ? "0" : s;
}

static std::string poll_text(int fd) {
    pollfd p{fd, POLLIN | POLLOUT | POLLRDHUP, 0};
    poll(&p, 1, 0);
    return revents_text(p.revents);
}

static std::string io_text(ssize_t n) {
    return n >= 0 ? std::to_string(n) : err_name(errno);
}

static void part_a() {
    printf("== A: listen(fd, 2), scand never calls accept(), non-blocking clients\n");
    printf("%-7s %-8s %-8s %s\n", "client", "connect", "time_us", "listener in ss -xl after it");
    int lfd = make_listener(2);
    std::vector<int> ui;
    for (int i = 1; i <= 4; i++) {
        int fd = ui_socket(true);
        double t0 = now_ms();
        int e = try_connect(fd);
        double us = (now_ms() - t0) * 1000;
        printf("ui%-5d %-8s %-8.0f %s\n", i, err_name(e), us, ss_text().c_str());
        ui.push_back(fd);
    }
    close_all(ui);
    close(lfd);
}

static void part_b() {
    printf("\n== B: data sent before accept(), listen(fd, 2)\n");
    int lfd = make_listener(2);
    int ui1 = ui_socket(true);
    int outq = -1, inq = -1;
    printf("%-34s %s\n", "ui1 connect()", err_name(try_connect(ui1)));
    printf("%-34s %s\n", "ui1 send(\"status\")", io_text(send(ui1, "status", 6, 0)).c_str());
    ioctl(ui1, SIOCOUTQ, &outq);
    printf("%-34s %d\n", "ui1 SIOCOUTQ", outq);
    printf("%-34s %s\n", "listener in ss -xl", ss_text().c_str());
    int afd = accept(lfd, nullptr, nullptr);
    printf("%-34s %s\n", "scand accept()", afd >= 0 ? "new fd" : err_name(errno));
    printf("%-34s %s\n", "listener in ss -xl", ss_text().c_str());
    ioctl(afd, SIOCINQ, &inq);
    printf("%-34s %d\n", "accepted socket SIOCINQ", inq);
    char buf[64] = {};
    ssize_t n = recv(afd, buf, sizeof(buf) - 1, 0);
    printf("%-34s %s \"%s\"\n", "accepted socket recv()", io_text(n).c_str(), buf);
    ioctl(ui1, SIOCOUTQ, &outq);
    printf("%-34s %d\n", "ui1 SIOCOUTQ after the recv()", outq);
    close(afd);
    close(ui1);
    close(lfd);
}

enum class server_step { nothing, accept_one, listen_10 };

static volatile sig_atomic_t alarms_seen;
static void on_alarm(int) { alarms_seen = alarms_seen + 1; }

struct blocked_run {
    int err;
    double connect_ms;
    double step_ms;
    int alarms;
};

// listen(fd, 2) with 3 clients queued (full), then one blocking UI connect().
// A forked child plays scand's step at 1 s; SIGALRM goes to the connecting process.
static blocked_run run_blocked(int sndtimeo_ms, server_step step, int alarm_ms,
                               bool sa_restart) {
    int lfd = make_listener(2);
    std::vector<int> queued = fill_queue(3);
    int fd = ui_socket(false);
    if (sndtimeo_ms > 0) {
        timeval tv{sndtimeo_ms / 1000, (sndtimeo_ms % 1000) * 1000};
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    }
    struct sigaction sa{};
    sa.sa_handler = on_alarm;
    sa.sa_flags = sa_restart ? SA_RESTART : 0;
    sigaction(SIGALRM, &sa, nullptr);
    alarms_seen = 0;

    int pipe_fd[2];
    if (pipe(pipe_fd) != 0) die("pipe");
    double t0 = now_ms();
    pid_t pid = -1;
    if (step != server_step::nothing) {
        pid = fork();
        if (pid == 0) {
            timespec one_s{1, 0};
            nanosleep(&one_s, nullptr);
            if (step == server_step::accept_one)
                accept(lfd, nullptr, nullptr);
            else
                listen(lfd, 10);
            double at = now_ms() - t0;
            if (write(pipe_fd[1], &at, sizeof(at)) != sizeof(at)) _exit(1);
            _exit(0);
        }
    }
    if (alarm_ms > 0) {
        itimerval it{};
        it.it_value.tv_usec = alarm_ms * 1000;
        setitimer(ITIMER_REAL, &it, nullptr);
    }
    blocked_run r{};
    r.err = try_connect(fd);
    r.connect_ms = now_ms() - t0;
    r.alarms = alarms_seen;
    r.step_ms = -1;
    if (pid > 0) {
        if (read(pipe_fd[0], &r.step_ms, sizeof(r.step_ms)) != sizeof(r.step_ms)) r.step_ms = -1;
        waitpid(pid, nullptr, 0);
    }
    close(pipe_fd[0]);
    close(pipe_fd[1]);
    close(fd);
    close_all(queued);
    close(lfd);
    return r;
}

static void print_blocked(const char *row, const char *timeo, const char *step,
                          const char *alarm, const blocked_run &r) {
    char step_ms[16] = "-";
    if (r.step_ms >= 0) snprintf(step_ms, sizeof(step_ms), "%.1f", r.step_ms);
    printf("%-4s %-11s %-13s %-15s %-12s %-10.1f %-8s %d\n", row, timeo, step, alarm,
           err_name(r.err), r.connect_ms, step_ms, r.alarms);
}

static void part_c() {
    printf("\n== C: blocking connect() on a full queue (listen(fd, 2), 3 clients queued)\n");
    printf("%-4s %-11s %-13s %-15s %-12s %-10s %-8s %s\n", "row", "SO_SNDTIMEO",
           "scand at 1 s", "SIGALRM 300 ms", "connect()", "elapsed_ms", "step_ms", "alarms");
    std::vector<double> ms;
    for (int run = 1; run <= 5; run++) {
        blocked_run r = run_blocked(500, server_step::nothing, 0, false);
        std::string row = "C1." + std::to_string(run);
        print_blocked(row.c_str(), "500 ms", "nothing", "no", r);
        ms.push_back(r.connect_ms);
    }
    std::sort(ms.begin(), ms.end());
    printf("C1   5 runs: median %.1f ms, min %.1f ms, max %.1f ms\n", ms[2], ms[0], ms[4]);
    print_blocked("C2", "none", "accept()", "no",
                  run_blocked(0, server_step::accept_one, 0, false));
    print_blocked("C3", "none", "listen(fd,10)", "no",
                  run_blocked(0, server_step::listen_10, 0, false));
    print_blocked("C4", "none", "nothing", "no SA_RESTART",
                  run_blocked(0, server_step::nothing, 300, false));
    print_blocked("C5", "none", "accept()", "SA_RESTART",
                  run_blocked(0, server_step::accept_one, 300, true));
    print_blocked("C6", "500 ms", "nothing", "SA_RESTART",
                  run_blocked(500, server_step::nothing, 300, true));
}

static void part_d() {
    rlimit rl{8192, 8192};
    if (setrlimit(RLIMIT_NOFILE, &rl) != 0) die("setrlimit");
    FILE *f = fopen("/proc/sys/net/core/somaxconn", "r");
    int somaxconn = -1;
    if (!f || fscanf(f, "%d", &somaxconn) != 1) die("somaxconn");
    fclose(f);
    printf("\n== D: backlog given to listen(); net.core.somaxconn = %d, RLIMIT_NOFILE = 8192\n",
           somaxconn);
    printf("%-9s %-14s %-12s %-11s %s\n", "backlog", "Send-Q", "connects ok", "next one",
           "Recv-Q when full");
    const int backlogs[] = {0, 1, 5, 100000, -1};
    for (int b : backlogs) {
        int lfd = make_listener(b);
        queues before = listener_queues();
        std::vector<int> ui;
        int stop = 0;
        while (ui.size() < 5000) {
            int fd = ui_socket(true);
            stop = try_connect(fd);
            if (stop != 0) {
                close(fd);
                break;
            }
            ui.push_back(fd);
        }
        queues after = listener_queues();
        printf("%-9d %-14ld %-12zu %-11s %ld\n", b, before.send_q, ui.size(),
               stop ? err_name(stop) : "none (cap)", after.recv_q);
        close_all(ui);
        close(lfd);
    }
}

static void part_e() {
    printf("\n== E: errors and the end of a listener\n");
    {
        int lfd = make_listener(5);
        int ui1 = ui_socket(true);
        try_connect(ui1);
        printf("%-62s %s\n", "E1  ui1 connected, listen(fd, 5): connect() again",
               err_name(try_connect(ui1)));
        printf("%-62s %s\n", "E1b ui1 connected, connect() again to /run/scand/missing.sock",
               err_name(try_connect(ui1, "/run/scand/missing.sock")));
        close(ui1);
        close(lfd);
    }
    {
        int lfd = make_listener(0);
        int ui1 = ui_socket(true);
        try_connect(ui1);
        printf("%-62s %s\n", "E1c ui1 connected, listen(fd, 0), queue full: connect() again",
               err_name(try_connect(ui1)));
        close(ui1);
        close(lfd);
    }
    {
        int lfd = make_listener(5);
        printf("%-62s %s\n", "E2  listening socket: connect() to its own path",
               err_name(try_connect(lfd)));
        close(lfd);
    }
    {
        unlink(control_path);
        int bfd = socket(AF_UNIX, SOCK_STREAM, 0);
        sockaddr_un a = addr_of(control_path);
        if (bind(bfd, (sockaddr *)&a, sizeof(a)) != 0) die("bind");
        int ui1 = ui_socket(true);
        printf("%-62s %s\n", "E2b bound socket, listen() never called: ui1 connect()",
               err_name(try_connect(ui1)));
        close(ui1);
        close(bfd);
    }
    {
        printf("E3  listen(fd, 5), ui1 and ui2 queued, then shutdown(SHUT_RD) on the listener\n");
        int lfd = make_listener(5);
        std::vector<int> ui = fill_queue(2);
        timeval tv{1, 0};
        setsockopt(lfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        printf("    %-40s %s\n", "listener shutdown(SHUT_RD)",
               err_name(shutdown(lfd, SHUT_RD) == 0 ? 0 : errno));
        printf("    %-40s %s\n", "listener in ss -xl", ss_text().c_str());
        int ui3 = ui_socket(true);
        printf("    %-40s %s\n", "ui3 connect()", err_name(try_connect(ui3)));
        int a1 = accept(lfd, nullptr, nullptr);
        printf("    %-40s %s\n", "accept() #1", a1 >= 0 ? "new fd" : err_name(errno));
        char buf[16] = {};
        send(ui[0], "status", 6, 0);
        ssize_t n = recv(a1, buf, sizeof(buf) - 1, 0);
        printf("    %-40s %s \"%s\"\n", "ui1 sends \"status\", accepted recv()",
               io_text(n).c_str(), buf);
        int a2 = accept(lfd, nullptr, nullptr);
        printf("    %-40s %s\n", "accept() #2", a2 >= 0 ? "new fd" : err_name(errno));
        double t0 = now_ms();
        int a3 = accept(lfd, nullptr, nullptr);
        int e3 = a3 >= 0 ? 0 : errno;
        printf("    %-40s %s after %.1f ms\n", "accept() #3, blocking, SO_RCVTIMEO 1 s",
               a3 >= 0 ? "new fd" : err_name(e3), now_ms() - t0);
        printf("    %-40s %s\n", "listener in ss -xl", ss_text().c_str());
        close(a1);
        close(a2);
        close(ui3);
        close_all(ui);
        close(lfd);
    }
    {
        printf("E4  listen(fd, 5), ui1 and ui2 queued, never accepted, then close(listener)\n");
        int lfd = make_listener(5);
        std::vector<int> ui = fill_queue(2);
        printf("    %-40s %s\n", "ui1 poll() before close", poll_text(ui[0]).c_str());
        close(lfd);
        char buf[16];
        for (size_t i = 0; i < ui.size(); i++) {
            std::string who = "ui" + std::to_string(i + 1);
            printf("    %-40s %s\n", (who + " poll()").c_str(), poll_text(ui[i]).c_str());
            printf("    %-40s %s\n", (who + " recv() #1").c_str(),
                   io_text(recv(ui[i], buf, sizeof(buf), 0)).c_str());
            printf("    %-40s %s\n", (who + " recv() #2").c_str(),
                   io_text(recv(ui[i], buf, sizeof(buf), 0)).c_str());
            printf("    %-40s %s\n", (who + " send(MSG_NOSIGNAL)").c_str(),
                   io_text(send(ui[i], "status", 6, MSG_NOSIGNAL)).c_str());
        }
        close_all(ui);
    }
    {
        printf("E5  as E4 with ui1 only, send() before recv()\n");
        int lfd = make_listener(5);
        std::vector<int> ui = fill_queue(1);
        close(lfd);
        char buf[16];
        printf("    %-40s %s\n", "ui1 send(MSG_NOSIGNAL)",
               io_text(send(ui[0], "status", 6, MSG_NOSIGNAL)).c_str());
        printf("    %-40s %s\n", "ui1 recv() #1", io_text(recv(ui[0], buf, sizeof(buf), 0)).c_str());
        printf("    %-40s %s\n", "ui1 recv() #2", io_text(recv(ui[0], buf, sizeof(buf), 0)).c_str());
        close_all(ui);
    }
    unlink(control_path);
}

int main() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    part_a();
    part_b();
    part_c();
    part_d();
    part_e();
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra connect_queue.cpp -o connect_queue
sudo install -d -o lab -g lab /run/scand && ./connect_queue
# -> == A: listen(fd, 2), scand never calls accept(), non-blocking clients
# -> client  connect  time_us  listener in ss -xl after it
# -> ui1     0        2        Recv-Q 1  Send-Q 2
# -> ui2     0        4        Recv-Q 2  Send-Q 2
# -> ui3     0        3        Recv-Q 3  Send-Q 2
# -> ui4     EAGAIN   3        Recv-Q 3  Send-Q 2
# ->
# -> == B: data sent before accept(), listen(fd, 2)
# -> ui1 connect()                      0
# -> ui1 send("status")                 6
# -> ui1 SIOCOUTQ                       768
# -> listener in ss -xl                 Recv-Q 1  Send-Q 2
# -> scand accept()                     new fd
# -> listener in ss -xl                 Recv-Q 0  Send-Q 2
# -> accepted socket SIOCINQ            6
# -> accepted socket recv()             6 "status"
# -> ui1 SIOCOUTQ after the recv()      0
# ->
# -> == C: blocking connect() on a full queue (listen(fd, 2), 3 clients queued)
# -> row  SO_SNDTIMEO scand at 1 s  SIGALRM 300 ms  connect()    elapsed_ms step_ms  alarms
# -> C1.1 500 ms      nothing       no              EAGAIN       508.1      -        0
# -> C1.2 500 ms      nothing       no              EAGAIN       503.8      -        0
# -> C1.3 500 ms      nothing       no              EAGAIN       503.8      -        0
# -> C1.4 500 ms      nothing       no              EAGAIN       503.8      -        0
# -> C1.5 500 ms      nothing       no              EAGAIN       503.5      -        0
# -> C1   5 runs: median 503.8 ms, min 503.5 ms, max 508.1 ms
# -> C2   none        accept()      no              0            1000.6     1000.5   0
# -> C3   none        listen(fd,10) no              0            1000.6     1000.4   0
# -> C4   none        nothing       no SA_RESTART   EINTR        300.5      -        1
# -> C5   none        accept()      SA_RESTART      0            1000.9     1000.7   1
# -> C6   500 ms      nothing       SA_RESTART      EINTR        300.1      -        1
# ->
# -> == D: backlog given to listen(); net.core.somaxconn = 4096, RLIMIT_NOFILE = 8192
# -> backlog   Send-Q         connects ok  next one    Recv-Q when full
# -> 0         0              1            EAGAIN      1
# -> 1         1              2            EAGAIN      2
# -> 5         5              6            EAGAIN      6
# -> 100000    4096           4097         EAGAIN      4097
# -> -1        4096           4097         EAGAIN      4097
# ->
# -> == E: errors and the end of a listener
# -> E1  ui1 connected, listen(fd, 5): connect() again              EISCONN
# -> E1b ui1 connected, connect() again to /run/scand/missing.sock  ENOENT
# -> E1c ui1 connected, listen(fd, 0), queue full: connect() again  EAGAIN
# -> E2  listening socket: connect() to its own path                EINVAL
# -> E2b bound socket, listen() never called: ui1 connect()         ECONNREFUSED
# -> E3  listen(fd, 5), ui1 and ui2 queued, then shutdown(SHUT_RD) on the listener
# ->     listener shutdown(SHUT_RD)               0
# ->     listener in ss -xl                       Recv-Q 2  Send-Q 5
# ->     ui3 connect()                            ECONNREFUSED
# ->     accept() #1                              new fd
# ->     ui1 sends "status", accepted recv()      6 "status"
# ->     accept() #2                              new fd
# ->     accept() #3, blocking, SO_RCVTIMEO 1 s   EINVAL after 0.0 ms
# ->     listener in ss -xl                       Recv-Q 0  Send-Q 5
# -> E4  listen(fd, 5), ui1 and ui2 queued, never accepted, then close(listener)
# ->     ui1 poll() before close                  POLLOUT
# ->     ui1 poll()                               POLLIN|POLLOUT|POLLERR|POLLHUP|POLLRDHUP
# ->     ui1 recv() #1                            ECONNRESET
# ->     ui1 recv() #2                            0
# ->     ui1 send(MSG_NOSIGNAL)                   EPIPE
# ->     ui2 poll()                               POLLIN|POLLOUT|POLLERR|POLLHUP|POLLRDHUP
# ->     ui2 recv() #1                            ECONNRESET
# ->     ui2 recv() #2                            0
# ->     ui2 send(MSG_NOSIGNAL)                   EPIPE
# -> E5  as E4 with ui1 only, send() before recv()
# ->     ui1 send(MSG_NOSIGNAL)                   EPIPE
# ->     ui1 recv() #1                            ECONNRESET
# ->     ui1 recv() #2                            0
```

</details>

Phần B là hình ở trên, đo bằng số:

- **`send()` trả 6 trước khi `scand` gọi `accept()`.** Client đã nối với embryo, nên gửi được ngay.
- **`SIOCOUTQ` của client là 768.** skb dữ liệu tính cho client như mục 4.2. skb 1 byte của `connect()` không có ở đây, vì `sock_wmalloc(newsk, ...)` tính nó cho embryo.
- **Listener có `Recv-Q 1`, rồi 0 sau `accept()`.** Với socket đang listen, `ss` in số kết nối chờ ở `Recv-Q` và backlog ở `Send-Q` ([diag.c L102-L115](https://github.com/torvalds/linux/blob/v6.8/net/unix/diag.c#L102-L115)). Sáu byte dữ liệu không tính vào đây.
- **Socket mới có `SIOCINQ` 6 và đọc được `"status"`.** Dữ liệu gửi trước `accept()` không mất.

Qua năm lần chạy (khối ở mục 5.2), `connect()` thành công của ui1, ui2, ui3 ở phần A có trung vị 4-5 µs, từ 2 tới 10 µs. `connect()` thất bại của ui4 có trung vị 8 µs, từ 4 tới 24 µs. Cả hai chạy trọn trong system call của client, không chờ `scand`.

### 5.2. Backlog

Listener đầy khi số skb trong hàng đợi của nó **lớn hơn** backlog: `skb_queue_len > sk_max_ack_backlog` ([af_unix.c L226-L229](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L226-L229)). Phép kiểm chạy trước khi thêm skb, nên `backlog + 1` kết nối chờ được. Hàng đợi `SOCK_DGRAM` ở mục 3.2 dùng cùng trường `sk_max_ack_backlog` và cùng phép so sánh `>`. Giá trị truyền cho `listen()` được so như số không dấu với `net.core.somaxconn`, và bị hạ xuống bằng nó nếu lớn hơn ([net/socket.c L1875-L1877](https://github.com/torvalds/linux/blob/v6.8/net/socket.c#L1875-L1877)).

<div align="center">

| `listen(fd, n)` | `Send-Q` của listener | Số `connect()` thành công | Lý do |
|:---|---:|---:|:---|
| 0 | 0 | 1 | `0 > 0` sai, kết nối đầu tiên vẫn vào |
| 2 | 2 | 3 | phần A: client thứ tư nhận `EAGAIN` |
| 5 | 5 | 6 | |
| 100000 | 4096 | 4097 | hạ xuống `somaxconn` 4096 |
| -1 | 4096 | 4097 | -1 là 4294967295 khi xem như số không dấu |

</div>

Khi hàng đợi đầy, client không chặn nhận `EAGAIN` ngay ([L1539-L1542](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1539-L1542)). Unix socket không bao giờ trả `EINPROGRESS`. `connect()` hoặc xong trong lời gọi, hoặc thất bại. Đây là khác biệt với TCP non-blocking ([connect.md mục 4](../../../../network/socket/connect/connect.md#4-connect-non-blocking)), và với hàng đợi TCP đầy, nơi server bỏ gói bắt tay để client tự gửi lại ([accept.md mục 3](../../../../network/socket/accept/accept.md#3-khi-hàng-đợi-đầy)).

Client chặn thì ngủ trong `unix_wait_for_peer`, trên hàng chờ `peer_wait` của listener ([L1443-L1463](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1443-L1463)). Mỗi lần thức dậy, nó chạy lại `connect()` từ đầu. Phần C kết thúc lần chờ theo bốn cách: timeout (C1), `accept()` (C2), `listen()` lại (C3), và signal (C4-C6). Khối dưới đây là năm lần chạy của cả chương trình:

<details>
<summary>Code</summary>

```bash
cat > summarize_runs.py <<'PY'
# Compare five runs of connect_queue: the timing columns as median and min-max,
# and every other word of the output for equality (column padding ignored).
# Run: python3 summarize_runs.py run1.txt run2.txt run3.txt run4.txt run5.txt
import re
import statistics
import sys

runs = [open(p).read().splitlines() for p in sys.argv[1:]]
times = {}


def note(key, value):
    times.setdefault(key, []).append(float(value))


def mask(line):
    # Hide the timing columns so the rest can be compared word for word.
    m = re.match(r"(ui\d\s+\S+\s+)(\d+)(\s.*)", line)
    if m:
        note(f"A {line.split()[0]} connect time_us", m.group(2))
        line = m.group(1) + "T" + m.group(3)
    m = re.match(r"C1\.\d\s", line)
    if m:
        nums = [c for c in line.split() if re.fullmatch(r"\d+\.\d", c)]
        note("C1 connect elapsed_ms", nums[0])
    m = re.match(r"(C[2-6])\s", line)
    if m:
        nums = [c for c in line.split() if re.fullmatch(r"\d+\.\d", c)]
        note(f"{m.group(1)} connect elapsed_ms", nums[0])
        if len(nums) > 1:
            note(f"{m.group(1)} scand step_ms", nums[1])
            note(f"{m.group(1)} connect - step ms",
                 round(float(nums[0]) - float(nums[1]), 1))
    m = re.search(r"after (\d+\.\d) ms", line)
    if m:
        note("E3 accept() #3 ms", m.group(1))
    return " ".join(re.sub(r"\d+\.\d", "T", line).split())


masked = [[mask(l) for l in r] for r in runs]
diff = sum(1 for i in range(len(masked[0]))
           if any(m[i] != masked[0][i] for m in masked[1:]))
print(f"runs {len(runs)}, lines per run {[len(r) for r in runs]}, "
      f"lines differing outside timing columns: {diff}")
print(f"{'value':<26} {'runs':<36} {'median':>7} {'min':>7} {'max':>7}")
for key, vals in times.items():
    shown = " ".join(f"{v:g}" for v in vals)
    if len(vals) > 5:
        shown = f"{len(vals)} values"
    print(f"{key:<26} {shown:<36} {statistics.median(vals):>7g} "
          f"{min(vals):>7g} {max(vals):>7g}")
PY
```

</details>

<details>
<summary>Output</summary>

```bash
for i in 1 2 3 4 5; do ./connect_queue > run$i.txt; done
python3 summarize_runs.py run1.txt run2.txt run3.txt run4.txt run5.txt
# -> runs 5, lines per run [69, 69, 69, 69, 69], lines differing outside timing columns: 0
# -> value                      runs                                  median     min     max
# -> A ui1 connect time_us      4 4 2 2 5                                  4       2       5
# -> A ui2 connect time_us      5 8 3 5 8                                  5       3       8
# -> A ui3 connect time_us      5 10 3 3 7                                 5       3      10
# -> A ui4 connect time_us      5 10 4 24 8                                8       4      24
# -> C1 connect elapsed_ms      25 values                              503.7   500.6   504.8
# -> C2 connect elapsed_ms      1000.8 1000.7 1000.8 1001.4 1000.7    1000.8  1000.7  1001.4
# -> C2 scand step_ms           1000.6 1000.5 1000.6 1001.1 1000.6    1000.6  1000.5  1001.1
# -> C2 connect - step ms       0.2 0.2 0.2 0.3 0.1                      0.2     0.1     0.3
# -> C3 connect elapsed_ms      1000.6 1000.6 1000.8 1001.7 1000.8    1000.8  1000.6  1001.7
# -> C3 scand step_ms           1000.5 1000.4 1000.7 1001.3 1000.7    1000.7  1000.4  1001.3
# -> C3 connect - step ms       0.1 0.2 0.1 0.4 0.1                      0.1     0.1     0.4
# -> C4 connect elapsed_ms      300.1 300.4 300.2 300.5 300.1          300.2   300.1   300.5
# -> C5 connect elapsed_ms      1000.7 1000.7 1000.9 1002.1 1000.6    1000.7  1000.6  1002.1
# -> C5 scand step_ms           1000.6 1000.6 1000.7 1001.7 1000.6    1000.6  1000.6  1001.7
# -> C5 connect - step ms       0.1 0.1 0.2 0.4 0                        0.1       0     0.4
# -> C6 connect elapsed_ms      300.2 300.4 300.2 300.2 300.1          300.2   300.1   300.4
# -> E3 accept() #3 ms          0 0 0 0 0                                  0       0       0
```

</details>

`strace` cho thấy kernel trả gì trước khi thư viện C nhận kết quả, ở các dòng có signal:

```bash
strace -o st.txt -s 40 -e trace=connect,write -e signal=SIGALRM ./connect_queue > /dev/null
sed -n '/C1   5 runs/,/== D:/p' st.txt | grep -E 'connect\(7,|SIGALRM|write\(1, "C[2-6]'
# -> connect(7, {sa_family=AF_UNIX, sun_path="/run/scand/control.sock"}, 110) = 0
# -> write(1, "C2   none        accept()      no       "..., 82) = 82
# -> connect(7, {sa_family=AF_UNIX, sun_path="/run/scand/control.sock"}, 110) = 0
# -> write(1, "C3   none        listen(fd,10) no       "..., 82) = 82
# -> connect(7, {sa_family=AF_UNIX, sun_path="/run/scand/control.sock"}, 110) = ? ERESTARTSYS (To be restarted if SA_RESTART is set)
# -> --- SIGALRM {si_signo=SIGALRM, si_code=SI_KERNEL} ---
# -> write(1, "C4   none        nothing       no SA_RES"..., 82) = 82
# -> connect(7, {sa_family=AF_UNIX, sun_path="/run/scand/control.sock"}, 110) = ? ERESTARTSYS (To be restarted if SA_RESTART is set)
# -> --- SIGALRM {si_signo=SIGALRM, si_code=SI_KERNEL} ---
# -> connect(7, {sa_family=AF_UNIX, sun_path="/run/scand/control.sock"}, 110) = 0
# -> write(1, "C5   none        accept()      SA_RESTAR"..., 82) = 82
# -> connect(7, {sa_family=AF_UNIX, sun_path="/run/scand/control.sock"}, 110) = -1 EINTR (Interrupted system call)
# -> --- SIGALRM {si_signo=SIGALRM, si_code=SI_KERNEL} ---
# -> write(1, "C6   500 ms      nothing       SA_RESTAR"..., 82) = 82
```

C4 và C5 cùng nhận `ERESTARTSYS` từ kernel. Ở C4, handler không có `SA_RESTART`, nên kernel đổi nó thành `EINTR` khi giao signal. Ở C5, kernel gọi lại `connect()`, và lần gọi sau trả 0 khi `scand` gọi `accept()`. C6 nhận thẳng `EINTR`, không qua `ERESTARTSYS`.

<div align="center">

| Dòng | Điều gì xảy ra trong lúc chờ | `connect()` trả về | Dòng source quyết định |
|:---|:---|:---|:---|
| C1 | `SO_SNDTIMEO` 500 ms hết hạn | `EAGAIN` sau trung vị 503.7 ms (500.6-504.8 ms, 25 lần chờ) | `unix_wait_for_peer`, rồi [L1540-L1542](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1540-L1542) |
| C2 | `scand` gọi `accept()` ở giây 1 | 0, trễ 0.1-0.3 ms sau `accept()` | `wake_up_interruptible`, [L1724](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1724) |
| C3 | `scand` gọi lại `listen(fd, 10)` | 0, trễ 0.1-0.4 ms | `wake_up_interruptible_all`, [L741-L742](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L741-L742) |
| C4 | `SIGALRM`, handler không có `SA_RESTART` | `EINTR` sau 300 ms | `-ERESTARTSYS` thành `-EINTR` khi giao signal |
| C5 | `SIGALRM`, handler có `SA_RESTART` | 0 sau `accept()` ở giây 1 | system call được gọi lại |
| C6 | `SIGALRM`, `SA_RESTART`, và có `SO_SNDTIMEO` | `EINTR` sau 300 ms | `sock_intr_errno` trả thẳng `-EINTR` |

</div>

Ba điều cần nhớ từ bảng:

- **Theo source, `accept()` đánh thức đúng một client chờ, còn `listen()` với backlog lớn hơn đánh thức tất cả.** `unix_wait_for_peer` chờ kiểu exclusive (`prepare_to_wait_exclusive`, [L1450](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1450)). Khi đánh thức, kernel dừng sau `nr_exclusive` waiter kiểu này ([kernel/sched/wait.c L92](https://github.com/torvalds/linux/blob/v6.8/kernel/sched/wait.c#L92)). `unix_accept` gọi `wake_up_interruptible`, tức `nr_exclusive` 1 ([L1724](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1724)). `unix_listen` gọi `wake_up_interruptible_all`, tức 0, không giới hạn, khi backlog tăng ([L741-L742](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L741-L742), [include/linux/wait.h L225-L227](https://github.com/torvalds/linux/blob/v6.8/include/linux/wait.h#L225-L227)). Phần C chỉ có một client chờ mỗi lần, nên lab không phân biệt hai cách này.
- **`SO_SNDTIMEO` là timeout của `connect()`.** `connect()` lấy thời gian chờ từ `sock_sndtimeo` ([L1492](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1492)). Hết hạn thì nhận `EAGAIN`, không phải `ETIMEDOUT`. Phần dư so với 500 ms là 0.6-4.8 ms ở khối năm lần chạy, và 8.1 ms ở lần chậm nhất của Output chính. Mọi giá trị đều khớp với cửa sổ 501-508 jiffy mà chương trình bên dưới suy ra từ cách timer wheel làm tròn lên, với `CONFIG_HZ=1000` của kernel trong VM (mục 3.2).
- **`SA_RESTART` không cứu được `connect()` có `SO_SNDTIMEO`.** Khi không có timeout, `sock_intr_errno` trả `-ERESTARTSYS`, và kernel gọi lại system call nếu handler có `SA_RESTART`. Khi có timeout, nó trả thẳng `-EINTR` ([include/net/sock.h L2616-L2619](https://github.com/torvalds/linux/blob/v6.8/include/net/sock.h#L2616-L2619)), và `-EINTR` không bao giờ được gọi lại ([arch/x86/kernel/signal.c L236-L255](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/signal.c#L236-L255)).

Chương trình dưới đây tính lại backlog sau khi bị hạ và cửa sổ thời gian của timer 500 ms:

<details>
<summary>Code</summary>

```bash
cat > derive.py <<'PY'
# Numbers derived from the kernel rules used by connect_queue.
# Run: python3 derive.py
import math

somaxconn = 4096
for backlog in (0, 1, 5, 100000, -1):
    as_unsigned = backlog & 0xffffffff          # (unsigned int)backlog in __sys_listen
    kept = somaxconn if as_unsigned > somaxconn else backlog
    print(f"listen backlog {backlog:>6}: unsigned {as_unsigned:>10}, "
          f"sk_max_ack_backlog {kept:>4}, connects until qlen > backlog {kept + 1:>4}")

hz = 1000                                                # CONFIG_HZ of the VM kernel (section 3.2)
jiffies = 0 * hz + math.ceil(500000 / (1000000 // hz))   # sock_set_timeout for 0 s 500000 us
level, gran = 1, 1 << (1 * 3)                            # 64 <= 500 < 512: level 1, LVL_GRAN(1)
print(f"SO_SNDTIMEO 500 ms at HZ={hz}: {jiffies} jiffies, wheel level {level}, "
      f"granularity {gran} jiffies, timer fires {jiffies + 1}..{jiffies + gran} jiffies after arming")
PY
```

</details>

<details>
<summary>Output</summary>

```bash
python3 derive.py
# -> listen backlog      0: unsigned          0, sk_max_ack_backlog    0, connects until qlen > backlog    1
# -> listen backlog      1: unsigned          1, sk_max_ack_backlog    1, connects until qlen > backlog    2
# -> listen backlog      5: unsigned          5, sk_max_ack_backlog    5, connects until qlen > backlog    6
# -> listen backlog 100000: unsigned     100000, sk_max_ack_backlog 4096, connects until qlen > backlog 4097
# -> listen backlog     -1: unsigned 4294967295, sk_max_ack_backlog 4096, connects until qlen > backlog 4097
# -> SO_SNDTIMEO 500 ms at HZ=1000: 500 jiffies, wheel level 1, granularity 8 jiffies, timer fires 501..508 jiffies after arming
```

</details>

### 5.3. Lỗi của connect()

`unix_stream_connect` kiểm theo thứ tự: tìm địa chỉ, trạng thái của listener, hàng đợi, rồi mới tới trạng thái của chính client. Lỗi của bước trước che lỗi của bước sau. Phần E của chương trình ở mục 5.1 cho từng trường hợp:

<div align="center">

| Dòng | Tình huống | Lỗi | Bước quyết định |
|:---|:---|:---|:---|
| E1 | client đã kết nối, `connect()` lại tới listener còn chỗ | `EISCONN` | trạng thái client, [L1570-L1573](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1570-L1573) |
| E1b | client đã kết nối, `connect()` tới đường dẫn không có | `ENOENT` | tìm địa chỉ, chạy trước |
| E1c | client đã kết nối, listener đầy | `EAGAIN` | hàng đợi, chạy trước |
| E2 | socket đang listen tự `connect()` tới địa chỉ của nó | `EINVAL` | trạng thái client, [L1574-L1576](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1574-L1576) |
| E2b | socket đã `bind()` nhưng chưa `listen()` | `ECONNREFUSED` | trạng thái listener, [L1533-L1535](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1533-L1535) |
| E3 | listener đã `shutdown(SHUT_RD)` | `ECONNREFUSED` | [L1536-L1537](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1536-L1537) |
| E4 | listener đóng, ui1 và ui2 còn trong hàng đợi | `recv()` đầu `ECONNRESET`, rồi 0; `send()` `EPIPE` | listener đóng từng embryo ([L656-L658](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L656-L658)), embryo đóng đặt lỗi cho client ([L640-L645](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L640-L645)) |
| E5 | như E4 với một client, `send()` trước `recv()` | `send()` `EPIPE`, rồi `recv()` `ECONNRESET` | `send()` chỉ xem `SEND_SHUTDOWN` ([L2212-L2213](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2212-L2213)), không xóa `sk_err` |

</div>

Các lỗi do địa chỉ (`ENOENT`, `EACCES`, `ECONNREFUSED` khi file không phải socket, `EPROTOTYPE` khi khác kiểu) đã có ở mục 2.2.

Dòng E3, E4 và E5 cho thấy số phận của các client đang chờ trong hàng đợi:

- **Listener `shutdown(SHUT_RD)` vẫn giữ các kết nối đã vào hàng đợi.** Client mới nhận `ECONNREFUSED`, nhưng hai client đã chờ vẫn được `accept()` và gửi nhận bình thường. Khi hàng đợi rỗng, `accept()` chặn trả ngay `EINVAL` thay vì ngủ ([L1715-L1719](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1715-L1719)). Một `accept()` đang ngủ lúc `shutdown()` cũng thức dậy và trả `EINVAL`, vì `unix_shutdown` gọi `sk_state_change` ([L2941](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2941)). Đây là cách cho một vòng `accept()` của `scand` thoát mà không cần đóng listener.
- **Listener đóng thì mọi embryo chưa `accept()` cũng bị đóng.** `unix_release_sock` lấy từng skb trong hàng đợi của listener và đóng embryo của nó ([L656-L658](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L656-L658)). Client của embryo đó nhận `sk_err = ECONNRESET` và cả hai chiều shutdown ([L640-L645](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L640-L645)). `poll()` của client báo `POLLIN|POLLOUT|POLLERR|POLLHUP|POLLRDHUP`. `recv()` đầu tiên trả `ECONNRESET`, các lần sau trả 0. `send()` trả `EPIPE`, và không xóa lỗi `ECONNRESET` đang chờ (dòng E5). Mục 8 bàn lại các quy tắc này cho kết nối đã `accept()`.

Chương trình dưới đây kiểm trường hợp `accept()` đang ngủ. Một thread của `scand` chặn trong `accept()`, và thread chính gọi `shutdown(SHUT_RD)` trên listener 100 ms sau. Chương trình chạy năm lần, mỗi lần một listener mới:

<details>
<summary>Code</summary>

```cpp
// shutdown(SHUT_RD) on scand's listening socket wakes a thread blocked in
// accept(): accept() returns -1 EINVAL, later accept() calls fail at once and
// new clients get ECONNREFUSED. Five runs, each with a new listener.
// Build and run:
//   sudo install -d -o lab -g lab -m 755 /run/scand
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread accept_shutdown.cpp -o accept_shutdown && ./accept_shutdown
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static const char* control_path = "/run/scand/control.sock";

static const char* err_name(int e) {
    switch (e) {
    case EINVAL: return "EINVAL";
    case ECONNREFUSED: return "ECONNREFUSED";
    default: return "other";
    }
}

static double now_us() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

static std::string result(int ret, int e) {
    return ret < 0 ? std::string("-1 ") + err_name(e) : std::to_string(ret);
}

int main() {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    strcpy(a.sun_path, control_path);
    printf("scand listens on %s (SOCK_STREAM, backlog 8); a thread blocks in accept(),\n", control_path);
    printf("the main thread calls shutdown(SHUT_RD) on the listener 100 ms later\n");
    printf("%-4s %-10s %-9s %-14s %-9s %s\n", "run", "accept()", "wake us", "accept() again", "again us",
           "new client connect()");
    std::vector<double> wakes;
    for (int run = 1; run <= 5; ++run) {
        unlink(control_path);
        int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
        if (bind(lfd, (sockaddr*)&a, sizeof a) != 0 || listen(lfd, 8) != 0) { perror("listen"); return 1; }
        int ret = 0, e = 0;
        double t_return = 0;
        std::thread acceptor([&] {
            ret = accept(lfd, nullptr, nullptr);
            e = errno;
            t_return = now_us();
        });
        usleep(100 * 1000);
        double t_shutdown = now_us();
        shutdown(lfd, SHUT_RD);
        acceptor.join();
        double wake = t_return - t_shutdown;
        wakes.push_back(wake);

        double t0 = now_us();
        int ret2 = accept(lfd, nullptr, nullptr);
        int e2 = errno;
        double again = now_us() - t0;

        int cfd = socket(AF_UNIX, SOCK_STREAM, 0);
        int ret3 = connect(cfd, (sockaddr*)&a, sizeof a);
        int e3 = errno;
        printf("%-4d %-10s %-9.1f %-14s %-9.1f %s\n", run, result(ret, e).c_str(), wake,
               result(ret2, e2).c_str(), again, result(ret3, e3).c_str());
        close(cfd);
        close(lfd);
    }
    unlink(control_path);
    std::sort(wakes.begin(), wakes.end());
    printf("wake-up (shutdown() call to accept() return): runs %zu, median %.1f us, min %.1f us, max %.1f us\n",
           wakes.size(), wakes[wakes.size() / 2], wakes.front(), wakes.back());
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
sudo install -d -o lab -g lab -m 755 /run/scand
g++ -std=c++17 -O2 -Wall -Wextra -pthread accept_shutdown.cpp -o accept_shutdown && ./accept_shutdown
# -> scand listens on /run/scand/control.sock (SOCK_STREAM, backlog 8); a thread blocks in accept(),
# -> the main thread calls shutdown(SHUT_RD) on the listener 100 ms later
# -> run  accept()   wake us   accept() again again us  new client connect()
# -> 1    -1 EINVAL  247.3     -1 EINVAL      36.3      -1 ECONNREFUSED
# -> 2    -1 EINVAL  169.2     -1 EINVAL      29.9      -1 ECONNREFUSED
# -> 3    -1 EINVAL  138.3     -1 EINVAL      23.5      -1 ECONNREFUSED
# -> 4    -1 EINVAL  96.2      -1 EINVAL      25.2      -1 ECONNREFUSED
# -> 5    -1 EINVAL  134.8     -1 EINVAL      32.5      -1 ECONNREFUSED
# -> wake-up (shutdown() call to accept() return): runs 5, median 138.3 us, min 96.2 us, max 247.3 us
```

</details>

Cả năm lần, `accept()` đang ngủ trả `EINVAL` sau trung vị 138.3 µs, từ 96.2 tới 247.3 µs. `sk_state_change` của listener là `sock_def_wakeup`, hàm đánh thức mọi task trên hàng chờ của socket ([net/core/sock.c L3310-L3319](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L3310-L3319)). Thức dậy, `accept()` thấy hàng đợi rỗng và cờ `RCV_SHUTDOWN`, nên dừng chờ mà không có lỗi ([net/core/datagram.c L104-L106](https://github.com/torvalds/linux/blob/v6.8/net/core/datagram.c#L104-L106)), và `unix_accept` đổi kết quả đó thành `EINVAL` ([L1715-L1719](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1715-L1719)). Lần `accept()` sau trả `EINVAL` ngay, không ngủ, và client mới nhận `ECONNREFUSED`.

## 6. Danh tính của bên kia

Một daemon như `scand` cần biết ai đang gửi lệnh tới nó: lệnh "xóa file trong quarantine" chỉ được nhận từ root. Pipe và shared memory không cho biết điều này. Unix socket cho biết, vì chính kernel ghi pid, uid, gid. `SO_PEERCRED` và `SO_PEERPIDFD` đọc lại thứ kernel đã ghi, và không bên nào sửa được. Với `SCM_CREDENTIALS`, process bên kia được tự khai, nhưng `scm_check_creds` chỉ nhận pid là tgid của chính nó, và uid, gid là real, effective hay saved id của nó ([net/core/scm.c L46-L63](https://github.com/torvalds/linux/blob/v6.8/net/core/scm.c#L46-L63)). Muốn khai giá trị khác, nó phải có `CAP_SYS_ADMIN` cho pid, `CAP_SETUID` cho uid, `CAP_SETGID` cho gid (mục 6.3). Có ba cơ chế, khác nhau ở thời điểm kernel ghi và ở loại uid được ghi:

<div align="center">

| Cơ chế | Đọc bằng | Kernel ghi lúc | uid và gid | Kiểu socket |
|:---|:---|:---|:---|:---|
| `SO_PEERCRED` | `getsockopt()` | `listen()`, `connect()`, `socketpair()` | effective | stream, seqpacket |
| `SO_PEERPIDFD` | `getsockopt()`, trả một pidfd | như `SO_PEERCRED` | không có | stream, seqpacket |
| `SCM_CREDENTIALS` | control message của `recvmsg()` | mỗi lần gửi | real | cả ba kiểu, bên nhận bật `SO_PASSCRED` |

</div>

### 6.1. SO_PEERCRED

`getsockopt(fd, SOL_SOCKET, SO_PEERCRED)` trả một `struct ucred` gồm pid, uid, gid. `sk_getsockopt` đọc cặp `sk_peer_pid`, `sk_peer_cred` đã lưu trong socket và đổi qua `cred_to_ucred` ([net/core/sock.c L1750-L1763](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L1750-L1763)). Hàm này trả pid theo PID namespace của người gọi, và uid, gid là **effective** uid, gid của bên kia ([L1564-L1575](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L1564-L1575)). Cặp này chỉ được ghi ở ba chỗ:

<div align="center">

| Lời gọi | Socket được ghi | Ghi danh tính của | Source |
|:---|:---|:---|:---|
| `listen()` | listener | process gọi `listen()` | `init_peercred(sk)`, [af_unix.c L746](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L746) |
| `connect()` | embryo, sau này là socket của `accept()` | client | `init_peercred(newsk)`, [L1600](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1600) |
| `connect()` | socket của client | listener, tức danh tính đã ghi lúc `listen()` | `copy_peercred(sk, other)`, [L1630](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1630) |
| `socketpair()` | cả hai đầu | process gọi `socketpair()` | [L1672-L1673](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1672-L1673) |

</div>

`accept()` không ghi gì. Nó chỉ trao embryo đã được ghi trong `connect()` ([init_peercred và copy_peercred, L686-L724](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L686-L724)).

Chương trình dưới đây cho `scand` chạy root, listen ở `/run/scand/control.sock`, và đổi một yếu tố mỗi dòng. Mỗi bên in pid, uid của chính nó và `SO_PEERCRED` của socket nó giữ:

<details>
<summary>Code</summary>

```cpp
// Shows when the kernel captures the peer credentials of an AF_UNIX stream
// socket (SO_PEERCRED, SO_PEERPIDFD): at listen(), connect() and socketpair(),
// never again. Needs root and the users ui, updater, scand. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra peer_cred.cpp -o peer_cred && sudo ./peer_cred
#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <string>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static const char *ctl_path = "/run/scand/control.sock";
static const char *notify_path = "/run/scand/notify.sock";
static uid_t ui_uid, scand_uid;

static const char *err_name(int e) {
    switch (e) {
    case EPERM: return "EPERM";
    case ESRCH: return "ESRCH";
    case EINVAL: return "EINVAL";
    case ENOENT: return "ENOENT";
    case ENODATA: return "ENODATA";
    default: return strerror(e);
    }
}

static void die(const char *what) {
    fprintf(stderr, "%s: %s\n", what, err_name(errno));
    exit(1);
}

// Lines written by any process of a row, printed by the main process in order.
static char (*slot)[128];
static void put(int i, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(slot[i], sizeof slot[i], fmt, ap);
    va_end(ap);
}
static void flush_slots() {
    for (int i = 0; i < 16; i++) {
        size_t n = strlen(slot[i]);
        while (n > 0 && slot[i][n - 1] == ' ') slot[i][--n] = 0;
        if (n) printf("%s\n", slot[i]);
    }
    memset(slot, 0, 16 * sizeof slot[0]);
}

static uid_t uid_of(const char *name) {
    struct passwd *pw = getpwnam(name);
    if (!pw) die(name);
    return pw->pw_uid;
}

static void become(uid_t uid) {  // gid of every lab user equals its uid
    if (setgroups(0, nullptr) || setresgid(uid, uid, uid) || setresuid(uid, uid, uid))
        die("become");
}

static sockaddr_un addr_of(const char *path) {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    strcpy(a.sun_path, path);
    return a;
}

static int listen_at(const char *path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un a = addr_of(path);
    unlink(path);
    if (bind(fd, (sockaddr *)&a, sizeof a) || chmod(path, 0666) || listen(fd, 8))
        die("listen_at");
    return fd;
}

static int connect_to(const char *path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un a = addr_of(path);
    if (connect(fd, (sockaddr *)&a, sizeof a)) die("connect");
    return fd;
}

static ucred peer_of(int fd) {
    ucred c{};
    socklen_t len = sizeof c;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &c, &len)) die("SO_PEERCRED");
    return c;
}

// One table line: who is asking (real values) and what SO_PEERCRED says.
static void put_side(int i, const char *side, int fd) {
    ucred c = peer_of(fd);
    put(i, "  %-16s %6d %6u %7u | %6d %5u %5u", side, getpid(), getuid(), geteuid(),
        c.pid, c.uid, c.gid);
}

static void put_header(int i) {
    put(i, "  %-16s %6s %6s %7s | %6s %5s %5s", "side", "getpid", "getuid", "geteuid",
        "p.pid", "p.uid", "p.gid");
}

static void wait_byte(int fd) {
    char b;
    if (read(fd, &b, 1) != 1) die("wait_byte");
}
static void send_byte(int fd) {
    if (write(fd, "x", 1) != 1) die("send_byte");
}

static void reap(pid_t pid) {
    if (waitpid(pid, nullptr, 0) != pid) die("waitpid");
}

static void row_plain() {
    printf("row 1  plain: scand (root) listens and accepts, ui connects\n");
    int lfd = listen_at(ctl_path);
    put_header(0);
    pid_t pid = fork();
    if (pid == 0) {
        become(ui_uid);
        int fd = connect_to(ctl_path);
        put_side(2, "ui client", fd);
        _exit(0);
    }
    int cfd = accept(lfd, nullptr, nullptr);
    put_side(1, "scand accepted", cfd);
    reap(pid);
    close(cfd);
    close(lfd);
    flush_slots();
}

static void row_listen_then_drop() {
    printf("row 2  scand listens as root, then setresuid(%u,%u,%u), then ui connects\n",
           scand_uid, scand_uid, scand_uid);
    int ready[2];
    if (pipe(ready)) die("pipe");
    put_header(0);
    pid_t server = fork();
    if (server == 0) {
        int lfd = listen_at(ctl_path);
        become(scand_uid);
        send_byte(ready[1]);
        int cfd = accept(lfd, nullptr, nullptr);
        put_side(1, "scand accepted", cfd);
        _exit(0);
    }
    wait_byte(ready[0]);
    pid_t client = fork();
    if (client == 0) {
        become(ui_uid);
        int fd = connect_to(ctl_path);
        put_side(2, "ui client", fd);
        _exit(0);
    }
    reap(client);
    reap(server);
    close(ready[0]);
    close(ready[1]);
    unlink(ctl_path);
    flush_slots();
}

static void row_connect_then_exit() {
    printf("row 3  ui connects, forks a child that keeps the fd, exits and is reaped\n");
    int lfd = listen_at(ctl_path);
    int go[2];
    if (pipe(go)) die("pipe");
    put_header(0);
    pid_t parent = fork();
    if (parent == 0) {
        become(ui_uid);
        int fd = connect_to(ctl_path);
        put_side(1, "ui parent", fd);
        if (fork() == 0) {
            wait_byte(go[0]);  // parent is gone by now
            put_side(2, "ui child (fd)", fd);
            dprintf(fd, "%d", getpid());
            _exit(0);
        }
        _exit(0);
    }
    int cfd = accept(lfd, nullptr, nullptr);
    reap(parent);
    send_byte(go[1]);
    char buf[16] = {};
    if (read(cfd, buf, sizeof buf - 1) <= 0) die("read");
    put_side(3, "scand accepted", cfd);
    ucred c = peer_of(cfd);
    int k = kill(c.pid, 0);
    int e = errno;
    std::string proc = "/proc/" + std::to_string(c.pid);
    put(4, "  data on the socket came from pid %s", buf);
    put(5, "  kill(%d, 0) = %d %s, %s exists: %s", c.pid, k, k ? err_name(e) : "",
        proc.c_str(), access(proc.c_str(), F_OK) == 0 ? "yes" : "no");
    close(go[0]);
    close(go[1]);
    close(cfd);
    close(lfd);
    flush_slots();
}

static void row_real_vs_effective() {
    printf("row 4  root process calls setresgid(%u,0,0) and setresuid(%u,0,0), then\n"
           "       connects to scand (SO_PEERCRED) and sends to notify (SO_PASSCRED)\n",
           ui_uid, ui_uid);
    int lfd = listen_at(ctl_path);
    int nfd = socket(AF_UNIX, SOCK_DGRAM, 0);
    sockaddr_un na = addr_of(notify_path);
    int one = 1;
    unlink(notify_path);
    if (bind(nfd, (sockaddr *)&na, sizeof na) ||
        setsockopt(nfd, SOL_SOCKET, SO_PASSCRED, &one, sizeof one))
        die("notify");
    put_header(0);
    pid_t pid = fork();
    if (pid == 0) {
        if (setresgid(ui_uid, 0, 0) || setresuid(ui_uid, 0, 0)) die("setres");
        int fd = connect_to(ctl_path);
        put_side(2, "mixed client", fd);
        int dfd = socket(AF_UNIX, SOCK_DGRAM, 0);
        if (sendto(dfd, "x", 1, 0, (sockaddr *)&na, sizeof na) != 1) die("sendto");
        _exit(0);
    }
    int cfd = accept(lfd, nullptr, nullptr);
    put_side(1, "scand accepted", cfd);
    char data[8];
    alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(ucred))];
    iovec iov{data, sizeof data};
    msghdr m{};
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    m.msg_control = ctl;
    m.msg_controllen = sizeof ctl;
    if (recvmsg(nfd, &m, 0) != 1) die("recvmsg");
    cmsghdr *h = CMSG_FIRSTHDR(&m);
    ucred sc{};
    memcpy(&sc, CMSG_DATA(h), sizeof sc);
    put(3, "  %-16s %6s %6s %7s | %6d %5u %5u  (SCM_CREDENTIALS)", "notify received", "", "",
        "", sc.pid, sc.uid, sc.gid);
    reap(pid);
    close(cfd);
    close(lfd);
    close(nfd);
    unlink(notify_path);
    flush_slots();
}

static void row_socketpair() {
    printf("row 5  ui process calls socketpair(), then fork(); each side asks its end\n");
    put_header(0);
    pid_t pid = fork();
    if (pid == 0) {
        become(ui_uid);
        int sv[2];
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv)) die("socketpair");
        pid_t child = fork();
        if (child == 0) {
            close(sv[0]);
            put_side(2, "child, sv[1]", sv[1]);
            _exit(0);
        }
        close(sv[1]);
        put_side(1, "parent, sv[0]", sv[0]);
        reap(child);
        _exit(0);
    }
    reap(pid);
    flush_slots();
}

static std::string fdinfo_pid(int fd) {
    std::string path = "/proc/self/fdinfo/" + std::to_string(fd);
    FILE *f = fopen(path.c_str(), "r");
    char line[128];
    std::string out = "?";
    while (f && fgets(line, sizeof line, f))
        if (strncmp(line, "Pid:", 4) == 0) out = std::to_string(atoi(line + 4));
    if (f) fclose(f);
    return out;
}

static char proc_state(pid_t pid) {
    std::string path = "/proc/" + std::to_string(pid) + "/stat";
    FILE *f = fopen(path.c_str(), "r");
    char state = '-';
    if (f) {
        if (fscanf(f, "%*d (%*[^)]) %c", &state) != 1) state = '?';
        fclose(f);
    }
    return state;
}

static void put_pidfd_row(int i, const char *stage, int cfd, int first, pid_t pid) {
    int fd = -1;
    socklen_t len = sizeof fd;
    std::string got;
    if (getsockopt(cfd, SOL_SOCKET, SO_PEERPIDFD, &fd, &len) == 0)
        got = "fd " + std::to_string(fd);
    else
        got = std::string("-1 ") + err_name(errno);
    std::string new_pid = fd >= 0 ? fdinfo_pid(fd) : "-";
    pollfd p{first, POLLIN, 0};
    poll(&p, 1, 0);
    ucred c = peer_of(cfd);
    put(i, "  %-7s %5c | %-12s %6s | %6s %-6s | %5d", stage, proc_state(pid), got.c_str(),
        new_pid.c_str(), fdinfo_pid(first).c_str(), (p.revents & POLLIN) ? "POLLIN" : "0",
        c.pid);
}

static void row_pidfd() {
    int lfd = listen_at(ctl_path);
    int go[2];
    if (pipe(go)) die("pipe");
    pid_t pid = fork();
    if (pid == 0) {
        become(ui_uid);
        close(go[1]);
        int fd = connect_to(ctl_path);
        char b;
        if (read(go[0], &b, 1) != 0) die("read");  // EOF from scand means: exit now
        close(fd);
        _exit(0);
    }
    close(go[0]);
    printf("row 6  SO_PEERPIDFD on scand's accepted socket; ui client pid %d\n", pid);
    int cfd = accept(lfd, nullptr, nullptr);
    int first = -1;
    socklen_t len = sizeof first;
    if (getsockopt(cfd, SOL_SOCKET, SO_PEERPIDFD, &first, &len)) die("SO_PEERPIDFD");
    put(0, "  first SO_PEERPIDFD = fd %d (taken while the client runs)", first);
    std::string f = std::to_string(first);
    put(1, "  %-7s %5s | %-12s %6s | %6s %-6s | %5s", "client", "/proc", "SO_PEERPIDFD", "fdinfo",
        "fdinfo", "poll", "p.pid");
    put(2, "  %-7s %5s | %-12s %6s | %6s %-6s | %5s", "", "state", "called now", "Pid",
        ("Pid " + f).c_str(), ("fd " + f).c_str(), "");
    put_pidfd_row(3, "running", cfd, first, pid);
    close(go[1]);
    siginfo_t si{};
    if (waitid(P_PID, pid, &si, WEXITED | WNOWAIT)) die("waitid");
    put_pidfd_row(4, "zombie", cfd, first, pid);
    reap(pid);
    put_pidfd_row(5, "reaped", cfd, first, pid);
    close(cfd);
    close(lfd);
    flush_slots();
}

int main() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    slot = (char(*)[128])mmap(nullptr, 16 * 128, PROT_READ | PROT_WRITE,
                              MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    ui_uid = uid_of("ui");
    scand_uid = uid_of("scand");
    printf("scand socket %s, ids: root 0, ui %u, scand %u (gid = uid)\n", ctl_path, ui_uid,
           scand_uid);
    printf("p.pid p.uid p.gid = SO_PEERCRED of the socket that side holds\n\n");
    row_plain();
    row_listen_then_drop();
    row_connect_then_exit();
    row_real_vs_effective();
    row_socketpair();
    row_pidfd();
    unlink(ctl_path);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra peer_cred.cpp -o peer_cred && sudo ./peer_cred
# -> scand socket /run/scand/control.sock, ids: root 0, ui 1001, scand 1003 (gid = uid)
# -> p.pid p.uid p.gid = SO_PEERCRED of the socket that side holds
# ->
# -> row 1  plain: scand (root) listens and accepts, ui connects
# ->   side             getpid getuid geteuid |  p.pid p.uid p.gid
# ->   scand accepted     2465      0       0 |   2466  1001  1001
# ->   ui client          2466   1001    1001 |   2465     0     0
# -> row 2  scand listens as root, then setresuid(1003,1003,1003), then ui connects
# ->   side             getpid getuid geteuid |  p.pid p.uid p.gid
# ->   scand accepted     2467   1003    1003 |   2468  1001  1001
# ->   ui client          2468   1001    1001 |   2467     0     0
# -> row 3  ui connects, forks a child that keeps the fd, exits and is reaped
# ->   side             getpid getuid geteuid |  p.pid p.uid p.gid
# ->   ui parent          2469   1001    1001 |   2465     0     0
# ->   ui child (fd)      2470   1001    1001 |   2465     0     0
# ->   scand accepted     2465      0       0 |   2469  1001  1001
# ->   data on the socket came from pid 2470
# ->   kill(2469, 0) = -1 ESRCH, /proc/2469 exists: no
# -> row 4  root process calls setresgid(1001,0,0) and setresuid(1001,0,0), then
# ->        connects to scand (SO_PEERCRED) and sends to notify (SO_PASSCRED)
# ->   side             getpid getuid geteuid |  p.pid p.uid p.gid
# ->   scand accepted     2465      0       0 |   2471     0     0
# ->   mixed client       2471   1001       0 |   2465     0     0
# ->   notify received                        |   2471  1001  1001  (SCM_CREDENTIALS)
# -> row 5  ui process calls socketpair(), then fork(); each side asks its end
# ->   side             getpid getuid geteuid |  p.pid p.uid p.gid
# ->   parent, sv[0]      2472   1001    1001 |   2472  1001  1001
# ->   child, sv[1]       2473   1001    1001 |   2472  1001  1001
# -> row 6  SO_PEERPIDFD on scand's accepted socket; ui client pid 2474
# ->   first SO_PEERPIDFD = fd 6 (taken while the client runs)
# ->   client  /proc | SO_PEERPIDFD fdinfo | fdinfo poll   | p.pid
# ->           state | called now      Pid |  Pid 6 fd 6   |
# ->   running     S | fd 7           2474 |   2474 0      |  2474
# ->   zombie      Z | fd 5           2474 |   2474 POLLIN |  2474
# ->   reaped      - | -1 EINVAL         - |     -1 POLLIN |  2474
```

</details>

<div align="center">

| Dòng | Đầu vào đổi | Ai đọc | `SO_PEERCRED` trả | Vì sao |
|:---|:---|:---|:---|:---|
| 1 | không đổi gì | `scand` | pid, uid của client | embryo ghi client |
| 1 | không đổi gì | UI client | pid của `scand`, uid 0 | client chép từ listener |
| 2 | `scand` hạ xuống uid 1003 sau `listen()` | UI client | uid 0, không phải 1003 | listener giữ cred cũ từ lúc `listen()` |
| 3 | client `fork()`, rồi process cha thoát | `scand` | pid 2469 của process cha đã chết | embryo ghi lúc process cha gọi `connect()` |
| 4 | client có real uid 1001, effective uid 0 | `scand` | uid 0; `SCM_CREDENTIALS` cho 1001 | `SO_PEERCRED` lấy euid |
| 5 | `socketpair()` rồi `fork()` | cả hai đầu | pid 2472 của process tạo cặp | cả hai đầu ghi process gọi `socketpair()` |

</div>

Bốn kết quả cần nhớ:

- **Danh tính được ghi một lần và không bao giờ cập nhật.** Ở dòng 2, `setresuid()` tạo `struct cred` mới, nhưng listener vẫn giữ tham chiếu tới cred cũ. Client thấy `scand` là root dù `scand` đã hạ quyền. Ở dòng 3, `fork()` chép fd chứ không chép socket, nên `scand` vẫn thấy pid của process cha. Dữ liệu thì đến từ process con 2470.
- **Pid có thể đã chết.** `sk_peer_pid` giữ tham chiếu tới `struct pid`, và `pid_vnr` đọc con số trong đó mà không cần task ([kernel/pid.c L475-L492](https://github.com/torvalds/linux/blob/v6.8/kernel/pid.c#L475-L492)). Ở dòng 3, `kill(2469, 0)` trả `ESRCH` nhưng `SO_PEERCRED` vẫn trả 2469. Một process mới có thể nhận lại số 2469, và server dùng pid đó để đọc `/proc` hay gửi signal sẽ chạm nhầm process.
- **`SO_PEERCRED` cho effective uid, `SCM_CREDENTIALS` cho real uid.** Dòng 4 là cùng một process, cùng một thời điểm, cho hai uid khác nhau. Server kiểm quyền nên kiểm effective uid, vì đó là uid kernel dùng để kiểm quyền của process.
- **Hai đầu của `socketpair()` không biết gì về nhau.** Cả hai đều thấy process đã tạo cặp. Process con không dùng `SO_PEERCRED` để biết bên kia là cha của nó được.

Nếu chỉ cần uid thì `SO_PEERCRED` là đủ và an toàn: client không đổi được giá trị này, và uid không bị dùng lại như pid. `dbus-daemon` xác thực mọi client bằng `SO_PEERCRED` (mục 11.3).

### 6.2. SO_PEERPIDFD

`SO_PEERPIDFD` giải quyết chuyện pid bị dùng lại. Nó trả một pidfd, tức một fd trỏ tới `struct pid` mà socket đang giữ, không phải một con số ([net/core/sock.c L1765-L1795](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L1765-L1795)). Hằng số này có từ Linux 6.5 ([include/uapi/asm-generic/socket.h L135-L136 ở v6.5](https://github.com/torvalds/linux/blob/v6.5/include/uapi/asm-generic/socket.h#L135-L136)). Pidfd trỏ đúng một process: nếu process đó đã chết và số pid được cấp lại, pidfd không trỏ tới process mới. `poll()` trên pidfd báo `POLLIN` khi process kết thúc ([pidfd_open(2)](https://manpages.ubuntu.com/manpages/noble/man2/pidfd_open.2.html#Use_cases_for_PID_file_descriptors)).

Dòng 6 của chương trình ở mục 6.1 gọi `SO_PEERPIDFD` ở ba lúc: khi client còn chạy, khi client đã thoát nhưng chưa được `wait()` (zombie), và khi đã được `wait()`. Ngoài ra, một pidfd lấy ngay từ đầu, lúc client còn chạy, được giữ lại và kiểm lại ở cả ba lúc. Bảng gọi nó là pidfd đầu tiên:

<div align="center">

| Trạng thái client | `SO_PEERPIDFD` gọi lúc đó | `Pid:` trong fdinfo của pidfd đầu tiên | `poll()` pidfd đầu tiên | `SO_PEERCRED` |
|:---|:---|:---|:---|:---|
| đang chạy | fd mới | 2474 | không có sự kiện | 2474 |
| zombie | fd mới | 2474 | `POLLIN` | 2474 |
| đã `wait()` | `EINVAL` | -1 | `POLLIN` | 2474 |

</div>

`pidfd_prepare` trả `EINVAL` khi `struct pid` không còn task nào ([kernel/fork.c L2180-L2181](https://github.com/torvalds/linux/blob/v6.8/kernel/fork.c#L2180-L2181)). Ngoài lỗi đó, nó chỉ còn các lỗi cấp fd và file thông thường như `EMFILE` ([L2137-L2146](https://github.com/torvalds/linux/blob/v6.8/kernel/fork.c#L2137-L2146)). Zombie vẫn gắn với pid của nó cho tới khi process cha `wait()`, nên lần gọi thứ hai vẫn thành công. Pidfd lấy từ trước vẫn dùng được sau khi process bị `wait()`: fdinfo của nó in `Pid: -1`, và nó vẫn báo `POLLIN`.

Cách dùng rút ra từ bảng: server lấy pidfd ngay sau `accept()`, rồi làm mọi việc theo pid qua pidfd, như gửi signal bằng `pidfd_send_signal()`. Nhận `EINVAL` nghĩa là client đã thoát và đã được `wait()`, kể cả khi nó thoát lúc kết nối còn nằm trong hàng đợi listen. Khi đó server không còn gì để xác minh và nên đóng kết nối.

### 6.3. SCM_CREDENTIALS

`SCM_CREDENTIALS` gắn danh tính vào từng message. Bên gửi không cần làm gì. Khi gửi, `maybe_add_creds` ghi vào skb tgid và **real** uid, gid của process gửi nếu `unix_passcred_enabled` đúng ([af_unix.c L1856-L1865](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1856-L1865)). Hàm này đúng khi một trong hai bên đã bật `SO_PASSCRED` hay `SO_PASSPIDFD`, hoặc khi socket nhận chưa có `struct socket`, tức embryo chưa được `accept()` ([L1841-L1849](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1841-L1849)). Comment trong source viết: *"We include credentials if source or destination socket asserted SOCK_PASSCRED."* Khi nhận, kernel đổi pid theo PID namespace của bên nhận ([include/net/scm.h L58-L65](https://github.com/torvalds/linux/blob/v6.8/include/net/scm.h#L58-L65)) và viết một control message nếu bên nhận có `SO_PASSCRED` ([L161-L189](https://github.com/torvalds/linux/blob/v6.8/include/net/scm.h#L161-L189)). Kiểu socket nào cũng dùng được, kể cả datagram không kết nối, nơi `SO_PEERCRED` không có nghĩa. Bên gửi cũng có thể tự đặt một control message `SCM_CREDENTIALS`. Khi đó kernel kiểm giá trị đó có đúng là danh tính bên gửi được phép khai không.

Chương trình dưới đây cho `scand` nhận datagram ở `/run/scand/notify.sock`. Dòng 1 in từng byte của control buffer. Dòng 2 tắt `SO_PASSCRED`. Dòng 3 cho bên gửi tự điền `SCM_CREDENTIALS`, đổi một trường mỗi lần, với quyền `ui` và quyền root. Dòng 4 cho thấy autobind của bên gửi. Dòng 5 bật thêm `SO_PASSPIDFD`:

<details>
<summary>Code</summary>

```cpp
// Shows the credentials the kernel attaches to each AF_UNIX datagram
// (SCM_CREDENTIALS, SCM_PIDFD): the bytes of the control message, the checks
// on sender-supplied credentials, and autobind. Needs root and the user ui.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra scm_creds.cpp -o scm_creds && sudo ./scm_creds
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <grp.h>
#include <pwd.h>
#include <signal.h>
#include <string>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static const char *notify_path = "/run/scand/notify.sock";
static uid_t ui_uid;

static const char *err_name(int e) {
    switch (e) {
    case EPERM: return "EPERM";
    case ESRCH: return "ESRCH";
    case EINVAL: return "EINVAL";
    case EAGAIN: return "EAGAIN";
    default: return strerror(e);
    }
}

static void die(const char *what) {
    fprintf(stderr, "%s: %s\n", what, err_name(errno));
    exit(1);
}

static void become(uid_t uid) {  // gid of every lab user equals its uid
    if (setgroups(0, nullptr) || setresgid(uid, uid, uid) || setresuid(uid, uid, uid))
        die("become");
}

static sockaddr_un notify_addr() {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    strcpy(a.sun_path, notify_path);
    return a;
}

static int open_receiver(int passcred, int passpidfd) {
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    sockaddr_un a = notify_addr();
    unlink(notify_path);
    if (bind(fd, (sockaddr *)&a, sizeof a) || chmod(notify_path, 0666)) die("bind");
    if (setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &passcred, sizeof passcred) ||
        setsockopt(fd, SOL_SOCKET, SO_PASSPIDFD, &passpidfd, sizeof passpidfd))
        die("setsockopt");
    return fd;
}

// Result line of a sender, written in a child and printed by the parent.
static char *shared;

// Sends "scan-done" to notify; uc != nullptr adds SCM_CREDENTIALS
// with the given cmsg_len. Returns sendmsg()'s result or -errno.
static long send_note(int fd, const ucred *uc, size_t cmsg_len) {
    char text[] = "scan-done";
    iovec iov{text, sizeof text - 1};
    sockaddr_un a = notify_addr();
    alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(ucred))] = {};
    msghdr m{};
    m.msg_name = &a;
    m.msg_namelen = sizeof a;
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    if (uc) {
        m.msg_control = ctl;
        m.msg_controllen = sizeof ctl;
        cmsghdr *h = CMSG_FIRSTHDR(&m);
        h->cmsg_len = cmsg_len;
        h->cmsg_level = SOL_SOCKET;
        h->cmsg_type = SCM_CREDENTIALS;
        memcpy(CMSG_DATA(h), uc, sizeof *uc);
    }
    ssize_t n = sendmsg(fd, &m, 0);
    return n < 0 ? -errno : n;
}

static std::string result(long r) {
    if (r >= 0) return std::to_string(r);
    return std::string("-1 ") + err_name((int)-r);
}

struct received {
    ssize_t n;
    size_t controllen;
    int flags;
    bool has_cred, has_pidfd;
    ucred cred;
    int pidfd;
    unsigned char raw[64];
};

static received receive(int fd, unsigned char fill) {
    received r{};
    char data[32];
    alignas(cmsghdr) unsigned char ctl[64];
    memset(ctl, fill, sizeof ctl);
    iovec iov{data, sizeof data};
    msghdr m{};
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    m.msg_control = ctl;
    m.msg_controllen = CMSG_SPACE(sizeof(ucred)) + CMSG_SPACE(sizeof(int));
    r.n = recvmsg(fd, &m, MSG_DONTWAIT);
    if (r.n < 0) die("recvmsg");
    r.controllen = m.msg_controllen;
    r.flags = m.msg_flags;
    memcpy(r.raw, ctl, sizeof r.raw);
    for (cmsghdr *h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h)) {
        if (h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_CREDENTIALS) {
            r.has_cred = true;
            memcpy(&r.cred, CMSG_DATA(h), sizeof r.cred);
        }
        if (h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_PIDFD) {
            r.has_pidfd = true;
            memcpy(&r.pidfd, CMSG_DATA(h), sizeof r.pidfd);
        }
    }
    return r;
}

static void reap(pid_t pid) {
    if (waitpid(pid, nullptr, 0) != pid) die("waitpid");
}

static unsigned word(const unsigned char *p) {
    unsigned v;
    memcpy(&v, p, 4);
    return v;
}

static void hex(const unsigned char *p, int n, char *out) {
    out[0] = 0;
    for (int i = 0; i < n; i++) sprintf(out + strlen(out), "%02x ", p[i]);
}

static void row_dump() {
    printf("row 1  ui sender, no control message; receiver SO_PASSCRED=1\n");
    int rfd = open_receiver(1, 0);
    pid_t pid = fork();
    if (pid == 0) {
        become(ui_uid);
        int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
        snprintf(shared, 256, "  sender: getpid %d getuid %u getgid %u, sendmsg = %s",
                 getpid(), getuid(), getgid(), result(send_note(fd, nullptr, 0)).c_str());
        _exit(0);
    }
    reap(pid);
    printf("%s\n", shared);
    received r = receive(rfd, 0xaa);
    printf("  receiver: recvmsg = %zd, msg_controllen = %zu, msg_flags = 0x%x\n", r.n,
           r.controllen, r.flags);
    printf("  sizeof(cmsghdr) %zu, sizeof(ucred) %zu, CMSG_LEN(12) %zu, CMSG_SPACE(12) %zu\n",
           sizeof(cmsghdr), sizeof(ucred), (size_t)CMSG_LEN(sizeof(ucred)),
           (size_t)CMSG_SPACE(sizeof(ucred)));
    printf("  control buffer filled with 0xaa before recvmsg:\n");
    printf("  %3s %3s  %-24s %s\n", "off", "len", "bytes", "field");
    struct {
        int off, len;
        const char *name;
    } f[] = {{0, 8, "cmsg_len"}, {8, 4, "cmsg_level"}, {12, 4, "cmsg_type"},
             {16, 4, "ucred.pid"}, {20, 4, "ucred.uid"}, {24, 4, "ucred.gid"},
             {28, 4, "padding"}};
    for (auto &x : f) {
        char h[64];
        hex(r.raw + x.off, x.len, h);
        std::string val;
        if (x.off == 0)
        {
            size_t len;
            memcpy(&len, r.raw, sizeof len);
            val = "= " + std::to_string(len);
        }
        else if (x.off == 8)
            val = "= " + std::to_string(word(r.raw + 8)) + " (SOL_SOCKET)";
        else if (x.off == 12)
            val = "= " + std::to_string(word(r.raw + 12)) + " (SCM_CREDENTIALS)";
        else if (x.off < 28)
            val = "= " + std::to_string(word(r.raw + x.off));
        else
            val = "(not written by the kernel)";
        printf("  %3d %3d  %-24s %-10s %s\n", x.off, x.len, h, x.name, val.c_str());
    }
    close(rfd);
}

static void row_no_passcred() {
    printf("row 2  same sender; receiver SO_PASSCRED=0\n");
    int rfd = open_receiver(0, 0);
    pid_t pid = fork();
    if (pid == 0) {
        become(ui_uid);
        int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
        snprintf(shared, 256, "  sender: getpid %d, sendmsg = %s", getpid(),
                 result(send_note(fd, nullptr, 0)).c_str());
        _exit(0);
    }
    reap(pid);
    printf("%s\n", shared);
    received r = receive(rfd, 0xaa);
    printf("  receiver: recvmsg = %zd, msg_controllen = %zu, msg_flags = 0x%x, "
           "SCM_CREDENTIALS present: %s\n",
           r.n, r.controllen, r.flags, r.has_cred ? "yes" : "no");
    close(rfd);
}

// One row of the forged-credentials table. pid_v < 0 means "own pid".
static void forged(int rfd, const char *who, uid_t as, pid_t pid_v, uid_t uid_v, gid_t gid_v,
                   size_t cmsg_len, const char *note) {
    pid_t pid = fork();
    if (pid == 0) {
        if (as != 0) become(as);
        int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
        ucred uc{pid_v < 0 ? getpid() : pid_v, uid_v, gid_v};
        long r = send_note(fd, &uc, cmsg_len);
        snprintf(shared, 256, "  %-6s %6d %4u %4u | %7d %4u %4u %4zu | %-9s", who, getpid(),
                 getuid(), getgid(), uc.pid, uc.uid, uc.gid, cmsg_len, result(r).c_str());
        _exit(0);
    }
    reap(pid);
    std::string got;
    if (strstr(shared, "-1 ") == nullptr) {
        received r = receive(rfd, 0);
        got = std::to_string(r.cred.pid) + " " + std::to_string(r.cred.uid) + " " +
              std::to_string(r.cred.gid);
    }
    std::string line = std::string(shared) + " | " + (got.empty() ? note : got);
    while (line.back() == ' ') line.pop_back();
    printf("%s\n", line.c_str());
}

static pid_t unused_pid() {
    pid_t p = 4000000;
    while (kill(p, 0) == 0 || errno != ESRCH) p++;
    return p;
}

static void row_forged() {
    printf("row 3  sender supplies SCM_CREDENTIALS; receiver SO_PASSCRED=1\n");
    int rfd = open_receiver(1, 0);
    size_t ok_len = CMSG_LEN(sizeof(ucred));
    pid_t nopid = unused_pid();
    printf("  %-6s %6s %4s %4s | %7s %4s %4s %4s | %-9s | %s\n", "sender", "getpid", "uid", "gid",
           "c.pid", "uid", "gid", "len", "sendmsg", "receiver gets");
    std::string nonote = "(kill(" + std::to_string(nopid) + ", 0) = ESRCH)";
    forged(rfd, "ui", ui_uid, -1, ui_uid, ui_uid, ok_len, "");
    forged(rfd, "ui", ui_uid, 1, ui_uid, ui_uid, ok_len, "");
    forged(rfd, "ui", ui_uid, -1, 0, ui_uid, ok_len, "");
    forged(rfd, "ui", ui_uid, -1, ui_uid, 0, ok_len, "");
    forged(rfd, "ui", ui_uid, -1, ui_uid, ui_uid, ok_len - 4, "");
    forged(rfd, "root", 0, 1, 0, 0, ok_len, "");
    forged(rfd, "root", 0, -1, ui_uid, 0, ok_len, "");
    forged(rfd, "root", 0, -1, 0, ui_uid, ok_len, "");
    forged(rfd, "root", 0, nopid, 0, 0, ok_len, nonote.c_str());
    close(rfd);
}

static std::string show_addr(const sockaddr_un &a, socklen_t len) {
    std::string s = "len " + std::to_string(len);
    if (len <= sizeof(sa_family_t)) return s + " (unnamed)";
    if (a.sun_path[0] == 0)
        return s + " @" + std::string(a.sun_path + 1, len - sizeof(sa_family_t) - 1);
    return s + " " + a.sun_path;
}

static void row_autobind() {
    printf("row 4  unbound ui sender socket, receiver SO_PASSCRED=0 (only the sender's flag "
           "changes)\n");
    printf("  %-11s | %-17s | %-7s | %-17s | %s\n", "sender", "getsockname", "sendmsg",
           "getsockname", "receiver recvfrom");
    printf("  %-11s | %-17s | %-7s | %-17s | %s\n", "SO_PASSCRED", "before send", "", "after send",
           "address");
    for (int pass = 1; pass >= 0; pass--) {
        int rfd = open_receiver(0, 0);
        pid_t pid = fork();
        if (pid == 0) {
            become(ui_uid);
            int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
            if (setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &pass, sizeof pass)) die("setsockopt");
            sockaddr_un a{};
            socklen_t len = sizeof a;
            getsockname(fd, (sockaddr *)&a, &len);
            std::string before = show_addr(a, len);
            long r = send_note(fd, nullptr, 0);
            len = sizeof a;
            getsockname(fd, (sockaddr *)&a, &len);
            snprintf(shared, 256, "  %-11d | %-17s | %-7s | %-17s", pass, before.c_str(),
                     result(r).c_str(), show_addr(a, len).c_str());
            _exit(0);
        }
        reap(pid);
        sockaddr_un from{};
        socklen_t flen = sizeof from;
        char data[32];
        if (recvfrom(rfd, data, sizeof data, MSG_DONTWAIT, (sockaddr *)&from, &flen) < 0)
            die("recvfrom");
        printf("%s | %s\n", shared, show_addr(from, flen).c_str());
        close(rfd);
    }
}

static std::string fdinfo_pid(int fd) {
    std::string path = "/proc/self/fdinfo/" + std::to_string(fd);
    FILE *f = fopen(path.c_str(), "r");
    char line[128];
    std::string out = "-";
    while (f && fgets(line, sizeof line, f))
        if (strncmp(line, "Pid:", 4) == 0) out = std::to_string(atoi(line + 4));
    if (f) fclose(f);
    return out;
}

static void row_pidfd() {
    printf("row 5  receiver SO_PASSCRED=1 SO_PASSPIDFD=1, ui sender, no control message\n");
    printf("  control buffer CMSG_SPACE(12) + CMSG_SPACE(4) = %zu + %zu = %zu, CMSG_LEN(4) = %zu\n",
           (size_t)CMSG_SPACE(sizeof(ucred)), (size_t)CMSG_SPACE(sizeof(int)),
           (size_t)(CMSG_SPACE(sizeof(ucred)) + CMSG_SPACE(sizeof(int))),
           (size_t)CMSG_LEN(sizeof(int)));
    printf("  %-24s %6s | %7s | %-16s | %-13s | %s\n", "sender at recvmsg()", "pid",
           "ctllen", "SCM_CREDENTIALS", "SCM_PIDFD", "fdinfo Pid");
    int rfd = open_receiver(1, 1);
    for (int reaped = 0; reaped <= 1; reaped++) {
        int go[2];
        if (pipe(go)) die("pipe");
        pid_t pid = fork();
        if (pid == 0) {
            become(ui_uid);
            close(go[1]);
            int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
            if (send_note(fd, nullptr, 0) < 0) die("send");
            char b;
            if (read(go[0], &b, 1) != 0) die("read");  // EOF: exit now
            _exit(0);
        }
        close(go[0]);
        if (reaped) {
            close(go[1]);
            reap(pid);
        } else {
            char b;  // block until the datagram is queued, leave it there
            if (recv(rfd, &b, 1, MSG_PEEK) != 1) die("peek");
        }
        received r = receive(rfd, 0);
        std::string cred = std::to_string(r.cred.pid) + " " + std::to_string(r.cred.uid) +
                           " " + std::to_string(r.cred.gid);
        std::string pfd = std::to_string(r.pidfd);
        if (r.pidfd < 0) pfd += std::string(" (-") + err_name(-r.pidfd) + ")";
        printf("  %-24s %6d | %7zu | %-16s | %-13s | %s\n",
               reaped ? "exited and reaped" : "alive, blocked in read", pid, r.controllen,
               cred.c_str(), pfd.c_str(), r.pidfd >= 0 ? fdinfo_pid(r.pidfd).c_str() : "-");
        if (!reaped) {
            close(go[1]);
            reap(pid);
            close(r.pidfd);
        }
    }
    close(rfd);
}

int main() {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    shared = (char *)mmap(nullptr, 256, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS,
                          -1, 0);
    struct passwd *pw = getpwnam("ui");
    if (!pw) die("ui");
    ui_uid = pw->pw_uid;
    printf("receiver scand: %s SOCK_DGRAM; ids: root 0, ui %u (gid = uid)\n\n", notify_path,
           ui_uid);
    row_dump();
    row_no_passcred();
    row_forged();
    row_autobind();
    row_pidfd();
    unlink(notify_path);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra scm_creds.cpp -o scm_creds && sudo ./scm_creds
# -> receiver scand: /run/scand/notify.sock SOCK_DGRAM; ids: root 0, ui 1001 (gid = uid)
# ->
# -> row 1  ui sender, no control message; receiver SO_PASSCRED=1
# ->   sender: getpid 2429 getuid 1001 getgid 1001, sendmsg = 9
# ->   receiver: recvmsg = 9, msg_controllen = 32, msg_flags = 0x0
# ->   sizeof(cmsghdr) 16, sizeof(ucred) 12, CMSG_LEN(12) 28, CMSG_SPACE(12) 32
# ->   control buffer filled with 0xaa before recvmsg:
# ->   off len  bytes                    field
# ->     0   8  1c 00 00 00 00 00 00 00  cmsg_len   = 28
# ->     8   4  01 00 00 00              cmsg_level = 1 (SOL_SOCKET)
# ->    12   4  02 00 00 00              cmsg_type  = 2 (SCM_CREDENTIALS)
# ->    16   4  7d 09 00 00              ucred.pid  = 2429
# ->    20   4  e9 03 00 00              ucred.uid  = 1001
# ->    24   4  e9 03 00 00              ucred.gid  = 1001
# ->    28   4  aa aa aa aa              padding    (not written by the kernel)
# -> row 2  same sender; receiver SO_PASSCRED=0
# ->   sender: getpid 2430, sendmsg = 9
# ->   receiver: recvmsg = 9, msg_controllen = 0, msg_flags = 0x0, SCM_CREDENTIALS present: no
# -> row 3  sender supplies SCM_CREDENTIALS; receiver SO_PASSCRED=1
# ->   sender getpid  uid  gid |   c.pid  uid  gid  len | sendmsg   | receiver gets
# ->   ui       2431 1001 1001 |    2431 1001 1001   28 | 9         | 2431 1001 1001
# ->   ui       2432 1001 1001 |       1 1001 1001   28 | -1 EPERM  |
# ->   ui       2433 1001 1001 |    2433    0 1001   28 | -1 EPERM  |
# ->   ui       2434 1001 1001 |    2434 1001    0   28 | -1 EPERM  |
# ->   ui       2435 1001 1001 |    2435 1001 1001   24 | -1 EINVAL |
# ->   root     2436    0    0 |       1    0    0   28 | 9         | 1 0 0
# ->   root     2437    0    0 |    2437 1001    0   28 | 9         | 2437 1001 0
# ->   root     2438    0    0 |    2438    0 1001   28 | 9         | 2438 0 1001
# ->   root     2439    0    0 | 4000000    0    0   28 | -1 ESRCH  | (kill(4000000, 0) = ESRCH)
# -> row 4  unbound ui sender socket, receiver SO_PASSCRED=0 (only the sender's flag changes)
# ->   sender      | getsockname       | sendmsg | getsockname       | receiver recvfrom
# ->   SO_PASSCRED | before send       |         | after send        | address
# ->   1           | len 2 (unnamed)   | 9       | len 8 @2b152      | len 8 @2b152
# ->   0           | len 2 (unnamed)   | 9       | len 2 (unnamed)   | len 0 (unnamed)
# -> row 5  receiver SO_PASSCRED=1 SO_PASSPIDFD=1, ui sender, no control message
# ->   control buffer CMSG_SPACE(12) + CMSG_SPACE(4) = 32 + 24 = 56, CMSG_LEN(4) = 20
# ->   sender at recvmsg()         pid |  ctllen | SCM_CREDENTIALS  | SCM_PIDFD     | fdinfo Pid
# ->   alive, blocked in read     2442 |      56 | 2442 1001 1001   | 4             | 2442
# ->   exited and reaped          2443 |      56 | 2443 1001 1001   | -22 (-EINVAL) | -
```

</details>

Control buffer của dòng 1, đọc theo byte. Buffer được tô `0xaa` trước `recvmsg()`, nên byte nào kernel không ghi thì vẫn là `aa`:

<div align="center">

| Offset | Độ dài | Byte | Trường | Giá trị |
|---:|---:|:---|:---|:---|
| 0 | 8 | `1c 00 00 00 00 00 00 00` | `cmsg_len` | 28 = `CMSG_LEN(sizeof(struct ucred))` |
| 8 | 4 | `01 00 00 00` | `cmsg_level` | 1 = `SOL_SOCKET` |
| 12 | 4 | `02 00 00 00` | `cmsg_type` | 2 = `SCM_CREDENTIALS` |
| 16 | 4 | `7d 09 00 00` | `ucred.pid` | 2429 |
| 20 | 4 | `e9 03 00 00` | `ucred.uid` | 1001 |
| 24 | 4 | `e9 03 00 00` | `ucred.gid` | 1001 |
| 28 | 4 | `aa aa aa aa` | phần đệm tới `CMSG_SPACE(12)` = 32 | kernel không ghi |

</div>

```bash
printf '%d %d %d %d\n' 0x1c 0x097d 0x03e9 0x01
# -> 28 2429 1001 1
```

`msg_controllen` là 32, không phải 28: `put_cmsg` ghi 28 byte rồi tiến con trỏ thêm `CMSG_SPACE(12)` = 32 byte ([net/core/scm.c L220-L265](https://github.com/torvalds/linux/blob/v6.8/net/core/scm.c#L220-L265)). Bốn byte đệm giữ nguyên giá trị cũ, nên code đọc control message phải đi theo `cmsg_len` và các macro `CMSG_*`, không đọc cả vùng `CMSG_SPACE` ([cmsg(3)](https://manpages.ubuntu.com/manpages/noble/man3/cmsg.3.html#CMSG_ALIGN)).

Dòng 3 cho thấy kernel kiểm gì khi bên gửi tự điền `SCM_CREDENTIALS` (`scm_check_creds`, [net/core/scm.c L46-L63](https://github.com/torvalds/linux/blob/v6.8/net/core/scm.c#L46-L63)):

<div align="center">

| Bên gửi | Trường tự điền | `sendmsg()` | Bên nhận thấy | Quy tắc |
|:---|:---|:---|:---|:---|
| `ui` | đúng pid, uid, gid của nó | 9 | 2431 1001 1001 | khớp chính nó |
| `ui` | pid 1 | `EPERM` | | pid khác tgid của nó, không có `CAP_SYS_ADMIN` |
| `ui` | uid 0 | `EPERM` | | uid không thuộc real, effective, saved uid, không có `CAP_SETUID` |
| `ui` | gid 0 | `EPERM` | | tương tự, không có `CAP_SETGID` |
| `ui` | `cmsg_len` 24 | `EINVAL` | | `cmsg_len` phải bằng `CMSG_LEN(12)`, kiểm trước quyền |
| root | pid 1 | 9 | 1 0 0 | có `CAP_SYS_ADMIN` |
| root | uid 1001 | 9 | 2437 1001 0 | có `CAP_SETUID` |
| root | pid 4000000 không tồn tại | `ESRCH` | | pid phải tồn tại |

</div>

`SCM_CREDENTIALS` chỉ cho biết danh tính mà bên gửi được phép khai, không chắc là danh tính của chính nó. Process thường chỉ khai được chính nó. Process root khai được pid của bất kỳ process nào đang sống và bất kỳ uid nào. Một server nhận lệnh từ process root thì không thể dùng `SCM_CREDENTIALS` để biết process root nào gửi.

Dòng 4 là autobind ở mục 2.4. Bên gửi chưa `bind()` và có `SO_PASSCRED` thì được kernel đặt một tên abstract 5 chữ số hex trước khi gửi ([af_unix.c L1939-L1944](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1939-L1944)). Bên nhận thấy tên đó trong `recvfrom()` và trả lời được. Không có `SO_PASSCRED`, bên gửi không có địa chỉ, và `recvfrom()` của bên nhận trả `addrlen` 0, không phải 2 như `getsockname()` của bên gửi. Bên nhận không có địa chỉ nào để trả lời.

Dòng 5 bật `SO_PASSPIDFD` ở bên nhận. Mỗi message có thêm một control message `SCM_PIDFD` chứa một pidfd, cài vào bảng fd của bên nhận lúc `recvmsg()` ([include/net/scm.h L125-L158](https://github.com/torvalds/linux/blob/v6.8/include/net/scm.h#L125-L158)). Nếu bên gửi đã bị `wait()` trước lúc đó, control message vẫn có, nhưng dữ liệu của nó là -22 (`-EINVAL`), không phải fd. Code đọc `SCM_PIDFD` phải kiểm số âm trước khi dùng như fd.

Mục 3.4 đã cho thấy hệ quả của `SCM_CREDENTIALS` trên stream: lần đọc dừng ở chỗ credentials đổi, còn skb gửi lúc quy tắc ở đầu mục này chưa đúng thì không mang credentials nào.

### 6.4. Danh tính qua namespace

pid, uid, gid được đổi sang namespace của **bên đọc**, lúc đọc. `SO_PEERCRED` đổi lúc `getsockopt()`, `SCM_CREDENTIALS` đổi lúc `recvmsg()`. Pid không có số trong PID namespace của bên đọc thì thành 0 ([kernel/pid.c L475-L492](https://github.com/torvalds/linux/blob/v6.8/kernel/pid.c#L475-L492)). uid, gid không có ánh xạ trong user namespace của bên đọc thì thành 65534, giá trị `overflowuid` ([kernel/user_namespace.c L455-L463](https://github.com/torvalds/linux/blob/v6.8/kernel/user_namespace.c#L455-L463)). Cơ chế của PID namespace và user namespace sẽ có note riêng ở `os/linux/namespace/`.

Chương trình dưới đây chạy `scand` và một client ở hai process, một trong hai bên nằm trong namespace mới. Script tạo namespace và chạy bốn dòng:

<details>
<summary>Code</summary>

```cpp
// Shows how SO_PEERCRED and SCM_CREDENTIALS translate pid and uid into the
// reader's PID and user namespace. One side per run; ns_creds.sh runs the rows.
// Build:
//   g++ -std=c++17 -O2 -Wall -Wextra ns_creds.cpp -o ns_creds
// Run:
//   ns_creds server <path> <label>         listen, accept one client, print
//   ns_creds client <path> <label>         connect, print, send one byte
//   ns_creds userns <outer_uid> <role> <path> <label>
//       (root only) run <role> in a new user namespace whose only mapping is
//       inner uid/gid 0 = outer <outer_uid>, as inner uid/gid 0
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sched.h>
#include <string>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

static void die(const char *what) {
    fprintf(stderr, "%s: %s\n", what, strerror(errno));
    exit(1);
}

static sockaddr_un addr_of(const char *path) {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    strcpy(a.sun_path, path);
    return a;
}

// NSpid line of a pid in this process's /proc, "-" if not visible.
static std::string nspid(pid_t pid) {
    if (pid <= 0) return "-";
    std::string path = "/proc/" + std::to_string(pid) + "/status";
    FILE *f = fopen(path.c_str(), "r");
    if (!f) return "-";
    char line[128];
    std::string out = "-";
    while (fgets(line, sizeof line, f))
        if (strncmp(line, "NSpid:", 6) == 0) {
            out = line + 7;
            out.pop_back();
            for (char &c : out)
                if (c == '\t') c = ' ';
        }
    fclose(f);
    return out;
}

static void print_side(const char *label, int fd, const ucred *scm) {
    ucred c{};
    socklen_t len = sizeof c;
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &c, &len)) die("SO_PEERCRED");
    char s[32] = "     -     -     -";
    if (scm) snprintf(s, sizeof s, "%6d %5u %5u", scm->pid, scm->uid, scm->gid);
    printf("  %-24s %6d %6u | %6d %5u %5u | %s | %s\n", label, getpid(), getuid(), c.pid, c.uid,
           c.gid, s, nspid(c.pid).c_str());
}

static int run_server(const char *path, const char *label) {
    int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un a = addr_of(path);
    int one = 1;
    unlink(path);
    if (bind(lfd, (sockaddr *)&a, sizeof a) || chmod(path, 0666) ||
        setsockopt(lfd, SOL_SOCKET, SO_PASSCRED, &one, sizeof one) || listen(lfd, 8))
        die("server");
    int cfd = accept(lfd, nullptr, nullptr);
    if (cfd < 0) die("accept");
    char b;
    alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(ucred))];
    iovec iov{&b, 1};
    msghdr m{};
    m.msg_iov = &iov;
    m.msg_iovlen = 1;
    m.msg_control = ctl;
    m.msg_controllen = sizeof ctl;
    if (recvmsg(cfd, &m, 0) != 1) die("recvmsg");
    ucred scm{};
    cmsghdr *h = CMSG_FIRSTHDR(&m);
    if (!h || h->cmsg_type != SCM_CREDENTIALS) die("no SCM_CREDENTIALS");
    memcpy(&scm, CMSG_DATA(h), sizeof scm);
    print_side(label, cfd, &scm);
    close(cfd);
    unlink(path);
    return 0;
}

static int run_client(const char *path, const char *label) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un a = addr_of(path);
    if (connect(fd, (sockaddr *)&a, sizeof a)) die("connect");
    print_side(label, fd, nullptr);
    fflush(stdout);
    if (write(fd, "x", 1) != 1) die("write");
    char b;  // stay alive until scand has printed and closed (EOF)
    if (read(fd, &b, 1) != 0) die("read");
    return 0;
}

static void write_file(const std::string &path, const std::string &text) {
    int fd = open(path.c_str(), O_WRONLY);
    if (fd < 0 || write(fd, text.data(), text.size()) != (ssize_t)text.size()) die(path.c_str());
    close(fd);
}

static int run_role(int argc, char **argv) {
    if (argc == 4 && strcmp(argv[1], "server") == 0) return run_server(argv[2], argv[3]);
    if (argc == 4 && strcmp(argv[1], "client") == 0) return run_client(argv[2], argv[3]);
    fprintf(stderr, "usage: see the comment at the top of ns_creds.cpp\n");
    return 2;
}

static int run_userns(char **argv) {
    int ready[2], mapped[2];
    if (pipe(ready) || pipe(mapped)) die("pipe");
    pid_t pid = fork();
    if (pid == 0) {
        char b;
        if (unshare(CLONE_NEWUSER)) die("unshare");
        if (write(ready[1], "x", 1) != 1 || read(mapped[0], &b, 1) != 1) die("sync");
        if (setresgid(0, 0, 0) || setresuid(0, 0, 0)) die("setres");
        argv[1] = argv[3];  // role
        argv[2] = argv[4];  // path
        argv[3] = argv[5];  // label
        _exit(run_role(4, argv));
    }
    char b;
    if (read(ready[0], &b, 1) != 1) die("sync");
    std::string proc = "/proc/" + std::to_string(pid);
    std::string map = "0 " + std::string(argv[2]) + " 1";
    write_file(proc + "/uid_map", map);
    write_file(proc + "/gid_map", map);
    printf("  new user ns of pid %d: uid_map = gid_map = \"%s\"\n", pid, map.c_str());
    if (write(mapped[1], "x", 1) != 1) die("sync");
    int st;
    if (waitpid(pid, &st, 0) != pid) die("waitpid");
    return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    if (argc == 6 && strcmp(argv[1], "userns") == 0) return run_userns(argv);
    return run_role(argc, argv);
}
```

</details>

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Runs the namespace rows of ns_creds: scand and a client, one of them inside a
# new PID or user namespace. Needs root (sudo), the user ui, and ./ns_creds.
#   bash ns_creds.sh
sock=/run/scand/control.sock
as_ui="setpriv --reuid=ui --regid=ui --clear-groups"

wait_listen() {  # until scand's socket is in LISTEN state
    until ss -xlH | grep -q "$sock"; do sleep 0.05; done
}

header() {
    echo "$1"
    printf '  %-24s %6s %6s | %6s %5s %5s | %6s %5s %5s | %s\n' side getpid getuid \
        p.pid p.uid p.gid s.pid s.uid s.gid "peer NSpid"
}

echo "p.* = SO_PEERCRED, s.* = SCM_CREDENTIALS of the client's first byte (scand only)"
echo "overflowuid $(cat /proc/sys/kernel/overflowuid), overflowgid $(cat /proc/sys/kernel/overflowgid), ui uid $(id -u ui)"
echo

header "row 1  ui client in a new PID namespace, scand (root) outside"
sudo ./ns_creds server $sock "scand" &
wait_listen
sudo unshare --pid --fork --mount-proc $as_ui ./ns_creds client $sock "ui client (new pid ns)"
wait

header "row 2  scand (root) in a new PID namespace, ui client outside"
sudo unshare --pid --fork --mount-proc ./ns_creds server $sock "scand (new pid ns)" &
wait_listen
sudo $as_ui ./ns_creds client $sock "ui client"
wait

header "row 3  client in a new user namespace (inner 0 = outer ui), scand (root) outside"
sudo ./ns_creds server $sock "scand" &
wait_listen
sudo ./ns_creds userns "$(id -u ui)" client $sock "client (new user ns)"
wait

header "row 4  scand in a new user namespace (inner 0 = outer 0 only), ui client outside"
sudo ./ns_creds userns 0 server $sock "scand (new user ns)" &
wait_listen
sudo $as_ui ./ns_creds client $sock "ui client"
wait
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra ns_creds.cpp -o ns_creds
bash ns_creds.sh
# -> p.* = SO_PEERCRED, s.* = SCM_CREDENTIALS of the client's first byte (scand only)
# -> overflowuid 65534, overflowgid 65534, ui uid 1001
# ->
# -> row 1  ui client in a new PID namespace, scand (root) outside
# ->   side                     getpid getuid |  p.pid p.uid p.gid |  s.pid s.uid s.gid | peer NSpid
# ->   ui client (new pid ns)        1   1001 |      0     0     0 |      -     -     - | -
# ->   scand                      3479      0 |   3485  1001  1001 |   3485  1001  1001 | 3485 1
# -> row 2  scand (root) in a new PID namespace, ui client outside
# ->   side                     getpid getuid |  p.pid p.uid p.gid |  s.pid s.uid s.gid | peer NSpid
# ->   ui client                  3495   1001 |   3491     0     0 |      -     -     - | 3491 1
# ->   scand (new pid ns)            1      0 |      0  1001  1001 |      0  1001  1001 | -
# -> row 3  client in a new user namespace (inner 0 = outer ui), scand (root) outside
# ->   side                     getpid getuid |  p.pid p.uid p.gid |  s.pid s.uid s.gid | peer NSpid
# ->   new user ns of pid 3506: uid_map = gid_map = "0 1001 1"
# ->   client (new user ns)       3506      0 |   3500 65534 65534 |      -     -     - | 3500
# ->   scand                      3500      0 |   3506  1001  1001 |   3506  1001  1001 | 3506
# -> row 4  scand in a new user namespace (inner 0 = outer 0 only), ui client outside
# ->   side                     getpid getuid |  p.pid p.uid p.gid |  s.pid s.uid s.gid | peer NSpid
# ->   new user ns of pid 3512: uid_map = gid_map = "0 0 1"
# ->   ui client                  3516   1001 |   3512     0     0 |      -     -     - | 3512
# ->   scand (new user ns)        3512      0 |   3516 65534 65534 |   3516 65534 65534 | 3516
```

</details>

Bảng dưới đây ghi user namespace bằng một dòng của `uid_map` (`gid_map` giống hệt): `0 1001 1` nghĩa là uid 0 bên trong ứng với uid 1001 bên ngoài, và chỉ 1 uid được ánh xạ. `0 0 1` chỉ ánh xạ uid 0 sang chính nó.

<div align="center">

| Dòng | Bên đọc | Bên kia | Bên đọc thấy |
|:---|:---|:---|:---|
| 1 | `scand`, PID namespace gốc | client, pid 1 trong namespace con | pid 3485, số của client ở namespace gốc |
| 1 | client, PID namespace con | `scand`, chỉ có ở namespace gốc | pid 0 |
| 2 | `scand`, PID namespace con | client, chỉ có ở namespace gốc | pid 0, cả `SO_PEERCRED` lẫn `SCM_CREDENTIALS` |
| 3 | `scand`, user namespace gốc | client, uid 0 bên trong = uid 1001 bên ngoài | uid 1001, gid 1001 |
| 3 | client, user namespace `0 1001 1` | `scand`, uid 0 | uid 65534, gid 65534 |
| 4 | `scand`, user namespace `0 0 1` | client uid 1001 | uid 65534, gid 65534 |

</div>

Hai hệ quả cho server chạy trong container:

- **Server trong PID namespace con thấy pid 0 với mọi client ở ngoài.** Dòng 2 không có cách nào khác để đọc pid của client.
- **Server trong user namespace thấy mọi uid chưa ánh xạ là 65534.** Ở dòng 4, `scand` lọc theo `uid == 1001` sẽ không bao giờ khớp client này. Mọi user chưa ánh xạ đều thành cùng một giá trị, nên server cũng không phân biệt được chúng với nhau.

## 7. Truyền fd bằng SCM_RIGHTS

`SCM_RIGHTS` cho một process gửi file descriptor của nó sang process khác. Bên nhận có một fd mới, số khác, nhưng trỏ tới đúng `struct file` của bên gửi: cùng offset, cùng cờ `O_APPEND`, cùng quyền mở. Kernel không mở lại file và không kiểm lại quyền theo mode hay owner của file. Chỉ còn hook LSM `security_file_receive` ([fs/file.c L1318-L1320](https://github.com/torvalds/linux/blob/v6.8/fs/file.c#L1318-L1320)). Nhờ vậy một process có quyền mở file rồi trao fd cho process không có quyền. Đây là cách `scand` chạy root trao file log cho worker không phải root, và cách logind trao đầu ghi của một FIFO cho client (mục 11.3).

### 7.1. Control message

fd đi trong một control message của `sendmsg()`. `msg_control` trỏ tới một buffer gồm một hay nhiều `struct cmsghdr`, mỗi header theo sau là dữ liệu ([include/linux/socket.h L104-L125](https://github.com/torvalds/linux/blob/v6.8/include/linux/socket.h#L104-L125)). Với `SCM_RIGHTS`, dữ liệu là một mảng `int`. Ba macro tính kích thước, ở đó `CMSG_ALIGN` làm tròn lên bội của 8 trên x86-64:

<div align="center">

| Macro | Công thức | Với 3 fd |
|:---|:---|---:|
| `CMSG_LEN(n)` | `16 + n`, giá trị của `cmsg_len` | 28 |
| `CMSG_SPACE(n)` | `16 + CMSG_ALIGN(n)`, chỗ chiếm trong buffer | 32 |
| `CMSG_DATA(cmsg)` | địa chỉ ngay sau header | offset 16 |

</div>

Chương trình dưới đây cho `scand` gửi ba thứ cho một worker qua `socketpair()` `SOCK_SEQPACKET`: file log `/var/log/scand/scan.log`, đầu ghi của pipe nhận kết quả, và một memfd chứa báo cáo. Nó in buffer bên gửi đã dựng, rồi buffer bên nhận, được tô `0xaa` trước `recvmsg()`. Rồi nó ghép từng fd gửi với fd nhận theo inode. Phần [2] gửi cùng ba fd trong hai control message, 1 fd rồi 2 fd. Hai đầu ở chung một process cho dễ in, nên fd nhận là số mới trong cùng bảng fd:

<details>
<summary>Code</summary>

```cpp
// Shows the bytes of an SCM_RIGHTS control message: the buffer the sender
// builds, the buffer the kernel writes back to the receiver, and that two
// SCM_RIGHTS cmsgs in one sendmsg() arrive as one. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra cmsg_layout.cpp -o cmsg_layout && ./cmsg_layout
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

static void dump(const char* title, const unsigned char* p, size_t n) {
    printf("%s, %zu bytes\n", title, n);
    for (size_t off = 0; off < n; off += 8) {
        printf("  %04zx:", off);
        for (size_t i = off; i < off + 8 && i < n; i++) printf(" %02x", p[i]);
        printf("\n");
    }
}

static void show_fd(const char* who, int fd) {
    char path[64], target[128];
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(path, target, sizeof target - 1);
    target[n < 0 ? 0 : n] = '\0';
    struct stat st;
    fstat(fd, &st);
    printf("  %-4s fd %2d  ino %-6lu %s\n", who, fd, (unsigned long)st.st_ino, target);
}

// Receives one message into a 48-byte control buffer filled with 0xaa,
// dumps the buffer, walks the cmsgs and returns the fds it found.
static int receive(int sock, int* fds, int max_fds) {
    alignas(cmsghdr) unsigned char ctl[48];
    memset(ctl, 0xaa, sizeof ctl);
    char data[16] = {};
    iovec iov{data, sizeof data};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = ctl;
    msg.msg_controllen = sizeof ctl;
    ssize_t n = recvmsg(sock, &msg, 0);
    printf("recvmsg: ret %zd, data \"%.*s\", msg_controllen 48 -> %zu, msg_flags 0x%x\n",
           n, (int)(n < 0 ? 0 : n), data, (size_t)msg.msg_controllen, (unsigned)msg.msg_flags);
    dump("receiver control buffer (filled with 0xaa before recvmsg)", ctl, sizeof ctl);
    int count = 0;
    for (cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
        int nfd = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        printf("  cmsg: cmsg_len %zu, level %d, type %d, fds %d\n",
               (size_t)c->cmsg_len, c->cmsg_level, c->cmsg_type, nfd);
        for (int i = 0; i < nfd && count < max_fds; i++)
            memcpy(&fds[count++], CMSG_DATA(c) + i * sizeof(int), sizeof(int));
    }
    return count;
}

int main() {
    int sv[2];
    socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv);  // sv[0] scand, sv[1] worker
    int log_fd = open("/var/log/scand/scan.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
    int pipe_fd[2];
    if (pipe(pipe_fd) != 0) return 1;  // scan results: worker writes, scand reads
    int report_fd = memfd_create("report", 0);
    int sent[3] = {log_fd, pipe_fd[1], report_fd};

    printf("sizeof(cmsghdr) %zu, CMSG_LEN(0) %zu\n", sizeof(cmsghdr), (size_t)CMSG_LEN(0));
    printf("3 fds: CMSG_LEN(12) %zu, CMSG_SPACE(12) %zu\n",
           (size_t)CMSG_LEN(3 * sizeof(int)), (size_t)CMSG_SPACE(3 * sizeof(int)));
    printf("1 fd:  CMSG_LEN(4)  %zu, CMSG_SPACE(4)  %zu\n",
           (size_t)CMSG_LEN(sizeof(int)), (size_t)CMSG_SPACE(sizeof(int)));
    printf("2 fds: CMSG_LEN(8)  %zu, CMSG_SPACE(8)  %zu\n",
           (size_t)CMSG_LEN(2 * sizeof(int)), (size_t)CMSG_SPACE(2 * sizeof(int)));

    // Message 1: "open" + one SCM_RIGHTS cmsg with 3 fds.
    printf("\n[1] one SCM_RIGHTS cmsg with 3 fds\n");
    {
        alignas(cmsghdr) unsigned char ctl[CMSG_SPACE(3 * sizeof(int))];
        memset(ctl, 0, sizeof ctl);
        char data[] = "open";
        iovec iov{data, 4};
        msghdr msg{};
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = ctl;
        msg.msg_controllen = sizeof ctl;
        cmsghdr* c = CMSG_FIRSTHDR(&msg);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(3 * sizeof(int));
        memcpy(CMSG_DATA(c), sent, sizeof sent);
        printf("sent fds %d %d %d\n", sent[0], sent[1], sent[2]);
        dump("sender control buffer", ctl, sizeof ctl);
        printf("sendmsg: ret %zd\n", sendmsg(sv[0], &msg, 0));
    }
    int got[8];
    int n = receive(sv[1], got, 8);
    printf("pairs (sent fd, received fd, same object):\n");
    for (int i = 0; i < n && i < 3; i++) {
        show_fd("sent", sent[i]);
        show_fd("got", got[i]);
    }
    for (int i = 0; i < n; i++) close(got[i]);

    // Message 2: "scan" + two SCM_RIGHTS cmsgs (1 fd, then 2 fds).
    printf("\n[2] two SCM_RIGHTS cmsgs: 1 fd, then 2 fds\n");
    {
        alignas(cmsghdr) unsigned char ctl[CMSG_SPACE(sizeof(int)) + CMSG_SPACE(2 * sizeof(int))];
        memset(ctl, 0, sizeof ctl);
        char data[] = "scan";
        iovec iov{data, 4};
        msghdr msg{};
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = ctl;
        msg.msg_controllen = sizeof ctl;
        cmsghdr* c = CMSG_FIRSTHDR(&msg);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &sent[0], sizeof(int));
        c = CMSG_NXTHDR(&msg, c);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(2 * sizeof(int));
        memcpy(CMSG_DATA(c), &sent[1], 2 * sizeof(int));
        printf("sent fds %d | %d %d\n", sent[0], sent[1], sent[2]);
        dump("sender control buffer", ctl, sizeof ctl);
        printf("sendmsg: ret %zd\n", sendmsg(sv[0], &msg, 0));
    }
    n = receive(sv[1], got, 8);
    printf("received fds:");
    for (int i = 0; i < n; i++) printf(" %d", got[i]);
    printf("\n");
    for (int i = 0; i < n; i++) show_fd("got", got[i]);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
sudo mkdir -p /var/log/scand && sudo chown lab:lab /var/log/scand
g++ -std=c++17 -O2 -Wall -Wextra cmsg_layout.cpp -o cmsg_layout && ./cmsg_layout
# -> sizeof(cmsghdr) 16, CMSG_LEN(0) 16
# -> 3 fds: CMSG_LEN(12) 28, CMSG_SPACE(12) 32
# -> 1 fd:  CMSG_LEN(4)  20, CMSG_SPACE(4)  24
# -> 2 fds: CMSG_LEN(8)  24, CMSG_SPACE(8)  24
# ->
# -> [1] one SCM_RIGHTS cmsg with 3 fds
# -> sent fds 5 7 8
# -> sender control buffer, 32 bytes
# ->   0000: 1c 00 00 00 00 00 00 00
# ->   0008: 01 00 00 00 01 00 00 00
# ->   0010: 05 00 00 00 07 00 00 00
# ->   0018: 08 00 00 00 00 00 00 00
# -> sendmsg: ret 4
# -> recvmsg: ret 4, data "open", msg_controllen 48 -> 32, msg_flags 0x0
# -> receiver control buffer (filled with 0xaa before recvmsg), 48 bytes
# ->   0000: 1c 00 00 00 00 00 00 00
# ->   0008: 01 00 00 00 01 00 00 00
# ->   0010: 09 00 00 00 0a 00 00 00
# ->   0018: 0b 00 00 00 aa aa aa aa
# ->   0020: aa aa aa aa aa aa aa aa
# ->   0028: aa aa aa aa aa aa aa aa
# ->   cmsg: cmsg_len 28, level 1, type 1, fds 3
# -> pairs (sent fd, received fd, same object):
# ->   sent fd  5  ino 262248 /var/log/scand/scan.log
# ->   got  fd  9  ino 262248 /var/log/scand/scan.log
# ->   sent fd  7  ino 10725  pipe:[10725]
# ->   got  fd 10  ino 10725  pipe:[10725]
# ->   sent fd  8  ino 75     /memfd:report (deleted)
# ->   got  fd 11  ino 75     /memfd:report (deleted)
# ->
# -> [2] two SCM_RIGHTS cmsgs: 1 fd, then 2 fds
# -> sent fds 5 | 7 8
# -> sender control buffer, 48 bytes
# ->   0000: 14 00 00 00 00 00 00 00
# ->   0008: 01 00 00 00 01 00 00 00
# ->   0010: 05 00 00 00 00 00 00 00
# ->   0018: 18 00 00 00 00 00 00 00
# ->   0020: 01 00 00 00 01 00 00 00
# ->   0028: 07 00 00 00 08 00 00 00
# -> sendmsg: ret 4
# -> recvmsg: ret 4, data "scan", msg_controllen 48 -> 32, msg_flags 0x0
# -> receiver control buffer (filled with 0xaa before recvmsg), 48 bytes
# ->   0000: 1c 00 00 00 00 00 00 00
# ->   0008: 01 00 00 00 01 00 00 00
# ->   0010: 09 00 00 00 0a 00 00 00
# ->   0018: 0b 00 00 00 aa aa aa aa
# ->   0020: aa aa aa aa aa aa aa aa
# ->   0028: aa aa aa aa aa aa aa aa
# ->   cmsg: cmsg_len 28, level 1, type 1, fds 3
# -> received fds: 9 10 11
# ->   got  fd  9  ino 262248 /var/log/scand/scan.log
# ->   got  fd 10  ino 10725  pipe:[10725]
# ->   got  fd 11  ino 75     /memfd:report (deleted)
```

</details>

```bash
python3 -c "
print('CMSG_LEN(12) =', 16+12, ' CMSG_SPACE(12) =', 16+((12+7)//8)*8)
print('CMSG_LEN(4) =', 16+4, ' CMSG_SPACE(4) =', 16+((4+7)//8)*8, ' CMSG_LEN(8) =', 16+8, ' CMSG_SPACE(8) =', 16+((8+7)//8)*8)
print('num = (28 - 16) // 4 =', (28-16)//4, '; second cmsg offset CMSG_ALIGN(20) =', ((20+7)//8)*8)
print('0x1c =', 0x1c, ' 0x14 =', 0x14, ' 0x18 =', 0x18)
"
# -> CMSG_LEN(12) = 28  CMSG_SPACE(12) = 32
# -> CMSG_LEN(4) = 20  CMSG_SPACE(4) = 24  CMSG_LEN(8) = 24  CMSG_SPACE(8) = 24
# -> num = (28 - 16) // 4 = 3 ; second cmsg offset CMSG_ALIGN(20) = 24
# -> 0x1c = 28  0x14 = 20  0x18 = 24
```

Buffer bên gửi ở phần [1], đọc theo byte:

<div align="center">

| Offset | Độ dài | Trường | Giá trị | Kernel kiểm gì |
|:---|---:|:---|:---|:---|
| `0x00` | 8 | `cmsg_len` | 28 = `CMSG_LEN(12)` | `16 ≤ cmsg_len ≤` số byte còn lại, nếu không `EINVAL`; số fd = `(cmsg_len - 16) / 4` |
| `0x08` | 4 | `cmsg_level` | 1 = `SOL_SOCKET` | level khác bị bỏ qua, không báo lỗi |
| `0x0c` | 4 | `cmsg_type` | 1 = `SCM_RIGHTS` | type lạ: `EINVAL` |
| `0x10` | 12 | mảng fd | 5, 7, 8, số của bên gửi | fd đóng hay âm: `EBADF` |
| `0x1c` | 4 | phần đệm | 0 do chương trình `memset` | không ai đọc |

</div>

Ba điều rút ra từ output:

- **fd nhận là số nhỏ nhất còn trống của bên nhận, không liên quan tới số bên gửi.** fd 5, 7, 8 thành 9, 10, 11. Cặp nào cũng cùng inode, vì `receive_fd` cài đúng `struct file` mà skb giữ ([fs/file.c L1313-L1337](https://github.com/torvalds/linux/blob/v6.8/fs/file.c#L1313-L1337)).
- **Bên nhận chỉ đọc được những byte nằm trong `msg_controllen` trả về.** `msg_controllen` từ 48 xuống 32 = `CMSG_SPACE(12)`. Bốn byte đệm `0x1c-0x1f` vẫn là `aa`, giống phần đệm của `SCM_CREDENTIALS` ở mục 6.3.
- **Nhiều control message `SCM_RIGHTS` trong một lần gửi được gộp thành một.** Ở phần [2], bên nhận thấy một header với 3 fd, giống hệt phần [1]. `scm_fp_copy` nối mọi fd vào cùng một danh sách gắn với skb ([net/core/scm.c L66-L120](https://github.com/torvalds/linux/blob/v6.8/net/core/scm.c#L66-L120)), nên cách bên gửi chia nhóm không đến được bên nhận.

### 7.2. Gửi và nhận fd trong kernel

Hình dưới đây theo một fd, đầu ghi của pipe kết quả, từ lúc `scand` gửi tới lúc worker nhận:

<p align="center">
  <img src="images/fd_flight.svg" alt="Ba bước của một fd qua Unix socket: sendmsg() cho skb giữ thêm một tham chiếu tới struct file, bên gửi đóng fd thì chỉ skb còn giữ file, recvmsg() cài file vào bảng fd của bên nhận rồi skb bỏ tham chiếu">
</p>

Khi gửi, `scm_fp_copy` lấy một tham chiếu tới `struct file` của từng fd bằng `fget_raw` ([net/core/scm.c L105-L106](https://github.com/torvalds/linux/blob/v6.8/net/core/scm.c#L105-L106)), và danh sách file đó được gắn vào skb. Khi nhận, `scm_detach_fds` cài từng file vào bảng fd của bên nhận, rồi bỏ danh sách ([L309-L358](https://github.com/torvalds/linux/blob/v6.8/net/core/scm.c#L309-L358)). Giữa hai bước, skb trong hàng đợi là thứ duy nhất giữ file sống nếu bên gửi đã đóng fd của nó. Mọi lỗi ở phía nhận đều đi ra từ điều này.

Phía gửi có ba giới hạn: tối đa 253 fd mỗi message, mọi fd phải là fd đang mở và gửi được, và số fd in-flight của user, tức đã gửi mà chưa được nhận, không được vượt `RLIMIT_NOFILE`. Control message còn phải đúng khuôn. Chương trình dưới đây thử từng quy tắc trên `socketpair()` `SOCK_SEQPACKET`, một đầu vào mỗi dòng, và in `SIOCINQ` cùng `scm_fds` của bên nhận ngay sau đó. `scm_fds` là số fd đang nằm trong hàng đợi, đọc từ `/proc/self/fdinfo`. Chế độ `inflight` chạy với user thường `updater` và với root, `RLIMIT_NOFILE` đặt 64:

<details>
<summary>Code</summary>

```cpp
// Shows the sender-side rules for SCM_RIGHTS: at most 253 fds per message,
// bad cmsg headers, bad fds, the per-user in-flight limit (ETOOMANYREFS) and
// a zero-byte message on a stream versus a seqpacket socket. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra fd_limits.cpp -o fd_limits
//   ./fd_limits && sudo -u updater ./fd_limits inflight && sudo ./fd_limits inflight
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/io_uring.h>
#include <linux/sockios.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <vector>

static const char* err_name(int e) {
    switch (e) {
    case EINVAL: return "EINVAL";
    case EBADF: return "EBADF";
    case EAGAIN: return "EAGAIN";
    case ETOOMANYREFS: return "ETOOMANYREFS";
    default: return "other";
    }
}

static const char* result(ssize_t ret, int e) {
    static char buf[32];
    if (ret < 0) snprintf(buf, sizeof buf, "-1 %s", err_name(e));
    else snprintf(buf, sizeof buf, "ret %zd", ret);
    return buf;
}

// scm_fds: number of fds queued in the socket's receive queue (fdinfo).
static int scm_fds(int sock) {
    char path[64], line[128];
    snprintf(path, sizeof path, "/proc/self/fdinfo/%d", sock);
    FILE* f = fopen(path, "r");
    int n = -1;
    while (fgets(line, sizeof line, f))
        sscanf(line, "scm_fds: %d", &n);
    fclose(f);
    return n;
}

static int inq(int sock) {
    int n = -1;
    ioctl(sock, SIOCINQ, &n);
    return n;
}

struct cmsg_spec {
    std::vector<int> fds;
    int level = SOL_SOCKET;
    int type = SCM_RIGHTS;
    long len_delta = 0;  // added to cmsg_len after CMSG_LEN(fds)
};

// Builds one sendmsg() with the given cmsgs and data length.
static ssize_t send_cmsgs(int sock, const std::vector<cmsg_spec>& specs, size_t data_len,
                          int flags, int* err) {
    size_t space = 0;
    for (auto& s : specs) space += CMSG_SPACE(s.fds.size() * sizeof(int));
    std::vector<cmsghdr> store(space / sizeof(cmsghdr) + 1);
    memset(store.data(), 0, space);
    char data[4] = {'s', 'c', 'a', 'n'};
    iovec iov{data, data_len};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = store.data();
    msg.msg_controllen = space;
    unsigned char* p = reinterpret_cast<unsigned char*>(store.data());
    for (auto& s : specs) {
        cmsghdr* c = reinterpret_cast<cmsghdr*>(p);
        c->cmsg_level = s.level;
        c->cmsg_type = s.type;
        c->cmsg_len = CMSG_LEN(s.fds.size() * sizeof(int)) + s.len_delta;
        memcpy(CMSG_DATA(c), s.fds.data(), s.fds.size() * sizeof(int));
        p += CMSG_SPACE(s.fds.size() * sizeof(int));
    }
    ssize_t ret = sendmsg(sock, &msg, flags | MSG_DONTWAIT);
    *err = errno;
    return ret;
}

static void row(const char* label, const std::vector<cmsg_spec>& specs, const char* cmsgs) {
    int sv[2];
    socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv);
    int e = 0;
    ssize_t ret = send_cmsgs(sv[0], specs, 4, 0, &e);
    printf("%-4s %-34s %-17s %-7d %d\n", label, cmsgs, result(ret, e), inq(sv[1]), scm_fds(sv[1]));
    close(sv[0]);
    close(sv[1]);
}

static void part_rules() {
    rlimit lim{1024, 1024};
    setrlimit(RLIMIT_NOFILE, &lim);
    int log_fd = open("/var/log/scand/scan.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
    int pipe_fd[2];
    if (pipe(pipe_fd) != 0) return;
    int closed_fd = 40;  // never opened in this process
    io_uring_params params{};
    int ring_fd = (int)syscall(__NR_io_uring_setup, 1, &params);
    printf("uid %d, RLIMIT_NOFILE soft %lu hard %lu, SOCK_SEQPACKET socketpair per row\n",
           (int)getuid(), (unsigned long)lim.rlim_cur, (unsigned long)lim.rlim_max);
    printf("data 4 bytes \"scan\", fds: log %d, pipe write end %d, closed %d, io_uring %d\n",
           log_fd, pipe_fd[1], closed_fd, ring_fd);
    printf("%-4s %-34s %-17s %-7s %s\n", "row", "cmsgs (fds per SCM_RIGHTS cmsg)", "sendmsg",
           "SIOCINQ", "scm_fds");
    row("1a", {{std::vector<int>(253, log_fd)}}, "1 cmsg: 253 x log");
    row("1b", {{std::vector<int>(254, log_fd)}}, "1 cmsg: 254 x log");
    row("2a", {{std::vector<int>(200, log_fd)}, {std::vector<int>(53, log_fd)}}, "2 cmsgs: 200 + 53");
    row("2b", {{std::vector<int>(200, log_fd)}, {std::vector<int>(54, log_fd)}}, "2 cmsgs: 200 + 54");
    row("2c", {{std::vector<int>(200, log_fd)}, {std::vector<int>(100, log_fd)}}, "2 cmsgs: 200 + 100");
    row("3a", {{{log_fd, closed_fd, pipe_fd[1]}}}, "1 cmsg: log, closed, pipe");
    row("3b", {{{log_fd, -1, pipe_fd[1]}}}, "1 cmsg: log, -1, pipe");
    row("3c", {{{log_fd, ring_fd, pipe_fd[1]}}}, "1 cmsg: log, io_uring, pipe");
    cmsg_spec short_len{{log_fd}};
    short_len.len_delta = -8;
    row("3d", {short_len}, "cmsg_len 12 (< 16)");
    cmsg_spec long_len{{log_fd}};
    long_len.len_delta = 8;
    row("3e", {long_len}, "cmsg_len 28 > msg_controllen 24");
    cmsg_spec bad_type{{log_fd}};
    bad_type.type = 99;
    row("3f", {bad_type}, "cmsg_type 99");
    cmsg_spec other_level{{log_fd}};
    other_level.level = 0;
    row("3g", {other_level}, "cmsg_level 0 (SOL_IP)");

    printf("\nrow 5: 0 data bytes + 1 fd (log), then recvmsg(MSG_DONTWAIT) on the peer\n");
    printf("%-15s %-10s %-7s %-8s %s\n", "type", "sendmsg", "SIOCINQ", "scm_fds", "recvmsg");
    const int types[2] = {SOCK_STREAM, SOCK_SEQPACKET};
    const char* names[2] = {"SOCK_STREAM", "SOCK_SEQPACKET"};
    for (int t = 0; t < 2; t++) {
        int sv[2];
        socketpair(AF_UNIX, types[t], 0, sv);
        int e = 0;
        ssize_t ret = send_cmsgs(sv[0], {{{log_fd}}}, 0, 0, &e);
        char sent[32];
        snprintf(sent, sizeof sent, "%s", result(ret, e));
        int q = inq(sv[1]), nf = scm_fds(sv[1]);
        alignas(cmsghdr) unsigned char ctl[CMSG_SPACE(sizeof(int))];
        char data[8];
        iovec iov{data, sizeof data};
        msghdr msg{};
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = ctl;
        msg.msg_controllen = sizeof ctl;
        ssize_t r = recvmsg(sv[1], &msg, MSG_DONTWAIT);
        int re = errno;
        int got = 0;
        if (r >= 0 && msg.msg_controllen > 0)
            got = (int)((CMSG_FIRSTHDR(&msg)->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        printf("%-15s %-10s %-7d %-8d %s, fds received %d\n", names[t], sent, q, nf,
               result(r, re), got);
        close(sv[0]);
        close(sv[1]);
    }
}

// Receives one 1-byte message with its fd and closes the fd.
static void receive_one(int sock) {
    alignas(cmsghdr) unsigned char ctl[CMSG_SPACE(sizeof(int))];
    char b;
    iovec iov{&b, 1};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = ctl;
    msg.msg_controllen = sizeof ctl;
    if (recvmsg(sock, &msg, MSG_DONTWAIT) == 1 && msg.msg_controllen > 0) {
        int fd;
        memcpy(&fd, CMSG_DATA(CMSG_FIRSTHDR(&msg)), sizeof fd);
        close(fd);
    }
}

static void print_run(int from, int to) {
    char range[32];
    if (from == to) snprintf(range, sizeof range, "%d", from);
    else snprintf(range, sizeof range, "%d-%d", from, to);
    printf("  send %-9s ret 1\n", range);
}

// Sends 1-byte messages with one fd each, numbered from first, until the
// first failure or count sends; prints runs of equal results and returns the
// next number.
static int send_until_fail(int sock, int fd, int first, int count) {
    int last_ok = first - 1;
    for (int i = first; i < first + count; i++) {
        int e = 0;
        ssize_t ret = send_cmsgs(sock, {{{fd}}}, 1, 0, &e);
        if (ret < 0) {
            if (last_ok >= first) print_run(first, last_ok);
            printf("  send %-9d %s\n", i, result(ret, e));
            return i + 1;
        }
        last_ok = i;
    }
    print_run(first, last_ok);
    return first + count;
}

static void part_inflight() {
    rlimit lim{64, 64};
    setrlimit(RLIMIT_NOFILE, &lim);
    int pipe_fd[2];
    if (pipe(pipe_fd) != 0) return;
    printf("uid %d, RLIMIT_NOFILE soft %lu hard %lu, SOCK_STREAM socketpair, the peer reads only where shown\n",
           (int)getuid(), (unsigned long)lim.rlim_cur, (unsigned long)lim.rlim_max);
    printf("each send: 1 byte + 1 fd (pipe write end %d)\n", pipe_fd[1]);
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    int next = send_until_fail(sv[0], pipe_fd[1], 1, 100);
    printf("  peer: SIOCINQ %d, scm_fds %d\n", inq(sv[1]), scm_fds(sv[1]));
    receive_one(sv[1]);
    printf("  received 1 message and closed its fd: scm_fds %d\n", scm_fds(sv[1]));
    send_until_fail(sv[0], pipe_fd[1], next, 100);
    printf("  peer: SIOCINQ %d, scm_fds %d\n", inq(sv[1]), scm_fds(sv[1]));
    close(sv[0]);
    close(sv[1]);

    printf("one send of 1 byte + 200 fds (the same pipe end), then sends of 1 fd\n");
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    int e = 0;
    ssize_t ret = send_cmsgs(sv[0], {{std::vector<int>(200, pipe_fd[1])}}, 1, 0, &e);
    printf("  send 1 (200 fds) %s, peer scm_fds %d\n", result(ret, e), scm_fds(sv[1]));
    send_until_fail(sv[0], pipe_fd[1], 2, 100);
    printf("  peer: scm_fds %d\n", scm_fds(sv[1]));
    close(sv[0]);
    close(sv[1]);
}

int main(int argc, char** argv) {
    if (argc > 1 && strcmp(argv[1], "inflight") == 0) part_inflight();
    else part_rules();
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
sudo useradd -M -s /usr/sbin/nologin updater
g++ -std=c++17 -O2 -Wall -Wextra fd_limits.cpp -o fd_limits
./fd_limits && sudo -u updater ./fd_limits inflight && sudo ./fd_limits inflight
# -> uid 1000, RLIMIT_NOFILE soft 1024 hard 1024, SOCK_SEQPACKET socketpair per row
# -> data 4 bytes "scan", fds: log 3, pipe write end 5, closed 40, io_uring 6
# -> row  cmsgs (fds per SCM_RIGHTS cmsg)    sendmsg           SIOCINQ scm_fds
# -> 1a   1 cmsg: 253 x log                  ret 4             4       253
# -> 1b   1 cmsg: 254 x log                  -1 EINVAL         0       0
# -> 2a   2 cmsgs: 200 + 53                  ret 4             4       253
# -> 2b   2 cmsgs: 200 + 54                  -1 EINVAL         0       0
# -> 2c   2 cmsgs: 200 + 100                 -1 EINVAL         0       0
# -> 3a   1 cmsg: log, closed, pipe          -1 EBADF          0       0
# -> 3b   1 cmsg: log, -1, pipe              -1 EBADF          0       0
# -> 3c   1 cmsg: log, io_uring, pipe        -1 EINVAL         0       0
# -> 3d   cmsg_len 12 (< 16)                 -1 EINVAL         0       0
# -> 3e   cmsg_len 28 > msg_controllen 24    -1 EINVAL         0       0
# -> 3f   cmsg_type 99                       -1 EINVAL         0       0
# -> 3g   cmsg_level 0 (SOL_IP)              ret 4             4       0
# ->
# -> row 5: 0 data bytes + 1 fd (log), then recvmsg(MSG_DONTWAIT) on the peer
# -> type            sendmsg    SIOCINQ scm_fds  recvmsg
# -> SOCK_STREAM     ret 0      0       0        -1 EAGAIN, fds received 0
# -> SOCK_SEQPACKET  ret 0      0       1        ret 0, fds received 1
# -> uid 1001, RLIMIT_NOFILE soft 64 hard 64, SOCK_STREAM socketpair, the peer reads only where shown
# -> each send: 1 byte + 1 fd (pipe write end 4)
# ->   send 1-65      ret 1
# ->   send 66        -1 ETOOMANYREFS
# ->   peer: SIOCINQ 65, scm_fds 65
# ->   received 1 message and closed its fd: scm_fds 64
# ->   send 67        ret 1
# ->   send 68        -1 ETOOMANYREFS
# ->   peer: SIOCINQ 65, scm_fds 65
# -> one send of 1 byte + 200 fds (the same pipe end), then sends of 1 fd
# ->   send 1 (200 fds) ret 1, peer scm_fds 200
# ->   send 2         -1 ETOOMANYREFS
# ->   peer: scm_fds 200
# -> uid 0, RLIMIT_NOFILE soft 64 hard 64, SOCK_STREAM socketpair, the peer reads only where shown
# -> each send: 1 byte + 1 fd (pipe write end 4)
# ->   send 1-100     ret 1
# ->   peer: SIOCINQ 100, scm_fds 100
# ->   received 1 message and closed its fd: scm_fds 99
# ->   send 101-200   ret 1
# ->   peer: SIOCINQ 199, scm_fds 199
# -> one send of 1 byte + 200 fds (the same pipe end), then sends of 1 fd
# ->   send 1 (200 fds) ret 1, peer scm_fds 200
# ->   send 2-101     ret 1
# ->   peer: scm_fds 300
```

</details>

```bash
python3 -c "print('updater: sends 1..65 succeed:', [k for k in range(1,70) if not (k-1) > 64][-1], ' first refused:', [k for k in range(1,70) if (k-1) > 64][0]); print('after 1 recv: inflight', 65-1, '-> send ok ->', 65, '-> next refused (65 > 64)'); print('200-fd message: check 0 > 64 is false, inflight becomes', 200, '; next: 200 > 64 refused')"
# -> updater: sends 1..65 succeed: 65  first refused: 66
# -> after 1 recv: inflight 64 -> send ok -> 65 -> next refused (65 > 64)
# -> 200-fd message: check 0 > 64 is false, inflight becomes 200 ; next: 200 > 64 refused
```

<div align="center">

| Dòng | Đầu vào | `sendmsg()` | Quy tắc |
|:---|:---|:---|:---|
| 1a, 1b | 253 fd, rồi 254 fd trong một message | 4, rồi `EINVAL` | `SCM_MAX_FD` = 253 ([include/net/scm.h L18](https://github.com/torvalds/linux/blob/v6.8/include/net/scm.h#L18)), kiểm ở [scm.c L78](https://github.com/torvalds/linux/blob/v6.8/net/core/scm.c#L78) |
| 2a, 2b | hai control message 200 + 53, rồi 200 + 54 | 4, rồi `EINVAL` | giới hạn tính cho cả message, [L93-L94](https://github.com/torvalds/linux/blob/v6.8/net/core/scm.c#L93-L94) |
| 3a, 3b | một fd chưa mở, hay -1 | `EBADF` | [L105-L106](https://github.com/torvalds/linux/blob/v6.8/net/core/scm.c#L105-L106) |
| 3c | một fd io_uring | `EINVAL` | [L108-L111](https://github.com/torvalds/linux/blob/v6.8/net/core/scm.c#L108-L111) |
| 3d, 3e | `cmsg_len` nhỏ hơn 16, hay vượt quá `msg_controllen` | `EINVAL` | `CMSG_OK` ([include/linux/socket.h L131-L134](https://github.com/torvalds/linux/blob/v6.8/include/linux/socket.h#L131-L134)), kiểm ở [scm.c L154-L155](https://github.com/torvalds/linux/blob/v6.8/net/core/scm.c#L154-L155) |
| 3f | `cmsg_type` 99 | `EINVAL` | [L202-L203](https://github.com/torvalds/linux/blob/v6.8/net/core/scm.c#L202-L203) |
| 3g | `cmsg_level` 0 | 4, fd không được gửi | [L157-L158](https://github.com/torvalds/linux/blob/v6.8/net/core/scm.c#L157-L158) |
| 5 | 0 byte dữ liệu kèm 1 fd, stream | 0, fd mất | không skb nào được tạo, [af_unix.c L2215](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2215) |
| 5 | 0 byte dữ liệu kèm 1 fd, seqpacket | 0, fd tới cùng message rỗng | mỗi message một skb |
| `inflight` | `updater`, message thứ 66 chưa đọc | `ETOOMANYREFS` | `unix_inflight > RLIMIT_NOFILE`, [net/unix/scm.c L96-L110](https://github.com/torvalds/linux/blob/v6.8/net/unix/scm.c#L96-L110) |
| `inflight` | root, cùng các lần gửi | luôn thành công | root có `CAP_SYS_RESOURCE` |

</div>

Message bị từ chối thì bị từ chối trọn vẹn: `SIOCINQ` 0 và `scm_fds` 0, cả phần dữ liệu cũng không đi. Hai dòng không báo lỗi nguy hiểm hơn các dòng báo lỗi:

- **Dòng 3g.** Control message có level khác `SOL_SOCKET` bị bỏ qua lặng lẽ. Dữ liệu tới, fd không tới, bên gửi không biết.
- **Dòng 5, stream.** Gửi fd mà không kèm byte dữ liệu nào thì `sendmsg()` trả 0 và fd mất. `unix_stream_sendmsg` chỉ gắn fd vào skb tạo trong vòng `while (sent < len)`, và vòng này không chạy khi `len` bằng 0. Trên stream phải gửi ít nhất một byte cùng fd ([unix(7)](https://manpages.ubuntu.com/manpages/noble/man7/unix.7.html#SCM_SECURITY)).

Giới hạn của chế độ `inflight` tính theo user, không theo process. `unix_inflight` của một user đếm mọi fd in-flight mà user đó đã gửi, socket hay không. Khi số này lớn hơn giới hạn mềm `RLIMIT_NOFILE` của process gửi, kernel trả `ETOOMANYREFS`. Phép kiểm chạy trước khi cộng fd của message hiện tại, nên một message 200 fd vẫn đi khi bộ đếm là 0. Giới hạn thật là `RLIMIT_NOFILE` cộng tối đa 253. Giới hạn này chặn một process thường giữ vô số file mở bằng cách gửi chúng vào hàng đợi không ai đọc. Trong kernel Ubuntu chạy lab, phép kiểm này nằm ở `too_many_unix_fds` của `af_unix.c` ([L1815-L1822](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/net/unix/af_unix.c?h=Ubuntu-6.8.0-147.147#n1815)), và `unix_inflight` được cộng trong `unix_add_edges` của `garbage.c` ([L192-L225](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/net/unix/garbage.c?h=Ubuntu-6.8.0-147.147#n192)).

Phía nhận quyết định số fd được cài. Chương trình dưới đây cho `scand` gửi 8 byte `"scan.log"` và 3 fd, rồi đóng memfd và đầu ghi pipe của nó. Bản trong skb trở thành đầu ghi cuối cùng. `scand` đọc không chặn đầu đọc pipe trước và sau `recvmsg()` của worker: `EAGAIN` nghĩa là còn đầu ghi, 0 nghĩa là đầu ghi đã đóng. Mỗi dòng đổi một đầu vào của `recvmsg()`:

<details>
<summary>Code</summary>

```cpp
// Shows what the receiver of an SCM_RIGHTS message gets: a full or short
// control buffer, no control buffer, a full fd table, MSG_CMSG_CLOEXEC,
// MSG_PEEK, and where a stream read stops after an skb that carried fds.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra fd_receive.cpp -o fd_receive && ./fd_receive
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <linux/sockios.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

static const char* err_name(int e) {
    switch (e) {
    case EAGAIN: return "EAGAIN";
    default: return "other";
    }
}

static int log_fd;

// One message from scand: "scan.log" + 3 fds (log file, report memfd, write
// end of the results pipe). scand closes its own memfd and pipe write end
// right after sendmsg(), so the message holds the only write end.
struct sent_msg {
    int results_rd;  // read end, kept by scand
};

static sent_msg send_scan(int sock) {
    int pipe_fd[2];
    if (pipe2(pipe_fd, O_NONBLOCK) != 0) return {-1};
    int report_fd = memfd_create("report", 0);
    int fds[3] = {log_fd, report_fd, pipe_fd[1]};
    alignas(cmsghdr) unsigned char ctl[CMSG_SPACE(sizeof fds)];
    char data[] = "scan.log";
    iovec iov{data, 8};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = ctl;
    msg.msg_controllen = sizeof ctl;
    cmsghdr* c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof fds);
    memcpy(CMSG_DATA(c), fds, sizeof fds);
    sendmsg(sock, &msg, 0);
    close(report_fd);
    close(pipe_fd[1]);
    return {pipe_fd[0]};
}

// Non-blocking read of the results pipe: EAGAIN while a write end exists,
// 0 (EOF) once the last write end is gone.
static std::string pipe_state(int rd) {
    char b;
    ssize_t n = read(rd, &b, 1);
    if (n == 0) return "0 (EOF)";
    if (n < 0) return err_name(errno);
    return "data";
}

struct received {
    ssize_t ret;
    int flags;
    size_t controllen;
    size_t cmsg_len;
    std::vector<int> fds;
};

static received recv_scan(int sock, size_t ctl_len, bool null_ctl, int flags,
                          size_t buf_len = 64) {
    std::vector<char> buf(buf_len);
    alignas(cmsghdr) unsigned char ctl[64];
    iovec iov{buf.data(), buf.size()};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = null_ctl ? nullptr : ctl;
    msg.msg_controllen = ctl_len;
    received r{};
    r.ret = recvmsg(sock, &msg, flags);
    r.flags = msg.msg_flags;
    r.controllen = msg.msg_controllen;
    for (cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
        r.cmsg_len = c->cmsg_len;
        int n = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
        for (int i = 0; i < n; i++) {
            int fd;
            memcpy(&fd, CMSG_DATA(c) + i * sizeof(int), sizeof fd);
            r.fds.push_back(fd);
        }
    }
    return r;
}

static std::string fd_list(const std::vector<int>& fds) {
    std::string s;
    for (int fd : fds) s += (s.empty() ? "" : " ") + std::to_string(fd);
    return s.empty() ? "-" : s;
}

static std::string target(int fd) {
    char path[64], t[128];
    snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    ssize_t n = readlink(path, t, sizeof t - 1);
    t[n < 0 ? 0 : n] = '\0';
    return t;
}

static unsigned long ino(int fd) {
    struct stat st;
    fstat(fd, &st);
    return (unsigned long)st.st_ino;
}

static void close_all(const std::vector<int>& fds) {
    for (int fd : fds) close(fd);
}

// Rows 1-4: one input of the receive call changes per row.
static void table_row(const char* label, const char* input, size_t ctl_len, bool null_ctl,
                      bool one_slot) {
    int sv[2];
    socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv);
    sent_msg s = send_scan(sv[0]);
    std::string before = pipe_state(s.results_rd);
    rlimit normal{1024, 1024};
    int lowest = -1;
    if (one_slot) {
        lowest = dup(0);  // the lowest free fd number
        close(lowest);
        rlimit lim{(rlim_t)lowest + 1, 1024};
        setrlimit(RLIMIT_NOFILE, &lim);
    }
    received r = recv_scan(sv[1], ctl_len, null_ctl, 0);
    setrlimit(RLIMIT_NOFILE, &normal);
    std::string after = pipe_state(s.results_rd);
    char cl[24] = "-";
    if (r.cmsg_len) snprintf(cl, sizeof cl, "%zu", r.cmsg_len);
    printf("%-3s %-32s %-4zd %-11s %-8zu %-9s %-9s %s -> %s\n", label, input, r.ret,
           (r.flags & MSG_CTRUNC) ? "MSG_CTRUNC" : "0", r.controllen, cl,
           fd_list(r.fds).c_str(), before.c_str(), after.c_str());
    if (one_slot)
        printf("      lowest free fd %d, RLIMIT_NOFILE soft %d hard 1024 during recvmsg\n",
               lowest, lowest + 1);
    for (int fd : r.fds) printf("      fd %d -> %s\n", fd, target(fd).c_str());
    close_all(r.fds);
    close(s.results_rd);
    close(sv[0]);
    close(sv[1]);
}

int main() {
    rlimit lim{1024, 1024};
    setrlimit(RLIMIT_NOFILE, &lim);
    log_fd = open("/var/log/scand/scan.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
    printf("RLIMIT_NOFILE soft 1024 hard 1024 unless a row says otherwise\n");
    printf("each row: new SOCK_SEQPACKET socketpair, scand sends \"scan.log\" (8 bytes)\n");
    printf("  + fds [log, report memfd, results pipe write end], then closes its\n");
    printf("  memfd and write end; \"pipe\" = non-blocking read of the results pipe\n");
    printf("  before -> after the worker's recvmsg\n\n");
    printf("%-3s %-32s %-4s %-11s %-8s %-9s %-9s %s\n", "row", "receiver input", "ret",
           "msg_flags", "ctl_out", "cmsg_len", "fds", "pipe");
    table_row("1", "controllen 32 = CMSG_SPACE(12)", CMSG_SPACE(3 * sizeof(int)), false, false);
    table_row("2", "controllen 24 = CMSG_SPACE(4)", CMSG_SPACE(sizeof(int)), false, false);
    table_row("3", "msg_control NULL, controllen 0", 0, true, false);

    table_row("4", "controllen 32, 1 free fd slot", CMSG_SPACE(3 * sizeof(int)), false, true);

    // Row 5: MSG_CMSG_CLOEXEC.
    printf("\nrow 5: FD_CLOEXEC of each received fd\n");
    const int flag_sets[2] = {0, MSG_CMSG_CLOEXEC};
    const char* flag_names[2] = {"flags 0", "flags MSG_CMSG_CLOEXEC"};
    for (int i = 0; i < 2; i++) {
        int sv[2];
        socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv);
        sent_msg s = send_scan(sv[0]);
        received r = recv_scan(sv[1], CMSG_SPACE(3 * sizeof(int)), false, flag_sets[i]);
        printf("  5%c %-24s fds %-9s FD_CLOEXEC", 'a' + i, flag_names[i], fd_list(r.fds).c_str());
        for (int fd : r.fds) printf(" %d", (fcntl(fd, F_GETFD) & FD_CLOEXEC) ? 1 : 0);
        printf("\n");
        close_all(r.fds);
        close(s.results_rd);
        close(sv[0]);
        close(sv[1]);
    }

    // Row 6: MSG_PEEK, then a normal read of the same message.
    printf("\nrow 6: recvmsg(MSG_PEEK), then recvmsg(0) of the same message\n");
    {
        int sv[2];
        socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv);
        sent_msg s = send_scan(sv[0]);
        received peek = recv_scan(sv[1], CMSG_SPACE(3 * sizeof(int)), false, MSG_PEEK);
        std::string mid = pipe_state(s.results_rd);
        received read = recv_scan(sv[1], CMSG_SPACE(3 * sizeof(int)), false, false);
        int left = -1;
        ioctl(sv[1], SIOCINQ, &left);
        printf("  MSG_PEEK: ret %zd, fds %s; normal: ret %zd, fds %s; SIOCINQ after %d\n",
               peek.ret, fd_list(peek.fds).c_str(), read.ret, fd_list(read.fds).c_str(), left);
        for (size_t i = 0; i < peek.fds.size() && i < read.fds.size(); i++)
            printf("  peek fd %2d / read fd %2d  ino %-6lu %-6lu %s\n", peek.fds[i], read.fds[i],
                   ino(peek.fds[i]), ino(read.fds[i]), target(read.fds[i]).c_str());
        close_all(read.fds);
        std::string after_read = pipe_state(s.results_rd);
        close_all(peek.fds);
        std::string after_peek = pipe_state(s.results_rd);
        printf("  pipe after the peek %s, after closing the 3 read fds %s,\n", mid.c_str(),
               after_read.c_str());
        printf("  after closing the 3 peek fds too %s\n", after_peek.c_str());
        close(s.results_rd);
        close(sv[0]);
        close(sv[1]);
    }

    // Row 7: SOCK_STREAM, one 65536-byte sendmsg with 1 fd, two big reads.
    printf("\nrow 7: SOCK_STREAM, one sendmsg of 65536 bytes + 1 fd (report memfd),\n");
    printf("  then recvmsg with a 131072-byte buffer, twice (default buffers)\n");
    {
        int sv[2];
        socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
        int report_fd = memfd_create("report", 0);
        std::vector<char> data(65536, 'r');
        alignas(cmsghdr) unsigned char ctl[CMSG_SPACE(sizeof(int))];
        iovec iov{data.data(), data.size()};
        msghdr msg{};
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = ctl;
        msg.msg_controllen = sizeof ctl;
        cmsghdr* c = CMSG_FIRSTHDR(&msg);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &report_fd, sizeof(int));
        ssize_t sent = sendmsg(sv[0], &msg, 0);
        close(report_fd);
        int in = -1, out = -1;
        ioctl(sv[1], SIOCINQ, &in);
        ioctl(sv[0], SIOCOUTQ, &out);
        printf("  sendmsg ret %zd; reader SIOCINQ %d, writer SIOCOUTQ %d\n", sent, in, out);
        for (int call = 1; call <= 2; call++) {
            received r = recv_scan(sv[1], CMSG_SPACE(sizeof(int)), false, MSG_DONTWAIT, 131072);
            ioctl(sv[1], SIOCINQ, &in);
            printf("  call %d: ret %-6zd cmsg %-3s fds %-3s msg_flags %-3s SIOCINQ after %d\n",
                   call, r.ret, r.cmsg_len ? "yes" : "no", fd_list(r.fds).c_str(),
                   r.flags ? "set" : "0", in);
            close_all(r.fds);
        }
        close(sv[0]);
        close(sv[1]);
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra fd_receive.cpp -o fd_receive && ./fd_receive
# -> RLIMIT_NOFILE soft 1024 hard 1024 unless a row says otherwise
# -> each row: new SOCK_SEQPACKET socketpair, scand sends "scan.log" (8 bytes)
# ->   + fds [log, report memfd, results pipe write end], then closes its
# ->   memfd and write end; "pipe" = non-blocking read of the results pipe
# ->   before -> after the worker's recvmsg
# ->
# -> row receiver input                   ret  msg_flags   ctl_out  cmsg_len  fds       pipe
# -> 1   controllen 32 = CMSG_SPACE(12)   8    0           32       28        7 8 9     EAGAIN -> EAGAIN
# ->       fd 7 -> /var/log/scand/scan.log
# ->       fd 8 -> /memfd:report (deleted)
# ->       fd 9 -> pipe:[13442]
# -> 2   controllen 24 = CMSG_SPACE(4)    8    MSG_CTRUNC  24       24        7 8       EAGAIN -> 0 (EOF)
# ->       fd 7 -> /var/log/scand/scan.log
# ->       fd 8 -> /memfd:report (deleted)
# -> 3   msg_control NULL, controllen 0   8    MSG_CTRUNC  0        -         -         EAGAIN -> 0 (EOF)
# -> 4   controllen 32, 1 free fd slot    8    MSG_CTRUNC  24       20        7         EAGAIN -> 0 (EOF)
# ->       lowest free fd 7, RLIMIT_NOFILE soft 8 hard 1024 during recvmsg
# ->       fd 7 -> /var/log/scand/scan.log
# ->
# -> row 5: FD_CLOEXEC of each received fd
# ->   5a flags 0                  fds 7 8 9     FD_CLOEXEC 0 0 0
# ->   5b flags MSG_CMSG_CLOEXEC   fds 7 8 9     FD_CLOEXEC 1 1 1
# ->
# -> row 6: recvmsg(MSG_PEEK), then recvmsg(0) of the same message
# ->   MSG_PEEK: ret 8, fds 7 8 9; normal: ret 8, fds 10 11 12; SIOCINQ after 0
# ->   peek fd  7 / read fd 10  ino 262248 262248 /var/log/scand/scan.log
# ->   peek fd  8 / read fd 11  ino 1101   1101   /memfd:report (deleted)
# ->   peek fd  9 / read fd 12  ino 13465  13465  pipe:[13465]
# ->   pipe after the peek EAGAIN, after closing the 3 read fds EAGAIN,
# ->   after closing the 3 peek fds too 0 (EOF)
# ->
# -> row 7: SOCK_STREAM, one sendmsg of 65536 bytes + 1 fd (report memfd),
# ->   then recvmsg with a 131072-byte buffer, twice (default buffers)
# ->   sendmsg ret 65536; reader SIOCINQ 65536, writer SIOCOUTQ 67072
# ->   call 1: ret 36544  cmsg yes fds 6   msg_flags 0   SIOCINQ after 28992
# ->   call 2: ret 28992  cmsg no  fds -   msg_flags 0   SIOCINQ after 0
```

</details>

```bash
python3 -c "
print('row 2: scm_max_fds = (24 - 16) // 4 =', (24-16)//4, ', CMSG_LEN(2*4) =', 16+8, ', CMSG_SPACE(2*4) =', 16+8)
print('row 4: CMSG_LEN(1*4) =', 16+4, ', CMSG_SPACE(1*4) =', 16+8)
print('row 7: 36544 + 28992 =', 36544+28992, ', truesize 37120 + 29952 =', 37120+29952, ', buffer left after call 1:', 131072-36544)
"
# -> row 2: scm_max_fds = (24 - 16) // 4 = 2 , CMSG_LEN(2*4) = 24 , CMSG_SPACE(2*4) = 24
# -> row 4: CMSG_LEN(1*4) = 20 , CMSG_SPACE(1*4) = 24
# -> row 7: 36544 + 28992 = 65536 , truesize 37120 + 29952 = 67072 , buffer left after call 1: 94528
```

<div align="center">

| Dòng | Đầu vào của `recvmsg()` | fd được cài | `MSG_CTRUNC` | Pipe sau `recvmsg()` |
|:---|:---|:---|:---:|:---|
| 1 | `msg_controllen` 32 = `CMSG_SPACE(12)` | 3 | không | còn đầu ghi |
| 2 | `msg_controllen` 24 | 2 | có | EOF: đầu ghi bị đóng |
| 3 | không có control buffer | 0 | có | EOF |
| 4 | chỉ còn 1 số fd trống | 1 | có | EOF |
| 5 | `MSG_CMSG_CLOEXEC` | 3, có `FD_CLOEXEC` | không | còn |
| 6 | `MSG_PEEK` rồi đọc thường | 3 + 3 | không | còn tới khi đóng cả 6 fd |
| 7 | stream, 65536 byte + 1 fd, đọc 131072 byte | 1, ở lần đọc đầu | không | |

</div>

Bốn quy tắc cho code nhận fd:

- **fd không vừa thì bị đóng, và `recvmsg()` vẫn thành công.** `scm_detach_fds` cài tối đa `(msg_controllen - 16) / 4` fd, dừng ở lỗi đầu tiên, rồi bỏ cả danh sách ([L314-L357](https://github.com/torvalds/linux/blob/v6.8/net/core/scm.c#L314-L357)). File chưa được cài mất tham chiếu cuối, nên đóng. Ở dòng 4, `RLIMIT_NOFILE` 8 chỉ chừa một số fd trống. Theo source, lần cài thứ hai gặp `EMFILE` ([fs/file.c L520-L522](https://github.com/torvalds/linux/blob/v6.8/fs/file.c#L520-L522)), vòng cài dừng, và lỗi không đi đâu vì `scm_detach_fds` có kiểu `void` ([scm.c L309](https://github.com/torvalds/linux/blob/v6.8/net/core/scm.c#L309), [L327-L331](https://github.com/torvalds/linux/blob/v6.8/net/core/scm.c#L327-L331)). `recvmsg()` vẫn trả 8. Dấu hiệu duy nhất là `MSG_CTRUNC`, và code nhận fd phải kiểm nó.
- **Đọc bằng `read()` hay `recv()` là đóng mọi fd đang tới.** Dòng 3 không có control buffer. Kernel đặt `MSG_CTRUNC` và bỏ cả ba file ([include/net/scm.h L164-L171](https://github.com/torvalds/linux/blob/v6.8/include/net/scm.h#L164-L171)). Bên gửi không được báo gì.
- **fd nhận được không có `FD_CLOEXEC`, trừ khi có `MSG_CMSG_CLOEXEC`.** Cờ close-on-exec thuộc về ô trong bảng fd, không thuộc về file, nên nó không đi theo fd. Process nhận fd rồi `exec` một chương trình khác sẽ để lộ fd đó, trừ khi dùng `MSG_CMSG_CLOEXEC` ([L313](https://github.com/torvalds/linux/blob/v6.8/net/core/scm.c#L313)).
- **`MSG_PEEK` cài một bộ fd riêng.** Lần peek nhận bản sao danh sách ([af_unix.c L1778-L1780](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1778-L1780)), và lần đọc thường nhận bản gốc, nên dòng 6 có 6 fd cho 3 file. Code peek phải đóng những fd peek trả về.

Dòng 7 là quy tắc ranh giới ở mục 3.4 nhìn từ phía fd. 65536 byte thành hai skb, 36544 và 28992 byte, và fd chỉ gắn vào skb đầu ([af_unix.c L2240-L2246](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2240-L2246)). Lần đọc đầu dừng sau skb đó, dù buffer còn chỗ cho 94528 byte.

### 7.3. Vòng tham chiếu và garbage collector

fd của một Unix socket cũng gửi được qua Unix socket. Điều này tạo ra một trường hợp mà đếm tham chiếu không giải quyết được: một socket nằm trong chính hàng đợi của nó. `s1` và `s2` là hai đầu của một `socketpair()`. Hình dưới đây cho thấy trạng thái sau khi chương trình ở dưới gửi fd của `s2` qua `s1`, nên fd đó vào hàng đợi của `s2`, rồi đóng cả hai fd:

<p align="center">
  <img src="images/gc_cycle.svg" alt="Socket s2 chỉ còn được tham chiếu bởi một skb nằm trong chính hàng đợi nhận của s2; s1 được giữ bởi tham chiếu peer của s2; không process nào còn fd tới hai socket">
</p>

Vòng chờ nhau như sau. File của `s2` còn một tham chiếu, do skb giữ. skb nằm trong hàng đợi của `s2`, và hàng đợi chỉ bị dọn khi `s2` được giải phóng. `s2` chỉ được giải phóng khi file của nó mất tham chiếu cuối. Không bước nào bắt đầu được. `s1` cũng không được giải phóng, vì `s2` còn giữ tham chiếu peer tới nó.

Garbage collector của Unix socket gỡ vòng này. Upstream viết lại bộ thu gom ở Linux 6.10 ([commit *af_unix: Replace garbage collection algorithm.*](https://github.com/torvalds/linux/commit/4090fa373f0e763c43610853d2774b5979915959)). Source của kernel Ubuntu `6.8.0-147` chạy lab đã có bộ thu gom mới này, nên các link về bộ thu gom trong mục này trỏ tới source đó. Mỗi fd Unix socket đang in-flight là một cạnh trong đồ thị: từ socket được gửi tới socket có hàng đợi chứa nó ([unix_add_edges, net/unix/garbage.c L192-L225](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/net/unix/garbage.c?h=Ubuntu-6.8.0-147.147#n192)). Bộ thu gom tìm các thành phần liên thông mạnh (SCC) của đồ thị. Một socket là rác khi mọi tham chiếu tới file của nó đều đến từ các skb trong cùng SCC: `file_count` bằng số cạnh đi ra của nó ([unix_vertex_dead, L334-L356](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/net/unix/garbage.c?h=Ubuntu-6.8.0-147.147#n334)). Bộ thu gom không chạy theo lịch. `unix_gc` được gọi ở hai chỗ. Thứ nhất, khi một Unix socket bất kỳ được giải phóng lúc còn Unix socket in-flight, `unix_release_sock` gọi nó ([af_unix.c L721-L722](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/net/unix/af_unix.c?h=Ubuntu-6.8.0-147.147#n721)). Thứ hai, `sendmsg()` gọi `wait_for_unix_gc` ([af_unix.c L1977](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/net/unix/af_unix.c?h=Ubuntu-6.8.0-147.147#n1977) cho datagram, [L2253](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/net/unix/af_unix.c?h=Ubuntu-6.8.0-147.147#n2253) cho stream), và hàm này gọi `unix_gc` khi tổng số Unix socket in-flight vượt 16000 ([garbage.c L622-L646](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/net/unix/garbage.c?h=Ubuntu-6.8.0-147.147#n622)). Cùng hàm đó bắt một user đã có từ 2024 (`SCM_MAX_FD` × 8) fd in-flight trở lên, khi gửi thêm fd của Unix socket, chờ lần thu gom đang chạy xong. `unix_gc` chỉ đưa việc thu gom vào workqueue, để một kworker chạy sau ([garbage.c L614-L620](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/net/unix/garbage.c?h=Ubuntu-6.8.0-147.147#n614)).

Chương trình dưới đây chạy trong một network namespace mới, nên dòng `UNIX-STREAM` của `/proc/net/protocols` chỉ đếm socket của nó. Số này giảm khi `struct sock` thật sự được giải phóng, trong `unix_sock_destructor` ([af_unix.c L596](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L596)), không phải khi `close()`. Dòng A đóng `s1` rồi `s2`, rồi đóng một cặp socket không liên quan. Dòng B đóng theo thứ tự ngược lại. Dòng C gửi một file thường thay cho `s2`:

<details>
<summary>Code</summary>

```cpp
// Shows the garbage collector for Unix sockets in flight: a socket whose fd
// sits in its own receive queue survives both close() calls until a GC pass
// runs. Counts come from /proc/net/protocols of a fresh network namespace.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra gc_cycle.cpp -o gc_cycle && sudo unshare -n ./gc_cycle
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

// Sockets in use in this network namespace, UNIX-STREAM row.
static int stream_count() {
    FILE* f = fopen("/proc/net/protocols", "r");
    char line[256], name[32];
    int size, sockets, n = -1;
    while (fgets(line, sizeof line, f))
        if (sscanf(line, "%31s %d %d", name, &size, &sockets) == 3 &&
            strcmp(name, "UNIX-STREAM") == 0)
            n = sockets;
    fclose(f);
    return n;
}

static void show(const char* step) {
    printf("  %-44s UNIX-STREAM sockets %d\n", step, stream_count());
}

static void ss() {
    FILE* p = popen("ss -xap", "r");
    char line[256];
    while (fgets(line, sizeof line, p)) printf("    ss| %s", line);
    pclose(p);
}

static double now_ms() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

// Polls the count every 1 ms for up to 2 s, from the moment t0.
static void wait_for(int target, double t0) {
    int first = stream_count();
    printf("  %-44s UNIX-STREAM sockets %d\n", "read right after the close returned", first);
    while (now_ms() - t0 < 2000) {
        if (stream_count() == target) {
            printf("  %-44s UNIX-STREAM sockets %d after %.1f ms\n", "polled every 1 ms",
                   target, now_ms() - t0);
            return;
        }
        usleep(1000);
    }
    printf("  still not %d after 2000 ms\n", target);
}

// Sends 1 byte with one fd over sock.
static void send_fd(int sock, int fd) {
    alignas(cmsghdr) unsigned char ctl[CMSG_SPACE(sizeof(int))];
    char b = 'x';
    iovec iov{&b, 1};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = ctl;
    msg.msg_controllen = sizeof ctl;
    cmsghdr* c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &fd, sizeof fd);
    printf("  sendmsg ret %zd\n", sendmsg(sock, &msg, 0));
}

int main() {
    printf("fresh network namespace, uid %d\n", (int)getuid());
    show("start");

    printf("\nA: s2's own fd sent over s1 (lands in s2's queue); close s1, then s2\n");
    int sv[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    printf("  s1 = fd %d, s2 = fd %d\n", sv[0], sv[1]);
    send_fd(sv[0], sv[1]);
    show("after the send");
    close(sv[0]);
    show("after close(s1)");
    usleep(100 * 1000);  // let the GC pass queued by close(s1) finish first
    show("100 ms later");
    close(sv[1]);
    show("after close(s2)");
    ss();
    usleep(500 * 1000);
    show("500 ms later");
    int junk[2];
    socketpair(AF_UNIX, SOCK_STREAM, 0, junk);
    show("throwaway socketpair created");
    close(junk[0]);
    double t0 = now_ms();
    close(junk[1]);
    printf("  throwaway closed\n");
    wait_for(0, t0);

    printf("\nB: the same cycle, close s2 first and s1 last\n");
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    send_fd(sv[0], sv[1]);
    close(sv[1]);
    show("after close(s2)");
    t0 = now_ms();
    close(sv[0]);
    printf("  close(s1) returned\n");
    wait_for(0, t0);

    printf("\nC: no cycle, a regular file (scan.log) sent over s1; close s1, then s2\n");
    int log_fd = open("/var/log/scand/scan.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    send_fd(sv[0], log_fd);
    close(sv[0]);
    show("after close(s1)");
    close(sv[1]);
    show("after close(s2)");
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
sudo mkdir -p /var/log/scand
g++ -std=c++17 -O2 -Wall -Wextra gc_cycle.cpp -o gc_cycle && sudo unshare -n ./gc_cycle
# -> fresh network namespace, uid 0
# ->   start                                        UNIX-STREAM sockets 0
# ->
# -> A: s2's own fd sent over s1 (lands in s2's queue); close s1, then s2
# ->   s1 = fd 3, s2 = fd 4
# ->   sendmsg ret 1
# ->   after the send                               UNIX-STREAM sockets 2
# ->   after close(s1)                              UNIX-STREAM sockets 2
# ->   100 ms later                                 UNIX-STREAM sockets 2
# ->   after close(s2)                              UNIX-STREAM sockets 2
# ->     ss| Netid State Recv-Q Send-Q Local Address:Port  Peer Address:PortProcess
# ->     ss| u_str ESTAB 1      0                  * 16911            * 0
# ->   500 ms later                                 UNIX-STREAM sockets 2
# ->   throwaway socketpair created                 UNIX-STREAM sockets 4
# ->   throwaway closed
# ->   read right after the close returned          UNIX-STREAM sockets 2
# ->   polled every 1 ms                            UNIX-STREAM sockets 0 after 2.5 ms
# ->
# -> B: the same cycle, close s2 first and s1 last
# ->   sendmsg ret 1
# ->   after close(s2)                              UNIX-STREAM sockets 2
# ->   close(s1) returned
# ->   read right after the close returned          UNIX-STREAM sockets 2
# ->   polled every 1 ms                            UNIX-STREAM sockets 0 after 2.4 ms
# ->
# -> C: no cycle, a regular file (scan.log) sent over s1; close s1, then s2
# ->   sendmsg ret 1
# ->   after close(s1)                              UNIX-STREAM sockets 2
# ->   after close(s2)                              UNIX-STREAM sockets 0
```

</details>

Script dưới đây chạy chương trình năm lần, so các dòng đếm của lần 2 tới 5 với lần 1, rồi tính độ trễ của dòng A và dòng B từ chính các file output:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# gc_runs.sh: runs gc_cycle five times, checks that every socket count matches
# run 1, and computes the GC delays of rows A and B from the saved outputs.
# Run (next to the built gc_cycle): bash gc_runs.sh
set -u
for i in 1 2 3 4 5; do sudo unshare -n ./gc_cycle > gc$i.txt; done
counts() { grep 'UNIX-STREAM sockets' "$1" | grep -v 'polled every 1 ms'; }
echo "--- count lines compared with run 1 ($(counts gc1.txt | wc -l) lines per run)"
for i in 2 3 4 5; do
    if diff <(counts gc1.txt) <(counts gc$i.txt) > /dev/null; then
        echo "run $i: same"
    else
        echo "run $i: different"
        diff <(counts gc1.txt) <(counts gc$i.txt) | grep '^[<>]'
    fi
done
echo "--- polled lines (row A is the first of a run, row B the second)"
for i in 1 2 3 4 5; do
    grep 'polled every 1 ms' gc$i.txt | awk -v run=$i '{printf "run %d row %s:%s\n", run, NR == 1 ? "A" : "B", $0}'
done
echo "--- delays from the files"
python3 - gc1.txt gc2.txt gc3.txt gc4.txt gc5.txt <<'EOF'
import re, statistics, sys
rows = {"A": [], "B": []}
for name in sys.argv[1:]:
    ms = re.findall(r"polled every 1 ms .* after ([0-9.]+) ms", open(name).read())
    rows["A"].append(float(ms[0]))
    rows["B"].append(float(ms[1]))
for row, v in rows.items():
    print(f"row {row} ms: {v} runs {len(v)} median {statistics.median(v)} min {min(v)} max {max(v)}")
EOF
```

</details>

<details>
<summary>Output</summary>

```bash
sudo mkdir -p /var/log/scand
g++ -std=c++17 -O2 -Wall -Wextra gc_cycle.cpp -o gc_cycle
bash gc_runs.sh
# -> --- count lines compared with run 1 (12 lines per run)
# -> run 2: same
# -> run 3: same
# -> run 4: same
# -> run 5: same
# -> --- polled lines (row A is the first of a run, row B the second)
# -> run 1 row A:  polled every 1 ms                            UNIX-STREAM sockets 0 after 2.3 ms
# -> run 1 row B:  polled every 1 ms                            UNIX-STREAM sockets 0 after 2.3 ms
# -> run 2 row A:  polled every 1 ms                            UNIX-STREAM sockets 0 after 1.1 ms
# -> run 2 row B:  polled every 1 ms                            UNIX-STREAM sockets 0 after 2.3 ms
# -> run 3 row A:  polled every 1 ms                            UNIX-STREAM sockets 0 after 1.4 ms
# -> run 3 row B:  polled every 1 ms                            UNIX-STREAM sockets 0 after 2.6 ms
# -> run 4 row A:  polled every 1 ms                            UNIX-STREAM sockets 0 after 1.3 ms
# -> run 4 row B:  polled every 1 ms                            UNIX-STREAM sockets 0 after 2.3 ms
# -> run 5 row A:  polled every 1 ms                            UNIX-STREAM sockets 0 after 1.4 ms
# -> run 5 row B:  polled every 1 ms                            UNIX-STREAM sockets 0 after 2.6 ms
# -> --- delays from the files
# -> row A ms: [2.3, 1.1, 1.4, 1.3, 1.4] runs 5 median 1.4 min 1.1 max 2.3
# -> row B ms: [2.3, 2.3, 2.6, 2.3, 2.6] runs 5 median 2.3 min 2.3 max 2.6
```

</details>

Năm lần chạy cho cùng 12 số đếm. Độ trễ của dòng A có trung vị 1.4 ms (1.1-2.3 ms), của dòng B là 2.3 ms (2.3-2.6 ms). Lần chạy ở trên cho 2.5 ms và 2.4 ms. Các độ trễ này chỉ cho bậc độ lớn, vài ms, không phải một con số ổn định.

Script dưới đây bật ftrace cho sáu hàm của kernel rồi chạy chương trình thêm một lần, để thấy task nào giải phóng gì và lúc nào:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Traces the Unix GC and socket release functions while gc_cycle runs.
# Run: sudo ./gc_trace.sh
T=/sys/kernel/tracing
echo 0 > $T/tracing_on
echo > $T/trace
echo function > $T/current_tracer
echo 'unix_release_sock unix_gc __unix_gc unix_collect_skb delayed_fput unix_sock_destructor' > $T/set_ftrace_filter
echo 1 > $T/tracing_on
unshare -n ./gc_cycle > /dev/null
echo 0 > $T/tracing_on
grep -E '^ *(gc_cycle|kworker)' $T/trace | awk '{print $1, $4, $5, $6}'
echo nop > $T/current_tracer
echo > $T/set_ftrace_filter
```

</details>

<details>
<summary>Output</summary>

```bash
sudo ./gc_trace.sh
# -> gc_cycle-3241 817.738798: unix_release_sock <-unix_release
# -> gc_cycle-3241 817.738800: unix_gc <-unix_release_sock
# -> kworker/u4:3-159 817.738821: __unix_gc <-process_one_work
# -> gc_cycle-3241 818.346844: unix_release_sock <-unix_release
# -> gc_cycle-3241 818.346846: unix_gc <-unix_release_sock
# -> gc_cycle-3241 818.346879: unix_release_sock <-unix_release
# -> gc_cycle-3241 818.346880: unix_sock_destructor <-__sk_destruct
# -> gc_cycle-3241 818.346882: unix_sock_destructor <-__sk_destruct
# -> gc_cycle-3241 818.346882: unix_gc <-unix_release_sock
# -> kworker/u4:3-159 818.347054: __unix_gc <-process_one_work
# -> kworker/u4:3-159 818.347056: unix_collect_skb <-__unix_gc
# -> kworker/0:1-10 818.348293: delayed_fput <-process_one_work
# -> kworker/0:1-10 818.348297: unix_release_sock <-unix_release
# -> kworker/0:1-10 818.348300: unix_sock_destructor <-__sk_destruct
# -> kworker/0:1-10 818.348308: unix_sock_destructor <-__sk_destruct
# -> gc_cycle-3241 818.349271: unix_release_sock <-unix_release
# -> gc_cycle-3241 818.349272: unix_gc <-unix_release_sock
# -> kworker/u4:3-159 818.349289: __unix_gc <-process_one_work
# -> kworker/u4:3-159 818.349290: unix_collect_skb <-__unix_walk_scc
# -> kworker/0:1-10 818.351296: delayed_fput <-process_one_work
# -> kworker/0:1-10 818.351298: unix_release_sock <-unix_release
# -> kworker/0:1-10 818.351300: unix_sock_destructor <-__sk_destruct
# -> kworker/0:1-10 818.351304: unix_sock_destructor <-__sk_destruct
# -> gc_cycle-3241 818.351598: unix_release_sock <-unix_release
# -> gc_cycle-3241 818.351637: unix_release_sock <-unix_release
# -> gc_cycle-3241 818.351638: unix_sock_destructor <-__sk_destruct
# -> gc_cycle-3241 818.351640: unix_sock_destructor <-__sk_destruct
```

</details>

```bash
python3 -c "
us=lambda x,y: round((y-x)*1e6)
print('A first pass: unix_gc -> __unix_gc', us(817.738800,817.738821), 'us')
print('A throwaway: unix_gc -> __unix_gc', us(818.346882,818.347054), 'us; collect -> delayed_fput', us(818.347056,818.348293), 'us')
print('B: unix_gc -> __unix_gc', us(818.349272,818.349289), 'us; collect -> delayed_fput', us(818.349290,818.351296), 'us')
"
# -> A first pass: unix_gc -> __unix_gc 21 us
# -> A throwaway: unix_gc -> __unix_gc 172 us; collect -> delayed_fput 1237 us
# -> B: unix_gc -> __unix_gc 17 us; collect -> delayed_fput 2006 us
```

<div align="center">

| Dòng | Đầu vào | Số socket sau lần đóng cuối | Thứ giải phóng cặp socket |
|:---|:---|:---|:---|
| A | fd của `s2` gửi qua `s1`; đóng `s1`, chờ 100 ms, đóng `s2` | 2, vẫn 2 sau 500 ms | lần thu gom do đóng một cặp socket khác; về 0 sau vài ms (trung vị 1.4 ms qua năm lần chạy) |
| B | như A, đóng `s2` trước | 2 ngay sau `close(s1)` | lần thu gom do chính `close(s1)` khởi động; về 0 sau vài ms (trung vị 2.3 ms qua năm lần chạy) |
| C | gửi file thường thay cho `s2` | 0 ngay sau `close(s2)` | đếm tham chiếu thường, ngay trong `close()` |

</div>

Đọc trace theo dòng A:

- **`close(s1)` gọi `unix_gc`, và kworker chạy `__unix_gc` 21 µs sau, nhưng không thu gom gì.** Lúc đó `s2` còn mở: file của nó có 2 tham chiếu, fd và skb, khác số cạnh là 1.
- **`close(s2)` không gọi gì.** Nó chỉ hạ tham chiếu của file từ 2 xuống 1, nên `unix_release_sock(s2)` không chạy, và không có lần thu gom nào được đặt. `ss` vẫn thấy `s2` với `Recv-Q 1` và cột `Process` trống: socket không ai giữ nhưng vẫn tồn tại.
- **Đóng một cặp socket khác thì cặp bị kẹt được thu gom.** `__unix_gc` gọi `unix_collect_skb` để lấy skb ra khỏi hàng đợi của `s2`. Giải phóng skb làm mất tham chiếu cuối của file `s2`. Từ kworker, `fput` cuối được hoãn cho `delayed_fput`, đặt lịch sau 1 jiffy ([fs/file_table.c L425-L448](https://github.com/torvalds/linux/blob/v6.8/fs/file_table.c#L425-L448)). Kernel của lab có `CONFIG_HZ=1000` (mục 3.2), nên 1 jiffy là 1 ms. Trong trace, `delayed_fput` chạy 1237 µs sau `unix_collect_skb` ở dòng A, và 2006 µs, khoảng 2 jiffy, ở dòng B. Rồi `unix_release_sock(s2)` chạy, và hai destructor theo sau.

Hệ quả cho chương trình thật: socket bị kẹt trong vòng chỉ được giải phóng ở lần thu gom sau. Lần đó tới khi một Unix socket khác, ở bất kỳ đâu trên máy, được giải phóng lúc còn Unix socket in-flight, hoặc khi tổng số Unix socket in-flight vượt 16000. Bộ đếm `unix_tot_inflight` và việc thu gom là chung cho cả máy. Không có gì bảo đảm lần thu gom tới sớm: ở dòng A, chương trình phải tự đóng một cặp socket khác. Kernel v6.8 gốc dùng bộ thu gom cũ, chạy đồng bộ trong task giải phóng socket ([net/unix/garbage.c L205-L343](https://github.com/torvalds/linux/blob/v6.8/net/unix/garbage.c#L205-L343)), và lab không đo bộ đó.

## 8. Đóng kết nối và bên kia chết

Khi một đầu stream hay seqpacket được giải phóng, `unix_release_sock` báo cho đầu kia ngay trong lời gọi đó ([af_unix.c L638-L650](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L638-L650)). Nó ghi `SHUTDOWN_MASK` vào `sk_shutdown` của đầu kia. Nếu đầu bị giải phóng còn dữ liệu chưa đọc, nó ghi thêm `sk_err = ECONNRESET`. Rồi nó đánh thức đầu kia. Không có FIN hay RST đi trên dây như TCP ([close.md mục 2](../../../../network/socket/close/close.md#2-close-và-dữ-liệu-đang-gửi)), nên cũng không có độ trễ hay mất gói. Mọi kết quả trong mục này suy ra được từ hai trường `sk_shutdown`, `sk_err` và từ thứ tự mà hàm đọc, hàm ghi kiểm chúng. `SOCK_DGRAM` bỏ qua bước báo này.

### 8.1. EOF

Đầu kia thấy EOF khi `struct file` của socket mất tham chiếu cuối, không phải khi một process gọi `close()`. `close()` chỉ bỏ một tham chiếu ([fs/file_table.c L425-L445](https://github.com/torvalds/linux/blob/v6.8/fs/file_table.c#L425-L445)). Chỉ khi tham chiếu về 0, `__fput` mới gọi hàm `release` của file ([L375-L376](https://github.com/torvalds/linux/blob/v6.8/fs/file_table.c#L375-L376)). Với socket, hàm đó là `sock_close`, và nó gọi `release` của họ socket ([net/socket.c L1419-L1423](https://github.com/torvalds/linux/blob/v6.8/net/socket.c#L1419-L1423), [L650-L659](https://github.com/torvalds/linux/blob/v6.8/net/socket.c#L650-L659)). Với `AF_UNIX`, `release` gọi `unix_release_sock` ([af_unix.c L1043-L1055](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1043-L1055)). Mỗi `fork()` thêm một tham chiếu cho mọi fd đang mở.

Chương trình dưới đây cho `scand` `accept()` một UI client, `fork()` một worker thừa hưởng fd của kết nối, rồi đóng bản của chính nó ở thời điểm 0. Client chờ trong `recv()` chặn và báo thời điểm `recv()` trả về. Bốn dòng chỉ đổi việc worker làm với bản fd nó thừa hưởng:

<details>
<summary>Code</summary>

```cpp
// EOF on a Unix stream socket arrives only when the last holder of the peer
// socket lets it go: scand hands the accepted socket to a worker child, closes
// its own copy at t=0, and a UI client times its blocking recv() until it returns 0.
// Build and run (needs /run/scand owned by the caller):
//   g++ -std=c++17 -O2 -Wall -Wextra eof_holders.cpp -o eof_holders
//   sudo install -d -o lab -g lab /run/scand && ./eof_holders
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static const char *control_path = "/run/scand/control.sock";
static const int runs = 5;

enum class worker_mode { keep_then_exit, exec_inherit, exec_cloexec, sigkill };

struct row {
    worker_mode mode;
    const char *what;
};

struct client_result {
    double t_ms;
    long ret;
    int err;
};

static double now_ms()
{
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void sleep_until(double t_ms)
{
    double left = t_ms - now_ms();
    if (left > 0)
        usleep(static_cast<useconds_t>(left * 1000));
}

static void die(const char *what)
{
    perror(what);
    exit(1);
}

static sockaddr_un control_addr()
{
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    strcpy(a.sun_path, control_path);
    return a;
}

// "comm sleep, fd 4 -> socket:[23456]" for every socket fd of pid
static std::string socket_fds(pid_t pid)
{
    std::string out = "comm ";
    char path[64];
    snprintf(path, sizeof path, "/proc/%d/comm", pid);
    if (FILE *f = fopen(path, "r")) {
        char comm[32] = "";
        if (fgets(comm, sizeof comm, f))
            comm[strcspn(comm, "\n")] = 0;
        fclose(f);
        out += comm;
    }
    snprintf(path, sizeof path, "/proc/%d/fd", pid);
    DIR *d = opendir(path);
    if (!d)
        return out + ", gone";
    std::vector<int> fds;
    while (dirent *e = readdir(d))
        if (e->d_name[0] != '.')
            fds.push_back(atoi(e->d_name));
    closedir(d);
    std::sort(fds.begin(), fds.end());
    int found = 0;
    for (int fd : fds) {
        char link[128], target[128];
        snprintf(link, sizeof link, "/proc/%d/fd/%d", pid, fd);
        ssize_t n = readlink(link, target, sizeof target - 1);
        if (n <= 0)
            continue;
        target[n] = 0;
        if (strncmp(target, "socket:", 7) == 0) {
            out += ", fd " + std::to_string(fd) + " -> " + target;
            found++;
        }
    }
    return found ? out : out + ", no socket fd";
}

// the ss -xp line of one socket inode, as "ino X peer Y holders pid/comm:fd ..."
static std::string ss_line(unsigned long ino)
{
    FILE *p = popen("ss -xpH", "r");
    char line[1024];
    std::string out = "not found";
    while (p && fgets(line, sizeof line, p)) {
        // u_str ESTAB 0 0 <local> <ino> <peer> <peer_ino> users:(("comm",pid=P,fd=F),...)
        char local[256], peer[64], users[512] = "";
        unsigned long l_ino, p_ino;
        if (sscanf(line, "%*s %*s %*s %*s %255s %lu %63s %lu %511s", local, &l_ino, peer,
                   &p_ino, users) < 4 || l_ino != ino)
            continue;
        out = std::string(local) + " ino " + std::to_string(l_ino) + " peer " +
              std::to_string(p_ino) + " holders";
        for (char *u = strstr(users, "(\""); u; u = strstr(u + 2, "(\"")) {
            char comm[64];
            int pid, fd;
            if (sscanf(u, "(\"%63[^\"]\",pid=%d,fd=%d", comm, &pid, &fd) != 3)
                break;
            out += " " + std::to_string(pid) + "/" + comm + ":" + std::to_string(fd);
        }
    }
    if (p)
        pclose(p);
    return out;
}

static double run_once(const row &r, bool verbose)
{
    unlink(control_path);
    int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
    sockaddr_un a = control_addr();
    if (bind(lfd, (sockaddr *)&a, sizeof a) || listen(lfd, 8))
        die("bind/listen");

    int res[2];
    if (pipe2(res, O_CLOEXEC))
        die("pipe2");
    pid_t client = fork();
    if (client == 0) {  // UI client
        close(lfd);
        close(res[0]);
        int c = socket(AF_UNIX, SOCK_STREAM, 0);
        if (connect(c, (sockaddr *)&a, sizeof a))
            die("connect");
        char buf[64];
        ssize_t n = recv(c, buf, sizeof buf, 0);
        client_result cr{now_ms(), static_cast<long>(n), n < 0 ? errno : 0};
        if (write(res[1], &cr, sizeof cr) != sizeof cr)
            _exit(1);
        _exit(0);
    }
    close(res[1]);

    int flags = r.mode == worker_mode::exec_cloexec ? SOCK_CLOEXEC : 0;
    int conn = accept4(lfd, nullptr, nullptr, flags);
    if (conn < 0)
        die("accept4");
    struct stat st;
    fstat(conn, &st);

    int go[2];
    if (pipe2(go, O_CLOEXEC))
        die("pipe2");
    pid_t worker = fork();
    if (worker == 0) {  // scand worker, inherits conn
        close(lfd);
        close(go[1]);
        close(res[0]);
        char c;
        if (read(go[0], &c, 1) != 1)
            _exit(1);
        switch (r.mode) {
        case worker_mode::keep_then_exit:
            usleep(1000 * 1000);
            _exit(0);
        case worker_mode::exec_inherit:
        case worker_mode::exec_cloexec:
            execl("/bin/sleep", "sleep", "1", (char *)nullptr);
            _exit(127);
        case worker_mode::sigkill:
            for (;;)
                pause();
        }
    }
    close(go[0]);
    close(lfd);

    if (verbose) {
        printf("  t=0    scand  pid %d %s (closed now)\n", getpid(),
               socket_fds(getpid()).c_str());
        printf("  t=0    worker pid %d %s\n", worker, socket_fds(worker).c_str());
        printf("  ss -xp %s\n", ss_line(st.st_ino).c_str());
    }

    double t0 = now_ms();
    close(conn);
    if (write(go[1], "g", 1) != 1)
        die("write go");
    close(go[1]);

    sleep_until(t0 + 100);
    if (verbose)
        printf("  t=100  worker pid %d %s\n", worker, socket_fds(worker).c_str());
    if (r.mode == worker_mode::sigkill) {
        sleep_until(t0 + 300);
        kill(worker, SIGKILL);
    }

    client_result cr{};
    if (read(res[0], &cr, sizeof cr) != sizeof cr)
        die("read result");
    close(res[0]);
    int ws = 0;
    waitpid(worker, &ws, 0);
    waitpid(client, nullptr, 0);
    if (verbose) {
        if (WIFSIGNALED(ws))
            printf("  worker killed by signal %d\n", WTERMSIG(ws));
        else
            printf("  worker exited %d\n", WEXITSTATUS(ws));
        printf("  client recv() -> %ld%s\n", cr.ret, cr.ret == 0 ? " (EOF)" : "");
    }
    unlink(control_path);
    return cr.t_ms - t0;
}

int main()
{
    setvbuf(stdout, nullptr, _IOLBF, 0);
    const row rows[] = {
        {worker_mode::keep_then_exit, "worker keeps the fd, exits after 1 s"},
        {worker_mode::exec_inherit, "worker execs sleep 1, fd without FD_CLOEXEC"},
        {worker_mode::exec_cloexec, "worker execs sleep 1, fd with FD_CLOEXEC"},
        {worker_mode::sigkill, "worker keeps the fd, SIGKILL at 300 ms"},
    };
    printf("scand at %s, SOCK_STREAM; t=0 is scand's close() of its copy\n", control_path);
    int i = 1;
    for (const row &r : rows) {
        printf("row %d: %s\n", i++, r.what);
        std::vector<double> t;
        for (int k = 0; k < runs; k++)
            t.push_back(run_once(r, k == 0));
        printf("  EOF at ms:");
        for (double v : t)
            printf(" %.1f", v);
        std::sort(t.begin(), t.end());
        printf("  (runs %d, median %.1f, min %.1f, max %.1f)\n", runs, t[runs / 2], t[0],
               t[runs - 1]);
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra eof_holders.cpp -o eof_holders
sudo install -d -o lab -g lab /run/scand && ./eof_holders
# -> scand at /run/scand/control.sock, SOCK_STREAM; t=0 is scand's close() of its copy
# -> row 1: worker keeps the fd, exits after 1 s
# ->   t=0    scand  pid 1556 comm eof_holders, fd 5 -> socket:[10088] (closed now)
# ->   t=0    worker pid 1565 comm eof_holders, fd 5 -> socket:[10088]
# ->   ss -xp /run/scand/control.sock ino 10088 peer 10948 holders 1567/ss:5 1566/sh:5 1565/eof_holders:5 1556/eof_holders:5
# ->   t=100  worker pid 1565 comm eof_holders, fd 5 -> socket:[10088]
# ->   worker exited 0
# ->   client recv() -> 0 (EOF)
# ->   EOF at ms: 1000.6 1000.4 1000.9 1000.4 1000.5  (runs 5, median 1000.5, min 1000.4, max 1000.9)
# -> row 2: worker execs sleep 1, fd without FD_CLOEXEC
# ->   t=0    scand  pid 1556 comm eof_holders, fd 5 -> socket:[10184] (closed now)
# ->   t=0    worker pid 1577 comm eof_holders, fd 5 -> socket:[10184]
# ->   ss -xp /run/scand/control.sock ino 10184 peer 10185 holders 1579/ss:5 1578/sh:5 1577/eof_holders:5 1556/eof_holders:5
# ->   t=100  worker pid 1577 comm sleep, fd 5 -> socket:[10184]
# ->   worker exited 0
# ->   client recv() -> 0 (EOF)
# ->   EOF at ms: 1001.4 1001.6 1001.9 1001.5 1002.6  (runs 5, median 1001.6, min 1001.4, max 1002.6)
# -> row 3: worker execs sleep 1, fd with FD_CLOEXEC
# ->   t=0    scand  pid 1556 comm eof_holders, fd 5 -> socket:[10208] (closed now)
# ->   t=0    worker pid 1589 comm eof_holders, fd 5 -> socket:[10208]
# ->   ss -xp /run/scand/control.sock ino 10208 peer 10209 holders 1589/eof_holders:5 1556/eof_holders:5
# ->   t=100  worker pid 1589 comm sleep, no socket fd
# ->   worker exited 0
# ->   client recv() -> 0 (EOF)
# ->   EOF at ms: 0.4 0.4 0.6 0.4 0.4  (runs 5, median 0.4, min 0.4, max 0.6)
# -> row 4: worker keeps the fd, SIGKILL at 300 ms
# ->   t=0    scand  pid 1556 comm eof_holders, fd 5 -> socket:[11283] (closed now)
# ->   t=0    worker pid 1601 comm eof_holders, fd 5 -> socket:[11283]
# ->   ss -xp /run/scand/control.sock ino 11283 peer 11018 holders 1603/ss:5 1602/sh:5 1601/eof_holders:5 1556/eof_holders:5
# ->   t=100  worker pid 1601 comm eof_holders, fd 5 -> socket:[11283]
# ->   worker killed by signal 9
# ->   client recv() -> 0 (EOF)
# ->   EOF at ms: 300.5 300.8 300.9 300.7 300.5  (runs 5, median 300.7, min 300.5, max 300.9)
```

</details>

<div align="center">

| Dòng | Worker làm gì với fd | EOF tới sau (ms, 5 lần) | Tham chiếu cuối mất khi |
|:---|:---|:---|:---|
| 1 | giữ fd, thoát sau 1 s | 1000.5 (1000.4-1000.9) | worker thoát |
| 2 | `exec` `sleep 1`, fd không có `FD_CLOEXEC` | 1001.6 (1001.4-1002.6) | `sleep` thoát |
| 3 | `exec` `sleep 1`, fd mở bằng `accept4(..., SOCK_CLOEXEC)` | 0.4 (0.4-0.6) | `exec` đóng fd |
| 4 | giữ fd, bị `SIGKILL` ở 300 ms | 300.7 (300.5-300.9) | kernel đóng fd khi process chết |

</div>

Các dòng `t=0` và dòng `ss` được in ngay trước `close()` của `scand`, nên `scand` (pid 1556) còn nằm trong danh sách người giữ socket. Ba điều rút ra từ bảng:

- **Một chương trình không biết gì về socket vẫn giữ kết nối sống.** Ở dòng 2, `sleep` có fd 5 trỏ tới socket vì `exec` chỉ đóng fd có cờ close-on-exec ([fs/file.c L822-L850](https://github.com/torvalds/linux/blob/v6.8/fs/file.c#L822-L850)). Client chờ thêm một giây mà không có lý do. Dòng 3 dùng `SOCK_CLOEXEC`, và EOF tới ngay khi worker `exec`.
- **Process chết thì EOF vẫn tới.** `SIGKILL` không cho process làm gì, nhưng `do_exit` vẫn gọi `exit_files` ([kernel/exit.c L866](https://github.com/torvalds/linux/blob/v6.8/kernel/exit.c#L866)), và hàm này đóng mọi fd như một lần thoát bình thường ([fs/file.c L412-L466](https://github.com/torvalds/linux/blob/v6.8/fs/file.c#L412-L466)). Client không phân biệt được bên kia thoát, `exec` hay bị giết: cả bốn dòng đều trả 0.
- **Công cụ đo cũng giữ socket.** Dòng `ss -xp` ở dòng 1, 2, 4 liệt kê `sh` và `ss` trong số process giữ socket. Chương trình gọi `ss` qua `popen()`, và fd của kết nối không có close-on-exec nên đi theo vào `sh` rồi `ss`. Mọi `system()` hay `popen()` trong một server không dùng close-on-exec kéo dài mọi kết nối đang mở thêm thời gian sống của process con.

Đầu kia đọc gì sau EOF tùy vào hai điều: đầu chết có còn dữ liệu nó chưa đọc không, và kiểu socket. Chương trình dưới đây cho worker của `scand` gửi hai câu trả lời 7 byte rồi kết thúc. Client đọc từng câu sau khi worker đã chết, và in `poll()` trước mỗi lần đọc:

<details>
<summary>Code</summary>

```cpp
// What the surviving end reads after scand wrote two replies and went away:
// queued data, a pending ECONNRESET and EOF, in the order recv() returns them,
// with the poll() revents seen before each recv().
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra read_after_close.cpp -o read_after_close
//   ./read_after_close
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

enum class death { close_after_read, close_unread, sigkill_unread };

static const char *errno_name(int e)
{
    switch (e) {
    case ECONNRESET: return "ECONNRESET";
    case EAGAIN: return "EAGAIN";
    default: return strerror(e);
    }
}

static std::string revents(int fd)
{
    pollfd p{fd, POLLIN | POLLOUT | POLLRDHUP, 0};
    poll(&p, 1, 0);
    std::string s;
    const struct { short bit; const char *name; } bits[] = {
        {POLLIN, "IN"}, {POLLOUT, "OUT"}, {POLLERR, "ERR"}, {POLLHUP, "HUP"}, {POLLRDHUP, "RDHUP"}};
    for (auto b : bits)
        if (p.revents & b.bit)
            s += std::string(s.empty() ? "" : "|") + b.name;
    return s.empty() ? "0" : s;
}

static void run_row(int type, death how)
{
    int sv[2], ready[2];
    socketpair(AF_UNIX, type, 0, sv);
    if (pipe(ready))
        return;
    int client = sv[0];
    send(client, "scan /data", 10, 0);  // the UI client's request
    pid_t worker = fork();
    if (worker == 0) {  // scand worker
        close(sv[0]);
        close(ready[0]);
        char buf[64];
        if (how == death::close_after_read)
            recv(sv[1], buf, sizeof buf, 0);
        send(sv[1], "reply-1", 7, 0);
        send(sv[1], "reply-2", 7, 0);
        if (how == death::sigkill_unread) {
            if (write(ready[1], "r", 1) != 1)
                _exit(1);
            for (;;)
                pause();
        }
        close(sv[1]);
        _exit(0);
    }
    close(sv[1]);
    close(ready[1]);
    if (how == death::sigkill_unread) {
        char c;
        if (read(ready[0], &c, 1) == 1)
            kill(worker, SIGKILL);
    }
    close(ready[0]);
    int ws;
    waitpid(worker, &ws, 0);
    if (WIFSIGNALED(ws))
        printf("    worker killed by signal %d\n", WTERMSIG(ws));
    else
        printf("    worker exited %d\n", WEXITSTATUS(ws));

    timeval tv{2, 0};  // safety net only: no recv() below should block
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    for (int i = 0; i < 5; i++) {
        std::string ev = revents(client);
        char buf[7];
        ssize_t r = recv(client, buf, sizeof buf, 0);
        int err = errno;
        if (r > 0)
            printf("    poll %-20s recv(7) -> %zd \"%.*s\"\n", ev.c_str(), r, (int)r, buf);
        else if (r == 0)
            printf("    poll %-20s recv(7) -> 0 (EOF)\n", ev.c_str());
        else
            printf("    poll %-20s recv(7) -> -1 %s\n", ev.c_str(), errno_name(err));
        if (r == 0 || (r < 0 && err != ECONNRESET))
            break;
    }
    close(client);
}

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    const struct { int type; death how; const char *what; } rows[] = {
        {SOCK_STREAM, death::close_after_read, "stream, worker read the request, close()"},
        {SOCK_STREAM, death::close_unread, "stream, request left unread, close()"},
        {SOCK_STREAM, death::sigkill_unread, "stream, request left unread, SIGKILL"},
        {SOCK_SEQPACKET, death::close_unread, "seqpacket, request left unread, close()"},
        {SOCK_SEQPACKET, death::close_after_read, "seqpacket, worker read the request, close()"},
    };
    printf("socketpair(); client sends \"scan /data\" (10 B), worker sends \"reply-1\", \"reply-2\"\n");
    int i = 1;
    for (auto &r : rows) {
        printf("row %d: %s\n", i++, r.what);
        run_row(r.type, r.how);
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra read_after_close.cpp -o read_after_close
./read_after_close
# -> socketpair(); client sends "scan /data" (10 B), worker sends "reply-1", "reply-2"
# -> row 1: stream, worker read the request, close()
# ->     worker exited 0
# ->     poll IN|OUT|HUP|RDHUP     recv(7) -> 7 "reply-1"
# ->     poll IN|OUT|HUP|RDHUP     recv(7) -> 7 "reply-2"
# ->     poll IN|OUT|HUP|RDHUP     recv(7) -> 0 (EOF)
# -> row 2: stream, request left unread, close()
# ->     worker exited 0
# ->     poll IN|OUT|ERR|HUP|RDHUP recv(7) -> 7 "reply-1"
# ->     poll IN|OUT|ERR|HUP|RDHUP recv(7) -> 7 "reply-2"
# ->     poll IN|OUT|ERR|HUP|RDHUP recv(7) -> -1 ECONNRESET
# ->     poll IN|OUT|HUP|RDHUP     recv(7) -> 0 (EOF)
# -> row 3: stream, request left unread, SIGKILL
# ->     worker killed by signal 9
# ->     poll IN|OUT|ERR|HUP|RDHUP recv(7) -> 7 "reply-1"
# ->     poll IN|OUT|ERR|HUP|RDHUP recv(7) -> 7 "reply-2"
# ->     poll IN|OUT|ERR|HUP|RDHUP recv(7) -> -1 ECONNRESET
# ->     poll IN|OUT|HUP|RDHUP     recv(7) -> 0 (EOF)
# -> row 4: seqpacket, request left unread, close()
# ->     worker exited 0
# ->     poll IN|OUT|ERR|HUP|RDHUP recv(7) -> -1 ECONNRESET
# ->     poll IN|OUT|HUP|RDHUP     recv(7) -> 7 "reply-1"
# ->     poll IN|OUT|HUP|RDHUP     recv(7) -> 7 "reply-2"
# ->     poll IN|OUT|HUP|RDHUP     recv(7) -> 0 (EOF)
# -> row 5: seqpacket, worker read the request, close()
# ->     worker exited 0
# ->     poll IN|OUT|HUP|RDHUP     recv(7) -> 7 "reply-1"
# ->     poll IN|OUT|HUP|RDHUP     recv(7) -> 7 "reply-2"
# ->     poll IN|OUT|HUP|RDHUP     recv(7) -> 0 (EOF)
```

</details>

<div align="center">

| Dòng | Kiểu | Worker đã đọc yêu cầu của client | Worker kết thúc bằng | Chuỗi `recv()` trả |
|:---|:---|:---:|:---|:---|
| 1 | stream | có | `close()` | 7, 7, 0 |
| 2 | stream | không | `close()` | 7, 7, `ECONNRESET`, 0 |
| 3 | stream | không | `SIGKILL` | 7, 7, `ECONNRESET`, 0 |
| 4 | seqpacket | không | `close()` | `ECONNRESET`, 7, 7, 0 |
| 5 | seqpacket | có | `close()` | 7, 7, 0 |

</div>

- **`ECONNRESET` báo rằng bên kia chết khi hàng đợi nhận của chính nó còn dữ liệu nó chưa đọc, không báo rằng bên kia bị giết.** Dòng 2 và 3 giống hệt nhau. Kernel quyết định theo hàng đợi lúc giải phóng ([L643-L644](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L643-L644)). Lỗi chỉ được báo một lần: `sock_error` đọc rồi xóa `sk_err` ([include/net/sock.h L2470-L2482](https://github.com/torvalds/linux/blob/v6.8/include/net/sock.h#L2470-L2482)).
- **Stream trả dữ liệu trước, lỗi sau.** `unix_stream_read_generic` chỉ gọi `sock_error` khi hàng đợi đã rỗng ([L2693-L2705](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2693-L2705)).
- **Seqpacket trả lỗi trước dữ liệu.** Mỗi record đi qua `__skb_try_recv_datagram`, và lệnh đầu tiên của hàm này là `sock_error` ([net/core/datagram.c L241-L254](https://github.com/torvalds/linux/blob/v6.8/net/core/datagram.c#L241-L254)). Ở dòng 4, lỗi vượt lên trước hai record đã nằm sẵn trong hàng đợi. Code coi `ECONNRESET` là "kết nối hỏng, đóng ngay" sẽ vứt bỏ hai câu trả lời vẫn đọc được. Trên seqpacket, nhận `ECONNRESET` thì đọc tiếp tới khi nhận 0.

### 8.2. Ghi sau khi bên kia đóng

Chương trình dưới đây đóng đầu `scand` của một kết nối rồi cho client ghi, với từng kiểu socket. Nó in errno của lần ghi thứ nhất và thứ hai, và đếm `SIGPIPE` bằng một handler, trừ dòng 3 để signal ở hành động mặc định:

<details>
<summary>Code</summary>

```cpp
// What a writer gets when the other end of a Unix socket is already gone:
// the errno of each send()/write(), whether SIGPIPE was raised, and for a
// connected datagram socket what happens to replies still in its own queue.
// Build and run (needs /run/scand owned by the caller):
//   g++ -std=c++17 -O2 -Wall -Wextra write_after_close.cpp -o write_after_close
//   sudo install -d -o lab -g lab /run/scand && ./write_after_close
#include <linux/sockios.h>
#include <poll.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static const char *notify_path = "/run/scand/notify.sock";
static volatile sig_atomic_t sigpipe_count = 0;

static const char *errno_name(int e)
{
    switch (e) {
    case EPIPE: return "EPIPE";
    case ECONNRESET: return "ECONNRESET";
    case ECONNREFUSED: return "ECONNREFUSED";
    case ENOTCONN: return "ENOTCONN";
    case EAGAIN: return "EAGAIN";
    default: return strerror(e);
    }
}

static std::string revents(int fd)
{
    pollfd p{fd, POLLIN | POLLOUT | POLLRDHUP, 0};
    poll(&p, 1, 0);
    std::string s;
    const struct { short bit; const char *name; } bits[] = {
        {POLLIN, "IN"}, {POLLOUT, "OUT"}, {POLLERR, "ERR"}, {POLLHUP, "HUP"}, {POLLRDHUP, "RDHUP"}};
    for (auto b : bits)
        if (p.revents & b.bit)
            s += std::string(s.empty() ? "" : "|") + b.name;
    return s.empty() ? "0" : s;
}

// one line per call: what was called, its result, SIGPIPE count so far
static void report(const char *call, ssize_t r, int err)
{
    char res[64];
    if (r < 0)
        snprintf(res, sizeof res, "-1 %s", errno_name(err));
    else
        snprintf(res, sizeof res, "%zd", r);
    printf("    %-26s -> %-16s SIGPIPE %d\n", call, res, static_cast<int>(sigpipe_count));
}

static void do_send(int fd, int flags, const char *label)
{
    ssize_t r = send(fd, "status", 6, flags);
    report(label, r, errno);
}

static void do_recv(int fd)
{
    char buf[64];
    ssize_t r = recv(fd, buf, sizeof buf, MSG_DONTWAIT);
    int err = errno;
    if (r > 0) {
        char call[48];
        snprintf(call, sizeof call, "recv() \"%.*s\"", static_cast<int>(r), buf);
        report(call, r, 0);
    } else {
        report("recv()", r, err);
    }
}

static int inq(int fd)
{
    int n = -1;
    ioctl(fd, SIOCINQ, &n);
    return n;
}

static void on_sigpipe(int) { sigpipe_count = sigpipe_count + 1; }

static void count_sigpipe()
{
    struct sigaction sa{};
    sa.sa_handler = on_sigpipe;
    sigaction(SIGPIPE, &sa, nullptr);
}

// stream/seqpacket rows: scand end closes, optionally with one unread request
static void pair_row(int type, bool unread, int row)
{
    int sv[2];
    socketpair(AF_UNIX, type, 0, sv);
    int client = sv[0], scand = sv[1];
    if (unread)
        send(client, "req-1", 5, 0);
    close(scand);
    printf("    poll                       -> %s\n", revents(client).c_str());
    switch (row) {
    case 1: do_send(client, 0, "send(flags 0)"); break;
    case 2: do_send(client, MSG_NOSIGNAL, "send(MSG_NOSIGNAL)"); break;
    case 3: {
        printf("    write() next, SIGPIPE left at SIG_DFL\n");
        ssize_t r = write(client, "status", 6);
        report("write()", r, errno);
        break;
    }
    case 4: do_send(client, 0, "send(flags 0)"); break;
    case 5:
        do_send(client, 0, "send(flags 0)");
        do_send(client, 0, "send(flags 0) again");
        break;
    case 6:
        do_send(client, 0, "send(flags 0)");
        do_recv(client);
        do_recv(client);
        break;
    }
}

static sockaddr_un addr_of(const char *path, socklen_t *len)
{
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path[0] == '@') {  // abstract name
        memcpy(a.sun_path + 1, path + 1, strlen(path) - 1);
        *len = offsetof(sockaddr_un, sun_path) + strlen(path);
    } else {
        strcpy(a.sun_path, path);
        *len = sizeof a;
    }
    return a;
}

// datagram rows: client connect()ed to notify.sock, scand closes that socket
static void dgram_row(int row)
{
    unlink(notify_path);
    socklen_t len;
    int scand = socket(AF_UNIX, SOCK_DGRAM, 0);
    sockaddr_un sa = addr_of(notify_path, &len);
    bind(scand, (sockaddr *)&sa, len);
    int client = socket(AF_UNIX, SOCK_DGRAM, 0);
    socklen_t clen;
    sockaddr_un ca = addr_of("@ui.replies", &clen);
    bind(client, (sockaddr *)&ca, clen);
    connect(client, (sockaddr *)&sa, len);
    if (row == 8 || row == 9) {
        sendto(scand, "reply-1", 7, 0, (sockaddr *)&ca, clen);
        sendto(scand, "reply-2", 7, 0, (sockaddr *)&ca, clen);
    }
    close(scand);
    unlink(notify_path);
    printf("    poll                       -> %s\n", revents(client).c_str());
    switch (row) {
    case 7:
        do_send(client, 0, "send(flags 0)");
        do_send(client, 0, "send(flags 0) again");
        break;
    case 8:  // row 8a
        printf("    SIOCINQ                    -> %d\n", inq(client));
        do_recv(client);
        do_recv(client);
        do_recv(client);
        break;
    case 9:  // row 8b
        printf("    SIOCINQ                    -> %d\n", inq(client));
        do_send(client, 0, "send(flags 0)");
        printf("    SIOCINQ                    -> %d\n", inq(client));
        do_recv(client);
        break;
    }
}

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    const struct { const char *label; int type; bool unread; const char *what; } rows[] = {
        {}, // index 0 unused, rows start at 1
        {"1", SOCK_STREAM, false, "stream, scand closed, its queue empty"},
        {"2", SOCK_STREAM, false, "stream, same, MSG_NOSIGNAL"},
        {"3", SOCK_STREAM, false, "stream, same, write()"},
        {"4", SOCK_SEQPACKET, false, "seqpacket, scand closed, its queue empty"},
        {"5", SOCK_SEQPACKET, true, "seqpacket, scand closed with 1 unread request"},
        {"6", SOCK_STREAM, true, "stream, scand closed with 1 unread request"},
        {"7", SOCK_DGRAM, false, "dgram connected to notify.sock, scand closed it"},
        {"8a", SOCK_DGRAM, false, "dgram, 2 unread replies queued, recv() first"},
        {"8b", SOCK_DGRAM, false, "dgram, 2 unread replies queued, send() first"},
    };
    printf("stream/seqpacket rows: socketpair(), scand end closed by close()\n");
    printf("dgram rows: client bound to @ui.replies, connect()ed to %s\n", notify_path);
    for (int row = 1; row <= 9; row++) {
        printf("row %s: %s\n", rows[row].label, rows[row].what);
        pid_t pid = fork();
        if (pid == 0) {
            if (row != 3)
                count_sigpipe();
            if (rows[row].type == SOCK_DGRAM)
                dgram_row(row);
            else
                pair_row(rows[row].type, rows[row].unread, row);
            _exit(0);
        }
        int ws;
        waitpid(pid, &ws, 0);
        if (WIFSIGNALED(ws))
            printf("    writer killed by signal %d (%s)\n", WTERMSIG(ws), sigabbrev_np(WTERMSIG(ws)));
        else
            printf("    writer exited %d\n", WEXITSTATUS(ws));
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra write_after_close.cpp -o write_after_close
sudo install -d -o lab -g lab /run/scand && ./write_after_close
# -> stream/seqpacket rows: socketpair(), scand end closed by close()
# -> dgram rows: client bound to @ui.replies, connect()ed to /run/scand/notify.sock
# -> row 1: stream, scand closed, its queue empty
# ->     poll                       -> IN|OUT|HUP|RDHUP
# ->     send(flags 0)              -> -1 EPIPE         SIGPIPE 1
# ->     writer exited 0
# -> row 2: stream, same, MSG_NOSIGNAL
# ->     poll                       -> IN|OUT|HUP|RDHUP
# ->     send(MSG_NOSIGNAL)         -> -1 EPIPE         SIGPIPE 0
# ->     writer exited 0
# -> row 3: stream, same, write()
# ->     poll                       -> IN|OUT|HUP|RDHUP
# ->     write() next, SIGPIPE left at SIG_DFL
# ->     writer killed by signal 13 (PIPE)
# -> row 4: seqpacket, scand closed, its queue empty
# ->     poll                       -> IN|OUT|HUP|RDHUP
# ->     send(flags 0)              -> -1 EPIPE         SIGPIPE 0
# ->     writer exited 0
# -> row 5: seqpacket, scand closed with 1 unread request
# ->     poll                       -> IN|OUT|ERR|HUP|RDHUP
# ->     send(flags 0)              -> -1 ECONNRESET    SIGPIPE 0
# ->     send(flags 0) again        -> -1 EPIPE         SIGPIPE 0
# ->     writer exited 0
# -> row 6: stream, scand closed with 1 unread request
# ->     poll                       -> IN|OUT|ERR|HUP|RDHUP
# ->     send(flags 0)              -> -1 EPIPE         SIGPIPE 1
# ->     recv()                     -> -1 ECONNRESET    SIGPIPE 1
# ->     recv()                     -> 0                SIGPIPE 1
# ->     writer exited 0
# -> row 7: dgram connected to notify.sock, scand closed it
# ->     poll                       -> OUT
# ->     send(flags 0)              -> -1 ECONNREFUSED  SIGPIPE 0
# ->     send(flags 0) again        -> -1 ENOTCONN      SIGPIPE 0
# ->     writer exited 0
# -> row 8a: dgram, 2 unread replies queued, recv() first
# ->     poll                       -> IN|OUT
# ->     SIOCINQ                    -> 7
# ->     recv() "reply-1"           -> 7                SIGPIPE 0
# ->     recv() "reply-2"           -> 7                SIGPIPE 0
# ->     recv()                     -> -1 EAGAIN        SIGPIPE 0
# ->     writer exited 0
# -> row 8b: dgram, 2 unread replies queued, send() first
# ->     poll                       -> IN|OUT
# ->     SIOCINQ                    -> 7
# ->     send(flags 0)              -> -1 ECONNREFUSED  SIGPIPE 0
# ->     SIOCINQ                    -> 0
# ->     recv()                     -> -1 EAGAIN        SIGPIPE 0
# ->     writer exited 0
```

</details>

<div align="center">

| Dòng | Kiểu và đầu vào | Lần ghi 1 | Lần ghi 2 | `SIGPIPE` |
|:---|:---|:---|:---|:---:|
| 1 | stream, `send(fd, buf, n, 0)` | `EPIPE` | | 1 |
| 2 | stream, `MSG_NOSIGNAL` | `EPIPE` | | 0 |
| 3 | stream, `write()`, `SIGPIPE` mặc định | process bị giết, signal 13 | | |
| 4 | seqpacket | `EPIPE` | | 0 |
| 5 | seqpacket, `scand` còn 1 yêu cầu chưa đọc | `ECONNRESET` | `EPIPE` | 0 |
| 6 | stream, `scand` còn 1 yêu cầu chưa đọc | `EPIPE`; `recv()` sau đó trả `ECONNRESET` | | 1 |
| 7 | datagram đã `connect()` | `ECONNREFUSED` | `ENOTCONN` | 0 |
| 8a | datagram, 2 câu trả lời chưa đọc, `recv()` trước | đọc được cả hai, rồi `EAGAIN` | | 0 |
| 8b | datagram, 2 câu trả lời chưa đọc, `send()` trước | `ECONNREFUSED`, hai câu trả lời bị xóa | | 0 |

</div>

Lần ghi đầu tiên đã thất bại. Không có giai đoạn "lần ghi đầu thành công, lần sau mới lỗi" như TCP, vì socket của client đã được ghi `SHUTDOWN_MASK` ngay khi `scand` đóng. Các dòng còn lại có bốn quy tắc:

- **Chỉ stream gửi `SIGPIPE`.** `send_sig(SIGPIPE, ...)` chỉ có một chỗ trong `af_unix.c`, ở `unix_stream_sendmsg` ([L2298-L2301](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2298-L2301)). `write()` không truyền được `MSG_NOSIGNAL` ([net/socket.c L1143-L1163](https://github.com/torvalds/linux/blob/v6.8/net/socket.c#L1143-L1163)), nên dòng 3 bị giết. Ghi vào Unix stream bằng `write()` thì phải bỏ qua `SIGPIPE` cho cả process, hay dùng `send()` với `MSG_NOSIGNAL`.
- **Trên stream, `send()` không tiêu thụ `ECONNRESET`.** Dòng 6: `unix_stream_sendmsg` thấy `SEND_SHUTDOWN` của chính nó và nhảy tới `pipe_err` trước mọi phép kiểm khác ([L2212-L2213](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2212-L2213)). Lỗi vẫn chờ, và `recv()` sau đó nhận nó.
- **Trên seqpacket, `send()` tiêu thụ `ECONNRESET`.** Dòng 5: `unix_seqpacket_sendmsg` gọi `sock_error` đầu tiên ([L2313-L2315](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2313-L2315)). `EPIPE` ở lần sau đến từ `sock_alloc_send_pskb`, vì `SEND_SHUTDOWN` của chính client ([net/core/sock.c L2767-L2769](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L2767-L2769)).
- **Datagram chỉ biết server chết khi gửi, và chỉ một lần.** `scand` chưa `connect()` tới ai, nên khi nó đóng, không ai được báo. Lần gửi đầu của client tới nhánh `SOCK_DEAD` của `unix_dgram_sendmsg`, nhận `ECONNREFUSED`, và mất peer ([L2025-L2034](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2025-L2034)). Lần sau nhận `ENOTCONN`. Nhánh đó còn gọi `unix_dgram_disconnected`, hàm xóa sạch hàng đợi nhận của chính client ([L560-L576](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L560-L576)). Ở dòng 8b, hai câu trả lời `scand` gửi trước khi chết bị xóa mà không ai đọc.

Các `EPIPE` ở trên, của stream (dòng 1, 2, 6) và của seqpacket (dòng 4 và lần ghi 2 của dòng 5), đến từ hai chỗ khác nhau trong kernel, và errno không cho biết chỗ nào. Chương trình dưới đây chạy lại các dòng 4 tới 7 dưới tracer `function_graph` của ftrace, với giá trị trả về của từng hàm. Script giới hạn trace vào các hàm `sendmsg` của `AF_UNIX` và hai tầng gọi bên dưới (`max_graph_depth` 3, tính cả hàm gốc):

<details>
<summary>Code</summary>

```cpp
// Which kernel check produces the errno of send() after the peer is gone:
// one send per case, each preceded by a marker line in the ftrace buffer.
// Build and run (root only for tracefs, see send_path.sh):
//   g++ -std=c++17 -O2 -Wall -Wextra send_path.cpp -o send_path
//   sudo ./send_path.sh
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstring>

static int marker_fd = -1;

static const char *errno_name(int e)
{
    switch (e) {
    case EPIPE: return "EPIPE";
    case ECONNRESET: return "ECONNRESET";
    case ECONNREFUSED: return "ECONNREFUSED";
    default: return strerror(e);
    }
}

static void traced_send(int fd, const char *label)
{
    dprintf(marker_fd, "send: %s", label);
    ssize_t r = send(fd, "status", 6, MSG_NOSIGNAL);
    printf("%-44s -> %zd %s\n", label, r, r < 0 ? errno_name(errno) : "");
}

static void pair_case(int type, bool unread, const char *label)
{
    int sv[2];
    socketpair(AF_UNIX, type, 0, sv);
    if (unread) {
        dprintf(marker_fd, "setup: client sends req-1, scand will not read it");
        send(sv[0], "req-1", 5, 0);
    }
    close(sv[1]);
    traced_send(sv[0], label);
    if (unread) {
        char again[64];
        snprintf(again, sizeof again, "%s, again", label);
        traced_send(sv[0], again);
    }
    close(sv[0]);
}

int main()
{
    marker_fd = open("/sys/kernel/tracing/trace_marker", O_WRONLY);
    if (marker_fd < 0) {
        perror("trace_marker");
        return 1;
    }
    pair_case(SOCK_STREAM, true, "stream, peer closed with 1 unread request");
    pair_case(SOCK_SEQPACKET, false, "seqpacket, peer closed, its queue empty");
    pair_case(SOCK_SEQPACKET, true, "seqpacket, peer closed with 1 unread request");

    const char *path = "/run/scand/notify.sock";
    unlink(path);
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    strcpy(a.sun_path, path);
    int scand = socket(AF_UNIX, SOCK_DGRAM, 0);
    bind(scand, (sockaddr *)&a, sizeof a);
    int client = socket(AF_UNIX, SOCK_DGRAM, 0);
    connect(client, (sockaddr *)&a, sizeof a);
    close(scand);
    unlink(path);
    traced_send(client, "dgram connected to notify.sock, scand closed");
    close(client);
    return 0;
}
```

</details>

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Run send_path under the function_graph tracer, limited to the sendmsg
# functions of AF_UNIX and two call levels below them, with return values.
# Usage in the lab VM: sudo ./send_path.sh
set -e
t=/sys/kernel/tracing
echo 0 > $t/tracing_on
echo nop > $t/current_tracer
echo > $t/trace
echo 'unix_stream_sendmsg unix_seqpacket_sendmsg unix_dgram_sendmsg' > $t/set_graph_function
echo 3 > $t/max_graph_depth
# leave out locking, RCU and bookkeeping helpers to keep the graph short
echo '_raw_spin_* __rcu_read_* security_socket_getpeersec_dgram wait_for_unix_gc put_pid' > $t/set_graph_notrace
for o in funcgraph-retval; do echo 1 > $t/options/$o; done
for o in funcgraph-duration funcgraph-cpu funcgraph-overhead funcgraph-irqs; do echo 0 > $t/options/$o; done
echo function_graph > $t/current_tracer
# trace only this pid: exec keeps the pid of the shell that wrote it
bash -c "echo \$\$ > $t/set_ftrace_pid; echo 1 > $t/tracing_on; exec ./send_path"
echo 0 > $t/tracing_on
grep -v '^#' $t/trace | sed 's/^ *//'
echo nop > $t/current_tracer
echo > $t/set_ftrace_pid
echo > $t/set_graph_function
echo > $t/set_graph_notrace
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra send_path.cpp -o send_path
sudo install -d -o lab -g lab /run/scand && sudo ./send_path.sh
# -> stream, peer closed with 1 unread request    -> -1 EPIPE
# -> stream, peer closed with 1 unread request, again -> -1 EPIPE
# -> seqpacket, peer closed, its queue empty      -> -1 EPIPE
# -> seqpacket, peer closed with 1 unread request -> -1 ECONNRESET
# -> seqpacket, peer closed with 1 unread request, again -> -1 EPIPE
# -> dgram connected to notify.sock, scand closed -> -1 ECONNREFUSED
# -> /* setup: client sends req-1, scand will not read it */
# -> unix_stream_sendmsg() {
# -> sock_alloc_send_pskb() {
# -> alloc_skb_with_frags(); /* = 0xffff8a20c54d6800 */
# -> skb_set_owner_w(); /* = 0x0 */
# -> } /* sock_alloc_send_pskb = 0xffff8a20c54d6800 */
# -> unix_scm_to_skb(); /* = 0x0 */
# -> skb_put(); /* = 0xffff8a20c8042c00 */
# -> skb_copy_datagram_from_iter() {
# -> __check_object_size(); /* = 0x0 */
# -> } /* skb_copy_datagram_from_iter = 0x0 */
# -> maybe_add_creds(); /* = 0x0 */
# -> skb_queue_tail(); /* = 0x0 */
# -> sock_def_readable(); /* = 0x0 */
# -> } /* unix_stream_sendmsg = 0x5 */
# -> /* send: stream, peer closed with 1 unread request */
# -> unix_stream_sendmsg(); /* = -32 */
# -> /* send: stream, peer closed with 1 unread request, again */
# -> unix_stream_sendmsg(); /* = -32 */
# -> /* send: seqpacket, peer closed, its queue empty */
# -> unix_seqpacket_sendmsg() {
# -> unix_dgram_sendmsg() {
# -> unix_peer_get(); /* = 0xffff8a20c2989000 */
# -> sock_alloc_send_pskb(); /* = 0x0 */
# -> } /* unix_dgram_sendmsg = -32 */
# -> } /* unix_seqpacket_sendmsg = -32 */
# -> /* setup: client sends req-1, scand will not read it */
# -> unix_seqpacket_sendmsg() {
# -> unix_dgram_sendmsg() {
# -> unix_peer_get(); /* = 0xffff8a20c2989000 */
# -> sock_alloc_send_pskb(); /* = 0xffff8a20c54d6800 */
# -> unix_scm_to_skb(); /* = 0x0 */
# -> skb_put(); /* = 0xffff8a20c8042c00 */
# -> skb_copy_datagram_from_iter(); /* = 0x0 */
# -> sk_filter_trim_cap(); /* = 0x0 */
# -> maybe_add_creds(); /* = 0x0 */
# -> skb_queue_tail(); /* = 0x0 */
# -> sock_def_readable(); /* = 0x0 */
# -> } /* unix_dgram_sendmsg = 0x5 */
# -> } /* unix_seqpacket_sendmsg = 0x5 */
# -> /* send: seqpacket, peer closed with 1 unread request */
# -> unix_seqpacket_sendmsg(); /* = -104 */
# -> /* send: seqpacket, peer closed with 1 unread request, again */
# -> unix_seqpacket_sendmsg() {
# -> unix_dgram_sendmsg() {
# -> unix_peer_get(); /* = 0xffff8a20c2989000 */
# -> sock_alloc_send_pskb(); /* = 0x0 */
# -> } /* unix_dgram_sendmsg = -32 */
# -> } /* unix_seqpacket_sendmsg = -32 */
# -> /* send: dgram connected to notify.sock, scand closed */
# -> unix_dgram_sendmsg() {
# -> unix_peer_get(); /* = 0xffff8a20c298bc00 */
# -> sock_alloc_send_pskb() {
# -> alloc_skb_with_frags(); /* = 0xffff8a20c54d6800 */
# -> skb_set_owner_w(); /* = 0x0 */
# -> } /* sock_alloc_send_pskb = 0xffff8a20c54d6800 */
# -> unix_scm_to_skb(); /* = 0x0 */
# -> skb_put(); /* = 0xffff8a20c8042c00 */
# -> skb_copy_datagram_from_iter() {
# -> __check_object_size(); /* = 0x0 */
# -> } /* skb_copy_datagram_from_iter = 0x0 */
# -> sk_filter_trim_cap() {
# -> security_sock_rcv_skb(); /* = 0x0 */
# -> } /* sk_filter_trim_cap = 0x0 */
# -> __wake_up() {
# -> __wake_up_common(); /* = 0x1 */
# -> } /* __wake_up = 0x0 */
# -> unix_dgram_disconnected(); /* = 0x0 */
# -> sk_free() {
# -> __sk_free(); /* = 0x0 */
# -> } /* sk_free = 0x0 */
# -> kfree_skb_reason() {
# -> skb_release_head_state(); /* = 0x0 */
# -> skb_release_data(); /* = 0x0 */
# -> kfree_skbmem(); /* = 0x0 */
# -> } /* kfree_skb_reason = 0x0 */
# -> } /* unix_dgram_sendmsg = -111 */
```

</details>

Trên stream, `unix_stream_sendmsg(); /* = -32 */` không gọi hàm nào: `EPIPE` có trước khi cấp skb. Trên seqpacket, hàm cuối được gọi là `sock_alloc_send_pskb(); /* = 0x0 */`, tức cấp phát thất bại. Nhánh `SOCK_DEAD` nằm sau bước chép dữ liệu, nên không chạy tới. Lần gửi datagram thì cấp, chép, lọc xong mới tới nhánh `SOCK_DEAD`: `unix_dgram_disconnected`, giải phóng skb, trả -111.

### 8.3. shutdown() và poll()

`shutdown()` đóng một chiều mà không giải phóng socket. `unix_shutdown` đổi `SHUT_RD`, `SHUT_WR`, `SHUT_RDWR` thành `RCV_SHUTDOWN`, `SEND_SHUTDOWN`, `SHUTDOWN_MASK`, ghi vào socket của người gọi, rồi ghi bản đối xứng vào đầu kia: `RCV_SHUTDOWN` ở người gọi thành `SEND_SHUTDOWN` ở đầu kia, và ngược lại ([af_unix.c L2921-L2968](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2921-L2968)). Bước đối xứng chỉ có cho stream và seqpacket.

`poll()` đọc các bit từ cùng hai trường. Stream dùng `unix_poll` ([L3084-L3125](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L3084-L3125)), còn seqpacket và datagram dùng `unix_dgram_poll` ([L3127-L3188](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L3127-L3188)), theo bảng hàm của từng kiểu ([L840](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L840), [L865](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L865), [L889](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L889)). Hai hàm khác nhau ở `POLLPRI`, ở `POLLHUP` của datagram, và ở `POLLOUT`:

<div align="center">

| Bit | Có khi | Ghi chú |
|:---|:---|:---|
| `POLLIN` | hàng đợi không rỗng, hoặc có `RCV_SHUTDOWN` | vẫn có sau khi đọc hết, vì `RCV_SHUTDOWN` |
| `POLLRDHUP` | có `RCV_SHUTDOWN` | phải xin trong `events` |
| `POLLHUP` | `sk_shutdown == SHUTDOWN_MASK`, hoặc stream hay seqpacket ở `TCP_CLOSE`, tức chưa kết nối ([L3113-L3115](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L3113-L3115), [L3157-L3159](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L3157-L3159)) | không bao giờ có chỉ vì `SEND_SHUTDOWN` |
| `POLLERR` | `sk_err` khác 0 | mất sau khi `ECONNRESET` được đọc |
| `POLLPRI` | stream còn byte `MSG_OOB` chưa đọc, khi kernel có `CONFIG_AF_UNIX_OOB` ([L3107-L3110](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L3107-L3110)) | mục 3.4 |
| `POLLOUT` | `unix_writable`: bộ đệm gửi của chính socket còn chỗ | vẫn có khi ghi chắc chắn thất bại. Datagram đã `connect()` mất bit này khi hàng đợi nhận của bên kia đầy ([L3169-L3185](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L3169-L3185)) |

</div>

Chương trình dưới đây làm từng thao tác `shutdown()` và `close()` ở client của một kết nối, trên stream (dòng `S`), seqpacket (`Q`) và datagram đã `connect()` (`D`). Sau mỗi thao tác nó in `poll()` của hai đầu, rồi cho `scand` và client đọc, gửi theo thứ tự cố định:

<details>
<summary>Code</summary>

```cpp
// shutdown() versus close() on a connected Unix socket pair: for each action of
// the UI client, the poll() revents of both ends, then non-blocking recv() and
// send(MSG_NOSIGNAL) on both ends in a fixed order.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra half_close.cpp -o half_close
//   ./half_close
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

enum class action { shut_wr, shut_rd, shut_rdwr, close_fd };

struct row {
    const char *label;
    int type;
    bool request;   // client sends "scan /data" before the action
    bool progress;  // scand sends "progress" before the action (unread by the client)
    action act;
};

static const char *errno_name(int e)
{
    switch (e) {
    case EPIPE: return "EPIPE";
    case ECONNRESET: return "ECONNRESET";
    case ECONNREFUSED: return "ECONNREFUSED";
    case EAGAIN: return "EAGAIN";
    default: return strerror(e);
    }
}

static std::string revents(int fd)
{
    pollfd p{fd, POLLIN | POLLOUT | POLLRDHUP, 0};
    poll(&p, 1, 0);
    std::string s;
    const struct { short bit; const char *name; } bits[] = {
        {POLLIN, "IN"}, {POLLOUT, "OUT"}, {POLLERR, "ERR"}, {POLLHUP, "HUP"}, {POLLRDHUP, "RDHUP"}};
    for (auto b : bits)
        if (p.revents & b.bit)
            s += std::string(s.empty() ? "" : "|") + b.name;
    return s.empty() ? "0" : s;
}

// non-blocking recv() until 0, EAGAIN or an error other than ECONNRESET
static std::string drain(int fd)
{
    std::string out;
    for (int i = 0; i < 4; i++) {
        char buf[64];
        ssize_t r = recv(fd, buf, sizeof buf, MSG_DONTWAIT);
        int err = errno;
        if (!out.empty())
            out += ", ";
        if (r > 0) {
            out += std::to_string(r) + " \"" + std::string(buf, r) + "\"";
            continue;
        }
        out += r == 0 ? "0" : errno_name(err);
        if (r == 0 || err != ECONNRESET)
            break;
    }
    return out;
}

static std::string try_send(int fd, const char *msg)
{
    ssize_t r = send(fd, msg, strlen(msg), MSG_NOSIGNAL | MSG_DONTWAIT);
    return r < 0 ? errno_name(errno) : std::to_string(r);
}

static void run(const row &r)
{
    static const char *types[] = {"", "stream", "dgram", "", "", "seqpacket"};
    static const char *acts[] = {"shutdown(SHUT_WR)", "shutdown(SHUT_RD)",
                                 "shutdown(SHUT_RDWR)", "close()"};
    printf("%s %s: client%s%s %s\n", r.label, types[r.type],
           r.request ? " sends \"scan /data\"," : "",
           r.progress ? " has unread \"progress\"," : "", acts[static_cast<int>(r.act)]);
    int sv[2];
    socketpair(AF_UNIX, r.type, 0, sv);
    int client = sv[0], scand = sv[1];
    if (r.request)
        send(client, "scan /data", 10, 0);
    if (r.progress)
        send(scand, "progress", 8, 0);
    switch (r.act) {
    case action::shut_wr: shutdown(client, SHUT_WR); break;
    case action::shut_rd: shutdown(client, SHUT_RD); break;
    case action::shut_rdwr: shutdown(client, SHUT_RDWR); break;
    case action::close_fd: close(client); client = -1; break;
    }
    bool open = client >= 0;
    std::string ev_client = open ? revents(client) : "(closed)";
    std::string ev_scand = revents(scand);
    printf("   poll   client %-16s scand %s\n", ev_client.c_str(), ev_scand.c_str());
    std::string got = drain(scand);
    std::string sent = try_send(scand, "result=ok");
    printf("   scand  recv [%s]  send %s\n", got.c_str(), sent.c_str());
    if (open) {
        got = drain(client);
        sent = try_send(client, "cancel");
        printf("   client recv [%s]  send %s\n", got.c_str(), sent.c_str());
        printf("   scand  recv again [%s]\n", drain(scand).c_str());
        close(client);
    }
    close(scand);
}

int main()
{
    const row rows[] = {
        {"S1", SOCK_STREAM, true, false, action::shut_wr},
        {"S2", SOCK_STREAM, false, true, action::shut_rd},
        {"S3a", SOCK_STREAM, false, true, action::shut_rdwr},
        {"S3b", SOCK_STREAM, false, true, action::close_fd},
        {"S3c", SOCK_STREAM, false, false, action::close_fd},
        {"Q1", SOCK_SEQPACKET, true, false, action::shut_wr},
        {"Q2", SOCK_SEQPACKET, false, true, action::shut_rd},
        {"Q3a", SOCK_SEQPACKET, false, true, action::shut_rdwr},
        {"Q3b", SOCK_SEQPACKET, false, true, action::close_fd},
        {"Q3c", SOCK_SEQPACKET, false, false, action::close_fd},
        {"D1", SOCK_DGRAM, false, true, action::close_fd},
        {"D2", SOCK_DGRAM, false, false, action::shut_wr},
        {"D3", SOCK_DGRAM, false, false, action::shut_rd},
    };
    printf("socketpair() client <-> scand; recv is MSG_DONTWAIT, send is MSG_NOSIGNAL|MSG_DONTWAIT\n");
    printf("order after the action: poll both, scand recv+send, client recv+send, scand recv\n");
    for (const row &r : rows)
        run(r);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra half_close.cpp -o half_close
./half_close
# -> socketpair() client <-> scand; recv is MSG_DONTWAIT, send is MSG_NOSIGNAL|MSG_DONTWAIT
# -> order after the action: poll both, scand recv+send, client recv+send, scand recv
# -> S1 stream: client sends "scan /data", shutdown(SHUT_WR)
# ->    poll   client OUT              scand IN|OUT|RDHUP
# ->    scand  recv [10 "scan /data", 0]  send 9
# ->    client recv [9 "result=ok", EAGAIN]  send EPIPE
# ->    scand  recv again [0]
# -> S2 stream: client has unread "progress", shutdown(SHUT_RD)
# ->    poll   client IN|OUT|RDHUP     scand OUT
# ->    scand  recv [EAGAIN]  send EPIPE
# ->    client recv [8 "progress", 0]  send 6
# ->    scand  recv again [6 "cancel", EAGAIN]
# -> S3a stream: client has unread "progress", shutdown(SHUT_RDWR)
# ->    poll   client IN|OUT|HUP|RDHUP scand IN|OUT|HUP|RDHUP
# ->    scand  recv [0]  send EPIPE
# ->    client recv [8 "progress", 0]  send EPIPE
# ->    scand  recv again [0]
# -> S3b stream: client has unread "progress", close()
# ->    poll   client (closed)         scand IN|OUT|ERR|HUP|RDHUP
# ->    scand  recv [ECONNRESET, 0]  send EPIPE
# -> S3c stream: client close()
# ->    poll   client (closed)         scand IN|OUT|HUP|RDHUP
# ->    scand  recv [0]  send EPIPE
# -> Q1 seqpacket: client sends "scan /data", shutdown(SHUT_WR)
# ->    poll   client OUT              scand IN|OUT|RDHUP
# ->    scand  recv [10 "scan /data", 0]  send 9
# ->    client recv [9 "result=ok", EAGAIN]  send EPIPE
# ->    scand  recv again [0]
# -> Q2 seqpacket: client has unread "progress", shutdown(SHUT_RD)
# ->    poll   client IN|OUT|RDHUP     scand OUT
# ->    scand  recv [EAGAIN]  send EPIPE
# ->    client recv [8 "progress", 0]  send 6
# ->    scand  recv again [6 "cancel", EAGAIN]
# -> Q3a seqpacket: client has unread "progress", shutdown(SHUT_RDWR)
# ->    poll   client IN|OUT|HUP|RDHUP scand IN|OUT|HUP|RDHUP
# ->    scand  recv [0]  send EPIPE
# ->    client recv [8 "progress", 0]  send EPIPE
# ->    scand  recv again [0]
# -> Q3b seqpacket: client has unread "progress", close()
# ->    poll   client (closed)         scand IN|OUT|ERR|HUP|RDHUP
# ->    scand  recv [ECONNRESET, 0]  send EPIPE
# -> Q3c seqpacket: client close()
# ->    poll   client (closed)         scand IN|OUT|HUP|RDHUP
# ->    scand  recv [0]  send EPIPE
# -> D1 dgram: client has unread "progress", close()
# ->    poll   client (closed)         scand OUT
# ->    scand  recv [EAGAIN]  send ECONNREFUSED
# -> D2 dgram: client shutdown(SHUT_WR)
# ->    poll   client OUT              scand OUT
# ->    scand  recv [EAGAIN]  send 9
# ->    client recv [9 "result=ok", EAGAIN]  send EPIPE
# ->    scand  recv again [EAGAIN]
# -> D3 dgram: client shutdown(SHUT_RD)
# ->    poll   client IN|OUT|RDHUP     scand OUT
# ->    scand  recv [EAGAIN]  send EPIPE
# ->    client recv [EAGAIN]  send 6
# ->    scand  recv again [6 "cancel", EAGAIN]
```

</details>

<div align="center">

| Dòng | Client làm gì | `poll()` của `scand` | `scand` đọc / gửi | Client đọc / gửi |
|:---|:---|:---|:---|:---|
| S1 | gửi yêu cầu, `shutdown(SHUT_WR)` | `IN OUT RDHUP` | yêu cầu, rồi 0 / gửi được | câu trả lời / `EPIPE` |
| S2 | `shutdown(SHUT_RD)`, còn `progress` chưa đọc | `OUT` | `EAGAIN` / `EPIPE` | `progress`, rồi 0 / gửi được |
| S3a | `shutdown(SHUT_RDWR)`, còn `progress` chưa đọc | `IN OUT HUP RDHUP` | 0 / `EPIPE` | `progress`, rồi 0 / `EPIPE` |
| S3b | `close()`, còn `progress` chưa đọc | `IN OUT ERR HUP RDHUP` | `ECONNRESET`, 0 / `EPIPE` | |
| S3c | `close()`, không còn gì chưa đọc | `IN OUT HUP RDHUP` | 0 / `EPIPE` | |
| Q1-Q3c | như S, trên seqpacket | như S | như S | như S |
| D1 | datagram, `close()` | `OUT` | `EAGAIN` / `ECONNREFUSED` | |
| D2 | datagram, `shutdown(SHUT_WR)` | `OUT` | `EAGAIN` / gửi được | câu trả lời / `EPIPE` |
| D3 | datagram, `shutdown(SHUT_RD)` | `OUT` | `EAGAIN` / `EPIPE` | `EAGAIN` dù `poll()` báo `IN` / gửi được |

</div>

Bốn điều cần nhớ:

- **`SHUT_WR` là cách gửi yêu cầu rồi báo "hết".** Dòng S1: `scand` đọc yêu cầu, nhận 0, và vẫn trả lời được, vì chiều từ `scand` về client còn mở. Client gửi một yêu cầu không biết trước độ dài theo cách này: gửi hết, `shutdown(SHUT_WR)`, rồi đọc câu trả lời.
- **`SHUT_RD` không xóa dữ liệu đã nằm trong hàng đợi.** Dòng S2: client vẫn đọc được `progress`, rồi mới nhận 0.
- **Từ phía server, `SHUT_RDWR` và `close()` không còn dữ liệu chưa đọc trông giống hệt nhau.** Dòng S3a và S3c cho `scand` cùng `poll()`, cùng 0, cùng `EPIPE`. Chỉ `close()` khi còn dữ liệu chưa đọc mới thêm `ERR` và `ECONNRESET`.
- **Datagram không báo gì cho đầu kia.** Dòng D1 tới D3: `scand` chỉ thấy `OUT`. Ở dòng D3, `poll()` của chính client báo `IN` vì `RCV_SHUTDOWN`, nhưng `recv()` không chặn trả `EAGAIN`. Chuyển `EAGAIN` thành 0 chỉ có cho seqpacket ([L2386-L2389](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2386-L2389)). Một vòng `poll()` không chặn trên socket này sẽ quay mãi mà không đọc được gì.

Bảng trên cho thấy `POLLOUT` của datagram còn tùy hàng đợi của bên nhận, nhưng chỉ khi socket đã `connect()`. Chương trình dưới đây lấp đầy hàng đợi của `scand` ở `/run/scand/notify.sock` như ở mục 3.2, rồi so `poll()` của hai bên gửi chưa gửi gì: một bên đã `connect()`, một bên gửi bằng `sendto()`. Phần [1] in `poll()` của ba kiểu socket vừa tạo, chưa kết nối:

<details>
<summary>Code</summary>

```cpp
// What poll() tells a datagram sender when scand's queue at
// /run/scand/notify.sock is full: a connected sender gets no POLLOUT and is
// woken when scand reads; an unconnected sender (sendto()) always gets POLLOUT,
// and its send still fails with EAGAIN.
// Build and run:
//   sudo install -d -o lab -g lab -m 755 /run/scand
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread dgram_poll.cpp -o dgram_poll && ./dgram_poll
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <thread>
#include <vector>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static const char* notify_path = "/run/scand/notify.sock";

static const char* err_name(int e) {
    switch (e) {
    case EAGAIN: return "EAGAIN";
    default: return "other";
    }
}

static std::string revents_name(short r) {
    std::string s;
    if (r & POLLIN) s += " IN";
    if (r & POLLOUT) s += " OUT";
    if (r & POLLPRI) s += " PRI";
    if (r & POLLERR) s += " ERR";
    if (r & POLLHUP) s += " HUP";
    return s.empty() ? "-" : s.substr(1);
}

static double now_ms() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static sockaddr_un notify_addr() {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    strcpy(a.sun_path, notify_path);
    return a;
}

// "progress NNNN", 13 bytes; connected senders pass to = false.
static std::string send_progress(int fd, int seq, bool to) {
    char msg[32];
    int len = snprintf(msg, sizeof msg, "progress %04d", seq);
    sockaddr_un a = notify_addr();
    ssize_t n = to ? sendto(fd, msg, len, MSG_DONTWAIT, (sockaddr*)&a, sizeof a)
                   : send(fd, msg, len, MSG_DONTWAIT);
    return n < 0 ? std::string("-1 ") + err_name(errno) : std::to_string(n);
}

struct poll_result { int ret; short revents; double ms; };

static poll_result poll_out(int fd, int timeout_ms) {
    pollfd p{fd, POLLOUT, 0};
    double t0 = now_ms();
    int n = poll(&p, 1, timeout_ms);
    return {n, p.revents, now_ms() - t0};
}

static void stats(const char* what, std::vector<double> v) {
    std::sort(v.begin(), v.end());
    printf("%s: runs %zu, median %.1f ms, min %.1f ms, max %.1f ms\n", what, v.size(),
           v[v.size() / 2], v.front(), v.back());
}

int main() {
    printf("[1] fresh sockets, never connected: poll(IN|OUT, timeout 0)\n");
    printf("%-15s %-4s %s\n", "type", "ret", "revents");
    const int types[] = {SOCK_STREAM, SOCK_SEQPACKET, SOCK_DGRAM};
    const char* type_names[] = {"SOCK_STREAM", "SOCK_SEQPACKET", "SOCK_DGRAM"};
    for (int i = 0; i < 3; ++i) {
        int fd = socket(AF_UNIX, types[i], 0);
        pollfd p{fd, POLLIN | POLLOUT, 0};
        int n = poll(&p, 1, 0);
        printf("%-15s %-4d %s\n", type_names[i], n, revents_name(p.revents).c_str());
        close(fd);
    }

    std::ifstream qf("/proc/sys/net/unix/max_dgram_qlen");
    int qlen = 0;
    qf >> qlen;
    sockaddr_un a = notify_addr();
    unlink(notify_path);
    int rx = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (bind(rx, (sockaddr*)&a, sizeof a) != 0) { perror("bind"); return 1; }
    int filler = socket(AF_UNIX, SOCK_DGRAM, 0);
    int want = 1 << 20, got = 0;
    socklen_t len = sizeof got;
    setsockopt(filler, SOL_SOCKET, SO_SNDBUF, &want, sizeof want);
    getsockopt(filler, SOL_SOCKET, SO_SNDBUF, &got, &len);
    int queued = 0;
    std::string r;
    while ((r = send_progress(filler, queued + 1, true)) == "13") ++queued;
    printf("\n[2] scand binds %s and does not read; net.unix.max_dgram_qlen = %d\n", notify_path, qlen);
    printf("filler: unconnected, SO_SNDBUF asked %d, got %d; sendto(MSG_DONTWAIT) until it fails\n",
           want, got);
    printf("filler: %d datagrams queued, then sendto %s\n", queued, r.c_str());

    int conn = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (connect(conn, (sockaddr*)&a, sizeof a) != 0) { perror("connect"); return 1; }
    int unconn = socket(AF_UNIX, SOCK_DGRAM, 0);
    printf("\n[3] queue full; two senders that have sent nothing: poll(OUT, timeout 0), then one send\n");
    printf("%-26s %-4s %-8s %s\n", "sender", "ret", "revents", "send (MSG_DONTWAIT)");
    poll_result p = poll_out(conn, 0);
    printf("%-26s %-4d %-8s send %s\n", "connected (connect())", p.ret,
           revents_name(p.revents).c_str(), send_progress(conn, 9001, false).c_str());
    p = poll_out(unconn, 0);
    printf("%-26s %-4d %-8s sendto %s\n", "unconnected (sendto())", p.ret,
           revents_name(p.revents).c_str(), send_progress(unconn, 9002, true).c_str());

    char buf[64];
    printf("\n[4] scand reads one datagram: recv %zd\n", recv(rx, buf, sizeof buf, MSG_DONTWAIT));
    printf("%-26s %-4s %s\n", "sender", "ret", "revents");
    p = poll_out(conn, 0);
    printf("%-26s %-4d %s\n", "connected (connect())", p.ret, revents_name(p.revents).c_str());
    p = poll_out(unconn, 0);
    printf("%-26s %-4d %s\n", "unconnected (sendto())", p.ret, revents_name(p.revents).c_str());
    std::string refill = send_progress(filler, 9003, true);
    std::string next = send_progress(filler, 9004, true);
    printf("refill: filler sendto %s, next filler sendto %s\n", refill.c_str(), next.c_str());

    printf("\n[5] queue full; connected sender poll(OUT, 5000); a thread (scand) reads one datagram\n");
    printf("    after 200 ms; then the filler refills the queue\n");
    std::vector<double> wakes;
    for (int run = 1; run <= 5; ++run) {
        std::thread reader([rx] {
            usleep(200 * 1000);
            char b[64];
            recv(rx, b, sizeof b, 0);
        });
        p = poll_out(conn, 5000);
        reader.join();
        wakes.push_back(p.ms);
        std::string refill = send_progress(filler, 9100 + run, true);
        printf("run %d: poll ret %d, revents %s, after %.1f ms; refill sendto %s\n", run, p.ret,
               revents_name(p.revents).c_str(), p.ms, refill.c_str());
    }
    stats("woken by one recv", wakes);

    printf("\n[6] queue full; unconnected sender loops poll(OUT, 100) + sendto(MSG_DONTWAIT) for\n");
    printf("    100 ms; then the connected sender calls poll(OUT, 100) once\n");
    std::vector<double> conn_ms;
    for (int run = 1; run <= 5; ++run) {
        long loops = 0, outs = 0, eagains = 0;
        double t0 = now_ms();
        while (now_ms() - t0 < 100) {
            ++loops;
            if (poll_out(unconn, 100).revents & POLLOUT) ++outs;
            if (send_progress(unconn, 9200, true) == "-1 EAGAIN") ++eagains;
        }
        p = poll_out(conn, 100);
        conn_ms.push_back(p.ms);
        printf("run %d: loops %ld, poll OUT %ld, sendto EAGAIN %ld; connected: ret %d, %s, %.1f ms\n",
               run, loops, outs, eagains, p.ret, revents_name(p.revents).c_str(), p.ms);
    }
    stats("connected poll(OUT, 100)", conn_ms);

    close(conn);
    close(unconn);
    close(filler);
    close(rx);
    unlink(notify_path);
    return 0;
}
```
</details>

<details>
<summary>Output</summary>

```bash
sudo install -d -o lab -g lab -m 755 /run/scand
g++ -std=c++17 -O2 -Wall -Wextra -pthread dgram_poll.cpp -o dgram_poll && ./dgram_poll
# -> [1] fresh sockets, never connected: poll(IN|OUT, timeout 0)
# -> type            ret  revents
# -> SOCK_STREAM     1    OUT HUP
# -> SOCK_SEQPACKET  1    OUT HUP
# -> SOCK_DGRAM      1    OUT
# ->
# -> [2] scand binds /run/scand/notify.sock and does not read; net.unix.max_dgram_qlen = 512
# -> filler: unconnected, SO_SNDBUF asked 1048576, got 425984; sendto(MSG_DONTWAIT) until it fails
# -> filler: 513 datagrams queued, then sendto -1 EAGAIN
# ->
# -> [3] queue full; two senders that have sent nothing: poll(OUT, timeout 0), then one send
# -> sender                     ret  revents  send (MSG_DONTWAIT)
# -> connected (connect())      0    -        send -1 EAGAIN
# -> unconnected (sendto())     1    OUT      sendto -1 EAGAIN
# ->
# -> [4] scand reads one datagram: recv 13
# -> sender                     ret  revents
# -> connected (connect())      1    OUT
# -> unconnected (sendto())     1    OUT
# -> refill: filler sendto 13, next filler sendto -1 EAGAIN
# ->
# -> [5] queue full; connected sender poll(OUT, 5000); a thread (scand) reads one datagram
# ->     after 200 ms; then the filler refills the queue
# -> run 1: poll ret 1, revents OUT, after 200.6 ms; refill sendto 13
# -> run 2: poll ret 1, revents OUT, after 200.5 ms; refill sendto 13
# -> run 3: poll ret 1, revents OUT, after 200.4 ms; refill sendto 13
# -> run 4: poll ret 1, revents OUT, after 200.6 ms; refill sendto 13
# -> run 5: poll ret 1, revents OUT, after 200.3 ms; refill sendto 13
# -> woken by one recv: runs 5, median 200.5 ms, min 200.3 ms, max 200.6 ms
# ->
# -> [6] queue full; unconnected sender loops poll(OUT, 100) + sendto(MSG_DONTWAIT) for
# ->     100 ms; then the connected sender calls poll(OUT, 100) once
# -> run 1: loops 79106, poll OUT 79106, sendto EAGAIN 79106; connected: ret 0, -, 100.2 ms
# -> run 2: loops 79749, poll OUT 79749, sendto EAGAIN 79749; connected: ret 0, -, 100.6 ms
# -> run 3: loops 79103, poll OUT 79103, sendto EAGAIN 79103; connected: ret 0, -, 100.2 ms
# -> run 4: loops 78705, poll OUT 78705, sendto EAGAIN 78705; connected: ret 0, -, 100.2 ms
# -> run 5: loops 79513, poll OUT 79513, sendto EAGAIN 79513; connected: ret 0, -, 100.2 ms
# -> connected poll(OUT, 100): runs 5, median 100.2 ms, min 100.2 ms, max 100.6 ms
```
</details>

- **Socket vừa tạo.** Stream và seqpacket ở `TCP_CLOSE` nên có `HUP` ngay, dù chưa ai đóng gì. Datagram không có nhánh đó.
- **Hàng đợi đầy.** Phần [2] dừng ở 513 datagram, `max_dgram_qlen` + 1. Bên gửi đã `connect()` thấy hàng đợi của peer đầy, nên mất `POLLOUT`, và `unix_dgram_peer_wake_me` gắn nó vào hàng chờ `peer_wait` của `scand` ([L515-L533](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L515-L533)). Bên gửi bằng `sendto()` không có peer, nên `poll()` chỉ xét bộ đệm gửi của chính nó và báo `OUT`, dù `sendto()` ngay sau đó trả `EAGAIN`.
- **Đánh thức.** Khi `scand` đọc một datagram, `__unix_dgram_recvmsg` đánh thức `peer_wait` ([L2394-L2397](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2394-L2397)). Ở phần [5], `poll()` của bên gửi đã `connect()` trả `OUT` sau 200.3-200.6 ms, tức ngay sau lần đọc ở mốc 200 ms.
- **Quay vòng.** Ở phần [6], bên gửi bằng `sendto()` gọi `poll()` rồi `sendto()` khoảng 79000 lần trong 100 ms. Mọi `poll()` báo `OUT`, mọi `sendto()` trả `EAGAIN`.

> **Client datagram muốn chờ bằng `poll()` phải `connect()` tới bên nhận.** Với socket chưa kết nối, `poll()` không biết `sendto()` sau sẽ gửi tới đâu, nên luôn báo `POLLOUT`. Không `connect()` được thì dùng `sendto()` chặn: nó tự chờ trên `peer_wait` của bên nhận ([L2062-L2069](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2062-L2069)).

## 9. Hiệu năng

Unix socket và pipe đều chép dữ liệu hai lần: từ bộ đệm của bên ghi vào kernel, rồi từ kernel ra bộ đệm của bên đọc. Chúng khác nhau ở độ dài đường đi trong kernel và ở cách hai bên chờ nhau, nên mỗi kênh thắng ở một kiểu tải. Với một lượt hỏi đáp nhỏ, pipe nhanh hơn: trên một CPU vì đường đi của socket dài gấp đôi, trên hai CPU còn thêm phần đánh thức dài hơn mà lab chưa giải thích. Khi ghi từ 64 KiB mỗi lần theo một chiều, socket nhanh hơn pipe mặc định khoảng 3 lần. Ở 4 KiB mỗi lần ghi thì pipe nhanh hơn. Theo source, bên ghi và bên đọc socket chép được cùng lúc, còn hai bên của pipe chép lần lượt dưới một mutex.

Mọi số đo ở mục này đến từ một chương trình, `ipc_cost`, chạy trên máy thật nêu ở đầu note. Process cha ghim vào CPU 2, process con ghim vào CPU 4. Hai luồng SMT anh em của chúng, CPU 1 và CPU 3, được để rảnh. Khối dưới đây đọc từ sysfs của máy đo các thông số đó, tên các trạng thái nghỉ mà `ipc_cost` đếm, và một option của kernel mà mục 9.2 dùng:

<details>
<summary>Output</summary>

```bash
cd /sys/devices/system/cpu
echo "P-core cpus $(cat /sys/devices/cpu_core/cpus), E-core cpus $(cat /sys/devices/cpu_atom/cpus)"
for c in 1 2 3 4; do echo "cpu$c core_id $(cat cpu$c/topology/core_id) siblings $(cat cpu$c/topology/thread_siblings_list) max_khz $(cat cpu$c/cpufreq/cpuinfo_max_freq)"; done
for c in 2 4; do for s in cpu$c/cpuidle/state*; do echo "cpu$c ${s##*/} $(cat $s/name) latency_us $(cat $s/latency)"; done; done
grep MUTEX_SPIN_ON_OWNER /boot/config-$(uname -r)
# -> P-core cpus 0-11, E-core cpus 12-21
# -> cpu1 core_id 8 siblings 1-2 max_khz 5000000
# -> cpu2 core_id 8 siblings 1-2 max_khz 5000000
# -> cpu3 core_id 12 siblings 3-4 max_khz 5000000
# -> cpu4 core_id 12 siblings 3-4 max_khz 5000000
# -> cpu2 state0 POLL latency_us 0
# -> cpu2 state1 C1E latency_us 1
# -> cpu2 state2 C6 latency_us 140
# -> cpu2 state3 C10 latency_us 310
# -> cpu4 state0 POLL latency_us 0
# -> cpu4 state1 C1E latency_us 1
# -> cpu4 state2 C6 latency_us 140
# -> cpu4 state3 C10 latency_us 310
# -> CONFIG_MUTEX_SPIN_ON_OWNER=y
```

</details>

CPU 2 và CPU 4 là luồng của hai P-core khác nhau (`core_id` 8 và 12), cùng xung nhịp tối đa 5.0 GHz. Hai CPU đo có bốn trạng thái nghỉ, đúng thứ tự và tên mà `ipc_cost` in: POLL, C1E, C6, C10. Chương trình so sáu kênh nối cha với con:

<div align="center">

| Kênh | Cách tạo |
|:---|:---|
| `stream`, `seqpacket`, `dgram` | một `socketpair()` của kiểu đó, bộ đệm mặc định (`SO_SNDBUF` 212992), dùng cho cả hai chiều |
| `stream2` | hai `socketpair()` stream, mỗi chiều một cặp |
| `pipe` | hai pipe 64 KiB mặc định, mỗi chiều một pipe |
| `pipe_1m` | hai pipe nới lên 1 MiB bằng `F_SETPIPE_SZ` |

</div>

Mỗi dòng đo chạy 5 lần, xen kẽ với các dòng khác, rồi chương trình in trung vị (median) và min-max. Quanh vòng đo, mỗi bên đọc bằng `getrusage` số lần tự ngủ (`ru_nvcsw`) và số lần bị giành CPU (`ru_nivcsw`). Chương trình còn đếm số lần mỗi CPU vào từng trạng thái nghỉ (idle state), từ `/sys/devices/system/cpu/cpuN/cpuidle/stateK/usage`. Trước và sau mỗi loạt đo, nó in load average và phần trăm bận của CPU 1 tới 4, để thấy các CPU đo đang rảnh. Tham số đầu tiên chọn loạt đo: `latency`, `path`, `throughput` hay `inflight`.

<details>
<summary>Code</summary>

```cpp
// Cost of a Unix domain socket against a pipe between a parent pinned to
// CPU 2 and its forked child pinned to CPU 4: round-trip latency, one-way
// throughput with per-call cost, and how much one writer can queue.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra ipc_cost.cpp -o ipc_cost
//   ./ipc_cost latency 2>latency_runs.txt
//   ./ipc_cost latency same 2>latency_same_runs.txt   (child also on CPU 2)
//   ./ipc_cost path 2>path_runs.txt
//   ./ipc_cost throughput 2>throughput_runs.txt
//   ./ipc_cost inflight
//   python3 derive.py latency_runs.txt latency_same_runs.txt path_runs.txt throughput_runs.txt
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <fcntl.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <linux/sockios.h>

constexpr int cpu_parent = 2, runs = 5, idle_states = 4;
static int cpu_child = 4;
constexpr int warmup = 10000, rounds = 200000;
constexpr long total = 1L << 30;
constexpr int mib = 1 << 20;

static const char* err_name(int e) {
    switch (e) {
    case EAGAIN: return "EAGAIN";
    case EMSGSIZE: return "EMSGSIZE";
    case EPIPE: return "EPIPE";
    case EPERM: return "EPERM";
    case EINTR: return "EINTR";
    default: return "other";
    }
}

static void die(const char* what) {
    std::fprintf(stderr, "%s: %s\n", what, err_name(errno));
    std::exit(1);
}

// stream2: two stream socketpairs, one per direction (latency only).
enum kind_t { stream, seqpacket, dgram, pipe64k, pipe1m, stream2 };
static const char* kind_name[] = {"stream", "seqpacket", "dgram", "pipe", "pipe_1m", "stream2"};
static bool is_socket(int k) { return k <= dgram || k == stream2; }

// Parent writes p_w, child reads c_r; child writes c_w, parent reads p_r.
struct chan { int p_w, c_r, c_w, p_r; };

static chan open_chan(int k) {
    if (k == stream2) {
        int to_child[2], to_parent[2];
        if (socketpair(AF_UNIX, SOCK_STREAM, 0, to_child) != 0 ||
            socketpair(AF_UNIX, SOCK_STREAM, 0, to_parent) != 0)
            die("socketpair");
        return {to_child[0], to_child[1], to_parent[0], to_parent[1]};
    }
    if (is_socket(k)) {
        const int type[] = {SOCK_STREAM, SOCK_SEQPACKET, SOCK_DGRAM};
        int sv[2];
        if (socketpair(AF_UNIX, type[k], 0, sv) != 0) die("socketpair");
        return {sv[0], sv[1], sv[1], sv[0]};
    }
    int a[2], b[2];
    if (pipe(a) != 0 || pipe(b) != 0) die("pipe");
    if (k == pipe1m && (fcntl(a[1], F_SETPIPE_SZ, mib) < 0 || fcntl(b[1], F_SETPIPE_SZ, mib) < 0))
        die("F_SETPIPE_SZ");
    return {a[1], a[0], b[1], b[0]};
}

static void close_parent_side(const chan& c) {
    close(c.p_w);
    if (c.p_r != c.p_w) close(c.p_r);
}

static void close_child_side(const chan& c) {
    close(c.c_r);
    if (c.c_w != c.c_r) close(c.c_w);
}

static void pin(int cpu) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    if (sched_setaffinity(0, sizeof(set), &set) != 0) die("sched_setaffinity");
}

static double now_ns() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e9 + ts.tv_nsec;
}

struct usage { double vcs, ics, cpu_ns; };

static usage get_usage() {
    rusage ru;
    getrusage(RUSAGE_SELF, &ru);
    double cpu = (ru.ru_utime.tv_sec + ru.ru_stime.tv_sec) * 1e9 +
                 (ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) * 1e3;
    return {double(ru.ru_nvcsw), double(ru.ru_nivcsw), cpu};
}

static usage operator-(const usage& a, const usage& b) {
    return {a.vcs - b.vcs, a.ics - b.ics, a.cpu_ns - b.cpu_ns};
}

// What the child reports back through a MAP_SHARED page.
struct child_report { usage use; double t_end; long reads; int cpu; };

static void write_all(int fd, const char* p, size_t n, long& calls) {
    while (n > 0) {
        ssize_t w = write(fd, p, n);
        if (w <= 0) die("write");
        ++calls;
        p += w;
        n -= w;
    }
}

static void read_all(int fd, char* p, size_t n) {
    while (n > 0) {
        ssize_t r = read(fd, p, n);
        if (r <= 0) die("read");
        p += r;
        n -= r;
    }
}

static double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

static double vmin(const std::vector<double>& v) { return *std::min_element(v.begin(), v.end()); }
static double vmax(const std::vector<double>& v) { return *std::max_element(v.begin(), v.end()); }

static std::string read_line(const char* path) {
    char buf[256] = {};
    FILE* f = std::fopen(path, "r");
    if (!f) return "?";
    if (!std::fgets(buf, sizeof(buf), f)) buf[0] = 0;
    std::fclose(f);
    std::string s(buf);
    if (!s.empty() && s.back() == '\n') s.pop_back();
    return s;
}

// The three load averages of /proc/loadavg (the task counts after them are left out).
static std::string load_average() {
    double a = 0, b = 0, c = 0;
    std::sscanf(read_line("/proc/loadavg").c_str(), "%lf %lf %lf", &a, &b, &c);
    char text[64];
    std::snprintf(text, sizeof(text), "%.2f %.2f %.2f", a, b, c);
    return text;
}

// Busy share of CPUs 1-4 over one second (CPU 1 and 3 are the SMT siblings of 2 and 4).
static void print_cpu_busy(const char* when) {
    auto sample = [](std::vector<double>& busy, std::vector<double>& all) {
        FILE* f = std::fopen("/proc/stat", "r");
        char line[512];
        while (std::fgets(line, sizeof(line), f)) {
            int cpu;
            unsigned long long v[8];
            if (std::sscanf(line, "cpu%d %llu %llu %llu %llu %llu %llu %llu %llu", &cpu, &v[0], &v[1],
                            &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]) != 9 || cpu < 1 || cpu > 4)
                continue;
            double sum = 0;
            for (auto x : v) sum += x;
            all[cpu] = sum;
            busy[cpu] = sum - v[3] - v[4];
        }
        std::fclose(f);
    };
    std::vector<double> b0(5), a0(5), b1(5), a1(5);
    sample(b0, a0);
    sleep(1);
    sample(b1, a1);
    std::printf("busy over 1 s %s the series:", when);
    for (int c = 1; c <= 4; ++c)
        std::printf(" cpu%d %.0f%%", c, 100.0 * (b1[c] - b0[c]) / (a1[c] - a0[c]));
    std::printf("\n");
}

static void print_header(const char* series, bool child) {
    std::printf("series %s, parent on CPU %d", series, cpu_parent);
    if (child) std::printf(", child on CPU %d", cpu_child);
    std::printf(", %d runs per row\n", runs);
    std::printf("load average 1/5/15 min %s\n", load_average().c_str());
    print_cpu_busy("before");
}

static void print_footer() {
    std::printf("\nload average 1/5/15 min %s\n", load_average().c_str());
    print_cpu_busy("after");
}

// ---------- Part A: round-trip latency ----------

// Entries into each cpuidle state (POLL, C1E, C6, C10 on this CPU) so far.
static void idle_usage(int cpu, double out[idle_states]) {
    for (int i = 0; i < idle_states; ++i) {
        char path[96];
        std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpuidle/state%d/usage", cpu, i);
        out[i] = std::atof(read_line(path).c_str());
    }
}

struct lat_result {
    double rt_us, p_vcs, p_ics, c_vcs, c_ics, idle_p[idle_states], idle_c[idle_states];
    int p_cpu, c_cpu;
};

static lat_result run_latency(int k, size_t n, child_report* rep) {
    chan c = open_chan(k);
    std::vector<char> msg(n, 'q');
    pid_t pid = fork();
    if (pid == 0) {
        pin(cpu_child);
        close_parent_side(c);
        long calls = 0;
        for (int i = 0; i < warmup; ++i) {
            read_all(c.c_r, msg.data(), n);
            write_all(c.c_w, msg.data(), n, calls);
        }
        usage u0 = get_usage();
        for (int i = 0; i < rounds; ++i) {
            read_all(c.c_r, msg.data(), n);
            write_all(c.c_w, msg.data(), n, calls);
        }
        rep->use = get_usage() - u0;
        rep->cpu = sched_getcpu();
        _exit(0);
    }
    close_child_side(c);
    long calls = 0;
    for (int i = 0; i < warmup; ++i) {
        write_all(c.p_w, msg.data(), n, calls);
        read_all(c.p_r, msg.data(), n);
    }
    double ip0[idle_states], ic0[idle_states], ip1[idle_states], ic1[idle_states];
    idle_usage(cpu_parent, ip0);
    idle_usage(cpu_child, ic0);
    usage u0 = get_usage();
    double t0 = now_ns();
    for (int i = 0; i < rounds; ++i) {
        write_all(c.p_w, msg.data(), n, calls);
        read_all(c.p_r, msg.data(), n);
    }
    double t1 = now_ns();
    usage u = get_usage() - u0;
    idle_usage(cpu_parent, ip1);
    idle_usage(cpu_child, ic1);
    int p_cpu = sched_getcpu();
    waitpid(pid, nullptr, 0);
    close_parent_side(c);
    lat_result x = {(t1 - t0) / rounds / 1e3, u.vcs / rounds, u.ics / rounds,
                    rep->use.vcs / rounds, rep->use.ics / rounds, {}, {}, p_cpu, rep->cpu};
    for (int i = 0; i < idle_states; ++i) {
        x.idle_p[i] = (ip1[i] - ip0[i]) / rounds;
        x.idle_c[i] = (ic1[i] - ic0[i]) / rounds;
    }
    return x;
}

static void series_latency(child_report* rep) {
    print_header("latency", true);
    std::printf("round trip = parent write(N) + child read + child write(N) + parent read,"
                " %d warm-up then %d timed\n\n", warmup, rounds);
    const size_t sizes[] = {1, 64, 4096};
    const int kinds[] = {stream, stream2, seqpacket, dgram, pipe64k, pipe1m};
    std::vector<lat_result> res[6][3];
    for (int r = 0; r < runs; ++r)
        for (int ki = 0; ki < 6; ++ki)
            for (int si = 0; si < 3; ++si) {
                lat_result x = run_latency(kinds[ki], sizes[si], rep);
                res[ki][si].push_back(x);
                std::fprintf(stderr, "run %d %-9s N %-4zu rt_us %.3f p_vcs %.3f p_ics %.4f"
                             " c_vcs %.3f c_ics %.4f cpus %d/%d idle_p %.3f %.3f %.3f %.3f"
                             " idle_c %.3f %.3f %.3f %.3f\n", r + 1, kind_name[kinds[ki]],
                             sizes[si], x.rt_us, x.p_vcs, x.p_ics, x.c_vcs, x.c_ics, x.p_cpu, x.c_cpu,
                             x.idle_p[0], x.idle_p[1], x.idle_p[2], x.idle_p[3], x.idle_c[0],
                             x.idle_c[1], x.idle_c[2], x.idle_c[3]);
            }
    std::printf("%-9s %-5s %-34s %6s %6s %6s\n", "channel", "N", "round trip per run (us)",
                "median", "min", "max");
    for (int ki = 0; ki < 6; ++ki)
        for (int si = 0; si < 3; ++si) {
            std::vector<double> v;
            std::string line;
            char cell[16];
            for (auto& x : res[ki][si]) {
                v.push_back(x.rt_us);
                std::snprintf(cell, sizeof(cell), "%6.2f ", x.rt_us);
                line += cell;
            }
            std::printf("%-9s %-5zu %-34s %6.2f %6.2f %6.2f\n", kind_name[kinds[ki]], sizes[si],
                        line.c_str(), median(v), vmin(v), vmax(v));
        }
    std::printf("\ncontext switches per round trip, median [min-max] of %d runs\n", runs);
    std::printf("%-9s %-5s %-20s %-20s %-20s %-20s %s\n", "channel", "N", "parent voluntary",
                "parent involuntary", "child voluntary", "child involuntary", "cpus");
    for (int ki = 0; ki < 6; ++ki)
        for (int si = 0; si < 3; ++si) {
            std::vector<double> col[4];
            bool pinned = true;
            for (auto& x : res[ki][si]) {
                col[0].push_back(x.p_vcs);
                col[1].push_back(x.p_ics);
                col[2].push_back(x.c_vcs);
                col[3].push_back(x.c_ics);
                pinned = pinned && x.p_cpu == cpu_parent && x.c_cpu == cpu_child;
            }
            std::printf("%-9s %-5zu", kind_name[kinds[ki]], sizes[si]);
            for (auto& v : col) {
                char cell[32];
                std::snprintf(cell, sizeof(cell), "%.3f [%.3f-%.3f]", median(v), vmin(v), vmax(v));
                std::printf(" %-20s", cell);
            }
            std::printf(" %s\n", pinned ? "as pinned" : "MOVED");
        }
    std::printf("\nidle-state entries per round trip (cpuidle stateN/usage), median of %d runs\n", runs);
    std::printf("%-9s %-5s CPU %d: %6s %6s %6s %6s   CPU %d: %6s %6s %6s %6s\n", "channel", "N",
                cpu_parent, "POLL", "C1E", "C6", "C10", cpu_child, "POLL", "C1E", "C6", "C10");
    for (int ki = 0; ki < 6; ++ki)
        for (int si = 0; si < 3; ++si) {
            std::printf("%-9s %-5zu       ", kind_name[kinds[ki]], sizes[si]);
            for (int side = 0; side < 2; ++side) {
                for (int i = 0; i < idle_states; ++i) {
                    std::vector<double> v;
                    for (auto& x : res[ki][si]) v.push_back(side == 0 ? x.idle_p[i] : x.idle_c[i]);
                    std::printf(" %6.3f", median(v));
                }
                std::printf(side == 0 ? "          " : "\n");
            }
        }
}

// ---------- Part A2: path cost without a wakeup ----------

// One process writes N bytes and reads them back on the same CPU: nobody sleeps,
// so the time is the code path of one write plus one read.
static void series_path() {
    print_header("path", false);
    constexpr int pairs = 500000;
    std::printf("one process on CPU %d: write(N) then read(N) on the same channel, %d pairs\n\n",
                cpu_parent, pairs);
    const size_t sizes[] = {1, 64, 4096, 65536};
    const int kinds[] = {stream, seqpacket, dgram, pipe64k, pipe1m};
    std::vector<double> res[5][4], vcs[5][4];
    for (int r = 0; r < runs; ++r)
        for (int ki = 0; ki < 5; ++ki)
            for (int si = 0; si < 4; ++si) {
                chan c = open_chan(kinds[ki]);
                size_t n = sizes[si];
                std::vector<char> msg(n, 'p');
                long calls = 0;
                for (int i = 0; i < warmup; ++i) {
                    write_all(c.p_w, msg.data(), n, calls);
                    read_all(c.c_r, msg.data(), n);
                }
                usage u0 = get_usage();
                double t0 = now_ns();
                for (int i = 0; i < pairs; ++i) {
                    write_all(c.p_w, msg.data(), n, calls);
                    read_all(c.c_r, msg.data(), n);
                }
                double ns = (now_ns() - t0) / pairs;
                usage u = get_usage() - u0;
                res[ki][si].push_back(ns);
                vcs[ki][si].push_back(u.vcs + u.ics);
                std::fprintf(stderr, "run %d %-9s N %-4zu ns %.1f cs %.0f\n", r + 1,
                             kind_name[kinds[ki]], n, ns, u.vcs + u.ics);
                close_parent_side(c);
                close_child_side(c);
            }
    std::printf("%-9s %-5s %-34s %6s %6s %6s %s\n", "channel", "N", "ns per write+read, per run",
                "median", "min", "max", "switches");
    for (int ki = 0; ki < 5; ++ki)
        for (int si = 0; si < 4; ++si) {
            std::string line;
            char cell[16];
            for (double x : res[ki][si]) {
                std::snprintf(cell, sizeof(cell), "%6.0f ", x);
                line += cell;
            }
            std::printf("%-9s %-5zu %-34s %6.0f %6.0f %6.0f %.0f\n", kind_name[kinds[ki]], sizes[si],
                        line.c_str(), median(res[ki][si]), vmin(res[ki][si]), vmax(res[ki][si]),
                        vmax(vcs[ki][si]));
        }
}

// ---------- Part B and C: throughput and per-call cost ----------

struct tp_config { int kind; int w; int rbuf; };

struct tp_result {
    double gibs, reads_per_write, w_vcs, w_ics, r_vcs, r_ics, w_wall, w_cpu, r_wall, r_cpu;
    bool pinned;
};

static tp_result run_throughput(const tp_config& cf, child_report* rep) {
    chan c = open_chan(cf.kind);
    int sync[2];
    if (pipe(sync) != 0) die("pipe");
    pid_t pid = fork();
    if (pid == 0) {
        pin(cpu_child);
        close_parent_side(c);
        std::vector<char> buf(cf.rbuf, 'r');
        char one = 1;
        if (write(sync[1], &one, 1) != 1) die("sync");
        usage u0 = get_usage();
        long got = 0, reads = 0;
        while (got < total) {
            ssize_t r = read(c.c_r, buf.data(), buf.size());
            if (r <= 0) die("read");
            got += r;
            ++reads;
        }
        rep->t_end = now_ns();
        rep->use = get_usage() - u0;
        rep->reads = reads;
        rep->cpu = sched_getcpu();
        _exit(0);
    }
    close_child_side(c);
    std::vector<char> buf(cf.w, 'w');
    char one;
    if (read(sync[0], &one, 1) != 1) die("sync");
    usage u0 = get_usage();
    double t0 = now_ns();
    long calls = 0;
    for (long sent = 0; sent < total; sent += cf.w)
        write_all(c.p_w, buf.data(), cf.w, calls);
    double t_w = now_ns();
    usage u = get_usage() - u0;
    int p_cpu = sched_getcpu();
    waitpid(pid, nullptr, 0);
    close_parent_side(c);
    close(sync[0]);
    close(sync[1]);
    double secs = (rep->t_end - t0) / 1e9;
    double mibs = double(total) / mib;
    return {double(total) / secs / double(1L << 30), double(rep->reads) / calls,
            u.vcs / mibs, u.ics / mibs, rep->use.vcs / mibs, rep->use.ics / mibs,
            (t_w - t0) / calls, u.cpu_ns / calls, (rep->t_end - t0) / rep->reads,
            rep->use.cpu_ns / rep->reads, p_cpu == cpu_parent && rep->cpu == cpu_child};
}

// Largest datagram one send() accepts on a fresh socketpair, and the errno one byte above.
static void message_limit(int k, long& limit, int& err_above) {
    std::vector<char> buf(mib, 'm');
    long lo = 1, hi = mib;
    auto accepted = [&](long len, int& e) {
        chan c = open_chan(k);
        ssize_t r = send(c.p_w, buf.data(), len, MSG_DONTWAIT);
        e = errno;
        close_parent_side(c);
        close_child_side(c);
        return r == len;
    };
    int e;
    while (lo < hi) {
        long mid = (lo + hi + 1) / 2;
        if (accepted(mid, e)) lo = mid;
        else hi = mid - 1;
    }
    limit = lo;
    accepted(lo + 1, e);
    err_above = e;
}

static const char* size_name(int n) {
    switch (n) {
    case 4096: return "4096";
    case 65536: return "65536";
    case mib: return "1MiB";
    default: return "?";
    }
}

static void series_throughput(child_report* rep) {
    print_header("throughput", true);
    std::printf("parent writes 1 GiB in write(W) calls, child reads with read(R)\n\n");
    const std::vector<tp_config> cfg = {
        {stream, 4096, 4096},     {stream, 4096, mib},     {stream, 65536, 65536},
        {stream, 65536, mib},     {stream, mib, mib},      {seqpacket, 4096, 4096},
        {seqpacket, 65536, 65536}, {seqpacket, mib, mib},  {dgram, 4096, 4096},
        {dgram, 65536, 65536},    {dgram, mib, mib},       {pipe64k, 4096, 4096},
        {pipe64k, 65536, 65536},  {pipe64k, mib, mib},     {pipe1m, 4096, 4096},
        {pipe1m, 65536, 65536},   {pipe1m, mib, mib}};
    std::vector<std::vector<tp_result>> res(cfg.size());
    std::vector<std::string> not_applicable(cfg.size());
    for (size_t i = 0; i < cfg.size(); ++i) {
        if (cfg[i].kind != seqpacket && cfg[i].kind != dgram) continue;
        long limit;
        int e;
        message_limit(cfg[i].kind, limit, e);
        if (cfg[i].w > limit) {
            char text[96];
            std::snprintf(text, sizeof(text), "does not apply: largest message %ld, %ld gives %s",
                          limit, limit + 1, err_name(e));
            not_applicable[i] = text;
        }
    }
    for (int r = 0; r < runs; ++r)
        for (size_t i = 0; i < cfg.size(); ++i) {
            if (!not_applicable[i].empty()) continue;
            tp_result x = run_throughput(cfg[i], rep);
            res[i].push_back(x);
            std::fprintf(stderr, "run %d %-9s W %-5s R %-5s GiB/s %.3f reads/write %.4f"
                         " w_vcs/MiB %.3f w_ics/MiB %.3f r_vcs/MiB %.3f r_ics/MiB %.3f"
                         " w_ns %.0f w_cpu_ns %.0f r_ns %.0f r_cpu_ns %.0f pinned %d\n",
                         r + 1, kind_name[cfg[i].kind], size_name(cfg[i].w), size_name(cfg[i].rbuf),
                         x.gibs, x.reads_per_write, x.w_vcs, x.w_ics, x.r_vcs, x.r_ics, x.w_wall,
                         x.w_cpu, x.r_wall, x.r_cpu, x.pinned);
        }
    std::printf("%-9s %-5s %-5s %-34s %6s %6s %6s\n", "channel", "W", "R", "GiB/s per run",
                "median", "min", "max");
    for (size_t i = 0; i < cfg.size(); ++i) {
        std::printf("%-9s %-5s %-5s ", kind_name[cfg[i].kind], size_name(cfg[i].w),
                    size_name(cfg[i].rbuf));
        if (!not_applicable[i].empty()) {
            std::printf("%s\n", not_applicable[i].c_str());
            continue;
        }
        std::vector<double> v;
        std::string line;
        char cell[16];
        for (auto& x : res[i]) {
            v.push_back(x.gibs);
            std::snprintf(cell, sizeof(cell), "%6.2f ", x.gibs);
            line += cell;
        }
        std::printf("%-34s %6.2f %6.2f %6.2f\n", line.c_str(), median(v), vmin(v), vmax(v));
    }
    auto print_block = [&](const char* title, bool ranges) {
        std::printf("\n%s\n", title);
        std::printf("%-9s %-5s %-5s %13s %11s %11s %11s %11s %s\n", "channel", "W", "R",
                    "reads/write", "wr vcs/MiB", "wr ics/MiB", "rd vcs/MiB", "rd ics/MiB",
                    ranges ? "" : "cpus");
        for (size_t i = 0; i < cfg.size(); ++i) {
            if (!not_applicable[i].empty()) continue;
            std::printf("%-9s %-5s %-5s", kind_name[cfg[i].kind], size_name(cfg[i].w),
                        size_name(cfg[i].rbuf));
            std::vector<double> col[5];
            bool pinned = true;
            for (auto& x : res[i]) {
                col[0].push_back(x.reads_per_write);
                col[1].push_back(x.w_vcs);
                col[2].push_back(x.w_ics);
                col[3].push_back(x.r_vcs);
                col[4].push_back(x.r_ics);
                pinned = pinned && x.pinned;
            }
            for (int j = 0; j < 5; ++j) {
                char cell[32];
                const char* fmt = j == 0 ? (ranges ? "%.3f-%.3f" : "%.3f") : (ranges ? "%.2f-%.2f" : "%.2f");
                if (ranges) std::snprintf(cell, sizeof(cell), fmt, vmin(col[j]), vmax(col[j]));
                else std::snprintf(cell, sizeof(cell), fmt, median(col[j]));
                std::printf(j == 0 ? " %13s" : " %11s", cell);
            }
            std::printf(" %s\n", ranges ? "" : (pinned ? "as pinned" : "MOVED"));
        }
    };
    print_block("reads per write and context switches per MiB, median of 5 runs", false);
    print_block("the same, min-max of 5 runs", true);
    std::printf("\ncost per call in ns: wall = elapsed time / calls, cpu = user+sys time / calls,"
                " median [min-max]\n");
    std::printf("%-9s %-5s %-5s %-18s %-18s %-18s %-18s\n", "channel", "W", "R", "write wall",
                "write cpu", "read wall", "read cpu");
    for (size_t i = 0; i < cfg.size(); ++i) {
        if (!not_applicable[i].empty()) continue;
        std::printf("%-9s %-5s %-5s", kind_name[cfg[i].kind], size_name(cfg[i].w),
                    size_name(cfg[i].rbuf));
        std::vector<double> col[4];
        for (auto& x : res[i]) {
            col[0].push_back(x.w_wall);
            col[1].push_back(x.w_cpu);
            col[2].push_back(x.r_wall);
            col[3].push_back(x.r_cpu);
        }
        for (auto& v : col) {
            char cell[40];
            std::snprintf(cell, sizeof(cell), "%.0f [%.0f-%.0f]", median(v), vmin(v), vmax(v));
            std::printf(" %-18s", cell);
        }
        std::printf("\n");
    }
}

// ---------- Part C: what one writer can queue before EAGAIN ----------

static void series_inflight() {
    std::printf("non-blocking writer, nobody reads: write(W) until it fails, then the reader drains\n");
    std::printf("%-9s %-5s %6s %-20s %9s %9s %6s %9s\n", "channel", "W", "full", "last call",
                "SIOCOUTQ", "inq", "reads", "drained");
    const int kinds[] = {stream, seqpacket, dgram, pipe64k, pipe1m};
    for (int k : kinds)
        for (int w : {4096, 65536}) {
            chan c = open_chan(k);
            fcntl(c.p_w, F_SETFL, O_NONBLOCK);
            fcntl(c.c_r, F_SETFL, O_NONBLOCK);
            std::vector<char> buf(w, 'i');
            int full = 0;
            char last[32];
            for (;;) {
                ssize_t r = write(c.p_w, buf.data(), w);
                if (r == w) {
                    ++full;
                    continue;
                }
                if (r >= 0) {
                    std::snprintf(last, sizeof(last), "partial %zd", r);
                    if (write(c.p_w, buf.data(), w) < 0)
                        std::snprintf(last + std::strlen(last), sizeof(last) - std::strlen(last),
                                      ",%s", err_name(errno));
                } else {
                    std::snprintf(last, sizeof(last), "-1 %s", err_name(errno));
                }
                break;
            }
            int outq = -1, inq = -1;
            if (is_socket(k)) {
                ioctl(c.p_w, SIOCOUTQ, &outq);
                ioctl(c.c_r, SIOCINQ, &inq);
            } else {
                ioctl(c.c_r, FIONREAD, &inq);
            }
            long reads = 0, drained = 0;
            std::vector<char> rbuf(w);
            for (;;) {
                ssize_t r = read(c.c_r, rbuf.data(), rbuf.size());
                if (r <= 0) break;
                ++reads;
                drained += r;
            }
            char outq_text[16];
            if (outq < 0) std::snprintf(outq_text, sizeof(outq_text), "-");
            else std::snprintf(outq_text, sizeof(outq_text), "%d", outq);
            std::printf("%-9s %-5d %6d %-20s %9s %9d %6ld %9ld\n", kind_name[k], w, full, last,
                        outq_text, inq, reads, drained);
            close_parent_side(c);
            close_child_side(c);
        }
}

int main(int argc, char** argv) {
    std::string mode = argc > 1 ? argv[1] : "";
    pin(cpu_parent);
    auto* rep = static_cast<child_report*>(mmap(nullptr, sizeof(child_report),
                                                PROT_READ | PROT_WRITE,
                                                MAP_SHARED | MAP_ANONYMOUS, -1, 0));
    if (rep == MAP_FAILED) die("mmap");
    int sv[2], sndbuf = 0;
    socklen_t len = sizeof(sndbuf);
    socketpair(AF_UNIX, SOCK_STREAM, 0, sv);
    getsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &sndbuf, &len);
    close(sv[0]);
    close(sv[1]);
    chan p = open_chan(pipe64k), p1 = open_chan(pipe1m);
    std::printf("net.core.wmem_default %s, wmem_max %s, rmem_default %s, fs.pipe-max-size %s\n",
                read_line("/proc/sys/net/core/wmem_default").c_str(),
                read_line("/proc/sys/net/core/wmem_max").c_str(),
                read_line("/proc/sys/net/core/rmem_default").c_str(),
                read_line("/proc/sys/fs/pipe-max-size").c_str());
    std::printf("socketpair SO_SNDBUF %d, pipe F_GETPIPE_SZ %d, pipe_1m F_GETPIPE_SZ %d\n", sndbuf,
                fcntl(p.p_w, F_GETPIPE_SZ), fcntl(p1.p_w, F_GETPIPE_SZ));
    close_parent_side(p);
    close_child_side(p);
    close_parent_side(p1);
    close_child_side(p1);
    if (argc > 2 && std::string(argv[2]) == "same") cpu_child = cpu_parent;
    if (mode == "latency") {
        series_latency(rep);
        print_footer();
    } else if (mode == "path") {
        series_path();
        print_footer();
    } else if (mode == "throughput") {
        series_throughput(rep);
        print_footer();
    }
    else if (mode == "inflight") series_inflight();
    else {
        std::fprintf(stderr, "usage: %s latency [same]|path|throughput|inflight\n", argv[0]);
        return 2;
    }
}
```

</details>

### 9.1. Độ trễ một lượt hỏi đáp

Một lượt hỏi đáp có bốn bước: cha ghi N byte, con đọc, con ghi lại N byte, cha đọc. Chương trình chạy 10000 lượt khởi động rồi đo 200000 lượt bằng `CLOCK_MONOTONIC`. Có ba loạt đo. `latency` đặt cha và con trên hai CPU. `latency same` đặt cả hai trên CPU 2. `path` chỉ có một process, gọi `write(N)` rồi `read(N)` trên cùng một kênh 500000 lần. Ở loạt `path` không ai phải ngủ, nên thời gian đo được là độ dài đường đi trong kernel của một lần ghi cộng một lần đọc:

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra ipc_cost.cpp -o ipc_cost
./ipc_cost latency 2>latency_runs.txt
# -> net.core.wmem_default 212992, wmem_max 212992, rmem_default 212992, fs.pipe-max-size 1048576
# -> socketpair SO_SNDBUF 212992, pipe F_GETPIPE_SZ 65536, pipe_1m F_GETPIPE_SZ 1048576
# -> series latency, parent on CPU 2, child on CPU 4, 5 runs per row
# -> load average 1/5/15 min 2.74 3.15 3.68
# -> busy over 1 s before the series: cpu1 6% cpu2 1% cpu3 0% cpu4 1%
# -> round trip = parent write(N) + child read + child write(N) + parent read, 10000 warm-up then 200000 timed
# ->
# -> channel   N     round trip per run (us)            median    min    max
# -> stream    1       4.71   4.77   4.91   4.90   4.98    4.90   4.71   4.98
# -> stream    64      4.71   5.24   4.86   4.89   4.99    4.89   4.71   5.24
# -> stream    4096    6.23   6.53   6.73   6.74   6.98    6.73   6.23   6.98
# -> stream2   1       4.84   5.82   6.00   6.09   6.85    6.00   4.84   6.85
# -> stream2   64      4.73   6.11   6.71   6.54   7.35    6.54   4.73   7.35
# -> stream2   4096    9.12   8.72   9.40   9.60   9.47    9.40   8.72   9.60
# -> seqpacket 1       4.77   6.14   5.49   5.66   5.68    5.66   4.77   6.14
# -> seqpacket 64      4.87   6.14   5.68   5.85   6.00    5.85   4.87   6.14
# -> seqpacket 4096    8.83   8.94   9.01   9.12   9.13    9.01   8.83   9.13
# -> dgram     1       4.87   5.38   5.60   5.59   7.29    5.59   4.87   7.29
# -> dgram     64      4.93   6.80   5.40   6.38   6.03    6.03   4.93   6.80
# -> dgram     4096    9.06   9.11   8.86   9.21   9.24    9.11   8.86   9.24
# -> pipe      1       4.04   4.00   4.06   4.02   3.98    4.02   3.98   4.06
# -> pipe      64      4.08   3.96   4.04   4.01   3.95    4.01   3.95   4.08
# -> pipe      4096    4.60   5.15   4.94   4.95   5.13    4.95   4.60   5.15
# -> pipe_1m   1       4.09   3.97   4.03   4.08   3.96    4.03   3.96   4.09
# -> pipe_1m   64      4.16   4.00   4.08   4.06   3.93    4.06   3.93   4.16
# -> pipe_1m   4096    4.74   4.78   4.99   5.13   5.25    4.99   4.74   5.25
# ->
# -> context switches per round trip, median [min-max] of 5 runs
# -> channel   N     parent voluntary     parent involuntary   child voluntary      child involuntary    cpus
# -> stream    1     1.453 [1.332-1.491]  0.000 [0.000-0.000]  1.327 [1.319-1.363]  0.000 [0.000-0.000]  as pinned
# -> stream    64    1.456 [1.371-1.551]  0.000 [0.000-0.000]  1.338 [1.319-1.436]  0.000 [0.000-0.000]  as pinned
# -> stream    4096  1.971 [1.860-1.987]  0.000 [0.000-0.000]  1.908 [1.663-1.981]  0.000 [0.000-0.000]  as pinned
# -> stream2   1     1.000 [1.000-1.000]  0.000 [0.000-0.000]  1.000 [1.000-1.000]  0.000 [0.000-0.000]  as pinned
# -> stream2   64    1.000 [1.000-1.000]  0.000 [0.000-0.000]  1.000 [1.000-1.000]  0.000 [0.000-0.000]  as pinned
# -> stream2   4096  1.000 [1.000-1.000]  0.000 [0.000-0.000]  1.000 [1.000-1.000]  0.000 [0.000-0.000]  as pinned
# -> seqpacket 1     1.000 [1.000-1.000]  0.000 [0.000-0.000]  1.000 [1.000-1.000]  0.000 [0.000-0.000]  as pinned
# -> seqpacket 64    1.000 [0.999-1.000]  0.000 [0.000-0.000]  1.000 [1.000-1.000]  0.000 [0.000-0.000]  as pinned
# -> seqpacket 4096  1.000 [1.000-1.000]  0.000 [0.000-0.000]  1.000 [1.000-1.000]  0.000 [0.000-0.000]  as pinned
# -> dgram     1     1.000 [1.000-1.000]  0.000 [0.000-0.000]  1.000 [1.000-1.000]  0.000 [0.000-0.000]  as pinned
# -> dgram     64    1.000 [1.000-1.000]  0.000 [0.000-0.000]  1.000 [1.000-1.000]  0.000 [0.000-0.000]  as pinned
# -> dgram     4096  1.000 [1.000-1.000]  0.000 [0.000-0.000]  1.000 [1.000-1.000]  0.000 [0.000-0.000]  as pinned
# -> pipe      1     1.000 [1.000-1.000]  0.000 [0.000-0.000]  1.000 [1.000-1.000]  0.000 [0.000-0.000]  as pinned
# -> pipe      64    1.000 [1.000-1.000]  0.000 [0.000-0.000]  1.000 [1.000-1.000]  0.000 [0.000-0.000]  as pinned
# -> pipe      4096  1.000 [1.000-1.000]  0.000 [0.000-0.000]  1.000 [1.000-1.000]  0.000 [0.000-0.000]  as pinned
# -> pipe_1m   1     1.000 [1.000-1.000]  0.000 [0.000-0.000]  1.000 [1.000-1.000]  0.000 [0.000-0.000]  as pinned
# -> pipe_1m   64    1.000 [1.000-1.000]  0.000 [0.000-0.000]  1.000 [1.000-1.000]  0.000 [0.000-0.000]  as pinned
# -> pipe_1m   4096  1.000 [1.000-1.000]  0.000 [0.000-0.000]  1.000 [1.000-1.000]  0.000 [0.000-0.000]  as pinned
# ->
# -> idle-state entries per round trip (cpuidle stateN/usage), median of 5 runs
# -> channel   N     CPU 2:   POLL    C1E     C6    C10   CPU 4:   POLL    C1E     C6    C10
# -> stream    1             0.680  0.319  0.005  0.008            0.671  0.344  0.003  0.006
# -> stream    64            0.707  0.319  0.003  0.007            0.659  0.333  0.007  0.007
# -> stream    4096          1.863  0.072  0.000  0.001            1.681  0.112  0.001  0.002
# -> stream2   1             0.585  0.726  0.000  0.000            0.575  0.719  0.000  0.000
# -> stream2   64            0.507  0.888  0.000  0.000            0.493  0.888  0.000  0.000
# -> stream2   4096          0.014  1.584  0.000  0.000            0.006  1.621  0.000  0.000
# -> seqpacket 1             0.663  0.560  0.000  0.000            0.654  0.559  0.000  0.000
# -> seqpacket 64            0.615  0.651  0.000  0.000            0.611  0.637  0.000  0.000
# -> seqpacket 4096          0.010  1.555  0.000  0.000            0.010  1.594  0.000  0.000
# -> dgram     1             0.665  0.550  0.000  0.000            0.656  0.546  0.000  0.000
# -> dgram     64            0.601  0.678  0.000  0.000            0.592  0.678  0.000  0.000
# -> dgram     4096          0.006  1.583  0.000  0.000            0.007  1.617  0.000  0.000
# -> pipe      1             0.504  0.562  0.003  0.007            0.627  0.420  0.014  0.005
# -> pipe      64            0.527  0.525  0.004  0.007            0.610  0.451  0.002  0.005
# -> pipe      4096          0.699  0.471  0.000  0.000            0.690  0.465  0.000  0.000
# -> pipe_1m   1             0.516  0.545  0.003  0.007            0.628  0.430  0.002  0.004
# -> pipe_1m   64            0.526  0.548  0.004  0.006            0.622  0.451  0.002  0.004
# -> pipe_1m   4096          0.709  0.478  0.000  0.000            0.699  0.477  0.000  0.000
# ->
# -> load average 1/5/15 min 3.13 3.17 3.63
# -> busy over 1 s after the series: cpu1 4% cpu2 0% cpu3 0% cpu4 0%
```

</details>

<details>
<summary>Output</summary>

```bash
./ipc_cost latency same 2>latency_same_runs.txt
# -> net.core.wmem_default 212992, wmem_max 212992, rmem_default 212992, fs.pipe-max-size 1048576
# -> socketpair SO_SNDBUF 212992, pipe F_GETPIPE_SZ 65536, pipe_1m F_GETPIPE_SZ 1048576
# -> series latency, parent on CPU 2, child on CPU 2, 5 runs per row
# -> load average 1/5/15 min 3.04 3.15 3.62
# -> busy over 1 s before the series: cpu1 5% cpu2 1% cpu3 2% cpu4 0%
# -> round trip = parent write(N) + child read + child write(N) + parent read, 10000 warm-up then 200000 timed
# ->
# -> channel   N     round trip per run (us)            median    min    max
# -> stream    1       3.98   3.94   3.93   3.80   3.87    3.93   3.80   3.98
# -> stream    64      3.94   3.91   3.91   4.16   3.78    3.91   3.78   4.16
# -> stream    4096    4.90   4.73   4.77   4.95   4.73    4.77   4.73   4.95
# -> stream2   1       3.30   3.12   3.10   3.11   3.11    3.11   3.10   3.30
# -> stream2   64      3.30   3.09   3.15   3.10   3.10    3.10   3.09   3.30
# -> stream2   4096    3.97   3.74   3.77   3.68   3.75    3.75   3.68   3.97
# -> seqpacket 1       3.38   3.21   3.16   3.32   3.16    3.21   3.16   3.38
# -> seqpacket 64      3.38   3.18   3.16   3.17   3.12    3.17   3.12   3.38
# -> seqpacket 4096    3.57   3.58   3.54   3.52   3.49    3.54   3.49   3.58
# -> dgram     1       3.43   3.24   3.52   3.20   3.21    3.24   3.20   3.52
# -> dgram     64      3.45   3.23   3.22   3.23   3.19    3.23   3.19   3.45
# -> dgram     4096    3.82   3.59   3.59   3.55   3.55    3.59   3.55   3.82
# -> pipe      1       2.41   2.39   2.39   2.38   2.36    2.39   2.36   2.41
# -> pipe      64      2.41   2.37   2.39   2.37   2.37    2.37   2.37   2.41
# -> pipe      4096    2.52   2.51   2.53   2.46   2.45    2.51   2.45   2.53
# -> pipe_1m   1       2.42   2.39   2.38   2.37   2.38    2.38   2.37   2.42
# -> pipe_1m   64      2.42   2.37   2.38   2.38   2.39    2.38   2.37   2.42
# -> pipe_1m   4096    2.52   2.50   2.45   2.46   2.50    2.50   2.45   2.52
# ->
# -> context switches per round trip, median [min-max] of 5 runs
# -> channel   N     parent voluntary     parent involuntary   child voluntary      child involuntary    cpus
# -> stream    1     1.247 [1.208-1.266]  0.257 [0.216-0.275]  1.253 [1.212-1.271]  0.252 [0.212-0.270]  as pinned
# -> stream    64    1.243 [1.195-1.286]  0.252 [0.203-0.293]  1.247 [1.199-1.289]  0.248 [0.199-0.290]  as pinned
# -> stream    4096  1.331 [1.309-1.357]  0.339 [0.317-0.366]  1.334 [1.313-1.362]  0.335 [0.313-0.361]  as pinned
# -> stream2   1     0.765 [0.755-0.798]  0.235 [0.202-0.245]  0.766 [0.757-0.801]  0.234 [0.199-0.243]  as pinned
# -> stream2   64    0.774 [0.729-0.787]  0.226 [0.213-0.271]  0.777 [0.730-0.791]  0.223 [0.209-0.270]  as pinned
# -> stream2   4096  0.774 [0.751-0.788]  0.226 [0.212-0.249]  0.777 [0.752-0.789]  0.223 [0.211-0.248]  as pinned
# -> seqpacket 1     0.774 [0.763-0.794]  0.226 [0.206-0.237]  0.776 [0.764-0.797]  0.224 [0.203-0.236]  as pinned
# -> seqpacket 64    0.781 [0.765-0.792]  0.219 [0.208-0.235]  0.784 [0.767-0.794]  0.216 [0.206-0.233]  as pinned
# -> seqpacket 4096  0.784 [0.779-0.803]  0.216 [0.197-0.221]  0.785 [0.781-0.804]  0.215 [0.196-0.219]  as pinned
# -> dgram     1     0.773 [0.757-0.791]  0.227 [0.209-0.243]  0.775 [0.758-0.795]  0.225 [0.205-0.242]  as pinned
# -> dgram     64    0.775 [0.759-0.782]  0.225 [0.218-0.241]  0.777 [0.760-0.785]  0.223 [0.215-0.240]  as pinned
# -> dgram     4096  0.777 [0.770-0.807]  0.223 [0.193-0.230]  0.779 [0.771-0.810]  0.221 [0.190-0.229]  as pinned
# -> pipe      1     0.807 [0.797-0.813]  0.193 [0.187-0.203]  0.808 [0.798-0.813]  0.192 [0.187-0.202]  as pinned
# -> pipe      64    0.803 [0.788-0.809]  0.197 [0.191-0.212]  0.803 [0.790-0.810]  0.197 [0.190-0.210]  as pinned
# -> pipe      4096  0.808 [0.778-0.813]  0.192 [0.187-0.222]  0.809 [0.780-0.813]  0.191 [0.187-0.220]  as pinned
# -> pipe_1m   1     0.808 [0.801-0.820]  0.192 [0.180-0.199]  0.809 [0.802-0.823]  0.191 [0.177-0.198]  as pinned
# -> pipe_1m   64    0.802 [0.787-0.808]  0.198 [0.192-0.213]  0.802 [0.789-0.810]  0.198 [0.190-0.211]  as pinned
# -> pipe_1m   4096  0.805 [0.789-0.815]  0.195 [0.185-0.211]  0.806 [0.790-0.816]  0.194 [0.184-0.210]  as pinned
# ->
# -> idle-state entries per round trip (cpuidle stateN/usage), median of 5 runs
# -> channel   N     CPU 2:   POLL    C1E     C6    C10   CPU 2:   POLL    C1E     C6    C10
# -> stream    1             0.000  0.000  0.000  0.000            0.000  0.000  0.000  0.000
# -> stream    64            0.000  0.000  0.000  0.000            0.000  0.000  0.000  0.000
# -> stream    4096          0.000  0.000  0.000  0.000            0.000  0.000  0.000  0.000
# -> stream2   1             0.000  0.000  0.000  0.000            0.000  0.000  0.000  0.000
# -> stream2   64            0.000  0.000  0.000  0.000            0.000  0.000  0.000  0.000
# -> stream2   4096          0.000  0.000  0.000  0.000            0.000  0.000  0.000  0.000
# -> seqpacket 1             0.000  0.000  0.000  0.000            0.000  0.000  0.000  0.000
# -> seqpacket 64            0.000  0.000  0.000  0.000            0.000  0.000  0.000  0.000
# -> seqpacket 4096          0.000  0.000  0.000  0.000            0.000  0.000  0.000  0.000
# -> dgram     1             0.000  0.000  0.000  0.000            0.000  0.000  0.000  0.000
# -> dgram     64            0.000  0.000  0.000  0.000            0.000  0.000  0.000  0.000
# -> dgram     4096          0.000  0.000  0.000  0.000            0.000  0.000  0.000  0.000
# -> pipe      1             0.000  0.000  0.000  0.000            0.000  0.000  0.000  0.000
# -> pipe      64            0.000  0.000  0.000  0.000            0.000  0.000  0.000  0.000
# -> pipe      4096          0.000  0.000  0.000  0.000            0.000  0.000  0.000  0.000
# -> pipe_1m   1             0.000  0.000  0.000  0.000            0.000  0.000  0.000  0.000
# -> pipe_1m   64            0.000  0.000  0.000  0.000            0.000  0.000  0.000  0.000
# -> pipe_1m   4096          0.000  0.000  0.000  0.000            0.000  0.000  0.000  0.000
# ->
# -> load average 1/5/15 min 3.43 3.27 3.63
# -> busy over 1 s after the series: cpu1 5% cpu2 0% cpu3 0% cpu4 2%
```

</details>

<details>
<summary>Output</summary>

```bash
./ipc_cost path 2>path_runs.txt
# -> net.core.wmem_default 212992, wmem_max 212992, rmem_default 212992, fs.pipe-max-size 1048576
# -> socketpair SO_SNDBUF 212992, pipe F_GETPIPE_SZ 65536, pipe_1m F_GETPIPE_SZ 1048576
# -> series path, parent on CPU 2, 5 runs per row
# -> load average 1/5/15 min 3.40 3.26 3.63
# -> busy over 1 s before the series: cpu1 0% cpu2 0% cpu3 4% cpu4 1%
# -> one process on CPU 2: write(N) then read(N) on the same channel, 500000 pairs
# ->
# -> channel   N     ns per write+read, per run         median    min    max switches
# -> stream    1        562    566    570    574    569     569    562    574 4
# -> stream    64       559    565    568    569    568     568    559    569 3
# -> stream    4096     818    851    861    862    863     861    818    863 3
# -> stream    65536   5053   5079   5108   5049   5078    5078   5049   5108 22
# -> seqpacket 1        572    580    580    581    584     580    572    584 4
# -> seqpacket 64       571    579    579    578    579     579    571    579 4
# -> seqpacket 4096     769    780    751    774    775     774    751    780 4
# -> seqpacket 65536   4852   4950   4758   4864   4847    4852   4758   4950 22
# -> dgram     1        611    620    625    618    619     619    611    625 4
# -> dgram     64       613    614    614    615    617     614    613    617 3
# -> dgram     4096     804    808    813    812    817     812    804    817 4
# -> dgram     65536   4871   4896   4868   4875   4895    4875   4868   4896 22
# -> pipe      1        268    270    269    270    270     270    268    270 2
# -> pipe      64       270    271    269    269    271     270    269    271 1
# -> pipe      4096     322    321    319    322    321     321    319    322 2
# -> pipe      65536   5757   5770   5818   5754   5838    5770   5754   5838 25
# -> pipe_1m   1        271    273    294    272    325     273    271    325 2
# -> pipe_1m   64       270    270    271    271    270     270    270    271 2
# -> pipe_1m   4096     324    326    322    321    325     324    321    326 2
# -> pipe_1m   65536   5747   5764   5728   5731   5766    5747   5728   5766 24
# ->
# -> load average 1/5/15 min 3.16 3.23 3.58
# -> busy over 1 s after the series: cpu1 1% cpu2 0% cpu3 5% cpu4 4%
```

</details>

Bảng dưới đây gom các trung vị với N = 64 và N = 4096. Số của loạt hai CPU dao động tới 2.6 µs giữa các lần chạy, nên chỉ ghi tới 0.1 µs. Kênh `stream2` có cùng đường đi với `stream`. Cột cuối lấy từ loạt hai CPU, N = 64:

<div align="center">

| Kênh | Hai CPU, 64 B (µs) | Một CPU, 64 B (µs) | Ghi + đọc, 64 B (ns) | Hai CPU, 4096 B (µs) | Lần ngủ mỗi lượt, cha / con |
|:---|---:|---:|---:|---:|:---|
| `stream` | 4.9 | 3.91 | 568 | 6.7 | 1.456 / 1.338 |
| `stream2` | 6.5 | 3.10 | 568 | 9.4 | 1.000 / 1.000 |
| `seqpacket` | 5.9 | 3.17 | 579 | 9.0 | 1.000 / 1.000 |
| `dgram` | 6.0 | 3.23 | 614 | 9.1 | 1.000 / 1.000 |
| `pipe` | 4.0 | 2.37 | 270 | 5.0 | 1.000 / 1.000 |
| `pipe_1m` | 4.1 | 2.38 | 270 | 5.0 | 1.000 / 1.000 |

</div>

Chương trình dưới đây tính các hiệu và tỉ số dùng trong mục 9.1 và 9.2, từ dòng kết quả của từng lần chạy mà `ipc_cost` ghi ra stderr. Hiệu giữa hai dòng ghép lần chạy thứ k của hai dòng, vì cả hai thuộc cùng vòng thứ k của vòng lặp ngoài, chạy gần nhau về thời gian, nên chịu tải nền gần như nhau:

<details>
<summary>Code</summary>

```bash
cat > derive.py <<'PY'
# Derived numbers from the per-run lines that ipc_cost writes to stderr.
# Usage: python3 derive.py latency_runs.txt latency_same_runs.txt path_runs.txt throughput_runs.txt
import statistics, sys
from collections import defaultdict

def runs(path):
    for line in open(path):
        f = line.split()
        yield f[2], dict(zip(f[3::2], f[4::2]))

def m(v):
    return f"{statistics.median(v):6.2f} [{min(v):.2f}, {max(v):.2f}]"

def table(path, key):
    t = defaultdict(list)
    for ch, d in runs(path):
        t[ch, d["N"]].append(float(d[key]))
    return t

lat, same, path = table(sys.argv[1], "rt_us"), table(sys.argv[2], "rt_us"), table(sys.argv[3], "ns")
sizes = ("1", "64", "4096")
print("A1 round trip minus pipe round trip, same run index, us")
for ch in ("stream", "stream2", "seqpacket", "dgram"):
    print(f"  {ch:<9}", "  ".join(f"N {n:<4} {m([a - b for a, b in zip(lat[ch, n], lat['pipe', n])])}" for n in sizes))
print("A2 one CPU: switch part = (round trip - 2 x write+read path) / 2, us, medians")
print("   two CPUs: extra over one CPU = round trip(2 CPUs) - round trip(1 CPU), us, medians")
for ch in ("stream", "stream2", "seqpacket", "dgram", "pipe", "pipe_1m"):
    pch = "stream" if ch == "stream2" else ch
    cells = []
    for n in sizes:
        rt1, p, rt2 = statistics.median(same[ch, n]), statistics.median(path[pch, n]) / 1e3, statistics.median(lat[ch, n])
        cells.append(f"N {n:<4} path {p:5.3f} switch {(rt1 - 2 * p) / 2:5.3f} extra {rt2 - rt1:5.3f}")
    print(f"  {ch:<9}", "  ".join(cells))

tp = defaultdict(list)
for ch, d in runs(sys.argv[4]):
    tp[ch, d["W"], d["R"]].append({k: float(v) for k, v in d.items() if k not in ("W", "R")})
size = {"4096": 4096, "65536": 65536, "1MiB": 1 << 20}
print("B1 throughput ratio to pipe (64 KiB) with the same W, same run index")
for ch in ("stream", "seqpacket", "dgram", "pipe_1m"):
    cells = [f"W {w:<5} {m([x['GiB/s'] / y['GiB/s'] for x, y in zip(tp[ch, w, w], tp['pipe', w, w])])}"
             for w in size if (ch, w, w) in tp]
    print(f"  {ch:<9}", "  ".join(cells))
print("B2 CPU ns per KiB moved (cpu ns per call / KiB per call), and the one-CPU rate:")
print("   W / (write+read path of W bytes on one CPU, path series), GiB/s, against the two-CPU median")
for (ch, w, r), rows in tp.items():
    kib = size[w] / 1024
    wr = [x["w_cpu_ns"] / kib for x in rows]
    rd = [x["r_cpu_ns"] * x["reads/write"] / kib for x in rows]
    got = statistics.median([x["GiB/s"] for x in rows])
    one = ""
    if (ch, str(size[w])) in path:
        rate = size[w] / statistics.median(path[ch, str(size[w])]) * 1e9 / 2**30
        one = f" one CPU {rate:5.2f} two CPUs {got:5.2f} ratio {got / rate:4.2f}"
    print(f"  {ch:<9} W {w:<5} R {r:<5} wr {m(wr)} rd {m(rd)}{one}")
PY
```

</details>

<details>
<summary>Output</summary>

```bash
python3 derive.py latency_runs.txt latency_same_runs.txt path_runs.txt throughput_runs.txt
# -> A1 round trip minus pipe round trip, same run index, us
# ->   stream    N 1      0.84 [0.67, 1.00]  N 64     0.88 [0.63, 1.29]  N 4096   1.79 [1.38, 1.84]
# ->   stream2   N 1      1.94 [0.80, 2.87]  N 64     2.53 [0.66, 3.41]  N 4096   4.46 [3.57, 4.64]
# ->   seqpacket N 1      1.64 [0.73, 2.14]  N 64     1.84 [0.80, 2.19]  N 4096   4.07 [3.80, 4.23]
# ->   dgram     N 1      1.54 [0.83, 3.32]  N 64     2.09 [0.85, 2.84]  N 4096   4.11 [3.92, 4.46]
# -> A2 one CPU: switch part = (round trip - 2 x write+read path) / 2, us, medians
# ->    two CPUs: extra over one CPU = round trip(2 CPUs) - round trip(1 CPU), us, medians
# ->   stream    N 1    path 0.569 switch 1.395 extra 0.971  N 64   path 0.568 switch 1.390 extra 0.970  N 4096 path 0.861 switch 1.523 extra 1.965
# ->   stream2   N 1    path 0.569 switch 0.988 extra 2.887  N 64   path 0.568 switch 0.983 extra 3.442  N 4096 path 0.861 switch 1.012 extra 5.658
# ->   seqpacket N 1    path 0.580 switch 1.027 extra 2.443  N 64   path 0.579 switch 1.007 extra 2.677  N 4096 path 0.774 switch 0.995 extra 5.474
# ->   dgram     N 1    path 0.619 switch 1.001 extra 2.347  N 64   path 0.614 switch 1.003 extra 2.800  N 4096 path 0.812 switch 0.982 extra 5.524
# ->   pipe      N 1    path 0.270 switch 0.926 extra 1.626  N 64   path 0.270 switch 0.915 extra 1.639  N 4096 path 0.321 switch 0.932 extra 2.447
# ->   pipe_1m   N 1    path 0.273 switch 0.918 extra 1.648  N 64   path 0.270 switch 0.921 extra 1.676  N 4096 path 0.324 switch 0.926 extra 2.487
# -> B1 throughput ratio to pipe (64 KiB) with the same W, same run index
# ->   stream    W 4096    0.79 [0.76, 0.79]  W 65536   3.10 [2.82, 3.22]  W 1MiB    3.83 [3.31, 3.91]
# ->   seqpacket W 4096    0.94 [0.89, 0.94]  W 65536   3.08 [2.42, 3.22]
# ->   dgram     W 4096    0.94 [0.88, 0.94]  W 65536   3.03 [2.43, 3.19]
# ->   pipe_1m   W 4096    1.13 [1.13, 1.14]  W 65536   1.38 [1.28, 1.48]  W 1MiB    1.44 [1.30, 1.64]
# -> B2 CPU ns per KiB moved (cpu ns per call / KiB per call), and the one-CPU rate:
# ->    W / (write+read path of W bytes on one CPU, path series), GiB/s, against the two-CPU median
# ->   stream    W 4096  R 4096  wr 165.75 [165.50, 177.00] rd 231.00 [224.75, 233.00] one CPU  4.43 two CPUs  4.05 ratio 0.92
# ->   stream    W 4096  R 1MiB  wr 174.75 [171.75, 192.75] rd 199.99 [194.11, 201.22] one CPU  4.43 two CPUs  4.66 ratio 1.05
# ->   stream    W 65536 R 65536 wr  70.31 [68.48, 72.14] rd  72.15 [68.45, 73.38] one CPU 12.02 two CPUs 13.11 ratio 1.09
# ->   stream    W 65536 R 1MiB  wr  69.77 [69.08, 70.62] rd  71.99 [70.64, 73.71] one CPU 12.02 two CPUs 13.11 ratio 1.09
# ->   stream    W 1MiB  R 1MiB  wr  65.33 [64.09, 65.54] rd  64.46 [63.68, 64.85]
# ->   seqpacket W 4096  R 4096  wr 175.25 [173.50, 196.75] rd 197.00 [192.25, 201.75] one CPU  4.93 two CPUs  4.84 ratio 0.98
# ->   seqpacket W 65536 R 65536 wr  71.31 [69.45, 93.02] rd  67.17 [63.55, 74.06] one CPU 12.58 two CPUs 13.37 ratio 1.06
# ->   dgram     W 4096  R 4096  wr 184.00 [180.00, 211.25] rd 196.50 [191.75, 211.25] one CPU  4.70 two CPUs  4.85 ratio 1.03
# ->   dgram     W 65536 R 65536 wr  72.61 [68.94, 92.88] rd  67.70 [63.22, 73.47] one CPU 12.52 two CPUs 13.13 ratio 1.05
# ->   pipe      W 4096  R 4096  wr 184.00 [180.75, 184.50] rd 184.50 [181.00, 184.75] one CPU 11.87 two CPUs  5.17 ratio 0.44
# ->   pipe      W 65536 R 65536 wr 111.67 [107.45, 126.19] rd 139.20 [130.73, 142.92] one CPU 10.58 two CPUs  4.23 ratio 0.40
# ->   pipe      W 1MiB  R 1MiB  wr  92.64 [80.38, 94.22] rd 124.77 [121.92, 129.02]
# ->   pipe_1m   W 4096  R 4096  wr 162.25 [159.50, 163.25] rd 162.75 [160.00, 163.75] one CPU 11.78 two CPUs  5.86 ratio 0.50
# ->   pipe_1m   W 65536 R 65536 wr 158.50 [151.62, 176.25] rd 158.52 [151.70, 176.42] one CPU 10.62 two CPUs  6.01 ratio 0.57
# ->   pipe_1m   W 1MiB  R 1MiB  wr 118.27 [106.50, 143.37] rd 128.93 [115.10, 147.16]
```

</details>

**Trên một CPU, một lượt là hai đường đi cộng hai lần chuyển process.** Khi cha và con chung CPU 2, CPU không lúc nào nghỉ: mọi cột trạng thái nghỉ của loạt `same` bằng 0. Thời gian một lượt khi đó tách được thành hai phần. Phần thứ nhất là hai lần ghi + đọc, đo bằng loạt `path`. Phần còn lại là hai lần một process ngủ, CPU chuyển sang process kia rồi quay lại:

$$t_{\text{switch}} = \frac{t_{\text{1cpu}} - 2\,t_{\text{path}}}{2}$$

Ở đây $t_{\text{1cpu}}$ là thời gian một lượt khi hai process chung một CPU, $t_{\text{path}}$ là thời gian một lần ghi + đọc của loạt `path`. Khối A2 của output trên cho $t_{\text{switch}}$ bằng 0.91-0.93 µs với hai pipe, và 0.98-1.03 µs với `stream2`, `seqpacket`, `dgram`, ở mọi N. Phần chuyển process gần như bằng nhau với mọi kênh. Khoảng cách giữa socket và pipe trên một CPU nằm ở đường đi: 568-619 ns cho một lần ghi + đọc socket 1 hay 64 byte, so với 270 ns của pipe.

**Đường đi của Unix socket dài gấp đôi pipe.** Theo source, mỗi message trên socket cấp một skb, có tính vào memory cgroup vì cờ `GFP_KERNEL_ACCOUNT` (mục 4.2). Bên ghi khóa socket bên kia để nối skb rồi gọi `sk_data_ready`. Bên đọc giữ `u->iolock`, khóa socket của mình, chép, gỡ và giải phóng skb ([af_unix.c L2663-L2808](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2663-L2808)). Giải phóng skb gọi `sock_wfree`, hàm này gọi `sk_write_space` của bên ghi ([net/core/sock.c L2457-L2490](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L2457-L2490)), và với Unix socket đó là `unix_write_space` ([af_unix.c L980](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L980)). Pipe ghi vào trang hiện tại dưới một mutex ([fs/pipe.c L465-L597](https://github.com/torvalds/linux/blob/v6.8/fs/pipe.c#L465-L597)) và đọc dưới chính mutex đó ([L274-L409](https://github.com/torvalds/linux/blob/v6.8/fs/pipe.c#L274-L409)). Message 1 tới 64 byte không cần cấp trang mới. Trang mà lần đọc trả lại được giữ trong `pipe->tmp_page` ([L125-L139](https://github.com/torvalds/linux/blob/v6.8/fs/pipe.c#L125-L139)), và lần ghi sau lấy lại chính trang đó ([L519-L529](https://github.com/torvalds/linux/blob/v6.8/fs/pipe.c#L519-L529)).

**Socket stream đánh thức thừa bên đọc.** Ở loạt hai CPU, mọi kênh trừ `stream` có đúng 1.000 lần ngủ mỗi bên mỗi lượt: mỗi bên ngủ một lần trong `read()` trong lúc bên kia làm việc. Dòng `stream` có 1.45 lần ở cha và 1.33 lần ở con với N ≤ 64, gần 2 lần với N = 4096. Lần ngủ thừa đến từ bước 5 của mục 4.1:

1. Con đọc yêu cầu và giải phóng skb. skb này tính cho socket của cha, nên `sock_wfree` gọi `unix_write_space` trên socket của cha.
2. `unix_write_space` đánh thức hàng chờ của socket đó với sự kiện `EPOLLOUT` ([af_unix.c L541-L554](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L541-L554)).
3. Cha đang ngủ trên chính hàng chờ ấy, trong `read()`. Bên đọc stream chờ bằng `DEFINE_WAIT` và `prepare_to_wait` ([unix_stream_data_wait L2491-L2527](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2491-L2527)). `DEFINE_WAIT` gắn hàm đánh thức `autoremove_wake_function` ([wait.h L1207](https://github.com/torvalds/linux/blob/v6.8/include/linux/wait.h#L1207)), và hàm này đánh thức process mà không xét loại sự kiện ([kernel/sched/wait.c L382-L390](https://github.com/torvalds/linux/blob/v6.8/kernel/sched/wait.c#L382-L390), [core.c L7055-L7060](https://github.com/torvalds/linux/blob/v6.8/kernel/sched/core.c#L7055-L7060)).
4. Cha thức dậy, thấy hàng đợi chưa đổi, và ngủ lại. Đó là một lần ngủ thêm.

Bên nhận datagram và seqpacket cũng chờ trên hàng chờ đó, nhưng qua `receiver_wake_function`. Hàm này bỏ qua mọi lần đánh thức không có `EPOLLIN` hay `EPOLLERR` ([net/core/datagram.c L74-L94](https://github.com/torvalds/linux/blob/v6.8/net/core/datagram.c#L74-L94)). Lần đánh thức thừa chỉ xảy ra khi cha đã ngủ lúc con giải phóng skb, nên số lần thừa mỗi lượt nằm giữa 0 và 1. Dòng `stream2` kiểm lời giải thích này. Mỗi chiều có socketpair riêng, nên không bên đọc nào ngủ trên hàng chờ mà `unix_write_space` đánh thức, và kết quả là đúng 1.000 lần ngủ mỗi lượt. Trên một CPU, lần đánh thức thừa là một lần chuyển process thật, nên $t_{\text{switch}}$ của `stream` là 1.39-1.52 µs thay vì khoảng 1 µs.

**Trên hai CPU, mỗi message phải đánh thức một CPU đang nghỉ.** Hiệu giữa loạt hai CPU và loạt một CPU là cột `extra` của khối A2. Khi N ≤ 64, hiệu này là 1.6-1.7 µs với hai pipe, và 2.3-3.4 µs với `stream2`, `seqpacket`, `dgram`. Ở N = 4096, hiệu này là 2.4-2.5 µs với pipe và 5.5-5.7 µs với ba kênh socket đó. Khi process bên kia ngủ, CPU của nó vào trạng thái nghỉ. Mỗi CPU vào trạng thái nghỉ 1.0-1.9 lần mỗi lượt, gần như chỉ ở POLL và C1E, cùng bậc với số lần ngủ 1.0-2.0 của process trên CPU đó. Ở 4096 byte, các dòng `stream2`, `seqpacket` và `dgram` vào C1E khoảng 1.6 lần mỗi lượt trên mỗi CPU và gần như không vào POLL, còn pipe vào C1E 0.47 lần và POLL 0.7 lần.

**Trên hai CPU, trung vị của `stream` thấp nhất trong các kênh socket dù nó ngủ nhiều nhất.** Ở N = 64, trung vị của `stream` là 4.9 µs, của các kênh socket khác 5.9-6.5 µs. Trên một CPU thì ngược lại, 3.9 so với 3.1-3.2 µs, nên lần đánh thức thừa tự nó vẫn tốn thời gian. Khác biệt này chỉ đúng với trung vị: ở N ≤ 64, lần chạy đầu của mọi kênh socket đều mất 4.7-4.9 µs, và từ lần thứ hai các kênh trừ `stream` mới chậm đi. Trạng thái nghỉ cũng khác: ở N = 64, CPU 2 của `stream` vào POLL 0.7 lần và C1E 0.3 lần mỗi lượt, của `stream2` là 0.5 và 0.9 lần. Lab này không giải thích vì sao phần đánh thức của socket dài hơn của pipe 1-3 µs, cũng không giải thích mẫu theo lần chạy này.

> **Với hỏi đáp nhỏ, giữa socket stream và pipe, chỗ đặt hai process ảnh hưởng nhiều hơn loại kênh.** Pipe 64 byte mất 4.0 µs trên hai CPU và 2.4 µs trên một CPU, hiệu 1.6 µs. Socket stream chỉ chậm hơn pipe khoảng 0.9 µs trên hai CPU (0.6-1.3 µs qua 5 lần chạy, khối A1). Seqpacket và datagram chậm hơn pipe 1.8-2.1 µs ở 64 byte (trung vị) và khoảng 4 µs ở 4096 byte.

### 9.2. Băng thông theo cỡ ghi

Loạt `throughput` cho cha ghi 1 GiB bằng các lần `write(W)`, con đọc bằng `read(R)` tới khi đủ 1 GiB. Thời gian tính từ lần ghi đầu của cha tới lần đọc cuối của con. Con đếm số lần `read()`, và mỗi bên đọc `getrusage` quanh vòng của mình. Bảng cuối của output chia thời gian thật (wall) và thời gian CPU (user + sys) của mỗi bên cho số lần gọi:

<details>
<summary>Output</summary>

```bash
./ipc_cost throughput 2>throughput_runs.txt
# -> net.core.wmem_default 212992, wmem_max 212992, rmem_default 212992, fs.pipe-max-size 1048576
# -> socketpair SO_SNDBUF 212992, pipe F_GETPIPE_SZ 65536, pipe_1m F_GETPIPE_SZ 1048576
# -> series throughput, parent on CPU 2, child on CPU 4, 5 runs per row
# -> load average 1/5/15 min 3.23 3.24 3.58
# -> busy over 1 s before the series: cpu1 2% cpu2 1% cpu3 1% cpu4 1%
# -> parent writes 1 GiB in write(W) calls, child reads with read(R)
# ->
# -> channel   W     R     GiB/s per run                      median    min    max
# -> stream    4096  4096    4.17   3.91   4.08   4.05   4.01    4.05   3.91   4.17
# -> stream    4096  1MiB    4.84   4.64   4.66   4.71   4.62    4.66   4.62   4.84
# -> stream    65536 65536  13.86  13.11  13.61  12.27  12.89   13.11  12.27  13.86
# -> stream    65536 1MiB   13.32  12.99  13.39  13.11  11.61   13.11  11.61  13.39
# -> stream    1MiB  1MiB   14.79  14.59  14.61  14.59  14.54   14.59  14.54  14.79
# -> seqpacket 4096  4096    4.96   4.57   4.84   4.78   4.87    4.84   4.57   4.96
# -> seqpacket 65536 65536  13.73  10.25  13.62  13.37  12.83   13.37  10.25  13.73
# -> seqpacket 1MiB  1MiB  does not apply: largest message 212960, 212961 gives EMSGSIZE
# -> dgram     4096  4096    4.97   4.52   4.85   4.85   4.73    4.85   4.52   4.97
# -> dgram     65536 65536  13.83  10.26  13.50  13.13  12.96   13.13  10.26  13.83
# -> dgram     1MiB  1MiB  does not apply: largest message 212960, 212961 gives EMSGSIZE
# -> pipe      4096  4096    5.27   5.16   5.17   5.16   5.17    5.17   5.16   5.27
# -> pipe      65536 65536   4.56   4.23   4.23   4.35   4.06    4.23   4.06   4.56
# -> pipe      1MiB  1MiB    3.83   3.81   4.42   4.17   3.72    3.83   3.72   4.42
# -> pipe_1m   4096  4096    5.96   5.89   5.86   5.86   5.83    5.86   5.83   5.96
# -> pipe_1m   65536 65536   6.29   5.41   5.63   6.07   6.01    6.01   5.41   6.29
# -> pipe_1m   1MiB  1MiB    6.29   5.61   5.73   5.99   4.94    5.73   4.94   6.29
# ->
# -> reads per write and context switches per MiB, median of 5 runs
# -> channel   W     R       reads/write  wr vcs/MiB  wr ics/MiB  rd vcs/MiB  rd ics/MiB cpus
# -> stream    4096  4096          1.000        2.32        0.00        0.13        0.00 as pinned
# -> stream    4096  1MiB          0.004        1.01        0.00        0.13        0.00 as pinned
# -> stream    65536 65536         1.003        0.14        0.00        0.12        0.00 as pinned
# -> stream    65536 1MiB          0.073        0.25        0.00        0.23        0.00 as pinned
# -> stream    1MiB  1MiB          3.025        0.00        0.00        0.67        0.00 as pinned
# -> seqpacket 4096  4096          1.000        1.42        0.00        0.02        0.00 as pinned
# -> seqpacket 65536 65536         1.000        0.00        0.00        4.40        0.00 as pinned
# -> dgram     4096  4096          1.000        0.85        0.00        0.01        0.00 as pinned
# -> dgram     65536 65536         1.000        0.00        0.00        4.25        0.00 as pinned
# -> pipe      4096  4096          1.000        0.25        0.00        0.00        0.00 as pinned
# -> pipe      65536 65536         1.000       10.68        0.00       10.68        0.00 as pinned
# -> pipe      1MiB  1MiB         16.000       15.99        0.00       15.98        0.00 as pinned
# -> pipe_1m   4096  4096          1.000        0.31        0.00        0.00        0.00 as pinned
# -> pipe_1m   65536 65536         1.000        0.00        0.00        0.00        0.00 as pinned
# -> pipe_1m   1MiB  1MiB          1.000        0.53        0.00        0.53        0.00 as pinned
# ->
# -> the same, min-max of 5 runs
# -> channel   W     R       reads/write  wr vcs/MiB  wr ics/MiB  rd vcs/MiB  rd ics/MiB 
# -> stream    4096  4096    1.000-1.000   1.72-2.40   0.00-0.00   0.13-0.15   0.00-0.00 
# -> stream    4096  1MiB    0.004-0.005   0.31-1.13   0.00-0.00   0.13-0.16   0.00-0.00 
# -> stream    65536 65536   1.002-1.006   0.02-0.21   0.00-0.00   0.08-0.22   0.00-0.00 
# -> stream    65536 1MiB    0.068-0.082   0.11-0.31   0.00-0.00   0.17-0.30   0.00-0.00 
# -> stream    1MiB  1MiB    2.689-3.427   0.00-0.03   0.00-0.00   0.55-0.81   0.00-0.00 
# -> seqpacket 4096  4096    1.000-1.000   0.36-1.51   0.00-0.00   0.01-0.02   0.00-0.00 
# -> seqpacket 65536 65536   1.000-1.000   0.00-0.00   0.00-0.00  3.55-12.47   0.00-0.00 
# -> dgram     4096  4096    1.000-1.000   0.00-0.93   0.00-0.00   0.00-0.02   0.00-0.00 
# -> dgram     65536 65536   1.000-1.000   0.00-0.00   0.00-0.00  3.22-12.92   0.00-0.00 
# -> pipe      4096  4096    1.000-1.000   0.19-0.28   0.00-0.00   0.00-0.02   0.00-0.00 
# -> pipe      65536 65536   1.000-1.000 10.02-12.37   0.00-0.00 10.02-12.38   0.00-0.00 
# -> pipe      1MiB  1MiB  16.000-16.000 15.98-16.00   0.00-0.00 15.96-15.99   0.00-0.00 
# -> pipe_1m   4096  4096    1.000-1.000   0.17-0.38   0.00-0.00   0.00-0.00   0.00-0.00 
# -> pipe_1m   65536 65536   1.000-1.000   0.00-0.01   0.00-0.00   0.00-0.01   0.00-0.00 
# -> pipe_1m   1MiB  1MiB    1.000-1.000   0.16-0.61   0.00-0.00   0.16-0.61   0.00-0.00 
# ->
# -> cost per call in ns: wall = elapsed time / calls, cpu = user+sys time / calls, median [min-max]
# -> channel   W     R     write wall         write cpu          read wall          read cpu          
# -> stream    4096  4096  941 [915-976]      663 [662-708]      941 [915-976]      924 [899-932]     
# -> stream    4096  1MiB  818 [788-826]      699 [687-771]      199229 [164123-206564] 195114 [160978-200869]
# -> stream    65536 65536 4656 [4402-4973]   4500 [4383-4617]   4639 [4393-4946]   4600 [4370-4683]  
# -> stream    65536 1MiB  4654 [4557-5257]   4465 [4421-4520]   66731 [55742-72330] 64885 [55134-66288]
# -> stream    1MiB  1MiB  66916 [66002-67135] 66895 [65624-67109] 22090 [19530-24895] 21819 [19252-24641]
# -> seqpacket 4096  4096  789 [769-835]      701 [694-787]      789 [769-835]      788 [769-807]     
# -> seqpacket 65536 65536 4564 [4446-5953]   4564 [4445-5953]   4565 [4447-5954]   4299 [4067-4740]  
# -> dgram     4096  4096  786 [767-845]      736 [720-845]      786 [767-845]      786 [767-845]     
# -> dgram     65536 65536 4647 [4412-5946]   4647 [4412-5944]   4648 [4412-5946]   4333 [4046-4702]  
# -> pipe      4096  4096  738 [724-740]      736 [723-738]      738 [724-740]      738 [724-739]     
# -> pipe      65536 65536 14420 [13383-15026] 7147 [6877-8076]   14421 [13384-15027] 8909 [8367-9147]  
# -> pipe      1MiB  1MiB  255171 [221144-262211] 94865 [82309-96482] 15953 [13823-16389] 7985 [7803-8257]  
# -> pipe_1m   4096  4096  651 [640-654]      649 [638-653]      651 [640-655]      651 [640-655]     
# -> pipe_1m   65536 65536 10144 [9705-11286] 10144 [9704-11280] 10151 [9711-11292] 10145 [9709-11291]
# -> pipe_1m   1MiB  1MiB  170378 [155292-197385] 121113 [109051-146808] 170474 [155379-197500] 132021 [117859-150693]
# ->
# -> load average 1/5/15 min 3.40 3.28 3.59
# -> busy over 1 s after the series: cpu1 5% cpu2 2% cpu3 2% cpu4 2%
```

</details>

Bảng dưới đây gom trung vị của các dòng có R = W, đơn vị GiB/s:

<div align="center">

| Kênh | W = 4096 | W = 65536 | W = 1 MiB |
|:---|---:|---:|---:|
| `stream` | 4.05 | 13.11 | 14.59 |
| `seqpacket` | 4.84 | 13.37 | không áp dụng |
| `dgram` | 4.85 | 13.13 | không áp dụng |
| `pipe` | 5.17 | 4.23 | 3.83 |
| `pipe_1m` | 5.86 | 6.01 | 5.73 |

</div>

Seqpacket và datagram không gửi được message 1 MiB: message lớn nhất là 212960 byte (mục 3.3). Từ 64 KiB trở lên, socket chuyển gấp khoảng 3 lần pipe mặc định. Khối B1 cho tỉ số stream / pipe khoảng 3.1 ở 64 KiB (2.8-3.2 qua 5 lần chạy) và 3.8 ở 1 MiB (3.3-3.9). So với pipe 1 MiB, trung vị của stream vẫn gấp 13.11 / 6.01 ≈ 2.2 lần. Ở 4 KiB thì ngược lại: pipe nhanh nhất, và socket chỉ đạt 0.8-0.9 lần pipe.

**Bên ghi và bên đọc socket chép cùng lúc.** `unix_stream_sendmsg` chép vào skb mới của chính nó trước khi khóa bất cứ gì của bên nhận ([af_unix.c L2261](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2261)). Nó chỉ giữ `unix_state_lock(other)` trong lúc nối skb vào hàng đợi ([L2268-L2277](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2268-L2277)). Bên đọc chép dưới `u->iolock` của chính nó ([L2663](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2663)), trong `unix_stream_read_actor` ([L2844-L2853](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2844-L2853)). Trong cả `unix_stream_sendmsg` ([L2175-L2305](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2175-L2305)), bên ghi không lấy `u->iolock` của bên đọc. Bộ đệm gửi chứa tới 7 skb của các lần ghi 64 KiB (bảng cuối mục này), nên hai bên hiếm khi phải chờ nhau. Ở 64 KiB, mỗi bên chỉ ngủ 0.12-0.14 lần mỗi MiB.

**Hai bên của pipe chép lần lượt.** `pipe_write` giữ `pipe->mutex` trong lúc chép vào trang ([fs/pipe.c L465-L597](https://github.com/torvalds/linux/blob/v6.8/fs/pipe.c#L465-L597)), `pipe_read` giữ cùng mutex trong lúc chép ra ([L274-L409](https://github.com/torvalds/linux/blob/v6.8/fs/pipe.c#L274-L409)). Với W = 64 KiB, bên ghi pipe 1 MiB gần như không ngủ: trung vị 0.00, tối đa 0.01 lần mỗi MiB qua 5 lần chạy. Vậy mà ở cả hai bên, CPU mỗi lần gọi bằng thời gian thật mỗi lần gọi: 10144 ns cho 64 KiB. Hai CPU bận 100 % mà chỉ chuyển được 6.01 GiB/s. Theo source, bên chờ mutex không ngủ mà quay vòng: `mutex_lock` quay trong `mutex_spin_on_owner` khi chủ của mutex đang chạy trên CPU khác ([kernel/locking/mutex.c L351-L386](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/mutex.c#L351-L386)), và kernel đo bật `CONFIG_MUTEX_SPIN_ON_OWNER` (khối đầu mục 9).

Bảng dưới đây so tốc độ trên hai CPU với tốc độ trên một CPU. Tốc độ một CPU lấy từ loạt `path`: một process ghi rồi đọc W byte, nên tốc độ bằng W chia thời gian một lần ghi + đọc. Ví dụ với stream, 65536 byte / 5078 ns = 12.02 GiB/s (khối B2):

<div align="center">

| Kênh, W = 65536 | Một CPU (GiB/s) | Hai CPU (GiB/s) | Hai CPU / một CPU |
|:---|---:|---:|---:|
| `stream` | 12.02 | 13.11 | 1.09 |
| `seqpacket` | 12.58 | 13.37 | 1.06 |
| `dgram` | 12.52 | 13.13 | 1.05 |
| `pipe` | 10.58 | 4.23 | 0.40 |
| `pipe_1m` | 10.62 | 6.01 | 0.57 |

</div>

Socket trên hai CPU chỉ nhanh hơn trên một CPU 5-9 %. Mỗi bên stream tốn 4500-4600 ns CPU cho 64 KiB. Trên một CPU, một lần ghi cộng một lần đọc chỉ tốn 5078 ns, tức khoảng 5078 / 2 ≈ 2540 ns mỗi lần chép. Vậy trên hai CPU, mỗi lần chép tốn CPU gấp khoảng 4500 / 2540 ≈ 1.8 lần. Lab này không đo nguyên nhân của phần tăng đó. Pipe trên hai CPU còn chậm hơn trên một CPU, vì hai lần chép vẫn lần lượt.

**Pipe 64 KiB còn bắt bên ghi ngủ ở mỗi khối.** Với W = 65536, một lần ghi lấp đủ 16 ô của pipe, và lần ghi sau thấy pipe đầy nên ngủ ([fs/pipe.c L563-L589](https://github.com/torvalds/linux/blob/v6.8/fs/pipe.c#L563-L589)). Bên đọc đọc từ pipe đầy thì đánh thức bên ghi sau khi đọc xong ([L284](https://github.com/torvalds/linux/blob/v6.8/fs/pipe.c#L284), [L411-L412](https://github.com/torvalds/linux/blob/v6.8/fs/pipe.c#L411-L412)). Mỗi bên ngủ 10.68 lần mỗi MiB, trên 16 lần ghi mỗi MiB. Bên ghi tốn 7147 ns CPU cho mỗi lần ghi, trong 14420 ns thời gian thật, nên chờ khoảng 1 - 7147 / 14420 ≈ 50 % thời gian. Bên đọc chờ khoảng 1 - 8909 / 14421 ≈ 38 %. Với W = 1 MiB, mỗi lần ghi cần 16 lượt đầy pipe. Bên đọc đọc đúng 16 lần cho mỗi lần ghi, hai bên thay nhau ngủ 16 lần mỗi MiB, và tốc độ còn 3.83 GiB/s. Pipe 1 MiB bỏ được các lần ngủ này và nhanh hơn khoảng 1.4 lần (khối B1), nhưng hai bên vẫn chép lần lượt dưới mutex.

**Ở 4 KiB, pipe nhanh nhất.** Mỗi lần gọi trên socket tốn nhiều CPU hơn (mục 9.1): CPU mỗi lần đọc là 786-924 ns, so với 651-738 ns của pipe. Khi hai bên chạy song song, bên chậm hơn quyết định tốc độ. Bên đọc stream tốn 924 ns cho 4096 byte, tức 4096 byte / 924 ns = 4.13 GiB/s, và đo được 4.05 GiB/s. Bên đọc seqpacket tốn 788 ns, tức 4.84 GiB/s, và đo được đúng 4.84 GiB/s. Bên đọc stream chậm nhất. Theo source, skb stream 4096 byte để dữ liệu trong một page riêng (mục 4.2), và `unix_stream_read_generic` ([L2624-L2842](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2624-L2842)) làm nhiều việc hơn `__unix_dgram_recvmsg` ([L2347-L2457](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2347-L2457)) cho mỗi lần gọi.

**Bên ghi socket ngủ theo đợt.** Bên ghi bị chặn khi tổng truesize nó đang giữ đạt `SO_SNDBUF`, và chỉ được đánh thức khi tổng đó còn tối đa 53247 byte (mục 4.3). Với skb stream 4096 byte, truesize 4864, bên ghi bị chặn khi hàng đợi có 44 skb. Nó thức dậy khi còn 10 skb, vì 10 × 4864 = 48640 ≤ 53247 < 11 × 4864. Nếu bên đọc chỉ chạy trong lúc bên ghi ngủ, mỗi lần thức bên ghi ghi lại đúng 34 skb, tức 139264 byte, và ngủ 1048576 / 139264 = 7.53 lần mỗi MiB. Với datagram 4096 byte, truesize 8448, các con số là 26 skb, 6 skb (6 × 8448 = 50688) và 12.80 lần mỗi MiB.

Thực tế bên đọc vẫn đọc trong lúc bên ghi ghi, nên hàng đợi chỉ dâng theo hiệu hai tốc độ. Gọi $t_w$ và $t_r$ là CPU mỗi lần ghi và mỗi lần đọc, $n_{\text{full}}$ và $n_{\text{left}}$ là số skb lúc bên ghi bị chặn và lúc nó được đánh thức. Mỗi lần ghi thêm 1 skb vào hàng đợi, và trong thời gian $t_w$ của lần ghi đó bên đọc lấy đi $t_w / t_r$ skb, nên hàng đợi dâng $1 - t_w / t_r$ skb mỗi lần ghi. Để dâng từ $n_{\text{left}}$ lên $n_{\text{full}}$, bên ghi ghi $n_w$ lần giữa hai lần ngủ:

$$n_w = \frac{n_{\text{full}} - n_{\text{left}}}{1 - t_w / t_r}$$

Số lần ngủ mỗi MiB là $2^{20} / (4096\, n_w)$. Bảng dưới đây áp công thức vào CPU mỗi lần gọi đo được ở W = 4096:

<div align="center">

| Kênh | Số skb lúc bị chặn | Số skb lúc thức | CPU mỗi lần ghi (ns) | CPU mỗi lần đọc (ns) | Số lần ghi giữa hai lần ngủ | Lần ngủ mỗi MiB, mô hình | Lần ngủ mỗi MiB, đo |
|:---|---:|---:|---:|---:|---:|---:|---:|
| `stream` | 44 | 10 | 663 | 924 | 120.4 | 2.13 | 2.32 |
| `seqpacket` | 26 | 6 | 701 | 788 | 181.1 | 1.41 | 1.42 |
| `dgram` | 26 | 6 | 736 | 786 | 314.4 | 0.81 | 0.85 |

</div>

Mô hình chỉ dùng các số đo ở trên, và khớp số lần ngủ đo được trong khoảng 10 %. Nó cũng giải thích vì sao số lần ngủ dao động mạnh giữa các lần chạy, như 0.00-0.93 lần mỗi MiB của dgram. Khi $t_w$ gần bằng $t_r$, mẫu số gần 0, nên một thay đổi nhỏ của tốc độ làm $n_w$ đổi rất nhiều. Ở 64 KiB thì ngược lại: bên đọc seqpacket và dgram nhanh hơn bên ghi, 4299-4333 ns so với 4564-4647 ns mỗi message. Bên đọc ngủ 4.25-4.40 lần mỗi MiB, còn bên ghi không ngủ lần nào.

**Một lần đọc stream gom nhiều skb.** Số lần đọc trên mỗi lần ghi là 1.000 với mọi kiểu message, và với pipe khi R = W. Stream với R = W = 65536 có 1.003, vì một lần ghi 64 KiB là hai skb, 36544 và 28992 byte. `read()` trả về ngay khi hàng đợi rỗng mà đã chép được ít nhất một byte ([L2693-L2695](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2693-L2695)), nên thỉnh thoảng nó trả về chỉ với skb đầu. Với R = 1 MiB, một lần đọc đi qua nhiều skb tới khi đầy bộ đệm hay hết hàng đợi. Ở W = 4096 và R = 1 MiB, số lần đọc mỗi lần ghi là 0.004-0.005, tức mỗi lần đọc lấy khoảng 0.8-1 MiB, gần đầy bộ đệm đọc 1 MiB.

Loạt cuối, `inflight`, đo xem một bên ghi xếp được bao nhiêu dữ liệu khi không ai đọc. Bên ghi không chặn gọi `write(W)` tới khi lỗi. Rồi chương trình đọc `SIOCOUTQ` ở bên ghi, `SIOCINQ` hay `FIONREAD` ở bên đọc, và đọc cạn hàng đợi. Kết quả tất định: hai lần chạy cho output giống nhau từng byte.

<details>
<summary>Output</summary>

```bash
./ipc_cost inflight > inflight_1.txt && ./ipc_cost inflight > inflight_2.txt && cmp inflight_1.txt inflight_2.txt && echo identical && cat inflight_1.txt
# -> identical
# -> net.core.wmem_default 212992, wmem_max 212992, rmem_default 212992, fs.pipe-max-size 1048576
# -> socketpair SO_SNDBUF 212992, pipe F_GETPIPE_SZ 65536, pipe_1m F_GETPIPE_SZ 1048576
# -> non-blocking writer, nobody reads: write(W) until it fails, then the reader drains
# -> channel   W       full last call             SIOCOUTQ       inq  reads   drained
# -> stream    4096      44 -1 EAGAIN               214016    180224     44    180224
# -> stream    65536      3 partial 36544,EAGAIN    238336    233152      4    233152
# -> seqpacket 4096      26 -1 EAGAIN               219648    106496     26    106496
# -> seqpacket 65536      4 -1 EAGAIN               279552    262144      4    262144
# -> dgram     4096      26 -1 EAGAIN               219648      4096     26    106496
# -> dgram     65536      4 -1 EAGAIN               279552     65536      4    262144
# -> pipe      4096      16 -1 EAGAIN                    -     65536     16     65536
# -> pipe      65536      1 -1 EAGAIN                    -     65536      1     65536
# -> pipe_1m   4096     256 -1 EAGAIN                    -   1048576    256   1048576
# -> pipe_1m   65536     16 -1 EAGAIN                    -   1048576     16   1048576
```

</details>

<div align="center">

| Kênh | W | Số lần ghi trước `EAGAIN` | `SIOCOUTQ` | Byte dữ liệu chờ đọc |
|:---|---:|:---|---:|---:|
| `stream` | 4096 | 44 | 214016 | 180224 |
| `stream` | 65536 | 3, lần thứ tư gửi 36544 byte | 238336 | 233152 |
| `seqpacket`, `dgram` | 4096 | 26 | 219648 | 106496 |
| `seqpacket`, `dgram` | 65536 | 4 | 279552 | 262144 |
| `pipe` | 4096 / 65536 | 16 / 1 | không có | 65536 |
| `pipe_1m` | 4096 / 65536 | 256 / 16 | không có | 1048576 |

</div>

Hai dòng stream đã được giải thích ở mục 4.2. Hai đầu `socketpair()` là peer của nhau, nên datagram chỉ gặp giới hạn bộ đệm gửi (mục 3.2). Message datagram 4096 byte tốn 8448 byte, vì `unix_dgram_sendmsg` để tới `SKB_MAX_ALLOC` byte trong phần đầu skb ([af_unix.c L1950-L1961](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1950-L1961)). `SKB_MAX_ALLOC` = `SKB_MAX_ORDER(0, 2)` = (4096 << 2) - 320 = 16064, với 320 byte dành cho `skb_shared_info` ([skbuff.h L255-L268](https://github.com/torvalds/linux/blob/v6.8/include/linux/skbuff.h#L255-L268)). Phần đầu cần 4096 + 320 = 4416 byte, kmalloc làm tròn lên 8192, cộng 256 byte của `struct sk_buff`. Message 65536 byte để 65536 - 16064 = 49472 byte, làm tròn lên trang thành 53248 byte, trong các page riêng. 12288 byte còn lại nằm ở phần đầu, kmalloc 12288 + 320 làm tròn lên 16384. truesize là 16384 + 256 + 53248 = 69888, và bốn message là 279552 byte.

Cột byte chờ đọc của bảng lấy từ cột `drained` của output, số byte đọc cạn được. Cột `inq` của hai dòng dgram chỉ là 4096 và 65536, vì `SIOCINQ` trên `SOCK_DGRAM` trả độ dài datagram đầu hàng đợi, không phải tổng ([unix_inq_len L2970-L2991](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L2970-L2991)). Pipe đếm theo trang: 16 ô cho 64 KiB, 256 ô cho 1 MiB. Mỗi lần ghi 4096 byte chiếm trọn một ô ([fs/pipe.c L507-L572](https://github.com/torvalds/linux/blob/v6.8/fs/pipe.c#L507-L572)). Cùng 212992 byte `SO_SNDBUF`, socket stream giữ 180224-233152 byte dữ liệu chờ đọc tùy W, socket datagram 106496-262144 byte, còn pipe giữ đúng cỡ của nó.

> **Chuyển nhiều dữ liệu thì dùng lần ghi lớn trên socket.** Ở 64 KiB mỗi lần ghi, socket stream chuyển khoảng 13 GiB/s, gấp khoảng 3 lần pipe mặc định (2.8-3.2 qua 5 lần chạy). Nới pipe lên 1 MiB chỉ bỏ được các lần ngủ, không bỏ được mutex. Ở 4 KiB mỗi lần ghi, mọi kênh chỉ còn 4-6 GiB/s. Mỗi lần gọi có một phần chi phí cố định: bên ghi stream tốn 166 ns CPU cho mỗi KiB ở 4 KiB, so với 70 ns ở 64 KiB (khối B2).

## 10. Unix socket trên Windows

Windows có `AF_UNIX` qua Winsock từ Insider Build 17063, công bố tháng 12 năm 2017, và bài công bố của Microsoft chỉ nêu kiểu `SOCK_STREAM`, không có ancillary data ([Microsoft, *AF_UNIX comes to Windows*](https://devblogs.microsoft.com/commandline/af_unix-comes-to-windows/)). Vì vậy `SOCK_DGRAM`, `SOCK_SEQPACKET`, `SCM_RIGHTS` và `SCM_CREDENTIALS` của note không có bản tương ứng qua `AF_UNIX` trên Windows, và các kênh IPC gốc của Windows nằm ở [ipc.md mục 6](../ipc.md#6-kênh-tương-ứng-trên-windows).

## 11. Ứng dụng trên Linux

Ba ca dưới đây lấy từ code của MetaDefender Drive, chép nguyên file vào [`code/mdd/`](code/mdd/). Mỗi ca dùng một nhóm cơ chế khác của note: `socketpair()` và EOF khi người giữ cuối cùng đóng (11.1), datagram và `SCM_CREDENTIALS` (11.2), `SCM_RIGHTS` và `SO_PEERCRED` qua D-Bus (11.3).

### 11.1. Helper chạy root qua socketpair

**Bài toán.** SMC (SmartTouch Console) là một thiết bị của MetaDefender Drive. Backend của nó (`smc-be`) chạy không phải root, nhưng mỗi lượt đồng bộ phải chuyển hàng trăm file bằng `mv` với quyền root. Gọi `sudo` cho từng file thì chậm. Theo comment đầu [FileMover.h L2-L3](code/mdd/mdd-drive-smc/backend/src/SecurityStorage/FileMover.h#L2-L3), chỉ riêng `sudo` đã tốn khoảng 50 ms mỗi lần trên thiết bị, và 40 s của một lượt chuyển 676 file. Cách nhanh hơn là một process root sống suốt lượt đồng bộ, nhận từng yêu cầu "chuyển A tới B" và trả kết quả. Kênh nối với process đó phải đạt bốn điều. Không process nào khác dùng được nó. `smc-be` không bị giết khi helper chết. `smc-be` biết helper đã sẵn sàng hay đã bị `sudo` từ chối. Và khi helper chết giữa chừng, `smc-be` biết lần chuyển đang làm đã xong hay chưa.

**Cách làm.** `FileMover` tạo một `socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC)` ([FileMover.cpp L39](code/mdd/mdd-drive-smc/backend/src/SecurityStorage/FileMover.cpp#L39)), rồi chạy `sudo -n /bin/bash move_files.sh` bằng `posix_spawnp` ([L42-L52](code/mdd/mdd-drive-smc/backend/src/SecurityStorage/FileMover.cpp#L42-L52), lệnh ở [SecurityStorage.cpp L878-L893](code/mdd/mdd-drive-smc/backend/src/SecurityStorage/SecurityStorage.cpp#L878-L893)). Trong process con, một đầu của cặp được `dup2` vào stdin và stdout, còn stderr trỏ tới `/dev/null`. `smc-be` đóng đầu đó ngay sau khi spawn ([L54](code/mdd/mdd-drive-smc/backend/src/SecurityStorage/FileMover.cpp#L54)). Giao thức giữa hai bên có ba loại dòng:

<div align="center">

| Ai gửi | Byte | Ý nghĩa | Code |
|:---|:---|:---|:---|
| helper | `ready\n` | đã chạy được script với quyền root | [move_files.sh L20](code/mdd/mdd-drive-smc/backend/scripts/SecurityStorage/move_files.sh#L20) |
| `smc-be` | `from\0to\0` | một yêu cầu chuyển, hai đường dẫn kết thúc bằng NUL | [FileMover.cpp L75-L88](code/mdd/mdd-drive-smc/backend/src/SecurityStorage/FileMover.cpp#L75-L88) |
| helper | `<mã thoát của mv>\n` | kết quả, 0 là đã chuyển | [move_files.sh L32-L34](code/mdd/mdd-drive-smc/backend/scripts/SecurityStorage/move_files.sh#L32-L34) |

</div>

Stream không giữ ranh giới message (mục 3.1), nên mỗi bên tự đóng khung: NUL kết thúc mỗi đường dẫn, newline kết thúc mỗi câu trả lời. NUL là byte duy nhất không thể nằm trong một đường dẫn, nên cách đóng khung này không cần escape. Script chạy mỗi lệnh `mv` với `9<&0` ([move_files.sh L32](code/mdd/mdd-drive-smc/backend/scripts/SecurityStorage/move_files.sh#L32)): bash chép fd 0, tức socket, sang fd 9 của riêng lệnh `mv` đó, nên trong lúc chạy `mv` giữ thêm một bản sao của socket. Mỗi cơ chế của note giải quyết một yêu cầu của bài toán:

<div align="center">

| Yêu cầu | Cơ chế | Mục |
|:---|:---|:---|
| Không process nào khác dùng được kênh | `socketpair()` không có địa chỉ. `SOCK_CLOEXEC` giữ đầu của `smc-be` khỏi mọi process con khác | 2.4, 7.2 |
| `smc-be` sống khi helper chết | `send()` với `MSG_NOSIGNAL` trả `EPIPE` thay vì gửi `SIGPIPE` ([L80](code/mdd/mdd-drive-smc/backend/src/SecurityStorage/FileMover.cpp#L80)) | 8.2 |
| Biết helper sẵn sàng hay bị từ chối | chờ dòng `ready` bằng `poll()` có hạn 10 s. `sudo` từ chối thì đầu kia đóng, `recv()` trả 0 ngay ([L62-L63](code/mdd/mdd-drive-smc/backend/src/SecurityStorage/FileMover.cpp#L62-L63)) | 8.1 |
| Biết lần chuyển dở đã xong chưa | `mv` giữ bản sao của socket ở fd 9, nên EOF chỉ tới khi `mv` đã thoát. Sau EOF, `moveMadeOrNot` xem file đang nằm ở đâu ([L132-L135](code/mdd/mdd-drive-smc/backend/src/SecurityStorage/FileMover.cpp#L132-L135)) | 8.1 |

</div>

Các lab của mục này chạy trong máy ảo, với user `lab`, trong thư mục `/home/lab/smc`. Ba file của sản phẩm được chép nguyên từ `code/mdd/` của note: `FileMover.h` và `FileMover.cpp` vào thư mục làm việc, `move_files.sh` vào `/home/lab/move_files.sh`, đường dẫn mà các chương trình truyền cho `sudo`:

```bash
mkdir -p /home/lab/smc
cp code/mdd/mdd-drive-smc/backend/src/SecurityStorage/FileMover.h /home/lab/smc/
cp code/mdd/mdd-drive-smc/backend/src/SecurityStorage/FileMover.cpp /home/lab/smc/
cp code/mdd/mdd-drive-smc/backend/scripts/SecurityStorage/move_files.sh /home/lab/move_files.sh
```

Lệnh `sudo -n` của sản phẩm chỉ chạy được khi user có quy tắc `sudo` không hỏi mật khẩu. Trong máy ảo, `lab` có quy tắc đó:

<details>
<summary>Output</summary>

```bash
id lab
sudo grep -rn '^[^#]' /etc/sudoers.d/
# -> uid=1000(lab) gid=1000(lab) groups=1000(lab)
# -> /etc/sudoers.d/90-cloud-init-users:4:lab ALL=(ALL) NOPASSWD:ALL
```

</details>

`lab` không thuộc nhóm `sudo`. Quyền chạy `sudo` không mật khẩu đến từ quy tắc duy nhất trong `/etc/sudoers.d/`: mọi lệnh, với mọi user đích, nhãn `NOPASSWD`. User `updater` ở dòng 3 không có quy tắc nào.

Chương trình dưới đây dùng đúng `FileMover.cpp` của sản phẩm, không sửa, với đúng lệnh `sudo` của sản phẩm. Mỗi chế độ của nó là một dòng thí nghiệm, đánh số từ 1 tới 6: ba lần chuyển, giữ helper ở trạng thái chờ, `sudo` từ chối, giết helper giữa hai lần chuyển, giết helper trong lúc `mv` đang chép, và dừng bình thường:

<details>
<summary>Code</summary>

```cpp
// Drives the product's FileMover (FileMover.cpp, unchanged) with the product's command, sudo -n /bin/bash
// move_files.sh, and prints what each step returns, which processes hold the socket, and when things end.
// Build and run (each mode is one row of the lab):
//   g++ -std=c++17 -O2 -Wall -Wextra -pthread mover_lab.cpp FileMover.cpp -o mover_lab
//   setsid -w ./mover_lab moves | idle | refused | kill_between | kill_during <script> <from> <to> | stop
#include "FileMover.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <spawn.h>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

extern char **environ;

using clock_type = std::chrono::steady_clock;

const std::string script_path = "/home/lab/move_files.sh";
const std::string dirty = "/home/lab/sfs/dirty/";
const std::string clean = "/home/lab/sfs/clean/";

double ms_since(clock_type::time_point start)
{
    return std::chrono::duration<double, std::milli>(clock_type::now() - start).count();
}

std::string result_text(const std::optional<int> &result)
{
    if (!result)
        return "nullopt";
    if (*result == FileMover::StoppedDuringMove)
        return "-1 (StoppedDuringMove)";
    return std::to_string(*result);
}

// /proc/<pid>/stat: comm, state, ppid. Empty comm when the process is gone (reaped).
struct proc_info {
    std::string comm;
    char state = '?';
    pid_t ppid = 0;
};

proc_info read_proc(pid_t pid)
{
    proc_info info;
    std::ifstream file("/proc/" + std::to_string(pid) + "/stat");
    std::string line;
    if (!std::getline(file, line))
        return info;
    const auto open = line.find('(');
    const auto close = line.rfind(')');
    info.comm = line.substr(open + 1, close - open - 1);
    std::istringstream rest(line.substr(close + 2));
    rest >> info.state >> info.ppid;
    return info;
}

std::vector<pid_t> children_of(pid_t parent)
{
    std::vector<pid_t> found;
    DIR *dir = opendir("/proc");
    while (dirent *entry = readdir(dir)) {
        const pid_t pid = static_cast<pid_t>(std::atoi(entry->d_name));
        if (pid > 0 && read_proc(pid).ppid == parent)
            found.push_back(pid);
    }
    closedir(dir);
    return found;
}

pid_t child_named(pid_t parent, const std::string &comm)
{
    for (const pid_t pid : children_of(parent))
        if (read_proc(pid).comm == comm)
            return pid;
    return -1;
}

// Prints the driver and every process below it, one line each.
void print_tree(pid_t pid, int depth)
{
    std::ifstream status("/proc/" + std::to_string(pid) + "/status");
    std::string line, uid_line;
    while (std::getline(status, line))
        if (line.rfind("Uid:", 0) == 0)
            uid_line = line.substr(5);
    std::istringstream uids(uid_line);
    int real_uid = -1, effective_uid = -1;
    uids >> real_uid >> effective_uid;
    std::printf("  %*s%-6s pid %-6d ruid %-4d euid %d\n", depth * 2, "", read_proc(pid).comm.c_str(), pid, real_uid,
                effective_uid);
    for (const pid_t child : children_of(pid))
        print_tree(child, depth + 1);
}

// sudo is a child of the driver, bash a child of sudo (or of sudo's monitor, when there is one).
pid_t find_bash(pid_t sudo_pid)
{
    for (const pid_t child : children_of(sudo_pid)) {
        if (read_proc(child).comm == "bash")
            return child;
        if (const pid_t below = find_bash(child); below > 0)
            return below;
    }
    return -1;
}

// The driver runs as lab; bash runs as root, so the kill goes through sudo too, as an operator would do it.
void kill_as_root(pid_t pid)
{
    const std::string target = std::to_string(pid);
    const char *argv[] = { "sudo", "-n", "kill", "-KILL", target.c_str(), nullptr };
    pid_t killer = -1;
    if (posix_spawnp(&killer, "sudo", nullptr, nullptr, const_cast<char **>(argv), environ) == 0)
        waitpid(killer, nullptr, 0);
}

// Waits until the process is a zombie or gone; returns how long that took in ms.
double wait_until_ended(pid_t pid)
{
    const auto start = clock_type::now();
    for (;;) {
        const proc_info info = read_proc(pid);
        if (info.comm.empty() || info.state == 'Z')
            return ms_since(start);
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
}

std::string file_state(const std::string &path)
{
    struct stat st {};
    if (lstat(path.c_str(), &st) != 0)
        return "absent";
    return std::to_string(st.st_size) + " bytes";
}

std::vector<std::string> product_command(const std::string &script)
{
    return { "sudo", "-n", "/bin/bash", script };
}

// Row 1: the handshake, then three moves.
int mode_moves()
{
    const auto start = clock_type::now();
    FileMover mover(product_command(script_path));
    std::printf("usable %d after %.0f ms\n", mover.Usable(), ms_since(start));
    const std::pair<std::string, std::string> moves[] = {
        { "report.pdf", "report.pdf" }, { "photo.jpg", "q3/photo.jpg" }, { "missing.txt", "missing.txt" } };
    for (const auto &[from_name, to_name] : moves) {
        const std::string from = dirty + from_name;
        const std::string to = clean + to_name;
        const auto result = mover.Move(from, to);
        std::printf("Move %-32s -> %-35s = %s\n", from.c_str(), to.c_str(), result_text(result).c_str());
    }
    return 0;
}

// Row 2: the helper idles after "ready" until /home/lab/go exists, then takes one move.
int mode_idle()
{
    FileMover mover(product_command(script_path));
    std::printf("usable %d, processes:\n", mover.Usable());
    print_tree(getpid(), 0);
    std::fflush(stdout);
    while (access("/home/lab/go", F_OK) != 0)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const auto result = mover.Move(dirty + "invoice.pdf", clean + "invoice.pdf");
    std::printf("Move invoice.pdf = %s\n", result_text(result).c_str());
    return 0;
}

// Row 3: a user sudo refuses.
int mode_refused()
{
    const auto start = clock_type::now();
    FileMover mover(product_command(script_path));
    std::printf("uid %d: usable %d after %.1f ms\n", getuid(), mover.Usable(), ms_since(start));
    const auto result = mover.Move(dirty + "report.pdf", clean + "report.pdf");
    std::printf("Move report.pdf = %s\n", result_text(result).c_str());
    return 0;
}

// Row 4: the helper is killed between two moves.
int mode_kill_between()
{
    FileMover mover(product_command(script_path));
    const pid_t sudo_pid = child_named(getpid(), "sudo");
    const pid_t bash_pid = find_bash(sudo_pid);
    std::printf("usable %d, sudo pid %d, bash pid %d\n", mover.Usable(), sudo_pid, bash_pid);
    std::printf("Move report.pdf = %s\n", result_text(mover.Move(dirty + "report.pdf", clean + "report.pdf")).c_str());
    kill_as_root(bash_pid);
    const double waited = wait_until_ended(sudo_pid);
    std::printf("killed bash; sudo ended %.1f ms after the kill returned\n", waited);
    const auto result = mover.Move(dirty + "photo.jpg", clean + "photo.jpg");
    std::printf("Move photo.jpg = %s, usable %d, driver still running\n", result_text(result).c_str(), mover.Usable());
    return 0;
}

// Row 5: bash is killed while its mv copies a large file across file systems.
int mode_kill_during(const std::string &script, const std::string &from, const std::string &to)
{
    FileMover mover(product_command(script));
    const pid_t sudo_pid = child_named(getpid(), "sudo");
    const pid_t bash_pid = find_bash(sudo_pid);
    std::printf("script %s, usable %d\n", script.c_str(), mover.Usable());

    std::atomic<double> kill_at{ -1 }, sudo_end_at{ -1 }, mv_end_at{ -1 };
    std::atomic<pid_t> mv_pid{ -1 };
    const auto start = clock_type::now();
    std::thread watcher([&] {
        while (ms_since(start) < 200)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        mv_pid = child_named(bash_pid, "mv");
        kill_as_root(bash_pid);
        kill_at = ms_since(start);
        wait_until_ended(sudo_pid);
        sudo_end_at = ms_since(start);
        if (mv_pid > 0) {
            wait_until_ended(mv_pid);
            mv_end_at = ms_since(start);
        }
    });
    const auto result = mover.Move(from, to);
    const double eof_at = ms_since(start);
    const std::string from_at_eof = file_state(from), to_at_eof = file_state(to);
    watcher.join();

    std::vector<std::pair<double, std::string>> events = {
        { 0.0, "Move called, request sent; mv pid " + std::to_string(mv_pid.load()) },
        { kill_at.load(), "sudo kill -KILL <bash> returned" },
        { sudo_end_at.load(), "sudo ended" },
        { mv_end_at.load(), "mv ended" },
        { eof_at, "Move returned " + result_text(result) + ": from " + from_at_eof + ", to " + to_at_eof } };
    std::sort(events.begin(), events.end());
    for (const auto &[at, what] : events)
        std::printf("  %7.1f ms  %s\n", at, what.c_str());
    std::printf("  summary: eof_after_kill %.0f ms, mv_ended_at %.0f ms, result %s\n", eof_at - kill_at.load(),
                mv_end_at.load(), result_text(result).c_str());
    if (result && *result == FileMover::StoppedDuringMove) {
        std::this_thread::sleep_for(std::chrono::seconds(5));
        std::printf("  %7.1f ms  5 s later: from %s, to %s\n", ms_since(start), file_state(from).c_str(),
                    file_state(to).c_str());
    }
    return 0;
}

// Row 6: the FileMover is destroyed while the helper waits in read.
int mode_stop()
{
    std::optional<FileMover> mover;
    mover.emplace(product_command(script_path));
    const pid_t sudo_pid = child_named(getpid(), "sudo");
    std::printf("usable %d, sudo pid %d\n", mover->Usable(), sudo_pid);
    std::this_thread::sleep_for(std::chrono::seconds(1)); // time to attach strace to bash
    const auto start = clock_type::now();
    mover.reset();
    std::printf("destructor (close + waitpid) took %.1f ms\n", ms_since(start));
    return 0;
}

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const std::string mode = argc > 1 ? argv[1] : "";
    if (mode == "moves")
        return mode_moves();
    if (mode == "idle")
        return mode_idle();
    if (mode == "refused")
        return mode_refused();
    if (mode == "kill_between")
        return mode_kill_between();
    if (mode == "kill_during" && argc == 5)
        return mode_kill_during(argv[2], argv[3], argv[4]);
    if (mode == "stop")
        return mode_stop();
    std::fprintf(stderr, "usage: %s moves|idle|refused|kill_between|kill_during <script> <from> <to>|stop\n", argv[0]);
    return 2;
}
```

</details>

Lệnh build, với `FileMover.cpp` và `FileMover.h` của sản phẩm trong cùng thư mục:

```bash
g++ -std=c++17 -O2 -Wall -Wextra -pthread mover_lab.cpp FileMover.cpp -o mover_lab
```

Dòng 1 chuyển ba file dưới `strace`: `report.pdf`, `photo.jpg` vào thư mục `q3/` chưa có, và `missing.txt` không tồn tại:

<details>
<summary>Output</summary>

```bash
sudo rm -rf /home/lab/sfs && mkdir -p /home/lab/sfs/dirty /home/lab/sfs/clean
echo pdf > /home/lab/sfs/dirty/report.pdf && echo jpg > /home/lab/sfs/dirty/photo.jpg
setsid -w strace -e trace=socketpair,sendto,recvfrom,poll,close,wait4 -s 200 ./mover_lab moves
find /home/lab/sfs -mindepth 1 -printf '%M uid %U %p\n' | LC_ALL=C sort -k4
# -> close(3)                                = 0
# -> close(3)                                = 0
# -> close(3)                                = 0
# -> close(3)                                = 0
# -> close(3)                                = 0
# -> socketpair(AF_UNIX, SOCK_STREAM|SOCK_CLOEXEC, 0, [3, 4]) = 0
# -> close(4)                                = 0
# -> poll([{fd=3, events=POLLIN}], 1, 9999)  = 1 ([{fd=3, revents=POLLIN}])
# -> recvfrom(3, "ready\n", 64, 0, NULL, NULL) = 6
# -> usable 1 after 5 ms
# -> sendto(3, "/home/lab/sfs/dirty/report.pdf\0/home/lab/sfs/clean/report.pdf\0", 62, MSG_NOSIGNAL, NULL, 0) = 62
# -> recvfrom(3, "0\n", 64, 0, NULL, NULL)   = 2
# -> Move /home/lab/sfs/dirty/report.pdf   -> /home/lab/sfs/clean/report.pdf      = 0
# -> sendto(3, "/home/lab/sfs/dirty/photo.jpg\0/home/lab/sfs/clean/q3/photo.jpg\0", 63, MSG_NOSIGNAL, NULL, 0) = 63
# -> recvfrom(3, "0\n", 64, 0, NULL, NULL)   = 2
# -> Move /home/lab/sfs/dirty/photo.jpg    -> /home/lab/sfs/clean/q3/photo.jpg    = 0
# -> sendto(3, "/home/lab/sfs/dirty/missing.txt\0/home/lab/sfs/clean/missing.txt\0", 64, MSG_NOSIGNAL, NULL, 0) = 64
# -> recvfrom(3, "1\n", 64, 0, NULL, NULL)   = 2
# -> Move /home/lab/sfs/dirty/missing.txt  -> /home/lab/sfs/clean/missing.txt     = 1
# -> close(3)                                = 0
# -> wait4(6969, [{WIFEXITED(s) && WEXITSTATUS(s) == 0}], 0, NULL) = 6969
# -> --- SIGCHLD {si_signo=SIGCHLD, si_code=CLD_EXITED, si_pid=6969, si_uid=1000, si_status=0, si_utime=0, si_stime=0} ---
# -> +++ exited with 0 +++
# -> drwxrwxr-x uid 1000 /home/lab/sfs/clean
# -> drwxr-xr-x uid 0 /home/lab/sfs/clean/q3
# -> -rw-rw-r-- uid 1000 /home/lab/sfs/clean/q3/photo.jpg
# -> -rw-rw-r-- uid 1000 /home/lab/sfs/clean/report.pdf
# -> drwxrwxr-x uid 1000 /home/lab/sfs/dirty
```

</details>

Các byte trên socket đúng như bảng giao thức. Yêu cầu đầu dài 62 byte: hai đường dẫn 30 byte, mỗi đường dẫn một NUL. Lần chuyển `missing.txt` trả `1\n`: `mv` thất bại là một câu trả lời, không phải lỗi của kênh, và `FileMover` vẫn dùng được. Thư mục `q3` thuộc uid 0 vì bash chạy với quyền root.

Dòng 2 giữ helper ở trạng thái chờ rồi liệt kê fd của ba process và hai socket trong `ss`. Sau đó `strace` bám vào bash trong lúc nó đọc một yêu cầu 64 byte:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# fds.sh <pid>...: for each pid, its comm and uid, then every fd with its target and its open flags (from fdinfo).
for p in "$@"; do
    printf '%s pid %s uid %s\n' "$(cat /proc/$p/comm)" "$p" "$(awk '/^Uid:/ {print $2 "/" $3}' /proc/$p/status)"
    for fd in $(ls /proc/$p/fd | sort -n); do
        printf '    fd %-3s -> %-22s flags %s\n' "$fd" "$(readlink /proc/$p/fd/$fd)" "$(awk '/^flags:/ {print $2}' /proc/$p/fdinfo/$fd)"
    done
done
```

</details>

<details>
<summary>Output</summary>

```bash
sudo rm -rf /home/lab/sfs /home/lab/go && mkdir -p /home/lab/sfs/dirty /home/lab/sfs/clean
echo pdf > /home/lab/sfs/dirty/invoice.pdf
setsid -w ./mover_lab idle > idle.out 2>&1 & sleep 1; cat idle.out
driver=$(pgrep -x mover_lab); sudo_pid=$(pgrep -x sudo -P $driver); bash_pid=$(pgrep -x bash -P $sudo_pid)
sudo ./fds.sh $driver $sudo_pid $bash_pid
pair=$(sudo readlink /proc/$driver/fd/3 /proc/$bash_pid/fd/0 | tr -dc '0-9\n' | paste -sd'|')
sudo ss -xpH | grep -E " ($pair) " | awk '{print $1, $2, "local", $5, $6, "peer", $7, $8, $9}'
sudo strace -p $bash_pid -e trace=read,lseek -x -o bash.trace & sleep 1
touch /home/lab/go; wait; cat idle.out | tail -1
head -3 bash.trace; grep -m1 -B1 -A2 'x00' bash.trace; tail -4 bash.trace
echo "1-byte reads that returned a byte: $(grep -cE '^read\(0, ".+", 1\) +=  ?1$' bash.trace)"
echo "request length: $(printf '%s\0%s\0' /home/lab/sfs/dirty/invoice.pdf /home/lab/sfs/clean/invoice.pdf | wc -c)"
# -> usable 1, processes:
# ->   mover_lab pid 7107   ruid 1000 euid 1000
# ->     sudo   pid 7109   ruid 1000 euid 0
# ->       bash   pid 7110   ruid 0    euid 0
# -> mover_lab pid 7107 uid 1000/1000
# ->     fd 0   -> /dev/null              flags 0100000
# ->     fd 1   -> /home/lab/smc/idle.out flags 0100001
# ->     fd 2   -> /home/lab/smc/idle.out flags 0100001
# ->     fd 3   -> socket:[33409]         flags 02000002
# -> sudo pid 7109 uid 1000/0
# ->     fd 0   -> socket:[33410]         flags 02
# ->     fd 1   -> socket:[33410]         flags 02
# ->     fd 2   -> /dev/null              flags 0100001
# ->     fd 3   -> pipe:[34261]           flags 02004000
# ->     fd 4   -> pipe:[34261]           flags 02004001
# ->     fd 5   -> /etc/sudoers           flags 02100000
# ->     fd 6   -> socket:[34268]         flags 02000002
# ->     fd 7   -> socket:[34269]         flags 02000002
# -> bash pid 7110 uid 0/0
# ->     fd 0   -> socket:[33410]         flags 02
# ->     fd 1   -> socket:[33410]         flags 02
# ->     fd 2   -> /dev/null              flags 0100001
# ->     fd 255 -> /home/lab/move_files.sh flags 02100000
# -> u_str ESTAB local * 33410 peer * 33409 users:(("bash",pid=7110,fd=1),("bash",pid=7110,fd=0),("sudo",pid=7109,fd=1),("sudo",pid=7109,fd=0))
# -> u_str ESTAB local * 33409 peer * 33410 users:(("mover_lab",pid=7107,fd=3))
# -> strace: Process 7110 attached
# -> Move invoice.pdf = 0
# -> read(0, "/", 1)                         = 1
# -> read(0, "h", 1)                         = 1
# -> read(0, "o", 1)                         = 1
# -> read(0, "f", 1)                         = 1
# -> read(0, "\x00", 1)                      = 1
# -> lseek(0, 0, SEEK_CUR)                   = -1 ESPIPE (Illegal seek)
# -> read(0, "/", 1)                         = 1
# -> lseek(0, 0, SEEK_CUR)                   = -1 ESPIPE (Illegal seek)
# -> read(0, "", 1)                          = 0
# -> read(255, "", 1968)                     = 0
# -> +++ exited with 0 +++
# -> 1-byte reads that returned a byte: 64
# -> request length: 64
```

</details>

Đầu của `smc-be` (inode 33409) chỉ có một người giữ, là fd 3 với cờ `O_CLOEXEC` (`02000002`). Đầu của helper (inode 33410) có bốn người giữ: fd 0 và fd 1 của `sudo` và của `bash`, không có `O_CLOEXEC` (`02`), vì `dup2` xóa cờ đó trên bản sao. Bash đọc yêu cầu từng byte một: 64 lần `read()` 1 byte cho 64 byte. Trước khi đọc, `read` builtin gọi `lseek()` để thử xem fd có tua lại được không ([read.def L437-L439](https://git.savannah.gnu.org/cgit/bash.git/tree/builtins/read.def?id=2bb3cbefdb8fd019765b1a9cc42ecf37ff22fec6#n437)). Socket trả `ESPIPE`, nên bash chọn cách đọc từng byte ([L608-L609](https://git.savannah.gnu.org/cgit/bash.git/tree/builtins/read.def?id=2bb3cbefdb8fd019765b1a9cc42ecf37ff22fec6#n608), [L680-L683](https://git.savannah.gnu.org/cgit/bash.git/tree/builtins/read.def?id=2bb3cbefdb8fd019765b1a9cc42ecf37ff22fec6#n680)): byte đã lấy khỏi socket thì không trả lại được, nên bash không được đọc quá NUL.

Với một file thường thì khác. Hai lệnh `read -r -d ''` của vòng lặp trong script đọc đúng yêu cầu 64 byte đó, lần này từ một file:

<details>
<summary>Output</summary>

```bash
printf '%s\0%s\0' /home/lab/sfs/dirty/invoice.pdf /home/lab/sfs/clean/invoice.pdf > request.bin
wc -c < request.bin
strace -e trace=read,lseek -x -o file.trace bash -c 'while IFS= read -r -d "" from && IFS= read -r -d "" to; do echo "request: $from -> $to"; done' < request.bin
grep -E '^(read|lseek)\(0,' file.trace
# -> 64
# -> request: /home/lab/sfs/dirty/invoice.pdf -> /home/lab/sfs/clean/invoice.pdf
# -> lseek(0, 0, SEEK_CUR)                   = 0
# -> read(0, "\x2f\x68\x6f\x6d\x65\x2f\x6c\x61\x62\x2f\x73\x66\x73\x2f\x64\x69\x72\x74\x79\x2f\x69\x6e\x76\x6f\x69\x63\x65\x2e\x70\x64\x66\x00"..., 4096) = 64
# -> lseek(0, -32, SEEK_CUR)                 = 32
# -> lseek(0, 0, SEEK_CUR)                   = 32
# -> read(0, "\x2f\x68\x6f\x6d\x65\x2f\x6c\x61\x62\x2f\x73\x66\x73\x2f\x63\x6c\x65\x61\x6e\x2f\x69\x6e\x76\x6f\x69\x63\x65\x2e\x70\x64\x66\x00", 4096) = 32
# -> lseek(0, 0, SEEK_CUR)                   = 64
# -> read(0, "", 4096)                       = 0
```
</details>

`lseek()` thành công, nên bash đọc vào một bộ đệm 4096 byte ([zread.c L40-L42](https://git.savannah.gnu.org/cgit/bash.git/tree/lib/sh/zread.c?id=2bb3cbefdb8fd019765b1a9cc42ecf37ff22fec6#n40), [L128-L152](https://git.savannah.gnu.org/cgit/bash.git/tree/lib/sh/zread.c?id=2bb3cbefdb8fd019765b1a9cc42ecf37ff22fec6#n128)). `strace -x` in chuỗi ở dạng hex vì chuỗi có byte NUL, và chỉ in 32 byte đầu. Lần `read()` đầu lấy cả 64 byte, nhưng `read` builtin chỉ dùng tới NUL đầu tiên, tức 32 byte. Sau đó `lseek(0, -32, SEEK_CUR)` trả offset về đầu đường dẫn thứ hai cho lần đọc sau ([read.def L856-L857](https://git.savannah.gnu.org/cgit/bash.git/tree/builtins/read.def?id=2bb3cbefdb8fd019765b1a9cc42ecf37ff22fec6#n856), [zread.c L213-L228](https://git.savannah.gnu.org/cgit/bash.git/tree/lib/sh/zread.c?id=2bb3cbefdb8fd019765b1a9cc42ecf37ff22fec6#n213)). Trên file, yêu cầu tốn hai lần `read()`, so với 64 lần trên socket.

Dòng 3 chạy cùng chương trình với user `updater`, không có quyền `sudo`:

<details>
<summary>Output</summary>

```bash
id updater >/dev/null 2>&1 || sudo useradd -M -s /usr/sbin/nologin updater; id updater
sudo install -m 755 mover_lab /usr/local/bin/mover_lab
sudo -u updater sudo -n -l; echo "sudo -n -l as updater: exit $?"
cd / && since=$(date '+%F %T')
sudo -u updater setsid -w strace -e trace=socketpair,poll,recvfrom,close,kill,wait4 /usr/local/bin/mover_lab refused
echo "journal lines of sudo about updater: $(sudo journalctl -o cat -t sudo --since "$since" | grep -c 'updater :')"
for i in 1 2 3 4 5; do sudo -u updater setsid -w /usr/local/bin/mover_lab refused | head -1; done | tee /tmp/times
sort -n -k6 /tmp/times | awk '{t[NR]=$6} END {print "runs", NR, "median", t[3], "ms, min", t[1], "max", t[NR]}'
# -> uid=1001(updater) gid=1001(updater) groups=1001(updater)
# -> sudo: a password is required
# -> sudo -n -l as updater: exit 1
# -> close(3)                                = 0
# -> close(3)                                = 0
# -> close(3)                                = 0
# -> close(3)                                = 0
# -> close(3)                                = 0
# -> socketpair(AF_UNIX, SOCK_STREAM|SOCK_CLOEXEC, 0, [3, 4]) = 0
# -> close(4)                                = 0
# -> poll([{fd=3, events=POLLIN}], 1, 9999)  = 1 ([{fd=3, revents=POLLIN|POLLHUP}])
# -> --- SIGCHLD {si_signo=SIGCHLD, si_code=CLD_EXITED, si_pid=7398, si_uid=1001, si_status=1, si_utime=0, si_stime=0} ---
# -> recvfrom(3, "", 64, 0, NULL, NULL)      = 0
# -> close(3)                                = 0
# -> kill(7398, SIGTERM)                     = 0
# -> wait4(7398, [{WIFEXITED(s) && WEXITSTATUS(s) == 1}], 0, NULL) = 7398
# -> uid 1001: usable 0 after 4.7 ms
# -> Move report.pdf = nullopt
# -> +++ exited with 0 +++
# -> journal lines of sudo about updater: 0
# -> uid 1001: usable 0 after 5.4 ms
# -> uid 1001: usable 0 after 4.6 ms
# -> uid 1001: usable 0 after 3.0 ms
# -> uid 1001: usable 0 after 2.7 ms
# -> uid 1001: usable 0 after 2.4 ms
# -> runs 5 median 3.0 ms, min 2.4 max 5.4
```

</details>

`sudo -n` thoát ngay với mã 1. Lời báo `a password is required` của nó đi vào `/dev/null`. Khi `sudo` thoát, hai fd cuối của đầu helper đóng, nên `poll()` của `smc-be` thấy `POLLIN|POLLHUP` và `recv()` trả 0 (mục 8.1). `FileMover` bỏ cuộc sau 2.4-5.4 ms (5 lần chạy, trung vị 3.0 ms) thay vì chờ đủ 10 s, và lượt đồng bộ chuyển sang cách cũ, mỗi file một lần `sudo` ([move_files.sh L18-L19](code/mdd/mdd-drive-smc/backend/scripts/SecurityStorage/move_files.sh#L18-L19)).

Dòng 4a giết bash giữa hai lần chuyển. Dòng 4b làm đúng việc đó với một chương trình nhỏ nối helper qua hai pipe và gửi bằng `write()`:

<details>
<summary>Output</summary>

```bash
sudo rm -rf /home/lab/sfs && mkdir -p /home/lab/sfs/dirty /home/lab/sfs/clean
echo pdf > /home/lab/sfs/dirty/report.pdf && echo jpg > /home/lab/sfs/dirty/photo.jpg
setsid -w strace -e trace=socketpair,sendto,recvfrom,wait4 -s 200 ./mover_lab kill_between; echo "driver exit code: $?"
find /home/lab/sfs -type f | LC_ALL=C sort
# -> socketpair(AF_UNIX, SOCK_STREAM|SOCK_CLOEXEC, 0, [3, 4]) = 0
# -> recvfrom(3, "ready\n", 64, 0, NULL, NULL) = 6
# -> usable 1, sudo pid 7587, bash pid 7588
# -> sendto(3, "/home/lab/sfs/dirty/report.pdf\0/home/lab/sfs/clean/report.pdf\0", 62, MSG_NOSIGNAL, NULL, 0) = 62
# -> recvfrom(3, "0\n", 64, 0, NULL, NULL)   = 2
# -> Move report.pdf = 0
# -> wait4(7590, NULL, 0, NULL)              = 7590
# -> --- SIGCHLD {si_signo=SIGCHLD, si_code=CLD_KILLED, si_pid=7587, si_uid=1000, si_status=SIGKILL, si_utime=0, si_stime=0} ---
# -> killed bash; sudo ended 0.1 ms after the kill returned
# -> sendto(3, "/home/lab/sfs/dirty/photo.jpg\0/home/lab/sfs/clean/photo.jpg\0", 60, MSG_NOSIGNAL, NULL, 0) = -1 EPIPE (Broken pipe)
# -> wait4(7587, [{WIFSIGNALED(s) && WTERMSIG(s) == SIGKILL}], 0, NULL) = 7587
# -> Move photo.jpg = nullopt, usable 0, driver still running
# -> +++ exited with 0 +++
# -> driver exit code: 0
# -> /home/lab/sfs/clean/report.pdf
# -> /home/lab/sfs/dirty/photo.jpg
```

</details>

<details>
<summary>Code</summary>

```cpp
// The same helper over two pipes instead of a socketpair, with write() for the request: after the helper is killed,
// the next write raises SIGPIPE, which ends this process. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra pipe_lab.cpp -o pipe_lab
//   setsid -w bash -c './pipe_lab; echo "pipe_lab exit code $?"'
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <spawn.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

pid_t spawn(const char *const argv[], posix_spawn_file_actions_t *actions)
{
    pid_t pid = -1;
    posix_spawnp(&pid, argv[0], actions, nullptr, const_cast<char **>(argv), environ);
    return pid;
}

// One line from the helper, read one byte at a time (enough for "ready" and a status).
std::string read_line(int fd)
{
    std::string line;
    char c = 0;
    while (read(fd, &c, 1) == 1 && c != '\n')
        line.push_back(c);
    return line;
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    int to_helper[2], from_helper[2];
    if (pipe2(to_helper, O_CLOEXEC) != 0 || pipe2(from_helper, O_CLOEXEC) != 0)
        return 1;
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, to_helper[0], STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&actions, from_helper[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    const char *const helper[] = { "sudo", "-n", "/bin/bash", "/home/lab/move_files.sh", nullptr };
    const pid_t sudo_pid = spawn(helper, &actions);
    posix_spawn_file_actions_destroy(&actions);
    close(to_helper[0]);
    close(from_helper[1]);
    std::printf("helper says \"%s\"\n", read_line(from_helper[0]).c_str());

    const char request[] = "/home/lab/sfs/dirty/report.pdf\0/home/lab/sfs/clean/report.pdf";
    std::printf("request: write returned %zd\n", write(to_helper[1], request, sizeof request));
    std::printf("move report.pdf: status \"%s\"\n", read_line(from_helper[0]).c_str());

    // bash is sudo's child; kill it as root, then wait until sudo has exited too (not reaped: still a zombie)
    std::string bash_pid;
    std::ifstream(std::string("/proc/") + std::to_string(sudo_pid) + "/task/" + std::to_string(sudo_pid) + "/children") >>
        bash_pid;
    const char *const killer[] = { "sudo", "-n", "kill", "-KILL", bash_pid.c_str(), nullptr };
    waitpid(spawn(killer, nullptr), nullptr, 0);
    siginfo_t info{};
    waitid(P_PID, static_cast<id_t>(sudo_pid), &info, WEXITED | WNOWAIT);
    std::printf("killed bash %s; sudo has exited\n", bash_pid.c_str());

    const char next[] = "/home/lab/sfs/dirty/photo.jpg\0/home/lab/sfs/clean/photo.jpg";
    const ssize_t written = write(to_helper[1], next, sizeof next);
    std::printf("write returned %zd, errno %s: not reached when SIGPIPE ends the process\n", written,
                errno == EPIPE ? "EPIPE" : std::strerror(errno));
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
reset_files() { sudo rm -rf /home/lab/sfs && mkdir -p /home/lab/sfs/dirty /home/lab/sfs/clean && echo pdf > /home/lab/sfs/dirty/report.pdf && echo jpg > /home/lab/sfs/dirty/photo.jpg; }
reset_files
setsid -w bash -c './pipe_lab; code=$?; echo "pipe_lab exit code $code = 128 + $((code - 128)) (SIG$(kill -l $((code - 128))))"'
reset_files
setsid -w bash -c 'strace -e trace=write -e trace-fds=4 -s 200 ./pipe_lab > /dev/null; echo "strace exit code $?"'
# -> helper says "ready"
# -> request: write returned 62
# -> move report.pdf: status "0"
# -> killed bash 5342; sudo has exited
# -> pipe_lab exit code 141 = 128 + 13 (SIGPIPE)
# -> write(4, "/home/lab/sfs/dirty/report.pdf\0/home/lab/sfs/clean/report.pdf\0", 62) = 62
# -> --- SIGCHLD {si_signo=SIGCHLD, si_code=CLD_EXITED, si_pid=5358, si_uid=1000, si_status=0, si_utime=0, si_stime=0} ---
# -> --- SIGCHLD {si_signo=SIGCHLD, si_code=CLD_KILLED, si_pid=5355, si_uid=1000, si_status=SIGKILL, si_utime=0, si_stime=0} ---
# -> write(4, "/home/lab/sfs/dirty/photo.jpg\0/home/lab/sfs/clean/photo.jpg\0", 60) = -1 EPIPE (Broken pipe)
# -> --- SIGPIPE {si_signo=SIGPIPE, si_code=SI_USER, si_pid=5354, si_uid=1000} ---
# -> +++ killed by SIGPIPE +++
# -> strace exit code 141
```

</details>

<div align="center">

| Kênh và lời gọi | Kết quả | errno | Signal | Process gửi |
|:---|:---|:---|:---|:---|
| socket, `send(..., MSG_NOSIGNAL)` | -1 | `EPIPE` | không có | sống, `Move` trả `nullopt` |
| pipe, `write()` | -1, chỉ thấy dưới `strace` | `EPIPE` | `SIGPIPE` | chết, mã thoát 141 = 128 + 13 |

</div>

Đây là lý do comment ở [FileMover.cpp L35-L37](code/mdd/mdd-drive-smc/backend/src/SecurityStorage/FileMover.cpp#L35-L37) chọn socket thay pipe. `write()` trên pipe không có cờ nào thay cho `MSG_NOSIGNAL` ([fs/pipe.c L467-L471](https://github.com/torvalds/linux/blob/v6.8/fs/pipe.c#L467-L471)). Muốn sống sót với pipe, `smc-be` phải bỏ qua `SIGPIPE` cho cả process.

Dòng 5 là chỗ khó nhất. Một file 512 MiB được chuyển từ tmpfs sang ext4, nên `mv` phải chép rồi mới xóa file nguồn. 200 ms sau yêu cầu, chương trình giết bash. Dòng 5a dùng script của sản phẩm. Dòng 5b dùng một bản chép của script đã bỏ ` 9<&0` khỏi lệnh `mv` ([move_files.sh L32](code/mdd/mdd-drive-smc/backend/scripts/SecurityStorage/move_files.sh#L32)):

<details>
<summary>Output</summary>

```bash
sed '32s/ 9<&0//' /home/lab/move_files.sh > /home/lab/move_files_no9.sh; diff /home/lab/move_files.sh /home/lab/move_files_no9.sh
setup() { sudo rm -rf /home/lab/sfs /dev/shm/sfs; mkdir -p /dev/shm/sfs/dirty /home/lab/sfs/clean; head -c 512M /dev/urandom > /dev/shm/sfs/dirty/disk.img; }
setup; df -T /dev/shm/sfs/dirty /home/lab/sfs/clean | awk '{print $2, $7}'; ls -l /dev/shm/sfs/dirty/disk.img | awk '{print $5, $9}'
setsid -w ./mover_lab kill_during /home/lab/move_files.sh /dev/shm/sfs/dirty/disk.img /home/lab/sfs/clean/disk.img & sleep 0.1; sudo ./fds.sh $(pgrep -x mv); wait
setup; setsid -w ./mover_lab kill_during /home/lab/move_files_no9.sh /dev/shm/sfs/dirty/disk.img /home/lab/sfs/clean/disk.img & sleep 0.1; sudo ./fds.sh $(pgrep -x mv); wait
# -> 32c32
# -> <         mv -- "$from" "$to" 9<&0 >/dev/null 2>&1 </dev/null || status=$?
# -> ---
# -> >         mv -- "$from" "$to" >/dev/null 2>&1 </dev/null || status=$?
# -> Type Mounted
# -> tmpfs /dev/shm
# -> ext4 /
# -> 536870912 /dev/shm/sfs/dirty/disk.img
# -> script /home/lab/move_files.sh, usable 1
# -> mv pid 7758 uid 0/0
# ->     fd 0   -> /dev/null              flags 0100000
# ->     fd 1   -> /dev/null              flags 0100001
# ->     fd 2   -> /dev/null              flags 0100001
# ->     fd 3   -> /dev/shm/sfs/dirty/disk.img flags 0500000
# ->     fd 4   -> /home/lab/sfs/clean/disk.img flags 0100001
# ->     fd 9   -> socket:[37050]         flags 02
# ->       0.0 ms  Move called, request sent; mv pid 7758
# ->     225.9 ms  sudo kill -KILL <bash> returned
# ->     228.5 ms  sudo ended
# ->     252.9 ms  Move returned 0: from absent, to 536870912 bytes
# ->     253.0 ms  mv ended
# ->   summary: eof_after_kill 27 ms, mv_ended_at 253 ms, result 0
# -> script /home/lab/move_files_no9.sh, usable 1
# -> mv pid 7790 uid 0/0
# ->     fd 0   -> /dev/null              flags 0100000
# ->     fd 1   -> /dev/null              flags 0100001
# ->     fd 2   -> /dev/null              flags 0100001
# ->     fd 3   -> /dev/shm/sfs/dirty/disk.img flags 0500000
# ->     fd 4   -> /home/lab/sfs/clean/disk.img flags 0100001
# ->       0.0 ms  Move called, request sent; mv pid 7790
# ->     216.0 ms  sudo kill -KILL <bash> returned
# ->     216.1 ms  sudo ended
# ->     216.1 ms  Move returned -1 (StoppedDuringMove): from 536870912 bytes, to 435122176 bytes
# ->     291.5 ms  mv ended
# ->   summary: eof_after_kill 0 ms, mv_ended_at 292 ms, result -1 (StoppedDuringMove)
# ->    5292.0 ms  5 s later: from absent, to 536870912 bytes
```

</details>

<details>
<summary>Output</summary>

```bash
setup() { sudo rm -rf /home/lab/sfs /dev/shm/sfs; mkdir -p /dev/shm/sfs/dirty /home/lab/sfs/clean; head -c 512M /dev/urandom > /dev/shm/sfs/dirty/disk.img; }
for s in move_files.sh move_files_no9.sh; do
    for i in 1 2 3 4 5; do setup; setsid -w ./mover_lab kill_during /home/lab/$s /dev/shm/sfs/dirty/disk.img /home/lab/sfs/clean/disk.img | grep summary; done | tee /tmp/sum_$s
done
for s in move_files.sh move_files_no9.sh; do for f in 3 6; do
    awk -v f=$f '{print $f}' /tmp/sum_$s | sort -n | paste -sd' ' | awk -v s=$s -v f=$f '{print s, (f == 3 ? "eof_after_kill" : "mv_ended_at"), "ms: runs", NF, "median", $((NF + 1) / 2), "min", $1, "max", $NF}'
done; done
sudo rm -rf /home/lab/sfs /dev/shm/sfs
# ->   summary: eof_after_kill 36 ms, mv_ended_at 254 ms, result 0
# ->   summary: eof_after_kill 67 ms, mv_ended_at 287 ms, result 0
# ->   summary: eof_after_kill 69 ms, mv_ended_at 286 ms, result 0
# ->   summary: eof_after_kill 34 ms, mv_ended_at 242 ms, result 0
# ->   summary: eof_after_kill 101 ms, mv_ended_at 320 ms, result 0
# ->   summary: eof_after_kill 1 ms, mv_ended_at 301 ms, result -1 (StoppedDuringMove)
# ->   summary: eof_after_kill 3 ms, mv_ended_at 238 ms, result 0
# ->   summary: eof_after_kill 0 ms, mv_ended_at 310 ms, result -1 (StoppedDuringMove)
# ->   summary: eof_after_kill 1 ms, mv_ended_at 262 ms, result -1 (StoppedDuringMove)
# ->   summary: eof_after_kill 0 ms, mv_ended_at 264 ms, result -1 (StoppedDuringMove)
# -> move_files.sh eof_after_kill ms: runs 5 median 67 min 34 max 101
# -> move_files.sh mv_ended_at ms: runs 5 median 286 min 242 max 320
# -> move_files_no9.sh eof_after_kill ms: runs 5 median 1 min 0 max 3
# -> move_files_no9.sh mv_ended_at ms: runs 5 median 264 min 238 max 310
```

</details>

Ở dòng 5a, `mv` có thêm fd 9 trỏ tới chính socket của helper, cờ `02`: `9<&0` của bash là một `dup2(0, 9)` chỉ cho lệnh đó. Sau khi bash và `sudo` chết, `mv` vẫn giữ một tham chiếu tới `struct file` của socket. Socket chỉ được giải phóng ở lần `fput` cuối, nên `smc-be` không nhận EOF cho tới khi `mv` thoát (mục 8.1). Lúc EOF tới, file đã chuyển xong, và `moveMadeOrNot` trả 0 trong cả 5 lần chạy. Ở dòng 5b, EOF tới 0-3 ms sau khi giết. Ở lần chạy in trên, lúc đó `mv` mới chép được 435122176 trên 536870912 byte (81%). `FileMover` trả `StoppedDuringMove` (-1) trong 4 trên 5 lần chạy, nhưng `mv` mồ côi vẫn chép tiếp và chuyển xong file, ở lần chạy in trên là 75 ms sau EOF. Kết quả mà `smc-be` ghi nhận khi đó sai với trạng thái thật của file. Comment ở [move_files.sh L29-L31](code/mdd/mdd-drive-smc/backend/scripts/SecurityStorage/move_files.sh#L29-L31) mô tả đúng cuộc đua này.

> **EOF trên Unix socket nghĩa là mọi bản sao của đầu kia đã đóng, không phải là process mà mình đang nói chuyện đã chết.** Muốn EOF báo "mọi việc con đã xong", hãy cho từng process con giữ một bản của socket. Muốn EOF tới sớm, hãy đóng bản của con, như `</dev/null` đóng stdin của `mv` trong cùng lệnh đó.

Dòng 6 dừng bình thường: `FileMover` bị hủy, `close()` đầu của nó, `read()` 1 byte của bash nhận 0, vòng `while` kết thúc, bash và `sudo` thoát với mã 0:

<details>
<summary>Output</summary>

```bash
setsid -w strace -T -e trace=socketpair,close,wait4 ./mover_lab stop 2>&1 | grep -vE '^close\([45]\) ' & sleep 0.5
sudo strace -q -p $(pgrep -x bash -u 0 -n) -e trace=read,exit_group -o bash7.trace; wait; cat bash7.trace
for i in 1 2 3 4 5; do setsid -w ./mover_lab stop | tail -1; done | tee /tmp/stop_times
sort -n -k6 /tmp/stop_times | awk '{t[NR] = $6} END {print "runs", NR, "median", t[3], "ms, min", t[1], "max", t[NR]}'
# -> close(3)                                = 0 <0.000020>
# -> close(3)                                = 0 <0.000004>
# -> close(3)                                = 0 <0.000003>
# -> close(3)                                = 0 <0.000003>
# -> close(3)                                = 0 <0.000003>
# -> socketpair(AF_UNIX, SOCK_STREAM|SOCK_CLOEXEC, 0, [3, 4]) = 0 <0.000011>
# -> usable 1, sudo pid 6692
# -> close(3)                                = 0 <0.000080>
# -> wait4(6692, [{WIFEXITED(s) && WEXITSTATUS(s) == 0}], 0, NULL) = 6692 <0.002536>
# -> --- SIGCHLD {si_signo=SIGCHLD, si_code=CLD_EXITED, si_pid=6692, si_uid=1000, si_status=0, si_utime=0, si_stime=0} ---
# -> destructor (close + waitpid) took 3.0 ms
# -> +++ exited with 0 +++
# -> read(0, "", 1)                          = 0
# -> read(255, "", 1968)                     = 0
# -> exit_group(0)                           = ?
# -> +++ exited with 0 +++
# -> destructor (close + waitpid) took 2.1 ms
# -> destructor (close + waitpid) took 3.1 ms
# -> destructor (close + waitpid) took 2.1 ms
# -> destructor (close + waitpid) took 1.9 ms
# -> destructor (close + waitpid) took 2.4 ms
# -> runs 5 median 2.1 ms, min 1.9 max 3.1
```

</details>

`waitpid` trả về khoảng 2 ms sau `close()`. Không cần signal hay lệnh "thoát" riêng: đóng socket là lệnh dừng.

### 11.2. Báo sẵn sàng cho systemd

**Bài toán.** `mdd-power-key` là daemon giữ quyền xử lý nút nguồn thay cho logind, tức giữ một inhibitor của logind (mục 11.3). systemd không được coi nó là đã chạy trước khi nó giữ được quyền đó, vì unit khác và người vận hành dựa vào trạng thái `active`. Daemon cũng cần báo trạng thái bảo vệ hiện tại, để `systemctl status` hiện được.

**Cách làm.** Unit chạy với `Type=notify` và `Restart=always` ([mdd-power-key.service L10-L13](code/mdd/mdd-drive-backend/PowerKey/package/mdd-power-key.service#L10-L13)). systemd đặt biến môi trường `NOTIFY_SOCKET` là địa chỉ socket datagram của PID 1 ([sd_notify(3)](https://manpages.ubuntu.com/manpages/noble/man3/sd_notify.3.html#notes)). Daemon gửi `STATUS=...` mỗi khi trạng thái bảo vệ đổi ([mdd-power-key.cpp L52](code/mdd/mdd-drive-backend/PowerKey/mdd-power-key.cpp#L52)) và gửi `READY=1` chỉ sau khi đã giữ được inhibitor ([L91-L102](code/mdd/mdd-drive-backend/PowerKey/mdd-power-key.cpp#L91-L102)). Hàm gửi là bản tự viết, không dùng libsystemd ([SdNotify.cpp L14-L35](code/mdd/mdd-drive-backend/PowerKey/SdNotify.cpp#L14-L35)):

1. Đọc `NOTIFY_SOCKET`. Không có biến thì không làm gì: process không do systemd chạy.
2. Đường dẫn dài từ 108 byte thì trả `false`. Ký tự đầu là `@` thì đổi thành byte 0, thành địa chỉ abstract (mục 2.3).
3. Tạo một socket `SOCK_DGRAM` mới, không `bind()`, gửi đúng một datagram bằng `sendto()` với `addrlen` = 2 + độ dài đường dẫn, rồi đóng socket.

Mỗi dòng trạng thái là một datagram, nên PID 1 không phải tìm ranh giới message. Datagram không mang tên người gửi: socket gửi không có địa chỉ, và `recvfrom()` trả độ dài địa chỉ 0 (mục 2.4). PID 1 biết ai gửi nhờ `SO_PASSCRED` trên socket nhận của nó: kernel gắn pid, real uid và real gid của người gửi vào mỗi datagram (mục 6.3).

Chương trình dưới đây đóng vai PID 1: nó bind hai socket datagram có `SO_PASSCRED`, một ở `/run/scand/notify.sock` và một ở tên abstract `@scand-notify`. Rồi nó gọi `SdNotify()` của sản phẩm, không sửa, tới cả hai địa chỉ dưới `strace`, và in từng datagram nhận được:

<details>
<summary>Code</summary>

```cpp
// What one sd_notify message looks like on the wire: a supervisor binds a
// SOCK_DGRAM socket with SO_PASSCRED at a path and at an abstract name, and the
// product's SdNotify() (SdNotify.cpp, unchanged) sends to each of them.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra notify_wire.cpp SdNotify.cpp -o notify_wire
//   ./notify_wire recv [padded] &      # supervisor, stops after 4 datagrams
//   ./notify_wire send <socket path>   # READY=1, then a STATUS= line
#include "SdNotify.h"

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>

static const char *errno_name(int e) {
    switch (e) {
    case ENOENT: return "ENOENT";
    case ECONNREFUSED: return "ECONNREFUSED";
    case EADDRINUSE: return "EADDRINUSE";
    case EACCES: return "EACCES";
    default: return "other";
    }
}

static void hex_dump(const unsigned char *p, size_t n) {
    for (size_t off = 0; off < n; off += 16) {
        std::printf("  %04zx ", off);
        for (size_t i = off; i < off + 16; ++i) {
            if (i < n)
                std::printf(" %02x", p[i]);
            else
                std::printf("   ");
        }
        std::printf("  ");
        for (size_t i = off; i < off + 16 && i < n; ++i)
            std::putchar(p[i] >= 0x20 && p[i] < 0x7f ? p[i] : '.');
        std::putchar('\n');
    }
}

// Binds like a supervisor: the path form with its trailing NUL counted by the
// kernel, the abstract form with exactly 2 + strlen(name) bytes (or the whole
// 110-byte struct when padded is set).
static int bind_notify(const char *name, bool padded) {
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_PASSCRED, &on, sizeof(on));
    sockaddr_un sa{};
    sa.sun_family = AF_UNIX;
    size_t len = std::strlen(name);
    std::memcpy(sa.sun_path, name, len);
    socklen_t sa_len = offsetof(sockaddr_un, sun_path) + len;
    if (name[0] == '@') {
        sa.sun_path[0] = '\0';
        if (padded)
            sa_len = sizeof(sa);
    } else {
        unlink(name);
    }
    if (bind(fd, reinterpret_cast<sockaddr *>(&sa), sa_len) != 0) {
        std::printf("bind %s failed: %s\n", name, errno_name(errno));
        return -1;
    }
    sockaddr_un got{};
    socklen_t got_len = sizeof(got);
    getsockname(fd, reinterpret_cast<sockaddr *>(&got), &got_len);
    std::printf("bound %-24s bind len %3u  getsockname len %3u  SO_PASSCRED 1\n", name, sa_len, got_len);
    return fd;
}

static int run_recv(bool padded) {
    const char *names[2] = {"/run/scand/notify.sock", "@scand-notify"};
    pollfd fds[2];
    for (int i = 0; i < 2; ++i) {
        fds[i] = {bind_notify(names[i], padded), POLLIN, 0};
        if (fds[i].fd < 0)
            return 1;
    }
    std::fflush(stdout);
    for (int got = 0; got < 4;) {
        poll(fds, 2, -1);
        for (int i = 0; i < 2; ++i) {
            if (!(fds[i].revents & POLLIN))
                continue;
            unsigned char buf[4096];
            iovec iov{buf, sizeof(buf)};
            sockaddr_un from{};
            alignas(cmsghdr) char ctl[CMSG_SPACE(sizeof(ucred))];
            msghdr msg{};
            msg.msg_name = &from;
            msg.msg_namelen = sizeof(from);
            msg.msg_iov = &iov;
            msg.msg_iovlen = 1;
            msg.msg_control = ctl;
            msg.msg_controllen = sizeof(ctl);
            ssize_t n = recvmsg(fds[i].fd, &msg, 0);
            std::printf("datagram on %s: len %zd  sender addr len %u  msg_flags 0x%x\n", names[i], n,
                        msg.msg_namelen, msg.msg_flags);
            for (cmsghdr *c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
                if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_CREDENTIALS) {
                    ucred cr;
                    std::memcpy(&cr, CMSG_DATA(c), sizeof(cr));
                    std::printf("  SCM_CREDENTIALS cmsg_len %zu (CMSG_LEN(12) = %zu): pid %d uid %u gid %u\n",
                                static_cast<size_t>(c->cmsg_len), static_cast<size_t>(CMSG_LEN(sizeof(ucred))),
                                cr.pid, cr.uid, cr.gid);
                }
            }
            hex_dump(buf, static_cast<size_t>(n));
            std::fflush(stdout);
            ++got;
        }
    }
    return 0;
}

static int run_send(const char *path) {
    const std::string lines[2] = {"READY=1", "STATUS=power key protection protected: lease held"};
    for (const std::string &line : lines) {
        errno = 0;
        bool ok = mdd::powerkey::SdNotify(line, path);
        int e = errno;
        std::printf("sender pid %d uid %u: SdNotify(\"%s\") -> %s%s%s\n", getpid(), getuid(), line.c_str(),
                    ok ? "true" : "false", ok || !e ? "" : ", errno ", ok || !e ? "" : errno_name(e));
        std::fflush(stdout);
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc >= 2 && std::strcmp(argv[1], "recv") == 0)
        return run_recv(argc >= 3 && std::strcmp(argv[2], "padded") == 0);
    if (argc >= 3 && std::strcmp(argv[1], "send") == 0)
        return run_send(argv[2]);
    std::fprintf(stderr, "usage: notify_wire recv [padded] | send <socket path>\n");
    return 2;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra notify_wire.cpp SdNotify.cpp -o notify_wire
sha256sum SdNotify.cpp SdNotify.h UniqueFd.h
# -> b0ac6d564e2c1b5fcc18f96c344c45239eccf72350e243d8959f60a51359401f  SdNotify.cpp
# -> abc5a73e2ec5c3ba0750194a5130a65ee246dba9c9cbd44ad065596339f69535  SdNotify.h
# -> e7f4f01ce3df1a69de903a9147a7553c052df9cbf6c17ec58cec6f6861ce7f4a  UniqueFd.h
sudo install -d -o lab -g lab -m 0755 /run/scand
./notify_wire recv > recv.txt & sleep 0.2
strace -e trace=socket,sendto,close -x -s 200 ./notify_wire send /run/scand/notify.sock
# -> close(3)                                = 0
# -> close(3)                                = 0
# -> close(3)                                = 0
# -> close(3)                                = 0
# -> close(3)                                = 0
# -> socket(AF_UNIX, SOCK_DGRAM|SOCK_CLOEXEC, 0) = 3
# -> sendto(3, "READY=1", 7, MSG_NOSIGNAL, {sa_family=AF_UNIX, sun_path="/run/scand/notify.sock"}, 24) = 7
# -> close(3)                                = 0
# -> sender pid 1681 uid 1000: SdNotify("READY=1") -> true
# -> socket(AF_UNIX, SOCK_DGRAM|SOCK_CLOEXEC, 0) = 3
# -> sendto(3, "STATUS=power key protection protected: lease held", 49, MSG_NOSIGNAL, {sa_family=AF_UNIX, sun_path="/run/scand/notify.sock"}, 24) = 49
# -> close(3)                                = 0
# -> sender pid 1681 uid 1000: SdNotify("STATUS=power key protection protected: lease held") -> true
# -> +++ exited with 0 +++
strace -e trace=socket,sendto,close -x -s 200 ./notify_wire send @scand-notify
# -> close(3)                                = 0
# -> close(3)                                = 0
# -> close(3)                                = 0
# -> close(3)                                = 0
# -> close(3)                                = 0
# -> socket(AF_UNIX, SOCK_DGRAM|SOCK_CLOEXEC, 0) = 3
# -> sendto(3, "READY=1", 7, MSG_NOSIGNAL, {sa_family=AF_UNIX, sun_path=@"scand-notify"}, 15) = 7
# -> close(3)                                = 0
# -> sender pid 1686 uid 1000: SdNotify("READY=1") -> true
# -> socket(AF_UNIX, SOCK_DGRAM|SOCK_CLOEXEC, 0) = 3
# -> sendto(3, "STATUS=power key protection protected: lease held", 49, MSG_NOSIGNAL, {sa_family=AF_UNIX, sun_path=@"scand-notify"}, 15) = 49
# -> close(3)                                = 0
# -> sender pid 1686 uid 1000: SdNotify("STATUS=power key protection protected: lease held") -> true
# -> +++ exited with 0 +++
wait; cat recv.txt
# -> bound /run/scand/notify.sock   bind len  24  getsockname len  25  SO_PASSCRED 1
# -> bound @scand-notify            bind len  15  getsockname len  15  SO_PASSCRED 1
# -> datagram on /run/scand/notify.sock: len 7  sender addr len 0  msg_flags 0x0
# ->   SCM_CREDENTIALS cmsg_len 28 (CMSG_LEN(12) = 28): pid 1681 uid 1000 gid 1000
# ->   0000  52 45 41 44 59 3d 31                             READY=1
# -> datagram on /run/scand/notify.sock: len 49  sender addr len 0  msg_flags 0x0
# ->   SCM_CREDENTIALS cmsg_len 28 (CMSG_LEN(12) = 28): pid 1681 uid 1000 gid 1000
# ->   0000  53 54 41 54 55 53 3d 70 6f 77 65 72 20 6b 65 79  STATUS=power key
# ->   0010  20 70 72 6f 74 65 63 74 69 6f 6e 20 70 72 6f 74   protection prot
# ->   0020  65 63 74 65 64 3a 20 6c 65 61 73 65 20 68 65 6c  ected: lease hel
# ->   0030  64                                               d
# -> datagram on @scand-notify: len 7  sender addr len 0  msg_flags 0x0
# ->   SCM_CREDENTIALS cmsg_len 28 (CMSG_LEN(12) = 28): pid 1686 uid 1000 gid 1000
# ->   0000  52 45 41 44 59 3d 31                             READY=1
# -> datagram on @scand-notify: len 49  sender addr len 0  msg_flags 0x0
# ->   SCM_CREDENTIALS cmsg_len 28 (CMSG_LEN(12) = 28): pid 1686 uid 1000 gid 1000
# ->   0000  53 54 41 54 55 53 3d 70 6f 77 65 72 20 6b 65 79  STATUS=power key
# ->   0010  20 70 72 6f 74 65 63 74 69 6f 6e 20 70 72 6f 74   protection prot
# ->   0020  65 63 74 65 64 3a 20 6c 65 61 73 65 20 68 65 6c  ected: lease hel
# ->   0030  64                                               d
p=/run/scand/notify.sock; echo "2 + ${#p} = $((2 + ${#p}))"
# -> 2 + 22 = 24
n=@scand-notify; echo "2 + ${#n} = $((2 + ${#n}))"
# -> 2 + 13 = 15
```

</details>

<div align="center">

| Trường | Giá trị | Ai đặt | Kernel hay PID 1 kiểm gì |
|:---|:---|:---|:---|
| `addrlen` của `sendto()` | 24 = 2 + 22 (pathname), 15 = 2 + 13 (abstract) | `SdNotify` | lớn hơn 2 và không quá 110. Với abstract, độ dài là một phần của tên (mục 2.3) |
| Dữ liệu | `READY=1`, 7 byte, không có newline hay NUL | `SdNotify` | PID 1 bỏ datagram dài hơn `NOTIFY_BUFFER_MAX` = 4096 byte hay có NUL ở giữa (dòng 4 bên dưới) |
| `SCM_CREDENTIALS` | `cmsg_len` 28 = `CMSG_LEN(12)`, pid 1681, uid 1000, gid 1000 | kernel, vì bên nhận bật `SO_PASSCRED` | không có `CAP_SYS_ADMIN` thì người gửi chỉ đặt được pid của chính nó (mục 6.3) |
| Độ dài địa chỉ người gửi | 0 | kernel | socket gửi không `bind()`, và không được autobind |

</div>

PID 1 nhận trên `/run/systemd/notify`. Chương trình dưới đây chạy với quyền root, lấy một bản sao fd của PID 1 bằng `pidfd_getfd()` (không đọc gì từ nó), rồi đọc các tùy chọn của socket đó:

<details>
<summary>Code</summary>

```cpp
// Reads the socket options of PID 1's notify socket: finds its inode in
// /proc/net/unix, the matching fd in /proc/1/fd, duplicates that fd with
// pidfd_getfd() and calls getsockopt() on the copy (never reads from it).
// Build and run (as root):
//   g++ -std=c++17 -O2 -Wall -Wextra pid1_notify.cpp -o pid1_notify
//   sudo ./pid1_notify
#include <dirent.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

// glibc 2.39 <sys/pidfd.h> has no extern "C" guard, so C++ must add one.
extern "C" {
#include <sys/pidfd.h>
}

static const char *errno_name(int e) {
    switch (e) {
    case EPERM: return "EPERM";
    case ESRCH: return "ESRCH";
    case EBADF: return "EBADF";
    default: return "other";
    }
}

static int get_int(int fd, int opt) {
    int v = -1;
    socklen_t len = sizeof(v);
    getsockopt(fd, SOL_SOCKET, opt, &v, &len);
    return v;
}

int main() {
    const std::string path = "/run/systemd/notify";

    // /proc/net/unix: Num RefCount Protocol Flags Type St Inode Path
    std::ifstream table("/proc/net/unix");
    std::string line, inode, type, state;
    while (std::getline(table, line)) {
        std::istringstream in(line);
        std::string num, ref, proto, flags, ino, name;
        in >> num >> ref >> proto >> flags >> type >> state >> ino >> name;
        if (name == path) {
            inode = ino;
            break;
        }
    }
    std::printf("/proc/net/unix   path %s  Type %s  St %s  Inode %s\n", path.c_str(), type.c_str(), state.c_str(),
                inode.c_str());

    const std::string target = "socket:[" + inode + "]";
    int pid1_fd = -1;
    DIR *dir = opendir("/proc/1/fd");
    for (dirent *e; (e = readdir(dir));) {
        char link[64] = {};
        std::string entry = std::string("/proc/1/fd/") + e->d_name;
        if (readlink(entry.c_str(), link, sizeof(link) - 1) > 0 && target == link)
            pid1_fd = std::atoi(e->d_name);
    }
    closedir(dir);
    std::printf("/proc/1/fd/%d -> %s\n", pid1_fd, target.c_str());

    std::ifstream fdinfo("/proc/1/fdinfo/" + std::to_string(pid1_fd));
    while (std::getline(fdinfo, line))
        if (line.rfind("flags:", 0) == 0) {
            unsigned long fl = std::stoul(line.substr(6), nullptr, 8);
            std::printf("/proc/1/fdinfo   flags 0%lo  O_NONBLOCK %d  O_CLOEXEC %d\n", fl, (fl & O_NONBLOCK) != 0,
                        (fl & O_CLOEXEC) != 0);
        }

    int pidfd = pidfd_open(1, 0);
    int fd = pidfd_getfd(pidfd, pid1_fd, 0);
    if (fd < 0) {
        std::printf("pidfd_getfd failed: %s\n", errno_name(errno));
        return 1;
    }
    sockaddr_un sa{};
    socklen_t sa_len = sizeof(sa);
    getsockname(fd, reinterpret_cast<sockaddr *>(&sa), &sa_len);
    std::printf("getsockname      %s  len %u\n", sa.sun_path, sa_len);
    int t = get_int(fd, SO_TYPE);
    std::printf("SO_TYPE          %d (%s)\n", t, t == SOCK_DGRAM ? "SOCK_DGRAM" : "other");
    std::printf("SO_PASSCRED      %d\n", get_int(fd, SO_PASSCRED));
    std::printf("SO_RCVBUF        %d\n", get_int(fd, SO_RCVBUF));
    std::printf("SO_SNDBUF        %d\n", get_int(fd, SO_SNDBUF));
    close(fd);
    close(pidfd);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra pid1_notify.cpp -o pid1_notify
ls -l /run/systemd/notify
# -> srwxrwxrwx 1 root root 0 Dec 10 04:40 /run/systemd/notify
sudo ss -xap | tr -s ' ' | grep -E '^Netid|/run/systemd/notify '
# -> Netid State Recv-Q Send-Q Local Address:Port Peer Address:Port Process 
# -> u_dgr ESTAB 0 0 /run/systemd/notify 3111 * 0 users:(("systemd",pid=1,fd=18)) 
ino=$(sudo ss -xa | awk '$5 == "/run/systemd/notify" {print $6}'); sudo ss -xap | tr -s ' ' | awk -v i="$ino" '$8 == i'
# -> u_dgr ESTAB 0 0 * 2318 * 3111 users:(("systemd-journal",pid=314,fd=14)) 
sudo ./pid1_notify
# -> /proc/net/unix   path /run/systemd/notify  Type 0002  St 03  Inode 3111
# -> /proc/1/fd/18 -> socket:[3111]
# -> /proc/1/fdinfo   flags 02004002  O_NONBLOCK 1  O_CLOEXEC 1
# -> getsockname      /run/systemd/notify  len 22
# -> SO_TYPE          2 (SOCK_DGRAM)
# -> SO_PASSCRED      1
# -> SO_RCVBUF        16777216
# -> SO_SNDBUF        212992
echo "2 * 8 MiB = $((2 * 8 * 1024 * 1024)), 2 * rmem_max = $((2 * 212992))"
# -> 2 * 8 MiB = 16777216, 2 * rmem_max = 425984
sysctl net.unix.max_dgram_qlen net.core.rmem_max
# -> net.unix.max_dgram_qlen = 512
# -> net.core.rmem_max = 212992
grep -rl max_dgram_qlen /etc/sysctl.conf /etc/sysctl.d /usr/lib/sysctl.d; echo "grep exit $?"
# -> grep exit 1
sudo unshare --net sysctl net.unix.max_dgram_qlen
# -> net.unix.max_dgram_qlen = 10
./notify_wire recv > /dev/null & sleep 0.2
ss -xa | tr -s ' ' | grep 'scand/notify.sock '
# -> u_dgr UNCONN 0 0 /run/scand/notify.sock 15121 * 0 
python3 -c 'import socket; s = socket.socket(socket.AF_UNIX, socket.SOCK_DGRAM); s.connect("/run/scand/notify.sock"); s.close()'
ss -xa | tr -s ' ' | grep 'scand/notify.sock '
# -> u_dgr ESTAB 0 0 /run/scand/notify.sock 15121 * 0 
kill %1; wait
```

</details>

Socket của PID 1 có `SO_PASSCRED` 1, `O_NONBLOCK`, và bộ đệm nhận 16 MiB. systemd xin 8 MiB ([manager.c L101](https://github.com/systemd/systemd/blob/v255.4/src/core/manager.c#L101), [L1081](https://github.com/systemd/systemd/blob/v255.4/src/core/manager.c#L1081)), thử `SO_RCVBUF` trước, rồi dùng `SO_RCVBUFFORCE` khi giá trị bị chặn ([socket-util.c L749-L773](https://github.com/systemd/systemd/blob/v255.4/src/basic/socket-util.c#L749-L773)). `SO_RCVBUF` chặn giá trị ở `rmem_max` rồi nhân đôi, nên tối đa chỉ được 2 × 212992 = 425984 byte ([net/core/sock.c L1258-L1265](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L1258-L1265)). `SO_RCVBUFFORCE` bỏ qua `rmem_max` và vẫn nhân đôi, nên 8 MiB thành 16777216 ([L957-L976](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c#L957-L976)). `SO_SNDBUF` 212992 là giá trị mặc định, vì PID 1 không gửi gì qua socket này. `ss` ghi nó là `ESTAB` dù chính nó chưa `connect()` tới ai. Lý do là `systemd-journald` đã `connect()` một socket datagram tới nó, và `unix_dgram_connect` đặt trạng thái của cả hai đầu ([af_unix.c L1404](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1404)). Bốn lệnh cuối tái hiện điều đó với socket `/run/scand/notify.sock`. Trạng thái này không ảnh hưởng gì tới việc nhận. Hai lệnh `sysctl` in giới hạn hàng đợi nhận mà mục 3.2 đã giải thích: 512 do PID 1 ghi lúc boot, còn một network namespace mới có 10.

Chương trình dưới đây là main của một unit `Type=notify` tạm, `scand-notify-demo`. Nó báo cho PID 1 chỉ bằng `SdNotify()` của sản phẩm, mỗi chế độ một dòng thí nghiệm. Chế độ `revoke` kiểm một quy tắc riêng của systemd, nằm ngoài phạm vi note. Script đi kèm chạy unit bằng `systemd-run`, đọc `systemctl show` mỗi 250 ms và in mỗi lần trạng thái đổi:

<details>
<summary>Code</summary>

```cpp
// A Type=notify service main that reports to systemd with the product's
// SdNotify() (SdNotify.cpp, unchanged). Each mode is one row of the lab.
// Build and run (as the ExecStart of a transient unit):
//   g++ -std=c++17 -O2 -Wall -Wextra scand_ready.cpp SdNotify.cpp -o scand_ready
//   sudo systemd-run --unit=scand-notify-demo -p Type=notify /home/lab/scand_ready ready
// Modes: ready | noready | worker | revoke | big <bytes> | nul
#include "SdNotify.h"

#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

using mdd::powerkey::SdNotify;

static void send(const std::string &state) {
    bool ok = SdNotify(state);
    std::string shown = state.size() > 40 ? state.substr(0, 20) + "..." : state;
    for (char &c : shown)
        if (c == '\0' || c == '\n')
            c = '.';
    std::printf("pid %d: SdNotify(\"%s\") %zu bytes -> %s\n", getpid(), shown.c_str(), state.size(),
                ok ? "true" : "false");
}

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    const char *socket_path = std::getenv("NOTIFY_SOCKET");
    std::printf("main pid %d, NOTIFY_SOCKET=%s\n", getpid(), socket_path ? socket_path : "(unset)");
    std::string mode = argc >= 2 ? argv[1] : "ready";

    if (mode == "ready") {
        send("STATUS=starting");
        sleep(2);
        send("READY=1");
        send("STATUS=protected");
    } else if (mode == "noready") {
        send("STATUS=starting");
    } else if (mode == "worker") {
        send("STATUS=main starting");
        pid_t child = fork();
        if (child == 0) {
            send("STATUS=from worker");
            sleep(1); // stay alive until PID 1 has mapped this pid to the unit
            _exit(0);
        }
        waitpid(child, nullptr, 0);
        send("READY=1");
    } else if (mode == "revoke") {
        send("NOTIFYACCESS=none");
        send("READY=1");
    } else if (mode == "big" && argc >= 3) {
        size_t total = std::strtoul(argv[2], nullptr, 10);
        std::string status = "STATUS=";
        status.resize(total, 'x');
        send(status);
        send("READY=1");
    } else if (mode == "nul") {
        send(std::string("STATUS=scan\0done", 16));
        send("READY=1");
    }
    pause();
    return 0;
}
```

</details>

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Starts a command as the transient unit scand-notify-demo, polls the unit's
# state every 250 ms and prints each change with the time since the start,
# then the unit's journal lines, its Result, and removes the unit.
# Usage: run_unit.sh <poll seconds> [systemd-run options...] -- <command...>
unit=scand-notify-demo
poll_s=$1; shift
opts=(); while [ "$1" != -- ]; do opts+=("$1"); shift; done; shift
cursor=$(sudo journalctl -n 0 --show-cursor -q | sed -n 's/^-- cursor: //p')
t0=$(date +%s%N)
ms() { echo $(( ($(date +%s%N) - t0) / 1000000 )); }
poll() {
    local last="" now
    while [ "$(ms)" -lt $((poll_s * 1000)) ]; do
        now=$(systemctl show -p ActiveState,SubState,StatusText,NotifyAccess,MainPID $unit | sort | tr '\n' ' ')
        [ "$now" != "$last" ] && printf '%5d ms  %s\n' "$(ms)" "$now"
        last=$now
        sleep 0.25
    done
}
poll &
out=$(sudo systemd-run --unit=$unit "${opts[@]}" "$@" 2>&1)
rc=$?
printf '%5d ms  systemd-run exit %d: %s\n' "$(ms)" $rc "$(echo "$out" | sed 's/; invocation ID: .*//' | tr '\n' ' ')"
wait
echo "-- journal (-u $unit -o cat):"
sudo journalctl --after-cursor "$cursor" -u $unit -o cat
echo "-- $(systemctl show -p Result $unit)"
sudo systemctl stop $unit 2>/dev/null; sudo systemctl reset-failed $unit 2>/dev/null; true
```

</details>

Dòng 1 gửi `STATUS=starting`, chờ 2 s, rồi gửi `READY=1` và `STATUS=protected`. Dòng 2 không bao giờ gửi `READY=1`, với `TimeoutStartSec=3s`:

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra scand_ready.cpp SdNotify.cpp -o scand_ready
bash run_unit.sh 4 -p Type=notify -p TimeoutStartSec=10s -- /home/lab/scand_ready ready
# ->    13 ms  ActiveState=inactive MainPID=0 NotifyAccess=none StatusText= SubState=dead 
# ->   276 ms  ActiveState=activating MainPID=3271 NotifyAccess=main StatusText=starting SubState=start 
# ->  2026 ms  systemd-run exit 0: Running as unit: scand-notify-demo.service 
# ->  2106 ms  ActiveState=active MainPID=3271 NotifyAccess=main StatusText=protected SubState=running 
# -> -- journal (-u scand-notify-demo -o cat):
# -> Starting scand-notify-demo.service - /home/lab/scand_ready ready...
# -> main pid 3271, NOTIFY_SOCKET=/run/systemd/notify
# -> pid 3271: SdNotify("STATUS=starting") 15 bytes -> true
# -> pid 3271: SdNotify("READY=1") 7 bytes -> true
# -> pid 3271: SdNotify("STATUS=protected") 16 bytes -> true
# -> Started scand-notify-demo.service - /home/lab/scand_ready ready.
# -> -- Result=success
```

</details>

<details>
<summary>Output</summary>

```bash
bash run_unit.sh 5 -p Type=notify -p TimeoutStartSec=3s -- /home/lab/scand_ready noready
# ->    10 ms  ActiveState=inactive MainPID=0 NotifyAccess=none StatusText= SubState=dead 
# ->   273 ms  ActiveState=activating MainPID=4571 NotifyAccess=main StatusText=starting SubState=start 
# ->  3159 ms  systemd-run exit 1: Job for scand-notify-demo.service failed because a timeout was exceeded. See "systemctl status scand-notify-demo.service" and "journalctl -xeu scand-notify-demo.service" for details. 
# ->  3168 ms  ActiveState=failed MainPID=0 NotifyAccess=main StatusText=starting SubState=failed 
# -> -- journal (-u scand-notify-demo -o cat):
# -> Starting scand-notify-demo.service - /home/lab/scand_ready noready...
# -> main pid 4571, NOTIFY_SOCKET=/run/systemd/notify
# -> pid 4571: SdNotify("STATUS=starting") 15 bytes -> true
# -> scand-notify-demo.service: start operation timed out. Terminating.
# -> scand-notify-demo.service: Failed with result 'timeout'.
# -> Failed to start scand-notify-demo.service - /home/lab/scand_ready noready.
# -> -- Result=timeout
```

</details>

Unit ở `activating` từ lúc chạy tới lúc PID 1 nhận `READY=1`, rồi sang `active` ([service.c L4414-L4421](https://github.com/systemd/systemd/blob/v255.4/src/core/service.c#L4414-L4421)). `StatusText` theo dòng `STATUS=` mới nhất. Không có `READY=1` thì sau 3 s PID 1 ghi `start operation timed out. Terminating.`, gửi `SIGTERM`, và unit kết thúc với `Result=timeout`. Các quy tắc khác của systemd cho unit `Type=notify` thuộc note về systemd, sẽ viết ở `os/linux/systemd/`.

Dòng 3 cho một process con gửi datagram. Process chính gửi `STATUS=main starting`, fork một process con gửi `STATUS=from worker`, rồi gửi `READY=1`:

<details>
<summary>Output</summary>

```bash
bash run_unit.sh 4 -p Type=notify -p TimeoutStartSec=5s -- /home/lab/scand_ready worker
# ->     7 ms  ActiveState=inactive MainPID=0 NotifyAccess=none StatusText= SubState=dead 
# ->   279 ms  ActiveState=activating MainPID=5947 NotifyAccess=main StatusText=main starting SubState=start 
# ->  1023 ms  systemd-run exit 0: Running as unit: scand-notify-demo.service 
# ->  1071 ms  ActiveState=active MainPID=5947 NotifyAccess=main StatusText=main starting SubState=running 
# -> -- journal (-u scand-notify-demo -o cat):
# -> Starting scand-notify-demo.service - /home/lab/scand_ready worker...
# -> main pid 5947, NOTIFY_SOCKET=/run/systemd/notify
# -> pid 5947: SdNotify("STATUS=main starting") 20 bytes -> true
# -> pid 5948: SdNotify("STATUS=from worker") 18 bytes -> true
# -> scand-notify-demo.service: Got notification message from PID 5948, but reception only permitted for main PID 5947
# -> pid 5947: SdNotify("READY=1") 7 bytes -> true
# -> Started scand-notify-demo.service - /home/lab/scand_ready worker.
# -> -- Result=success
```

</details>

Hai điều rút ra từ output:

- **PID 1 quyết định sau khi đã nhận datagram, và người gửi không bao giờ biết.** `SdNotify` của process con trả `true` cả khi PID 1 bỏ message của nó. Kernel đã xếp datagram vào hàng đợi, và việc còn lại là của PID 1.
- **Quyết định dựa trên pid trong `SCM_CREDENTIALS`, so với main PID của unit.** Process con có pid khác, nên bị bỏ. PID 1 tìm unit bằng cgroup của pid đó, sau khi đọc datagram ([manager.c L2711-L2714](https://github.com/systemd/systemd/blob/v255.4/src/core/manager.c#L2711-L2714)).
Sản phẩm gửi mọi dòng từ process chính, nên bộ lọc mặc định này nhận hết.

Dòng 4 đổi nội dung datagram. Script dưới đây chạy `scand_ready` thành cùng unit `Type=notify` đó với một trong ba đầu vào: `STATUS=` dài đúng 4096 byte, dài 4097 byte, hoặc có một byte NUL ở giữa. Nó in `ActiveState`, độ dài của `StatusText`, rồi các dòng journal của cả PID 1 lẫn unit:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Starts scand_ready <args> as the Type=notify unit scand-notify-demo, then
# prints the unit state, the length of its StatusText, and the journal lines
# of PID 1 and of the unit since the start; stops the unit.
# Usage: notify_case.sh <scand_ready args...>
unit=scand-notify-demo
cursor=$(sudo journalctl -n 0 --show-cursor -q | sed -n 's/^-- cursor: //p')
sudo systemd-run --unit=$unit -p Type=notify -p TimeoutStartSec=5s /home/lab/scand_ready "$@" 2>&1 |
    sed 's/; invocation ID: .*//'
sleep 0.5
status=$(systemctl show -p StatusText --value $unit)
echo "ActiveState=$(systemctl show -p ActiveState --value $unit) StatusText length ${#status}"
echo "-- journal (_PID=1 + _SYSTEMD_UNIT=$unit.service -o cat):"
sudo journalctl --after-cursor "$cursor" -o cat _PID=1 + _SYSTEMD_UNIT=$unit.service
sudo systemctl stop $unit
```

</details>

<details>
<summary>Output</summary>

```bash
getconf PIPE_BUF /
# -> 4096
bash notify_case.sh big 4096
# -> Running as unit: scand-notify-demo.service
# -> ActiveState=active StatusText length 4089
# -> -- journal (_PID=1 + _SYSTEMD_UNIT=scand-notify-demo.service -o cat):
# -> Starting scand-notify-demo.service - /home/lab/scand_ready big 4096...
# -> main pid 8323, NOTIFY_SOCKET=/run/systemd/notify
# -> pid 8323: SdNotify("STATUS=xxxxxxxxxxxxx...") 4096 bytes -> true
# -> pid 8323: SdNotify("READY=1") 7 bytes -> true
# -> Started scand-notify-demo.service - /home/lab/scand_ready big 4096.
bash notify_case.sh big 4097
# -> Running as unit: scand-notify-demo.service
# -> ActiveState=active StatusText length 0
# -> -- journal (_PID=1 + _SYSTEMD_UNIT=scand-notify-demo.service -o cat):
# -> Starting scand-notify-demo.service - /home/lab/scand_ready big 4097...
# -> main pid 8341, NOTIFY_SOCKET=/run/systemd/notify
# -> pid 8341: SdNotify("STATUS=xxxxxxxxxxxxx...") 4097 bytes -> true
# -> pid 8341: SdNotify("READY=1") 7 bytes -> true
# -> Received notify message exceeded maximum size. Ignoring.
# -> Started scand-notify-demo.service - /home/lab/scand_ready big 4097.
bash notify_case.sh nul
# -> Running as unit: scand-notify-demo.service
# -> ActiveState=active StatusText length 0
# -> -- journal (_PID=1 + _SYSTEMD_UNIT=scand-notify-demo.service -o cat):
# -> Starting scand-notify-demo.service - /home/lab/scand_ready nul...
# -> main pid 8359, NOTIFY_SOCKET=/run/systemd/notify
# -> pid 8359: SdNotify("STATUS=scan.done") 16 bytes -> true
# -> pid 8359: SdNotify("READY=1") 7 bytes -> true
# -> Received notify message with embedded NUL bytes. Ignoring.
# -> Started scand-notify-demo.service - /home/lab/scand_ready nul.
k=STATUS=; echo "4096 - ${#k} = $((4096 - ${#k})), sizeof(buf) = NOTIFY_BUFFER_MAX + 1 = $((4096 + 1))"
# -> 4096 - 7 = 4089, sizeof(buf) = NOTIFY_BUFFER_MAX + 1 = 4097
```

</details>

PID 1 nhận vào `char buf[NOTIFY_BUFFER_MAX+1]`, với `NOTIFY_BUFFER_MAX` là `PIPE_BUF` ([constants.h L60](https://github.com/systemd/systemd/blob/v255.4/src/basic/constants.h#L60)), tức 4096 như `getconf` in ra. Nó chỉ cho kernel chép `sizeof(buf) - 1` = 4096 byte ([manager.c L2605-L2608](https://github.com/systemd/systemd/blob/v255.4/src/core/manager.c#L2605-L2608)) và gọi `recvmsg()` với cờ `MSG_TRUNC` ([L2636](https://github.com/systemd/systemd/blob/v255.4/src/core/manager.c#L2636)), nên kernel trả độ dài thật của datagram dù chỉ chép 4096 byte (mục 3.1). Datagram 4096 byte được nhận: `n` = 4096 nhỏ hơn `sizeof(buf)` = 4097, và `StatusText` dài 4096 - 7 = 4089 byte. Datagram 4097 byte bị bỏ với dòng `Received notify message exceeded maximum size. Ignoring.` ([L2681-L2684](https://github.com/systemd/systemd/blob/v255.4/src/core/manager.c#L2681-L2684)). Datagram có NUL ở giữa cũng bị bỏ, vì PID 1 chỉ chấp nhận một byte NUL ở cuối ([L2686-L2691](https://github.com/systemd/systemd/blob/v255.4/src/core/manager.c#L2686-L2691)). Cả ba lần `SdNotify` đều trả `true`, và `READY=1` gửi sau vẫn được nhận, nên unit vẫn `active`: người gửi không biết datagram trước đã bị bỏ. Hai dòng cảnh báo được ghi dưới PID 1 chứ không gắn với unit, nên `journalctl -u` không thấy chúng, và script phải lọc thêm theo `_PID=1`.

### 11.3. Inhibitor của logind qua D-Bus

**Bài toán.** Bấm nút nguồn thì logind tắt máy. MetaDefender Drive cần tự quyết định việc đó, ví dụ hỏi người dùng trước. Quyền chặn logind phải kéo dài đúng bằng đời của daemon: daemon chết vì bất cứ lý do gì, kể cả `SIGKILL`, thì nút nguồn phải hoạt động lại ngay mà không cần ai dọn.

**Cách làm.** Daemon gọi method `Inhibit("handle-power-key", "MetaDefender Drive", ..., "block")` của logind qua system bus ([LogindBus.cpp L64-L66](code/mdd/mdd-drive-backend/PowerKey/LogindBus.cpp#L64-L66)). logind tạo một FIFO trong `/run/systemd/inhibit/`, tự giữ đầu đọc, và trả đầu ghi trong câu trả lời, kiểu `h` (`UNIX_FD`). Inhibitor còn hiệu lực chừng nào đầu ghi hay một bản sao của nó còn mở ở bất cứ đâu ([org.freedesktop.login1(5)](https://manpages.ubuntu.com/manpages/noble/man5/org.freedesktop.login1.5.html#Methods)). Đầu ghi này đóng vai một lease: inhibitor còn chừng nào fd còn mở. Daemon đọc fd từ câu trả lời, nhân bản nó bằng `fcntl(received, F_DUPFD_CLOEXEC, 3)`, rồi giải phóng câu trả lời ([L74-L77](code/mdd/mdd-drive-backend/PowerKey/LogindBus.cpp#L74-L77)). Giao thức D-Bus chưa có note riêng, sẽ viết ở `multithread/process/ipc/dbus/`; mục này chỉ xét phần Unix socket của nó. Một lần gọi `Inhibit` dùng cả ba cơ chế chính của note:

<div align="center">

| Bước | Cơ chế | Mục |
|:---|:---|:---|
| `dbus-daemon` biết client là uid 0 | `SO_PEERCRED` trên kết nối đã `accept()` | 6.1 |
| Đầu ghi của FIFO đi từ logind, qua `dbus-daemon`, tới daemon | `SCM_RIGHTS` trên hai kết nối Unix stream | 7 |
| Inhibitor tự hết khi daemon chết | FIFO báo `EPOLLHUP` khi bản sao cuối của đầu ghi đóng | 8.1 |

</div>

Các lab của mục này chạy trong thư mục `/home/lab/inhibit` của máy ảo, với user `lab` và quy tắc `sudo` như ở mục 11.1. Chương trình cần header của libsystemd, cài đúng phiên bản của systemd trong máy ảo để `apt` không nâng cấp systemd:

```bash
mkdir -p /home/lab/inhibit
sudo apt-get install -y --no-install-recommends libsystemd-dev=255.4-1ubuntu8.18
```

Chương trình dưới đây lấy inhibitor đúng như `LogindBus::Acquire`: cùng lời gọi, cùng bốn tham số, cùng phép `F_DUPFD_CLOEXEC`. Nó in fd mà câu trả lời giữ, bản nhân, và những gì còn lại sau khi câu trả lời bị giải phóng. Script đi kèm xem cùng inhibitor từ phía logind:

<details>
<summary>Code</summary>

```cpp
// power_guard: takes logind's "handle-power-key" block inhibitor the way the
// product's LogindBus::Acquire does, shows the fd in the reply and its dup, then
// holds the lease until killed. Linked with -lsystemd (the product dlopens
// libsystemd.so.0 instead; the calls are the same).
// Modes (one input each): hold, nobus (close the bus after acquiring),
// fork (child sleeps 3 s, no exec), exec (child execs /bin/sleep 3),
// exec-nocloexec (as exec, but the lease is dup'ed with F_DUPFD).
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra power_guard.cpp -o power_guard -lsystemd
//   sudo ./power_guard hold
#include <systemd/sd-bus.h>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>

static const char *errno_name(int e) {
    switch (e) {
    case ENOENT: return "ENOENT";
    case EBADF: return "EBADF";
    case EACCES: return "EACCES";
    case EPERM: return "EPERM";
    default: return "other";
    }
}

static std::string flag_names(unsigned flags) {
    std::string s;
    switch (flags & O_ACCMODE) {
    case O_RDONLY: s = "O_RDONLY"; break;
    case O_WRONLY: s = "O_WRONLY"; break;
    default: s = "O_RDWR"; break;
    }
    if (flags & O_NONBLOCK) s += "|O_NONBLOCK";
    if (flags & 0100000) s += "|O_LARGEFILE";
    if (flags & O_CLOEXEC) s += "|O_CLOEXEC";
    return s;
}

static std::string link_of(int fd) {
    char path[64], target[256];
    std::snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
    const ssize_t n = readlink(path, target, sizeof target - 1);
    if (n < 0) return std::string("readlink: ") + errno_name(errno);
    target[n] = '\0';
    return target;
}

static unsigned fdinfo_flags(int fd) {
    std::ifstream in("/proc/self/fdinfo/" + std::to_string(fd));
    std::string key;
    unsigned value = 0;
    while (in >> key) {
        if (key == "flags:") {
            in >> std::oct >> value;
            break;
        }
    }
    return value;
}

static void show_fd(const char *label, int fd) {
    std::printf("%-26s %d -> %s\n", label, fd, link_of(fd).c_str());
    const unsigned flags = fdinfo_flags(fd);
    std::printf("  %-24s 0%o = %s\n", "fdinfo flags", flags, flag_names(flags).c_str());
}

int main(int argc, char **argv) {
    const std::string mode = argc > 1 ? argv[1] : "hold";
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::printf("%-26s %s\n", "mode", mode.c_str());
    std::printf("%-26s %d (uid %d)\n", "power_guard pid", getpid(), getuid());

    sd_bus *bus = nullptr;
    int r = sd_bus_open_system(&bus);
    if (r < 0) {
        std::printf("sd_bus_open_system: %s\n", std::strerror(-r));
        return 1;
    }
    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_message *reply = nullptr;
    r = sd_bus_call_method(bus, "org.freedesktop.login1", "/org/freedesktop/login1",
                           "org.freedesktop.login1.Manager", "Inhibit", &error, &reply, "ssss",
                           "handle-power-key", "MetaDefender Drive",
                           "The power button asks MetaDefender Drive before the Drive powers off",
                           "block");
    if (r < 0) {
        std::printf("Inhibit failed: %s\n", error.message ? error.message : std::strerror(-r));
        sd_bus_error_free(&error);
        return 1;
    }
    int received = -1;
    r = sd_bus_message_read_basic(reply, 'h', &received);
    std::printf("%-26s r=%d\n", "read_basic('h')", r);
    show_fd("received (reply owns it)", received);

    const int cmd = mode == "exec-nocloexec" ? F_DUPFD : F_DUPFD_CLOEXEC;
    const int lease = fcntl(received, cmd, 3);
    show_fd(cmd == F_DUPFD ? "lease (F_DUPFD, 3)" : "lease (F_DUPFD_CLOEXEC, 3)", lease);
    struct stat st{};
    fstat(lease, &st);
    std::printf("  %-24s %s, mode 0%o, uid %u, ino %lu\n", "fstat",
                S_ISFIFO(st.st_mode) ? "FIFO" : "not a FIFO", st.st_mode & 07777,
                st.st_uid, static_cast<unsigned long>(st.st_ino));

    sd_bus_message_unref(reply);
    sd_bus_error_free(&error);
    std::printf("after sd_bus_message_unref(reply):\n");
    std::printf("  %-24s %s\n", ("fd " + std::to_string(received)).c_str(),
                link_of(received).c_str());
    std::printf("  %-24s %s\n", ("fd " + std::to_string(lease)).c_str(), link_of(lease).c_str());

    if (mode == "nobus") {
        sd_bus_flush_close_unref(bus);
        bus = nullptr;
        std::printf("%-26s closed (sd_bus_flush_close_unref)\n", "system bus");
    }
    if (mode == "fork" || mode == "exec" || mode == "exec-nocloexec") {
        const pid_t child = fork();
        if (child == 0) {
            if (mode == "fork") {
                sleep(3);
                _exit(0);
            }
            execl("/bin/sleep", "sleep", "3", static_cast<char *>(nullptr));
            _exit(127);
        }
        std::printf("%-26s %d (%s)\n", "child pid", child,
                    mode == "fork" ? "sleep(3), no exec" : "execs /bin/sleep 3");
    }
    std::printf("holding the lease on fd %d\n", lease);
    for (;;) {
        if (waitpid(-1, nullptr, 0) < 0) pause();
    }
}
```

</details>

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# row1.sh: start power_guard, then look at the same lease from logind's side.
# Run: bash row1.sh
set -u
cd /home/lab/inhibit
sudo ./power_guard hold > guard.log 2>&1 &
until grep -q '^holding' guard.log 2>/dev/null; do sleep 0.05; done
cat guard.log
pid=$(awk '/^power_guard pid/{print $3}' guard.log)
ref=$(awk '/^lease/{print $NF}' guard.log)
id=$(basename "$ref" .ref)
echo "--- systemd-inhibit --list"
systemd-inhibit --list --no-pager
echo "--- ls -l /run/systemd/inhibit/"
ls -l /run/systemd/inhibit/
echo "--- state file /run/systemd/inhibit/$id"
sudo cat "/run/systemd/inhibit/$id"
logind=$(systemctl show -p MainPID --value systemd-logind)
echo "--- systemd-logind (pid $logind) descriptors on $ref"
for fd in $(sudo find /proc/$logind/fd -lname "$ref" -printf '%f\n'); do
    printf 'fd %s -> %s, %s\n' "$fd" "$(sudo readlink /proc/$logind/fd/$fd)" \
        "$(sudo grep -E '^(flags|ino)' /proc/$logind/fdinfo/$fd | tr '\t\n' '  ')"
done
echo "--- stat $ref"
stat -c '%F, mode %a, owner %u, inode %i' "$ref"
sudo kill -KILL "$pid"
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra power_guard.cpp -o power_guard -lsystemd
bash row1.sh
# -> mode                       hold
# -> power_guard pid            3672 (uid 0)
# -> read_basic('h')            r=1
# -> received (reply owns it)   4 -> /run/systemd/inhibit/14.ref
# ->   fdinfo flags             02104001 = O_WRONLY|O_NONBLOCK|O_LARGEFILE|O_CLOEXEC
# -> lease (F_DUPFD_CLOEXEC, 3) 5 -> /run/systemd/inhibit/14.ref
# ->   fdinfo flags             02104001 = O_WRONLY|O_NONBLOCK|O_LARGEFILE|O_CLOEXEC
# ->   fstat                    FIFO, mode 0600, uid 0, ino 1971
# -> after sd_bus_message_unref(reply):
# ->   fd 4                     readlink: ENOENT
# ->   fd 5                     /run/systemd/inhibit/14.ref
# -> holding the lease on fd 5
# -> --- systemd-inhibit --list
# -> WHO                UID USER PID  COMM         WHAT             WHY                                                                  MODE
# -> MetaDefender Drive 0   root 3672 power_guard  handle-power-key The power button asks MetaDefender Drive before the Drive powers off block
# -> ModemManager       0   root 798  ModemManager sleep            ModemManager needs to reset devices                                  delay
# ->
# -> 2 inhibitors listed.
# -> --- ls -l /run/systemd/inhibit/
# -> total 8
# -> -rw-r--r-- 1 root root 163 Dec 10 04:41 1
# -> prw------- 1 root root   0 Dec 10 04:41 1.ref
# -> -rw-r--r-- 1 root root 215 Dec 10 04:51 14
# -> prw------- 1 root root   0 Dec 10 04:51 14.ref
# -> --- state file /run/systemd/inhibit/14
# -> # This is private data. Do not parse.
# -> WHAT=handle-power-key
# -> MODE=block
# -> UID=0
# -> PID=3672
# -> WHO=MetaDefender Drive
# -> WHY=The power button asks MetaDefender Drive before the Drive powers off
# -> FIFO=/run/systemd/inhibit/14.ref
# -> --- systemd-logind (pid 725) descriptors on /run/systemd/inhibit/14.ref
# -> fd 24 -> /run/systemd/inhibit/14.ref, flags: 02104000 ino: 1971 
# -> --- stat /run/systemd/inhibit/14.ref
# -> fifo, mode 600, owner 0, inode 1971
```

</details>

fd nhận được là fd 4, trỏ tới `14.ref`, với cờ `O_WRONLY|O_NONBLOCK`: đúng cờ mà logind dùng khi mở đầu ghi ([logind-inhibit.c L333](https://github.com/systemd/systemd/blob/v255.4/src/login/logind-inhibit.c#L333)), vì `SCM_RIGHTS` chuyển chính open file description (mục 7.2). Riêng `O_CLOEXEC` là cờ của fd bên nhận, do sd-bus gọi `recvmsg()` với `MSG_CMSG_CLOEXEC`. Sau `sd_bus_message_unref`, fd 4 không còn, vì câu trả lời sở hữu các fd nó mang và đóng chúng khi bị giải phóng. Bản nhân, fd 5, còn sống, và giữ inhibitor. Suy ra: không nhân bản thì inhibitor kết thúc ngay khi câu trả lời được giải phóng, vì fd 4 là bản duy nhất trong daemon. logind giữ đầu đọc ở fd 24, cùng inode với đầu ghi.

Script dưới đây chạy lại chương trình dưới `strace`, chỉ với các lời gọi socket của một client D-Bus: tạo socket, `bind()`, `connect()` tới system bus, đọc credentials của bên kia, và `recvmsg()`. Nó in thêm nhóm phụ và nhãn AppArmor của PID 1 và của `power_guard`:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# row2.sh: run power_guard under strace, then show the socket calls of a D-Bus
# client: connect to the system bus, read the peer credentials of the bus
# socket, and receive the inhibitor fd with SCM_RIGHTS.
# Run (next to the built power_guard): bash row2.sh
set -u
cd /home/lab/inhibit
rm -f pg.strace guard.log
(sudo strace -f -x -s 256 -e trace=socket,bind,connect,getsockopt,recvmsg -o pg.strace \
    ./power_guard hold > guard.log; true) 2>/dev/null &
strace_job=$!
until grep -q '^holding' guard.log 2>/dev/null; do sleep 0.05; done
grep -E '^(power_guard pid|received|lease)' guard.log
pid=$(awk '/^power_guard pid/{print $3}' guard.log)
echo "--- supplementary groups and security label: PID 1 (systemd), then power_guard"
sudo grep Groups /proc/1/status /proc/$pid/status
sudo cat /proc/1/attr/current /proc/$pid/attr/current
sudo kill -KILL "$pid"
wait "$strace_job"
echo "--- strace: socket, bind, connect, peer credentials"
grep -E ' (socket|bind|connect)\(|SO_PEER' pg.strace
echo "--- strace: the recvmsg that carries SCM_RIGHTS, then the next recvmsg on its fd"
awk '!fd && /recvmsg\(/ && /SCM_RIGHTS/ { match($0, /recvmsg\([0-9]+,/); fd = substr($0, RSTART, RLENGTH); print; next }
     fd && index($0, fd) { print; exit }' pg.strace |
    sed -E 's/msg_name=NULL, msg_namelen=0, //'
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra power_guard.cpp -o power_guard -lsystemd
bash row2.sh
# -> power_guard pid            1527 (uid 0)
# -> received (reply owns it)   4 -> /run/systemd/inhibit/4.ref
# -> lease (F_DUPFD_CLOEXEC, 3) 5 -> /run/systemd/inhibit/4.ref
# -> --- supplementary groups and security label: PID 1 (systemd), then power_guard
# -> /proc/1/status:Groups:	 
# -> /proc/1527/status:Groups:	0 
# -> unconfined
# -> unconfined
# -> --- strace: socket, bind, connect, peer credentials
# -> 1527  socket(AF_UNIX, SOCK_STREAM|SOCK_CLOEXEC|SOCK_NONBLOCK, 0) = 3
# -> 1527  bind(3, {sa_family=AF_UNIX, sun_path=@"8d4dda6a2f211514/bus/power_guard/system"}, 42) = 0
# -> 1527  connect(3, {sa_family=AF_UNIX, sun_path="/run/dbus/system_bus_socket"}, 30) = 0
# -> 1527  getsockopt(3, SOL_SOCKET, SO_PEERCRED, {pid=1, uid=0, gid=0}, [12]) = 0
# -> 1527  getsockopt(3, SOL_SOCKET, SO_PEERSEC, "unconfined", [64 => 10]) = 0
# -> 1527  getsockopt(3, SOL_SOCKET, SO_PEERGROUPS, 0x63da144e7cb0, [256 => 0]) = 0
# -> --- strace: the recvmsg that carries SCM_RIGHTS, then the next recvmsg on its fd
# -> 1527  recvmsg(3, {msg_iov=[{iov_base="\x6c\x02\x01\x01\x04\x00\x00\x00\x97\x00\x00\x00\x35\x00\x00\x00\x05\x01\x75\x00\x02\x00\x00\x00", iov_len=24}], msg_iovlen=1, msg_control=[{cmsg_len=20, cmsg_level=SOL_SOCKET, cmsg_type=SCM_RIGHTS, cmsg_data=[4]}], msg_controllen=24, msg_flags=MSG_CMSG_CLOEXEC}, MSG_DONTWAIT|MSG_CMSG_CLOEXEC) = 24
# -> 1527  recvmsg(3, {msg_iov=[{iov_base="\x06\x01\x73\x00\x05\x00\x00\x00\x3a\x31\x2e\x33\x34\x00\x00\x00\x08\x01\x67\x00\x01\x68\x00\x00\x09\x01\x75\x00\x01\x00\x00\x00\x07\x01\x73\x00\x04\x00\x00\x00\x3a\x31\x2e\x33\x00\x00\x00\x00\x00\x00\x00\x00", iov_len=52}], msg_iovlen=1, msg_controllen=0, msg_flags=MSG_CMSG_CLOEXEC}, MSG_DONTWAIT|MSG_CMSG_CLOEXEC) = 52
```

</details>

Output cho thấy ba điều về cách D-Bus dùng Unix socket:

- **Client thấy credentials của systemd, không phải của `dbus-daemon`.** Ngay sau `connect()`, sd-bus đọc ba tùy chọn của bên kia ([bus-socket.c L640-L652](https://github.com/systemd/systemd/blob/v255.4/src/libsystemd/sd-bus/bus-socket.c#L640-L652)). `SO_PEERCRED` cho pid 1, uid 0. `SO_PEERGROUPS` trả 0 byte, tức không có nhóm phụ nào: khớp dòng `Groups:` rỗng của PID 1, không khớp `Groups: 0` của `power_guard`. `SO_PEERSEC` trả nhãn của LSM, ở đây là nhãn AppArmor `unconfined` dài 10 byte, bằng nhãn trong `/proc/1/attr/current`. `dbus-daemon` chạy với uid 101, nên các giá trị này không phải của nó. Socket `/run/dbus/system_bus_socket` do systemd tạo và `listen()` rồi trao cho `dbus-daemon` (socket activation). `unix_listen` lưu credentials của process gọi `listen()` vào socket đang listen ([af_unix.c L745-L746](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L745-L746)), và `unix_stream_connect` chép chúng sang socket của client ([L1629-L1630](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c#L1629-L1630)), như mục 6.1 đã nói.
- **fd tới cùng lần `recvmsg()` đầu tiên của message.** sd-bus đọc trước 24 byte (`iov_len=24`): 16 byte header cố định cộng 8, con số do sd-bus chọn để biết độ dài message trước khi đọc phần còn lại ([bus-socket.c L1159-L1160](https://github.com/systemd/systemd/blob/v255.4/src/libsystemd/sd-bus/bus-socket.c#L1159-L1160)). Lần đọc đó trả kèm `cmsg_len=20`, `SCM_RIGHTS`, `cmsg_data=[4]`. 20 là `CMSG_LEN(sizeof(int))`: 16 byte header của control message cộng một `int` (mục 7.1). Lần `recvmsg()` sau đọc 52 byte còn lại và không có control message nào.
- **Thân message chứa chỉ số, không chứa số fd.** Byte 4-7 của lần đọc đầu, `\x04\x00\x00\x00`, là độ dài thân message: 4 byte, nằm ở cuối message ([đặc tả D-Bus L1505-1553](https://gitlab.freedesktop.org/dbus/dbus/-/blob/dbus-1.14.10/doc/dbus-specification.xml#L1505-1553)). Bốn byte cuối của lần đọc thứ hai đều bằng 0: một giá trị kiểu `h` (`UNIX_FD`) bằng 0, tức chỉ số vào mảng fd đi kèm message ([L1416-1423](https://gitlab.freedesktop.org/dbus/dbus/-/blob/dbus-1.14.10/doc/dbus-specification.xml#L1416-1423)). Số fd ở mỗi process một khác, nên giao thức không ghi số fd vào byte dữ liệu. Bên nhận đổi chỉ số 0 thành fd 4 của chính nó.

Chương trình dưới đây gắn `strace` vào `dbus-daemon` của system bus trong lúc client kết nối, và theo dõi logind hỏi `dbus-daemon` client là ai:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# row3.sh: watch the system bus dbus-daemon accept power_guard's connection and
# read its peer credentials, then show what logind learns about the same caller.
# Run: bash row3.sh
set -u
cd /home/lab/inhibit
rm -f dd.strace guard.log lm.txt
dbus=$(systemctl show -p MainPID --value dbus.service)
echo "system bus daemon: pid $dbus, $(tr '\0' ' ' < /proc/$dbus/cmdline)"
echo "--- who holds the listening socket /run/dbus/system_bus_socket"
sudo ss -xlp | grep -E '^Netid|system_bus_socket'
sudo timeout 6 env SYSTEMD_UTF8=0 busctl monitor org.freedesktop.login1 > lm.txt 2>/dev/null &
sleep 1
(sudo strace -p "$dbus" -x -s 64 -e trace=accept4,getsockopt,recvmsg -o dd.strace; true) 2>/dev/null &
sleep 1
sudo ./power_guard hold > guard.log 2>&1 &
until grep -q '^holding' guard.log 2>/dev/null; do sleep 0.05; done
pid=$(awk '/^power_guard pid/{print $3}' guard.log)
echo "power_guard pid $pid"
sleep 0.5
sudo kill -INT "$(pgrep -x strace)"
fd=$(awk '/accept4\(/{print $NF; exit}' dd.strace)
echo "--- dbus-daemon: accept4, then getsockopt and the first recvmsg calls on fd $fd"
grep -E "accept4\(|^(getsockopt|recvmsg)\($fd," dd.strace | head -6 |
    sed -E 's/msg_name=NULL, msg_namelen=0, //'
echo "--- logind asks dbus-daemon about the caller (busctl monitor, label bytes dropped)"
awk 'BEGIN { RS = ""; FS = "\n" }
     /Member=GetConnection/ { match($0, / Cookie=[0-9]+/); want[substr($0, RSTART + 8, RLENGTH - 8)] = 1; print; print ""; next }
     match($0, /ReplyCookie=[0-9]+/) && (substr($0, RSTART + 12, RLENGTH - 12) in want) { print; print "" }' lm.txt |
    sed -E 's/  Timestamp="[^"]*"//; /UniqueName=/d' | grep -v 'BYTE '
echo "--- systemd-inhibit --list"
systemd-inhibit --list --no-pager
sudo kill -KILL "$pid"
```

</details>

<details>
<summary>Output</summary>

```bash
bash row3.sh
# -> system bus daemon: pid 672, @dbus-daemon --system --address=systemd: --nofork --nopidfile --systemd-activation --syslog-only 
# -> --- who holds the listening socket /run/dbus/system_bus_socket
# -> Netid State  Recv-Q Send-Q                                   Local Address:Port  Peer Address:PortProcess                                                          
# -> u_str LISTEN 0      4096                       /run/dbus/system_bus_socket 5002             * 0    users:(("dbus-daemon",pid=672,fd=3),("systemd",pid=1,fd=77))    
# -> power_guard pid 4180
# -> --- dbus-daemon: accept4, then getsockopt and the first recvmsg calls on fd 20
# -> accept4(3, {sa_family=AF_UNIX, sun_path=@"fb90cac977487"}, [16 => 42], SOCK_CLOEXEC) = 20
# -> getsockopt(20, SOL_SOCKET, SO_PEERSEC, "unconfined", [128 => 10]) = 0
# -> recvmsg(20, {msg_iov=[{iov_base="\x00", iov_len=1}], msg_iovlen=1, msg_controllen=0, msg_flags=0}, 0) = 1
# -> getsockopt(20, SOL_SOCKET, SO_PEERCRED, {pid=4180, uid=0, gid=0}, [12]) = 0
# -> getsockopt(20, SOL_SOCKET, SO_PEERSEC, "unconfined", [1024 => 10]) = 0
# -> getsockopt(20, SOL_SOCKET, SO_PEERGROUPS, [0], [1024 => 4]) = 0
# -> --- logind asks dbus-daemon about the caller (busctl monitor, label bytes dropped)
# -> > Type=method_call  Endian=l  Flags=0  Version=1 Cookie=1032
# ->   Sender=:1.3  Destination=org.freedesktop.DBus  Path=/org/freedesktop/DBus  Interface=org.freedesktop.DBus  Member=GetConnectionUnixUser
# ->   MESSAGE "s" {
# ->           STRING ":1.197";
# ->   };
# ->
# -> > Type=method_return  Endian=l  Flags=1  Version=1 Cookie=139  ReplyCookie=1032
# ->   Sender=org.freedesktop.DBus  Destination=:1.3
# ->   MESSAGE "u" {
# ->           UINT32 0;
# ->   };
# ->
# -> > Type=method_call  Endian=l  Flags=0  Version=1 Cookie=1033
# ->   Sender=:1.3  Destination=org.freedesktop.DBus  Path=/org/freedesktop/DBus  Interface=org.freedesktop.DBus  Member=GetConnectionCredentials
# ->   MESSAGE "s" {
# ->           STRING ":1.197";
# ->   };
# ->
# -> > Type=method_return  Endian=l  Flags=1  Version=1 Cookie=140  ReplyCookie=1033
# ->   Sender=org.freedesktop.DBus  Destination=:1.3
# ->   MESSAGE "a{sv}" {
# ->           ARRAY "{sv}" {
# ->                   DICT_ENTRY "sv" {
# ->                           STRING "ProcessID";
# ->                           VARIANT "u" {
# ->                                   UINT32 4180;
# ->                           };
# ->                   };
# ->                   DICT_ENTRY "sv" {
# ->                           STRING "UnixUserID";
# ->                           VARIANT "u" {
# ->                                   UINT32 0;
# ->                           };
# ->                   };
# ->                   DICT_ENTRY "sv" {
# ->                           STRING "UnixGroupIDs";
# ->                           VARIANT "au" {
# ->                                   ARRAY "u" {
# ->                                           UINT32 0;
# ->                                   };
# ->                           };
# ->                   };
# ->                   DICT_ENTRY "sv" {
# ->                           STRING "LinuxSecurityLabel";
# ->                           VARIANT "ay" {
# ->                                   ARRAY "y" {
# ->                                   };
# ->                           };
# ->                   };
# ->           };
# ->   };
# ->
# -> --- systemd-inhibit --list
# -> WHO                UID USER PID  COMM         WHAT             WHY                                                                  MODE
# -> MetaDefender Drive 0   root 4180 power_guard  handle-power-key The power button asks MetaDefender Drive before the Drive powers off block
# -> ModemManager       0   root 798  ModemManager sleep            ModemManager needs to reset devices                                  delay
# ->
# -> 2 inhibitors listed.
```

</details>

Chuỗi xác định danh tính có ba bước. Kernel lưu pid, uid, gid của process gọi `connect()` vào socket được accept. `dbus-daemon` đọc chúng một lần bằng `getsockopt(SO_PEERCRED)`, ngay sau byte NUL mà mọi client D-Bus phải gửi trước khi xác thực ([đặc tả D-Bus L2478-2500](https://gitlab.freedesktop.org/dbus/dbus/-/blob/dbus-1.14.10/doc/dbus-specification.xml#L2478-2500), [dbus-sysdeps-unix.c L2220-L2306](https://gitlab.freedesktop.org/dbus/dbus/-/blob/dbus-1.14.10/dbus/dbus-sysdeps-unix.c#L2220-2306)). Nó đọc thêm nhãn LSM của client (`SO_PEERSEC`, `unconfined`) và nhóm phụ (`SO_PEERGROUPS`): 4 byte, tức một nhóm là gid 0, khớp dòng `Groups: 0` của `power_guard` ở lab trước. logind không bao giờ thấy socket của client, nên nó hỏi `dbus-daemon` bằng `GetConnectionUnixUser` và `GetConnectionCredentials` theo tên kết nối. uid 0 trùng uid của logind, nên logind cho phép mà không hỏi polkit ([bus-convenience.c L740-L748](https://github.com/systemd/systemd/blob/v255.4/src/libsystemd/sd-bus/bus-convenience.c#L740-L748)).

Chương trình dưới đây liệt kê mọi process đang mở FIFO của inhibitor, gửi `SIGKILL` cho process giữ lease, rồi mỗi 10 ms kiểm xem logind đã xóa FIFO chưa. logind xóa FIFO khi bỏ inhibitor. Script đi kèm chạy một chế độ của chương trình lấy inhibitor ở trên. Script thứ hai in epoll set của logind:

<details>
<summary>Code</summary>

```cpp
// lease_watch: lists every process that holds the inhibitor FIFO, sends
// SIGKILL to power_guard, then checks every 10 ms which processes are still
// alive and whether logind has removed the FIFO (it unlinks it when it drops
// the inhibitor). Run as root, after "sudo ./power_guard <mode>".
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra lease_watch.cpp -o lease_watch
//   sudo ./lease_watch <power_guard pid> <child pid or 0> /run/systemd/inhibit/<id>.ref
#include <dirent.h>
#include <poll.h>
#include <signal.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>

static std::string comm_of(const std::string &pid) {
    std::ifstream in("/proc/" + pid + "/comm");
    std::string c;
    std::getline(in, c);
    return c;
}

static std::string mode_of(const std::string &pid, const std::string &fd) {
    std::ifstream in("/proc/" + pid + "/fdinfo/" + fd);
    std::string key;
    unsigned flags = 0;
    while (in >> key)
        if (key == "flags:") {
            in >> std::oct >> flags;
            break;
        }
    std::string s = (flags & 3) == 1 ? "write end" : "read end ";
    s += (flags & 02000000) ? "  O_CLOEXEC" : "  no O_CLOEXEC";
    return s;
}

// Every (pid, fd) whose /proc link points at the FIFO.
static void list_holders(const std::string &ref) {
    DIR *proc = opendir("/proc");
    while (dirent *p = readdir(proc)) {
        const std::string pid = p->d_name;
        if (pid.find_first_not_of("0123456789") != std::string::npos) continue;
        DIR *fds = opendir(("/proc/" + pid + "/fd").c_str());
        if (!fds) continue;
        while (dirent *f = readdir(fds)) {
            char target[256];
            const std::string link = "/proc/" + pid + "/fd/" + f->d_name;
            const ssize_t n = readlink(link.c_str(), target, sizeof target - 1);
            if (n <= 0) continue;
            target[n] = '\0';
            if (ref == target)
                std::printf("  holder  pid %-6s %-16s fd %-3s %s\n", pid.c_str(),
                            comm_of(pid).c_str(), f->d_name, mode_of(pid, f->d_name).c_str());
        }
        closedir(fds);
    }
    closedir(proc);
}

static bool exited(int pidfd) {
    pollfd p{pidfd, POLLIN, 0};
    return pidfd >= 0 && poll(&p, 1, 0) == 1;
}

int main(int argc, char **argv) {
    if (argc != 4) return 2;
    const int guard = std::atoi(argv[1]);
    const int child = std::atoi(argv[2]);
    const std::string ref = argv[3];
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::printf("lease FIFO %s\n", ref.c_str());
    list_holders(ref);

    const int guard_fd = static_cast<int>(syscall(SYS_pidfd_open, guard, 0));
    const int child_fd = child ? static_cast<int>(syscall(SYS_pidfd_open, child, 0)) : -1;
    bool guard_gone = false, child_gone = child == 0, ref_gone = false;
    const auto t0 = std::chrono::steady_clock::now();
    kill(guard, SIGKILL);
    std::printf("t=%5d ms  SIGKILL sent to power_guard %d\n", 0, guard);
    for (int tick = 0; tick <= 1000 && !(guard_gone && child_gone && ref_gone); ++tick) {
        const int ms = static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                            std::chrono::steady_clock::now() - t0).count());
        if (!guard_gone && exited(guard_fd)) {
            guard_gone = true;
            std::printf("t=%5d ms  power_guard %d has exited\n", ms, guard);
        }
        if (!child_gone && exited(child_fd)) {
            child_gone = true;
            std::printf("t=%5d ms  child %d has exited\n", ms, child);
        }
        if (!ref_gone && access(ref.c_str(), F_OK) != 0) {
            ref_gone = true;
            std::printf("t=%5d ms  %s removed: logind dropped the inhibitor\n", ms, ref.c_str());
        }
        std::this_thread::sleep_until(t0 + std::chrono::milliseconds(10 * (tick + 1)));
    }
    if (!ref_gone) std::printf("FIFO still present after 10 s\n");
}
```

</details>

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# lease_rows.sh: start power_guard in one mode, kill it with lease_watch, and
# show logind's list and journal before and after.
# Run: bash lease_rows.sh <hold|nobus|fork|exec|exec-nocloexec>
set -u
mode=$1
cd /home/lab/inhibit
since=$(date '+%Y-%m-%d %H:%M:%S')
(sudo ./power_guard "$mode" > guard.log 2>&1; true) 2>/dev/null &
until grep -q '^holding' guard.log 2>/dev/null; do sleep 0.05; done
grep -E '^(mode|lease|system bus|child pid)' guard.log
pid=$(awk '/^power_guard pid/{print $3}' guard.log)
child=$(awk '/^child pid/{print $3}' guard.log)
ref=$(awk '/^lease/{print $NF}' guard.log)
echo "--- before: systemd-inhibit --list --no-legend; ls /run/systemd/inhibit/"
systemd-inhibit --list --no-pager --no-legend
ls /run/systemd/inhibit/ | tr '\n' ' '; echo
sudo ./lease_watch "$pid" "${child:-0}" "$ref"
echo "--- after"
systemd-inhibit --list --no-pager --no-legend
ls /run/systemd/inhibit/ | tr '\n' ' '; echo
echo "--- journalctl -u systemd-logind since the start of this run"
sudo journalctl -u systemd-logind -o cat --since "$since" --no-pager
```

</details>

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# logind_epoll.sh: hold a lease, then show what systemd-logind's epoll set
# waits for on the read end of the inhibitor FIFO.
# Run: bash logind_epoll.sh
set -u
cd /home/lab/inhibit
(sudo ./power_guard hold > guard.log 2>&1; true) 2>/dev/null &
until grep -q '^holding' guard.log 2>/dev/null; do sleep 0.05; done
ref=$(awk '/^lease/{print $NF}' guard.log)
logind=$(systemctl show -p MainPID --value systemd-logind)
fd=$(sudo find /proc/$logind/fd -lname "$ref" -printf '%f\n')
echo "logind pid $logind holds the read end of $ref as fd $fd"
for ep in $(sudo find /proc/$logind/fd -lname 'anon_inode:\[eventpoll\]' -printf '%f\n'); do
    sudo grep -H "^tfd: *$fd " /proc/$logind/fdinfo/$ep | sed "s|/proc/$logind/fdinfo/|epoll fd |"
done
sudo kill -KILL "$(awk '/^power_guard pid/{print $3}' guard.log)"
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra lease_watch.cpp -o lease_watch
bash lease_rows.sh hold
# -> mode                       hold
# -> lease (F_DUPFD_CLOEXEC, 3) 5 -> /run/systemd/inhibit/84.ref
# -> --- before: systemd-inhibit --list --no-legend; ls /run/systemd/inhibit/
# -> MetaDefender Drive 0 root 7031 power_guard  handle-power-key The power button asks MetaDefender Drive before the Drive powers off block
# -> ModemManager       0 root 798  ModemManager sleep            ModemManager needs to reset devices                                  delay
# -> 1 1.ref 84 84.ref 
# -> lease FIFO /run/systemd/inhibit/84.ref
# ->   holder  pid 725    systemd-logind   fd 24  read end   O_CLOEXEC
# ->   holder  pid 7031   power_guard      fd 5   write end  O_CLOEXEC
# -> t=    0 ms  SIGKILL sent to power_guard 7031
# -> t=   10 ms  power_guard 7031 has exited
# -> t=   10 ms  /run/systemd/inhibit/84.ref removed: logind dropped the inhibitor
# -> --- after
# -> ModemManager 0 root 798 ModemManager sleep ModemManager needs to reset devices delay
# -> 1 1.ref 
# -> --- journalctl -u systemd-logind since the start of this run
# -> New session 86 of user lab.
```

</details>

<details>
<summary>Output</summary>

```bash
bash logind_epoll.sh
# -> logind pid 725 holds the read end of /run/systemd/inhibit/90.ref as fd 24
# -> epoll fd 4:tfd:       24 events:       18 data:     5a9e26548550  pos:0 ino:a8c sdev:19
```

</details>

<details>
<summary>Output</summary>

```bash
bash lease_rows.sh exec
# -> mode                       exec
# -> lease (F_DUPFD_CLOEXEC, 3) 5 -> /run/systemd/inhibit/87.ref
# -> child pid                  7243 (execs /bin/sleep 3)
# -> --- before: systemd-inhibit --list --no-legend; ls /run/systemd/inhibit/
# -> MetaDefender Drive 0 root 7242 power_guard  handle-power-key The power button asks MetaDefender Drive before the Drive powers off block
# -> ModemManager       0 root 798  ModemManager sleep            ModemManager needs to reset devices                                  delay
# -> 1 1.ref 87 87.ref 
# -> lease FIFO /run/systemd/inhibit/87.ref
# ->   holder  pid 725    systemd-logind   fd 24  read end   O_CLOEXEC
# ->   holder  pid 7242   power_guard      fd 5   write end  O_CLOEXEC
# -> t=    0 ms  SIGKILL sent to power_guard 7242
# -> t=   10 ms  power_guard 7242 has exited
# -> t=   10 ms  /run/systemd/inhibit/87.ref removed: logind dropped the inhibitor
# -> t= 2930 ms  child 7243 has exited
# -> --- after
# -> ModemManager 0 root 798 ModemManager sleep ModemManager needs to reset devices delay
# -> 1 1.ref 
# -> --- journalctl -u systemd-logind since the start of this run
# -> Session 89 logged out. Waiting for processes to exit.
# -> Removed session 89.
# -> New session 90 of user lab.
```

</details>

<details>
<summary>Output</summary>

```bash
bash lease_rows.sh exec-nocloexec
# -> mode                       exec-nocloexec
# -> lease (F_DUPFD, 3)         5 -> /run/systemd/inhibit/88.ref
# -> child pid                  7317 (execs /bin/sleep 3)
# -> --- before: systemd-inhibit --list --no-legend; ls /run/systemd/inhibit/
# -> MetaDefender Drive 0 root 7316 power_guard  handle-power-key The power button asks MetaDefender Drive before the Drive powers off block
# -> ModemManager       0 root 798  ModemManager sleep            ModemManager needs to reset devices                                  delay
# -> 1 1.ref 88 88.ref 
# -> lease FIFO /run/systemd/inhibit/88.ref
# ->   holder  pid 725    systemd-logind   fd 24  read end   O_CLOEXEC
# ->   holder  pid 7316   power_guard      fd 5   write end  no O_CLOEXEC
# ->   holder  pid 7317   sleep            fd 5   write end  no O_CLOEXEC
# -> t=    0 ms  SIGKILL sent to power_guard 7316
# -> t=   10 ms  power_guard 7316 has exited
# -> t= 2930 ms  child 7317 has exited
# -> t= 2930 ms  /run/systemd/inhibit/88.ref removed: logind dropped the inhibitor
# -> --- after
# -> ModemManager 0 root 798 ModemManager sleep ModemManager needs to reset devices delay
# -> 1 1.ref 
# -> --- journalctl -u systemd-logind since the start of this run
# -> Session 90 logged out. Waiting for processes to exit.
# -> Removed session 90.
# -> New session 91 of user lab.
```

</details>

Script dưới đây chạy `lease_rows.sh` năm lần cho mỗi chế độ của `power_guard`, lấy mốc logind xóa FIFO sau `SIGKILL`, rồi in trung vị và khoảng:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# repeat.sh: run lease_rows.sh five times per mode and print, per mode, when
# logind removed the FIFO after the SIGKILL (10 ms polling), then median and range.
# Run: bash repeat.sh
set -u
cd /home/lab/inhibit
printf '%-15s %-28s %7s %s\n' mode "FIFO removed at (ms), 5 runs" median min-max
for mode in hold nobus fork exec exec-nocloexec; do
    times=()
    for run in 1 2 3 4 5; do
        times+=("$(bash lease_rows.sh "$mode" | awk '/removed:/{print $2}')")
    done
    sorted=$(printf '%s\n' "${times[@]}" | sort -n | tr '\n' ' ')
    printf '%-15s %-28s %7s %s\n' "$mode" "${times[*]}" \
        "$(echo "$sorted" | awk '{print $3}')" "$(echo "$sorted" | awk '{print $1 "-" $5}')"
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash repeat.sh
# -> mode            FIFO removed at (ms), 5 runs  median min-max
# -> hold            10 10 10 10 10                    10 10-10
# -> nobus           10 10 10 10 10                    10 10-10
# -> fork            2930 2930 2940 2930 2930        2930 2930-2940
# -> exec            10 10 10 10 10                    10 10-10
# -> exec-nocloexec  2930 2940 2930 2930 2930        2930 2930-2940
```

</details>

Từ `SIGKILL` tới lúc inhibitor biến mất có bốn bước:

1. Process chết, kernel đóng mọi fd của nó, kể cả fd 5 của đầu ghi.
2. Đó là tham chiếu cuối tới đầu ghi, nên `pipe_release` giảm `pipe->writers` về 0 và đánh thức bên đọc ([fs/pipe.c L732-L754](https://github.com/torvalds/linux/blob/v6.8/fs/pipe.c#L732-L754)).
3. logind đăng ký đầu đọc vào epoll với mặt nạ sự kiện rỗng ([logind-inhibit.c L321](https://github.com/systemd/systemd/blob/v255.4/src/login/logind-inhibit.c#L321)). Kernel luôn thêm `EPOLLERR|EPOLLHUP` khi `EPOLL_CTL_ADD` ([fs/eventpoll.c L2215-L2217](https://github.com/torvalds/linux/blob/v6.8/fs/eventpoll.c#L2215-L2217)), và output của script thứ hai cho thấy `events: 18` = 0x18 = `EPOLLERR` (0x08) | `EPOLLHUP` (0x10). Đầu đọc của FIFO báo `EPOLLHUP` khi không còn bên ghi ([fs/pipe.c L699-L700](https://github.com/torvalds/linux/blob/v6.8/fs/pipe.c#L699-L700)).
4. logind dừng inhibitor và xóa FIFO. FIFO đã biến mất ở lần kiểm đầu tiên, 10 ms sau `SIGKILL`, trong cả 5 lần chạy. 10 ms là chu kỳ kiểm của chương trình, nên lab chỉ cho biết việc dọn xong trong vòng 10 ms.

Hai dòng `exec` và `exec-nocloexec` chỉ khác nhau ở một cờ. Daemon fork một process con chạy `sleep 3`. Với `F_DUPFD_CLOEXEC`, `execve` đóng bản sao của con, nên inhibitor đã hết ở lần kiểm đầu tiên. Với `F_DUPFD`, `sleep` giữ đầu ghi: daemon đã chết, nhưng FIFO chỉ biến mất ở mốc 2930 ms, lúc `sleep` thoát. Đây là lý do sản phẩm dùng `F_DUPFD_CLOEXEC`. Không có cờ này, một process con, như một script mà daemon gọi, sẽ giữ nút nguồn bị chặn sau khi daemon chết. Dòng `fork` cho cùng kết quả 2930 ms dù bản sao có `O_CLOEXEC`: process con không gọi `exec`, nên cờ đó không có dịp đóng fd. Dòng `nobus` đóng kết nối bus ngay sau khi lấy inhibitor mà inhibitor vẫn còn tới lúc `SIGKILL`: chỉ fd của FIFO quyết định đời của inhibitor.

> **Một lease dưới dạng fd hết hạn đúng lúc bản sao cuối cùng đóng, không cần timer hay heartbeat.** Kernel đóng fd của mọi process chết, kể cả chết vì `SIGKILL`. Cái giá là phải kiểm soát mọi bản sao: `fork()` sao chép fd, và `exec()` giữ fd thiếu `O_CLOEXEC`.

## 12. Phạm vi áp dụng

Bảng dưới đây gom các nhu cầu IPC trên cùng một máy và cách Unix socket đáp ứng từng nhu cầu. Bảng chọn kênh chung cho mọi loại IPC nằm ở [ipc.md mục 4](../ipc.md#4-chọn-kênh-ipc).

<div align="center">

| Nhu cầu | Unix socket |
|:---|:---|
| Một daemon phục vụ nhiều client trên cùng máy | Hợp: `SOCK_STREAM` hay `SOCK_SEQPACKET` ở một địa chỉ pathname. Quyền của file và thư mục quyết định ai kết nối được (mục 2.2) |
| Daemon cần biết client là ai | Hợp: `SO_PEERCRED` cho uid, `SO_PEERPIDFD` cho chính process đó (mục 6.1, mục 6.2). Pipe và shared memory không cho biết |
| Trao một file đã mở cho process không có quyền mở nó | Hợp: `SCM_RIGHTS` chuyển chính open file description, và kernel không kiểm quyền lần nữa (mục 7) |
| Lệnh và câu trả lời có ranh giới rõ | `SOCK_SEQPACKET`: có kết nối, có EOF, mỗi lần đọc đúng một message (mục 3.1) |
| Nhiều process báo sự kiện về một chỗ, như `sd_notify` | `SOCK_DGRAM` không kết nối. Bên nhận bật `SO_PASSCRED` để biết ai gửi (mục 6.3, mục 11.2). Hàng đợi đầy thì bên gửi chờ, không mất message (mục 3.2) |
| Process cha và một helper con | `socketpair()` với `SOCK_CLOEXEC`, không cần tên (mục 2.4, mục 11.1) |
| Chuyển khối dữ liệu lớn | Hợp nếu mỗi lần ghi từ 64 KiB: khoảng 13 GiB/s, gấp khoảng 3 lần pipe mặc định. Ở 4 KiB mỗi lần ghi, pipe nhanh hơn (mục 9.2) |
| Hỏi đáp nhỏ, cần độ trễ thấp | Gần bằng pipe: socket stream chậm hơn khoảng 0.9 µs mỗi lượt 64 byte. Giữa hai kênh này, chỗ đặt hai process ảnh hưởng nhiều hơn: 1.6 µs so với 0.9 µs (mục 9.1) |
| Service hay container có network namespace riêng | Địa chỉ pathname vẫn tới được, tên abstract thì không. pid, uid được đổi theo namespace của bên đọc (mục 2.3, mục 6.4) |
| Code chạy cả trên Windows | Chỉ `SOCK_STREAM`, không truyền được handle hay credentials (mục 10) |
| Hai process trên hai máy | Không được: dùng TCP ([Socket](../../../../network/socket/socket.md)) |

</div>

## 13. Sai lầm thường gặp

- **Không xóa file socket cũ trước `bind()`.** `close()` và cả lúc process chết đều không xóa file, nên daemon khởi động lại nhận `EADDRINUSE` (mục 2.2).
- **Để umask mặc định khi daemon root tạo socket.** File có mode 0755, và user khác nhận `EACCES` khi `connect()` (mục 2.2).
- **Tính `addrlen` của tên abstract bằng `sizeof(struct sockaddr_un)`.** Các byte NUL phía sau thành một phần của tên, nên `connect()` nhận `ECONNREFUSED` khi server bind tên với `addrlen` = `offsetof + 1 + strlen` (mục 2.3).
- **Dùng tên abstract mà không kiểm bên kia.** Tên abstract không có quyền file nào để kiểm. Mọi process trong cùng network namespace kết nối được, nên server phải kiểm `SO_PEERCRED` (mục 2.3).
- **Coi `SOCK_STREAM` là một dãy message.** Ba lần gửi có thể ra một lần đọc. Mỗi bên phải tự đóng khung message (mục 3.1, mục 11.1).
- **Đọc datagram vào bộ đệm nhỏ hơn message.** Phần còn lại mất hẳn, và dấu hiệu duy nhất là `MSG_TRUNC` (mục 3.1).
- **Coi `SOCK_DGRAM` là gửi rồi quên.** Hàng đợi bên nhận hay bộ đệm gửi đầy thì `sendto()` chặn hoặc trả `EAGAIN`. Trong một network namespace mới, hàng đợi nhận chỉ chứa 11 datagram chưa đọc (mục 3.2).
- **Dùng pid của `SO_PEERCRED` để gửi signal hay đọc `/proc`.** Pid có thể đã chết và được cấp lại cho process khác. Lấy pidfd bằng `SO_PEERPIDFD` ngay sau `accept()` (mục 6.1, mục 6.2).
- **Coi `SO_PEERCRED` là danh tính hiện tại của bên kia.** Kernel ghi nó một lần, lúc `connect()`, `listen()` hay `socketpair()`. Process hạ quyền sau đó vẫn hiện uid cũ (mục 6.1).
- **Đọc message mang fd bằng `read()`, `recv()` hay bằng control buffer quá nhỏ.** fd bị đóng, `recvmsg()` vẫn thành công, và dấu hiệu duy nhất là `MSG_CTRUNC` (mục 7.2).
- **Nhận fd mà không có `MSG_CMSG_CLOEXEC`.** fd nhận được đi qua `exec` sang chương trình khác (mục 7.2).
- **Để fd của kết nối lọt vào process con.** Thiếu `SOCK_CLOEXEC` thì EOF tới muộn đúng bằng đời của process con, kể cả process của `popen()` hay `system()` (mục 8.1, mục 11.3).
- **Ghi vào stream bằng `write()` khi bên kia có thể chết.** `SIGPIPE` giết process ghi. Dùng `send()` với `MSG_NOSIGNAL` (mục 8.2, mục 11.1).
- **Coi `ECONNRESET` trên seqpacket là lệnh đóng ngay.** Lỗi tới trước những record vẫn còn đọc được (mục 8.1).
- **Chờ EOF trên socket datagram.** Datagram không có EOF. Sau `shutdown(SHUT_RD)`, `poll()` báo `IN` nhưng `recv()` trả `EAGAIN`, nên vòng `poll()` không chặn quay mãi (mục 3.1, mục 8.3).

## 14. Tóm tắt nhanh (cheat sheet)

- **Cơ chế**: bên gửi cấp skb, chép dữ liệu vào, rồi nối skb vào hàng đợi nhận của socket bên kia. Không có TCP/IP, không có bắt tay. `connect()` tạo luôn socket phía server (mục 4.1, mục 5.1).
- **Địa chỉ**: pathname là một file socket, cần quyền ghi trên file và còn lại sau `close()`. Abstract có byte đầu 0, thuộc network namespace, không kiểm quyền, và độ dài là một phần của tên. Hai đầu của `socketpair()` và client sau `connect()` không có tên. Autobind đặt một tên abstract gồm 5 chữ số hex (mục 2).
- **Kiểu**: `SOCK_STREAM` là dòng byte. `SOCK_SEQPACKET` là message có kết nối. `SOCK_DGRAM` là message không kết nối, hàng đợi nhận chứa `max_dgram_qlen + 1` datagram, đầy thì bên gửi chờ (mục 3).
- **Bộ nhớ**: mỗi skb tính truesize vào `SO_SNDBUF` của bên gửi: 768 byte cho message tới 192 byte, 4864 byte cho lần ghi 4096 byte trên stream. Bên gửi bị chặn chỉ thức dậy khi bên nhận đã giải phóng ba phần tư bộ đệm (mục 4.2, mục 4.3).
- **Backlog**: listener nhận `backlog + 1` kết nối chờ. Client chặn thì chờ, client không chặn nhận `EAGAIN`, không bao giờ `EINPROGRESS` (mục 5.2).
- **Danh tính**: `SO_PEERCRED` cho effective uid, ghi một lần. `SO_PEERPIDFD` cho pidfd, có từ Linux 6.5. `SCM_CREDENTIALS` cho real uid theo từng message, khi một trong hai bên bật `SO_PASSCRED` hay `SO_PASSPIDFD`, hoặc bên nhận còn là embryo (mục 6.3).
- **Truyền fd**: `SCM_RIGHTS`, tối đa 253 fd mỗi message. Bên nhận cần control buffer đủ chỗ và `MSG_CMSG_CLOEXEC`. Vòng tham chiếu do garbage collector gỡ (mục 7).
- **Đóng**: EOF tới khi bản sao cuối của đầu kia đóng. Đầu kia chết khi hàng đợi nhận của chính nó còn dữ liệu nó chưa đọc thì có thêm `ECONNRESET`. Chỉ stream gửi `SIGPIPE` (mục 8).
- **Hiệu năng trên máy đo**: hỏi đáp 64 byte mất khoảng 4.9 µs với socket stream, 4.0 µs với pipe (trung vị). Ghi 64 KiB mỗi lần thì socket stream chuyển khoảng 13 GiB/s, gấp khoảng 3 lần pipe mặc định. Ở 4 KiB mỗi lần ghi thì pipe nhanh hơn (mục 9).

## 15. Nguồn tham khảo

- Linux kernel, *mã nguồn v6.8*, 2024: [`net/unix/af_unix.c`](https://github.com/torvalds/linux/blob/v6.8/net/unix/af_unix.c) (địa chỉ, ba kiểu socket, gửi nhận, `connect()`, đóng, `poll()`), [`net/unix/scm.c`](https://github.com/torvalds/linux/blob/v6.8/net/unix/scm.c) (giới hạn fd in-flight, hàm hủy của skb), [`net/unix/garbage.c`](https://github.com/torvalds/linux/blob/v6.8/net/unix/garbage.c) (bộ thu gom cũ), [`net/unix/diag.c`](https://github.com/torvalds/linux/blob/v6.8/net/unix/diag.c) (số liệu của `ss`), [`net/core/sock.c`](https://github.com/torvalds/linux/blob/v6.8/net/core/sock.c) (`SO_PEERCRED`, `SO_PEERPIDFD`, bộ đệm gửi), [`net/core/scm.c`](https://github.com/torvalds/linux/blob/v6.8/net/core/scm.c) và [`include/net/scm.h`](https://github.com/torvalds/linux/blob/v6.8/include/net/scm.h) (control message), [`net/core/datagram.c`](https://github.com/torvalds/linux/blob/v6.8/net/core/datagram.c), [`net/core/skbuff.c`](https://github.com/torvalds/linux/blob/v6.8/net/core/skbuff.c) và [`include/linux/skbuff.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/skbuff.h) (truesize), [`include/linux/slab.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/slab.h) (cache `kmalloc-cg-*`), [`net/socket.c`](https://github.com/torvalds/linux/blob/v6.8/net/socket.c), [`include/net/sock.h`](https://github.com/torvalds/linux/blob/v6.8/include/net/sock.h), [`include/linux/socket.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/socket.h), [`include/uapi/linux/un.h`](https://github.com/torvalds/linux/blob/v6.8/include/uapi/linux/un.h), [`fs/pipe.c`](https://github.com/torvalds/linux/blob/v6.8/fs/pipe.c) (so sánh với pipe, FIFO của inhibitor), [`fs/file.c`](https://github.com/torvalds/linux/blob/v6.8/fs/file.c) và [`fs/file_table.c`](https://github.com/torvalds/linux/blob/v6.8/fs/file_table.c) (close-on-exec, `fput` cuối), [`fs/namei.c`](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c) (quyền trên đường dẫn), [`fs/eventpoll.c`](https://github.com/torvalds/linux/blob/v6.8/fs/eventpoll.c), [`kernel/pid.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/pid.c), [`kernel/fork.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/fork.c), [`kernel/exit.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/exit.c), [`kernel/user_namespace.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/user_namespace.c), [`kernel/time/timer.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/time/timer.c), [`kernel/sched/wait.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/sched/wait.c), [`include/linux/wait.h`](https://github.com/torvalds/linux/blob/v6.8/include/linux/wait.h) và [`kernel/sched/core.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/sched/core.c) (hàng chờ và đánh thức), [`kernel/locking/mutex.c`](https://github.com/torvalds/linux/blob/v6.8/kernel/locking/mutex.c), [`arch/x86/kernel/signal.c`](https://github.com/torvalds/linux/blob/v6.8/arch/x86/kernel/signal.c). Linux v6.5, 2023: [`include/uapi/asm-generic/socket.h`](https://github.com/torvalds/linux/blob/v6.5/include/uapi/asm-generic/socket.h) (`SO_PEERPIDFD`).
- K. Iwashima, Linux kernel, 2024: commit [*af_unix: Replace garbage collection algorithm.*](https://github.com/torvalds/linux/commit/4090fa373f0e763c43610853d2774b5979915959) (bộ thu gom mới, có từ Linux 6.10) và commit [*af_unix: Clear stale u->oob_skb.*](https://github.com/torvalds/linux/commit/b46f4eaa4f0ec38909fb0072eea3aeddb32f954e) (`MSG_OOB`, có từ Linux 6.9).
- Canonical, *kernel Ubuntu 6.8.0-147.147*, 2026: [`net/unix/garbage.c`](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/net/unix/garbage.c?h=Ubuntu-6.8.0-147.147) và [`net/unix/af_unix.c`](https://git.launchpad.net/~ubuntu-kernel/ubuntu/+source/linux/+git/noble/tree/net/unix/af_unix.c?h=Ubuntu-6.8.0-147.147), bộ thu gom mới, phép kiểm `ETOOMANYREFS` và cách đọc byte `MSG_OOB` của kernel trong máy ảo.
- Linux man-pages project và systemd, *man page trong Ubuntu 24.04*, 2024: [`unix(7)`](https://manpages.ubuntu.com/manpages/noble/man7/unix.7.html), [`cmsg(3)`](https://manpages.ubuntu.com/manpages/noble/man3/cmsg.3.html), [`pidfd_open(2)`](https://manpages.ubuntu.com/manpages/noble/man2/pidfd_open.2.html), [`sd_notify(3)`](https://manpages.ubuntu.com/manpages/noble/man3/sd_notify.3.html), [`org.freedesktop.login1(5)`](https://manpages.ubuntu.com/manpages/noble/man5/org.freedesktop.login1.5.html) (`Inhibit()`).
- systemd, *mã nguồn v255.4*, 2024: [`src/core/service.c`](https://github.com/systemd/systemd/blob/v255.4/src/core/service.c) và [`src/core/manager.c`](https://github.com/systemd/systemd/blob/v255.4/src/core/manager.c) (nhận và lọc thông báo), [`src/core/main.c`](https://github.com/systemd/systemd/blob/v255.4/src/core/main.c) và [`src/basic/constants.h`](https://github.com/systemd/systemd/blob/v255.4/src/basic/constants.h) (`max_dgram_qlen`, `NOTIFY_BUFFER_MAX`), [`src/basic/socket-util.c`](https://github.com/systemd/systemd/blob/v255.4/src/basic/socket-util.c) (bộ đệm nhận của PID 1), [`src/libsystemd/sd-bus/bus-socket.c`](https://github.com/systemd/systemd/blob/v255.4/src/libsystemd/sd-bus/bus-socket.c) (client D-Bus đọc credentials và message), [`src/libsystemd/sd-bus/bus-convenience.c`](https://github.com/systemd/systemd/blob/v255.4/src/libsystemd/sd-bus/bus-convenience.c) (kiểm quyền theo uid), [`src/login/logind-inhibit.c`](https://github.com/systemd/systemd/blob/v255.4/src/login/logind-inhibit.c) (FIFO của inhibitor).
- freedesktop.org, *D-Bus Specification* bản 0.38, đi kèm dbus 1.14.10, 2022: [`doc/dbus-specification.xml`](https://gitlab.freedesktop.org/dbus/dbus/-/blob/dbus-1.14.10/doc/dbus-specification.xml) (byte NUL đầu tiên, header của message, kiểu `UNIX_FD`).
- freedesktop.org, *dbus 1.14.10*, 2023: [`dbus/dbus-sysdeps-unix.c`](https://gitlab.freedesktop.org/dbus/dbus/-/blob/dbus-1.14.10/dbus/dbus-sysdeps-unix.c), đọc credentials của client.
- GNU, *bash 5.2.21*, 2023: [`builtins/read.def`](https://git.savannah.gnu.org/cgit/bash.git/tree/builtins/read.def?id=2bb3cbefdb8fd019765b1a9cc42ecf37ff22fec6) và [`lib/sh/zread.c`](https://git.savannah.gnu.org/cgit/bash.git/tree/lib/sh/zread.c?id=2bb3cbefdb8fd019765b1a9cc42ecf37ff22fec6) ở commit *Bash-5.2 patch 21*, cách `read` đọc một fd tua lại được và một fd không tua lại được.
- Microsoft, *AF_UNIX comes to Windows*, 2017: [devblogs.microsoft.com](https://devblogs.microsoft.com/commandline/af_unix-comes-to-windows/), kiểu socket và tính năng có trên Windows.
- OPSWAT, *MetaDefender Drive*, mã nguồn, 2026, chép nguyên file vào [`code/mdd/`](code/mdd/): `mdd-drive-smc` ở commit `1ab8082c` (`FileMover.h`, `FileMover.cpp`, `move_files.sh`, `SecurityStorage.cpp`), `mdd-drive-backend` ở commit `c75ce61d` (`SdNotify.h`, `SdNotify.cpp`, `UniqueFd.h`, `LogindBus.cpp`, `mdd-power-key.cpp`, `mdd-power-key.service`).
