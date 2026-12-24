# DNS (Domain Name System)

> Đọc sau [udp.md](../../transport/udp/udp.md), vì phần lớn câu hỏi DNS đi trên UDP. Note này nói về cả hệ thống: tên miền, zone, bản ghi, các vai trò, và một lần tra cứu đi từ laptop qua ba server. Sáu note con đi sâu vào từng phần:
>
> 1. [message.md](message/message.md): cấu trúc một thông điệp DNS, các cờ trong header, cách nén tên, EDNS(0), và lúc DNS chuyển sang TCP.
> 2. [resolution.md](resolution/resolution.md): resolver đi từ root xuống: referral, glue, CNAME, QNAME minimisation, và khi một server không trả lời.
> 3. [cache.md](cache/cache.md): TTL, cache âm (negative caching), và sau bao lâu client thấy một bản ghi vừa đổi.
> 4. [stub.md](stub/stub.md): phía client trên Linux: `getaddrinfo()`, `/etc/hosts`, `/etc/resolv.conf`, search list và timeout.
> 5. [dnssec.md](dnssec/dnssec.md): chữ ký trên bản ghi, chuỗi tin cậy từ root, và resolver kiểm chữ ký.
> 6. [spoofing.md](spoofing/spoofing.md): giả mạo câu trả lời, ID và port ngẫu nhiên, tấn công Kaminsky.
>
> Điều đáng ngạc nhiên nhất: không server nào trên đường đi biết trọn câu trả lời. Root chỉ biết ai giữ `net`, server của `net` chỉ biết ai giữ `example.net`. Resolver của ISP phải hỏi lần lượt cả ba, và với BIND 9.18 thì root không hề thấy cái tên `www.example.net` (mục 5).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, BIND 9.18.39, dnsmasq 2.91 và Wireshark 3.6. Các lab chạy trong network namespace và không cần root. Lệnh `tc` trong lab tự nạp module `sch_netem` nếu kernel chưa nạp.

## 1. Ý chính cần nắm

> DNS là một cơ sở dữ liệu phân tán. Cây tên miền được chia thành nhiều zone, mỗi zone do server authoritative của nó giữ. Zone cha chỉ giữ bản ghi NS trỏ tới server của zone con. Resolver đi từ root xuống theo các bản ghi NS đó, rồi cache mọi thứ học được, nên phần lớn câu hỏi được trả lời ngay từ cache.

- **Là gì**: hệ thống đổi một tên như `www.example.net` thành dữ liệu gắn với tên đó, thường là địa chỉ IP. Giao thức và định dạng dữ liệu nằm trong RFC 1034 và RFC 1035, từ năm 1987.
- **Để làm gì**: cho người và chương trình dùng tên ổn định thay cho địa chỉ IP hay đổi. Mail server của một domain, chính sách chống giả mạo email hay server của một dịch vụ cũng được tra qua DNS.
- **Vì sao không dùng một file hosts chung**: trước DNS, cả mạng dùng chung file `HOSTS.TXT` do Network Information Center (NIC) giữ, mọi máy tải về bằng FTP. Mọi thay đổi phải chờ NIC sửa file, và file lớn dần theo số máy. DNS chia việc quản lý theo cây: bên nào giữ zone nào thì tự sửa zone đó.

## 2. Tên miền và zone

Tên miền là một dãy nhãn (label) ngăn bởi dấu chấm, đọc từ trái sang phải là đi từ lá lên gốc. `www.example.net.` có ba nhãn `www`, `example`, `net`, còn dấu chấm cuối là gốc của cây, gọi là root. Mỗi nhãn dài tối đa 63 byte, cả tên tối đa 255 byte khi mã hóa trong thông điệp ([message.md](message/message.md)). So sánh tên không phân biệt chữ hoa chữ thường.

Tên có dấu chấm cuối là tên đầy đủ (FQDN, fully qualified domain name). Tên không có dấu chấm cuối có thể bị ghép thêm hậu tố: stub resolver ghép các domain trong search list ([stub.md](stub/stub.md)), còn file zone ghép tên của zone.

Cây tên được chia thành các zone. Một zone là một nhánh của cây do một bên quản lý, trừ những nhánh con đã được ủy quyền (delegate) cho bên khác. Mỗi zone do một hay nhiều server authoritative giữ. Hình dưới là cây tên trong lab của note và các zone trên đường tới `www.example.net`:

<p align="center">
  <img src="images/dns_tree.svg" alt="Cây tên miền. Gốc là dấu chấm, trong zone . của a.root-servers.net 192.0.2.10. Dưới gốc là net, nằm trong zone net của a.gtld-servers.net 192.0.2.20, cạnh đó là com và org vẽ mờ vì không có trong lab. Dưới net là example, trong zone example.net của ns1.example.net 198.51.100.10, cùng bốn lá ns1, www, mail và api. Hai cạnh từ dấu chấm xuống net và từ net xuống example tô màu cam, ghi NS, là hai lần ủy quyền">
</p>

Ủy quyền nằm ở zone cha. Zone `net` không có địa chỉ của `www.example.net`. Về `example.net`, nó chỉ có hai bản ghi:

<div align="center">

| Tên | Loại | Dữ liệu | Nghĩa |
|:---|:---|:---|:---|
| `example.net.` | NS | `ns1.example.net.` | Zone `example.net` do server tên `ns1.example.net` giữ |
| `ns1.example.net.` | A | `198.51.100.10` | Địa chỉ của server đó |

</div>

Bản ghi thứ hai gọi là glue. `ns1.example.net` nằm ngay trong zone con, nên không có glue thì muốn hỏi `example.net` phải biết địa chỉ của `ns1.example.net`, mà muốn biết địa chỉ đó lại phải hỏi `example.net` ([resolution.md](resolution/resolution.md)).

Lab còn hai zone nhỏ, `root-servers.net` và `gtld-servers.net`, chỉ chứa địa chỉ của server root và server của `net`, giống trên Internet.

Zone root trên Internet do 13 tên server giữ, từ `a.root-servers.net` tới `m.root-servers.net`, của 12 tổ chức. Mỗi tên có địa chỉ anycast, phía sau là nhiều máy ở nhiều nước. Lab của note dựng root riêng, nên chỉ có `a.root-servers.net` với địa chỉ `192.0.2.10`.

## 3. Bản ghi (resource record)

Mọi dữ liệu trong DNS là bản ghi (resource record, RR). Mỗi bản ghi có năm trường: tên chủ (owner name), TTL, class, loại (type) và dữ liệu (RDATA). Dòng `www.example.net. 3600 IN A 198.51.100.10` trong output của dig ở mục 4 đọc theo đúng thứ tự đó. TTL là số giây được phép cache bản ghi ([cache.md](cache/cache.md)). Class gần như luôn là `IN` (Internet).

Các bản ghi cùng tên, cùng class và cùng loại tạo thành một RRset. DNS luôn trả về và cache cả RRset, không trả từng bản ghi lẻ. Mọi bản ghi trong một RRset phải có cùng TTL (RFC 2181).

Zone `example.net` trong lab có các loại bản ghi hay gặp nhất:

<div align="center">

| Tên | Loại | Dữ liệu | Nghĩa |
|:---|:---|:---|:---|
| `example.net.` | SOA | `ns1 hostmaster 2026111000 7200 3600 1209600 300` | Thông tin quản lý zone, mỗi zone đúng một bản ghi |
| `example.net.` | NS | `ns1.example.net.` | Server authoritative của zone |
| `example.net.` | MX | `10 mail.example.net.` | Server nhận thư cho `@example.net`, số nhỏ được ưu tiên |
| `example.net.` | TXT | `"v=spf1 mx -all"` | Chuỗi tự do. Đây là SPF: chỉ server trong MX được gửi thư thay domain |
| `ns1.example.net.` | A | `198.51.100.10` | Địa chỉ IPv4 |
| `www.example.net.` | A | `198.51.100.10` | Địa chỉ IPv4 |
| `www.example.net.` | AAAA | `2001:db8::10` | Địa chỉ IPv6 |
| `mail.example.net.` | A | `198.51.100.25` | Địa chỉ IPv4 |
| `api.example.net.` | CNAME | `www.example.net.` | Bí danh: resolver đi tiếp theo tên đích |

</div>

Ba trường đầu của SOA là server chính, hộp thư người quản lý (`hostmaster.example.net`) và số serial. Trường cuối, 300 giây, là thời gian cache câu trả lời "không có" ([cache.md](cache/cache.md)). Ba trường còn lại dùng cho server phụ (secondary) chép zone từ server chính qua zone transfer. Zone transfer sẽ viết ở `network/application/dns/transfer/`.

Tên có CNAME thì không được có bản ghi nào khác (RFC 1034 mục 3.6.2). Vì vậy đỉnh zone như `example.net.`, nơi bắt buộc có SOA và NS, không đặt CNAME được.

Ba loại không có trong lab nhưng hay gặp:

- **PTR** đổi địa chỉ IP về tên. Bản ghi nằm trong cây `in-addr.arpa`: `dig -x 198.51.100.10` hỏi PTR của `10.100.51.198.in-addr.arpa`.
- **SRV** cho server và port của một dịch vụ, ví dụ `_ldap._tcp.example.net`.
- **CAA** nói CA nào được cấp chứng chỉ cho domain ([certificate.md](../tls/certificate/certificate.md) nói về chứng chỉ).

## 4. Vai trò của các server

Một lần tra cứu đi qua bốn vai trò. Hình dưới là bốn vai trò đó trên mạng lab của note:

<p align="center">
  <img src="images/dns_roles.svg" alt="Sơ đồ mạng lab. Laptop là stub resolver chạy dig và glibc, nối với router văn phòng là forwarder có cache chạy dnsmasq, RTT 0 ms, câu hỏi có RD=1. Router nối với ISP là recursive resolver có cache chạy BIND, RTT 20 ms, RD=1. ISP nối với ba authoritative server với RD=0: a.root-servers.net 192.0.2.10 giữ zone dấu chấm, RTT 30 ms; a.gtld-servers.net 192.0.2.20 giữ zone net, RTT 30 ms; ns1.example.net 198.51.100.10 giữ zone example.net, RTT 20 ms">
</p>

- **Stub resolver** nằm trong thư viện trên client, ở Linux là code của glibc mà `getaddrinfo()` gọi tới. Nó không tự đi tìm. Nó gửi câu hỏi có cờ RD (recursion desired) tới server ghi trong `/etc/resolv.conf`, rồi chờ câu trả lời cuối cùng ([stub.md](stub/stub.md)).
- **Forwarder** chuyển câu hỏi cho một resolver khác và cache câu trả lời. Router gia đình, router văn phòng và systemd-resolved trên Ubuntu (địa chỉ `127.0.0.53`) đều làm vai trò này.
- **Recursive resolver** làm phần việc thật: hỏi từ root xuống theo từng referral cho tới khi có câu trả lời ([resolution.md](resolution/resolution.md)). Nó cache mọi bản ghi học được ([cache.md](cache/cache.md)). Resolver của ISP, hay resolver công cộng như `8.8.8.8` và `1.1.1.1`, làm vai trò này.
- **Authoritative server** giữ dữ liệu gốc của một hay nhiều zone. Nó chỉ trả lời về zone của mình và không hỏi ai khác.

Lab dưới đây cho laptop hỏi thẳng từng loại server bằng `dig @server`, rồi in trạng thái, cờ và các phần (section) của mỗi câu trả lời. Mạng lab là mạng văn phòng của [ip.md](../../network/ip/ip.md) mục 2.1, thêm một data center phía sau ISP chứa root server và server của `net`. BIND chạy ba server authoritative và resolver của ISP, dnsmasq chạy forwarder trên router. BIND lấy từ gói của Ubuntu, giải nén vào thư mục lab mà không cài, nên không có service nào chạy trên máy thật.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of the labs in this note: an office LAN behind a router that
# does NAT, the ISP's router, and a web server.
#   laptop 192.168.1.10 -- switch -- 192.168.1.1 router 203.0.113.2
#     -- 203.0.113.1 isp 198.51.100.1 -- 198.51.100.10 web
# The lab scripts start with ". ./office.sh" and run without root, e.g.
#   unshare --user --map-root-user --net --mount bash path.sh
set -eu
mount -t tmpfs tmpfs /run                     # private /run/netns for this lab
quiet() {                                     # a namespace whose interfaces send nothing by themselves
    ip netns add $1
    ip netns exec $1 sysctl -qw net.ipv6.conf.all.disable_ipv6=1 net.ipv6.conf.default.disable_ipv6=1
    ip -n $1 link set lo up
}
quiet sw
ip -n sw link add br0 type bridge
ip -n sw link set br0 up
for h in router:01:192.168.1.1 laptop:10:192.168.1.10; do
    IFS=: read n mac ip <<< $h
    quiet $n
    ip link add p$n netns sw type veth peer name eth0 netns $n
    ip -n sw link set p$n master br0 up
    ip -n $n link set eth0 address 02:00:00:00:00:$mac up
    ip -n $n addr add $ip/24 dev eth0
done
quiet isp
quiet web
ip link add eth1 netns router type veth peer name eth0 netns isp
ip link add eth1 netns isp type veth peer name eth0 netns web
ip -n router addr add 203.0.113.2/24 dev eth1;  ip -n router link set eth1 address 02:00:00:00:01:02 up
ip -n isp addr add 203.0.113.1/24 dev eth0;     ip -n isp link set eth0 address 02:00:00:00:01:01 up
ip -n isp addr add 198.51.100.1/24 dev eth1;    ip -n isp link set eth1 address 02:00:00:00:02:01 up
ip -n web addr add 198.51.100.10/24 dev eth0;   ip -n web link set eth0 address 02:00:00:00:02:10 up
ip -n laptop route add default via 192.168.1.1
ip -n router route add default via 203.0.113.1
ip -n web route add default via 198.51.100.1
for n in router isp; do ip netns exec $n sysctl -qw net.ipv4.ip_forward=1; done
for n in laptop web; do ip netns exec $n sysctl -qw net.ipv4.ip_forward=0; done
ip netns exec router iptables -t nat -A POSTROUTING -o eth1 -j MASQUERADE
while bridge -n sw link show | grep -q 'state disabled'; do sleep 0.1; done
sleep 1                                       # veth links reach the stack up to 1 s late
```

```bash
#!/bin/bash
# The DNS of the labs, added to the network of office.sh:
#   root 192.0.2.10 (a.root-servers.net) and tld 192.0.2.20 (a.gtld-servers.net,
#     server of the net zone) sit in a data center behind the ISP, 192.0.2.1
#   web 198.51.100.10 is also ns1.example.net, server of the example.net zone
#   isp 203.0.113.1 runs the ISP's recursive resolver
#   router 192.168.1.1 runs dnsmasq, which forwards to the ISP, caches, and
#     logs every query it gets
#   laptop: /etc/resolv.conf says "nameserver 192.168.1.1", and
#     /etc/nsswitch.conf "hosts: files dns"
# Round trip times from the ISP: 20 ms to the router and to web, 30 ms to the
# data center. The delay sits on the far side of each link, so a capture at
# the ISP sees a whole round trip between a query and its answer.
# named and the dnssec-* tools come from Ubuntu's bind9 and bind9-utils
# packages, unpacked into ./bind without installing them:
#   apt download bind9 bind9-utils && for d in bind9*.deb; do dpkg -x $d bind; done
# Labs start with ". ./office.sh; . ./dnsnet.sh", may change the files under
# /run/dns, then call dns_up. The servers stop when the lab script exits.
export PATH=$PWD/bind/usr/sbin:$PWD/bind/usr/bin:$PATH
trap 'kill $(jobs -p) 2> /dev/null' EXIT
quiet dc
ip -n dc link add br0 type bridge
ip -n dc link set br0 up
ip link add pisp netns dc type veth peer name eth2 netns isp
ip -n dc link set pisp master br0 up
ip -n isp addr add 192.0.2.1/24 dev eth2
ip -n isp link set eth2 address 02:00:00:00:03:01 up
for h in root:10 tld:20; do
    IFS=: read n last <<< $h
    quiet $n
    ip link add p$n netns dc type veth peer name eth0 netns $n
    ip -n dc link set p$n master br0 up
    ip -n $n addr add 192.0.2.$last/24 dev eth0
    ip -n $n link set eth0 address 02:00:00:00:03:$last up
    ip -n $n route add default via 192.0.2.1
done
while bridge -n dc link show | grep -q 'state disabled'; do sleep 0.1; done
for link in router:eth1:20 web:eth0:20 root:eth0:30 tld:eth0:30; do
    IFS=: read n dev ms <<< $link
    ip netns exec $n tc qdisc add dev $dev root netem delay ${ms}ms
done

mkdir -p /run/dns/root /run/dns/tld /run/dns/web /run/dns/isp /run/systemd/resolve
echo "nameserver 192.168.1.1" > /run/systemd/resolve/stub-resolv.conf   # where /etc/resolv.conf points
echo 'hosts: files dns' > /run/dns/nsswitch.conf                      # the lab's own name sources
printf '127.0.0.1 localhost\n' > /run/dns/hosts
mount --bind /run/dns/nsswitch.conf /etc/nsswitch.conf
mount --bind /run/dns/hosts /etc/hosts
cat > /run/dns/root/root.zone <<'EOF'
$TTL 86400
.                   SOA  a.root-servers.net. nstld.verisign-grs.com. 2026111000 1800 900 604800 86400
.                   NS   a.root-servers.net.
a.root-servers.net. A    192.0.2.10
net.         172800 NS   a.gtld-servers.net.
a.gtld-servers.net. 172800 A 192.0.2.20
EOF
cat > /run/dns/root/root-servers.net.zone <<'EOF'
$TTL 3600000
@     SOA  a.root-servers.net. nstld.verisign-grs.com. 2026111000 14400 7200 1209600 3600000
@     NS   a
a     A    192.0.2.10
EOF
cat > /run/dns/tld/net.zone <<'EOF'
$TTL 172800
net.                SOA  a.gtld-servers.net. nstld.verisign-grs.com. 2026111000 1800 900 604800 86400
net.                NS   a.gtld-servers.net.
gtld-servers.net.   NS   a.gtld-servers.net.
a.gtld-servers.net. A    192.0.2.20
root-servers.net.   NS   a.root-servers.net.
a.root-servers.net. A    192.0.2.10
example.net.        NS   ns1.example.net.
ns1.example.net.    A    198.51.100.10
EOF
cat > /run/dns/tld/gtld-servers.net.zone <<'EOF'
$TTL 172800
@     SOA  a.gtld-servers.net. nstld.verisign-grs.com. 2026111000 1800 900 604800 86400
@     NS   a
a     A    192.0.2.20
EOF
cat > /run/dns/web/example.net.zone <<'EOF'
$TTL 3600
@     SOA   ns1 hostmaster 2026111000 7200 3600 1209600 300
@     NS    ns1
@     MX    10 mail
@     TXT   "v=spf1 mx -all"
ns1   A     198.51.100.10
www   A     198.51.100.10
www   AAAA  2001:db8::10
mail  A     198.51.100.25
api   CNAME www
EOF
printf '.  3600000 NS a.root-servers.net.\na.root-servers.net. 3600000 A 192.0.2.10\n' > /run/dns/isp/root.hints

named_conf() {                                # named_conf HOST ADDRESS ZONES OPTIONS
    cat > /run/dns/$1/named.conf <<EOF
options {
    directory "/run/dns/$1"; pid-file none; session-keyfile none;
    listen-on { $2; }; listen-on-v6 { none; };
    dnssec-validation no; $4
};
$3
EOF
}
named_conf root 192.0.2.10 'zone "." { type primary; file "root.zone"; };
zone "root-servers.net" { type primary; file "root-servers.net.zone"; };' 'recursion no;'
named_conf tld 192.0.2.20 'zone "net" { type primary; file "net.zone"; };
zone "gtld-servers.net" { type primary; file "gtld-servers.net.zone"; };' 'recursion no;'
named_conf web 198.51.100.10 'zone "example.net" { type primary; file "example.net.zone"; };' 'recursion no;'
named_conf isp 203.0.113.1 'zone "." { type hint; file "root.hints"; };' 'recursion yes; allow-recursion { any; };'

named_up() {                                  # named_up HOST: start BIND on that host
    ip netns exec $1 named -4 -g -c /run/dns/$1/named.conf > /run/dns/$1/log 2>&1 &
    echo $! > /run/dns/$1/pid
    until grep -q running /run/dns/$1/log; do sleep 0.05; done
}
named_down() {                                # named_down HOST: stop it and wait until it is gone
    kill $(cat /run/dns/$1/pid)
    wait $(cat /run/dns/$1/pid) || true
}
dns_up() {                                    # every server, dnsmasq, and full ARP caches
    for n in root tld web isp; do named_up $n; done
    ip netns exec router dnsmasq -d -C /dev/null -u root -g root --no-resolv --no-hosts --bind-interfaces \
        --listen-address=192.168.1.1 --server=203.0.113.1 --log-queries > /run/dns/dnsmasq.log 2>&1 &
    echo $! > /run/dns/dnsmasq.pid
    until grep -q started /run/dns/dnsmasq.log; do sleep 0.05; done
    ip netns exec laptop ping -c 1 -q 192.168.1.1 > /dev/null
    ip netns exec router ping -c 1 -q 203.0.113.1 > /dev/null
    for a in 192.0.2.10 192.0.2.20 198.51.100.10; do ip netns exec isp ping -c 1 -q $a > /dev/null; done
}
```

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh. The laptop asks four
# servers directly with dig @server, and prints the status, the flags and the
# sections of each answer. Needs no root:
#   unshare --user --map-root-user --net --mount bash roles.sh
. ./office.sh
. ./dnsnet.sh
dns_up
ask() {                                       # ask SERVER NAME
    echo "== dig @$1 $2"
    ip netns exec laptop dig @$1 $2 | expand | sed -n -e 's/.*status: \([A-Z]*\).*/   status: \1/p' \
        -e 's/^;; flags: \([^;]*\);.*/   flags:  \1/p' \
        -e 's/^;; \(ANSWER\|AUTHORITY\|ADDITIONAL\) SECTION:/   \1:/p' -e '/^[a-z]/s/^/      /p'
}
ask 198.51.100.10 www.example.net             # ns1.example.net
ask 198.51.100.10 www.example.com
ask 192.0.2.10 www.example.net                # a.root-servers.net
ask 203.0.113.1 www.example.net               # the ISP's resolver
```

</details>

<details>
<summary>Output</summary>

```bash
apt download bind9 bind9-utils && for d in bind9*.deb; do dpkg -x $d bind; done
unshare --user --map-root-user --net --mount bash roles.sh
# -> == dig @198.51.100.10 www.example.net
# ->    status: NOERROR
# ->    flags:  qr aa rd
# ->    ANSWER:
# ->       www.example.net.        3600    IN      A       198.51.100.10
# -> == dig @198.51.100.10 www.example.com
# ->    status: REFUSED
# ->    flags:  qr rd
# -> == dig @192.0.2.10 www.example.net
# ->    status: NOERROR
# ->    flags:  qr rd
# ->    AUTHORITY:
# ->       net.                    172800  IN      NS      a.gtld-servers.net.
# ->    ADDITIONAL:
# ->       a.gtld-servers.net.     172800  IN      A       192.0.2.20
# -> == dig @203.0.113.1 www.example.net
# ->    status: NOERROR
# ->    flags:  qr rd ra
# ->    ANSWER:
# ->       www.example.net.        3600    IN      A       198.51.100.10
```

</details>

Bốn câu trả lời là bốn kiểu khác nhau:

<div align="center">

| Server được hỏi | Trạng thái | Cờ | Nội dung |
|:---|:---|:---|:---|
| `ns1.example.net`, tên trong zone của nó | NOERROR | `aa` | Bản ghi A ở phần answer |
| `ns1.example.net`, tên ngoài zone | REFUSED | không có `aa` | Trống |
| Root, tên `www.example.net` | NOERROR | không có `aa` | Referral: NS của `net` ở phần authority, glue ở phần additional |
| Resolver của ISP | NOERROR | `ra` | Bản ghi A ở phần answer |

</div>

- **Cờ `aa` (authoritative answer) chỉ có khi dữ liệu lấy từ zone của chính server.** Resolver của ISP trả đúng bản ghi đó nhưng không có `aa`, vì nó chỉ chép lại câu trả lời của `ns1.example.net`. Cờ `rd` trong cả bốn câu trả lời là cờ dig đặt trong câu hỏi, server chép lại.
- **Referral là câu trả lời NOERROR có phần answer trống.** Root không biết địa chỉ của `www.example.net`. Nó chỉ nói zone `net` do ai giữ, kèm glue để hỏi tiếp được ngay.
- **Server authoritative không tra hộ.** Nó trả REFUSED cho tên ngoài zone, và không có cờ `ra` (recursion available). Một server trả lời đệ quy cho mọi người là open resolver, bị lợi dụng để khuếch đại tấn công DDoS (RFC 5358).

## 5. Một lần tra cứu

Lab dưới đây cho laptop tra `www.example.net` hai lần, rồi tra `mail.example.net`, mỗi lần cách nhau một giây. Laptop gọi `dig` không có `@server`, nên câu hỏi đi tới server trong `/etc/resolv.conf`, là dnsmasq trên router. Capture ở mọi interface của ISP cho thấy resolver đã hỏi những ai. Lab dùng `office.sh` và `dnsnet.sh` ở mục 4.

<details>
<summary>Code</summary>

```cpp
// Capture every frame of one interface, both directions, into a pcap file
// that Wireshark opens. The interface is given as namespace:interface, or
// namespace:any for every interface of the namespace. Each frame keeps the
// time the kernel saw it on the interface, in nanoseconds: for an outgoing
// frame, the moment it was handed to the driver.
//   g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
//   ./capture isp:any 3000 isp.pcap
#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <poll.h>
#include <sched.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

int main(int argc, char** argv) {
    if (argc != 4) return 1;
    std::string where = argv[1];
    auto colon = where.find(':');
    int home = open("/proc/self/ns/net", O_RDONLY);
    int there = open(("/run/netns/" + where.substr(0, colon)).c_str(), O_RDONLY);
    setns(there, CLONE_NEWNET);                   // the socket stays in this namespace
    int fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_TIMESTAMPNS, &one, sizeof one);   // kernel time of each frame
    sockaddr_ll sll{};
    sll.sll_family = AF_PACKET;
    sll.sll_protocol = htons(ETH_P_ALL);
    std::string dev = where.substr(colon + 1);
    sll.sll_ifindex = dev == "any" ? 0 : if_nametoindex(dev.c_str());   // 0: every interface
    bind(fd, reinterpret_cast<sockaddr*>(&sll), sizeof sll);
    setns(home, CLONE_NEWNET);

    FILE* out = fopen(argv[3], "wb");
    const uint32_t file_header[] = {0xa1b23c4d, 0x00040002, 0, 0, 65535, 1};   // pcap 2.4 in ns, Ethernet
    fwrite(file_header, sizeof file_header, 1, out);
    auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(atoi(argv[2]));
    static unsigned char frame[65536];
    for (;;) {
        auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now());
        pollfd p{fd, POLLIN, 0};
        if (left.count() <= 0 || poll(&p, 1, static_cast<int>(left.count())) <= 0) break;
        char control[64];
        iovec iov{frame, sizeof frame};
        msghdr msg{};
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = control;
        msg.msg_controllen = sizeof control;
        ssize_t n = recvmsg(fd, &msg, 0);
        if (n < 14) continue;
        timespec ts{};
        for (cmsghdr* c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c))
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_TIMESTAMPNS) memcpy(&ts, CMSG_DATA(c), sizeof ts);
        const uint32_t record[] = {static_cast<uint32_t>(ts.tv_sec), static_cast<uint32_t>(ts.tv_nsec),
                                   static_cast<uint32_t>(n), static_cast<uint32_t>(n)};
        fwrite(record, sizeof record, 1, out);
        fwrite(frame, n, 1, out);
    }
    fclose(out);
}
```

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh. The laptop looks up
# www.example.net twice, then mail.example.net, one second apart, with dig
# and the nameserver of /etc/resolv.conf. Frames on every interface of the
# ISP are saved in lookup.pcap. Needs no root:
#   unshare --user --map-root-user --net --mount bash lookup.sh
. ./office.sh
. ./dnsnet.sh
dns_up
./capture isp:any 3000 lookup.pcap & capture=$!
sleep 0.2
for name in www.example.net www.example.net mail.example.net; do
    echo "== dig $name"
    ip netns exec laptop dig $name | expand | grep -E "^$name|Query time" | sed 's/^/   /'
    sleep 1
done
wait $capture
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra capture.cpp -o capture
unshare --user --map-root-user --net --mount bash lookup.sh
# -> == dig www.example.net
# ->    www.example.net.        3600    IN      A       198.51.100.10
# ->    ;; Query time: 103 msec
# -> == dig www.example.net
# ->    www.example.net.        3599    IN      A       198.51.100.10
# ->    ;; Query time: 0 msec
# -> == dig mail.example.net
# ->    mail.example.net.       3600    IN      A       198.51.100.25
# ->    ;; Query time: 42 msec
```

</details>

Hình dưới là capture ở ISP, lọc các frame DNS:

<p align="center">
  <img src="images/dns_lookup.svg" alt="Cửa sổ Wireshark mở lookup.pcap với filter dns. Frame 1: 203.0.113.2 hỏi 203.0.113.1 A www.example.net. Frame 2 và 3 sau 0.5 ms: 192.0.2.1 hỏi 192.0.2.10 NS net và NS của root. Frame 4 và 5 sau 30.8 ms: root trả lời, NS net là a.gtld-servers.net 192.0.2.20. Frame 6: hỏi 192.0.2.20 NS example.net, frame 7 sau 61.3 ms trả lời ns1.example.net 198.51.100.10. Frame 8: 198.51.100.1 hỏi 198.51.100.10 A www.example.net, frame 10 sau 82.0 ms trả lời 198.51.100.10. Frame 11 sau 82.2 ms: ISP trả lời router. Frame 12 tới 15 ở giây 2.16: lần tra mail.example.net chỉ hỏi 198.51.100.10">
</p>

Ghép các frame với từng bước của resolver:

<div align="center">

| Frame | Thời điểm (ms) | Ai hỏi ai | Câu hỏi | Câu trả lời |
|:---|---:|:---|:---|:---|
| 1 | 0 | dnsmasq hỏi resolver | A `www.example.net` | |
| 2 và 4 | 0.5 và 30.8 | Resolver hỏi root | NS `net` | Referral: `net` do `a.gtld-servers.net` giữ, glue `192.0.2.20` |
| 3 và 5 | 0.5 và 30.8 | Resolver hỏi root | NS `.` | Danh sách root server |
| 6 và 7 | 31.1 và 61.3 | Resolver hỏi server của `net` | NS `example.net` | Referral: `example.net` do `ns1.example.net` giữ, glue `198.51.100.10` |
| 8 và 10 | 61.5 và 82.0 | Resolver hỏi `ns1.example.net` | A `www.example.net` | `198.51.100.10`, cờ `aa` |
| 11 | 82.2 | Resolver trả lời dnsmasq | | `198.51.100.10` |

</div>

Năm điều rút ra:

- **Mỗi tầng tốn một RTT.** Resolver chờ 30, 30 rồi 20 ms cho ba server, tổng 82 ms. Cộng 20 ms giữa router và ISP ra 103 ms mà dig đo.
- **Resolver chỉ hỏi phần tên cần cho bước đó.** Nó hỏi root `NS net` thay vì `A www.example.net`, và hỏi server của `net` `NS example.net`. Đây là QNAME minimisation (RFC 9156), mặc định bật ở BIND 9.18: root và server của TLD không biết người dùng tra tên gì ([resolution.md](resolution/resolution.md)).
- **Frame 3 là câu hỏi mồi (priming query).** Resolver khởi động với một danh sách root server cài sẵn, gọi là root hints. Lần đầu dùng root, nó hỏi chính root danh sách hiện tại, vì file cài sẵn có thể đã cũ (RFC 8109). Câu hỏi này chạy song song nên không làm chậm lần tra cứu.
- **Lần tra cứu thứ hai không ra khỏi văn phòng.** dnsmasq trả lời từ cache trong 0 ms, với TTL 3599 thay vì 3600: cache trả về thời gian còn lại của bản ghi ([cache.md](cache/cache.md)).
- **`mail.example.net` chỉ cần một tầng.** Resolver đã cache NS của `example.net` từ lần đầu, nên hỏi thẳng `ns1.example.net` (frame 13 và 14). dig đo 42 ms, gồm 20 ms tới ISP và 20 ms tới `ns1.example.net`.

> Trong zone root thật, NS của mỗi TLD có TTL hai ngày, còn NS của chính root có TTL sáu ngày. Các bản ghi này có người hỏi liên tục, nên gần như luôn nằm sẵn trong cache của resolver. Vì vậy một tên chưa có trong cache thường bắt đầu từ server của TLD, không phải từ root.

## 6. DNS trên UDP, TCP và kênh mã hóa

Câu hỏi và câu trả lời mặc định đi trên UDP port 53, mỗi chiều một datagram, không bắt tay. Nhờ vậy mỗi server ở mục 5 chỉ tốn một RTT. Đổi lại, client phải tự hỏi lại khi mất gói, và phải tự chống câu trả lời giả mạo, vì UDP không có kết nối ([spoofing.md](spoofing/spoofing.md)).

TCP port 53 dùng khi câu trả lời không vừa một datagram: server đặt cờ TC (truncated) và client hỏi lại qua TCP ([message.md](message/message.md)). Zone transfer cũng đi trên TCP. RFC 7766 bắt mọi server phải hỗ trợ TCP, nên firewall chặn TCP 53 làm hỏng các câu trả lời lớn, nhất là câu trả lời có chữ ký DNSSEC.

Hai cách mã hóa đường đi giữa client và resolver là DNS over TLS (DoT) trên TCP port 853 (RFC 7858) và DNS over HTTPS (DoH) trên port 443 (RFC 8484). Chúng giấu tên cần tra khỏi người nhìn đường truyền, nhưng resolver vẫn thấy hết. Hai giao thức này sẽ viết ở `network/application/dns/encrypted/`.

## 7. Sai lầm thường gặp

1. **Chờ "DNS propagation".** Không có gì lan truyền. Bản ghi mới có ngay trên server authoritative, còn client vẫn dùng bản cũ trong cache tới khi hết TTL. Muốn đổi nhanh thì hạ TTL trước khi đổi ([cache.md](cache/cache.md)).
2. **Hỏi thẳng server authoritative rồi kết luận client cũng thấy vậy.** Câu trả lời đó không qua cache nào, còn client nhận câu trả lời của resolver (mục 4).
3. **Quên dấu chấm cuối trong file zone.** Trong zone `example.net`, `api CNAME www.example.net` thành `www.example.net.example.net.`, vì tên không có dấu chấm cuối được ghép thêm tên zone (mục 2).
4. **Đặt CNAME ở đỉnh zone.** `example.net.` đã có SOA và NS, mà tên có CNAME thì không được có bản ghi nào khác (mục 3).
5. **Cho server authoritative tra hộ mọi người.** Đó là open resolver, bị dùng để khuếch đại DDoS (mục 4).
6. **Chặn TCP 53.** Câu trả lời lớn bị cắt và client không lấy được (mục 6).
7. **Dùng dig để kiểm tra ứng dụng tra tên ra sao.** dig không đọc `/etc/hosts` và không đi qua NSS như `getaddrinfo()`. Dùng `getent ahosts` ([stub.md](stub/stub.md)).

## 8. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Tra qua server trong `/etc/resolv.conf` | `dig www.example.net` |
| Hỏi thẳng một server | `dig @198.51.100.10 www.example.net` |
| Hỏi một loại bản ghi | `dig example.net MX`, `dig example.net NS` |
| Tra ngược từ địa chỉ IP | `dig -x 198.51.100.10` |
| Đi từ root xuống như resolver | `dig +trace www.example.net` |
| Tra như ứng dụng, qua `/etc/hosts` và NSS | `getent ahosts www.example.net` |
| Chỉ in dữ liệu | `dig +short www.example.net` |

</div>

Đọc output của dig:

<div align="center">

| Thấy | Nghĩa |
|:---|:---|
| `qr` | Đây là câu trả lời |
| `rd` | Client muốn server tra hộ (recursion desired) |
| `ra` | Server có tra hộ (recursion available) |
| `aa` | Dữ liệu lấy từ zone của chính server (authoritative answer) |
| `tc` | Câu trả lời bị cắt, hỏi lại qua TCP |
| NOERROR, answer trống, NS ở authority | Referral tới zone con |
| NXDOMAIN | Tên không tồn tại |
| SERVFAIL | Resolver không lấy được câu trả lời |
| REFUSED | Server không trả lời câu hỏi này |

</div>

- Nhãn tối đa 63 byte, tên tối đa 255 byte.
- UDP và TCP port 53, DoT port 853, DoH port 443.
- Mỗi tầng chưa có trong cache tốn một RTT từ resolver tới server của tầng đó.

## 9. Nguồn tham khảo

- P. Mockapetris, RFC 1034, *Domain Names - Concepts and Facilities*, 1987. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1034)
- P. Mockapetris, RFC 1035, *Domain Names - Implementation and Specification*, 1987. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc1035)
- R. Elz, R. Bush, RFC 2181, *Clarifications to the DNS Specification*, 1997. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc2181)
- P. Hoffman, K. Fujiwara, RFC 9499, *DNS Terminology*, 2024. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9499)
- S. Bortzmeyer, R. Dolmans, P. Hoffman, RFC 9156, *DNS Query Name Minimisation to Improve Privacy*, 2021. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9156)
- P. Koch, M. Larson, P. Hoffman, RFC 8109, *Initializing a DNS Resolver with Priming Queries*, 2017. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8109)
- J. Damas, F. Neves, RFC 5358, *Preventing Use of Recursive Nameservers in Reflector Attacks*, 2008. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5358)
- J. Dickinson và cộng sự, RFC 7766, *DNS Transport over TCP - Implementation Requirements*, 2016. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7766)
- Z. Hu và cộng sự, RFC 7858, *Specification for DNS over Transport Layer Security (TLS)*, 2016. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc7858)
- P. Hoffman, P. McManus, RFC 8484, *DNS Queries over HTTPS (DoH)*, 2018. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8484)
- IANA, *Root Servers*. [iana.org](https://www.iana.org/domains/root/servers)
- ISC, *BIND 9.18 Administrator Reference Manual*, mục `qname-minimization`. [bind9.readthedocs.io](https://bind9.readthedocs.io/en/v9.18.39/reference.html#namedconf-statement-qname-minimization)
- Man page [dnsmasq(8)](https://thekelleys.org.uk/dnsmasq/docs/dnsmasq-man.html), [dig(1)](https://bind9.readthedocs.io/en/v9.18.39/manpages.html#dig-dns-lookup-utility).
