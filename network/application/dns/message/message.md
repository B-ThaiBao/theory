# Thông điệp DNS (DNS message)

> Đọc sau [dns.md](../dns.md). Note đó nói các server hỏi nhau những gì. Note này nói một câu hỏi và một câu trả lời trông thế nào trên đường truyền: header, bốn phần (section), cách viết tên miền, mã trả lời, EDNS(0), và lúc DNS phải chuyển sang TCP.
>
> Điều đáng ngạc nhiên nhất: một câu trả lời quá lớn tốn ba RTT thay vì một. Client hỏi qua UDP, nhận câu trả lời bị cắt, bắt tay TCP rồi hỏi lại. dig chỉ tính lần hỏi cuối, nên báo 41 ms trong khi client đã chờ 122 ms (mục 8).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, g++ 11.4, BIND 9.18.39, dnsmasq 2.91 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root. Lệnh `tc` trong lab tự nạp module `sch_netem` nếu kernel chưa nạp.

## 1. Ý chính cần nắm

> Câu hỏi và câu trả lời DNS có chung một định dạng: header 12 byte, rồi bốn phần question, answer, authority và additional. Tên miền là dãy nhãn, mỗi nhãn có byte độ dài đứng trước. Tên lặp lại được thay bằng con trỏ 2 byte trỏ về chỗ đã viết. Câu trả lời mặc định phải vừa một datagram UDP, không vừa thì server đặt cờ TC và client hỏi lại qua TCP.

- **Là gì**: định dạng nhị phân của mọi câu hỏi và câu trả lời DNS, định nghĩa ở RFC 1035 mục 4 và mở rộng bằng EDNS(0) ở RFC 6891.
- **Để làm gì**: mang đủ thông tin để client ghép câu trả lời với câu hỏi, biết dữ liệu từ đâu ra, và đi tiếp khi server chỉ trả về referral.
- **Vì sao cần biết tới từng byte**: dig và Wireshark đã giải mã sẵn, nhưng nhiều sự cố nằm ngay trong định dạng. Câu trả lời bị cắt, firewall bỏ gói lớn, hay parser đọc sai con trỏ nén tên rồi bị chiếm quyền đều bắt đầu từ đây.

## 2. Cấu trúc thông điệp

Mọi thông điệp DNS, câu hỏi hay câu trả lời, gồm header 12 byte và bốn phần:

<div align="center">

| Phần | Chứa gì |
|:---|:---|
| Question | Tên, loại và class đang hỏi. Gần như luôn đúng một câu hỏi |
| Answer | Các RRset trả lời câu hỏi, kể cả chuỗi CNAME dẫn tới tên đích |
| Authority | NS của zone con khi là referral, hay SOA của zone khi câu trả lời là "không có" |
| Additional | Dữ liệu kèm theo để đỡ một lượt hỏi, như địa chỉ của server trong NS, và bản ghi OPT của EDNS |

</div>

Lab dưới đây dựng một câu hỏi bằng tay, từng byte một, không dùng thư viện DNS nào. Laptop gửi câu hỏi tới `ns1.example.net` qua UDP. Chương trình in câu hỏi và câu trả lời dạng hex, rồi giải mã header và từng bản ghi của bốn phần, kèm vị trí byte bắt đầu và cách viết tên. Câu hỏi để cờ RD bằng 0, giống câu hỏi của resolver gửi server authoritative. Lab dùng `office.sh` và `dnsnet.sh` của [dns.md](../dns.md) mục 4.

<details>
<summary>Code</summary>

```cpp
// Build a DNS query by hand, send it over UDP, and decode the answer byte by
// byte: the header, then every record of the four sections, with the offset
// where each one starts and how its name is written.
//   g++ -std=c++17 -O2 -Wall -Wextra wire.cpp -o wire
//   ./wire 198.51.100.10 www.example.net
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using bytes = std::vector<uint8_t>;

static void put16(bytes& m, unsigned v) {
    m.push_back(v >> 8);
    m.push_back(v & 0xff);
}
static unsigned get16(const bytes& m, size_t p) { return m[p] << 8 | m[p + 1]; }
static unsigned long get32(const bytes& m, size_t p) { return static_cast<unsigned long>(get16(m, p)) << 16 | get16(m, p + 2); }

static void dump(const char* what, const bytes& m) {
    printf("== %s, %zu bytes\n", what, m.size());
    for (size_t i = 0; i < m.size(); i += 16) {
        printf("   %04zx ", i);
        for (size_t j = i; j < i + 16 && j < m.size(); j++) printf(" %02x", m[j]);
        printf("\n");
    }
}

// The name that starts at pos. *after is the offset right after the name in
// the record, *how tells which labels are written out and where it jumps.
// Every pointer must jump further back than the one before, so a crafted
// message cannot make the loop go on forever.
static std::string read_name(const bytes& m, size_t pos, size_t* after, std::string* how) {
    std::string name, written;
    size_t limit = pos;
    bool jumped = false;
    while (pos < m.size()) {
        unsigned len = m[pos];
        if ((len & 0xc0) == 0xc0) {                   // pointer: 14-bit offset from the start of the message
            if (pos + 1 >= m.size()) break;
            unsigned to = (len & 0x3f) << 8 | m[pos + 1];
            if (to >= limit) break;
            if (!jumped) {
                *after = pos + 2;
                *how = written + "pointer to " + std::to_string(to);
            }
            jumped = true;
            pos = limit = to;
            continue;
        }
        if (len == 0) {
            if (!jumped) {
                *after = pos + 1;
                *how = written + "end";
            }
            return name.empty() ? "." : name;
        }
        if (len > 63 || pos + 1 + len > m.size()) break;   // top bits 01 and 10 are not used
        std::string label(m.begin() + pos + 1, m.begin() + pos + 1 + len);
        name += label + ".";
        if (!jumped) written += "\"" + label + "\" ";
        pos += 1 + len;
    }
    *after = m.size();
    *how = "broken name";
    return "?";
}

static const char* type_name(unsigned t) {
    switch (t) {
        case 1: return "A";
        case 2: return "NS";
        case 5: return "CNAME";
        case 6: return "SOA";
        case 15: return "MX";
        case 16: return "TXT";
        case 28: return "AAAA";
        case 41: return "OPT";
    }
    return "?";
}

int main(int argc, char** argv) {
    if (argc != 3) return 1;
    bytes q;
    put16(q, 0x1234);                                 // ID, fixed so that every run prints the same
    put16(q, 0x0000);                                 // QR 0: a query; RD 0: do not resolve for me
    put16(q, 1);                                      // QDCOUNT
    put16(q, 0);                                      // ANCOUNT
    put16(q, 0);                                      // NSCOUNT
    put16(q, 1);                                      // ARCOUNT: the OPT record below
    std::string name = argv[2];
    for (size_t start = 0; start <= name.size();) {   // labels: a length byte, then the bytes
        size_t dot = name.find('.', start);
        if (dot == std::string::npos) dot = name.size();
        q.push_back(dot - start);
        q.insert(q.end(), name.begin() + start, name.begin() + dot);
        start = dot + 1;
    }
    q.push_back(0);                                   // the root label ends the name
    put16(q, 1);                                      // QTYPE A
    put16(q, 1);                                      // QCLASS IN
    q.push_back(0);                                   // OPT record of EDNS(0): name is the root,
    put16(q, 41);                                     //   type 41,
    put16(q, 1232);                                   //   class is the UDP payload size we accept,
    put16(q, 0);                                      //   TTL holds extended RCODE, version, DO bit,
    put16(q, 0);
    put16(q, 0);                                      //   no options
    dump("query", q);

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    timeval two{2, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &two, sizeof two);
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(53);
    inet_pton(AF_INET, argv[1], &to.sin_addr);
    connect(fd, reinterpret_cast<sockaddr*>(&to), sizeof to);
    send(fd, q.data(), q.size(), 0);
    bytes m(65535);
    ssize_t n = recv(fd, m.data(), m.size(), 0);
    if (n < 12) return 1;
    m.resize(n);
    dump("answer", m);

    unsigned flags = get16(m, 2);
    printf("== header\n");
    printf("   ID 0x%04x  QR %u  OPCODE %u  AA %u  TC %u  RD %u  RA %u  Z %u  AD %u  CD %u  RCODE %u\n", get16(m, 0),
           flags >> 15, flags >> 11 & 15, flags >> 10 & 1, flags >> 9 & 1, flags >> 8 & 1, flags >> 7 & 1,
           flags >> 6 & 1, flags >> 5 & 1, flags >> 4 & 1, flags & 15);
    unsigned count[4] = {get16(m, 4), get16(m, 6), get16(m, 8), get16(m, 10)};
    printf("   QDCOUNT %u  ANCOUNT %u  NSCOUNT %u  ARCOUNT %u\n", count[0], count[1], count[2], count[3]);

    const char* section[4] = {"question", "answer", "authority", "additional"};
    size_t pos = 12;
    for (int s = 0; s < 4; s++) {
        for (unsigned i = 0; i < count[s]; i++) {
            size_t at = pos, after;
            std::string how;
            std::string owner = read_name(m, pos, &after, &how);
            if (after + (s == 0 ? 4 : 10) > m.size()) return 1;
            unsigned type = get16(m, after), cls = get16(m, after + 2);
            printf("== %s at %zu: %s  %s\n", section[s], at, owner.c_str(), type_name(type));
            printf("   name: %s\n", how.c_str());
            if (s == 0) {                             // a question has no TTL and no data
                pos = after + 4;
                continue;
            }
            unsigned long ttl = get32(m, after + 4);
            size_t len = get16(m, after + 8), data = after + 10;
            if (data + len > m.size()) return 1;
            if (type == 41) {
                printf("   UDP payload %u, extended RCODE %lu, version %lu, DO %lu, %zu bytes of options\n", cls,
                       ttl >> 24, ttl >> 16 & 255, ttl >> 15 & 1, len);
            } else if (type == 1) {
                printf("   TTL %lu, %zu bytes of data: %u.%u.%u.%u\n", ttl, len, m[data], m[data + 1], m[data + 2],
                       m[data + 3]);
            } else if (type == 2 || type == 5) {
                size_t end;
                std::string target, target_how;
                target = read_name(m, data, &end, &target_how);
                printf("   TTL %lu, %zu bytes of data: %s\n", ttl, len, target.c_str());
                printf("   data: %s\n", target_how.c_str());
            } else {
                printf("   TTL %lu, %zu bytes of data\n", ttl, len);
            }
            pos = data + len;
        }
    }
    close(fd);
}
```

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh. The laptop sends the
# query of wire.cpp to ns1.example.net and decodes the answer. Needs no root:
#   unshare --user --map-root-user --net --mount bash wire.sh
. ./office.sh
. ./dnsnet.sh
dns_up
ip netns exec laptop ./wire 198.51.100.10 www.example.net
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra wire.cpp -o wire
unshare --user --map-root-user --net --mount bash wire.sh
# -> == query, 44 bytes
# ->    0000  12 34 00 00 00 01 00 00 00 00 00 01 03 77 77 77
# ->    0010  07 65 78 61 6d 70 6c 65 03 6e 65 74 00 00 01 00
# ->    0020  01 00 00 29 04 d0 00 00 00 00 00 00
# -> == answer, 94 bytes
# ->    0000  12 34 84 00 00 01 00 01 00 01 00 02 03 77 77 77
# ->    0010  07 65 78 61 6d 70 6c 65 03 6e 65 74 00 00 01 00
# ->    0020  01 c0 0c 00 01 00 01 00 00 0e 10 00 04 c6 33 64
# ->    0030  0a c0 10 00 02 00 01 00 00 0e 10 00 06 03 6e 73
# ->    0040  31 c0 10 c0 3d 00 01 00 01 00 00 0e 10 00 04 c6
# ->    0050  33 64 0a 00 00 29 04 d0 00 00 00 00 00 00
# -> == header
# ->    ID 0x1234  QR 1  OPCODE 0  AA 1  TC 0  RD 0  RA 0  Z 0  AD 0  CD 0  RCODE 0
# ->    QDCOUNT 1  ANCOUNT 1  NSCOUNT 1  ARCOUNT 2
# -> == question at 12: www.example.net.  A
# ->    name: "www" "example" "net" end
# -> == answer at 33: www.example.net.  A
# ->    name: pointer to 12
# ->    TTL 3600, 4 bytes of data: 198.51.100.10
# -> == authority at 49: example.net.  NS
# ->    name: pointer to 16
# ->    TTL 3600, 6 bytes of data: ns1.example.net.
# ->    data: "ns1" pointer to 16
# -> == additional at 67: ns1.example.net.  A
# ->    name: pointer to 61
# ->    TTL 3600, 4 bytes of data: 198.51.100.10
# -> == additional at 83: .  OPT
# ->    name: end
# ->    UDP payload 1232, extended RCODE 0, version 0, DO 0, 0 bytes of options
```

</details>

Câu hỏi dài 44 byte: header 12 byte, question 21 byte và bản ghi OPT 11 byte (mục 7). Câu trả lời dài 94 byte. Nó lặp lại nguyên phần question, rồi thêm một bản ghi answer, một bản ghi authority và hai bản ghi additional.

Phần authority và additional ở đây không bắt buộc. BIND thêm NS của zone và địa chỉ của `ns1.example.net` khi câu hỏi có RD bằng 0, để resolver cache luôn. Với câu hỏi có RD bằng 1, thường là từ stub, BIND bỏ NS khỏi phần authority. Đó là mặc định `minimal-responses no-auth-recursive` của BIND 9.18, và là lý do câu trả lời của `dig @ns1.example.net` ở [dns.md](../dns.md) mục 4 chỉ có phần answer.

## 3. Header

Hình dưới là header của câu trả lời trong lab, mỗi hàng 16 bit:

<p align="center">
  <img src="images/message_header.svg" alt="Header 12 byte vẽ thành sáu hàng 16 bit. Hàng 1: ID bằng 0x1234, byte 12 34. Hàng 2, byte 84 00: QR bằng 1, OPCODE 4 bit bằng 0, AA bằng 1, TC, RD, RA, Z, AD, CD đều bằng 0, RCODE 4 bit bằng 0; QR và AA tô đậm vì đang bật. Bốn hàng còn lại: QDCOUNT 1, ANCOUNT 1, NSCOUNT 1, ARCOUNT 2">
</p>

<div align="center">

| Trường | Bit | Nghĩa |
|:---|---:|:---|
| ID | 16 | Số do người hỏi chọn, server chép lại vào câu trả lời |
| QR | 1 | 0 là câu hỏi, 1 là câu trả lời |
| OPCODE | 4 | Loại thao tác. 0 là câu hỏi thường, NOTIFY (4) và UPDATE (5) dùng giữa các server |
| AA | 1 | Dữ liệu lấy từ zone của chính server (authoritative answer) |
| TC | 1 | Câu trả lời bị cắt vì không vừa (truncated, mục 8) |
| RD | 1 | Người hỏi muốn server tra hộ (recursion desired). Server chép lại từ câu hỏi |
| RA | 1 | Server có tra hộ (recursion available) |
| Z | 1 | Dự phòng, luôn bằng 0 |
| AD | 1 | Resolver đã kiểm chữ ký DNSSEC của dữ liệu (authentic data) |
| CD | 1 | Người hỏi tự kiểm chữ ký, resolver đừng tự kiểm (checking disabled) |
| RCODE | 4 | Kết quả, ví dụ 0 là NOERROR, 3 là NXDOMAIN (mục 6) |
| QDCOUNT, ANCOUNT, NSCOUNT, ARCOUNT | 16 mỗi trường | Số bản ghi trong question, answer, authority, additional |

</div>

Hai byte cờ của câu trả lời là `84 00`: QR và AA bật, mọi cờ khác tắt. RD bằng 0 vì câu hỏi để RD bằng 0, còn RA bằng 0 vì `ns1.example.net` không tra hộ ai.

Header không có trường độ dài. Trên UDP, độ dài là độ dài datagram. Trên TCP, mỗi thông điệp có thêm 2 byte độ dài đứng trước (mục 8).

ID là thứ duy nhất trong thông điệp ghép câu trả lời với câu hỏi. Client còn phải kiểm địa chỉ, port và phần question của câu trả lời. ID chỉ có 16 bit, nên kẻ giả mạo đoán trúng dễ dàng nếu port cũng cố định ([spoofing.md](../spoofing/spoofing.md)). Hai cờ AD và CD thuộc về DNSSEC ([dnssec.md](../dnssec/dnssec.md)).

## 4. Bản ghi trong thông điệp

Mỗi bản ghi trong answer, authority và additional có sáu trường. Mục trong question chỉ có ba trường đầu: tên, loại và class. Bảng dưới là bản ghi answer của lab, bắt đầu ở byte 33:

<div align="center">

| Trường | Số byte | Giá trị | Nghĩa |
|:---|---:|:---|:---|
| NAME | 2 | `c0 0c` | Con trỏ tới byte 12, tức `www.example.net` (mục 5) |
| TYPE | 2 | `00 01` | A |
| CLASS | 2 | `00 01` | IN |
| TTL | 4 | `00 00 0e 10` | 3600 giây |
| RDLENGTH | 2 | `00 04` | Dữ liệu dài 4 byte |
| RDATA | 4 | `c6 33 64 0a` | `198.51.100.10` |

</div>

RDLENGTH cho phép bỏ qua một bản ghi mà không cần hiểu loại của nó. Nhờ vậy loại bản ghi mới không làm hỏng client cũ: client gặp loại lạ thì nhảy qua RDLENGTH byte rồi đọc tiếp.

Số loại, class, RCODE và OPCODE do IANA quản lý. A là 1, NS là 2, CNAME là 5, SOA là 6, MX là 15, TXT là 16, AAAA là 28, OPT là 41.

## 5. Tên miền và nén tên

Trên đường truyền, tên miền không có dấu chấm. Mỗi nhãn được viết thành một byte độ dài rồi tới các byte của nhãn. Tên kết thúc bằng byte `00`, là nhãn rỗng của root. `www.example.net` thành 17 byte:

<div align="center">

| Byte | `03` | `77 77 77` | `07` | `65 78 61 6d 70 6c 65` | `03` | `6e 65 74` | `00` |
|:---|:---:|:---:|:---:|:---:|:---:|:---:|:---:|
| Nghĩa | độ dài 3 | `www` | độ dài 7 | `example` | độ dài 3 | `net` | root |

</div>

Byte độ dài chỉ dùng 6 bit thấp, nên nhãn dài tối đa 63 byte. Hai bit cao bằng `11` nghĩa là đây không phải nhãn mà là con trỏ (pointer). 14 bit còn lại của hai byte là vị trí, tính từ byte đầu của thông điệp, nơi phần còn lại của tên đã được viết (RFC 1035 mục 4.1.4). Hai tổ hợp `01` và `10` không được dùng.

Hình dưới là cả 94 byte của câu trả lời trong lab, mỗi hàng một bản ghi:

<p align="center">
  <img src="images/message_bytes.svg" alt="94 byte của câu trả lời, mỗi hàng một phần. Header 12 byte. Question ở byte 12: 17 byte tên 03 77 77 77 07 65 78 61 6d 70 6c 65 03 6e 65 74 00, rồi A, IN; byte 12 và byte 16 được đánh dấu. Answer ở byte 33: tên là con trỏ c0 0c tới 12, A, IN, TTL 3600, dài 4, 198.51.100.10. Authority ở byte 49: tên c0 10 tới 16, NS, IN, TTL 3600, dài 6, dữ liệu 03 6e 73 31 là nhãn ns1 ở byte 61 rồi con trỏ c0 10 tới 16. Additional ở byte 67: tên c0 3d tới 61, A, IN, TTL 3600, dài 4, 198.51.100.10. Additional ở byte 83: bản ghi OPT 11 byte. Các con trỏ tô màu cam">
</p>

Hậu tố `example.net` xuất hiện năm lần nhưng chỉ được viết ra một lần, trong phần question:

- **Answer, byte 33**: tên là `c0 0c`, trỏ về byte 12, tức cả `www.example.net` của question.
- **Authority, byte 49**: tên là `c0 10`, trỏ về byte 16, chỗ bắt đầu nhãn `example`, tức `example.net`.
- **Dữ liệu của NS, byte 61**: nhãn `ns1` viết đầy đủ, rồi `c0 10` trỏ về byte 16. Tên ghép lại là `ns1.example.net`.
- **Additional, byte 67**: tên là `c0 3d`, trỏ về byte 61. Ở đó có nhãn `ns1` rồi một con trỏ nữa tới byte 16: một tên đi qua hai lần nhảy.

Không nén thì bốn tên này cần thêm 52 byte, và câu trả lời dài 146 byte thay vì 94.

Server tạo con trỏ bằng một bảng các tên đã viết và vị trí của chúng. Khi viết `ns1.example.net` vào dữ liệu NS, nó tìm hậu tố dài nhất đã có trong bảng, là `example.net` ở byte 16. Nó viết nhãn `ns1`, viết con trỏ tới 16, rồi ghi `ns1.example.net` ở byte 61 vào bảng. Bản ghi additional sau đó tìm thấy cả tên trong bảng, nên chỉ cần con trỏ tới 61. Vị trí chỉ có 14 bit, nên chỉ 16 KiB đầu của thông điệp làm đích cho con trỏ được.

Phía đọc làm ngược lại, như `read_name()` trong lab:

1. Đọc byte ở vị trí hiện tại. Byte `00` thì tên kết thúc.
2. Hai bit cao bằng `11` thì đọc thêm một byte, nhảy tới vị trí 14 bit, rồi quay lại bước 1. Bản ghi tiếp tục ngay sau con trỏ đầu tiên, không phải sau chỗ đã nhảy tới.
3. Còn lại là nhãn: đọc ngần ấy byte, rồi quay lại bước 1.

> Đọc con trỏ là chỗ parser DNS hay sai nhất. Con trỏ trỏ vào chính nó tạo vòng lặp vô tận, con trỏ trỏ ra ngoài thông điệp làm đọc tràn bộ nhớ. `read_name()` chỉ cho mỗi lần nhảy về trước chỗ nhảy lần trước, nên vòng lặp luôn dừng, và nó kiểm mọi vị trí còn nằm trong thông điệp. Năm 2021, nhóm nghiên cứu NAME:WRECK công bố chín lỗ hổng trong phần đọc tên nén của bốn TCP/IP stack, gồm FreeBSD và Nucleus NET, có lỗi cho chạy code từ xa.

Con trỏ dùng được cho tên chủ của mọi bản ghi, và cho tên trong dữ liệu của các loại có từ RFC 1035 như NS, CNAME, SOA, MX, PTR. Loại mới hơn không được nén tên trong dữ liệu (RFC 3597). Một server không biết loại đó chỉ chép nguyên dữ liệu sang thông điệp khác, và con trỏ bên trong sẽ trỏ sai chỗ.

## 6. Mã trả lời (RCODE)

Lab dưới đây cho laptop hỏi năm câu qua resolver trong `/etc/resolv.conf`, trừ câu cuối hỏi thẳng `ns1.example.net`. Zone `net` có thêm một ủy quyền hỏng: `lame.net` trỏ tới `ns1.example.net`, nhưng server này không giữ zone `lame.net`. Chương trình in trạng thái, số bản ghi của answer và authority, và phần authority của mỗi câu trả lời.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh, plus lame.net: the net
# zone delegates it to ns1.example.net, which does not serve it. The laptop
# asks five questions and prints the status, the record counts and the
# authority section of each answer. Needs no root:
#   unshare --user --map-root-user --net --mount bash answers.sh
. ./office.sh
. ./dnsnet.sh
echo "lame.net. NS ns1.example.net." >> /run/dns/tld/net.zone
dns_up
ask() {                                       # ask DIG_ARGUMENTS
    echo "== dig $*"
    ip netns exec laptop dig "$@" | expand | sed -n -e 's/.*status: \([A-Z]*\).*/   status: \1/p' \
        -e 's/^;; flags: [^;]*; QUERY: [0-9]*, ANSWER: \([0-9]*\), AUTHORITY: \([0-9]*\),.*/   answer: \1, authority: \2/p' \
        -e '/AUTHORITY SECTION/,/^$/s/^\([a-z].*\)/      \1/p' -e 's/^; EDE: /   EDE: /p'
}
ask www.example.net
ask www.example.net MX
ask nope.example.net
ask www.lame.net
ask @198.51.100.10 www.example.com
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash answers.sh
# -> == dig www.example.net
# ->    status: NOERROR
# ->    answer: 1, authority: 0
# -> == dig www.example.net MX
# ->    status: NOERROR
# ->    answer: 0, authority: 1
# ->       example.net.            300     IN      SOA     ns1.example.net. hostmaster.example.net. 2026111000 7200 3600 1209600 300
# -> == dig nope.example.net
# ->    status: NXDOMAIN
# ->    answer: 0, authority: 1
# ->       example.net.            300     IN      SOA     ns1.example.net. hostmaster.example.net. 2026111000 7200 3600 1209600 300
# -> == dig www.lame.net
# ->    status: SERVFAIL
# ->    answer: 0, authority: 0
# -> == dig @198.51.100.10 www.example.com
# ->    status: REFUSED
# ->    answer: 0, authority: 0
```

</details>

<div align="center">

| Câu hỏi | RCODE | Answer | Authority | Nghĩa |
|:---|:---|---:|:---|:---|
| A `www.example.net` | NOERROR (0) | 1 | | Có dữ liệu |
| MX `www.example.net` | NOERROR (0) | 0 | SOA | NODATA: tên có, loại này không có |
| A `nope.example.net` | NXDOMAIN (3) | 0 | SOA | Tên không tồn tại, với mọi loại |
| A `www.lame.net` | SERVFAIL (2) | 0 | | Resolver không lấy được câu trả lời |
| A `www.example.com`, hỏi `ns1.example.net` | REFUSED (5) | 0 | | Server không trả lời câu này |

</div>

- **NODATA không phải một RCODE.** Nó là NOERROR với phần answer trống và SOA ở authority (RFC 2308). Code chỉ xem RCODE sẽ coi đó là thành công với không bản ghi nào.
- **Câu trả lời "không có" mang theo SOA của zone.** TTL của SOA đó, 300 giây, là thời gian resolver được cache câu trả lời âm ([cache.md](../cache/cache.md)).
- **SERVFAIL do resolver tạo ra, không phải do server authoritative.** Ở đây resolver hỏi `ns1.example.net` về `lame.net`, nhận REFUSED, và không còn server nào để hỏi. Server chết, ủy quyền hỏng hay chữ ký DNSSEC sai đều kết thúc bằng SERVFAIL ([resolution.md](../resolution/resolution.md)).

Bốn bit RCODE không nói vì sao SERVFAIL. Extended DNS Errors (RFC 8914) thêm một mã lý do vào bản ghi OPT, ví dụ mã 22 là không server authoritative nào trả lời. BIND 9.18 không gửi mã nào cho ca `lame.net` ở trên. Hai RCODE còn lại hay gặp là FORMERR (1), server không đọc được câu hỏi, và NOTIMP (4), server không hỗ trợ OPCODE đó.

## 7. EDNS(0)

Header 12 byte không còn chỗ cho trường mới, và giới hạn UDP 512 byte của RFC 1035 quá nhỏ. EDNS(0) (RFC 6891) giải quyết cả hai bằng một bản ghi giả, loại OPT (41), đặt trong phần additional. Bản ghi này không thuộc tên nào. Các trường của nó được dùng lại cho việc khác:

<div align="center">

| Trường | Trong bản ghi thường | Trong OPT | Giá trị trong lab |
|:---|:---|:---|:---|
| NAME | Tên chủ | Luôn là root, 1 byte `00` | `00` |
| CLASS | Class | Kích thước UDP lớn nhất người gửi nhận được | `04 d0`, tức 1232 |
| TTL | TTL | 8 bit extended RCODE, 8 bit version, cờ DO, 15 bit dự phòng | `00 00 00 00` |
| RDATA | Dữ liệu | Danh sách option, mỗi option gồm mã, độ dài và giá trị | trống |

</div>

- **Kích thước UDP** cho server biết được gửi câu trả lời lớn tới đâu (mục 8).
- **Extended RCODE** nối thêm 8 bit cao vào 4 bit RCODE của header. Mã 16, BADVERS, báo server không hỗ trợ version EDNS trong câu hỏi. Version duy nhất hiện có là 0.
- **Cờ DO (DNSSEC OK)** xin server gửi kèm chữ ký ([dnssec.md](../dnssec/dnssec.md)).
- **Option** chở các tính năng mới: COOKIE chống giả mạo (RFC 7873), mã lỗi mở rộng (RFC 8914), padding để giấu độ dài khi mã hóa (RFC 7830), hay subnet của client cho CDN (RFC 7871).

Server không hiểu EDNS phải trả FORMERR, và client hỏi lại không có OPT. Nhiều server và firewall cũ lại bỏ luôn câu hỏi có OPT, nên resolver từng phải hỏi lại nhiều lần với nhiều kiểu khác nhau. Khoảng ngày 1 tháng 2 năm 2019 (DNS Flag Day), các resolver lớn bỏ cách chiều này: domain nằm trên server không trả lời câu hỏi EDNS có thể không còn tra được.

## 8. Câu trả lời lớn và TCP

Câu trả lời qua UDP không được lớn hơn giới hạn của cả hai bên. Không có EDNS, giới hạn là 512 byte. Có EDNS, client báo kích thước nó nhận được, và server lấy số nhỏ hơn giữa số đó và giới hạn của chính nó. BIND 9.18 mặc định gửi tối đa 1232 byte (`max-udp-size`) và báo nhận 1232 byte khi hỏi server khác (`edns-udp-size`).

1232 là số byte DNS vừa một gói IPv6 nhỏ nhất mà không phải phân mảnh: 1280 byte MTU tối thiểu của IPv6, trừ 40 byte header IPv6 và 8 byte header UDP. DNS Flag Day 2020 chọn nó làm mặc định, vì fragment của gói UDP lớn hay bị firewall bỏ ([packet.md](../../../foundation/packet/packet.md) nói về phân mảnh).

Lab dưới đây thêm hai tên có nhiều bản ghi TXT, như một domain chứa nhiều mã xác minh: `t8.example.net` có 8 bản ghi, `t24.example.net` có 24. Laptop hỏi thẳng `ns1.example.net` bằng dig, RTT 40 ms. Bốn câu đầu có `+ignore`, để dig không tự hỏi lại qua TCP. Câu cuối để dig tự hỏi lại, và được capture ở laptop.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh, plus two names with many
# TXT records: t8.example.net has 8, t24.example.net has 24, each a 58-byte
# token. The laptop asks ns1.example.net for them with dig, with and without
# EDNS, and with +ignore, which keeps dig from retrying over TCP. The last
# question is captured on the laptop in truncate.pcap. gso_max_segs 1 makes
# the web server put each TCP segment in its own frame, as on a real link;
# veth would otherwise carry them as one large frame. dig runs with
# +noadflag, since BIND copies the AD bit of a query into a truncated answer
# without EDNS, which says nothing here. Needs no root:
#   unshare --user --map-root-user --net --mount bash truncate.sh
. ./office.sh
. ./dnsnet.sh
for i in $(seq 1 24); do
    token="token-$(printf %02d $i)=$(echo $i | sha256sum | cut -c1-49)"
    [ $i -le 8 ] && echo "t8 TXT \"$token\"" >> /run/dns/web/example.net.zone
    echo "t24 TXT \"$token\"" >> /run/dns/web/example.net.zone
done
ip -n web link set eth0 gso_max_segs 1
dns_up
ask() {                                       # ask DIG_ARGUMENTS
    echo "== dig $*"
    ip netns exec laptop dig @198.51.100.10 +noadflag "$@" | expand | sed -n -e 's/^;; Truncated.*/   &/p' \
        -e 's/^;; flags: \([^;]*\); QUERY: [0-9]*, ANSWER: \([0-9]*\),.*/   flags: \1, answer: \2/p' \
        -e 's/^;; Query time: /   time: /p' -e 's/^;; SERVER: .*(\(UDP\|TCP\))$/   over \1/p' \
        -e 's/^;; MSG SIZE  rcvd: /   size: /p'
}
ask t8.example.net TXT +noedns +ignore
ask t8.example.net TXT
ask t24.example.net TXT +ignore
ask t24.example.net TXT +bufsize=4096 +ignore
./capture laptop:eth0 1500 truncate.pcap & capture=$!
sleep 0.2
ask t24.example.net TXT
wait $capture
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash truncate.sh
# -> == dig t8.example.net TXT +noedns +ignore
# ->    flags: qr aa tc rd, answer: 6
# ->    time: 41 msec
# ->    over UDP
# ->    size: 458
# -> == dig t8.example.net TXT
# ->    flags: qr aa rd, answer: 8
# ->    time: 41 msec
# ->    over UDP
# ->    size: 639
# -> == dig t24.example.net TXT +ignore
# ->    flags: qr aa tc rd, answer: 0
# ->    time: 41 msec
# ->    over UDP
# ->    size: 72
# -> == dig t24.example.net TXT +bufsize=4096 +ignore
# ->    flags: qr aa tc rd, answer: 0
# ->    time: 40 msec
# ->    over UDP
# ->    size: 72
# -> == dig t24.example.net TXT
# ->    ;; Truncated, retrying in TCP mode.
# ->    flags: qr aa rd, answer: 24
# ->    time: 41 msec
# ->    over TCP
# ->    size: 1776
```

</details>

<div align="center">

| Câu hỏi | Giới hạn UDP | Kết quả | Kích thước (byte) |
|:---|:---|:---|---:|
| `t8`, không EDNS | 512 | TC, 6 trong 8 bản ghi | 458 |
| `t8`, EDNS 1232 | 1232 | Đủ 8 bản ghi qua UDP | 639 |
| `t24`, EDNS 1232 | 1232 | TC, answer trống | 72 |
| `t24`, client báo nhận 4096 | 1232, giới hạn của server | TC, answer trống | 72 |
| `t24`, dig tự hỏi lại | TCP | Đủ 24 bản ghi | 1776 |

</div>

- **Không có EDNS, 8 bản ghi TXT đã vượt 512 byte.** Có EDNS, chúng vừa trong một datagram.
- **Câu trả lời bị cắt có thể chứa một phần dữ liệu.** Không có EDNS, BIND nhét 6 trong 8 bản ghi rồi đặt cờ TC. Client phải bỏ câu trả lời đó và hỏi lại bằng TCP (RFC 2181 mục 9). Code dùng luôn 6 bản ghi sẽ thiếu dữ liệu mà không biết.
- **Giới hạn của server thắng.** Client báo nhận được 4096 byte, BIND vẫn chỉ gửi tới 1232 byte, nên vẫn cắt.

Hình dưới là capture của câu cuối:

<p align="center">
  <img src="images/message_truncate.svg" alt="Cửa sổ Wireshark mở truncate.pcap, 14 frame. Frame 1: laptop 192.168.1.10 gửi query TXT t24.example.net qua UDP tới 198.51.100.10, 98 byte. Frame 2 ở giây 0.040: response 114 byte. Frame 3 đến 5: SYN, SYN-ACK ở giây 0.081, ACK, port 53, MSS 1220. Frame 6: query qua TCP, 140 byte. Frame 7: ACK của server ở giây 0.121. Frame 8: segment 1208 byte. Frame 9: ACK. Frame 10 ở giây 0.122: phần còn lại, Wireshark ghép thành response với 24 bản ghi TXT. Frame 11: ACK. Frame 12 đến 14: FIN của laptop, FIN của server ở giây 0.162, ACK">
</p>

<div align="center">

| Frame | Thời điểm (ms) | Việc |
|:---|---:|:---|
| 1, 2 | 0 và 40 | Câu hỏi qua UDP, câu trả lời có cờ TC và answer trống |
| 3-5 | 41 và 81 | Bắt tay TCP tới port 53 |
| 6 | 81 | Câu hỏi qua TCP, có 2 byte độ dài đứng trước |
| 8, 10 | 122 | Câu trả lời 1776 byte cộng 2 byte độ dài, chia hai segment 1208 và 570 byte |
| 12-14 | 122 và 162 | Laptop đóng kết nối |

</div>

Client có đủ dữ liệu ở giây 0.122, sau ba RTT, nhưng dig báo `Query time: 41 msec`. Thời gian đó chỉ tính từ câu hỏi qua TCP tới câu trả lời, bỏ qua lần hỏi UDP và cuộc bắt tay. Muốn đo thời gian thật thì đo cả lệnh, hoặc nhìn capture.

Mỗi thông điệp trên TCP có 2 byte độ dài đứng trước, vì TCP là một dòng byte không có ranh giới giữa các thông điệp (RFC 1035 mục 4.2.2). Đoạn 1778 byte được chia thành hai segment vì cả hai bên đặt MSS 1220. BIND và dig 9.18 tự đặt MSS này trên socket TCP của DNS: 1280 trừ 20 byte header TCP và 40 byte header IPv6 ([netmgr-int.h](https://gitlab.isc.org/isc-projects/bind9/-/blob/v9.18.39/lib/isc/netmgr/netmgr-int.h#L114), [tcpdns.c](https://gitlab.isc.org/isc-projects/bind9/-/blob/v9.18.39/lib/isc/netmgr/tcpdns.c#L509)).

Ba hệ quả khi vận hành:

- **Câu trả lời lớn đắt gấp ba.** Resolver giữ kết nối TCP tới server hay dùng để khỏi bắt tay lại (RFC 7766). Phía zone thì nên giữ câu trả lời nhỏ, ví dụ không dồn quá nhiều bản ghi TXT vào một tên.
- **TCP 53 phải mở.** Chặn nó thì mọi câu trả lời trên 1232 byte đều hỏng, kể cả những câu trả lời có chữ ký DNSSEC ([dnssec.md](../dnssec/dnssec.md)).
- **Đừng tăng `max-udp-size` hay `edns-udp-size` lên 4096 để tránh TCP.** Gói UDP lớn hơn MTU bị phân mảnh, và fragment thường bị firewall bỏ: client chờ tới timeout thay vì nhận TC ngay.

## 9. Sai lầm thường gặp

1. **Chỉ mở UDP 53 trên firewall.** Câu trả lời trên 1232 byte phải đi qua TCP (mục 8).
2. **Dùng câu trả lời có cờ TC.** Phần answer có thể thiếu bản ghi, như 6 trong 8 ở lab (mục 8).
3. **Coi NOERROR là có dữ liệu.** NODATA cũng là NOERROR, với phần answer trống (mục 6).
4. **Đọc `Query time` của dig khi câu trả lời phải qua TCP.** Nó bỏ qua lần hỏi UDP và cuộc bắt tay, ở lab là 41 ms thay vì 122 ms (mục 8).
5. **Tự viết parser không giới hạn con trỏ.** Một thông điệp cố ý tạo vòng lặp làm parser treo, con trỏ ra ngoài thông điệp làm đọc tràn bộ nhớ (mục 5).
6. **Ghép câu trả lời với câu hỏi chỉ bằng ID.** Phải khớp cả địa chỉ, port và phần question (mục 3).
7. **Đặt EDNS buffer 4096 để khỏi dùng TCP.** Câu trả lời lớn bị phân mảnh và mất trên đường có firewall bỏ fragment (mục 8).

## 10. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Hỏi không có EDNS, giới hạn 512 byte | `dig +noedns name` |
| Báo kích thước UDP nhận được | `dig +bufsize=1232 name` |
| Xem câu trả lời bị cắt, không hỏi lại | `dig +ignore name` |
| Hỏi thẳng qua TCP | `dig +tcp name` |
| In cả câu hỏi dig gửi đi | `dig +qr name` |
| Lọc câu trả lời bị cắt trong Wireshark | `dns.flags.truncated == 1` |
| Lọc NXDOMAIN trong Wireshark | `dns.flags.rcode == 3` |

</div>

<div align="center">

| Con số | Giá trị |
|:---|:---|
| Header | 12 byte, 4 bộ đếm 16 bit |
| Nhãn, tên | Tối đa 63 byte, 255 byte |
| Con trỏ nén tên | 2 byte, hai bit cao `11`, vị trí 14 bit |
| UDP không EDNS | 512 byte |
| UDP có EDNS, mặc định của BIND 9.18 | 1232 byte |
| Trên TCP | Thêm 2 byte độ dài trước mỗi thông điệp |
| Câu trả lời phải qua TCP | 3 RTT thay vì 1 |

</div>

- Trạng thái thật của câu trả lời là RCODE cộng số bản ghi: NOERROR với answer trống là NODATA.
- Thấy TC thì bỏ cả câu trả lời và hỏi lại qua TCP.

## 11. Nguồn tham khảo

- P. Mockapetris, RFC 1035, *Domain Names - Implementation and Specification*, 1987, mục 4. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1035)
- R. Elz, R. Bush, RFC 2181, *Clarifications to the DNS Specification*, 1997, mục 9 về cờ TC. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2181)
- M. Andrews, RFC 2308, *Negative Caching of DNS Queries (DNS NCACHE)*, 1998. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2308)
- A. Gustafsson, RFC 3597, *Handling of Unknown DNS Resource Record (RR) Types*, 2003. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc3597)
- J. Damas, M. Graff, P. Vixie, RFC 6891, *Extension Mechanisms for DNS (EDNS(0))*, 2013. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6891)
- J. Dickinson và cộng sự, RFC 7766, *DNS Transport over TCP - Implementation Requirements*, 2016. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7766)
- D. Eastlake 3rd, M. Andrews, RFC 7873, *Domain Name System (DNS) Cookies*, 2016. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7873)
- W. Kumari và cộng sự, RFC 8914, *Extended DNS Errors*, 2020. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8914)
- IANA, *Domain Name System (DNS) Parameters*: loại bản ghi, RCODE, OPCODE, option EDNS. [iana.org](https://www.iana.org/assignments/dns-parameters/dns-parameters.xhtml)
- DNS Flag Day 2019 và 2020. [dnsflagday.net/2019](https://www.dnsflagday.net/2019/), [dnsflagday.net/2020](https://www.dnsflagday.net/2020/)
- C. Cimpanu, *NAME:WRECK vulnerabilities impact millions of smart and industrial devices*, The Record, 2021. [therecord.media](https://therecord.media/namewreck-vulnerabilities-impact-millions-of-smart-and-industrial-devices/)
- ISC, *BIND 9.18 Administrator Reference Manual*: [`max-udp-size`](https://bind9.readthedocs.io/en/v9.18.39/reference.html#namedconf-statement-max-udp-size), [`edns-udp-size`](https://bind9.readthedocs.io/en/v9.18.39/reference.html#namedconf-statement-edns-udp-size), [`minimal-responses`](https://bind9.readthedocs.io/en/v9.18.39/reference.html#namedconf-statement-minimal-responses).
- Man page [dig(1)](https://bind9.readthedocs.io/en/v9.18.39/manpages.html#dig-dns-lookup-utility).
