# Chứng chỉ X.509 (X.509 certificate)

> Đọc sau [handshake.md](../handshake/handshake.md). Ở đó server gửi một chuỗi chứng chỉ, rồi ký CertificateVerify bằng khóa riêng của chứng chỉ đầu tiên. Note này nói client quyết định tin chuỗi đó ra sao: chứng chỉ chứa gì, chữ ký nối chúng thành chuỗi thế nào, client kiểm những gì, kiểm tên, thu hồi, chứng chỉ phía client và trust store. Phép ký và kiểm chữ ký có ở [public-key.md](../../../../security/rsa/public-key/public-key.md) mục 10.
>
> Điều đáng ngạc nhiên nhất: server dùng một chứng chỉ đã bị thu hồi vì lộ khóa, và curl vẫn tải trang bình thường. Như phần lớn chương trình ngoài trình duyệt, curl mặc định không kiểm thu hồi (mục 4 và mục 6).
>
> Số đo lấy trên Ubuntu 22.04, kernel 6.8, OpenSSL 3.0.2, curl 7.81, ca-certificates 20260816 và Node.js 22.23.4. Các lab chạy trong network namespace và không cần root. Lệnh `tc` trong lab tự nạp module `sch_netem` nếu kernel chưa nạp ([sch_api.c dòng 1266-1278](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_api.c#L1266-L1278)).

## 1. Ý chính cần nắm

> Chứng chỉ gắn một khóa công khai với một tên, và một CA ký lên cả hai. Client tin chứng chỉ khi đi được từ nó, qua chữ ký của từng CA, tới một root có sẵn trong trust store. Mọi chứng chỉ trên đường đi phải còn hạn và đúng vai trò, và tên server phải nằm trong subjectAltName. Chứng chỉ không chứa bí mật nào và không tham gia mã hóa. Nó chỉ trả lời một câu hỏi: khóa đã ký CertificateVerify có đúng là của tên đang kết nối không.

- **Là gì**: một cấu trúc ASN.1 theo RFC 5280, gồm phần được ký (tbsCertificate), tên thuật toán ký, và chữ ký của CA phát hành.
- **Để làm gì**: để client xác thực server, và để server xác thực client trong mTLS, mà không phải hỏi bên thứ ba nào lúc kết nối.
- **Vì sao cần hiểu**: phần lớn lỗi khi triển khai TLS là lỗi chứng chỉ, như thiếu intermediate, hết hạn hay sai tên. Phần lớn lỗ hổng TLS ở phía client là bỏ sót một bước kiểm, như không kiểm tên.

## 2. Cấu trúc chứng chỉ

Một chứng chỉ có ba phần (RFC 5280 mục 4.1):

$$
\begin{aligned}
\texttt{Certificate} ::= \texttt{SEQUENCE}\ \{\ \ & \\
& \texttt{tbsCertificate} & &\texttt{TBSCertificate}, \\
& \texttt{signatureAlgorithm} & &\texttt{AlgorithmIdentifier}, \\
& \texttt{signatureValue} & &\texttt{BIT STRING} \\
\}\ \ & & &
\end{aligned}
$$

tbsCertificate (to be signed) chứa mọi thông tin: ai phát hành, của ai, khóa nào, dùng tới khi nào và dùng vào việc gì. CA băm tbsCertificate rồi ký bằng khóa riêng của nó. Chữ ký nằm ở signatureValue, ngoài phần được ký, vì không ký được lên chính chữ ký.

Lab dưới đây dùng PKI của `tlsnet.sh` ([handshake.md](../handshake/handshake.md) mục 3). Example Root CA ký Example Issuing CA 1, CA này ký chứng chỉ của www.example.net, và mọi khóa đều là ECDSA P-256. Lab in cấu trúc DER và các extension của chứng chỉ www.example.net. Rồi nó tự kiểm chữ ký của từng chứng chỉ như client làm: cắt tbsCertificate và chữ ký ra khỏi chứng chỉ, rồi đưa cho `openssl dgst` cùng một khóa công khai. Cuối cùng, laptop kết nối bằng `openssl s_client` và in chuỗi mà web server gửi. Lab dùng `office.sh` của [tls.md](../tls.md) mục 3.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. First the DER layout of
# the certificate of www.example.net, down to the fields of tbsCertificate,
# and its extensions. Then the signature of each certificate checked by hand,
# as a client does: the bytes of tbsCertificate, the signature taken out of
# the certificate, and a public key, given to openssl dgst. Last, the chain
# the web server sends, as openssl s_client on the laptop prints it. Needs no
# root:
#   unshare --user --map-root-user --net --mount bash chain.sh
. ./office.sh
. ./tlsnet.sh
cd /run/tls
echo "== www.pem, depth 0 to 2"
openssl asn1parse -i -in www.pem | grep -E ':d=[0-2] ' | sed 's/ *$//'
echo "== www.pem, extensions"
openssl x509 -in www.pem -noout -ext basicConstraints,keyUsage,extendedKeyUsage,subjectAltName,subjectKeyIdentifier,authorityKeyIdentifier |
    sed 's/ *$//'
echo "== issuing.pem, subjectKeyIdentifier"
openssl x509 -in issuing.pem -noout -ext subjectKeyIdentifier | sed -n 2p
check() {                                     # check CERT KEY [TBS]: the signature on CERT, with the public key of KEY
    local layout=$(openssl asn1parse -in $1.pem) off hl len
    openssl x509 -in $1.pem -outform DER -out $1.der
    read off hl len <<< $(echo "$layout" | sed -n '2s/^ *\([0-9]*\):d=1 *hl=\([0-9]*\) *l= *\([0-9]*\).*/\1 \2 \3/p')
    tail -c +$((off + 1)) $1.der | head -c $((hl + len)) > $1.tbs                # tbsCertificate, with its header
    off=$(echo "$layout" | sed -n '$s/^ *\([0-9]*\):.*/\1/p')                    # the last element: signatureValue
    openssl asn1parse -in $1.pem -strparse $off -noout -out $1.sig
    openssl x509 -in $2.pem -noout -pubkey > $2.pub
    printf '%-11s %3d bytes, signature %d bytes, key of %-12s %s\n' "${3:-$1.tbs}" $(stat -c %s ${3:-$1.tbs}) \
        $(stat -c %s $1.sig) $2.pem "$(openssl dgst -sha256 -verify $2.pub -signature $1.sig ${3:-$1.tbs} 2> /dev/null)"
}
echo "== signatures checked by hand"
check www issuing
check www www
LC_ALL=C sed 's/www\.example\.net/pay.example.net/g' www.tbs > pay.tbs                # same length, other name
check www issuing pay.tbs
check issuing root
check root root
echo "== the chain sent by the server"
echo '<h1>Example</h1>' > htdocs/index.html
tls_server
ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net -CAfile root.pem \
    < /dev/null 2> /dev/null | sed -n -e '/^Certificate chain/,/^---/{/^---/!p}' -e 's/^ *\(Verify return code.*\)/\1/p'
tls_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash chain.sh
# -> == www.pem, depth 0 to 2
# ->     0:d=0  hl=4 l= 512 cons: SEQUENCE
# ->     4:d=1  hl=4 l= 422 cons:  SEQUENCE
# ->     8:d=2  hl=2 l=   3 cons:   cont [ 0 ]
# ->    13:d=2  hl=2 l=  20 prim:   INTEGER           :0B0A9156CD78665EC2C5614135B0D540B529A246
# ->    35:d=2  hl=2 l=  10 cons:   SEQUENCE
# ->    47:d=2  hl=2 l=  68 cons:   SEQUENCE
# ->   117:d=2  hl=2 l=  30 cons:   SEQUENCE
# ->   149:d=2  hl=2 l=  26 cons:   SEQUENCE
# ->   177:d=2  hl=2 l=  89 cons:   SEQUENCE
# ->   268:d=2  hl=3 l= 159 cons:   cont [ 3 ]
# ->   430:d=1  hl=2 l=  10 cons:  SEQUENCE
# ->   432:d=2  hl=2 l=   8 prim:   OBJECT            :ecdsa-with-SHA256
# ->   442:d=1  hl=2 l=  72 prim:  BIT STRING
# -> == www.pem, extensions
# -> X509v3 Basic Constraints: critical
# ->     CA:FALSE
# -> X509v3 Key Usage: critical
# ->     Digital Signature
# -> X509v3 Extended Key Usage:
# ->     TLS Web Server Authentication
# -> X509v3 Subject Alternative Name:
# ->     DNS:www.example.net, DNS:example.net
# -> X509v3 Subject Key Identifier:
# ->     36:E9:20:E8:1A:6F:68:35:61:9B:09:52:D5:AD:8E:BA:6A:FA:F2:1E
# -> X509v3 Authority Key Identifier:
# ->     DD:83:2B:3D:E9:B2:55:74:BA:C2:47:08:AE:14:9C:E3:40:00:24:E9
# -> == issuing.pem, subjectKeyIdentifier
# ->     DD:83:2B:3D:E9:B2:55:74:BA:C2:47:08:AE:14:9C:E3:40:00:24:E9
# -> == signatures checked by hand
# -> www.tbs     426 bytes, signature 71 bytes, key of issuing.pem  Verified OK
# -> www.tbs     426 bytes, signature 71 bytes, key of www.pem      Verification failure
# -> pay.tbs     426 bytes, signature 71 bytes, key of issuing.pem  Verification failure
# -> issuing.tbs 405 bytes, signature 71 bytes, key of root.pem     Verified OK
# -> root.tbs    397 bytes, signature 71 bytes, key of root.pem     Verified OK
# -> == the chain sent by the server
# -> Certificate chain
# ->  0 s:CN = www.example.net
# ->    i:C = US, O = Example Trust, CN = Example Issuing CA 1
# ->    a:PKEY: id-ecPublicKey, 256 (bit); sigalg: ecdsa-with-SHA256
# ->    v:NotBefore: Nov 11 10:19:59 2026 GMT; NotAfter: Feb  9 10:19:59 2027 GMT
# ->  1 s:C = US, O = Example Trust, CN = Example Issuing CA 1
# ->    i:C = US, O = Example Trust, CN = Example Root CA
# ->    a:PKEY: id-ecPublicKey, 256 (bit); sigalg: ecdsa-with-SHA256
# ->    v:NotBefore: Nov 11 10:19:59 2026 GMT; NotAfter: Nov 10 10:19:59 2031 GMT
# -> Verify return code: 0 (ok)
```

</details>

Hình dưới vẽ lại phần đầu của output, mỗi trường kèm số byte tính cả header DER:

<p align="center">
  <img src="images/cert_structure.svg" alt="Chứng chỉ của www.example.net, SEQUENCE 516 byte với header 4 byte. Khối tbsCertificate 426 byte, phần được ký, sửa một byte là chữ ký sai, gồm tám trường: version 5 byte, v3 mã hóa là số 2; serialNumber 22 byte, 20 byte ngẫu nhiên không trùng trong cùng một CA; signature 12 byte, ecdsa-with-SHA256, chỉ là tên thuật toán; issuer 70 byte, Example Issuing CA 1, ai ký; validity 32 byte, 90 ngày; subject 28 byte, CN=www.example.net, của ai; subjectPublicKeyInfo 91 byte, khóa công khai P-256 của www.example.net; extensions 162 byte. Sau đó là signatureAlgorithm 12 byte, ecdsa-with-SHA256, nằm ngoài phần được ký, phải trùng trường signature; và signatureValue 74 byte, chữ ký ECDSA 71 byte của Example Issuing CA 1 lên đúng 426 byte tbsCertificate">
</p>

- **Phần được ký chiếm 426 trên 516 byte.** Dòng `4:d=1` là tbsCertificate. Dòng `442:d=1` là signatureValue, một BIT STRING chứa chữ ký ECDSA 71 byte. Cách đọc các dòng của asn1parse có ở [public-key.md](../../../../security/rsa/public-key/public-key.md) mục 9.
- **Trường `signature` bên trong không phải chữ ký.** Nó chỉ là tên thuật toán, lặp lại signatureAlgorithm ở ngoài. Bản bên trong nằm dưới chữ ký nên không sửa được, và client kiểm hai bản trùng nhau. Nhờ vậy kẻ ở giữa không đổi được sang một thuật toán yếu hơn.
- **subjectPublicKeyInfo là khóa của chủ chứng chỉ.** Khóa này kiểm CertificateVerify trong handshake, không kiểm chữ ký trên chính chứng chỉ. Dòng thứ hai của phần kiểm chữ ký dùng khóa của `www.pem` và thất bại. Chữ ký của một chứng chỉ chỉ kiểm được bằng khóa của CA phát hành.
- **Sửa một chữ là chữ ký sai.** `pay.tbs` là tbsCertificate với www.example.net đổi thành pay.example.net, cùng độ dài. Khóa của Issuing CA 1 không còn kiểm được nó. Vì vậy chứng chỉ được phát tán tự do: ai cũng đọc được, nhưng không ai sửa được nếu không có khóa riêng của CA.

Extension quyết định khóa được dùng vào việc gì. Bảng dưới gồm các extension trong output, cùng ba extension mà chứng chỉ của CA công khai thường có thêm:

<div align="center">

| Extension | Trong chứng chỉ www.example.net | Ý nghĩa |
|:---|:---|:---|
| Basic Constraints | `CA:FALSE`, critical | Không được ký chứng chỉ khác (mục 4) |
| Key Usage | `Digital Signature`, critical | Khóa chỉ dùng để ký, như ký CertificateVerify |
| Extended Key Usage | `TLS Web Server Authentication` | Chỉ dùng cho server TLS (mục 4) |
| Subject Alternative Name | `DNS:www.example.net, DNS:example.net` | Các tên mà chứng chỉ hợp lệ (mục 5) |
| Subject Key Identifier | `36:E9:20:E8...`, 20 byte | Định danh khóa của chứng chỉ này |
| Authority Key Identifier | `DD:83:2B:3D...`, trùng Subject Key Identifier của Issuing CA 1 | Giúp tìm chứng chỉ cha (mục 3) |
| Authority Information Access | không có trong lab | URL tải chứng chỉ cha |
| CRL Distribution Points | không có trong lab | URL tải danh sách thu hồi (mục 6) |
| CT Precertificate SCTs | không có trong lab | Bằng chứng đã ghi vào log công khai (mục 7) |

</div>

Client gặp một extension đánh dấu critical mà nó không hiểu thì phải từ chối cả chứng chỉ (RFC 5280 mục 4.2). Nhờ vậy CA thêm được ràng buộc mới mà client cũ không lờ đi được.

## 3. Chuỗi tin cậy

Client không biết trước khóa của www.example.net. Nó chỉ tin một số root trong trust store (mục 9). Chuỗi tin cậy nối chứng chỉ của server tới một root như vậy, qua các CA trung gian gọi là intermediate. Hình dưới là chuỗi của lab:

<p align="center">
  <img src="images/cert_chain.svg" alt="Ba chứng chỉ xếp từ trái sang phải. www.example.net, CA:FALSE, 90 ngày: Subject CN=www.example.net, Issuer Example Issuing CA 1, khóa của www.example.net, chữ ký của Issuing CA 1. Example Issuing CA 1, CA:TRUE, pathlen:0, 5 năm: Subject Example Issuing CA 1, Issuer Example Root CA, khóa của Issuing CA 1, chữ ký của Root CA. Example Root CA, CA:TRUE, 10 năm: Subject và Issuer đều là Example Root CA, khóa của Root CA, chữ ký của chính nó. Mũi tên nét đứt từ Issuer của mỗi chứng chỉ tới Subject của chứng chỉ bên phải, nhãn tìm. Mũi tên liền từ khóa của chứng chỉ bên phải tới chữ ký của chứng chỉ bên trái, nhãn kiểm; khóa của Root CA kiểm chữ ký của chính nó. Ngoặc dưới hai chứng chỉ đầu: server gửi trong thông điệp Certificate, leaf trước. Ngoặc dưới root: laptop có sẵn trong trust store. Ghi chú: chỉ root được tin vô điều kiện, server không cần gửi nó, và gửi kèm cũng không làm laptop tin nó; ai cũng tạo được chứng chỉ ghi Issuer Example Issuing CA 1, nhưng không ai ký được thay nếu không có khóa riêng của CA đó">
</p>

Client dựng chuỗi (path building) bắt đầu từ leaf, tức chứng chỉ của server. Với mỗi chứng chỉ, nó tìm một chứng chỉ cha có subject trùng issuer, và có Subject Key Identifier trùng Authority Key Identifier nếu có. Nó tìm trong các chứng chỉ server gửi trước, rồi trong trust store, tới khi gặp một root được tin. Tên chỉ giúp tìm, còn bằng chứng là chữ ký. Output ở mục 2 cho thấy cả hai:

- **Server gửi leaf và intermediate, không gửi root.** Phần cuối của output là chuỗi s_client nhận được: chứng chỉ 0 là www.example.net, chứng chỉ 1 là Example Issuing CA 1. Issuer của chứng chỉ 0 trùng subject của chứng chỉ 1. Authority Key Identifier `DD:83:2B:3D...` của `www.pem` cũng trùng Subject Key Identifier của `issuing.pem`.
- **Mỗi mắt xích là một phép kiểm chữ ký.** `www.tbs` kiểm được bằng khóa của Issuing CA 1, `issuing.tbs` kiểm được bằng khóa của Example Root CA.
- **Root tự ký, và chữ ký đó không chứng minh gì.** `root.tbs` kiểm được bằng chính khóa nằm trong nó. Ai cũng tạo được một chứng chỉ tự ký mang tên Example Root CA. Root được tin vì nằm trong trust store của client, một quyết định của người quản trị hay của nhà phát hành hệ điều hành (mục 9). Server gửi kèm root vì vậy cũng không giúp gì.

Root CA giữ khóa riêng offline, thường trong HSM, và chỉ dùng nó để ký intermediate. Intermediate ký leaf hằng ngày. Intermediate bị lộ khóa thì thu hồi intermediate đó, không phải thay root trong mọi hệ điều hành. Thời hạn vì vậy giảm dần theo chuỗi: trong lab, root sống 10 năm, intermediate 5 năm, leaf 90 ngày.

Một chuỗi có thể có nhiều đường. Root mới thường được một root cũ ký thêm (cross-sign), để client chưa có root mới vẫn dựng được chuỗi. Ngày 30/9/2021, chứng chỉ cross-sign của Let's Encrypt dưới root DST Root CA X3 hết hạn. Client dùng OpenSSL 1.0.x báo lỗi dù đã tin root mới ISRG Root X1: nó đi theo các chứng chỉ server gửi tới root đã hết hạn, thay vì dừng ở ISRG Root X1.

## 4. Kiểm chứng chỉ

RFC 5280 mục 6 định nghĩa cách kiểm một chuỗi (path validation). Bỏ qua phần chính sách (certificate policy), client kiểm các điều kiện sau:

<div align="center">

| Bước | Điều kiện | Mã lỗi OpenSSL khi sai |
|:---|:---|:---|
| Dựng chuỗi | Đi được tới một root trong trust store | 20 `unable to get local issuer certificate`, 18 `self-signed certificate` |
| Chữ ký | Mỗi chứng chỉ kiểm được bằng khóa của chứng chỉ cha | 7 `certificate signature failure` |
| Thời hạn | Đồng hồ của client nằm giữa notBefore và notAfter | 10 `certificate has expired` |
| Vai trò CA | Chứng chỉ cha có `CA:TRUE` và `keyCertSign`, số CA bên dưới không vượt `pathlen` | 79 `invalid CA certificate`, 25 `path length constraint exceeded` |
| Mục đích | Leaf có `serverAuth` trong Extended Key Usage | 26 `unsupported certificate purpose` |
| Thu hồi | Không nằm trong CRL, nếu client có kiểm | 23 `certificate revoked` |
| Tên | Tên server nằm trong subjectAltName, do ứng dụng kiểm (mục 5) | 62 `hostname mismatch` |

</div>

Lab dưới đây có 12 ca. Ở mỗi ca, web server dùng một chứng chỉ khác hay một cấu hình khác, nhưng luôn với khóa của www.example.net. Trừ ca đầu, mỗi ca sai đúng một điều kiện. Laptop kết nối bằng `openssl s_client` để lấy lỗi đầu tiên mà OpenSSL tìm thấy, rồi tải trang bằng curl. Chứng chỉ hết hạn và CRL được tạo bằng `openssl ca`, vì lệnh này ký được với ngày trong quá khứ và có sổ ghi các chứng chỉ đã thu hồi.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. In each case the web
# server presents another certificate or chain, always for the key of
# www.example.net. The laptop connects with openssl s_client, which prints
# the first error OpenSSL finds, then fetches the page with curl. Each case
# but the first breaks one rule of certificate verification. Needs no root:
#   unshare --user --map-root-user --net --mount bash verify.sh
. ./office.sh
. ./tlsnet.sh
cd /run/tls
echo '<h1>Example</h1>' > index.html                # the server below serves the files of /run/tls
server_ext='basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth\nsubjectAltName=DNS:www.example.net\n'
ca_ext='basicConstraints=critical,CA:TRUE\nkeyUsage=critical,keyCertSign,cRLSign\n'
leaf() {                                      # leaf NAME ISSUER EXTENSIONS [SUBJECT]: a certificate for the key of www
    openssl req -new -key www.key -subj "${4:-/CN=www.example.net}" |
        openssl x509 -req -CA $2.pem -CAkey $2.key -CAcreateserial -days 90 -extfile <(printf "$3") -out $1.pem 2> /dev/null
}
serve() {                                     # serve CERT [CHAIN]: the web server with this certificate and chain
    ip netns exec web openssl s_server -accept 443 -WWW -quiet -cert $1.pem -key www.key \
        ${2:+-cert_chain $2.pem} > /dev/null 2>&1 &
    server=$!
    until ip netns exec web ss -ltn | grep -q ':443 '; do sleep 0.05; done
}
try() {                                       # try CASE [CA_FILE [CRL_FILE]]: the first error of s_client, then curl
    local ca=${2:-root.pem} verify status code=0
    verify=$(ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net \
        -CAfile $ca ${3:+-CRL $3 -crl_check} < /dev/null 2>&1 | sed -n '/^verify error/{s/.*num=\([0-9]*\).*/\1/p;q}')
    status=$(https https://www.example.net/index.html --cacert $ca ${3:+--crlfile $3} -sS -o /dev/null \
        -w '%{http_code}' 2> curl.err) || code=$?
    printf '%-24s verify %-3s ' "$1" ${verify:-0}
    [ $code = 0 ] && echo "HTTP $status" || echo "curl exit $code: $(sed -n 's/^curl: ([0-9]*) //p' curl.err)"
}

serve www issuing;    try "chain complete";    tls_stop
serve www;            try "no intermediate";   tls_stop
serve www issuing;    try "root not trusted" /etc/ssl/certs/ca-certificates.crt;   tls_stop

openssl req -x509 -new -key www.key -subj /CN=www.example.net -days 90 -addext subjectAltName=DNS:www.example.net -out self.pem
serve self;           try "self-signed";       tls_stop

# openssl ca can sign with dates in the past; it keeps its records in index.txt
printf '[ca]\ndefault_ca = issuing\n[issuing]\ndatabase = index.txt\nnew_certs_dir = .\nrand_serial = yes\n' > ca.cnf
printf 'default_md = sha256\npolicy = any\nunique_subject = no\ndefault_crl_days = 7\n[any]\ncommonName = supplied\n' >> ca.cnf
touch index.txt
openssl req -new -key www.key -subj /CN=www.example.net |
    openssl ca -batch -config ca.cnf -cert issuing.pem -keyfile issuing.key -in /dev/stdin -out old.pem -notext \
        -startdate 20250801000000Z -enddate 20251030000000Z -extfile <(printf "$server_ext") 2> /dev/null
serve old issuing;    try "expired 2025-10-30";   tls_stop
openssl x509 -in old.pem -outform DER | LC_ALL=C sed 's/251030000000Z/351030000000Z/' |
    openssl x509 -inform DER -out extended.pem                         # the same bytes, notAfter in 2035
serve extended issuing;    try "notAfter edited to 2035";    tls_stop

key shop
sign shop issuing "/CN=shop.example.net" 90 "${server_ext//www.example.net/shop.example.net}"
leaf forged shop "$server_ext"
cat shop.pem issuing.pem > shop_chain.pem
serve forged shop_chain;   try "issued by shop's key";   tls_stop

key sub
sign sub issuing "/C=US/O=Example Trust/CN=Example Sub CA" 365 "$ca_ext"
leaf deep sub "$server_ext"
cat sub.pem issuing.pem > sub_chain.pem
serve deep sub_chain;      try "CA below pathlen:0";     tls_stop

leaf client issuing "${server_ext/serverAuth/clientAuth}"
serve client issuing;      try "purpose clientAuth";     tls_stop

leaf other issuing "${server_ext//www.example.net/other.example.net}" /CN=other.example.net
serve other issuing;       try "for other.example.net";  tls_stop

openssl ca -config ca.cnf -cert issuing.pem -keyfile issuing.key -revoke www.pem -crl_reason keyCompromise 2> /dev/null
openssl ca -config ca.cnf -cert issuing.pem -keyfile issuing.key -gencrl -out crl.pem 2> /dev/null
serve www issuing;    try "revoked";    try "revoked, CRL given" root.pem crl.pem;    tls_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash verify.sh
# -> chain complete           verify 0   HTTP 200
# -> no intermediate          verify 20  curl exit 60: SSL certificate problem: unable to get local issuer certificate
# -> root not trusted         verify 20  curl exit 60: SSL certificate problem: unable to get local issuer certificate
# -> self-signed              verify 18  curl exit 60: SSL certificate problem: self-signed certificate
# -> expired 2025-10-30       verify 10  curl exit 60: SSL certificate problem: certificate has expired
# -> notAfter edited to 2035  verify 7   curl exit 35: error:06880006:asn1 encoding routines::EVP lib
# -> issued by shop's key     verify 79  curl exit 60: SSL certificate problem: invalid CA certificate
# -> CA below pathlen:0       verify 25  curl exit 60: SSL certificate problem: path length constraint exceeded
# -> purpose clientAuth       verify 26  curl exit 60: SSL certificate problem: unsupported certificate purpose
# -> for other.example.net    verify 0   curl exit 60: SSL: no alternative certificate subject name matches target host name 'www.example.net'
# -> revoked                  verify 0   HTTP 200
# -> revoked, CRL given       verify 23  curl exit 60: SSL certificate problem: certificate revoked
```

</details>

- **Thiếu intermediate và root lạ cho cùng một lỗi.** Cả hai đều là mã 20: client không tìm được chứng chỉ cha. Muốn biết là ca nào, xem chuỗi server gửi bằng `openssl s_client` như ở mục 2: thiếu intermediate thì chỉ có chứng chỉ 0. Trình duyệt thường vẫn chạy với server thiếu intermediate. Firefox nạp sẵn các intermediate công khai, còn Chrome tự tải intermediate theo URL trong Authority Information Access. curl, Python hay ứng dụng Android thì không, nên lỗi này thường chỉ lộ ra ở đó.
- **Chứng chỉ tự ký là leaf không có cha (mã 18).** Client chỉ chấp nhận nó khi chính nó nằm trong trust store.
- **Hết hạn tính theo đồng hồ của client.** Chứng chỉ ở ca thứ năm hết hạn ngày 30/10/2025 (mã 10). Thiết bị có đồng hồ sai, như đồng hồ quay về năm 2000 khi hết pin CMOS, sẽ thấy mọi chứng chỉ chưa có hiệu lực (`certificate is not yet valid`).
- **Không ai tự gia hạn được chứng chỉ.** Ca thứ sáu là chính chứng chỉ hết hạn đó, với notAfter sửa thành năm 2035 bằng `sed`. Thời hạn giờ hợp lệ, nhưng chữ ký không còn khớp (mã 7). curl 7.81 in lỗi ở ca này rất khó hiểu, một lỗi ASN.1 với mã thoát 35. Chỉ s_client nói đúng lý do.
- **Chỉ CA mới được ký chứng chỉ.** Ở ca thứ bảy, chủ của shop.example.net dùng khóa riêng ứng với chứng chỉ hợp lệ của mình để ký một chứng chỉ cho www.example.net. Chữ ký đúng và chuỗi tới root đầy đủ, nhưng chứng chỉ của shop có `CA:FALSE` (mã 79). Năm 2002, Internet Explorer không kiểm Basic Constraints, nên ai có chứng chỉ cho tên miền của mình đều giả được mọi website.
- **pathlen giới hạn số CA bên dưới.** Issuing CA 1 có `pathlen:0`, nên nó ký được leaf, nhưng CA do nó ký thì không được ký tiếp. Example Sub CA là một CA như vậy, nên leaf của Sub CA bị từ chối (mã 25).
- **Leaf phải đúng mục đích.** Chứng chỉ chỉ có `clientAuth` không dùng được cho server (mã 26). Chứng chỉ client ở mục 8 thì ngược lại.
- **Sai tên không phải lỗi của chuỗi.** OpenSSL báo chuỗi hợp lệ (mã 0), còn curl tự kiểm tên và từ chối (mục 5).
- **Thu hồi chỉ được kiểm khi client có CRL.** Chứng chỉ `www.pem` bị thu hồi với lý do keyCompromise, mà curl vẫn tải được trang. Chỉ khi đưa CRL cho curl bằng `--crlfile` mới có mã 23 (mục 6).

Mỗi lỗi trên làm client gửi alert rồi đóng kết nối, như ở [handshake.md](../handshake/handshake.md) mục 5. Tắt kiểm chứng chỉ cho hết lỗi, như `curl -k` hay `verify=False` của Python, thì kết nối vẫn mã hóa. Nhưng khi đó bất kỳ ai đứng giữa đường cũng giả được server.

## 5. Kiểm tên

Chuỗi hợp lệ chỉ cho biết một CA đã chứng thực khóa đó cho một tên nào đó. Client còn phải kiểm tên đó đúng là tên nó muốn kết nối. RFC 9525 (2023, thay RFC 6125) đặt ba quy tắc:

- Tên lấy từ subjectAltName: mục `DNS` cho tên miền, mục `IP Address` cho địa chỉ IP. Common Name trong subject không được dùng nữa.
- Tên miền được so không phân biệt chữ hoa và chữ thường.
- Wildcard `*` chỉ được là cả nhãn trái cùng, như `*.example.net`, và khớp đúng một nhãn.

Lab dưới đây cho web server dùng một chứng chỉ cho `DNS:*.example.net` và `IP:198.51.100.10`. Laptop tải trang sáu lần, mỗi lần với một tên hay địa chỉ khác, tất cả trỏ tới web server. Rồi server dùng một chứng chỉ không có subjectAltName, chỉ có CN là www.example.net. Cuối cùng, server dùng chứng chỉ của other.example.net, và laptop kiểm nó bằng `openssl s_client`, lần đầu không đưa tên, lần sau có đưa tên cần kiểm.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The web server presents
# a certificate for the names DNS:*.example.net and IP:198.51.100.10, and the
# laptop asks for the page under several names. Then a certificate without
# subjectAltName, only CN = www.example.net. Last, a certificate for
# other.example.net checked by openssl s_client without and with a host name
# to check. Needs no root:
#   unshare --user --map-root-user --net --mount bash names.sh
. ./office.sh
. ./tlsnet.sh
echo '<h1>Example</h1>' > /run/tls/htdocs/index.html
cd /run/tls
leaf() {                                      # leaf NAME EXTENSIONS [SUBJECT]: a certificate for the key of www
    openssl req -new -key www.key -subj "${3:-/CN=www.example.net}" |
        openssl x509 -req -CA issuing.pem -CAkey issuing.key -CAcreateserial -days 90 \
            -extfile <(printf "basicConstraints=critical,CA:FALSE\nextendedKeyUsage=serverAuth\n$2") -out $1.pem 2> /dev/null
}
get() {                                       # get HOST: fetch https://HOST/ from the laptop, HOST being the web server
    local code=0
    ip netns exec laptop curl -sS --cacert root.pem --resolve "$1:443:198.51.100.10" -o /dev/null \
        https://$1/index.html 2> curl.err || code=$?
    printf '%-20s %s\n' $1 "$([ $code = 0 ] && echo OK || sed -n 's/^curl: ([0-9]*) //p' curl.err)"
}
leaf wild 'subjectAltName=DNS:*.example.net,IP:198.51.100.10\n'
tls_server -cert /run/tls/wild.pem
echo "== DNS:*.example.net, IP Address:198.51.100.10"
for host in www.example.net shop.example.net WWW.Example.NET example.net a.shop.example.net 198.51.100.10; do
    get $host
done
tls_stop
leaf cn ''
tls_server -cert /run/tls/cn.pem
echo "== no subjectAltName, CN = www.example.net"
get www.example.net
tls_stop
leaf other 'subjectAltName=DNS:other.example.net\n' /CN=other.example.net
tls_server -cert /run/tls/other.pem
echo "== DNS:other.example.net, checked by openssl s_client"
for check in '' '-verify_hostname www.example.net'; do
    printf '%-34s %s\n' "${check:-no host name given}" "$(ip netns exec laptop openssl s_client -connect 198.51.100.10:443 \
        -servername www.example.net -CAfile root.pem $check < /dev/null 2> /dev/null | sed -n 's/^ *Verify return code: //p')"
done
tls_stop
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash names.sh
# -> == DNS:*.example.net, IP Address:198.51.100.10
# -> www.example.net      OK
# -> shop.example.net     OK
# -> WWW.Example.NET      OK
# -> example.net          SSL: no alternative certificate subject name matches target host name 'example.net'
# -> a.shop.example.net   SSL: no alternative certificate subject name matches target host name 'a.shop.example.net'
# -> 198.51.100.10        OK
# -> == no subjectAltName, CN = www.example.net
# -> www.example.net      OK
# -> == DNS:other.example.net, checked by openssl s_client
# -> no host name given                 0 (ok)
# -> -verify_hostname www.example.net   62 (hostname mismatch)
```

</details>

- **Wildcard khớp đúng một nhãn.** `*.example.net` khớp www và shop, kể cả khi viết hoa. Nó không khớp example.net, thiếu một nhãn, và a.shop.example.net, thừa một nhãn. Muốn phủ cả tên gốc thì ghi thêm `DNS:example.net`, như chứng chỉ của `tlsnet.sh`.
- **Địa chỉ IP cần mục IP riêng.** Tải theo 198.51.100.10 được nhờ mục `IP Address` trong subjectAltName. Ca hỏi bằng IP ở [handshake.md](../handshake/handshake.md) mục 5 thất bại vì chứng chỉ thiếu mục này.
- **curl vẫn dùng CN khi không có subjectAltName.** Chứng chỉ chỉ có CN được curl 7.81 chấp nhận. Chrome bỏ cách này từ bản 58 năm 2017, Firefox từ bản 48. Chứng chỉ như vậy chạy với curl nhưng lỗi trên trình duyệt.
- **OpenSSL không tự kiểm tên.** Không có `-verify_hostname`, s_client báo `0 (ok)` cho chứng chỉ của other.example.net. Có tên cần kiểm thì mới ra mã 62.

Ứng dụng gọi thẳng OpenSSL phải tự bật cả hai bước kiểm. Thiếu bước kiểm tên thì ai có chứng chỉ hợp lệ cho một tên miền bất kỳ cũng giả được server. Năm 2012, bài báo *The Most Dangerous Code in the World* tìm thấy lỗi này trong nhiều thư viện và ứng dụng thật. Bảng dưới là cách bật hai bước ở ba nơi hay gặp:

<div align="center">

| Thư viện | Kiểm chuỗi | Kiểm tên |
|:---|:---|:---|
| OpenSSL | Không dừng handshake khi chuỗi sai, trừ khi gọi `SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL)` | Không kiểm, trừ khi gọi `SSL_set1_host(ssl, "www.example.net")` |
| libcurl | Bật sẵn, `CURLOPT_SSL_VERIFYPEER` | Bật sẵn, `CURLOPT_SSL_VERIFYHOST` bằng 2 |
| Python `ssl` | Bật sẵn trong `ssl.create_default_context()` | Bật sẵn, `check_hostname` |

</div>

## 6. Thu hồi

Khi khóa riêng bị lộ hay chứng chỉ bị cấp sai, CA thu hồi (revoke) chứng chỉ trước khi nó hết hạn. Client chỉ biết điều đó nếu đi hỏi, theo một trong bốn cách:

<div align="center">

| Cách | Client làm gì | Hạn chế |
|:---|:---|:---|
| CRL (Certificate Revocation List) | Tải danh sách số serial đã bị thu hồi, có chữ ký của CA, từ URL trong CRL Distribution Points | Danh sách lớn dần, phải tải trước |
| OCSP (Online Certificate Status Protocol) | Hỏi OCSP responder của CA về đúng một chứng chỉ, ngay lúc kết nối | Thêm độ trễ, và CA biết client đang vào website nào |
| OCSP stapling | Server tự hỏi OCSP, rồi gửi kèm câu trả lời có chữ ký trong handshake | Client vẫn cho qua khi server không gửi kèm |
| Danh sách của trình duyệt | Trình duyệt tải định kỳ danh sách thu hồi do hãng trình duyệt tổng hợp: CRLSets của Chrome, CRLite của Firefox | Chỉ có trong trình duyệt |

</div>

Kiểm trực tuyến có một điểm yếu chung là soft-fail. Không hỏi được CA, như khi ở sau captive portal hay khi máy chủ của CA lỗi, thì client cho qua thay vì từ chối. Kẻ đứng giữa chặn được kết nối tới CA, nên cũng chặn được câu trả lời "đã thu hồi". Thu hồi kiểu này chỉ có tác dụng khi không có ai tấn công.

Ngành đã bỏ dần OCSP. CA không còn bắt buộc phải chạy OCSP. Let's Encrypt, CA phát hành nhiều chứng chỉ nhất, tắt OCSP ngày 6/8/2025 và chỉ còn CRL. Firefox dùng CRLite cho mọi người dùng desktop từ bản 137, và tắt OCSP với chứng chỉ DV từ bản 142. Chrome đã thôi kiểm trực tuyến từ 2012 để dùng CRLSets.

Ngoài trình duyệt, curl, OpenSSL và Python mặc định không kiểm thu hồi. Hai ca cuối của lab ở mục 4 cho thấy điều đó: chứng chỉ đã thu hồi vẫn tải được trang, cho tới khi curl được đưa CRL.

Vì thu hồi không đáng tin, cách thực tế để giới hạn thiệt hại là cho chứng chỉ sống ngắn. CA/Browser Forum (ballot SC-081) hạ thời hạn tối đa của chứng chỉ TLS công khai từ 398 ngày xuống 200 ngày từ 15/3/2026. Mức đó còn giảm xuống 100 ngày từ 15/3/2027, và 47 ngày từ 15/3/2029. Với thời hạn như vậy, việc gia hạn phải tự động bằng ACME (RFC 8555), như certbot làm với Let's Encrypt.

## 7. Certificate Transparency

Mọi CA trong trust store đều ký được chứng chỉ cho mọi tên miền. Năm 2011, CA DigiNotar bị xâm nhập và cấp một chứng chỉ giả cho `*.google.com`. Chứng chỉ đó được dùng để nghe lén khoảng 300 nghìn người dùng, gần như toàn bộ ở Iran. Kiểm chuỗi không giúp được, vì chứng chỉ giả hoàn toàn hợp lệ.

Certificate Transparency (CT, RFC 6962) không ngăn việc cấp sai, nhưng làm việc cấp sai không giấu được:

1. Trước khi phát hành, CA gửi một bản nháp của chứng chỉ (precertificate) lên vài CT log. Log là sổ công khai chỉ ghi thêm, xây trên cây Merkle, nên không ai xóa hay sửa được mục đã ghi.
2. Mỗi log trả về một SCT (Signed Certificate Timestamp), lời hứa có chữ ký rằng chứng chỉ sẽ có trong sổ.
3. CA nhúng các SCT vào chứng chỉ thật, trong extension CT Precertificate SCTs.
4. Trình duyệt kiểm SCT. Chrome đòi 2 SCT từ hai log khác nhau với chứng chỉ sống tối đa 180 ngày, và 3 SCT với chứng chỉ sống lâu hơn.
5. Chủ tên miền theo dõi các log, ví dụ qua crt.sh, và thấy ngay chứng chỉ lạ mang tên mình.

Chứng chỉ của lab không có SCT mà Chrome vẫn chấp nhận được, nếu root của lab được thêm vào trust store. Chrome chỉ đòi CT với chứng chỉ dưới root công khai, không đòi với root do người dùng hay doanh nghiệp tự thêm.

## 8. Chứng chỉ phía client

Trong mutual TLS (mTLS), server cũng đòi client chứng minh danh tính bằng chứng chỉ. Handshake có thêm ba thông điệp:

<div align="center">

| Thông điệp | Ai gửi | Nội dung | Chi tiết |
|:---|:---|:---|:---|
| CertificateRequest | server, sau EncryptedExtensions | Các CA mà server chấp nhận (extension `certificate_authorities`) và các thuật toán ký | [server-hello.md](../message/server-hello/server-hello.md) mục 7 |
| Certificate | client, trước Finished của client | Chuỗi chứng chỉ của client, có thể rỗng | [authentication.md](../message/authentication/authentication.md) mục 6.1 và 6.2 |
| CertificateVerify | client | Chữ ký lên transcript bằng khóa riêng của client | [authentication.md](../message/authentication/authentication.md) mục 6.1 |

</div>

Server kiểm chuỗi của client giống như client kiểm server ở mục 4, chỉ khác bước cuối. Không có tên để so, server dùng subject hay subjectAltName của client để biết đó là ai và cho phép làm gì.

Lab dưới đây cấp cho laptop một chứng chỉ của Example Issuing CA 1, với subject `O=Example Office, CN=laptop-17` và mục đích `clientAuth`. Web server đòi chứng chỉ client dưới Example Root CA. Nó từ chối kết nối khi client không có chứng chỉ hay chứng chỉ không qua được kiểm. `s_server -Verify 1` mặc định chỉ ghi lỗi chứng chỉ client vào log rồi vẫn cho kết nối, nên lab thêm `-verify_return_error`. Trang trạng thái của s_server (`-www`) in chứng chỉ client mà server nhận được.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The network of office.sh with the TLS of tlsnet.sh. The web server asks the
# client for a certificate under Example Root CA and refuses the connection
# when the client has none or the certificate does not verify. Its status
# page (s_server -www) shows the client certificate it received. The laptop
# gets a certificate for laptop-17 from Example Issuing CA 1 and connects
# four ways. Needs no root:
#   unshare --user --map-root-user --net --mount bash mtls.sh
. ./office.sh
. ./tlsnet.sh
cd /run/tls
key laptop
sign laptop issuing "/O=Example Office/CN=laptop-17" 90 \
    'basicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=clientAuth\n'
cat laptop.pem issuing.pem > laptop_chain.pem
openssl req -x509 -new -key laptop.key -subj /CN=laptop-17 -days 90 -out laptop_self.pem
tls_server -www -Verify 1 -verify_return_error -CAfile /run/tls/root.pem
echo "== what the server asks for"
ip netns exec laptop openssl s_client -connect 198.51.100.10:443 -servername www.example.net -CAfile root.pem \
    < /dev/null 2> /dev/null | sed -n '/^Acceptable client certificate CA names/,/^[A-Z][a-z]* [A-Z]/p' | sed '$d'
try() {                                       # try CASE [CURL_OPTIONS]: fetch the status page of the server
    local code=0
    https https://www.example.net/ -sS -o page.html "${@:2}" 2> curl.err || code=$?
    printf '%-28s %s\n' "$1" "$([ $code = 0 ] && echo "HTTP 200, the server got $(grep -o 'Subject: .*' page.html)" ||
        echo "curl exit $code: $(sed -n 's/^curl: ([0-9]*) //p' curl.err)")"
}
echo "== connections"
try "no certificate"
try "laptop-17 without its chain" --cert laptop.pem --key laptop.key
try "laptop-17 with its chain" --cert laptop_chain.pem --key laptop.key
try "laptop-17, self-signed" --cert laptop_self.pem --key laptop.key
```

</details>

<details>
<summary>Output</summary>

```bash
unshare --user --map-root-user --net --mount bash mtls.sh
# -> == what the server asks for
# -> Acceptable client certificate CA names
# -> C = US, O = Example Trust, CN = Example Root CA
# -> == connections
# -> no certificate               curl exit 56: OpenSSL SSL_read: error:0A00045C:SSL routines::tlsv13 alert certificate required, errno 0
# -> laptop-17 without its chain  curl exit 56: OpenSSL SSL_read: error:0A000418:SSL routines::tlsv1 alert unknown ca, errno 0
# -> laptop-17 with its chain     HTTP 200, the server got Subject: O=Example Office, CN=laptop-17
# -> laptop-17, self-signed       curl exit 56: OpenSSL SSL_read: error:0A000418:SSL routines::tlsv1 alert unknown ca, errno 0
```

</details>

- **Server nói trước nó chấp nhận CA nào.** CertificateRequest liệt kê Example Root CA. Client có nhiều chứng chỉ dùng danh sách này để chọn chứng chỉ gửi đi.
- **Lỗi tới sau khi client tưởng đã xong.** Trong TLS 1.3, client gửi Certificate, CertificateVerify và Finished liền một lúc, rồi coi handshake đã xong. Server kiểm sau đó và trả alert `certificate_required` hay `unknown_ca`. curl vì vậy báo lỗi ở lần đọc đầu tiên, với mã thoát 56 chứ không phải 35 như lỗi trong handshake.
- **Client cũng phải gửi intermediate.** Server chỉ tin root, nên laptop-17 chỉ gửi chứng chỉ của nó thì bị từ chối, như server thiếu intermediate ở mục 4. Gửi cả chuỗi thì server nhận được `O=Example Office, CN=laptop-17`.
- **Chứng chỉ tự ký bị từ chối** với cùng alert `unknown_ca`.

mTLS hay dùng giữa các dịch vụ nội bộ, như trong service mesh hay với API server của Kubernetes. Nó cũng dùng cho thiết bị IoT, nơi mỗi thiết bị có một chứng chỉ riêng. Ở nginx, `ssl_verify_client on` cùng `ssl_client_certificate` bật cách kiểm này.

## 9. Trust store

Trust store là tập root mà một chương trình tin. Trên Ubuntu, package ca-certificates lấy danh sách root của Mozilla và gộp thành một file. Nhưng không phải chương trình nào cũng đọc file đó. Lệnh dưới đây so các trust store trên cùng một máy Ubuntu 22.04:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# The trust stores of Ubuntu 22.04: the bundle of the ca-certificates package,
# which OpenSSL, curl and Python read; the Java keystore, which a hook run by
# update-ca-certificates rebuilds from the same roots; and the roots compiled
# into Node.js. Then the roots that only one of the bundle and Node.js has.
#   bash store.sh
bundle=/etc/ssl/certs/ca-certificates.crt
subjects() { openssl crl2pkcs7 -nocrl -certfile $1 | openssl pkcs7 -print_certs -noout | sed -n 's/^subject=//p' | LC_ALL=C sort; }
node -e 'for (const c of require("tls").rootCertificates) console.log(c)' > node_roots.pem
echo "ca-certificates $(dpkg-query -W -f '${Version}' ca-certificates): $(grep -c 'BEGIN CERTIFICATE' $bundle) roots in $bundle"
echo "openssl: $(openssl version -d), certs is a link to $(readlink /usr/lib/ssl/certs)"
echo "python3 ssl: $(python3 -c 'import ssl; print(ssl.get_default_verify_paths().openssl_capath)')"
echo "python3 certifi of Ubuntu: $(python3 -c 'import certifi; print(certifi.where())')"
echo "java cacerts: $(keytool -list -cacerts -storepass changeit 2> /dev/null | grep -c trustedCertEntry) roots"
echo "hooks of update-ca-certificates: $(ls /etc/ca-certificates/update.d)"
echo "node $(node --version): $(grep -c 'BEGIN CERTIFICATE' node_roots.pem) roots built in"
echo "== only in the Ubuntu bundle"
LC_ALL=C comm -23 <(subjects $bundle) <(subjects node_roots.pem)
echo "== only in Node.js"
LC_ALL=C comm -13 <(subjects $bundle) <(subjects node_roots.pem)
```

</details>

<details>
<summary>Output</summary>

```bash
bash store.sh
# -> ca-certificates 20260816ubuntu0.22.04.2: 120 roots in /etc/ssl/certs/ca-certificates.crt
# -> openssl: OPENSSLDIR: "/usr/lib/ssl", certs is a link to /etc/ssl/certs
# -> python3 ssl: /usr/lib/ssl/certs
# -> python3 certifi of Ubuntu: /etc/ssl/certs/ca-certificates.crt
# -> java cacerts: 120 roots
# -> hooks of update-ca-certificates: jks-keystore
# -> node v22.23.4: 116 roots built in
# -> == only in the Ubuntu bundle
# -> C = JP, O = "SECOM Trust Systems Co., Ltd.", CN = SECOM TLS ECC Root CA 2024
# -> C = JP, O = "SECOM Trust Systems Co., Ltd.", CN = SECOM TLS RSA Root CA 2024
# -> C = SE, O = Telia Company AB, CN = Telia EC TLS Root CA v3
# -> C = SE, O = Telia Company AB, CN = Telia RSA TLS Root CA v3
# -> C = US, OU = emSign PKI, O = eMudhra Inc, CN = emSign ECC Root CA - C3
# -> C = US, OU = emSign PKI, O = eMudhra Inc, CN = emSign Root CA - C1
# -> == only in Node.js
# -> C = TW, O = "Chunghwa Telecom Co., Ltd.", OU = ePKI Root Certification Authority
# -> CN = Atos TrustedRoot 2011, O = Atos, C = DE
```

</details>

- **OpenSSL, curl và Python đọc cùng 120 root.** Thư mục `/usr/lib/ssl/certs` của OpenSSL là link tới `/etc/ssl/certs`. Package python3-certifi của Ubuntu cũng trỏ về file bundle này.
- **Java có keystore riêng, nhưng được dựng lại từ cùng các root.** `update-ca-certificates` chạy hook `jks-keystore` của package ca-certificates-java mỗi lần danh sách root thay đổi, nên Java cũng có 120 root.
- **Node.js mang 116 root biên dịch sẵn.** Node 22.23.4 thiếu 6 root mà bundle của Ubuntu có, như SECOM TLS RSA Root CA 2024, và có 2 root mà bundle không có. Website có chứng chỉ dưới một trong 6 root đó chạy được với curl nhưng lỗi với Node, trừ khi Node chạy với `--use-system-ca`.

Một root riêng, như root của CA nội bộ hay của proxy kiểm tra TLS trong công ty, phải được thêm vào từng trust store:

<div align="center">

| Chương trình | Cách thêm root |
|:---|:---|
| OpenSSL, curl, Python `ssl`, Java của Ubuntu | Chép file `.crt` dạng PEM vào `/usr/local/share/ca-certificates/`, rồi chạy `sudo update-ca-certificates` |
| Node.js | Biến môi trường `NODE_EXTRA_CA_CERTS=root.pem`, hay chạy với `--use-system-ca` sau khi thêm vào hệ thống |
| Python requests với certifi cài bằng pip | Biến môi trường `REQUESTS_CA_BUNDLE`, vì certifi cài bằng pip có bundle riêng |
| Một lệnh curl | `--cacert root.pem`, như các lab ở đây |

</div>

## 10. Sai lầm thường gặp

1. **Server không gửi intermediate.** Trình duyệt vẫn chạy, còn curl và ứng dụng báo `unable to get local issuer certificate` (mục 4).
2. **Tắt kiểm chứng chỉ cho chạy được.** `curl -k` hay `verify=False` giữ mã hóa nhưng bỏ xác thực, nên ai đứng giữa đường cũng giả được server (mục 4).
3. **Gọi OpenSSL mà không đặt tên cần kiểm.** Chứng chỉ hợp lệ của bất kỳ tên miền nào cũng qua (mục 5).
4. **Chứng chỉ chỉ có CN.** curl chấp nhận nhưng trình duyệt từ chối. Tên phải nằm trong subjectAltName (mục 5).
5. **Dùng `*.example.net` cho example.net hay a.b.example.net.** Wildcard chỉ khớp đúng một nhãn (mục 5).
6. **Tin rằng thu hồi sẽ bảo vệ.** curl và OpenSSL không kiểm, còn kiểm trực tuyến thì soft-fail (mục 6).
7. **Gia hạn chứng chỉ bằng tay.** Thời hạn tối đa đã là 200 ngày, và sẽ xuống 47 ngày (mục 6).
8. **Thêm root nội bộ rồi nghĩ mọi chương trình đều thấy.** Node.js và certifi cài bằng pip có trust store riêng (mục 9).
9. **Quên đồng hồ của thiết bị.** Đồng hồ sai làm mọi chứng chỉ thành hết hạn hay chưa có hiệu lực (mục 4).

## 11. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Xem chuỗi server gửi | `openssl s_client -connect host:443 -servername host -showcerts` |
| Xem các trường của chứng chỉ | `openssl x509 -in c.pem -noout -text` |
| Xem cấu trúc DER | `openssl asn1parse -i -in c.pem` |
| Kiểm chuỗi và tên không cần mạng | `openssl verify -CAfile root.pem -untrusted inter.pem -verify_hostname host leaf.pem` |
| Kiểm thu hồi bằng CRL | `curl --crlfile crl.pem`, `openssl verify -crl_check -CRLfile crl.pem` |
| Tạo chứng chỉ tự ký có tên đúng chỗ | `openssl req -x509 -new -key k.pem -subj /CN=host -addext subjectAltName=DNS:host` |
| Gửi chứng chỉ client kèm chuỗi | `curl --cert chain.pem --key key.pem` |
| Thêm root trên Ubuntu | chép vào `/usr/local/share/ca-certificates/`, chạy `update-ca-certificates` |
| Tìm chứng chỉ đã cấp cho một tên miền | `https://crt.sh/?q=example.net` |

</div>

<div align="center">

| Mã | Thông báo | Nguyên nhân thường gặp |
|---:|:---|:---|
| 20 | `unable to get local issuer certificate` | Thiếu intermediate, hay root không có trong trust store |
| 18 | `self-signed certificate` | Chứng chỉ tự ký |
| 10 | `certificate has expired` | Hết hạn, hay đồng hồ của client sai |
| 7 | `certificate signature failure` | Chứng chỉ bị sửa |
| 79 | `invalid CA certificate` | Chứng chỉ không phải CA nằm ở vị trí CA |
| 25 | `path length constraint exceeded` | Quá nhiều CA dưới một CA có pathlen |
| 26 | `unsupported certificate purpose` | Thiếu `serverAuth` hay `clientAuth` |
| 23 | `certificate revoked` | Đã thu hồi, chỉ báo khi client có kiểm |
| 62 | `hostname mismatch` | Sai tên, chỉ báo khi đã đặt tên cần kiểm |

</div>

- Server gửi leaf và intermediate, còn root có sẵn ở client.
- Tên được kiểm theo subjectAltName, và wildcard chỉ khớp một nhãn.
- curl kiểm cả chuỗi lẫn tên mặc định, còn OpenSSL thì không tự kiểm bước nào.
- Ngoài trình duyệt, gần như không ai kiểm thu hồi. Thời hạn ngắn mới là cách giới hạn thiệt hại khi lộ khóa.

## 12. Nguồn tham khảo

- D. Cooper và cộng sự, RFC 5280, *Internet X.509 Public Key Infrastructure Certificate and Certificate Revocation List (CRL) Profile*, 2008, mục 4 về cấu trúc và extension, mục 6 về kiểm chuỗi. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc5280)
- P. Saint-Andre, R. Salz, RFC 9525, *Service Identity in TLS*, 2023. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc9525)
- E. Rescorla, RFC 8446, *The Transport Layer Security (TLS) Protocol Version 1.3*, 2018, mục 4.3.2 về CertificateRequest và mục 4.4.2 về Certificate. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8446)
- S. Santesson và cộng sự, RFC 6960, *X.509 Internet Public Key Infrastructure Online Certificate Status Protocol - OCSP*, 2013. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6960)
- B. Laurie, A. Langley, E. Kasper, RFC 6962, *Certificate Transparency*, 2013. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc6962)
- R. Barnes và cộng sự, RFC 8555, *Automatic Certificate Management Environment (ACME)*, 2019. [rfc-editor.org](https://www.rfc-editor.org/rfc/rfc8555)
- CA/Browser Forum, [Ballot SC-081v3](https://cabforum.org/2025/04/11/ballot-sc081v3-introduce-schedule-of-reducing-validity-and-data-reuse-periods/), 2025, lịch giảm thời hạn chứng chỉ.
- Let's Encrypt, [OCSP Service Has Reached End of Life](https://letsencrypt.org/2025/08/06/ocsp-service-has-reached-end-of-life/), 2025, và [DST Root CA X3 Expiration](https://letsencrypt.org/docs/dst-root-ca-x3-expiration-september-2021/), 2021.
- Mozilla, [CRLite: Fast, private, and comprehensive certificate revocation checking in Firefox](https://hacks.mozilla.org/2025/08/crlite-fast-private-and-comprehensive-certificate-revocation-checking-in-firefox/), 2025, và [Preloading Intermediate CA Certificates into Firefox](https://blog.mozilla.org/security/2020/11/13/preloading-intermediate-ca-certificates-into-firefox/), 2020.
- A. Langley, [Revocation checking and Chrome's CRL](https://www.imperialviolet.org/2012/02/05/crlsets.html), 2012, về soft-fail và CRLSets.
- Chromium, [Certificate Transparency](https://chromium.googlesource.com/chromium/src/+/HEAD/net/docs/certificate-transparency.md) và [CT policy của Chrome](https://googlechrome.github.io/CertificateTransparency/ct_policy.html), về số SCT và root tự thêm. [Intent to Remove: Support for commonName matching in certificates](https://groups.google.com/a/chromium.org/g/security-dev/c/IGT2fLJrAeo), 2017.
- M. Georgiev và cộng sự, [*The Most Dangerous Code in the World: Validating SSL Certificates in Non-Browser Software*](https://crypto.stanford.edu/~dabo/pubs/abstracts/ssl-client-bugs.html), ACM CCS 2012.
- M. Benham (Moxie Marlinspike), [*Internet Explorer SSL Vulnerability*](https://seclists.org/bugtraq/2002/Aug/111), Bugtraq, 2002.
- Fox-IT, [*Black Tulip: Report of the investigation into the DigiNotar Certificate Authority breach*](https://zoek.officielebekendmakingen.nl/blg-191225.pdf), 2012.
- OpenSSL, [openssl-verification-options(1)](https://www.openssl.org/docs/man3.0/man1/openssl-verification-options.html) về các mã lỗi, [SSL_set1_host(3)](https://www.openssl.org/docs/man3.0/man3/SSL_set1_host.html), [openssl-ca(1)](https://www.openssl.org/docs/man3.0/man1/openssl-ca.html), [openssl-s_server(1)](https://www.openssl.org/docs/man3.0/man1/openssl-s_server.html) về `-Verify` và `-verify_return_error`.
- curl, [SSL Certificate Verification](https://curl.se/docs/sslcerts.html). Node.js, [Command-line API](https://nodejs.org/api/cli.html) về `--use-system-ca` và `NODE_EXTRA_CA_CERTS`. nginx, [ngx_http_ssl_module](https://nginx.org/en/docs/http/ngx_http_ssl_module.html) về `ssl_verify_client`.
- Linux kernel v6.8, mã nguồn. [net/sched/sch_api.c](https://github.com/torvalds/linux/blob/v6.8/net/sched/sch_api.c) về việc `tc` tự nạp module của qdisc.
