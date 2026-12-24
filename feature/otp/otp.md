# OTP (One-Time Password)

> Tài liệu kỹ thuật về mật khẩu dùng một lần (One-Time Password) cùng hai thuật toán HOTP và TOTP, tổng hợp từ các nguồn
> chuẩn uy tín: **RFC 4226 (HOTP)**, **RFC 6238 (TOTP)**, **RFC 2104 (HMAC)**,
> **NIST SP 800-63B-4** và **OWASP**. Xem mục [Nguồn tham khảo](#nguồn-tham-khảo).

## Mục lục

1. [Tổng quan](#1-tổng-quan)
2. [Định nghĩa](#2-định-nghĩa)
3. [Phân loại OTP](#3-phân-loại-otp)
4. [HMAC](#4-hmac)
5. [HOTP (HMAC-based OTP)](#5-hotp-hmac-based-otp)
6. [TOTP (Time-based OTP)](#6-totp-time-based-otp)
7. [So sánh HOTP và TOTP](#7-so-sánh-hotp-và-totp)
8. [Provisioning và `otpauth://` URI](#8-provisioning-và-otpauth-uri)
9. [Triển khai thực tế](#9-triển-khai-thực-tế)
10. [Bảo mật & Best practices](#10-bảo-mật--best-practices)
11. [Hạn chế & phương án thay thế](#11-hạn-chế--phương-án-thay-thế)
12. [Ứng dụng & ví dụ sản phẩm](#12-ứng-dụng--ví-dụ-sản-phẩm)
13. [Câu hỏi thường gặp](#13-câu-hỏi-thường-gặp)
14. [Nguồn tham khảo](#nguồn-tham-khảo)

## 1. Tổng quan

| Khái niệm | Vai trò | Chuẩn |
|---|---|---|
| **OTP** | Khái niệm tổng quát: "mật khẩu dùng một lần" | — |
| **HOTP** | Thuật toán sinh OTP dựa trên **bộ đếm (counter)** | [RFC 4226](https://datatracker.ietf.org/doc/html/rfc4226) (2005) |
| **TOTP** | Thuật toán sinh OTP dựa trên **thời gian** | [RFC 6238](https://datatracker.ietf.org/doc/html/rfc6238) (2011) |

**Quan hệ cốt lõi:** OTP là khái niệm bao trùm. HOTP và TOTP là hai *thuật toán* cụ thể để
sinh ra mã OTP. Đặc biệt, **TOTP chính là HOTP** nhưng thay "bộ đếm" bằng "thời gian":

```
TOTP(K, T) = HOTP(K, T)   với   T = floor((thời_gian_hiện_tại - T0) / X)
```

Cả hai đều do liên minh **OATH (Initiative for Open Authentication)** chuẩn hóa và là nền
tảng của hầu hết app xác thực 2 lớp (Google Authenticator, Microsoft Authenticator, Authy, 1Password...).

## 2. Định nghĩa

**OTP (One-Time Password)** là mật khẩu chỉ có hiệu lực cho **một lần** đăng nhập hoặc một
giao dịch, sau đó hết giá trị.

### Lý do cần OTP

OTP khắc phục điểm yếu của mật khẩu tĩnh. Mật khẩu tĩnh (static password) có điểm yếu cố hữu:

- Bị lộ (phishing, rò rỉ database, keylogger) thì kẻ tấn công **tái sử dụng** được mãi.
- Bị nghe lén trên đường truyền (replay attack) thì dùng lại được.

OTP giải quyết điều này: kể cả khi mã bị lộ, nó **đã hết hạn** hoặc **đã bị tiêu thụ**, nên
giá trị với kẻ tấn công gần như bằng 0. Đây là lý do OTP là trụ cột của **xác thực đa yếu tố
(MFA / 2FA)** — thường đóng vai trò *"something you have"* (thứ bạn sở hữu: điện thoại, token).

### Ba yếu tố xác thực

| Yếu tố | Mô tả | Ví dụ |
|---|---|---|
| Something you **know** | Bạn biết | Mật khẩu, PIN |
| Something you **have** | Bạn sở hữu | **OTP token / app**, smartcard |
| Something you **are** | Bạn là | Vân tay, khuôn mặt |

OTP từ HOTP/TOTP thuộc nhóm *"something you have"* vì nó chứng minh bạn đang giữ thiết bị có
chứa secret key.

## 3. Phân loại OTP

Có thể phân loại OTP theo **cách sinh mã** và theo **kênh phân phối**.

### Theo thuật toán sinh mã

| Loại | Yếu tố thay đổi (moving factor) | Chuẩn |
|---|---|---|
| **HOTP** | Counter (sự kiện) | RFC 4226 |
| **TOTP** | Thời gian | RFC 6238 |
| **OCRA** | Challenge-Response | RFC 6287 |
| OTP ngẫu nhiên server-side | Server random rồi lưu lại | (không chuẩn hóa) |

> ⚠️ **Lưu ý:** Mã OTP gửi qua **SMS / Email** thường **không** dùng thuật toán HOTP/TOTP.
> Server chỉ random ra một chuỗi số, lưu vào DB kèm thời hạn, rồi so khớp. Nó là "OTP" theo
> nghĩa khái niệm, nhưng không phải HOTP/TOTP về mặt kỹ thuật.

### Theo kênh phân phối

- **Hardware token** — thiết bị vật lý hiển thị mã (RSA SecurID, Feitian, YubiKey OATH).
- **Software token (app)** — Google/Microsoft Authenticator, Authy, 1Password.
- **SMS / Email** — server gửi mã qua tin nhắn/email (xem cảnh báo bảo mật ở [mục 10](#10-bảo-mật--best-practices)).
- **Push-based** — không hẳn là OTP nhưng cùng mục đích (Duo Push, Microsoft Authenticator push).

## 4. HMAC

Cả HOTP và TOTP đều xây trên **HMAC** (Hash-based Message Authentication Code), định nghĩa
trong [RFC 2104](https://datatracker.ietf.org/doc/html/rfc2104).

HMAC tạo ra một "mã xác thực" từ một **khóa bí mật (K)** và một **thông điệp (message)**:

```
HMAC(K, m) = H( (K ⊕ opad) ‖ H( (K ⊕ ipad) ‖ m ) )
```

Trong đó `H` là hàm băm (SHA-1, SHA-256, SHA-512...). Điểm mấu chốt: chỉ ai biết `K` mới tính
được giá trị HMAC đúng. HOTP/TOTP lợi dụng điều này: server và token cùng giữ một `K`, nên cả
hai tính ra cùng một dãy mã OTP mà không cần truyền secret qua mạng trong lúc xác thực.

- **HOTP** dùng `message = counter`.
- **TOTP** dùng `message = time step`.

## 5. HOTP (HMAC-based OTP)

> **RFC 4226** — *HOTP: An HMAC-Based One-Time Password Algorithm*.
> Tác giả: D. M'Raihi, M. Bellare, F. Hoornaert, D. Naccache, O. Ranen. Status: Informational,
> tháng 12/2005.

### 5.1. Công thức

```
HOTP(K, C) = Truncate( HMAC-SHA-1(K, C) )
```

| Ký hiệu | Ý nghĩa | Ràng buộc theo RFC |
|---|---|---|
| `K` | Khóa bí mật chia sẻ (shared secret) | **Tối thiểu 128 bit**, **khuyến nghị 160 bit** |
| `C` | Bộ đếm 8 byte (counter), đồng bộ giữa client & server | Tăng 1 sau mỗi lần sinh mã |
| `Truncate` | Hàm rút gọn để ra mã thập phân ngắn | xem Dynamic Truncation |

RFC 4226 chỉ quy định dùng **HMAC-SHA-1**, cho ra chuỗi băm 20 byte (160 bit).

### 5.2. Dynamic Truncation (DT)

Vấn đề: HMAC-SHA-1 ra 20 byte — quá dài để con người gõ. Cần rút thành 6–8 chữ số. RFC dùng
kỹ thuật **Dynamic Truncation**: lấy 4 bit cuối làm "offset" để chọn ngẫu nhiên 4 byte trong
chuỗi băm (nên mã trải đều, khó đoán hơn cắt cố định).

**Bước 1 — tính HMAC:**
```
HS = HMAC-SHA-1(K, C)        // HS là chuỗi 20 byte: HS[0]..HS[19]
```

**Bước 2 — dynamic truncation:**
```
Offset    = 4 bit thấp của HS[19]          // giá trị 0..15
P         = HS[Offset] HS[Offset+1] HS[Offset+2] HS[Offset+3]   // lấy 4 byte
Sbits     = 31 bit cuối của P              // bỏ bit cao nhất
```

> **Vì sao bỏ bit cao nhất (chỉ lấy 31 bit)?** RFC nêu rõ: *"để tránh nhầm lẫn giữa phép modulo
> có dấu và không dấu (signed vs. unsigned)"* trên các nền tảng/ngôn ngữ khác nhau.

**Bước 3 — quy về số thập phân:**
```
Snum = StToNum(Sbits)        // chuyển 31 bit thành số nguyên (0 .. 2^31 - 1)
D    = Snum mod 10^Digit     // Digit = số chữ số mong muốn (vd 6)
```

→ Với `Digit = 6`, mã HOTP = `Snum mod 1_000_000`, là số trong khoảng `000000..999999`.

> RFC: *"Implementations MUST extract a 6-digit code at a minimum"* — tối thiểu 6 chữ số, có
> thể 7 hoặc 8.

### 5.3. Test vector (RFC 4226, Appendix D)

Với secret ASCII `"12345678901234567890"`:

| Counter `C` | HOTP (6 chữ số) |
|---|---|
| 0 | `755224` |
| 1 | `287082` |
| 2 | `359152` |
| 3 | `969429` |
| 4 | `338314` |

Đây là bộ test vector chính thức để kiểm chứng cài đặt HOTP của bạn có đúng không.

### 5.4. Đồng bộ counter & cửa sổ look-ahead

Vấn đề lớn nhất của HOTP: **client và server phải đồng bộ counter**. Người dùng có thể bấm
sinh mã nhiều lần mà không dùng (token "đi trước" server) → counter lệch.

**Giải pháp (RFC 4226):** server áp dụng **resynchronization window** với tham số `s`:

- Khi nhận mã, server thử tính `s` giá trị HOTP kế tiếp (`C+1, C+2, ..., C+s`).
- Nếu khớp một trong số đó, chấp nhận và **nhảy counter** server lên đúng vị trí.
- `s` phải **nhỏ** — vì cửa sổ càng rộng, không gian thử của kẻ tấn công càng lớn.

### 5.5. Chống brute-force (throttling)

Vì mã chỉ 6 chữ số (1 triệu khả năng), RFC khuyến nghị tham số **throttling `T`**: giới hạn số
lần thử sai. Sau `T` lần thất bại thì khóa hoặc bắt chờ. Đây là biện pháp bắt buộc trên thực tế.

## 6. TOTP (Time-based OTP)

> **RFC 6238** — *TOTP: Time-Based One-Time Password Algorithm*.
> Tác giả: D. M'Raihi, S. Machani, M. Pei, J. Rydell. Status: Informational, tháng 5/2011.

TOTP là **phần mở rộng của HOTP**: thay vì counter sự kiện, dùng "số bước thời gian" làm
moving factor. Nhờ vậy mã **tự đổi theo thời gian** và **không cần đồng bộ counter**.

### 6.1. Công thức

```
TOTP(K, T) = HOTP(K, T)

T = floor( (Current_Unix_Time - T0) / X )
```

| Tham số | Ý nghĩa | Mặc định |
|---|---|---|
| `T0` | Mốc thời gian khởi đầu | `0` (Unix epoch) |
| `X` | Độ dài một bước thời gian (time step) | `30` giây |
| `T` | Số bước thời gian đã trôi qua kể từ `T0` | (tính ra) |

> RFC: *"we RECOMMEND a default time-step size of 30 seconds... là điểm cân bằng giữa bảo mật
> và trải nghiệm."* Đây chính là lý do mã trong Google Authenticator **nhảy mỗi 30 giây**.

**Ví dụ:** Unix time = `1_700_000_000`, `T0=0`, `X=30` → `T = floor(1700000000 / 30) = 56_666_666`.
Server và client cùng tính `T` này (nếu đồng hồ khớp) nên ra cùng một mã.

### 6.2. Hàm băm được phép

Khác HOTP (chỉ SHA-1), TOTP cho phép:

- **HMAC-SHA-1** (mặc định / baseline)
- **HMAC-SHA-256** (tùy chọn)
- **HMAC-SHA-512** (tùy chọn)

### 6.3. Xử lý lệch đồng hồ (clock drift)

Vì đồng hồ client/server không bao giờ khớp tuyệt đối, validator chấp nhận mã của **vài bước
thời gian liền kề** (thường ±1 bước):

- Người dùng gõ mã ở giây cuối của bước thì gửi lên đã sang bước sau → cần chấp nhận bước trước.
- RFC khuyến nghị cho phép **tối đa một bước thời gian** làm độ trễ mạng (`±1` step = cửa sổ ~90 giây).
- Cửa sổ càng rộng càng tiện nhưng càng giảm an toàn → cân nhắc, thường để `±1`.

Server cũng có thể **ghi lại độ lệch** của từng thiết bị để hiệu chỉnh các lần sau.

### 6.4. Test vector (RFC 6238, Appendix B)

Secret ASCII `"12345678901234567890"` (SHA-1), `X = 30s`, 8 chữ số:

| Unix time | `T` (hex) | TOTP (8 chữ số) |
|---|---|---|
| 59 | `0000000000000001` | `94287082` |
| 1111111109 | `00000000023523EC` | `07081804` |
| 1111111111 | `00000000023523ED` | `14050471` |
| 1234567890 | `000000000273EF07` | `89005924` |
| 2000000000 | `0000000003F940AA` | `69279037` |

## 7. So sánh HOTP và TOTP

| Tiêu chí | **HOTP** (RFC 4226) | **TOTP** (RFC 6238) |
|---|---|---|
| Moving factor | Counter (sự kiện) | Thời gian (time step) |
| Mã đổi khi | Mỗi lần sinh mã | Mỗi `X` giây (mặc định 30s) |
| Tự hết hạn | ❌ Không — mã "treo" tới khi dùng | ✅ Có — hết hạn sau ~30s |
| Cần đồng bộ | **Counter** (dễ lệch, cần look-ahead window) | **Đồng hồ** (dễ giữ khớp qua NTP) |
| Hàm băm | HMAC-SHA-1 | SHA-1 / SHA-256 / SHA-512 |
| Cửa sổ chấp nhận | `s` mã kế tiếp (look-ahead) | `±n` bước thời gian (clock drift) |
| Cần nguồn thời gian | ❌ Không → hợp token rẻ, không pin | ✅ Có → thiết bị phải biết giờ |
| Rủi ro chính | Mã không hết hạn; counter lệch | Lệch đồng hồ; cửa sổ thời gian |
| Phổ biến | Token cứng event-based, môi trường offline | **Đa số 2FA web/app hiện nay** |

**Quy tắc chọn nhanh:**

- ✅ **Có đồng hồ đáng tin** (điện thoại, server đồng bộ NTP) → **TOTP**.
- ✅ **Không có đồng hồ** (token cứng giá rẻ, không pin, offline) → **HOTP**.

> **HOTP có dùng độc lập không?** Có. HOTP **không chỉ là một bước của TOTP**. Tuy về thuật
> toán TOTP gọi vào lõi HOTP, nhưng HOTP là chuẩn hoàn chỉnh, được dùng độc lập cho **token
> phần cứng không có đồng hồ thời gian thực** (xem [mục 12](#12-ứng-dụng--ví-dụ-sản-phẩm)).

## 8. Provisioning và `otpauth://` URI

Để TOTP/HOTP hoạt động, client và server phải cùng giữ secret `K`. Quy trình "đăng ký" thiết bị
(enrollment) thường qua **mã QR**.

### 8.1. Định dạng Key URI

Key URI là chuẩn de facto của Google Authenticator.

```
otpauth://TYPE/LABEL?PARAMETERS
```

| Thành phần | Mô tả |
|---|---|
| `TYPE` | `totp` (mặc định) hoặc `hotp` |
| `LABEL` | `issuer:accountname`, vd `Example:alice@google.com` |
| `secret` | **(bắt buộc)** secret mã hóa **Base32** (RFC 4648), bỏ padding |
| `issuer` | **(rất nên có)** tên dịch vụ, URL-encode |
| `algorithm` | `SHA1` (mặc định), `SHA256`, `SHA512` |
| `digits` | `6` (mặc định) hoặc `8` |
| `period` | (chỉ TOTP) độ dài bước thời gian, mặc định `30` |
| `counter` | (**bắt buộc với HOTP**) giá trị counter khởi đầu |

### 8.2. Ví dụ

**TOTP:**
```
otpauth://totp/Example:alice@google.com?secret=JBSWY3DPEHPK3PXP&issuer=Example&algorithm=SHA1&digits=6&period=30
```

**HOTP:**
```
otpauth://hotp/Example:alice@google.com?secret=JBSWY3DPEHPK3PXP&issuer=Example&counter=0
```

> Server tạo secret ngẫu nhiên → render thành URI trên → vẽ QR code → app quét QR để lưu
> secret. `JBSWY3DPEHPK3PXP` là secret đã được mã hóa Base32.

## 9. Triển khai thực tế

### 9.1. Luồng đăng ký (enrollment)

```
1. Server sinh secret ngẫu nhiên (≥ 128 bit, dùng CSPRNG).
2. Lưu secret vào DB ở dạng MÃ HÓA (encrypted at rest).
3. Render secret thành otpauth:// URI và mã QR.
4. Người dùng quét QR bằng app authenticator.
5. Người dùng nhập 1 mã để xác nhận đã đồng bộ thành công.
6. (Khuyến nghị) Phát recovery codes phòng mất thiết bị.
```

### 9.2. Luồng xác thực (verification)

```
1. Người dùng nhập username + password (yếu tố 1).
2. Hệ thống yêu cầu mã OTP (yếu tố 2).
3. Server tự tính TOTP từ secret + thời gian hiện tại (kèm cửa sổ ±1 step).
4. So khớp (constant-time compare) với mã người dùng nhập.
5. Chống replay: từ chối mã đã dùng trong cùng time step.
6. Áp dụng rate limiting / lockout sau N lần sai.
```

### 9.3. Thư viện theo ngôn ngữ

| Ngôn ngữ | Thư viện gợi ý |
|---|---|
| Python | `pyotp` |
| Node.js | `otplib`, `speakeasy` |
| Go | `github.com/pquerna/otp` |
| Java | `java-otp`, Bouncy Castle |
| PHP | `spomky-labs/otphp` |
| .NET | `Otp.NET` |
| Rust | `totp-rs` |

### 9.4. Ví dụ code (Python / `pyotp`)

```python
import pyotp

# --- Đăng ký ---
secret = pyotp.random_base32()          # sinh secret Base32 (lưu DB ở dạng mã hóa)
totp = pyotp.TOTP(secret)               # mặc định SHA1, 6 digits, period 30s

# Tạo URI để vẽ QR cho app authenticator
uri = totp.provisioning_uri(
    name="alice@example.com",
    issuer_name="MyApp",
)
print(uri)
# otpauth://totp/MyApp:alice@example.com?secret=...&issuer=MyApp

# --- Xác thực ---
code = input("Nhập mã 6 số: ")
# valid_window=1 → chấp nhận thêm ±1 bước thời gian để bù lệch đồng hồ
if totp.verify(code, valid_window=1):
    print("OK")
else:
    print("Sai mã")

# --- HOTP (event-based) ---
hotp = pyotp.HOTP(secret)
print(hotp.at(0))            # mã ứng với counter = 0
print(hotp.verify("755224", 0))
```

## 10. Bảo mật & Best practices

### 10.1. Lưu trữ secret

- **Sinh secret bằng CSPRNG** (cryptographically secure RNG), tối thiểu 128 bit, nên 160 bit.
- **Mã hóa secret khi lưu** (encrypted at rest) — dùng KMS/HSM hoặc khóa quản lý riêng. Lộ DB
  secret = lộ toàn bộ khả năng sinh OTP của mọi user.
- Không log secret, không đưa secret ra client sau khi enrollment.

### 10.2. Chống tấn công

| Tấn công | Biện pháp |
|---|---|
| **Brute-force** (6 số = 10⁶) | Rate limiting + lockout (throttling `T` của RFC 4226) |
| **Replay** (dùng lại mã vừa bắt được) | Từ chối mã đã dùng trong cùng/ gần time step; lưu "last used" |
| **Timing attack** khi so khớp | Dùng **constant-time comparison** |
| **Phishing real-time / MITM** | TOTP/HOTP **vẫn bị phish** → cân nhắc FIDO2/WebAuthn ([mục 11](#11-hạn-chế--phương-án-thay-thế)) |
| **SIM swap** (với SMS OTP) | Tránh SMS OTP; ưu tiên TOTP app hoặc khóa phần cứng |

### 10.3. Cửa sổ thời gian (TOTP)

- Giữ cửa sổ hẹp (`±1` step ≈ 90 giây). Rộng hơn = tiện hơn nhưng giảm an toàn.
- Đồng bộ đồng hồ server qua **NTP** để giảm lệch.

### 10.4. Recovery & UX

- Luôn phát **recovery codes** (mã dự phòng dùng một lần) khi bật 2FA, phòng khi mất thiết bị.
- Cho phép đăng ký nhiều thiết bị / nhiều phương thức.

### 10.5. Hướng dẫn từ NIST SP 800-63B-4 (bản Rev 4)

- **Multi-factor OTP device**: chứa khóa đối xứng tồn tại suốt vòng đời thiết bị + một nonce
  (đổi mỗi lần dùng — chính là counter của HOTP, hoặc theo đồng hồ thời gian thực — chính là
  TOTP). Độ mạnh khóa **tối thiểu 112 bit** (theo SP 800-131A).
- **SMS / PSTN OTP** bị xếp vào loại **"RESTRICTED"** (hạn chế): vẫn dùng được nhưng tổ chức
  phải đánh giá rủi ro (SIM swap, number porting, MITM) và có biện pháp giảm thiểu + thông báo
  cho người dùng. → **Ưu tiên TOTP app hoặc khóa phần cứng hơn SMS.**

### 10.6. Hướng dẫn từ OWASP

- Ưu tiên **TOTP (app) hơn SMS**.
- Bắt buộc rate limiting, chống replay, và bảo vệ luồng khôi phục (recovery) — vì recovery
  thường là mắt xích yếu nhất của 2FA.

## 11. Hạn chế & phương án thay thế

### Hạn chế của HOTP/TOTP

- **Vẫn bị phishing**: kẻ tấn công dựng trang giả, nạn nhân nhập cả password lẫn OTP, attacker
  relay ngay lập tức (real-time phishing / adversary-in-the-middle). OTP không chống được vì nó
  không ràng buộc với tên miền (origin).
- **Secret chia sẻ (shared secret)**: server vẫn giữ secret → lộ DB là lộ tất cả.
- **Phụ thuộc thiết bị**: mất điện thoại/token cần luồng khôi phục.

### Phương án FIDO2/WebAuthn

FIDO2/WebAuthn là phương án mạnh hơn HOTP/TOTP.

- Dùng **mật mã bất đối xứng** (public/private key), private key **không bao giờ rời thiết bị**.
- **Chống phishing theo thiết kế**: chữ ký được ràng buộc với **origin** (tên miền), nên trang
  giả không dùng được.
- Là hướng đi NIST/ngành khuyến nghị cho mức bảo mật cao (passkeys, security keys như YubiKey FIDO2).

> **Tóm tắt định hướng:** SMS OTP < TOTP/HOTP (app/token) < FIDO2/WebAuthn (passkey) — về độ mạnh
> chống phishing. TOTP vẫn là lựa chọn cân bằng tốt giữa bảo mật và phổ cập cho đa số ứng dụng.

## 12. Ứng dụng & ví dụ sản phẩm

### TOTP

TOTP là thuật toán OTP phổ biến nhất.

- **App authenticator**: Google Authenticator, Microsoft Authenticator, Authy, 1Password, Aegis.
- **2FA của hầu hết dịch vụ web**: GitHub, AWS, Google, Facebook... đều hỗ trợ TOTP.

### HOTP

Các sản phẩm dưới đây dùng HOTP độc lập. Đặc điểm chung: **thiết bị không có đồng hồ thời gian thực** nên buộc dùng counter.

- **Token cứng "bấm nút ra mã" (event-based)** — ví dụ **Feitian OTP c100** (HOTP) bán song song
  với **c200** (TOTP): cùng dòng sản phẩm, khác đúng yếu tố counter vs thời gian. Token2,
  Protectimus, Gemalto cũng có dòng HOTP.
- **YubiKey ở chế độ OATH-HOTP** — chạm key, nó "gõ" mã HOTP qua giả lập bàn phím USB; dùng khi
  không muốn phụ thuộc đồng bộ thời gian.
- **Backend quản lý OTP doanh nghiệp** — privacyIDEA, LinOTP, FreeRADIUS, RSA Authentication
  Manager cho phép enroll token HOTP cho VPN/đăng nhập nội bộ.

> ⚠️ **RSA SecurID** (mã nhảy ~60s) **không phải HOTP** — nó time-based, dùng thuật toán riêng
> của RSA, gần ý tưởng TOTP hơn. Đừng lấy làm ví dụ HOTP.

## 13. Câu hỏi thường gặp

**OTP, HOTP, TOTP khác nhau thế nào?**
OTP là khái niệm "mật khẩu một lần". HOTP sinh mã theo counter. TOTP sinh mã theo thời gian (và
thực chất là HOTP với counter = số bước thời gian).

**Vì sao mã Google Authenticator nhảy mỗi 30 giây?**
Vì đó là `X = 30s` mặc định của TOTP (RFC 6238).

**HOTP chỉ là một bước của TOTP?**
Về thuật toán, TOTP gọi vào lõi HOTP. Nhưng HOTP là chuẩn độc lập, dùng cho token cứng không
có đồng hồ. Xem [mục 7](#7-so-sánh-hotp-và-totp) và [12](#12-ứng-dụng--ví-dụ-sản-phẩm).

**Vì sao mã chỉ 6 chữ số mà vẫn an toàn?**
6 số = 1 triệu khả năng, nhưng kết hợp **hết hạn nhanh (TOTP)** + **rate limiting / lockout** thì
xác suất đoán trúng trong cửa sổ hợp lệ là cực thấp.

**TOTP có chống được phishing không?**
Không hoàn toàn — vẫn bị real-time phishing. Muốn chống phishing triệt để dùng FIDO2/WebAuthn.

## Nguồn tham khảo

1. **RFC 4226** — *HOTP: An HMAC-Based One-Time Password Algorithm* (IETF, 2005).
   <https://datatracker.ietf.org/doc/html/rfc4226>
2. **RFC 6238** — *TOTP: Time-Based One-Time Password Algorithm* (IETF, 2011).
   <https://datatracker.ietf.org/doc/html/rfc6238>
3. **RFC 2104** — *HMAC: Keyed-Hashing for Message Authentication* (IETF, 1997).
   <https://datatracker.ietf.org/doc/html/rfc2104>
4. **RFC 6287** — *OCRA: OATH Challenge-Response Algorithm* (IETF, 2011).
   <https://datatracker.ietf.org/doc/html/rfc6287>
5. **NIST SP 800-63B-4** — *Digital Identity Guidelines: Authentication & Authenticator Management*.
   <https://nvlpubs.nist.gov/nistpubs/SpecialPublications/NIST.SP.800-63B-4.pdf>
6. **NIST SP 800-63 FAQ**. <https://pages.nist.gov/800-63-FAQ/>
7. **OWASP** — *Multifactor Authentication Cheat Sheet*.
   <https://cheatsheetseries.owasp.org/cheatsheets/Multifactor_Authentication_Cheat_Sheet.html>
8. **Key URI Format** (Google Authenticator de facto standard).
   <https://github.com/google/google-authenticator/wiki/Key-Uri-Format>
9. **OATH — Initiative for Open Authentication**. <https://openauthentication.org/>

*Tài liệu tổng hợp cho mục đích học tập/tham khảo kỹ thuật. Khi triển khai production, luôn đọc
trực tiếp RFC gốc và hướng dẫn NIST/OWASP bản mới nhất.*
