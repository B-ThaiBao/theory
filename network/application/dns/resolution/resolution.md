# Phân giải đệ quy (recursive resolution)

> Đọc sau [dns.md](../dns.md) và [message.md](../message/message.md). Note này nói recursive resolver làm gì từ lúc nhận một câu hỏi tới lúc trả lời: đi từ root xuống theo referral, tìm địa chỉ của server, đi theo CNAME, giấu tên cần tra khỏi root, và chọn server khi có server chậm hay chết. Resolver trong các lab là BIND 9.18, và các con số về thời gian chờ lấy từ code của nó.
>
> Điều đáng ngạc nhiên nhất: khi mọi server của một domain không trả lời, mỗi lần tra một tên trong domain đó treo đúng 10 giây rồi mới nhận SERVFAIL. Resolver không nhớ là server đã chết, nên tên mới tiếp theo lại chờ đủ 10 giây (mục 7).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, BIND 9.18.39, dnsmasq 2.91 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root. Lệnh `tc` trong lab tự nạp module `sch_netem` nếu kernel chưa nạp.

## 1. Ý chính cần nắm

> Resolver giữ một câu hỏi và một zone gần nhất mà nó đã biết server. Mỗi vòng, nó hỏi một server của zone đó và đọc loại câu trả lời. Referral đưa nó xuống zone con, CNAME đổi tên cần tìm, câu trả lời thật hay câu trả lời "không có" kết thúc vòng lặp. Server nào chậm hay không trả lời thì resolver ghi nhận vào SRTT và hỏi server khác.

- **Là gì**: thuật toán của recursive resolver trong RFC 1034 mục 5.3.3, cộng các phần các resolver hiện đại thêm vào: QNAME minimisation, chọn server theo thời gian trả lời, giới hạn thời gian.
- **Để làm gì**: tìm câu trả lời cho stub mà stub chỉ cần gửi một câu hỏi. Mọi lượt hỏi root, TLD và server của domain đều do resolver làm, và kết quả được cache cho mọi client.
- **Vì sao cần hiểu**: thời gian của một lần tra cứu do vòng lặp này quyết định. Một tên miền cấu hình NS kém, một CNAME sang zone khác hay một server chết đều làm client chờ thêm hàng trăm mili giây tới 10 giây.

## 2. Đi từ root xuống

Lab dưới đây cho laptop tự làm việc của resolver với `www.example.net`. Nó hỏi root, rồi hỏi server mà root chỉ tới, rồi server tiếp theo, mỗi lần với `+norec` để server không tra hộ. Địa chỉ của root lấy từ root hints, hai địa chỉ sau lấy từ glue của câu trả lời trước. Lab dùng `office.sh` và `dnsnet.sh` của [dns.md](../dns.md) mục 4.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh. The laptop does by hand
# what a resolver does for www.example.net: it asks the root, then the server
# the root points to, then the next one, with +norec. Needs no root:
#   unshare --user --map-root-user --net --mount bash walk.sh
. ./office.sh
. ./dnsnet.sh
dns_up
ask() {                                       # ask SERVER NAME
    echo "== dig @$1 $2 +norec"
    ip netns exec laptop dig @$1 $2 +norec | expand | sed -n -e 's/.*status: \([A-Z]*\).*/   status: \1/p' \
        -e 's/^;; flags: \([^;]*\);.*/   flags:  \1/p' \
        -e 's/^;; \(ANSWER\|AUTHORITY\|ADDITIONAL\) SECTION:/   \1:/p' -e '/^[a-z]/s/^/      /p'
}
ask 192.0.2.10 www.example.net                # a.root-servers.net, from the root hints
ask 192.0.2.20 www.example.net                # a.gtld-servers.net, from the glue above
ask 198.51.100.10 www.example.net             # ns1.example.net, from the glue above
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash walk.sh
# -> == dig @192.0.2.10 www.example.net +norec
# ->    status: NOERROR
# ->    flags:  qr
# ->    AUTHORITY:
# ->       net.                    172800  IN      NS      a.gtld-servers.net.
# ->    ADDITIONAL:
# ->       a.gtld-servers.net.     172800  IN      A       192.0.2.20
# -> == dig @192.0.2.20 www.example.net +norec
# ->    status: NOERROR
# ->    flags:  qr
# ->    AUTHORITY:
# ->       example.net.            172800  IN      NS      ns1.example.net.
# ->    ADDITIONAL:
# ->       ns1.example.net.        172800  IN      A       198.51.100.10
# -> == dig @198.51.100.10 www.example.net +norec
# ->    status: NOERROR
# ->    flags:  qr aa
# ->    ANSWER:
# ->       www.example.net.        3600    IN      A       198.51.100.10
# ->    AUTHORITY:
# ->       example.net.            3600    IN      NS      ns1.example.net.
# ->    ADDITIONAL:
# ->       ns1.example.net.        3600    IN      A       198.51.100.10
```

</details>

Hai câu trả lời đầu là referral: không có cờ `aa`, phần answer trống, phần authority có NS của zone con, phần additional có glue. Câu trả lời thứ ba có `aa`, nghĩa là đã tới server giữ dữ liệu. `dig +trace www.example.net` làm đúng ba bước này và in từng bước.

Mỗi referral đưa resolver xuống gần tên cần tìm hơn một zone. Resolver cache NS và glue của mỗi referral theo TTL của chúng, ở đây là 172800 giây. Lần sau tra một tên khác trong `net` hay `example.net`, nó bắt đầu luôn từ zone gần nhất có trong cache, như lần tra `mail.example.net` ở [dns.md](../dns.md) mục 5.

## 3. Thuật toán của resolver

Hình dưới là vòng lặp của resolver, gồm cả các nhánh mà các mục sau đi sâu:

<p align="center">
  <img src="images/resolution_loop.svg" alt="Sơ đồ khối. Câu hỏi gồm tên và loại vào ô Có trong cache; có thì trả lời client. Không thì tìm zone gần nhất đã biết NS, không biết zone nào thì bắt đầu từ root hints. Tiếp theo chọn server có SRTT nhỏ nhất và gửi câu hỏi với RD bằng 0. Ô Có trả lời trước khi hết giờ, giờ chờ ít nhất 800 ms: không thì tăng SRTT và thử server khác, tổng quá 10 giây thì trả SERVFAIL cho client. Có thì xét loại câu trả lời, năm nhánh: Referral, cache NS và glue rồi quay lại bước tìm zone; CNAME, cache rồi đổi sang tên đích và quay lại bước xem cache; câu trả lời có aa, cache và trả lời client; NXDOMAIN hay NODATA, cache âm và trả lời client; lỗi hay REFUSED, bỏ server này rồi quay lại bước chọn server">
</p>

Trạng thái resolver giữ cho mỗi câu hỏi đang tìm gồm:

- **Tên và loại đang tìm.** Tên đổi khi gặp CNAME (mục 6).
- **Zone gần nhất đã biết**, gọi là zone cut, cùng danh sách server của nó. Zone này chỉ đi xuống theo referral, không bao giờ đi lên.
- **Server đã thử và kết quả.** Server trả REFUSED hay lỗi bị bỏ khỏi danh sách cho câu hỏi này.
- **Hạn chót của cả câu hỏi**, 10 giây ở BIND (`resolver-query-timeout`). Hết hạn mà chưa có câu trả lời thì trả SERVFAIL (mục 7).

Mỗi vòng tốn đúng một RTT tới server được hỏi, nếu server trả lời. Vì vậy thời gian của một lần tra cứu gần bằng tổng RTT của các server trên đường đi, như 30 + 30 + 20 ms ở [dns.md](../dns.md) mục 5. Cache càng có nhiều zone cut thì đường đi càng ngắn.

## 4. Server có tên nằm ngoài zone

Referral chỉ cho tên của server. Muốn hỏi server đó, resolver cần địa chỉ của nó. Có hai trường hợp:

- **Tên server nằm trong zone con**, như `ns1.example.net` cho zone `example.net`. Zone cha bắt buộc kèm glue, vì không có glue thì không ai tìm được địa chỉ đó.
- **Tên server nằm ở zone khác**, như `ns1.example.net` cho zone `example.org`. Zone cha không được kèm glue. Resolver phải tra riêng địa chỉ của server, từ root xuống, rồi mới hỏi được câu ban đầu.

Lab dưới đây thêm TLD `org` trên server thứ ba trong data center, `a0.nic.org`, và zone `example.org` có server duy nhất là `ns1.example.net`. Trong `example.net`, `shop` là CNAME tới `www.example.org` và `api` là CNAME tới `www.example.net`, dùng ở mục 6. Mọi server ghi log từng câu hỏi nhận được. Sau mỗi lần tra, lab in server nào nhận câu hỏi nào, tính bằng mili giây từ lúc laptop bắt đầu tra. Mỗi lần tra đi qua một resolver vừa khởi động, nên cache trống.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh, plus the org zone on a
# third server in the data center, a0.nic.org 192.0.2.30, and example.org,
# whose only server is ns1.example.net, a name outside org. In example.net,
# shop is a CNAME to www.example.org and api a CNAME to www.example.net.
# Every server logs its queries. The laptop looks up names through a freshly
# started ISP resolver and prints which server got which query, in ms since
# the lookup began. Last, it asks ns1.example.net for api.example.net
# directly. Needs no root:
#   unshare --user --map-root-user --net --mount bash outzone.sh
. ./office.sh
. ./dnsnet.sh
quiet tld2
ip link add ptld2 netns dc type veth peer name eth0 netns tld2
ip -n dc link set ptld2 master br0 up
ip -n tld2 addr add 192.0.2.30/24 dev eth0
ip -n tld2 link set eth0 address 02:00:00:00:03:30 up
ip -n tld2 route add default via 192.0.2.1
ip netns exec tld2 tc qdisc add dev eth0 root netem delay 30ms
while bridge -n dc link show | grep -q 'state disabled'; do sleep 0.1; done
mkdir -p /run/dns/tld2
cat >> /run/dns/root/root.zone <<'EOF2'
org.         172800 NS   a0.nic.org.
a0.nic.org.  172800 A    192.0.2.30
EOF2
cat > /run/dns/tld2/org.zone <<'EOF2'
$TTL 86400
org.         SOA  a0.nic.org. hostmaster.nic.org. 2026111000 1800 900 604800 86400
org.         NS   a0.nic.org.
a0.nic.org.  A    192.0.2.30
example.org. NS   ns1.example.net.
EOF2
cat > /run/dns/web/example.org.zone <<'EOF2'
$TTL 3600
@     SOA   ns1.example.net. hostmaster 2026111000 7200 3600 1209600 300
@     NS    ns1.example.net.
www   A     198.51.100.10
EOF2
echo 'shop  CNAME www.example.org.' >> /run/dns/web/example.net.zone
named_conf tld2 192.0.2.30 'zone "org" { type primary; file "org.zone"; };' 'recursion no;'
echo 'zone "example.org" { type primary; file "example.org.zone"; };' >> /run/dns/web/named.conf
for n in root tld tld2 web; do sed -i 's/dnssec-validation no;/& querylog yes;/' /run/dns/$n/named.conf; done
dns_up
named_up tld2
ip netns exec isp ping -c 1 -q 192.0.2.30 > /dev/null

declare -A read_up_to                         # lines of each log already shown
ms() {                                        # ms HH:MM:SS.fraction: milliseconds since midnight
    local h=${1%%:*} r=${1#*:}
    local m=${r%%:*} s=${r#*:}
    local f=${s#*.}
    echo $(( (10#$h * 3600 + 10#$m * 60 + 10#${s%.*}) * 1000 + 10#${f:0:3} ))
}
look() {                                      # look NAME: dig on the laptop, then the queries it caused
    local t0=$(ms $(date +%T.%N)) n t rest
    echo "== dig $1"
    ip netns exec laptop dig $1 +noall +answer +stats | expand |
        sed -n -e '/^[a-z]/s/^/   /p' -e 's/^;; Query time: /   time: /p'
    for n in root tld tld2 web; do
        tail -n +$((${read_up_to[$n]:-0} + 1)) /run/dns/$n/log |
            sed -n "s/^[^ ]* \([0-9:.]*\) .*: query: \([^ ]* IN [A-Z]*\) .*/\1 $n: \2/p" > /run/dns/new.$n
        read_up_to[$n]=$(wc -l < /run/dns/$n/log)
    done
    cat /run/dns/new.* | while read t rest; do echo "$(( $(ms $t) - t0 )) $rest"; done | sort -n |
        while read t rest; do printf '   %4d ms  %s\n' $t "$rest"; done
}
fresh() {                                     # a resolver with an empty cache, and an empty dnsmasq
    named_down isp
    named_up isp
    kill -HUP $(cat /run/dns/dnsmasq.pid)
}
look www.example.org
fresh
look shop.example.net
look api.example.net
echo "== dig @198.51.100.10 api.example.net +norec"
ip netns exec laptop dig @198.51.100.10 api.example.net +norec +noall +answer | expand | sed 's/^/   /'
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash outzone.sh
# -> == dig www.example.org
# ->    www.example.org.        3600    IN      A       198.51.100.10
# ->    time: 187 msec
# ->      35 ms  root: . IN NS
# ->      35 ms  root: org IN NS
# ->      66 ms  tld2: example.org IN NS
# ->      96 ms  root: ns1.example.net IN A
# ->     127 ms  tld: ns1.example.net IN A
# ->     158 ms  web: ns1.example.net IN A
# ->     180 ms  web: www.example.org IN A
# -> == dig shop.example.net
# ->    shop.example.net.       3600    IN      CNAME   www.example.org.
# ->    www.example.org.        3600    IN      A       198.51.100.10
# ->    time: 186 msec
# ->      30 ms  root: . IN NS
# ->      31 ms  root: net IN NS
# ->      61 ms  tld: example.net IN NS
# ->      92 ms  web: shop.example.net IN A
# ->     112 ms  root: org IN NS
# ->     143 ms  tld2: example.org IN NS
# ->     174 ms  web: www.example.org IN A
# -> == dig api.example.net
# ->    api.example.net.        3600    IN      CNAME   www.example.net.
# ->    www.example.net.        3600    IN      A       198.51.100.10
# ->    time: 61 msec
# ->      32 ms  web: api.example.net IN A
# ->      53 ms  web: www.example.net IN A
# -> == dig @198.51.100.10 api.example.net +norec
# ->    api.example.net.        3600    IN      CNAME   www.example.net.
# ->    www.example.net.        3600    IN      A       198.51.100.10
```

</details>

Lần tra `www.example.org` mất 187 ms, so với 103 ms của `www.example.net` ở [dns.md](../dns.md) mục 5:

<div align="center">

| Thời điểm (ms) | Server | Câu hỏi | Việc |
|---:|:---|:---|:---|
| 35 | root | NS `org` | Referral tới `a0.nic.org` |
| 66 | `a0.nic.org` | NS `example.org` | Referral tới `ns1.example.net`, không có glue |
| 96 | root | A `ns1.example.net` | Bắt đầu tra địa chỉ của server |
| 127 | server của `net` | A `ns1.example.net` | Referral tới `example.net`, có glue |
| 158 | `ns1.example.net` | A `ns1.example.net` | Địa chỉ của chính nó, `198.51.100.10` |
| 180 | `ns1.example.net` | A `www.example.org` | Câu trả lời cần tìm |

</div>

Ba dòng giữa là phần tra thêm, tốn thêm ba RTT. Tìm địa chỉ của `ns1.example.net` là một lần tra bình thường, nên nó chỉ kết thúc ở server giữ zone `example.net`. Glue `198.51.100.10` trong referral của `net` chỉ dùng để tới được server đó.

> Thời điểm trong bảng tính từ lúc laptop chạy dig, nên gồm 20 ms từ router tới ISP và khoảng 15 ms để khởi động dig. Hiệu giữa hai dòng mới là thời gian của một bước.

Câu hỏi tìm địa chỉ server không được rút gọn: root thấy cả `ns1.example.net`, không chỉ `net` như ở mục 5. BIND chỉ bật QNAME minimisation cho câu hỏi đến từ client ([query.c](https://gitlab.isc.org/isc-projects/bind9/-/blob/v9.18.39/lib/ns/query.c#L12525-L12527)), còn phần tìm địa chỉ server trong `adb.c` không bật cờ đó.

Resolver chỉ nhận dữ liệu trong phần authority và additional nếu dữ liệu đó thuộc zone của server đang được hỏi, gọi là quy tắc bailiwick. Nếu server của `org` gửi kèm một bản ghi A cho `ns1.example.net`, resolver bỏ qua bản ghi đó, vì `ns1.example.net` không thuộc zone `org`. Không có quy tắc này, server của một zone bất kỳ có thể ghi địa chỉ giả cho server của zone khác vào cache ([spoofing.md](../spoofing/spoofing.md)). Phía server, BIND không nạp bản ghi nằm ngoài zone: file zone `org` có bản ghi A cho `ns1.example.net` thì `named-checkzone` báo `ignoring out-of-zone data (ns1.example.net)`.

> Đặt server của domain trong zone của chính nó, kèm glue, thì resolver đỡ một lần tra. Nhưng nếu mọi server cùng nằm trong một zone và zone đó hỏng, domain cũng hỏng theo. Các nhà cung cấp DNS lớn vì vậy đặt tên server ở vài TLD khác nhau, như bốn server `ns-2048.awsdns-64.com`, `ns-2049.awsdns-65.net`, `ns-2050.awsdns-66.org` và `ns-2051.awsdns-67.co.uk` trong [ví dụ của Amazon Route 53](https://docs.aws.amazon.com/Route53/latest/DeveloperGuide/white-label-name-servers.html).

## 5. QNAME minimisation

Theo RFC 1034, resolver gửi nguyên câu hỏi tới mọi server trên đường đi: root cũng biết người dùng tra `www.example.net`. QNAME minimisation (RFC 9156) chỉ gửi cho mỗi server phần tên mà server đó cần để chỉ đường. Root chỉ cần biết `net`, server của `net` chỉ cần biết `example.net`.

Lab dưới đây cho root, server của `net` và `ns1.example.net` ghi log mọi câu hỏi. Laptop tra `www.example.net` hai lần, mỗi lần qua một resolver vừa khởi động: lần đầu với mặc định của BIND, lần sau tắt QNAME minimisation.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh. The root, the net server
# and ns1.example.net log every query they get. The laptop looks up
# www.example.net twice, each time through a freshly started ISP resolver:
# first with BIND's default QNAME minimisation, then with it disabled. Needs
# no root:
#   unshare --user --map-root-user --net --mount bash minimise.sh
. ./office.sh
. ./dnsnet.sh
for n in root tld web; do sed -i 's/dnssec-validation no;/& querylog yes;/' /run/dns/$n/named.conf; done
dns_up
declare -A read_up_to                         # lines of each log already shown
seen() {                                      # the queries each server got since the last call
    for n in root tld web; do
        tail -n +$((${read_up_to[$n]:-0} + 1)) /run/dns/$n/log | sed -n "s/.*: query: \([^ ]* IN [A-Z]*\) .*/   $n: \1/p"
        read_up_to[$n]=$(wc -l < /run/dns/$n/log)
    done
}
for mode in relaxed disabled; do
    named_down isp
    sed -i "s/recursion yes;.*/recursion yes; allow-recursion { any; }; qname-minimization $mode;/" /run/dns/isp/named.conf
    named_up isp
    kill -HUP $(cat /run/dns/dnsmasq.pid)     # SIGHUP empties the cache of dnsmasq
    echo "== qname-minimization $mode"
    ip netns exec laptop dig www.example.net > /dev/null
    seen
done
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash minimise.sh
# -> == qname-minimization relaxed
# ->    root: . IN NS
# ->    root: net IN NS
# ->    tld: example.net IN NS
# ->    web: www.example.net IN A
# -> == qname-minimization disabled
# ->    root: . IN NS
# ->    root: www.example.net IN A
# ->    tld: www.example.net IN A
# ->    web: www.example.net IN A
```

</details>

- **Với mặc định `relaxed`**, root chỉ thấy câu hỏi NS cho `net`, và server của `net` chỉ thấy câu hỏi NS cho `example.net`. Chỉ `ns1.example.net` thấy tên đầy đủ, và nó vốn phải thấy.
- **Khi tắt**, cả root và server của `net` đều nhận câu hỏi A cho `www.example.net`.
- **Số câu hỏi như nhau**, ba câu cho ba server, cộng câu hỏi mồi `. NS`. Ở đây giấu tên không tốn thêm thời gian.

Ở chế độ `relaxed`, BIND hỏi NS cho từng tầng của tên. Server trả NXDOMAIN hay câu trả lời lạ cho câu hỏi rút gọn thì BIND quay lại gửi nguyên tên. Chế độ `strict` không quay lại, nên tra hỏng với những server sai chuẩn ([tài liệu BIND](https://bind9.readthedocs.io/en/v9.18.39/reference.html#namedconf-statement-qname-minimization)). Lỗi hay gặp là server trả NXDOMAIN cho một tên trung gian không có bản ghi nào, trong khi bên dưới vẫn có tên. Theo RFC 8020, NXDOMAIN nghĩa là bên dưới cũng không có gì.

Tên dài nhiều tầng tốn thêm câu hỏi. Tên như `a.b.c.d.example.net` cần một câu hỏi cho mỗi tầng mà resolver chưa biết là zone hay không. RFC 9156 khuyên giới hạn số câu hỏi rút gọn để tên rất dài không biến thành hàng chục câu hỏi.

## 6. CNAME

CNAME đổi tên cần tìm. Resolver cache CNAME rồi bắt đầu lại vòng lặp với tên đích, từ bước xem cache. Lab ở mục 4 tra thêm hai tên, qua một resolver vừa khởi động, rồi hỏi thẳng `ns1.example.net` về `api.example.net`:

<div align="center">

| Tên | CNAME tới | Thời gian | Câu hỏi tới server |
|:---|:---|---:|:---|
| `shop.example.net` | `www.example.org`, zone khác | 186 ms | root, `net`, `ns1` cho tên đầu; root, `org`, `ns1` cho tên đích |
| `api.example.net` | `www.example.net`, cùng zone | 61 ms | `ns1` hai lần |

</div>

- **CNAME sang zone khác là một lần tra mới.** Câu hỏi cho `shop` tới `ns1.example.net` ở 92 ms. Ngay khi CNAME về, resolver bắt đầu lại từ root cho `www.example.org`, ở 112 ms: thêm ba RTT. Địa chỉ của `ns1.example.net` thì đã có trong cache, nên không phải tra lại như ở mục 4.
- **BIND hỏi lại tên đích kể cả khi câu trả lời đã có nó.** `ns1.example.net` trả về cả CNAME của `api` lẫn bản ghi A của `www`, như dòng cuối của lab cho thấy. BIND 9.18 chỉ nhận bản ghi đúng tên đang hỏi ([`rctx_answer_scan()`](https://gitlab.isc.org/isc-projects/bind9/-/blob/v9.18.39/lib/dns/resolver.c#L8879-L8980)), nên lấy CNAME rồi hỏi `www.example.net` thêm một lần, tốn thêm 21 ms.

Trang web lớn hay đặt `www` là CNAME tới tên của CDN, tên đó lại là CNAME tới một tên khác của CDN. Mỗi mắt xích nằm ở zone khác là một lần tra mới. Cache giúp các lần sau, cho tới khi TTL của từng mắt xích hết hạn ([cache.md](../cache/cache.md)).

## 7. Chọn server và server chết

Một zone thường có từ hai server trở lên. Resolver chọn server theo SRTT (smoothed round-trip time), thời gian trả lời trung bình mà nó đo được cho từng địa chỉ. BIND 9.18 giữ SRTT trong `adb.c` theo bốn quy tắc:

1. **Địa chỉ chưa hỏi lần nào có SRTT ngẫu nhiên từ 1 tới 31 µs** ([adb.c](https://gitlab.isc.org/isc-projects/bind9/-/blob/v9.18.39/lib/dns/adb.c#L1852)). Nó luôn nhỏ hơn mọi server đã đo, nên server mới được thử trước.
2. **Mỗi câu trả lời cập nhật SRTT theo trung bình trượt**: 70% giá trị cũ cộng 30% RTT vừa đo ([adb.c](https://gitlab.isc.org/isc-projects/bind9/-/blob/v9.18.39/lib/dns/adb.c#L4245-L4266), [resolver.c](https://gitlab.isc.org/isc-projects/bind9/-/blob/v9.18.39/lib/dns/resolver.c#L1352-L1359)).
3. **Mỗi lần hết giờ chờ, SRTT bị cộng thêm một số ngẫu nhiên.** Server chưa từng trả lời câu hỏi EDNS bị cộng tới 262 ms ([resolver.c](https://gitlab.isc.org/isc-projects/bind9/-/blob/v9.18.39/lib/dns/resolver.c#L1398-L1440)).
4. **Server không được chọn có SRTT giảm dần**, nhân với 511/512, nhiều nhất một lần mỗi giây. Sau một thời gian dài, server chậm được thử lại.

Giờ chờ cho mỗi câu hỏi là 800 ms (`resolver-retry-interval`), hoặc SRTT cộng 50 tới 200 ms nếu lớn hơn ([`fctx_setretryinterval()`](https://gitlab.isc.org/isc-projects/bind9/-/blob/v9.18.39/lib/dns/resolver.c#L2076-L2147)). Sau vài lần thử, giờ chờ tăng gấp đôi. Cả câu hỏi của client không được quá 10 giây (`resolver-query-timeout`).

Lab dưới đây thêm server thứ hai cho `example.net`: `ns2.example.net`, `192.0.2.53` trong data center, RTT 30 ms, trong khi `ns1.example.net` có RTT 20 ms. Zone có sẵn các tên `h1` tới `h24`, nên mỗi lần tra là tên mới với mọi cache. Một rule đếm trong firewall của mỗi server cho biết bao nhiêu câu hỏi tới được server đó. Lab có ba ca, mỗi ca qua một resolver vừa khởi động: cả hai server trả lời, `ns2` bỏ mọi câu hỏi, rồi cả hai cùng bỏ. dig chỉ hỏi một lần và chờ tới 15 giây, lâu hơn resolver.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh, plus a second server
# for example.net: ns2.example.net, 192.0.2.53 in the data center, 30 ms away
# from the ISP, while ns1.example.net is 20 ms away. Names h1 to h24 exist in
# the zone, so each lookup is new to every cache. A counting rule in the
# firewall of each server shows how many queries reached it. The laptop
# looks up names in three cases, each through a freshly started ISP resolver:
# both servers answer, ns2 drops every query, both drop. dig asks once and
# waits up to 15 s, longer than the resolver. The frames of the ISP during
# the first lookup of the last case are saved in failover.pcap. Needs no
# root:
#   unshare --user --map-root-user --net --mount bash failover.sh
. ./office.sh
. ./dnsnet.sh
quiet ns2
ip link add pns2 netns dc type veth peer name eth0 netns ns2
ip -n dc link set pns2 master br0 up
ip -n ns2 addr add 192.0.2.53/24 dev eth0
ip -n ns2 link set eth0 address 02:00:00:00:03:53 up
ip -n ns2 route add default via 192.0.2.1
ip netns exec ns2 tc qdisc add dev eth0 root netem delay 30ms
while bridge -n dc link show | grep -q 'state disabled'; do sleep 0.1; done
mkdir -p /run/dns/ns2
printf 'example.net.        NS   ns2.example.net.\nns2.example.net.    A    192.0.2.53\n' >> /run/dns/tld/net.zone
printf '@     NS    ns2\nns2   A     192.0.2.53\n' >> /run/dns/web/example.net.zone
for i in $(seq 1 24); do echo "h$i  A     198.51.100.10" >> /run/dns/web/example.net.zone; done
cp /run/dns/web/example.net.zone /run/dns/ns2/
named_conf ns2 192.0.2.53 'zone "example.net" { type primary; file "example.net.zone"; };' 'recursion no;'
dns_up
named_up ns2
ip netns exec isp ping -c 1 -q 192.0.2.53 > /dev/null
for n in web ns2; do ip netns exec $n iptables -A INPUT -p udp --dport 53; done

queries() { ip netns exec $1 iptables -L INPUT -n -v -x | awk 'NR == 3 { print $1 }'; }
fresh() {                                     # a resolver with an empty cache, and an empty dnsmasq
    named_down isp
    named_up isp
    kill -HUP $(cat /run/dns/dnsmasq.pid)
}
look() {                                      # look NAME: status, time, and the queries each server got
    local a=$(queries web) b=$(queries ns2) out
    out=$(ip netns exec laptop dig +tries=1 +timeout=15 $1)
    printf '   %-16s %-8s %5d ms   ns1 %d  ns2 %d\n' $1 \
        $(echo "$out" | sed -n 's/.*status: \([A-Z]*\).*/\1/p') \
        $(echo "$out" | sed -n 's/^;; Query time: \([0-9]*\) msec/\1/p') \
        $(($(queries web) - a)) $(($(queries ns2) - b))
}
echo "== both servers answer"
fresh
for i in $(seq 1 8); do look h$i.example.net; done
echo "== ns2 drops every query"
ip netns exec ns2 iptables -A INPUT -p udp --dport 53 -j DROP
fresh
for i in $(seq 9 16); do look h$i.example.net; done
echo "== both drop"
ip netns exec web iptables -A INPUT -p udp --dport 53 -j DROP
fresh
./capture isp:any 10500 failover.pcap & capture=$!
sleep 0.2
look h17.example.net
wait $capture
look h18.example.net
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash failover.sh
# -> == both servers answer
# ->    h1.example.net   NOERROR    102 ms   ns1 1  ns2 0
# ->    h2.example.net   NOERROR     51 ms   ns1 0  ns2 1
# ->    h3.example.net   NOERROR     41 ms   ns1 1  ns2 0
# ->    h4.example.net   NOERROR     51 ms   ns1 0  ns2 1
# ->    h5.example.net   NOERROR     41 ms   ns1 1  ns2 0
# ->    h6.example.net   NOERROR     42 ms   ns1 1  ns2 0
# ->    h7.example.net   NOERROR     42 ms   ns1 1  ns2 0
# ->    h8.example.net   NOERROR     52 ms   ns1 0  ns2 1
# -> == ns2 drops every query
# ->    h9.example.net   NOERROR    103 ms   ns1 1  ns2 0
# ->    h10.example.net  NOERROR    842 ms   ns1 1  ns2 1
# ->    h11.example.net  NOERROR     41 ms   ns1 1  ns2 0
# ->    h12.example.net  NOERROR     41 ms   ns1 1  ns2 0
# ->    h13.example.net  NOERROR     41 ms   ns1 1  ns2 0
# ->    h14.example.net  NOERROR     41 ms   ns1 1  ns2 0
# ->    h15.example.net  NOERROR     42 ms   ns1 1  ns2 0
# ->    h16.example.net  NOERROR     41 ms   ns1 1  ns2 0
# -> == both drop
# ->    h17.example.net  SERVFAIL 10042 ms   ns1 3  ns2 3
# ->    h18.example.net  SERVFAIL 10042 ms   ns1 5  ns2 4
```

</details>

### 7.1. Hai server cùng sống

Server chậm hơn vẫn nhận 3 trong 8 câu hỏi: `h2`, `h4` và `h8` tới `ns2`, mất 51 ms thay vì 41 ms. Bảng dưới tính SRTT theo quy tắc 1 và 2, với RTT 20 ms tới `ns1` và 30 ms tới `ns2`. Lần tra `h1` đi tới `ns1` vì giá trị ngẫu nhiên của nó nhỏ hơn.

<div align="center">

| Lần tra | SRTT `ns1` trước (ms) | SRTT `ns2` trước (ms) | Chọn | Lab đo được |
|:---|---:|---:|:---|:---|
| `h1` | ~0 | ~0 | `ns1` | `ns1` |
| `h2` | 6.0 | ~0 | `ns2` | `ns2` |
| `h3` | 6.0 | 9.0 | `ns1` | `ns1` |
| `h4` | 10.2 | 9.0 | `ns2` | `ns2` |
| `h5` | 10.2 | 15.3 | `ns1` | `ns1` |
| `h6` | 13.1 | 15.3 | `ns1` | `ns1` |
| `h7` | 15.2 | 15.3 | `ns1` | `ns1` |
| `h8` | 16.6 | 15.3 | `ns2` | `ns2` |

</div>

SRTT bắt đầu từ gần 0 và chỉ đi 30% quãng đường tới RTT thật sau mỗi lần đo. Vì vậy trong vài chục câu hỏi đầu, hai server thay nhau dẫn. Về lâu dài, `ns1` nhận gần hết câu hỏi, còn `ns2` chỉ được hỏi lại mỗi khi SRTT của `ns1` vượt giá trị cũ của nó. Như vậy resolver vẫn biết `ns2` còn sống và nhanh tới đâu.

### 7.2. Một server chết

Khi `ns2` bỏ mọi câu hỏi, chỉ lần tra `h10` bị chậm: 842 ms, gồm 800 ms chờ `ns2` và 41 ms của một lần tra bình thường qua `ns1`. Lần tra vẫn thành công, client chỉ thấy chậm.

`ns2` chưa từng trả lời nên có SRTT gần 0 và được chọn ngay lần tra thứ hai. Hết giờ chờ, SRTT của nó bị cộng một số ngẫu nhiên tới 262 ms. Số này gần như luôn lớn hơn SRTT khoảng 10 ms của `ns1`, nên các lần tra sau đều tới `ns1`. Nếu số ngẫu nhiên nhỏ, `ns2` có thể bị chọn thêm một lần và thêm một lần chờ 800 ms.

> Một server chết trong số NS của domain làm chậm vài lần tra cứu đầu ở mỗi resolver, mỗi lần 800 ms. Với hàng triệu resolver trên Internet, đó là hàng triệu lần chờ cho tới khi server được sửa hoặc bị bỏ khỏi NS.

### 7.3. Mọi server chết

Khi cả hai server bỏ mọi câu hỏi, dig nhận SERVFAIL sau 10042 ms. Hình dưới là các câu hỏi resolver gửi đi trong lần tra `h17`:

<p align="center">
  <img src="images/resolution_failover.svg" alt="Cửa sổ Wireshark mở failover.pcap với filter dns. Frame 1 ở giây 0: router hỏi ISP A h17.example.net. Frame 2 tới 7: câu hỏi mồi, NS net tới root, NS example.net tới server của net, trả về hai server ns1 và ns2. Frame 8 ở giây 0.062: hỏi 192.0.2.53. Frame 9 ở giây 0.863: hỏi 198.51.100.10. Frame 10 ở giây 1.664: hỏi 192.0.2.53. Frame 21 ở giây 3.265: hỏi 198.51.100.10. Frame 22 ở giây 4.867: hỏi 192.0.2.53. Frame 23 ở giây 8.071: hỏi 198.51.100.10. Frame 24 ở giây 10.001: ISP trả Server failure cho router. Frame 25 và 26 ở giây 10.022: router hỏi lại và nhận Server failure ngay">
</p>

<div align="center">

| Lần gửi | Server | Thời điểm (s) | Chờ trước lần này (s) |
|:---|:---|---:|---:|
| 1 | `ns2` | 0.062 | |
| 2 | `ns1` | 0.863 | 0.8 |
| 3 | `ns2` | 1.664 | 0.8 |
| 4 | `ns1` | 3.265 | 1.6 |
| 5 | `ns2` | 4.867 | 1.6 |
| 6 | `ns1` | 8.071 | 3.2 |
| SERVFAIL | | 10.001 | |

</div>

- **Giờ chờ bắt đầu ở 800 ms rồi tăng gấp đôi**, và resolver xen kẽ hai server.
- **Hạn chót 10 giây cắt lần chờ cuối.** Lần chờ sau lần gửi thứ 6 đáng lẽ dài ít nhất 3.2 giây, nhưng chỉ còn 1.9 giây tới hạn, nên resolver trả SERVFAIL ở giây 10.001.
- **SERVFAIL được cache 1 giây** (`servfail-ttl`). dnsmasq hỏi lại ngay khi nhận SERVFAIL (frame 25), và resolver trả SERVFAIL lần nữa trong chưa tới 1 ms (frame 26).
- **Tên mới lại chờ đủ 10 giây.** `h18` cũng SERVFAIL sau 10042 ms, với 9 câu hỏi. SRTT cao chỉ đổi thứ tự thử, không làm resolver bỏ cuộc sớm hơn.

Client thường không chờ được 10 giây. glibc mặc định chờ 5 giây cho mỗi lần hỏi, nên stub có thể hỏi lại hoặc báo lỗi trước khi resolver kịp trả SERVFAIL ([stub.md](../stub/stub.md)). Phía người dùng thấy trang web "treo" rồi báo không tìm thấy tên.

## 8. Sai lầm thường gặp

1. **Đặt mọi server của domain sau một điểm hỏng chung.** Một mạng, một nhà cung cấp hay một zone hỏng là cả domain hỏng, và mỗi lần tra treo 10 giây ở resolver (mục 7.3).
2. **Để một server chết trong danh sách NS.** Tra cứu vẫn được nhưng vài lần đầu ở mỗi resolver chậm thêm 800 ms (mục 7.2).
3. **Đặt server của domain ở zone khác mà không cần.** Resolver tốn thêm vài RTT để tìm địa chỉ server khi cache trống (mục 4).
4. **Xếp chuỗi CNAME qua nhiều zone.** Mỗi mắt xích ở zone khác là một lần tra mới, và BIND hỏi lại tên đích kể cả trong cùng zone (mục 6).
5. **Trả NXDOMAIN cho tên trung gian không có bản ghi.** Resolver dùng QNAME minimisation hiểu là bên dưới không có gì (mục 5).
6. **Đọc thời gian tra cứu ở client mà quên resolver có giới hạn 10 giây.** Client nào chờ ít hơn sẽ báo lỗi trước khi resolver kịp trả lời (mục 7.3).

## 9. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Tự đi từ root xuống | `dig +trace www.example.net` |
| Hỏi một server, không nhờ tra hộ | `dig @192.0.2.10 www.example.net +norec` |
| Xem server của một zone | `dig example.net NS` |
| Xem câu hỏi BIND nhận | `querylog yes;` hoặc `rndc querylog on` |
| Tắt QNAME minimisation trên BIND | `qname-minimization disabled;` |
| Đổi giờ chờ và hạn chót của BIND | `resolver-retry-interval`, `resolver-query-timeout` |

</div>

<div align="center">

| Con số của BIND 9.18 | Giá trị |
|:---|:---|
| SRTT của server chưa hỏi | 1-31 µs ngẫu nhiên |
| Cập nhật SRTT | 0.7 × cũ + 0.3 × mới |
| Phạt khi hết giờ, server chưa trả lời EDNS | Ngẫu nhiên tới 262 ms |
| Giờ chờ đầu tiên | 800 ms, sau đó gấp đôi |
| Hạn chót của một câu hỏi | 10 giây, rồi SERVFAIL |
| Cache SERVFAIL | 1 giây |

</div>

- Mỗi zone chưa có trong cache tốn một RTT, mỗi tên server nằm ngoài zone tốn thêm một lần tra.
- Referral không có `aa`. Câu trả lời cuối có `aa`.
- Resolver không nhớ server chết: tên mới lại chờ đủ hạn chót.

## 10. Nguồn tham khảo

- P. Mockapetris, RFC 1034, *Domain Names - Concepts and Facilities*, 1987, mục 5.3.3 về thuật toán của resolver. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1034)
- R. Elz, R. Bush, RFC 2181, *Clarifications to the DNS Specification*, 1997, mục 5.4.1 về độ tin cậy của dữ liệu. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2181)
- S. Bortzmeyer, R. Dolmans, P. Hoffman, RFC 9156, *DNS Query Name Minimisation to Improve Privacy*, 2021. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9156)
- S. Bortzmeyer, S. Huque, RFC 8020, *NXDOMAIN: There Really Is Nothing Underneath*, 2016. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8020)
- P. Koch, M. Larson, P. Hoffman, RFC 8109, *Initializing a DNS Resolver with Priming Queries*, 2017. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8109)
- ISC, *BIND 9.18 Administrator Reference Manual*: [`qname-minimization`](https://bind9.readthedocs.io/en/v9.18.39/reference.html#namedconf-statement-qname-minimization), [`servfail-ttl`](https://bind9.readthedocs.io/en/v9.18.39/reference.html#namedconf-statement-servfail-ttl), [`querylog`](https://bind9.readthedocs.io/en/v9.18.39/reference.html#namedconf-statement-querylog).
- BIND 9.18.39: [`lib/dns/resolver.c`](https://gitlab.isc.org/isc-projects/bind9/-/blob/v9.18.39/lib/dns/resolver.c), [`lib/dns/adb.c`](https://gitlab.isc.org/isc-projects/bind9/-/blob/v9.18.39/lib/dns/adb.c), mặc định trong [`bin/named/config.c`](https://gitlab.isc.org/isc-projects/bind9/-/blob/v9.18.39/bin/named/config.c#L199-L200).
