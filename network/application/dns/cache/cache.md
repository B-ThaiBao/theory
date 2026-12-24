# Cache của DNS (DNS caching)

> Đọc sau [dns.md](../dns.md) và [resolution.md](../resolution/resolution.md). Note này nói resolver và forwarder giữ câu trả lời bao lâu, câu trả lời "không có" được giữ ra sao, sau bao lâu client thấy một bản ghi vừa đổi, và cache làm gì khi server authoritative không trả lời.
>
> Điều đáng ngạc nhiên nhất: một tên vừa tạo vẫn bị báo không tồn tại thêm 18 giây sau khi server authoritative đã có nó, chỉ vì laptop hỏi tên đó trước khi tạo. Resolver cache cả câu trả lời NXDOMAIN (mục 4).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, BIND 9.18.39 và dnsmasq 2.91. Các lab chạy trong network namespace và không cần root. Lệnh `tc` trong lab tự nạp module `sch_netem` nếu kernel chưa nạp.

## 1. Ý chính cần nắm

> Mỗi bản ghi mang một TTL do chủ zone đặt. Cache giữ bản ghi đúng ngần ấy giây rồi bỏ, và trả cho client thời gian còn lại chứ không phải TTL gốc. Câu trả lời "không có" cũng được cache, với TTL lấy từ SOA của zone. Đổi một bản ghi không lan đi đâu cả: client thấy bản mới khi bản cũ trong cache hết TTL.

- **Là gì**: bộ nhớ của resolver, forwarder và đôi khi của chính ứng dụng, giữ câu trả lời DNS trong thời gian TTL cho phép.
- **Để làm gì**: tiết kiệm lượt hỏi và thời gian. Lần tra `www.example.net` đầu tiên ở [dns.md](../dns.md) mục 5 mất 103 ms qua ba server, lần thứ hai mất 0 ms. Root và server của TLD cũng không chịu nổi nếu mọi câu hỏi đều tới chúng.
- **Vì sao cần hiểu**: mọi thay đổi DNS đều đi qua cache. TTL quyết định một thay đổi cần bao lâu để tới client, và cũng quyết định domain còn tra được bao lâu khi server authoritative hỏng.

## 2. TTL

TTL (time to live) là số giây một bản ghi được phép nằm trong cache. Chủ zone đặt TTL cho từng RRset, hoặc một giá trị chung bằng `$TTL` ở đầu file zone. Cache trả cho client TTL còn lại, nên TTL client thấy giảm dần theo thời gian.

Lab dưới đây thêm `old.example.net` với TTL hai tuần. Laptop hỏi `www.example.net` và `old.example.net` qua dnsmasq, rồi 5 giây sau hỏi lại qua dnsmasq, qua resolver của ISP và qua `ns1.example.net`, và in TTL của từng câu trả lời. Lab dùng `office.sh` và `dnsnet.sh` của [dns.md](../dns.md) mục 4.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh, plus old.example.net,
# whose TTL is two weeks. The laptop asks for www.example.net and
# old.example.net through dnsmasq, then again 5 s later through dnsmasq, the
# ISP's resolver and ns1.example.net, and prints the TTL of each answer.
# Needs no root:
#   unshare --user --map-root-user --net --mount bash ttl.sh
. ./office.sh
. ./dnsnet.sh
echo 'old   1209600 A 198.51.100.10' >> /run/dns/web/example.net.zone
dns_up
ttl() {                                       # ttl NAME [@SERVER]: the TTL of the A record
    ip netns exec laptop dig $1 ${2:-} +noall +answer | awk '{ print $2 }'
}
for name in www.example.net old.example.net; do
    echo "== $name"
    echo "   0 s, dnsmasq:  $(ttl $name)"
done
sleep 5
for name in www.example.net old.example.net; do
    echo "== $name, 5 s later"
    echo "   dnsmasq:          $(ttl $name)"
    echo "   ISP resolver:     $(ttl $name @203.0.113.1)"
    echo "   ns1.example.net:  $(ttl $name @198.51.100.10)"
done
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash ttl.sh
# -> == www.example.net
# ->    0 s, dnsmasq:  3600
# -> == old.example.net
# ->    0 s, dnsmasq:  604800
# -> == www.example.net, 5 s later
# ->    dnsmasq:          3595
# ->    ISP resolver:     3595
# ->    ns1.example.net:  3600
# -> == old.example.net, 5 s later
# ->    dnsmasq:          604794
# ->    ISP resolver:     604794
# ->    ns1.example.net:  1209600
```

</details>

- **Server authoritative luôn trả TTL gốc.** `ns1.example.net` trả 3600 cho `www` ở mọi lần hỏi.
- **Cache trả TTL còn lại.** 5 giây sau, cả dnsmasq lẫn resolver của ISP trả 3595.
- **Các tầng cache hết hạn cùng lúc.** dnsmasq nhận bản ghi từ resolver với TTL còn lại, nên bản trong dnsmasq và bản trong resolver hết hạn cùng một thời điểm. Thêm một forwarder không làm client chờ lâu hơn.
- **Resolver đặt trần cho TTL.** `old.example.net` có TTL 1209600 giây ở server, nhưng resolver chỉ giữ 604800 giây, tức một tuần. Đó là `max-cache-ttl` mặc định của BIND 9.18, và cũng là trần RFC 8767 gợi ý.

TTL là số nguyên 32 bit, đơn vị giây. Cache tính thời gian theo giây chẵn, nên một bản ghi có thể hết hạn sớm hơn tới một giây so với lúc tính chính xác từ khi nó vào cache, như lần tra `fast` ở mục 3.

## 3. Đổi một bản ghi

Lab dưới đây có hai tên: `fast.example.net` với TTL 10 giây và `slow.example.net` với TTL 60 giây. Laptop tra cả hai, rồi 2 giây sau cả hai đổi sang địa chỉ `198.51.100.20` trên `ns1.example.net`. Laptop hỏi lại mỗi giây và in lúc mỗi tên trả địa chỉ mới.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh, plus fast.example.net
# with a TTL of 10 s and slow.example.net with a TTL of 60 s. The laptop looks
# both up; 2 s later both move to 198.51.100.20 on ns1.example.net. The laptop
# asks again every second and prints when each name first gives the new
# address. Needs no root:
#   unshare --user --map-root-user --net --mount bash change.sh
. ./office.sh
. ./dnsnet.sh
printf 'fast  10 A 198.51.100.10\nslow  60 A 198.51.100.10\n' >> /run/dns/web/example.net.zone
dns_up
addr() { ip netns exec laptop dig +short $1 ${2:-}; }
start=$(date +%s%N)
now() { local ds=$((($(date +%s%N) - start) / 100000000)); echo "$((ds / 10)).$((ds % 10)) s"; }
for n in fast slow; do printf '   %6s  %s  %s\n' "$(now)" $n.example.net $(addr $n.example.net); done
sleep 2
sed -i -E -e 's/^(fast|slow)( .*)198\.51\.100\.10$/\1\2198.51.100.20/' -e 's/2026111000/2026111001/' \
    /run/dns/web/example.net.zone
kill -HUP $(cat /run/dns/web/pid)             # named reloads the zone
until grep -q 'loaded serial 2026111001' /run/dns/web/log; do sleep 0.05; done
printf '   %6s  ns1.example.net answers %s for both\n' "$(now)" $(addr fast.example.net @198.51.100.10)
left="fast slow"
while [ -n "$left" ]; do
    sleep 1
    for n in $left; do
        a=$(addr $n.example.net)
        if [ "$a" = 198.51.100.20 ]; then
            printf '   %6s  %s  %s\n' "$(now)" $n.example.net $a
            left=$(echo $left | sed "s/$n//")
        fi
    done
done
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash change.sh
# ->     0.0 s  fast.example.net  198.51.100.10
# ->     0.1 s  slow.example.net  198.51.100.10
# ->     2.2 s  ns1.example.net answers 198.51.100.20 for both
# ->     9.6 s  fast.example.net  198.51.100.20
# ->    60.0 s  slow.example.net  198.51.100.20
```

</details>

Hình dưới là hai lab của mục này và mục 4 trên cùng một kiểu trục thời gian:

<p align="center">
  <img src="images/cache_timeline.svg" alt="Hai biểu đồ thời gian. Trên: đổi 198.51.100.10 thành .20 lúc 2.2 giây. Hàng ns1.example.net chuyển sang .20 từ 2.2 giây. Hàng fast, TTL 10 giây, ở laptop vẫn là .10 tới 9.6 giây rồi .20. Hàng slow, TTL 60 giây, vẫn là .10 từ cache tới 60.0 giây. Dưới: tạo new.example.net lúc 2.1 giây, sau khi laptop đã hỏi. Hàng ns1.example.net là NXDOMAIN tới 2.1 giây rồi NOERROR. Hàng laptop qua resolver là NXDOMAIN, cache âm TTL 20 giây, tới 20.6 giây rồi mới có dữ liệu">
</p>

Server đổi ở giây 2.2, nhưng laptop thấy địa chỉ mới của `fast` ở giây 9.6 và của `slow` ở giây 60.0. Cả hai mốc đều là lúc bản trong cache hết TTL, tính từ lúc laptop tra lần đầu. Thời điểm đổi trên server không ảnh hưởng gì tới các mốc đó.

Cái người ta gọi là "DNS propagation" thực chất là các cache hết hạn, mỗi cache một lúc, tùy thời điểm nó lấy bản ghi. Client lấy bản ghi ngay trước khi đổi phải chờ gần trọn TTL. Không có cách nào xóa cache của mọi resolver trên Internet.

> Muốn đổi địa chỉ mà client cũ chuyển nhanh, hạ TTL trước. Ví dụ bản ghi đang có TTL một giờ: hạ xuống 60 giây, chờ ít nhất một giờ để bản cũ với TTL một giờ rời mọi cache, rồi mới đổi địa chỉ. Sau khi đổi xong và kiểm tra ổn, nâng TTL lại.

Giữ server cũ chạy thêm ít nhất một TTL sau khi đổi. Client đang giữ địa chỉ cũ vẫn tới đó, và một số ứng dụng còn giữ địa chỉ lâu hơn TTL (mục 6).

## 4. Cache âm (negative caching)

Câu trả lời NXDOMAIN và NODATA cũng được cache, để resolver không hỏi lại server mỗi khi có người gõ sai tên. Câu trả lời âm không có bản ghi nào để mang TTL, nên server kèm SOA của zone trong phần authority. Thời gian cache là số nhỏ hơn giữa TTL của SOA và trường cuối của SOA (RFC 2308). Zone `example.net` của lab có trường cuối 300 giây, nên câu trả lời âm ở [message.md](../message/message.md) mục 6 mang SOA với TTL 300.

Lab dưới đây hạ trường cuối của SOA xuống 20 giây. Laptop hỏi `new.example.net`, tên chưa tồn tại. 2 giây sau, tên được thêm trên `ns1.example.net`. Laptop hỏi lại mỗi 3 giây và in trạng thái và TTL của SOA trong mỗi câu trả lời.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh, with the last field of
# the SOA of example.net, the TTL of negative answers, cut from 300 s to
# 20 s. The laptop asks for new.example.net, which does not exist yet. 2 s
# later the name is added on ns1.example.net. The laptop asks again every
# 3 s and prints the status and the TTL of the SOA in each answer. Needs no
# root:
#   unshare --user --map-root-user --net --mount bash negative.sh
. ./office.sh
. ./dnsnet.sh
sed -i 's/1209600 300$/1209600 20/' /run/dns/web/example.net.zone
dns_up
start=$(date +%s%N)
now() { local ds=$((($(date +%s%N) - start) / 100000000)); echo "$((ds / 10)).$((ds % 10)) s"; }
ask() {                                       # ask [@SERVER]: status, and the answer or the SOA TTL
    ip netns exec laptop dig new.example.net ${1:-} | expand | awk -v t="$(now)" -v who="${1:-}" '
        /status:/ { sub(/,.*/, "", $6); status = $6 }
        /^new\.example\.net\./ { data = $5 }
        /^example\.net\..*SOA/ { data = "SOA TTL " $2 }
        END { printf "   %6s  %-15s %-9s %s\n", t, who, status, data }'
}
ask
sleep 2
echo 'new   A     198.51.100.30' >> /run/dns/web/example.net.zone
sed -i 's/2026111000/2026111001/' /run/dns/web/example.net.zone
kill -HUP $(cat /run/dns/web/pid)
until grep -q 'loaded serial 2026111001' /run/dns/web/log; do sleep 0.05; done
ask @198.51.100.10
while ! ip netns exec laptop dig +short new.example.net | grep -q .; do ask; sleep 3; done
ask
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash negative.sh
# ->     0.0 s                  NXDOMAIN  SOA TTL 20
# ->     2.1 s  @198.51.100.10  NOERROR   198.51.100.30
# ->     2.2 s                  NXDOMAIN  SOA TTL 18
# ->     5.3 s                  NXDOMAIN  SOA TTL 14
# ->     8.3 s                  NXDOMAIN  SOA TTL 11
# ->    11.4 s                  NXDOMAIN  SOA TTL 8
# ->    14.4 s                  NXDOMAIN  SOA TTL 5
# ->    17.5 s                  NXDOMAIN  SOA TTL 2
# ->    20.6 s                  NOERROR   198.51.100.30
```

</details>

- **Server có tên từ giây 2.1**, nhưng laptop vẫn nhận NXDOMAIN tới giây 17.5. Mỗi câu trả lời âm mang SOA với TTL giảm dần: 20, 18, 14, 11, 8, 5, 2.
- **Laptop thấy tên ở giây 20.6**, khi câu trả lời âm hết hạn.
- **Lần hỏi trước khi tạo gây ra toàn bộ khoảng chờ.** Nếu không ai hỏi tên đó trước, resolver không có gì trong cache và tra thấy tên ngay.

Với SOA thật, trường cuối thường từ 300 giây tới vài giờ. BIND giới hạn cache âm ở 3 giờ (`max-ncache-ttl`). Chuyện hay gặp: tạo một tên mới, mở thử trước khi bản ghi kịp lên server, rồi phải chờ trọn TTL âm dù bản ghi đã có ngay sau đó. Hệ thống tự động tạo bản ghi rồi kiểm tra cũng nên hỏi thẳng server authoritative, đừng hỏi qua resolver dùng chung.

dnsmasq cũng cache câu trả lời âm, trừ khi chạy với `--no-negcache`. DNSSEC cho phép resolver suy ra NXDOMAIN cho cả một khoảng tên từ một câu trả lời âm có chữ ký (RFC 8198, [dnssec.md](../dnssec/dnssec.md)).

## 5. Khi server authoritative không trả lời

Cache che được sự cố của server authoritative trong đúng một TTL. Hết TTL, resolver phải hỏi lại, và nếu không server nào trả lời thì client nhận SERVFAIL sau 10 giây ([resolution.md](../resolution/resolution.md) mục 7.3). Serve-stale (RFC 8767) cho resolver trả bản đã hết hạn thay vì SERVFAIL, khi nó không làm mới được bản đó.

Lab dưới đây cho laptop hỏi resolver của ISP về `fast.example.net`, TTL 10 giây. Sau đó firewall của `ns1.example.net` bỏ mọi câu hỏi. 12 giây sau, khi bản trong cache đã hết hạn, laptop hỏi lại và chờ tới 15 giây. Lab chạy hai lần, mỗi lần với một resolver vừa khởi động: với mặc định của BIND, rồi với serve-stale.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh, plus fast.example.net
# with a TTL of 10 s. The laptop asks the ISP's resolver for it, then the
# firewall of ns1.example.net starts dropping every query. 12 s later, when
# the cached record has expired, the laptop asks again and waits up to 15 s.
# This runs twice, each time through a freshly started resolver: with BIND's
# defaults, then with serve-stale turned on. Needs no root:
#   unshare --user --map-root-user --net --mount bash stale.sh
. ./office.sh
. ./dnsnet.sh
echo 'fast  10 A 198.51.100.10' >> /run/dns/web/example.net.zone
dns_up
ask() {                                       # status, record, EDE and time of an answer from the ISP
    ip netns exec laptop dig @203.0.113.1 fast.example.net +tries=1 +timeout=15 | expand |
        sed -n -e 's/.*status: \([A-Z]*\).*/   status: \1/p' -e '/^fast/s/^/   /p' \
               -e 's/^; EDE: /   EDE: /p' -e 's/^;; Query time: /   time: /p'
}
for mode in default serve-stale; do
    echo "== $mode"
    if [ $mode = serve-stale ]; then
        sed -i 's/recursion yes;/& stale-cache-enable yes; stale-answer-enable yes; stale-answer-client-timeout 0;/' \
            /run/dns/isp/named.conf
    fi
    named_down isp
    named_up isp
    ip netns exec web iptables -F INPUT
    ask
    ip netns exec web iptables -A INPUT -p udp --dport 53 -j DROP
    ip netns exec web iptables -A INPUT -p tcp --dport 53 -j DROP
    sleep 12
    echo "   12 s later:"
    ask
done
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash stale.sh
# -> == default
# ->    status: NOERROR
# ->    fast.example.net.       10      IN      A       198.51.100.10
# ->    time: 103 msec
# ->    12 s later:
# ->    status: SERVFAIL
# ->    time: 10023 msec
# -> == serve-stale
# ->    status: NOERROR
# ->    fast.example.net.       10      IN      A       198.51.100.10
# ->    time: 102 msec
# ->    12 s later:
# ->    status: NOERROR
# ->    EDE: 3 (Stale Answer): (stale data prioritized over lookup)
# ->    fast.example.net.       30      IN      A       198.51.100.10
# ->    time: 20 msec
```

</details>

- **Mặc định, BIND 9.18 không giữ bản hết hạn** (`stale-cache-enable no`). Client nhận SERVFAIL sau 10023 ms.
- **Với serve-stale, client nhận bản cũ sau 20 ms**, đúng một RTT tới ISP, với TTL 30 giây (`stale-answer-ttl`). Câu trả lời mang mã lỗi mở rộng 3, Stale Answer, để client biết dữ liệu đã cũ ([message.md](../message/message.md) mục 6).
- **`stale-answer-client-timeout 0` cho trả bản cũ ngay**, rồi resolver tự làm mới ở nền. Không đặt option này thì resolver chỉ trả bản cũ khi việc làm mới thất bại, tức sau khi client đã chờ tới hạn chót. RFC 8767 khuyên chờ 1.8 giây rồi mới trả bản cũ.

Ngày 4 tháng 10 năm 2021, server authoritative của Facebook biến khỏi Internet sau một lỗi cấu hình BGP. Khi bản trong cache hết TTL, resolver khắp nơi trả SERVFAIL cho `facebook.com`. Ứng dụng và người dùng hỏi lại liên tục, và resolver `1.1.1.1` của Cloudflare nhận số câu hỏi gấp 30 lần bình thường ([Cloudflare](https://blog.cloudflare.com/october-2021-facebook-outage/)). Serve-stale không cứu được một sự cố dài như vậy, nhưng che được những sự cố ngắn hơn thời gian giữ bản cũ.

BIND còn có prefetch. Khi có người hỏi một bản ghi chỉ còn 2 giây trở xuống trong cache, BIND trả bản đó rồi lấy bản mới ở nền. Bản ghi được hỏi liên tục vì vậy không bao giờ hết hạn trong cache. Prefetch chỉ áp dụng cho bản ghi có TTL gốc từ 9 giây trở lên (`prefetch 2 9`).

## 6. Cache ở các tầng khác

Ngoài resolver và forwarder, ứng dụng trên máy client cũng có thể có cache riêng:

<div align="center">

| Tầng | Có cache không | Ghi chú |
|:---|:---|:---|
| glibc, `getaddrinfo()` | Không | Mỗi lần gọi là một lần hỏi server trong `/etc/resolv.conf` ([stub.md](../stub/stub.md)) |
| systemd-resolved | Có, theo TTL | Mặc định `Cache=yes`. Ubuntu cho `/etc/resolv.conf` trỏ tới nó ở `127.0.0.53` |
| dnsmasq | Có, theo TTL | Mặc định 150 tên (`--cache-size`). `--min-cache-ttl` kéo dài TTL ngắn, tối đa 1 giờ |
| OpenJDK | Có, 30 giây | Bỏ qua TTL thật. Đổi bằng `networkaddress.cache.ttl` |

</div>

Hai tầng cuối là chỗ TTL bị bỏ qua. `--min-cache-ttl` của dnsmasq giữ bản ghi lâu hơn chủ zone cho phép, và man page của dnsmasq cũng khuyên không dùng nếu không có lý do rõ ràng. OpenJDK giữ mọi tên tra được 30 giây, dù TTL là 5 hay 3600 giây ([InetAddressCachePolicy.java](https://github.com/openjdk/jdk/blob/jdk-21%2B35/src/java.base/share/classes/sun/net/InetAddressCachePolicy.java#L56)). Có security manager thì nó giữ mãi, cho tới khi ứng dụng khởi động lại.

> Client giữ một kết nối lâu, như HTTP keep-alive, WebSocket hay pool kết nối tới database, thì không tra DNS lại cho tới khi mở kết nối mới. Đổi địa chỉ server không làm kết nối cũ chuyển đi. Phải đóng kết nối, hoặc giữ server cũ chạy tới khi kết nối tự hết.

## 7. Sai lầm thường gặp

1. **Đổi bản ghi rồi chờ "lan truyền".** Client cũ thấy bản mới khi bản trong cache hết TTL. Muốn nhanh thì hạ TTL trước khi đổi ít nhất một TTL cũ (mục 3).
2. **Tắt server cũ ngay khi đổi địa chỉ.** Client còn giữ địa chỉ cũ thêm tối đa một TTL, và ứng dụng có cache riêng còn giữ lâu hơn (mục 3, mục 6).
3. **Hỏi một tên trước khi tạo nó.** Resolver cache NXDOMAIN theo SOA của zone, và tên mới không tra được cho tới khi hết thời gian đó (mục 4).
4. **Đặt TTL rất dài cho bản ghi có thể phải đổi gấp.** Khi cần đổi, client cũ giữ bản ghi tới hết TTL. Resolver BIND cũng chỉ giữ tối đa một tuần (mục 2).
5. **Đặt TTL rất ngắn để đổi cho nhanh.** Mỗi lần hết hạn là một lần tra mới qua mạng, và khi server authoritative hỏng, cache chỉ che được ngần ấy giây (mục 5).
6. **Kiểm tra thay đổi qua resolver dùng chung.** Câu trả lời có thể là bản trong cache. Hỏi thẳng server authoritative để xem dữ liệu hiện tại (mục 3).

## 8. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Xem TTL còn lại trong cache | `dig www.example.net`, cột thứ hai |
| Xem TTL gốc | `dig @ns1.example.net www.example.net` |
| Xem TTL của câu trả lời âm | TTL của SOA ở phần authority |
| Xóa một tên khỏi cache BIND | `rndc flushname www.example.net` |
| Xóa cache của dnsmasq | Gửi `SIGHUP` cho dnsmasq |
| Xóa cache của systemd-resolved | `resolvectl flush-caches` |
| Bật serve-stale trên BIND | `stale-cache-enable yes; stale-answer-enable yes;` |

</div>

<div align="center">

| Con số | Giá trị |
|:---|:---|
| Trần TTL của BIND 9.18, `max-cache-ttl` | 604800 giây, 1 tuần |
| Trần cache âm của BIND 9.18, `max-ncache-ttl` | 10800 giây, 3 giờ |
| TTL của câu trả lời âm | min(TTL của SOA, trường cuối của SOA) |
| TTL của bản cũ khi serve-stale | 30 giây |
| Cache của OpenJDK khi không cấu hình | 30 giây |

</div>

- Thời gian để một thay đổi tới client tối đa là TTL của bản ghi cũ.
- Một tên được hỏi trước khi tạo bị NXDOMAIN thêm tối đa TTL âm.
- Cache che sự cố server authoritative trong một TTL, serve-stale che thêm.

## 9. Nguồn tham khảo

- M. Andrews, RFC 2308, *Negative Caching of DNS Queries (DNS NCACHE)*, 1998. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2308)
- R. Elz, R. Bush, RFC 2181, *Clarifications to the DNS Specification*, 1997, mục 8 về TTL. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2181)
- D. Lawrence, W. Kumari, P. Sood, RFC 8767, *Serving Stale Data to Improve DNS Resiliency*, 2020. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8767)
- K. Fujiwara, A. Kato, W. Kumari, RFC 8198, *Aggressive Use of DNSSEC-Validated Cache*, 2017. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8198)
- ISC, *BIND 9.18 Administrator Reference Manual*: [`max-cache-ttl`](https://bind9.readthedocs.io/en/v9.18.39/reference.html#namedconf-statement-max-cache-ttl), [`max-ncache-ttl`](https://bind9.readthedocs.io/en/v9.18.39/reference.html#namedconf-statement-max-ncache-ttl), [`stale-cache-enable`](https://bind9.readthedocs.io/en/v9.18.39/reference.html#namedconf-statement-stale-cache-enable), [`stale-answer-client-timeout`](https://bind9.readthedocs.io/en/v9.18.39/reference.html#namedconf-statement-stale-answer-client-timeout), [`prefetch`](https://bind9.readthedocs.io/en/v9.18.39/reference.html#namedconf-statement-prefetch).
- C. Martinho, T. Strickx, *Understanding how Facebook disappeared from the Internet*, Cloudflare, 2021. [blog.cloudflare.com](https://blog.cloudflare.com/october-2021-facebook-outage/)
- Man page [dnsmasq(8)](https://thekelleys.org.uk/dnsmasq/docs/dnsmasq-man.html), [resolved.conf(5)](https://www.freedesktop.org/software/systemd/man/latest/resolved.conf.html).
