# DNSSEC (DNS Security Extensions)

> Đọc sau [dns.md](../dns.md), [message.md](../message/message.md) và [resolution.md](../resolution/resolution.md). Note này nói cách chủ zone ký bản ghi, cách resolver lần theo chuỗi khóa từ root để kiểm chữ ký, và chuyện gì xảy ra khi chữ ký sai, hết hạn, hay khi cần chứng minh một tên không tồn tại.
>
> Điều đáng ngạc nhiên nhất: chữ ký hết hạn làm một tên biến mất dù không ai sửa gì trong zone. Server authoritative vẫn trả lời như cũ, còn resolver kiểm chữ ký thì trả SERVFAIL. Trước đó, resolver tự rút TTL của bản ghi từ 3600 xuống 29 giây, đúng thời gian chữ ký còn hạn (mục 5).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, BIND 9.18.39 (named, dnssec-keygen, dnssec-signzone, delv), dnsmasq 2.91. Các lab chạy trong network namespace và không cần root. Lệnh `tc` trong lab tự nạp module `sch_netem` nếu kernel chưa nạp.

## 1. Ý chính cần nắm

> DNSSEC ký từng RRset bằng khóa riêng của zone, và đặt chữ ký (RRSIG) ngay cạnh dữ liệu. Khóa công khai của zone (DNSKEY) được zone cha xác nhận bằng một bản ghi DS, zone cha lại được zone cha của nó xác nhận, lên tới root. Resolver chỉ cần tin sẵn một khóa, khóa của root, để kiểm mọi chữ ký bên dưới. Dữ liệu sai chữ ký thì resolver trả SERVFAIL thay vì trả dữ liệu.

- **Là gì**: phần mở rộng của DNS thêm chữ ký số cho dữ liệu, định nghĩa ở RFC 4033, 4034 và 4035. DNSSEC không mã hóa gì, ai cũng đọc được câu hỏi và câu trả lời.
- **Để làm gì**: cho resolver biết dữ liệu đúng là do chủ zone viết và không bị sửa trên đường. Kẻ giả mạo câu trả lời ([spoofing.md](../spoofing/spoofing.md)) không có khóa của zone, nên không tạo được chữ ký đúng.
- **Vì sao cần hiểu cả phần vận hành**: DNSSEC thêm một kiểu hỏng mới. Chữ ký hết hạn, DS không khớp khóa, hay server trả NSEC sai đều làm domain biến mất với mọi người dùng resolver có kiểm chữ ký, dù server vẫn chạy bình thường.

## 2. Chữ ký trên RRset

Mỗi zone có hai loại khóa, cùng nằm trong RRset DNSKEY ở đỉnh zone:

- **KSK (key signing key)**, cờ 257, chỉ ký RRset DNSKEY. Zone cha giữ bản băm của khóa này trong bản ghi DS.
- **ZSK (zone signing key)**, cờ 256, ký mọi RRset còn lại của zone.

Tách hai khóa để đổi khóa cho dễ. Đổi ZSK chỉ cần ký lại zone. Đổi KSK phải cập nhật DS ở zone cha, thường qua nhà đăng ký tên miền.

Lab dưới đây dùng `signnet.sh` để ký ba zone của lab. Mỗi zone có một KSK và một ZSK, thuật toán 13 (ECDSA P-256 với SHA-256, RFC 6605). Các zone được ký từ dưới lên: `example.net` trước, DS của nó vào zone `net`, rồi ký `net`, DS của `net` vào zone root, rồi ký root. KSK của root thành trust anchor của resolver ở ISP, và resolver bật kiểm chữ ký. Laptop hỏi `www.example.net` với cờ DO (`+dnssec`), rồi hỏi khóa và DS của `example.net`. `+nocrypto` của dig rút gọn phần chữ ký và khóa. Lab dùng `office.sh` và `dnsnet.sh` của [dns.md](../dns.md) mục 4.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# DNSSEC for the DNS of dnsnet.sh: each of example.net, net and the root gets
# a key signing key (KSK) and a zone signing key (ZSK), ECDSA P-256. Zones
# are signed from the bottom up, so that the DS of each child can go into its
# parent before the parent is signed. The KSK of the root becomes the trust
# anchor of the ISP's resolver, which now validates. Labs source this file
# after dnsnet.sh and before dns_up.
sign() {                                      # sign HOST ZONE FILE: keys, signed file, DS into $ds
    local dir=/run/dns/$1
    local ksk=$(dnssec-keygen -q -K $dir -a ECDSAP256SHA256 -f KSK $2)
    local zsk=$(dnssec-keygen -q -K $dir -a ECDSAP256SHA256 $2)
    cat $dir/$ksk.key $dir/$zsk.key >> $dir/$3
    dnssec-signzone -q -O full -K $dir -o $2 -f $dir/$3.signed $dir/$3 > /dev/null
    sed -i "s|file \"$3\"|file \"$3.signed\"|" /run/dns/$1/named.conf
    ds=$(dnssec-dsfromkey -2 $dir/$ksk.key)
    kskfile=$dir/$ksk.key
}
sign web example.net example.net.zone
echo "$ds" >> /run/dns/tld/net.zone
sign tld net net.zone
echo "$ds" >> /run/dns/root/root.zone
sign root . root.zone
read -r _ _ _ flags proto alg key <<< "$(grep -v '^;' $kskfile | tr -s ' \t' ' ')"
sed -i 's/dnssec-validation no;/dnssec-validation yes;/' /run/dns/isp/named.conf
echo "trust-anchors { . static-key $flags $proto $alg \"$key\"; };" >> /run/dns/isp/named.conf
echo "trust-anchors { . static-key $flags $proto $alg \"$key\"; };" > /run/dns/anchor.conf   # for delv
```

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh, signed by signnet.sh.
# The laptop asks ns1.example.net and the ISP's resolver for www.example.net
# with the DO bit set (+dnssec), then for the keys and the DS of example.net.
# Needs no root:
#   unshare --user --map-root-user --net --mount bash validate.sh
. ./office.sh
. ./dnsnet.sh
. ./signnet.sh
dns_up
ask() {                                       # ask SERVER NAME TYPE: flags and records, signatures shortened
    echo "== dig @$1 $2 $3 +dnssec"
    ip netns exec laptop dig @$1 $2 $3 +dnssec +nocrypto | expand | sed -n \
        -e 's/^;; flags: \([^;]*\);.*/   flags: \1/p' -e '/^[a-z0-9]/s/^/   /p'
}
ask 198.51.100.10 www.example.net A
ask 203.0.113.1 www.example.net A
ask 203.0.113.1 example.net DNSKEY
ask 203.0.113.1 example.net DS
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash validate.sh
# -> == dig @198.51.100.10 www.example.net A +dnssec
# ->    flags: qr aa rd
# ->    www.example.net.        3600    IN      A       198.51.100.10
# ->    www.example.net.        3600    IN      RRSIG   A 13 3 3600 20261210045208 20261110045208 26835 example.net. [omitted]
# -> == dig @203.0.113.1 www.example.net A +dnssec
# ->    flags: qr rd ra ad
# ->    www.example.net.        3600    IN      A       198.51.100.10
# ->    www.example.net.        3600    IN      RRSIG   A 13 3 3600 20261210045208 20261110045208 26835 example.net. [omitted]
# -> == dig @203.0.113.1 example.net DNSKEY +dnssec
# ->    flags: qr rd ra ad
# ->    example.net.            3600    IN      DNSKEY  256 3 13 [key id = 26835]
# ->    example.net.            3600    IN      DNSKEY  257 3 13 [key id = 7581]
# ->    example.net.            3600    IN      RRSIG   DNSKEY 13 2 3600 20261210045208 20261110045208 7581 example.net. [omitted]
# ->    example.net.            3600    IN      RRSIG   DNSKEY 13 2 3600 20261210045208 20261110045208 26835 example.net. [omitted]
# -> == dig @203.0.113.1 example.net DS +dnssec
# ->    flags: qr rd ra ad
# ->    example.net.            172799  IN      DS      7581 13 2 [omitted]
# ->    example.net.            172799  IN      RRSIG   DS 13 2 172800 20261210045209 20261110045209 43644 net. [omitted]
```

</details>

- **Server authoritative trả kèm chữ ký nhưng không có cờ `ad`.** Nó chỉ giữ dữ liệu, không kiểm gì.
- **Resolver trả cùng dữ liệu, có thêm cờ `ad` (authentic data).** Resolver đã kiểm chữ ký, từ root xuống.
- **RRset DNSKEY có hai khóa**: 256 là ZSK 26835, 257 là KSK 7581. RRset này có hai chữ ký, của cả hai khóa.
- **DS của `example.net` nằm trong zone `net`**, trỏ tới khóa 7581, tức KSK của `example.net`. Chữ ký của DS là của khóa 43644 thuộc zone `net`.

Bản ghi RRSIG của `www.example.net` trong output đọc như sau:

<div align="center">

| Trường | Giá trị | Nghĩa |
|:---|:---|:---|
| Type covered | `A` | Chữ ký cho RRset A |
| Algorithm | `13` | ECDSA P-256 với SHA-256 |
| Labels | `3` | Số nhãn của tên chủ, dùng để nhận ra chữ ký của wildcard |
| Original TTL | `3600` | TTL lúc ký, để kiểm chữ ký dù cache đã giảm TTL |
| Expiration | `20261210045208` | Hết hạn lúc 04:52:08 UTC ngày 10/12/2026 |
| Inception | `20261110045208` | Có hiệu lực từ 04:52:08 UTC ngày 10/11/2026 |
| Key tag | `26835` | Khóa đã ký, ở đây là ZSK |
| Signer | `example.net.` | Zone sở hữu khóa đó |

</div>

Chữ ký chỉ có hiệu lực trong một khoảng thời gian. `dnssec-signzone` mặc định cho chữ ký bắt đầu từ một giờ trước lúc ký, để chịu được đồng hồ lệch, và hết hạn 30 ngày sau đó. Zone vì vậy phải được ký lại định kỳ (mục 5).

## 3. Chuỗi tin cậy

Resolver không tin một DNSKEY chỉ vì nó nằm trong zone, vì kẻ giả mạo cũng có thể gửi DNSKEY của riêng hắn. Nó tin DNSKEY khi khóa đó khớp với DS ở zone cha, và DS đó lại được zone cha ký. Hình dưới là chuỗi đó trong lab:

<p align="center">
  <img src="images/dnssec_chain.svg" alt="Sơ đồ ba zone đặt cạnh nhau: zone dấu chấm trên a.root-servers.net, zone net trên a.gtld-servers.net, zone example.net trên ns1.example.net. Mỗi zone có ba ô từ trên xuống: DNSKEY 257 KSK ký tập DNSKEY, DNSKEY 256 ZSK ký mọi RRset khác, và một bản ghi được ZSK ký. Mũi tên RRSIG nối KSK xuống ZSK và ZSK xuống bản ghi. Ở root và net, bản ghi đó là DS của zone con, có mũi tên băm của KSK chỉ sang KSK của zone con. Ở example.net, bản ghi là A của www.example.net, 198.51.100.10. Ô Trust anchor, KSK của root trong named.conf, có mũi tên khớp chỉ xuống KSK của root">
</p>

Để tin bản ghi A của `www.example.net`, resolver kiểm từ trái sang phải:

1. KSK của root khớp trust anchor trong cấu hình.
2. KSK của root ký RRset DNSKEY của root, nên ZSK của root đáng tin.
3. ZSK của root ký DS của `net`. DS là bản băm SHA-256 của KSK của `net`, nên KSK đó đáng tin.
4. Lặp lại bước 2 và 3 cho `net`, rồi cho `example.net`.
5. ZSK của `example.net` ký RRset A của `www.example.net`.

Một mắt xích hỏng là cả chuỗi hỏng. Trace của delv ở mục 4 in đúng các bước này. Zone cha không có DS cho zone con thì zone con là insecure: resolver chấp nhận dữ liệu của nó mà không kiểm chữ ký. Hai zone `root-servers.net` và `gtld-servers.net` của lab không được ký và không có DS, nên rơi vào trường hợp này.

Trust anchor của mọi resolver trên Internet là KSK của root. BIND giữ nó trong file `bind.keys`, Unbound trong `root.key`. Root đổi KSK lần đầu vào tháng 10 năm 2018. Lần thứ hai, sang khóa KSK-2024 với key tag 38696, được ICANN lên lịch vào ngày 11 tháng 10 năm 2026 ([ICANN](https://www.icann.org/en/blogs/details/preparing-for-the-root-zone-ksk-rollover-what-you-need-to-know-27-07-2026-en)). Resolver theo dõi khóa mới qua RFC 5011: khóa mới xuất hiện trong root đủ 30 ngày thì được tự động tin. Resolver nào không cập nhật trust anchor sẽ trả SERVFAIL cho mọi tên khi root chỉ còn ký bằng khóa mới.

## 4. Dữ liệu bị sửa

Lab dưới đây ký zone như mục 2, rồi sửa địa chỉ của `www.example.net` trong file zone đã ký của `ns1.example.net` thành `198.51.100.66`, không ký lại. Với resolver, đó đúng là hình dạng của một câu trả lời giả: dữ liệu khác, chữ ký cũ. Laptop hỏi `ns1.example.net`, rồi hỏi resolver của ISP, không có và có `+cd` (checking disabled). Cuối cùng lab in lý do resolver từ chối, và kiểm bằng delv. delv hỏi với `+cdflag` rồi tự kiểm chữ ký từ trust anchor.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh, signed by signnet.sh.
# After signing, the address of www.example.net is changed in the signed zone
# of ns1.example.net without signing again, which is what a forged answer
# looks like to a resolver. The laptop asks ns1.example.net, then the ISP's
# resolver without and with +cd (checking disabled), prints why the resolver
# refused the answer, and validates with delv, which asks with +cd and
# checks the signatures itself. Needs no root:
#   unshare --user --map-root-user --net --mount bash bogus.sh
. ./office.sh
. ./dnsnet.sh
. ./signnet.sh
sed -i -E 's/^(www\.example\.net\.\s+3600 IN A\s+)198\.51\.100\.10$/\1198.51.100.66/' /run/dns/web/example.net.zone.signed
dns_up
ask() {                                       # ask SERVER [OPTION]: status, flags, EDE and records
    echo "== dig @$1 www.example.net ${2:-}"
    ip netns exec laptop dig @$1 www.example.net +dnssec +nocrypto ${2:-} | expand | sed -n \
        -e 's/.*status: \([A-Z]*\).*/   status: \1/p' -e 's/^;; flags: \([^;]*\);.*/   flags: \1/p' \
        -e 's/^; EDE: /   EDE: /p' -e '/^[a-z0-9]/s/^/   /p'
}
ask 198.51.100.10
ask 203.0.113.1
ask 203.0.113.1 +cd
echo "== log of the ISP's resolver"
sed -n 's/.*\(validating www.example.net\/A: .*\)/   \1/p' /run/dns/isp/log
echo "== delv @203.0.113.1 www.example.net +cdflag +vtrace"
ip netns exec laptop delv -a /run/dns/anchor.conf @203.0.113.1 www.example.net +cdflag +vtrace 2>&1 |
    grep -E 'trust secure|verify failure|resolution failed' | sed 's/^;; /   /'
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash bogus.sh
# -> == dig @198.51.100.10 www.example.net 
# ->    status: NOERROR
# ->    flags: qr aa rd
# ->    www.example.net.        3600    IN      A       198.51.100.66
# ->    www.example.net.        3600    IN      RRSIG   A 13 3 3600 20261210044935 20261110044935 27865 example.net. [omitted]
# -> == dig @203.0.113.1 www.example.net 
# ->    status: SERVFAIL
# ->    flags: qr rd ra
# -> == dig @203.0.113.1 www.example.net +cd
# ->    status: NOERROR
# ->    flags: qr rd ra cd
# ->    www.example.net.        3600    IN      A       198.51.100.66
# ->    www.example.net.        3600    IN      RRSIG   A 13 3 3600 20261210044935 20261110044935 27865 example.net. [omitted]
# -> == log of the ISP's resolver
# ->    validating www.example.net/A: no valid signature found
# -> == delv @203.0.113.1 www.example.net +cdflag +vtrace
# ->    validating net/DS: keyset with trust secure
# ->    validating net/DNSKEY: dsset with trust secure
# ->    validating example.net/DS: keyset with trust secure
# ->    validating example.net/DNSKEY: dsset with trust secure
# ->    validating www.example.net/A: keyset with trust secure
# ->    validating www.example.net/A: verify failure: RRSIG failed to verify
# ->    resolution failed: RRSIG failed to verify
```

</details>

- **Server authoritative không biết gì.** Nó trả `198.51.100.66` kèm chữ ký cũ, như mọi dữ liệu khác.
- **Resolver trả SERVFAIL**, không trả dữ liệu sai, và ghi lý do vào log: `no valid signature found`. Client không thể phân biệt SERVFAIL này với một server chết, vì BIND 9.18 không gửi mã lỗi mở rộng nào.
- **`+cd` lấy được dữ liệu sai**, không có cờ `ad`. Cờ này dành cho client tự kiểm chữ ký, như delv.
- **delv cho thấy cả chuỗi tin cậy.** DS và DNSKEY của `net` rồi của `example.net` đều `secure`. Chỉ bước cuối, chữ ký trên RRset A, `RRSIG failed to verify`.

DNSSEC bảo vệ đoạn từ server authoritative tới resolver có kiểm chữ ký. Nó không bảo vệ đoạn từ resolver tới stub. Cờ `ad` trong câu trả lời gửi về stub không có chữ ký, ai đứng giữa cũng sửa được. glibc vì vậy mặc định xóa cờ `ad`, trừ khi `/etc/resolv.conf` có `options trust-ad` ([stub.md](../stub/stub.md) mục 3). Muốn che đoạn đó thì chạy resolver kiểm chữ ký ngay trên máy, hoặc mã hóa đường tới resolver bằng DoT hay DoH ([dns.md](../dns.md) mục 6).

## 5. Chữ ký hết hạn

Lab dưới đây ký lại `example.net` với chữ ký chỉ còn hạn 30 giây. Laptop hỏi resolver ngay sau đó và 35 giây sau. Lab in lý do resolver từ chối lần hỏi thứ hai, và hỏi `ns1.example.net` xem nó đang trả gì.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh, signed by signnet.sh,
# then example.net signed again with signatures that expire 30 s later. The
# laptop asks the ISP's resolver for www.example.net right away and 35 s
# later, prints why the resolver refused the second answer, and asks
# ns1.example.net what it serves then. Needs no root:
#   unshare --user --map-root-user --net --mount bash expire.sh
. ./office.sh
. ./dnsnet.sh
. ./signnet.sh
dnssec-signzone -q -O full -K /run/dns/web -o example.net -s now-3600 -e now+30 \
    -f /run/dns/web/example.net.zone.signed /run/dns/web/example.net.zone > /dev/null
dns_up
ask() {                                       # ask SERVER: status, flags, EDE, the A record and its RRSIG
    ip netns exec laptop dig @$1 www.example.net +dnssec +nocrypto | expand | sed -n \
        -e 's/.*status: \([A-Z]*\).*/   status: \1/p' -e 's/^;; flags: \([^;]*\);.*/   flags: \1/p' \
        -e 's/^; EDE: /   EDE: /p' -e '/^www/s/^/   /p'
}
echo "== $(date -u +%T) UTC, dig @203.0.113.1"
ask 203.0.113.1
sleep 35
echo "== $(date -u +%T) UTC, dig @203.0.113.1"
ask 203.0.113.1
sed -n 's/.*\(validating www.example.net\/A: .*\)/   \1/p' /run/dns/isp/log
echo "== $(date -u +%T) UTC, dig @198.51.100.10"
ask 198.51.100.10
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash expire.sh
# -> == 05:49:38 UTC, dig @203.0.113.1
# ->    status: NOERROR
# ->    flags: qr rd ra ad
# ->    www.example.net.        29      IN      A       198.51.100.10
# ->    www.example.net.        29      IN      RRSIG   A 13 3 3600 20261110055007 20261110044937 25957 example.net. [omitted]
# -> == 05:50:13 UTC, dig @203.0.113.1
# ->    status: SERVFAIL
# ->    flags: qr rd ra
# ->    validating www.example.net/A: verify failed due to bad signature (keyid=25957): RRSIG has expired
# ->    validating www.example.net/A: no valid signature found
# -> == 05:50:13 UTC, dig @198.51.100.10
# ->    status: NOERROR
# ->    flags: qr aa rd
# ->    www.example.net.        3600    IN      A       198.51.100.10
# ->    www.example.net.        3600    IN      RRSIG   A 13 3 3600 20261110055007 20261110044937 25957 example.net. [omitted]
```

</details>

- **Resolver rút TTL theo chữ ký.** Bản ghi có TTL 3600, nhưng chữ ký hết hạn lúc 05:50:07, nên resolver chỉ cache tới đó: TTL 29 giây. Cache không bao giờ giữ dữ liệu lâu hơn chữ ký của nó.
- **Sau khi hết hạn, resolver trả SERVFAIL** với lý do `RRSIG has expired`.
- **Server authoritative vẫn trả bản ghi và chữ ký đã hết hạn**, như không có gì xảy ra. Kiểm tra bằng cách hỏi thẳng server sẽ không thấy sự cố, chỉ thấy khi hỏi qua resolver có kiểm chữ ký.

Zone ký bằng tay với `dnssec-signzone` hỏng khoảng 30 ngày sau lần ký cuối nếu không ai ký lại. Thực tế dùng ký tự động: BIND có `dnssec-policy`, tự ký lại trước khi chữ ký hết hạn và tự đổi khóa. Dù vậy, vẫn nên theo dõi thời điểm hết hạn của RRSIG ở đỉnh zone, như một loại chứng chỉ sắp hết hạn.

## 6. Chứng minh tên không tồn tại

Câu trả lời NXDOMAIN cũng phải được ký, nếu không kẻ giả mạo có thể xóa bất kỳ tên nào bằng một NXDOMAIN giả. Nhưng không thể ký trước cho mọi tên không tồn tại. NSEC giải quyết bằng cách ký các khoảng trống: sắp xếp mọi tên của zone theo thứ tự chuẩn, rồi mỗi tên có một bản ghi NSEC trỏ tới tên kế tiếp, kèm danh sách loại bản ghi tên đó có.

Lab dưới đây ký zone như mục 2 và cho `ns1.example.net` ghi log câu hỏi. Laptop hỏi resolver về `nope.example.net`, tên không tồn tại. Sau đó laptop đi hết chuỗi NSEC của zone bằng cách hỏi thẳng `ns1.example.net`. Cuối cùng laptop hỏi resolver về `nope2.example.net` và đếm số câu hỏi `ns1.example.net` nhận cho tên đó.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the DNS of dnsnet.sh, signed by signnet.sh.
# ns1.example.net logs its queries. The laptop asks the ISP's resolver for
# nope.example.net, which does not exist, then walks the NSEC chain of the
# zone by asking ns1.example.net directly, then asks the resolver for
# nope2.example.net and counts the queries ns1.example.net got for it.
# Needs no root:
#   unshare --user --map-root-user --net --mount bash nsec.sh
. ./office.sh
. ./dnsnet.sh
. ./signnet.sh
sed -i 's/dnssec-validation no;/& querylog yes;/' /run/dns/web/named.conf
dns_up
echo "== dig @203.0.113.1 nope.example.net +dnssec"
ip netns exec laptop dig @203.0.113.1 nope.example.net +dnssec +nocrypto | expand | sed -n \
    -e 's/.*status: \([A-Z]*\).*/   status: \1/p' -e 's/^;; flags: \([^;]*\);.*/   flags: \1/p' \
    -e '/^[a-z0-9].*\(SOA\|NSEC\)/s/^/   /p'
echo "== walk the NSEC chain from example.net"
name=example.net.
while :; do
    read -r next types <<< "$(ip netns exec laptop dig @198.51.100.10 $name NSEC +short)"
    echo "   $name -> $next  ($types)"
    name=$next
    [ $name = example.net. ] && break
done
echo "== dig @203.0.113.1 nope2.example.net"
ip netns exec laptop dig @203.0.113.1 nope2.example.net | sed -n 's/.*status: \([A-Z]*\).*/   status: \1/p'
echo "   queries ns1.example.net got for nope2: $(grep -c 'query: nope2' /run/dns/web/log)"
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash nsec.sh
# -> == dig @203.0.113.1 nope.example.net +dnssec
# ->    status: NXDOMAIN
# ->    flags: qr rd ra ad
# ->    mail.example.net.       300     IN      RRSIG   NSEC 13 3 300 20261210044848 20261110044848 7832 example.net. [omitted]
# ->    mail.example.net.       300     IN      NSEC    ns1.example.net. A RRSIG NSEC
# ->    example.net.            300     IN      SOA     ns1.example.net. hostmaster.example.net. 2026111000 7200 3600 1209600 300
# ->    example.net.            300     IN      RRSIG   SOA 13 2 3600 20261210044848 20261110044848 7832 example.net. [omitted]
# ->    example.net.            300     IN      RRSIG   NSEC 13 2 300 20261210044848 20261110044848 7832 example.net. [omitted]
# ->    example.net.            300     IN      NSEC    api.example.net. NS SOA MX TXT RRSIG NSEC DNSKEY
# -> == walk the NSEC chain from example.net
# ->    example.net. -> api.example.net.  (NS SOA MX TXT RRSIG NSEC DNSKEY)
# ->    api.example.net. -> mail.example.net.  (CNAME RRSIG NSEC)
# ->    mail.example.net. -> ns1.example.net.  (A RRSIG NSEC)
# ->    ns1.example.net. -> www.example.net.  (A RRSIG NSEC)
# ->    www.example.net. -> example.net.  (A AAAA RRSIG NSEC)
# -> == dig @203.0.113.1 nope2.example.net
# ->    status: NXDOMAIN
# ->    queries ns1.example.net got for nope2: 0
```

</details>

- **NXDOMAIN có chữ ký và có cờ `ad`.** Hai bản ghi NSEC chứng minh nó. `mail.example.net` trỏ tới `ns1.example.net`, nên không có tên nào nằm giữa hai tên đó, kể cả `nope`. `example.net` trỏ tới `api.example.net`, nên `*.example.net` cũng không có, tức không có wildcard nào tạo ra `nope`.
- **Chuỗi NSEC liệt kê toàn bộ zone.** Năm lần hỏi ra đủ năm tên `example.net`, `api`, `mail`, `ns1`, `www`, cùng loại bản ghi của từng tên. Cách này gọi là zone walking. Ai cũng làm được với một zone dùng NSEC.
- **Resolver tự trả lời cho tên chưa ai hỏi.** `nope2` cũng nằm giữa `mail` và `ns1`. Resolver đã có NSEC đó trong cache, nên trả NXDOMAIN mà không hỏi `ns1.example.net` lần nào. Đó là RFC 8198, bật mặc định ở BIND 9.18 (`synth-from-dnssec yes`).

NSEC3 (RFC 5155) thay tên bằng bản băm của tên, để chuỗi không lộ tên thật. Nó làm zone walking khó hơn nhưng không chặn được hẳn: kẻ tấn công thu các bản băm rồi đoán tên offline, vì tên miền thường ngắn và dễ đoán.

Ngày 30 tháng 9 năm 2021, Slack bật DNSSEC cho `slack.com`, và một phần nhỏ người dùng không vào được Slack trong 24 giờ ([Slack Engineering](https://slack.engineering/what-happened-during-slacks-dnssec-rollout/)). Route 53 trả NSEC thiếu thông tin cho tên sinh ra từ wildcard `*.slack.com`. Khi trình duyệt hỏi AAAA của `app.slack.com`, câu trả lời NSEC khiến một số resolver, như Google Public DNS, kết luận tên đó không có bản ghi nào, kể cả A. Kết luận đó nằm trong cache, đúng cơ chế mà `nope2` cho thấy ở trên.

## 7. Giá của DNSSEC

- **Câu trả lời lớn hơn.** Mỗi RRset kèm ít nhất một chữ ký, câu trả lời âm kèm thêm NSEC và chữ ký của chúng. Câu trả lời dễ vượt 1232 byte và phải chuyển sang TCP ([message.md](../message/message.md) mục 8). ECDSA P-256 có khóa 64 byte và chữ ký 64 byte, nhỏ hơn nhiều so với RSA 2048 bit, nên zone mới thường dùng thuật toán 13.
- **Thêm kiểu hỏng.** Chữ ký hết hạn, DS không khớp KSK sau khi đổi khóa, hay NSEC sai đều làm domain biến mất, chỉ với người dùng resolver có kiểm chữ ký, nên khó phát hiện từ phía chủ zone.
- **Thêm việc vận hành.** Khóa phải được giữ an toàn, zone phải được ký lại, DS phải được cập nhật ở zone cha mỗi lần đổi KSK.
- **Không che giấu gì.** Câu hỏi và câu trả lời vẫn là bản rõ. Bảo vệ đường truyền là việc của DoT và DoH.

## 8. Sai lầm thường gặp

1. **Sửa file zone đã ký mà không ký lại.** Server vẫn trả lời, còn resolver kiểm chữ ký trả SERVFAIL (mục 4).
2. **Ký zone bằng tay rồi quên.** Chữ ký hết hạn sau khoảng 30 ngày theo mặc định, và domain biến mất dù không ai sửa gì (mục 5).
3. **Kiểm tra bằng cách hỏi thẳng server authoritative.** Server trả cả chữ ký hết hạn lẫn dữ liệu sai chữ ký như bình thường. Hãy hỏi qua resolver có kiểm chữ ký, hoặc dùng delv (mục 4, mục 5).
4. **Đổi KSK mà chưa cập nhật DS ở zone cha.** Chuỗi tin cậy đứt ở mắt xích DS, và cả zone thành SERVFAIL (mục 3).
5. **Tin cờ `ad` từ một resolver ở xa qua mạng không mã hóa.** Cờ đó không có chữ ký (mục 4).
6. **Nghĩ DNSSEC giấu được tên trong zone.** NSEC cho phép liệt kê toàn bộ zone, NSEC3 chỉ làm việc đó khó hơn (mục 6).

## 9. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Hỏi kèm chữ ký | `dig www.example.net +dnssec` |
| Rút gọn khóa và chữ ký trong output | `dig ... +nocrypto` |
| Lấy dữ liệu dù chữ ký sai | `dig ... +cd` |
| Kiểm chữ ký từng bước | `delv www.example.net +vtrace` |
| Xem khóa và DS của zone | `dig example.net DNSKEY`, `dig example.net DS` |
| Sinh khóa | `dnssec-keygen -a ECDSAP256SHA256 [-f KSK] example.net` |
| Ký zone | `dnssec-signzone -o example.net example.net.zone` |
| Tạo DS từ KSK | `dnssec-dsfromkey -2 Kexample.net.+013+NNNNN.key` |

</div>

<div align="center">

| Bản ghi | Vai trò |
|:---|:---|
| DNSKEY 257 | KSK, ký RRset DNSKEY, có DS ở zone cha |
| DNSKEY 256 | ZSK, ký mọi RRset khác |
| RRSIG | Chữ ký cho một RRset, có thời điểm hết hạn |
| DS | Bản băm KSK của zone con, nằm ở zone cha |
| NSEC, NSEC3 | Chứng minh một tên hay một loại bản ghi không có |

</div>

- `ad` trong câu trả lời: resolver đã kiểm chữ ký. SERVFAIL: hoặc server không trả lời, hoặc chữ ký sai.
- TTL trong cache không vượt quá thời gian chữ ký còn hạn.
- Trust anchor của Internet là KSK của root, lần đổi gần nhất được lên lịch ngày 11 tháng 10 năm 2026.

## 10. Nguồn tham khảo

- R. Arends và cộng sự, RFC 4033, *DNS Security Introduction and Requirements*, 2005. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4033)
- R. Arends và cộng sự, RFC 4034, *Resource Records for the DNS Security Extensions*, 2005. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4034)
- R. Arends và cộng sự, RFC 4035, *Protocol Modifications for the DNS Security Extensions*, 2005. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc4035)
- B. Laurie và cộng sự, RFC 5155, *DNS Security (DNSSEC) Hashed Authenticated Denial of Existence*, 2008. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5155)
- P. Hoffman, W.C.A. Wijngaards, RFC 6605, *Elliptic Curve Digital Signature Algorithm (DSA) for DNSSEC*, 2012. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6605)
- M. StJohns, RFC 5011, *Automated Updates of DNS Security (DNSSEC) Trust Anchors*, 2007. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5011)
- K. Fujiwara, A. Kato, W. Kumari, RFC 8198, *Aggressive Use of DNSSEC-Validated Cache*, 2017. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8198)
- R. Elvira, *What Happened During Slack's DNSSEC Rollout?*, Slack Engineering, 2021. [slack.engineering](https://slack.engineering/what-happened-during-slacks-dnssec-rollout/)
- ICANN, *Preparing for the Root Zone KSK Rollover: What You Need to Know*, 2026. [icann.org](https://www.icann.org/en/blogs/details/preparing-for-the-root-zone-ksk-rollover-what-you-need-to-know-27-07-2026-en)
- ISC, *BIND 9.18 Administrator Reference Manual*: [`dnssec-policy`](https://bind9.readthedocs.io/en/v9.18.39/reference.html#namedconf-statement-dnssec-policy), [`synth-from-dnssec`](https://bind9.readthedocs.io/en/v9.18.39/reference.html#namedconf-statement-synth-from-dnssec), [`trust-anchors`](https://bind9.readthedocs.io/en/v9.18.39/reference.html#namedconf-statement-trust-anchors); man page [dnssec-signzone](https://bind9.readthedocs.io/en/v9.18.39/manpages.html#dnssec-signzone-dnssec-zone-signing-tool), [delv](https://bind9.readthedocs.io/en/v9.18.39/manpages.html#delv-dns-lookup-and-validation-utility).
