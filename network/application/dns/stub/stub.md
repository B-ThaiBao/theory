# Stub resolver

> Đọc sau [dns.md](../dns.md) và [cache.md](../cache/cache.md). Note này nói phía client trên Linux: ứng dụng gọi `getaddrinfo()`, glibc tìm tên ở đâu, đọc `/etc/resolv.conf` ra sao, chờ bao lâu khi server không trả lời, và vì sao một lần tra có thể thành sáu câu hỏi.
>
> Điều đáng ngạc nhiên nhất: một router bỏ câu hỏi AAAA làm mỗi lần `getaddrinfo()` mất 15 giây, dù địa chỉ IPv4 đã về sau 0.1 giây. glibc chờ câu trả lời thứ hai ba lần, mỗi lần 5 giây, rồi mới trả về cái đã có (mục 6).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, glibc 2.35, g++ 11.4, BIND 9.18.39, dnsmasq 2.91 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root. Lệnh `tc` trong lab tự nạp module `sch_netem` nếu kernel chưa nạp.

## 1. Ý chính cần nắm

> Ứng dụng trên Linux không nói chuyện với DNS. Nó gọi `getaddrinfo()`, và glibc hỏi lần lượt các nguồn trong dòng `hosts` của `/etc/nsswitch.conf`, DNS chỉ là một trong số đó. Phần DNS của glibc là một stub: đọc `/etc/resolv.conf`, gửi câu hỏi có cờ RD tới server đầu tiên, chờ 5 giây rồi mới thử server sau. Hầu hết sự cố "DNS chậm" phía client nằm ở hai file đó.

- **Là gì**: phần code phía client gửi câu hỏi tới recursive resolver và nhận câu trả lời cuối cùng. Nó không tự đi từ root xuống. Trên Linux, đó là code trong glibc mà `getaddrinfo()` gọi tới.
- **Để làm gì**: cho mọi chương trình một API chung để đổi tên thành địa chỉ, với cùng một cấu hình cho cả máy.
- **Vì sao cần hiểu**: thời gian chờ, thứ tự server, search list và cách gửi A và AAAA đều do stub quyết định. Ở [resolution.md](../resolution/resolution.md), resolver chỉ chậm vài trăm mili giây. Ở phía stub, một cấu hình sai có thể biến mỗi lần tra thành 5 hay 15 giây.

## 2. Đường đi của getaddrinfo()

`getaddrinfo()` không biết DNS. Nó gọi NSS (Name Service Switch) của glibc. NSS đọc dòng `hosts` trong `/etc/nsswitch.conf` và hỏi lần lượt từng nguồn, cho tới khi một nguồn trả lời. Hình dưới là đường đi trên một máy Ubuntu desktop thường gặp:

<p align="center">
  <img src="images/stub_path.svg" alt="Sơ đồ. Ứng dụng gọi getaddrinfo www.example.net, vào NSS trong glibc với dòng hosts: files mdns4_minimal [NOTFOUND=return] dns. Bước 1 là files, tra /etc/hosts, có thì dừng. Bước 2 là mdns4_minimal, chỉ cho tên .local, multicast qua Avahi, tên .local không thấy thì dừng. Bước 3 là dns, stub của glibc đọc /etc/resolv.conf có nameserver 127.0.0.53, gửi A và AAAA qua UDP tới systemd-resolved ở 127.0.0.53, một forwarder có cache, rồi tới DNS server của mạng là router hay ISP">
</p>

- **`files`** là `/etc/hosts`. Tên có ở đây thì DNS không được hỏi.
- **`mdns4_minimal`** chỉ lo tên kết thúc bằng `.local`, hỏi bằng multicast trong mạng LAN. `[NOTFOUND=return]` nghĩa là tên `.local` không tìm thấy thì dừng, không hỏi DNS.
- **`dns`** là stub resolver của glibc, phần còn lại của note này.

Lab dưới đây dùng `/etc/nsswitch.conf` và `/etc/hosts` riêng của lab, với dòng `hosts: files dns`. `dnsnet.sh` bind-mount chúng trong mount namespace của lab, nên file thật của máy không đổi. `/etc/hosts` có thêm dòng `198.51.100.99 www.example.net`. Laptop tra tên bằng `gai`, một chương trình gọi `getaddrinfo()` như ứng dụng thường làm, rồi tra bằng dig. Sau đó lab đảo thứ tự hai nguồn. Cuối cùng, không còn dòng trong `/etc/hosts`, laptop xin cả IPv4 lẫn IPv6, có và không có `AI_ADDRCONFIG`. Lab dùng `office.sh` và `dnsnet.sh` của [dns.md](../dns.md) mục 4.

<details>
<summary>Code</summary>

```cpp
// Look names up with getaddrinfo(), one after another in the same process, as
// an application does, and print every address of each and how long each
// call took. The first argument picks the address family: unspec (IPv4 and
// IPv6) or inet (IPv4 only); "addrconfig" after it adds AI_ADDRCONFIG.
//   g++ -std=c++17 -O2 -Wall -Wextra gai.cpp -o gai
//   ./gai unspec addrconfig www.example.net mail.example.net
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>

static void lookup(const char* name, const addrinfo& hints) {
    addrinfo* res = nullptr;
    auto start = std::chrono::steady_clock::now();
    int rc = getaddrinfo(name, nullptr, &hints, &res);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    if (rc != 0) {
        printf("   %s: %s after %lld ms\n", name, gai_strerror(rc), static_cast<long long>(ms));
        return;
    }
    std::string addrs;
    for (addrinfo* a = res; a; a = a->ai_next) {
        char buf[INET6_ADDRSTRLEN];
        const void* where = a->ai_family == AF_INET
                                ? static_cast<const void*>(&reinterpret_cast<sockaddr_in*>(a->ai_addr)->sin_addr)
                                : static_cast<const void*>(&reinterpret_cast<sockaddr_in6*>(a->ai_addr)->sin6_addr);
        inet_ntop(a->ai_family, where, buf, sizeof buf);
        addrs += std::string(" ") + buf;
    }
    printf("   %s:%s after %lld ms\n", name, addrs.c_str(), static_cast<long long>(ms));
    freeaddrinfo(res);
}

int main(int argc, char** argv) {
    if (argc < 3) return 1;
    addrinfo hints{};
    hints.ai_family = strcmp(argv[1], "inet") == 0 ? AF_INET : AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;                  // one result per address, not one per socket type
    int first = 2;
    if (strcmp(argv[2], "addrconfig") == 0) {
        hints.ai_flags = AI_ADDRCONFIG;
        first = 3;
    }
    for (int i = first; i < argc; i++) lookup(argv[i], hints);
}
```

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh, whose /etc/hosts gets
# www.example.net at 198.51.100.99. The laptop looks the name up with gai and
# with dig, then again with the order of the sources in nsswitch.conf
# reversed. Last, without the /etc/hosts entry, it asks for
# IPv4 and IPv6 with and without AI_ADDRCONFIG; its frames are saved in
# sources.pcap. Needs no root:
#   unshare --user --map-root-user --net --mount bash sources.sh
. ./office.sh
. ./dnsnet.sh
dns_up
printf '127.0.0.1 localhost\n198.51.100.99 www.example.net\n' > /run/dns/hosts
echo "== hosts: files dns"
ip netns exec laptop ./gai inet www.example.net
echo "   dig: $(ip netns exec laptop dig +short www.example.net)"
echo "== hosts: dns files"
echo 'hosts: dns files' > /run/dns/nsswitch.conf
ip netns exec laptop ./gai inet www.example.net
echo 'hosts: files dns' > /run/dns/nsswitch.conf
printf '127.0.0.1 localhost\n' > /run/dns/hosts
./capture laptop:eth0 1500 sources.pcap & capture=$!
sleep 0.2
echo "== no entry in /etc/hosts, AF_UNSPEC"
ip netns exec laptop ./gai unspec www.example.net
sleep 0.5
echo "== AF_UNSPEC with AI_ADDRCONFIG, the laptop has no IPv6 address"
ip netns exec laptop ./gai unspec addrconfig mail.example.net
wait $capture
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra gai.cpp -o gai
unshare --user --map-root-user --net --mount bash sources.sh
# -> == hosts: files dns
# ->    www.example.net: 198.51.100.99 after 0 ms
# ->    dig: 198.51.100.10
# -> == hosts: dns files
# ->    www.example.net: 198.51.100.10 after 0 ms
# -> == no entry in /etc/hosts, AF_UNSPEC
# ->    www.example.net: 198.51.100.10 2001:db8::10 after 41 ms
# -> == AF_UNSPEC with AI_ADDRCONFIG, the laptop has no IPv6 address
# ->    mail.example.net: 198.51.100.25 after 41 ms
```

</details>

- **`/etc/hosts` thắng DNS.** Với `files dns`, ứng dụng nhận `198.51.100.99` trong 0 ms, còn dig trả `198.51.100.10`. dig tự gửi câu hỏi DNS, không đi qua NSS, nên không thấy `/etc/hosts`. Kiểm tra ứng dụng tra ra gì thì dùng `getent ahosts`, cũng đi qua NSS như `getaddrinfo()`.
- **Đảo thứ tự là đổi câu trả lời.** Với `dns files`, ứng dụng nhận `198.51.100.10`. Lần này mất 0 ms vì dnsmasq đã cache tên đó từ lần dig.
- **`AF_UNSPEC` gửi hai câu hỏi.** glibc gửi câu hỏi A và câu hỏi AAAA liền nhau, cách 45 µs, từ cùng một socket và cùng port 41822, rồi chờ cả hai câu trả lời.
- **`AI_ADDRCONFIG` bỏ câu hỏi AAAA khi máy không có địa chỉ IPv6.** Laptop của lab tắt IPv6, nên với cờ này glibc chỉ gửi câu hỏi A cho `mail.example.net`. Thêm cờ này là cách rẻ nhất để máy chỉ có IPv4 khỏi hỏi AAAA (mục 6).

## 3. /etc/resolv.conf

Stub của glibc đọc cấu hình từ `/etc/resolv.conf`. Bảng dưới là các dòng hay gặp, với giá trị mặc định của glibc 2.35:

<div align="center">

| Dòng | Mặc định | Nghĩa |
|:---|:---|:---|
| `nameserver 192.168.1.1` | | Server để hỏi, tối đa 3 dòng, hỏi theo thứ tự (mục 4) |
| `search corp.example.net example.net` | Phần sau dấu chấm đầu tiên của hostname | Hậu tố ghép vào tên ngắn (mục 5) |
| `options ndots:5` | 1 | Tên có ít dấu chấm hơn số này thì thử search list trước (mục 5) |
| `options timeout:1` | 5 giây, tối đa 30 | Thời gian chờ mỗi server trước khi thử server sau |
| `options attempts:3` | 2, tối đa 5 | Số vòng qua danh sách server |
| `options rotate` | tắt | Bắt đầu từ một server ngẫu nhiên thay vì luôn server đầu |
| `options single-request` | tắt | Gửi AAAA sau khi A có câu trả lời, thay vì gửi song song (mục 6) |
| `options single-request-reopen` | tắt | Như trên, và dùng socket mới cho câu hỏi thứ hai |
| `options edns0` | tắt | Thêm bản ghi OPT của EDNS(0) vào câu hỏi |
| `options trust-ad` | tắt | Tin cờ AD trong câu trả lời ([dnssec.md](../dnssec/dnssec.md)) |

</div>

Trên Ubuntu, `/etc/resolv.conf` là symlink tới `/run/systemd/resolve/stub-resolv.conf`, do systemd-resolved viết. File đó chỉ có `nameserver 127.0.0.53`, `options edns0 trust-ad` và search list lấy từ DHCP. Danh sách server thật nằm trong systemd-resolved (mục 7). Lab của note dùng đúng đường dẫn đó trong `/run` riêng của lab để đặt `nameserver 192.168.1.1`.

glibc đọc lại `/etc/resolv.conf` khi file đổi, từ glibc 2.26. Bản cũ hơn chỉ đọc một lần khi process khởi động, nên process chạy lâu không thấy server mới.

## 4. Khi nameserver không trả lời

Lab dưới đây cho router văn phòng thêm hai địa chỉ. Firewall bỏ mọi câu hỏi DNS tới `192.168.1.53`, còn ở `192.168.1.54` không có gì nghe port 53. Laptop tra tên bằng `gai` với nhiều file `/etc/resolv.conf` khác nhau. Mỗi lần tra là một tên mới, `h1` tới `h8`, để dnsmasq không có sẵn trong cache.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh. The office router gets
# two more addresses: 192.168.1.53, whose DNS queries its firewall drops, and
# 192.168.1.54, where nothing listens on port 53. The laptop looks names up
# with gai under several /etc/resolv.conf files, each lookup a new name so
# that dnsmasq has nothing cached. Needs no root:
#   unshare --user --map-root-user --net --mount bash timeout.sh
. ./office.sh
. ./dnsnet.sh
for i in $(seq 1 24); do echo "h$i  A     198.51.100.10" >> /run/dns/web/example.net.zone; done
dns_up
ip -n router addr add 192.168.1.53/24 dev eth0
ip -n router addr add 192.168.1.54/24 dev eth0
ip netns exec router nft add table inet lab
ip netns exec router nft add chain inet lab in '{ type filter hook input priority 0; }'
ip netns exec router nft add rule inet lab in ip daddr 192.168.1.53 udp dport 53 drop
ip netns exec laptop ping -c 1 -q 192.168.1.53 > /dev/null
ip netns exec laptop ping -c 1 -q 192.168.1.54 > /dev/null
n=0
try() {                                       # try RESOLV.CONF LOOKUPS: print the file, then gai the next names
    printf "$1" > /run/systemd/resolve/stub-resolv.conf
    echo "== $(printf "$1" | paste -sd ';' | sed 's/;/; /g')"
    names=""
    for i in $(seq 1 $2); do n=$((n + 1)); names="$names h$n.example.net"; done
    ip netns exec laptop ./gai inet $names
}
try 'nameserver 192.168.1.53\nnameserver 192.168.1.1\n' 1
try 'nameserver 192.168.1.53\nnameserver 192.168.1.1\noptions timeout:1\n' 1
try 'nameserver 192.168.1.54\nnameserver 192.168.1.1\n' 1
try 'nameserver 192.168.1.53\nnameserver 192.168.1.1\noptions rotate\n' 4
try 'nameserver 192.168.1.53\n' 1
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash timeout.sh
# -> == nameserver 192.168.1.53; nameserver 192.168.1.1
# ->    h1.example.net: 198.51.100.10 after 5108 ms
# -> == nameserver 192.168.1.53; nameserver 192.168.1.1; options timeout:1
# ->    h2.example.net: 198.51.100.10 after 1042 ms
# -> == nameserver 192.168.1.54; nameserver 192.168.1.1
# ->    h3.example.net: 198.51.100.10 after 41 ms
# -> == nameserver 192.168.1.53; nameserver 192.168.1.1; options rotate
# ->    h4.example.net: 198.51.100.10 after 5047 ms
# ->    h5.example.net: 198.51.100.10 after 41 ms
# ->    h6.example.net: 198.51.100.10 after 5046 ms
# ->    h7.example.net: 198.51.100.10 after 41 ms
# -> == nameserver 192.168.1.53
# ->    h8.example.net: Temporary failure in name resolution after 10009 ms
```

</details>

<div align="center">

| Cấu hình | Thời gian | Vì sao |
|:---|---:|:---|
| Server đầu bỏ gói, server sau sống | 5108 ms | Chờ đủ `timeout` 5 giây ở server đầu |
| Như trên, với `timeout:1` | 1042 ms | Chờ 1 giây |
| Server đầu không nghe port 53, server sau sống | 41 ms | Nhận `ECONNREFUSED` ngay, chuyển server không chờ |
| Server đầu bỏ gói, có `rotate` | 5047 hoặc 41 ms | Mỗi process bắt đầu ở một server ngẫu nhiên, rồi luân phiên |
| Chỉ một server, bỏ gói | 10009 ms, lỗi | `attempts` 2 lần, mỗi lần 5 giây, rồi `EAI_AGAIN` |

</div>

- **Server chết làm mọi lần tra chậm, không chỉ lần đầu.** Stub không nhớ server nào chết. Mỗi lần gọi `getaddrinfo()` lại bắt đầu từ server đầu và chờ đủ 5 giây. Đây là khác biệt lớn với resolver, vốn nhớ SRTT của từng server ([resolution.md](../resolution/resolution.md) mục 7).
- **Server từ chối nhanh hơn server im lặng.** glibc `connect()` socket UDP tới server, nên ICMP port unreachable thành `ECONNREFUSED` ngay ở lần đọc sau ([connect.md](../../../socket/connect/connect.md) mục 5). Firewall bỏ gói thì stub chỉ biết sau khi hết giờ.
- **`rotate` chia tải chứ không tránh được server chết.** Từ glibc 2.26, mỗi process bắt đầu từ một vị trí ngẫu nhiên trong danh sách, rồi tăng dần mỗi lần tra ([res_send.c](https://sourceware.org/git/?p=glibc.git;a=blob;f=resolv/res_send.c;hb=refs/tags/glibc-2.35#l193)). Với hai server, đúng một nửa số lần tra vẫn rơi vào server chết.

Thời gian chờ mỗi server không phải lúc nào cũng là `timeout`. glibc tính `timeout << i`, rồi chia cho số server nếu `i` lớn hơn 0, với `i` là vị trí của server trong danh sách ([res_send.c](https://sourceware.org/git/?p=glibc.git;a=blob;f=resolv/res_send.c;hb=refs/tags/glibc-2.35#l936)). Với hai server, cả hai đều chờ 5 giây. Với ba server, ba lần chờ là 5, 3 và 6 giây.

> Đặt `options timeout:1 attempts:2` cho máy chủ có nhiều server DNS trong `/etc/resolv.conf`. Một server chết lúc đó chỉ làm chậm 1 giây thay vì 5. Tốt hơn nữa là để một forwarder có cache trên máy, như systemd-resolved, lo việc chọn server (mục 7).

## 5. Search list và ndots

Tên có ít dấu chấm hơn `ndots` được ghép lần lượt với từng hậu tố trong search list trước, rồi mới thử nguyên tên. Tên có từ `ndots` dấu chấm trở lên thì thử nguyên tên trước. Tên kết thúc bằng dấu chấm là tên đầy đủ, không bao giờ ghép hậu tố.

Lab dưới đây cho laptop tra tên bằng `gai` với search list `corp.example.net example.net`, với `ndots:5` như trong Kubernetes và với `ndots` mặc định. Trước đó resolver của ISP đã biết server của `example.net`, nên mỗi tên chỉ tốn đường tới `ns1.example.net`. dnsmasq ghi log mọi câu hỏi nó nhận, và lab in các câu hỏi của từng lần tra.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh. The ISP's resolver
# first learns the servers of example.net, so that every lookup below costs
# one round trip per name. The laptop then looks names up with gai under
# resolv.conf files with a search list, and prints the queries dnsmasq got
# for each lookup. Needs no root:
#   unshare --user --map-root-user --net --mount bash search.sh
. ./office.sh
. ./dnsnet.sh
dns_up
ip netns exec laptop dig @203.0.113.1 example.net NS > /dev/null
seen=$(wc -l < /run/dns/dnsmasq.log)
try() {                                       # try RESOLV.CONF NAME
    printf "$1" > /run/systemd/resolve/stub-resolv.conf
    echo "== $(printf "$1" | paste -sd ';' | sed 's/;/; /g')"
    ip netns exec laptop ./gai unspec $2
    tail -n +$((seen + 1)) /run/dns/dnsmasq.log | sed -n 's/.*: query\[\([A-Z]*\)\] \([^ ]*\) from .*/      \1 \2/p'
    seen=$(wc -l < /run/dns/dnsmasq.log)
}
try 'nameserver 192.168.1.1\nsearch corp.example.net example.net\noptions ndots:5\n' www.example.net
try 'nameserver 192.168.1.1\nsearch corp.example.net example.net\noptions ndots:5\n' mail.example.net.
try 'nameserver 192.168.1.1\nsearch corp.example.net example.net\n' ns1.example.net
try 'nameserver 192.168.1.1\nsearch corp.example.net example.net\n' api
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash search.sh
# -> == nameserver 192.168.1.1; search corp.example.net example.net; options ndots:5
# ->    www.example.net: 198.51.100.10 2001:db8::10 after 165 ms
# ->       A www.example.net.corp.example.net
# ->       AAAA www.example.net.corp.example.net
# ->       A www.example.net.example.net
# ->       AAAA www.example.net.example.net
# ->       A www.example.net
# ->       AAAA www.example.net
# -> == nameserver 192.168.1.1; search corp.example.net example.net; options ndots:5
# ->    mail.example.net.: 198.51.100.25 after 41 ms
# ->       A mail.example.net
# ->       AAAA mail.example.net
# -> == nameserver 192.168.1.1; search corp.example.net example.net
# ->    ns1.example.net: 198.51.100.10 after 41 ms
# ->       A ns1.example.net
# ->       AAAA ns1.example.net
# -> == nameserver 192.168.1.1; search corp.example.net example.net
# ->    api: 198.51.100.10 2001:db8::10 after 82 ms
# ->       A api.corp.example.net
# ->       AAAA api.corp.example.net
# ->       A api.example.net
# ->       AAAA api.example.net
```

</details>

<div align="center">

| Tên | `ndots` | Số câu hỏi | Thời gian |
|:---|---:|---:|---:|
| `www.example.net` | 5 | 6 | 165 ms |
| `mail.example.net.`, có dấu chấm cuối | 5 | 2 | 41 ms |
| `ns1.example.net` | 1 | 2 | 41 ms |
| `api`, tên ngắn | 1 | 4 | 82 ms |

</div>

- **`ndots:5` biến một lần tra thành ba lần.** `www.example.net` chỉ có 2 dấu chấm, nên glibc thử `www.example.net.corp.example.net` và `www.example.net.example.net` trước, mỗi tên một cặp A và AAAA, và nhận NXDOMAIN. Sáu câu hỏi và 165 ms, trong khi một tên tra thẳng chỉ mất 41 ms.
- **Dấu chấm cuối bỏ qua search list.** `mail.example.net.` chỉ có hai câu hỏi, dù vẫn `ndots:5`.
- **Tên ngắn dùng search list đúng mục đích.** `api` thành `api.corp.example.net`, không có, rồi `api.example.net`.

Kubernetes đặt `ndots:5` và ba hậu tố `<namespace>.svc.cluster.local svc.cluster.local cluster.local` cho mọi pod ([tài liệu Kubernetes](https://kubernetes.io/docs/concepts/services-networking/dns-pod-service/)). Nhờ vậy, tên dịch vụ ngắn như `db` hay `db.prod` tra được trong cluster. Đổi lại, một tên ngoài cluster như `api.github.com` thử ba hậu tố trước, nên mỗi lần tra thành ít nhất tám câu hỏi. Ứng dụng gọi dịch vụ bên ngoài nên dùng tên có dấu chấm cuối, hoặc pod đặt `ndots` nhỏ hơn qua `dnsConfig`.

## 6. A và AAAA

Với `AF_UNSPEC`, glibc gửi câu hỏi A và AAAA song song trên cùng một socket, rồi chờ đủ hai câu trả lời. Có thiết bị chỉ xử lý được câu hỏi đầu, hoặc bỏ hẳn câu hỏi AAAA. Lab dưới đây giả lập một router như vậy: firewall của router bỏ mọi câu hỏi AAAA cho `www.example.net`. Laptop tra tên bằng `gai` với `AF_UNSPEC`, rồi thêm `AI_ADDRCONFIG`.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh. The firewall of the
# office router drops every AAAA query for www.example.net, as some broken
# routers and firewalls do with the second of two queries. The laptop looks
# the name up with gai for IPv4 and IPv6, with its frames saved in aaaa.pcap,
# then again with AI_ADDRCONFIG. Needs no root:
#   unshare --user --map-root-user --net --mount bash aaaa.sh
. ./office.sh
. ./dnsnet.sh
dns_up
ip netns exec router nft add table inet lab
ip netns exec router nft add chain inet lab in '{ type filter hook input priority 0; }'
# QTYPE of a query for www.example.net: byte 29 of the DNS message, 37 of UDP
ip netns exec router nft add rule inet lab in udp dport 53 @th,296,16 28 drop
./capture laptop:eth0 15500 aaaa.pcap & capture=$!
sleep 0.2
echo "== AF_UNSPEC"
ip netns exec laptop ./gai unspec www.example.net
wait $capture
echo "== AF_UNSPEC with AI_ADDRCONFIG"
ip netns exec laptop ./gai unspec addrconfig www.example.net
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash aaaa.sh
# -> == AF_UNSPEC
# ->    www.example.net: 198.51.100.10 after 15013 ms
# -> == AF_UNSPEC with AI_ADDRCONFIG
# ->    www.example.net: 198.51.100.10 after 0 ms
```

</details>

Hình dưới là capture ở laptop trong 15 giây đó:

<p align="center">
  <img src="images/stub_aaaa.svg" alt="Cửa sổ Wireshark mở aaaa.pcap với filter dns và cột Src Port. Frame 1 và 2 ở giây 0: laptop gửi A rồi AAAA cho www.example.net từ port 39231. Frame 3 ở giây 0.104: câu trả lời A 198.51.100.10. Frame 6 ở giây 5.005: gửi lại A từ port 39231, frame 7 trả lời ngay, frame 8 gửi AAAA từ port 39231. Frame 9 ở giây 10.008: gửi A từ port mới 39288, frame 10 trả lời, frame 11 gửi AAAA từ port mới 40285. Không câu hỏi AAAA nào có câu trả lời">
</p>

<div align="center">

| Lúc (s) | Việc của glibc |
|---:|:---|
| 0 | Gửi A và AAAA song song từ port 39231 |
| 0.1 | Nhận câu trả lời A, tiếp tục chờ AAAA |
| 5.0 | Hết 5 giây. Đã có một câu trả lời, nên chuyển sang `single-request`: gửi A, chờ câu trả lời, rồi mới gửi AAAA |
| 10.0 | Hết 5 giây. Chuyển sang `single-request-reopen`: mỗi câu hỏi một socket mới, port 39288 rồi 40285 |
| 15.0 | Hết 5 giây. Trả về địa chỉ IPv4 đã có |

</div>

glibc tự chuyển chế độ khi hết giờ mà mới nhận được một trong hai câu trả lời ([res_send.c](https://sourceware.org/git/?p=glibc.git;a=blob;f=resolv/res_send.c;hb=refs/tags/glibc-2.35#l990)). Hai chế độ đó chữa được thiết bị không xử lý nổi hai câu hỏi cùng port, nhưng không chữa được thiết bị bỏ hẳn AAAA. Ứng dụng nhận đúng địa chỉ, chỉ là sau 15 giây. Với `AI_ADDRCONFIG`, glibc không gửi AAAA trên máy không có IPv6, nên lần tra chỉ mất 0 ms.

Kubernetes từng gặp đúng triệu chứng này mà không có thiết bị nào lỗi. Hai gói UDP A và AAAA ra từ cùng một socket cùng lúc, đi qua NAT của node. Một race trong conntrack của kernel làm một trong hai gói bị bỏ, và pod thấy tra DNS chậm 5 giây ngẫu nhiên ([Launchpad 1836816](https://bugs.launchpad.net/ubuntu/+source/linux/+bug/1836816)). Bản sửa vào kernel từ năm 2019. Trước đó, cách tránh là đặt `single-request-reopen` cho pod, để hai câu hỏi đi từ hai socket khác nhau.

> Thấy tra DNS chậm đúng 5, 10 hay 15 giây là dấu hiệu của timeout ở stub. Bắt gói ở client và tìm câu hỏi không có câu trả lời, thường là AAAA.

## 7. systemd-resolved

Trên Ubuntu, `nameserver 127.0.0.53` trong `/etc/resolv.conf` trỏ tới systemd-resolved. Nó là một forwarder có cache chạy trên chính máy, và lo những việc stub của glibc không làm:

- **Server DNS theo từng interface.** DHCP của Wi-Fi, của VPN hay của dây mạng cho server và domain riêng. systemd-resolved gửi câu hỏi cho tên thuộc domain của VPN qua server của VPN, phần còn lại qua server mặc định.
- **Cache theo TTL**, mặc định bật ([cache.md](../cache/cache.md) mục 6).
- **Nhớ server chết** và chuyển sang server khác cho các câu hỏi sau, thay vì để mỗi process chờ 5 giây như glibc.

`resolvectl status` cho thấy server và domain của từng interface, `resolvectl query www.example.net` tra một tên qua systemd-resolved, và `/run/systemd/resolve/resolv.conf` liệt kê các server thật ở phía sau. Lab của note không chạy systemd-resolved, vì nó chạy như một service của systemd chứ không như một chương trình riêng.

## 8. Stub ngoài glibc

Không phải chương trình nào cũng đi qua glibc:

- **musl**, libc của Alpine Linux, gửi câu hỏi tới mọi `nameserver` cùng lúc và lấy câu trả lời về trước. Server chết không làm chậm như ở glibc. musl không có `single-request`. Tên có từ `ndots` dấu chấm trở lên chỉ được tra nguyên tên, không bao giờ thử search list sau đó ([musl wiki](https://wiki.musl-libc.org/functional-differences-from-glibc.html)).
- **Go** mặc định dùng resolver viết bằng Go, đọc `/etc/resolv.conf` và gửi câu hỏi trực tiếp, không gọi `getaddrinfo()` ([package net](https://pkg.go.dev/net#hdr-Name_Resolution)). `GODEBUG=netdns=cgo` bắt Go dùng `getaddrinfo()` của libc.
- **dig, nslookup, host** dùng thư viện của BIND, không đi qua NSS. Chúng dùng `/etc/resolv.conf` nhưng bỏ qua `/etc/hosts` (mục 2).
- **Java** đi qua `getaddrinfo()` nhưng giữ kết quả trong cache riêng 30 giây ([cache.md](../cache/cache.md) mục 6).

## 9. Sai lầm thường gặp

1. **Kiểm tra bằng dig rồi kết luận ứng dụng cũng thấy vậy.** dig không đi qua `/etc/hosts` và NSS. Dùng `getent ahosts` (mục 2).
2. **Để một server chết trong `/etc/resolv.conf`.** Mọi lần tra đều chờ 5 giây ở server đó, stub không nhớ (mục 4).
3. **Thêm `rotate` để tránh server chết.** Một nửa số lần tra vẫn rơi vào nó (mục 4).
4. **Gọi tên ngoài bằng tên không có dấu chấm cuối trong Kubernetes.** Mỗi lần tra thử ba hậu tố trước, thành ít nhất tám câu hỏi (mục 5).
5. **Xin cả IPv4 lẫn IPv6 trên máy chỉ có IPv4 mà không dùng `AI_ADDRCONFIG`.** Một thiết bị bỏ câu hỏi AAAA là mỗi lần tra mất 15 giây (mục 6).
6. **Sửa `/etc/resolv.conf` trên Ubuntu bằng tay.** systemd-resolved viết lại file đó. Đổi server bằng `resolvectl` hay cấu hình của NetworkManager (mục 7).

## 10. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Tra như ứng dụng, qua NSS | `getent ahosts www.example.net` |
| Xem các nguồn tên và thứ tự | `grep '^hosts' /etc/nsswitch.conf` |
| Xem server mà glibc hỏi | `cat /etc/resolv.conf` |
| Xem server thật sau systemd-resolved | `resolvectl status`, `/run/systemd/resolve/resolv.conf` |
| Tra qua systemd-resolved | `resolvectl query www.example.net` |
| Xem câu hỏi stub gửi đi | `tcpdump -n port 53` |

</div>

<div align="center">

| Con số của glibc 2.35 | Giá trị |
|:---|:---|
| Số `nameserver` tối đa | 3 |
| `timeout` mặc định | 5 giây, tối đa 30 |
| `attempts` mặc định | 2, tối đa 5 |
| `ndots` mặc định | 1 |
| Một câu hỏi AAAA bị bỏ | 15 giây, rồi trả IPv4 |
| Tên ngoài trong pod Kubernetes, `ndots:5` | Ít nhất 8 câu hỏi |

</div>

- Chậm đúng bội số của 5 giây là timeout của stub.
- Tên có dấu chấm cuối không bao giờ đi qua search list.
- `AI_ADDRCONFIG` bỏ AAAA trên máy không có IPv6.

## 11. Nguồn tham khảo

- Man page [getaddrinfo(3)](https://man7.org/linux/man-pages/man3/getaddrinfo.3.html), [resolv.conf(5)](https://man7.org/linux/man-pages/man5/resolv.conf.5.html), [nsswitch.conf(5)](https://man7.org/linux/man-pages/man5/nsswitch.conf.5.html), [hosts(5)](https://man7.org/linux/man-pages/man5/hosts.5.html), [systemd-resolved(8)](https://www.freedesktop.org/software/systemd/man/latest/systemd-resolved.service.html), [resolvectl(1)](https://www.freedesktop.org/software/systemd/man/latest/resolvectl.html).
- glibc 2.35: [`resolv/res_send.c`](https://sourceware.org/git/?p=glibc.git;a=blob;f=resolv/res_send.c;hb=refs/tags/glibc-2.35).
- Canonical, *Fix nf_conntrack races when dealing with same origin requests in NAT environments*, Launchpad bug 1836816, 2019. [bugs.launchpad.net](https://bugs.launchpad.net/ubuntu/+source/linux/+bug/1836816)
- Kubernetes, *DNS for Services and Pods*. [kubernetes.io](https://kubernetes.io/docs/concepts/services-networking/dns-pod-service/)
- musl, *Functional differences from glibc*, mục Name Resolver/DNS. [wiki.musl-libc.org](https://wiki.musl-libc.org/functional-differences-from-glibc.html)
- The Go Authors, *Package net*, mục Name Resolution. [pkg.go.dev](https://pkg.go.dev/net#hdr-Name_Resolution)
