# Linux capabilities

> Note này đọc sau [process.md](../../../multithread/process/process.md) và [thread.md](../../../multithread/thread/thread.md): capability là thuộc tính của từng thread, và `fork`, `execve` quyết định nó đi đâu. Điều đáng ngạc nhiên nhất: đóng dấu quyền lên binary bằng `setcap` không đủ để cấp quyền cho một service non-root. Con dấu bật chế độ an toàn của glibc, nên chương trình mất `LD_LIBRARY_PATH`. Quyền đó cũng không đi xuống process con. Cách làm đúng là một launcher nhỏ nâng quyền vào tập ambient.
>
> Số đo là output thật trên Ubuntu 22.04, kernel `6.8.0-40-generic`, glibc 2.35, gcc 11.4, libcap 2.44 và util-linux 2.37.2. Thư mục làm lab nằm trên ZFS (OpenZFS 2.2.2). Mã nguồn trích từ kernel `v6.8` và glibc 2.35. Code MDD được chép nguyên file vào [`code/mdd/`](code/mdd/). Từng capability có note riêng trong [`types/`](types/), ví dụ [`CAP_DAC_READ_SEARCH`](types/CAP_DAC_READ_SEARCH/CAP_DAC_READ_SEARCH.md).

## 1. Ý chính cần nắm

**Capability** chia quyền của root thành từng mảnh độc lập. Kernel 6.8 có 41 mảnh. Một process non-root có thể nhận đúng mảnh nó cần thay vì cả root.

> Mỗi capability là một bit. `CAP_DAC_READ_SEARCH` (bit 2) cho đọc mọi file và đi vào mọi thư mục, bất kể owner hay mode. Nó không cho ghi và không cho chạy. Đó đúng là thứ một service quét file cần.

- **Là gì**: thuộc tính của từng thread, gồm năm tập bit: permitted, effective, inheritable, bounding và ambient. Khi xét quyền, kernel chỉ nhìn tập effective.
- **Để làm gì**: cấp cho process non-root đúng một quyền hẹp, ví dụ quyền đọc file, thay vì cấp root.
- **Vì sao khó dùng đúng**: có ba cái bẫy, và chỉ cần sập một cái là cả chuỗi hỏng mà không báo lỗi.

<div align="center">

| Bẫy | Hệ quả | Mục |
|:---|:---|---:|
| Con dấu trên file không đi xuống process con | Binary chính có quyền, process con vẫn `EACCES` | 6 |
| Non-root chạy file có con dấu thì bật chế độ an toàn | glibc xoá `LD_LIBRARY_PATH`, `dlopen` thất bại | 7 |
| Script (`#!`) không mang được capability | `setcap` lên script không có tác dụng | 9 |

</div>

Cách né cả ba là một launcher biên dịch sẵn. Launcher mang con dấu `=p`, rồi gọi `prctl` để nâng quyền vào tập ambient. Sau khi `execve` một chương trình thường, ambient là tập duy nhất còn cho quyền dùng được. Nó cũng tự đi xuống mọi process con (mục 10, 11).

## 2. Bài toán đọc mọi file

Một service quét virus chạy bằng user thường, ví dụ `metascan`, cần đọc mọi file trên đĩa. Đó là file của user khác, file `0600` của root, cả file `0000`. Mô hình quyền truyền thống DAC (discretionary access control) chỉ có hai lựa chọn:

- **euid bằng 0 (root)**: bỏ qua mọi kiểm tra quyền. Service đọc được mọi file, nhưng cũng ghi, xoá và chạy được mọi thứ. Một lỗi trong engine là mất cả máy.
- **euid khác 0**: kiểm tra đủ owner, group và mode. Đọc file `0600` của root thì nhận `EACCES`.

euid (effective user ID) là danh tính kernel dùng khi xét quyền. Bình thường nó bằng real uid, trừ khi chạy một chương trình setuid.

Capability sinh ra để có lựa chọn ở giữa: cấp đúng quyền đọc, không cấp cả root. Các cách cấp quyền note này so sánh:

<div align="center">

| Cách cấp | Phạm vi quyền | Mục |
|:---|:---|---:|
| Chạy service bằng root | Toàn bộ root | 12 |
| setuid-root hoặc `sudo` | Toàn bộ root, kèm chế độ an toàn | 12 |
| Con dấu `cap_dac_read_search` trên binary | Chỉ quyền đọc, một binary | 5, 6 |
| Launcher và ambient | Chỉ quyền đọc, cả cây process | 10, 11 |

</div>

> Note dùng bài toán này làm ví dụ xuyên suốt. Phần riêng của `CAP_DAC_READ_SEARCH` nằm ở [note của nó](types/CAP_DAC_READ_SEARCH/CAP_DAC_READ_SEARCH.md): quyền này cho phép chính xác gì, rủi ro, các cách không dùng capability như ACL hay bindfs, và cách MDD áp dụng.

## 3. Định nghĩa

Từ Linux 2.2, quyền của root được chia thành các capability độc lập. Kernel `6.8` có 41 capability, đánh số từ 0 tới 40:

```bash
cat /proc/sys/kernel/cap_last_cap
# -> 40
```

Vài capability liên quan tới bài toán đọc file:

<div align="center">

| Capability | Số | Mask | Cho phép |
|:---|---:|:---|:---|
| `CAP_CHOWN` | 0 | `0x1` | Đổi owner và group của file bất kỳ |
| `CAP_DAC_OVERRIDE` | 1 | `0x2` | Bỏ qua kiểm tra đọc, ghi, chạy |
| `CAP_DAC_READ_SEARCH` | 2 | `0x4` | Bỏ qua kiểm tra đọc file, đọc và đi vào thư mục |
| `CAP_FOWNER` | 3 | `0x8` | Bỏ qua kiểm tra "phải là owner" (chmod, đặt ACL) |
| `CAP_SETUID` | 7 | `0x80` | Đặt uid tuỳ ý, kể cả thành root |
| `CAP_SETPCAP` | 8 | `0x100` | Sửa capability của chính mình và securebits |
| `CAP_SYS_PTRACE` | 19 | `0x80000` | ptrace mọi process |

</div>

`capsh --decode` dịch một mask sang tên capability:

```bash
capsh --decode=0000000000000004
# -> 0x0000000000000004=cap_dac_read_search
```

Capability nào có cơ chế riêng đáng bàn thì có note riêng trong `types/`. Note này dùng [`CAP_DAC_READ_SEARCH`](types/CAP_DAC_READ_SEARCH/CAP_DAC_READ_SEARCH.md) làm ví dụ xuyên suốt.

## 4. Năm tập capability

Mỗi thread mang năm tập bit. Mỗi tập trả lời một câu hỏi khác nhau:

<div align="center">

| Tập | Hình dung | Vai trò |
|:---|:---|:---|
| Permitted (P) | Kho quyền | Quyền được phép có. Process chỉ bỏ bớt được, không tự thêm được |
| Effective (E) | Quyền đang cầm | Tập kernel thật sự kiểm khi xét quyền |
| Inheritable (I) | Giấy giới thiệu qua `execve` | Chỉ thành quyền thật khi file đích cũng bật bit đó |
| Bounding (X) | Trần cứng | Chặn trên mọi quyền mà `execve` có thể cấp |
| Ambient (A) | Hành lý mang theo | Đi qua `execve` của chương trình thường, tự xuống process con |

</div>

Kernel chỉ kiểm tập effective ([`security/commoncap.c`](https://raw.githubusercontent.com/torvalds/linux/v6.8/security/commoncap.c) dòng 78):

```c
return cap_raised(cred->cap_effective, cap) ? 0 : -EPERM;
```

Ambient luôn nằm trong giao của permitted và inheritable. Bất biến này quyết định cách launcher hoạt động ở mục 10:

$$A \subseteq P \cap I$$

Bỏ một bit khỏi P hay I thì kernel tự bỏ bit đó khỏi A.

### 4.1. Đọc năm tập trong /proc

`/proc/PID/status` in năm tập, mỗi tập là một mask 16 chữ số hex. Shell của user thường không có capability nào, chỉ có trần bounding đầy đủ:

```bash
grep ^Cap /proc/self/status
# -> CapInh:	0000000000000000
# -> CapPrm:	0000000000000000
# -> CapEff:	0000000000000000
# -> CapBnd:	000001ffffffffff
# -> CapAmb:	0000000000000000
```

Hai điểm cần nhớ khi đọc mask:

- Bounding đầy đủ là `000001ffffffffff`, tức đúng 41 bit, không phải `ffffffffffffffff`. Các bit trên `CAP_LAST_CAP` luôn là 0.
- `0x4` là `1 << 2`, tức `CAP_DAC_READ_SEARCH`. Bộ cap sẵn có của MD Core là `0xc9`, gồm `cap_chown`, `cap_fowner`, `cap_setgid` và `cap_setuid`. Thêm `CAP_DAC_READ_SEARCH` thì thành `0xcd`.

Capability thuộc về thread, không thuộc về process. Một thread hạ effective của nó không ảnh hưởng thread khác. Mỗi thread có dòng `CapEff` riêng trong `/proc/PID/task/TID/status`. glibc áp `setuid()` cho mọi thread của process, nhưng `capset()` chỉ áp cho thread gọi nó.

## 5. File capability

`setcap` đóng dấu quyền lên một file thực thi. Khi có process `execve` file đó, kernel đọc con dấu và cấp quyền cho chương trình mới. Con dấu là một extended attribute (xattr) tên `security.capability`. Cú pháp theo `cap_text_formats(7)` gồm danh sách capability, toán tử `=`, `+` hay `-`, rồi các cờ `e` (effective), `i` (inheritable), `p` (permitted).

<div align="center">

| Lệnh | Ý nghĩa |
|:---|:---|
| `setcap cap_dac_read_search=p file` | Chỉ đặt permitted, effective tắt |
| `setcap cap_dac_read_search=ep file` | Đặt permitted và bật cờ effective |
| `setcap cap_dac_read_search=eip file` | Thêm cả inheritable |
| `setcap -r file` | Xoá hẳn con dấu |
| `getcap file` | Đọc con dấu |

</div>

Cờ `e` của file không phải một tập mà là một bit duy nhất (`VFS_CAP_FLAGS_EFFECTIVE`). Bật cờ này thì mọi quyền file cấp vào permitted cũng vào luôn effective. Tắt cờ thì không quyền nào vào effective, và chương trình phải tự gọi `capset()` để bật.

Chương trình dưới đây in những gì một process nhận được sau `execve`. Nó in bốn tập capability, cờ `AT_SECURE`, các biến môi trường còn hay mất, kết quả `dlopen` một thư viện riêng và kết quả `open` một file chỉ root đọc được. Khi biến `CHILD` có giá trị, nó còn chạy `CHILD` thành process con để xem process con giữ lại gì.

<details>
<summary>Code</summary>

```c
// Show what this process got after execve(): capability sets, AT_SECURE,
// which environment variables survived, and whether dlopen() and open() work.
// With CHILD set, also fork and exec CHILD to show what a child process keeps.
// Build: gcc -O2 -Wall -o probe probe.c
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/auxv.h>
#include <sys/wait.h>
#include <unistd.h>

// Read one CapXxx line of /proc/self/status as a number.
static unsigned long long cap(const char *name)
{
    char line[256];
    unsigned long long value = 0;
    size_t len = strlen(name);
    FILE *f = fopen("/proc/self/status", "r");
    while (f && fgets(line, sizeof line, f))
        if (strncmp(line, name, len) == 0 && line[len] == ':')
            value = strtoull(line + len + 1, NULL, 16);
    if (f)
        fclose(f);
    return value;
}

static const char *env(const char *name)
{
    return getenv(name) ? "set" : "unset";
}

// libdemo.so sits in a private directory: only LD_LIBRARY_PATH can find it.
static const char *try_dlopen(void)
{
#ifdef NO_DLOPEN
    return "skip";
#else
    void *lib = dlopen("libdemo.so", RTLD_NOW);
    if (!lib)
        return "FAIL";
    dlclose(lib);
    return "OK";
#endif
}

static const char *try_open(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return strerrorname_np(errno);
    close(fd);
    return "OK";
}

int main(int argc, char **argv)
{
    int is_child = argc == 3 && strcmp(argv[1], "--child") == 0;
    const char *file = argv[argc - 1];
    printf("%-6s prm=0x%llx eff=0x%llx inh=0x%llx amb=0x%llx secure=%lu"
           " llp=%s tmp=%s stash=%s dlopen=%s open=%s\n",
           is_child ? "child" : "parent",
           cap("CapPrm"), cap("CapEff"), cap("CapInh"), cap("CapAmb"),
           getauxval(AT_SECURE), env("LD_LIBRARY_PATH"), env("TMPDIR"),
           env("MDD_STASH_LD_LIBRARY_PATH"), try_dlopen(), try_open(file));

    const char *next = getenv("CHILD");
    if (is_child || !next)
        return 0;
    fflush(stdout);
    if (fork() == 0) {
        execl(next, next, "--child", file, (char *)NULL);
        _exit(127);
    }
    wait(NULL);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -o probe probe.c && cp probe child
mkdir -p lib && echo 'int answer(void) { return 42; }' > demo.c
gcc -O2 -Wall -shared -fPIC -o lib/libdemo.so demo.c
sudo mkdir -m 0700 secret && echo data | sudo tee secret/data.txt > /dev/null
sudo chmod 0600 secret/data.txt
export LD_LIBRARY_PATH=$PWD/lib TMPDIR=/tmp CHILD=./child
./probe secret/data.txt
# -> parent prm=0x0 eff=0x0 inh=0x0 amb=0x0 secure=0 llp=set tmp=set stash=unset dlopen=OK open=EACCES
# -> child  prm=0x0 eff=0x0 inh=0x0 amb=0x0 secure=0 llp=set tmp=set stash=unset dlopen=OK open=EACCES
cp probe p_ep && sudo setcap cap_dac_read_search=ep p_ep && ./p_ep secret/data.txt
# -> parent prm=0x4 eff=0x4 inh=0x0 amb=0x0 secure=1 llp=unset tmp=unset stash=unset dlopen=FAIL open=OK
# -> child  prm=0x0 eff=0x0 inh=0x0 amb=0x0 secure=0 llp=unset tmp=unset stash=unset dlopen=FAIL open=EACCES
cp probe p_p && sudo setcap cap_dac_read_search=p p_p && ./p_p secret/data.txt
# -> parent prm=0x4 eff=0x0 inh=0x0 amb=0x0 secure=1 llp=unset tmp=unset stash=unset dlopen=FAIL open=EACCES
# -> child  prm=0x0 eff=0x0 inh=0x0 amb=0x0 secure=0 llp=unset tmp=unset stash=unset dlopen=FAIL open=EACCES
```

</details>

Ba lần chạy cho ba kết quả khác nhau:

<div align="center">

| Lần chạy | `prm` | `eff` | `secure` | `open` | `open` ở process con |
|:---|:---:|:---:|:---:|:---:|:---:|
| Không con dấu | `0x0` | `0x0` | 0 | `EACCES` | `EACCES` |
| Dấu `=ep` | `0x4` | `0x4` | 1 | OK | `EACCES` |
| Dấu `=p` | `0x4` | `0x0` | 1 | `EACCES` | `EACCES` |

</div>

Với dấu `=ep`, process đọc được file nhưng process con thì không (mục 6). Với dấu `=p`, chương trình không tự bật effective nên vẫn nhận `EACCES`. Cả hai con dấu đều bật `AT_SECURE`. glibc vì thế xoá `LD_LIBRARY_PATH`, nên `dlopen` thất bại (mục 7).

> **Cạm bẫy:** `setcap` với `=` thay toàn bộ con dấu, không cộng thêm. MD Core có sẵn con dấu `cap_chown,cap_fowner,cap_setgid,cap_setuid=ep`. Chạy `setcap cap_dac_read_search=ep` trần sẽ xoá bốn cap kia, nên phải đọc `getcap` rồi nối thêm.

### 5.1. Thao tác xoá con dấu

Con dấu mất sau nhiều thao tác tưởng vô hại. Script dưới đây đóng dấu một bản copy của chương trình đo, làm một thao tác, rồi in con dấu còn lại.

<details>
<summary>Code</summary>

```bash
#!/usr/bin/env bash
# Stamp a fresh copy of the probe, apply one file operation, print the stamp.
stamp() { rm -f "$1"; cp probe "$1"; sudo setcap cap_dac_read_search=ep "$1"; }
show() { caps=$(getcap "$2" | cut -d' ' -f2); printf '%-20s %s\n' "$1" "${caps:-(none)}"; }
stamp f; chmod 0755 f; show 'chmod 0755' f
stamp f; chown "$(id -u):$(id -g)" f; show 'chown same owner' f
stamp f; sudo chown root:root f; show 'chown root:root' f
stamp f; cp f g; show 'cp, the copy' g
stamp f; cp probe f; show 'cp over it' f
stamp f; printf x >> f; show 'append on zfs' f
stamp /dev/shm/f; printf x >> /dev/shm/f; show 'append on tmpfs' /dev/shm/f
stamp f; mv f h; show 'mv' h
rm -f f g h /dev/shm/f
```

</details>

<details>
<summary>Output</summary>

```bash
bash remove.sh
# -> chmod 0755           cap_dac_read_search=ep
# -> chown same owner     (none)
# -> chown root:root      (none)
# -> cp, the copy         (none)
# -> cp over it           (none)
# -> append on zfs        cap_dac_read_search=ep
# -> append on tmpfs      (none)
# -> mv                   cap_dac_read_search=ep
```

</details>

<div align="center">

| Thao tác | Con dấu sau đó |
|:---|:---|
| `chmod 0755` | Còn |
| `chown` sang đúng owner hiện tại | Mất |
| `chown root:root` | Mất |
| `cp` sang file mới (xem bản copy) | Mất |
| `cp` đè lên file cũ | Mất |
| Ghi thêm 1 byte trên ZFS | Còn |
| Ghi thêm 1 byte trên tmpfs | Mất |
| `mv` đổi tên | Còn |

</div>

Hai kết quả khó đoán nhất:

**`chown` xoá con dấu kể cả khi owner không đổi.** Với file không phải thư mục, `chown_common` luôn đặt cờ `ATTR_KILL_PRIV`, không cần biết uid có đổi hay không ([`fs/open.c`](https://raw.githubusercontent.com/torvalds/linux/v6.8/fs/open.c)). Owner tự làm được việc này mà không cần quyền gì. Vì vậy script cài đặt phải `chown` trước rồi mới `setcap`.

**Ghi thêm có xoá con dấu hay không là tuỳ filesystem.** Trên tmpfs và ext4, đường ghi chung của VFS gọi `file_remove_privs`, nên con dấu mất. `zfs_write()` của OpenZFS 2.2.2 không gọi hàm này. Nó chỉ tự xoá bit setuid và setgid, nên con dấu còn. Truncate và chown vẫn xoá con dấu trên ZFS, vì chúng đi qua `setattr_prepare`.

> Gỡ con dấu qua đường kill-priv như chown hay truncate không cần `CAP_SETFCAP`, owner tự làm được. Chỉ `setcap` hay `removexattr` tường minh mới cần quyền đó. Trước bản vá CVE-2015-1350, kernel gỡ con dấu trước khi kiểm quyền. Khi đó một lời gọi `truncate` hay `chown` thất bại của user bất kỳ cũng gỡ được cap trên file của người khác, ví dụ `ping`.

### 5.2. Mount nosuid

Trên mount `nosuid`, kernel bỏ qua con dấu và cả bit setuid. `get_file_caps()` kiểm điều này ngay đầu hàm:

```c
if (!mnt_may_suid(file->f_path.mnt))
    return 0;
```

`/dev/shm` thường được mount `nosuid`. Đặt một bản copy có dấu `=ep` ở đó rồi chạy:

<details>
<summary>Output</summary>

```bash
cp probe /dev/shm/p && sudo setcap cap_dac_read_search=ep /dev/shm/p
findmnt -no OPTIONS /dev/shm
# -> rw,nosuid,nodev,inode64
getcap /dev/shm/p
# -> /dev/shm/p cap_dac_read_search=ep
/dev/shm/p secret/data.txt
# -> parent prm=0x0 eff=0x0 inh=0x0 amb=0x0 secure=0 llp=set tmp=set stash=unset dlopen=OK open=EACCES
# -> child  prm=0x0 eff=0x0 inh=0x0 amb=0x0 secure=0 llp=set tmp=set stash=unset dlopen=OK open=EACCES
```

</details>

`getcap` vẫn in con dấu, nhưng process chạy lên không có quyền nào và không bật `AT_SECURE`. Con dấu được lưu nhưng không được tôn trọng.

> **Cạm bẫy:** `getcap` in ra con dấu không có nghĩa con dấu có tác dụng. Kernel bỏ qua nó trên mount `nosuid` và trên script (mục 9). Binary mang cap phải nằm trên filesystem lưu được xattr `security.*` và không mount `nosuid`. Trên MDD, launcher nằm trên root overlay, không nằm trên phân vùng `/data` định dạng NTFS hay FAT32.

## 6. Biến đổi capability lúc execve

`fork()` và `execve()` xử lý capability khác hẳn nhau:

- `fork()` chép nguyên năm tập sang process con.
- `execve()` tính lại các tập theo một công thức cố định, dựa trên tập cũ của thread và con dấu của file mới.

Hình dưới cho thấy permitted mới gom quyền từ ba nguồn, và effective mới được lấy từ đâu:

<p align="center">
  <img src="images/execve_sources.svg" alt="Permitted mới gom quyền từ inheritable, con dấu trên file và ambient; effective mới lấy từ permitted hay ambient tuỳ cờ e">
</p>

Công thức đầy đủ theo `capabilities(7)` khớp với code `commoncap.c`. `P` là tập của thread trước `execve`, `P'` là tập sau, `F` là con dấu trên file. Phép $\cap$ và $\cup$ là AND và OR từng bit trên mask:

$$
\begin{aligned}
P'(\text{ambient}) &= (\text{file privileged}) \;?\; 0 : P(\text{ambient}) \\
P'(\text{permitted}) &= \big(P(\text{inheritable}) \cap F(\text{inheritable})\big) \;\cup\; \big(F(\text{permitted}) \cap P(\text{bounding})\big) \;\cup\; P'(\text{ambient}) \\
P'(\text{effective}) &= F(\text{effective}) \;?\; P'(\text{permitted}) : P'(\text{ambient}) \\
P'(\text{inheritable}) &= P(\text{inheritable}) \\
P'(\text{bounding}) &= P(\text{bounding})
\end{aligned}
$$

**Công thức dài, nhưng thực tế chỉ cần nhớ ba luật:**

1. **Chạy file có con dấu:** nhận đúng quyền ghi trên dấu, ambient bị xoá. Nếu người chạy không phải root thì bật chế độ an toàn (mục 7).
2. **Chạy file thường:** nhận đúng những gì nằm trong ambient. Không có ambient thì không có quyền nào.
3. **Chạy bằng root:** nhận đủ tất cả quyền.

Code `v6.8` hiện thực đúng công thức đó ([`security/commoncap.c`](https://raw.githubusercontent.com/torvalds/linux/v6.8/security/commoncap.c) dòng 601-607 và 933-950):

```c
/* pP' = (X & fP) | (pI & fI); pA' handled later. */
new->cap_permitted.val =
    (new->cap_bset.val & caps->permitted.val) |
    (new->cap_inheritable.val & caps->inheritable.val);
...
/* File caps or setid cancels ambient. */
if (has_fcap || is_setid)
    cap_clear(new->cap_ambient);
new->cap_permitted = cap_combine(new->cap_permitted, new->cap_ambient);
if (effective)
    new->cap_effective = new->cap_permitted;
else
    new->cap_effective = new->cap_ambient;
```

Ba hệ quả quyết định cả bài toán:

**Con dấu không đi xuống process con.** Process con non-root `execve` một binary không có dấu, nên $F(\text{permitted}) = F(\text{inheritable}) = 0$. Permitted mới chỉ còn phần ambient. Ambient rỗng thì process con mất hết quyền. Lần chạy `p_ep` ở mục 5 cho thấy đúng vậy: process cha có `prm=0x4`, process con có `prm=0x0` và `open=EACCES`. Vì vậy đóng dấu lên binary chính của service là không đủ khi việc đọc file nằm ở process con.

**"File privileged" không phải một bit mode.** Kernel xoá ambient khi `has_fcap || is_setid`. `has_fcap` nghĩa là con dấu đã được đọc và tôn trọng: không nằm trên mount `nosuid`, không bị tắt bằng `no_file_caps`. Một file mang con dấu rỗng (`setcap =`) vẫn tính là privileged và vẫn xoá ambient. Còn `is_setid` so euid và egid mới với real uid và gid cũ.

**Root là trường hợp riêng.** Khi real hay effective uid bằng 0, kernel coi con dấu như có đủ mọi bit, trừ khi bật `SECBIT_NOROOT`. Ngoại lệ là binary vừa setuid-root vừa có con dấu, do non-root chạy: khi đó chỉ nhận quyền trên dấu. Root chạy chính `p_ep` thì nhận đủ 41 cap, process con cũng vậy:

<details>
<summary>Output</summary>

```bash
sudo env LD_LIBRARY_PATH=$LD_LIBRARY_PATH TMPDIR=/tmp CHILD=./child ./p_ep secret/data.txt
# -> parent prm=0x1ffffffffff eff=0x1ffffffffff inh=0x0 amb=0x0 secure=0 llp=set tmp=set stash=unset dlopen=OK open=OK
# -> child  prm=0x1ffffffffff eff=0x1ffffffffff inh=0x0 amb=0x0 secure=0 llp=set tmp=set stash=unset dlopen=OK open=OK
```

</details>

Root không bao giờ bị bật `AT_SECURE` vì con dấu, nên test bằng root giấu mọi vấn đề ở mục 7.

### 6.1. Bảng tính từng chặng

Áp công thức vào hai thiết kế, với uid là `metascan` suốt chuỗi. Dấu `[đo]` là giá trị đo được ở lab, `[suy]` là giá trị suy ra từ công thức.

**Thiết kế đúng: launcher và ambient.** Chuỗi là `ometascan -> wrapper (/bin/sh) -> launcher -> nice -> engineprocess.original -> helper`.

<div align="center">

| Chặng | Con dấu file | `CapPrm'` | `CapInh'` | `CapAmb'` | `CapEff'` | `AT_SECURE` |
|:---|:---|:---:|:---:|:---:|:---:|:---:|
| `ometascan` | `...,dac_read_search=ep` | `0xcd` | 0 | 0 | `0xcd` | 1 `[suy]` |
| Wrapper `/bin/sh` | Không | 0 | 0 | 0 | 0 | 0 `[đo]` |
| Launcher lúc vào `main` | `dac_read_search=p` | `0x4` | 0 | 0 | 0 | 1 `[suy]` |
| Launcher sau `capset` | - | `0x4` | `0x4` | 0 | 0 | - |
| Launcher sau `prctl` | - | `0x4` | `0x4` | `0x4` | 0 | - |
| `nice`, engine, helper | Không | `0x4` | `0x4` | `0x4` | `0x4` | 0 `[đo]` |

</div>

Effective của chính launcher vẫn là 0 suốt. `PR_CAP_AMBIENT_RAISE` chỉ thêm bit vào ambient, không bật effective. Launcher cũng không cần effective, vì nó không tự mở file nào. `CapEff = 0x4` chỉ xuất hiện sau `execve`: file của `nice`, engine và helper không có cờ effective, nên $P'(\text{effective}) = P'(\text{ambient})$.

Khi launcher đã có `0x4` trong cả permitted, inheritable và ambient, mỗi lần `execve` một binary thường cho $P'(\text{ambient}) = P(\text{ambient})$. Permitted và effective mới đều chứa `0x4`, nên quyền tự đi xuống hết.

**Thiết kế sai: đóng dấu `=ep` thẳng lên `engineprocess.original`.**

<div align="center">

| Chặng | Con dấu file | `CapPrm'` | `CapInh'` | `CapAmb'` | `CapEff'` | `AT_SECURE` | `LD_LIBRARY_PATH` |
|:---|:---|:---:|:---:|:---:|:---:|:---:|:---:|
| Engine | `dac_read_search=ep` | `0x4` | 0 | 0 | `0x4` | 1 `[đo]` | Bị xoá |
| Helper (con, không dấu) | Không | 0 | 0 | 0 | 0 | 0 `[đo]` | - |

</div>

Engine đọc được file vì nó tự giữ cap. Nhưng `AT_SECURE = 1` làm glibc xoá `LD_LIBRARY_PATH`, nên engine không `dlopen` được thư viện của vendor (mục 7). Helper mà engine sinh ra có `CapPrm = 0`, nên không đọc được gì. [Test trên engine thật](types/CAP_DAC_READ_SEARCH/CAP_DAC_READ_SEARCH.md) cho đúng kết quả đó: `dlopen` báo `libQt6NetworkMSE.so.6: cannot open shared object file`.

> Kể cả khi không mất `LD_LIBRARY_PATH`, đóng dấu thẳng lên engine vẫn không dùng được. Con dấu không đi xuống process con, nên các helper mà engine chạy (clamd, innoextract, gpg) vẫn không có quyền. Quyền phải nằm trong ambient mới đi xuống cả cây.

## 7. Chế độ an toàn

Chế độ an toàn (secure-execution mode) là chốt kiểm tra lúc chương trình khởi động. Khi một chương trình được nâng quyền qua `execve`, kernel đặt cờ `AT_SECURE = 1` trong auxiliary vector. glibc đọc cờ đó và xoá một loạt biến môi trường nguy hiểm trước khi `main()` chạy. Nhờ vậy người gọi không điều khiển được chương trình đặc quyền qua `LD_PRELOAD` hay `LD_LIBRARY_PATH`.

### 7.1. Điều kiện bật cờ trong kernel

Điều kiện chính xác trong `commoncap.c` của `v6.8` ([dòng 966-971](https://raw.githubusercontent.com/torvalds/linux/v6.8/security/commoncap.c)):

```c
if (is_setid ||
    (!__is_real(root_uid, new) &&
     (effective || __cap_grew(permitted, ambient, new))))
    bprm->secureexec = 1;
```

Viết thành công thức. Ở đây $e_u'$, $e_g'$ là effective uid, gid sau `execve`. $r_u$, $r_g$ là real uid, gid, những thứ `execve` không đổi. $fE$ là cờ effective của con dấu đã được tôn trọng. $P'$, $A'$ là permitted và ambient sau `execve`:

$$
\mathrm{secure} = \big(e_u' \ne r_u \;\vee\; e_g' \ne r_g\big) \;\vee\; \Big(r_u \ne 0 \;\wedge\; \big(fE \;\vee\; P' \nsubseteq A'\big)\Big)
$$

Vế trái là setuid và setgid. Vế phải đòi real uid khác 0, và file bật cờ effective hoặc permitted có thêm quyền nằm ngoài ambient. Điểm then chốt nằm ở $P' \nsubseteq A'$. Nếu quyền chỉ đến từ ambient thì $P' \subseteq A'$, vế này sai, nên **ambient không bật chế độ an toàn**.

### 7.2. Xử lý cờ trong glibc

glibc 2.35 đọc `AT_SECURE` vào biến `__libc_enable_secure`. Sau đó nó `unsetenv` từng tên trong danh sách `UNSECURE_ENVVARS`, gồm 23 tên trên Ubuntu x86_64, trong đó có `LD_LIBRARY_PATH`, `LD_PRELOAD`, `LD_AUDIT`, `GCONV_PATH`, `TMPDIR` và `TZDIR`. Danh sách nằm trong [`sysdeps/generic/unsecvars.h`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/sysdeps/generic/unsecvars.h):

```c
/* excerpt: 23 names in total, see unsecvars.h for the full list */
#define UNSECURE_ENVVARS \
  "GCONV_PATH\0" "GETCONF_DIR\0" ... \
  "LD_LIBRARY_PATH\0" "LD_ORIGIN_PATH\0" "LD_PRELOAD\0" ... \
  "TMPDIR\0" "TZDIR\0"
```

Bốn điểm dễ sai:

- glibc xoá hẳn tên khỏi `environ`, không chỉ phớt lờ. `getenv("LD_LIBRARY_PATH")` trả `NULL`. Chương trình nó `exec` tiếp theo cũng không thấy biến đó nữa.
- Việc xoá xong trước khi constructor ELF và `main()` chạy. Code trong process không cách nào đọc lại giá trị gốc. Muốn giữ biến thì phải cất nó dưới tên khác trước `execve` (mục 8).
- Binary tĩnh cũng bị xoá. `_dl_non_dynamic_init()` của glibc xoá cùng danh sách đó.
- `unsetenv` so đúng tên. Một tên tự đặt như `MDD_STASH_LD_LIBRARY_PATH` không có trong danh sách nên vẫn còn. Đó là cả mẹo của launcher.

Bản tĩnh của chương trình đo, dấu `=p`, cho thấy hai điểm cuối. Biến cất dưới tên khác còn (`stash=set`), còn `LD_LIBRARY_PATH` và `TMPDIR` thì mất:

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -static -DNO_DLOPEN -o p_static probe.c && sudo setcap cap_dac_read_search=p p_static
MDD_STASH_LD_LIBRARY_PATH=$LD_LIBRARY_PATH ./p_static secret/data.txt
# -> parent prm=0x4 eff=0x0 inh=0x0 amb=0x0 secure=1 llp=unset tmp=unset stash=set dlopen=skip open=EACCES
# -> child  prm=0x0 eff=0x0 inh=0x0 amb=0x0 secure=0 llp=unset tmp=unset stash=set dlopen=FAIL open=EACCES
```

</details>

> `secure_getenv()` trả `NULL` cho mọi tên khi đang ở chế độ an toàn, kể cả tên không nằm trong danh sách xoá. Trong process đặc quyền, phải đọc biến đã cất bằng `getenv()` thường.

### 7.3. Ambient và file capability

Với non-root, con dấu file bật `AT_SECURE`, còn ambient thì không. Ba cách cấp cùng một `CAP_DAC_READ_SEARCH` cho kết quả như sau:

<div align="center">

| Cách cấp | `CapEff` | `AT_SECURE` | `LD_LIBRARY_PATH` | Lý do |
|:---|:---:|:---:|:---:|:---|
| Dấu `=ep` (mục 5) | `0x4` | 1 | unset | File privileged nên bật cờ |
| Dấu `=p` (mục 5) | 0 | 1 | unset | Vẫn bật cờ, dù cap chưa dùng được |
| Ambient qua launcher (mục 11) | `0x4` | 0 | unset* | $P' \subseteq A'$ nên không bật cờ |

</div>

Chế độ an toàn xoá biến môi trường, không xoá capability. Cấp quyền cho engine bằng con dấu file vẫn thành công về mặt quyền, vì engine có `CapEff = 0x4`. Nhưng chính việc non-root được nâng quyền qua con dấu đã bật chốt kiểm tra. Chốt đó xoá `LD_LIBRARY_PATH`, và engine chết lúc nạp thư viện. Nhận quyền qua ambient thì không đi qua chốt.

(*) Khi gọi launcher trực tiếp, `LD_LIBRARY_PATH` vẫn mất, vì chính launcher chạy ở chế độ an toàn. Mục 8 và mục 11 xử lý chuyện này bằng cách cất biến trước khi vào launcher.

## 8. Biến môi trường và capability

Biến môi trường và capability đi theo hai kênh độc lập. Nhầm hai kênh là một dòng chảy thì sẽ không hiểu vì sao launcher phải khôi phục biến môi trường.

<div align="center">

| Đặc điểm | Kênh môi trường | Kênh capability |
|:---|:---|:---|
| Ai quyết định | User space: `execve(path, argv, envp)` truyền `envp` | Kernel: tính lại theo công thức ở mục 6 |
| Lúc `execve` | Kernel chép nguyên chuỗi `envp` | Kernel chạy công thức |
| Lúc `fork` | Process con chép nguyên `environ` | Process con chép nguyên năm tập |
| Ai lọc | Chỉ glibc, và chỉ khi `AT_SECURE = 1` | Kernel luôn áp công thức |

</div>

Launcher không cần `LD_LIBRARY_PATH` cho bản thân nó, vì nó là binary tĩnh và không `dlopen` gì. Nó khôi phục biến chỉ để mang biến qua chốt và giao lại cho engine ở cuối chuỗi. `execve` trao `environ` hiện tại cho chương trình kế tiếp, nên engine nhận được `LD_LIBRARY_PATH` mà launcher vừa đặt lại.

Cả hai kênh đều được truyền qua `execve`, nhưng theo hai cơ chế khác nhau. `environ` do user space truyền tay. Capability do kernel tính lại. Hình dưới theo dõi hai kênh qua từng chặng của chuỗi:

<p align="center">
  <img src="images/two_channels.svg" alt="Biến môi trường và capability qua wrapper, launcher, nice, engine và helper; chỉ launcher bật AT_SECURE">
</p>

> Hai kênh gặp nhau ở launcher. Launcher vá kênh môi trường bằng cách đặt lại biến bị chốt xoá, và mở kênh capability bằng cách nâng ambient. Thiếu bước cất biến thì engine có quyền nhưng không nạp được thư viện. Thiếu bước nâng ambient thì engine nạp được thư viện nhưng nhận `EACCES`.

## 9. Capability trên script

Script không mang được capability, vì kernel lấy credential từ interpreter. Khi `execve` một file bắt đầu bằng `#!`, `binfmt_script` không tính credential cho script. Nó chỉ viết lại argv, mở interpreter, rồi để `execve` tính credential từ binary cuối cùng, tức interpreter. Việc tính nằm ở `bprm_creds_from_file` trong `begin_new_exec` ([`fs/exec.c`](https://raw.githubusercontent.com/torvalds/linux/v6.8/fs/exec.c)). Man page `execve(2)` ghi rõ:

> Linux (like most other modern UNIX systems) ignores the set-user-ID and set-group-ID bits on scripts.

Con dấu `security.capability` trên file script cũng bị bỏ qua như bit setuid. Một script `#!/bin/sh` mang dấu `=ep` chạy lên không có quyền nào:

<details>
<summary>Output</summary>

```bash
printf '#!/bin/sh\nexec ./probe "$@"\n' > run.sh && chmod +x run.sh
sudo setcap cap_dac_read_search=ep run.sh && getcap run.sh
# -> run.sh cap_dac_read_search=ep
./run.sh secret/data.txt
# -> parent prm=0x0 eff=0x0 inh=0x0 amb=0x0 secure=0 llp=set tmp=set stash=unset dlopen=OK open=EACCES
# -> child  prm=0x0 eff=0x0 inh=0x0 amb=0x0 secure=0 llp=set tmp=set stash=unset dlopen=OK open=EACCES
```

</details>

Từ đó suy ra ba điều:

- **`setcap` lên script không làm gì.** `getcap` vẫn in con dấu, nhưng kernel lấy credential từ `/bin/sh`.
- **`setcap` lên interpreter thì có tác dụng, nhưng là tai hoạ.** Mọi script và mọi lệnh `-c` chạy qua `bash` hay `python3`, của mọi user, đều nhận cap. Đây là kiểu cấp quyền quá rộng mà ambient (mục 10) giúp tránh.
- **Launcher phải là binary biên dịch.** Launcher giữ cap bằng con dấu trên chính file ELF của nó, rồi gọi `prctl` để nâng ambient. Shell không có lệnh nào gọi `prctl`. Kể cả khi có, con dấu trên file `.sh` cũng không tới được shell.

Script non-root cũng không tự nâng mình lên root được. Muốn lên root thì phải qua setuid-root hay `sudo`. setuid-root làm euid khác real uid, nên bật `AT_SECURE` và mất `LD_LIBRARY_PATH`. `sudo` cũng là chương trình setuid, và còn tự xoá các biến `LD_*`. Ngoài ra, chạy parser xử lý file độc hại bằng root là rủi ro lớn nhất: lỗi trong parser cho kẻ tấn công quyền ghi và cài đặt, không chỉ quyền đọc.

## 10. Ambient capability

`prctl(PR_CAP_AMBIENT_RAISE)` dán nhãn "mang theo" lên một capability đang có. Khi non-root `execve` một chương trình thường, permitted và effective về 0, còn quyền trong ambient vẫn đi theo. Ambient cũng tự đi xuống mọi process con.

Ambient có từ Linux 4.3 (2015), commit `58319057b784` của Andy Lutomirski, dựa trên ý tưởng của Christoph Lameter. Commit nêu lý do như sau:

> Capability inheritance is basically useless. If you aren't root and you execute an ordinary binary, fI is zero... This patch adds a fifth capability mask called the ambient mask (pA). pA does what most people expect pI to do.

### 10.1. Luật của ambient

<div align="center">

| Luật | Chi tiết | Nguồn |
|:---|:---|:---|
| Nâng cần có trong P và I | `PR_CAP_AMBIENT_RAISE` chỉ thành công khi cap có trong cả permitted và inheritable | `commoncap.c` dòng 1368 |
| Không cần `CAP_SETPCAP` | Khác với sửa securebits | `PR_CAP_AMBIENT(2const)` |
| `SECBIT_NO_CAP_AMBIENT_RAISE` chặn | Securebit 6 bật thì `RAISE` trả `EPERM` | `commoncap.c` dòng 1372 |
| Tự hạ theo P và I | Cap rời P hay I thì tự rời A | `commoncap.c` dòng 274 |
| Giữ qua `execve` thường, mất qua `execve` privileged | $P'(\text{ambient}) = (\text{file privileged}) \;?\; 0 : P(\text{ambient})$ | Mục 6 |
| Không bật chế độ an toàn | $P' \subseteq A'$ khi quyền chỉ đến từ ambient | Mục 7 |

</div>

API là `prctl(PR_CAP_AMBIENT, op, cap, 0, 0)`:

<div align="center">

| `op` | Số | Việc | Điều kiện |
|:---|---:|:---|:---|
| `PR_CAP_AMBIENT_IS_SET` | 1 | Kiểm cap có trong ambient | Không |
| `PR_CAP_AMBIENT_RAISE` | 2 | Thêm cap vào ambient | Cap đã có trong P và I |
| `PR_CAP_AMBIENT_LOWER` | 3 | Bỏ cap khỏi ambient | Không |
| `PR_CAP_AMBIENT_CLEAR_ALL` | 4 | Xoá sạch ambient | Không |

</div>

Vì vậy launcher làm hai bước trước khi `exec` engine. Bước một gọi `capset` để thêm cap vào inheritable, vì lúc khởi động con dấu `=p` chỉ cho permitted. Bước hai gọi `prctl(PR_CAP_AMBIENT_RAISE)` để nâng cap vào ambient. Thiếu bước một thì bước hai trả `EPERM`.

Kernel đòi cả P và I vì hai lý do. Đòi P vì không ai cho đi được thứ mình không có: nếu không, process nào cũng tự nhét quyền vào ambient rồi `exec`. Đòi I để giữ cách kiểm soát cũ: chương trình đã cố ý xoá I thì ambient không lách qua được.

### 10.2. Ambient trong cây process

Khi launcher đã nâng ambient, mọi process sau đó đều có `CapInh = CapPrm = CapEff = CapAmb = 0x4` và đọc được file của root. Danh sách gồm `nice`, engine và cả helper mà engine `fork` rồi `exec` (lab ở mục 11). Launcher chỉ trực tiếp chạy `engineprocess.original`, nhưng quyền đi tiếp xuống mọi đời con vì nó nằm trong ambient. Code của engine chạy ngay trong `engineprocess.original` qua `dlopen`, nên cũng có quyền đó.

Ambient không phải thuộc tính của file. `setcap` chỉ ghi được ba thứ lên file: permitted, inheritable và cờ effective. Ambient là trạng thái của một process đang chạy. Nó chỉ sinh ra khi một process đã giữ cap trong P và I gọi `prctl`. Vì vậy không có cách đóng dấu ambient lên đĩa. Các công cụ có sẵn như `setpriv --ambient-caps` và `capsh --addamb` làm hộ bước `prctl`, nhưng kèm đánh đổi (mục 12).

## 11. Mẫu launcher

Launcher ghép mọi mảnh ở trên thành một binary. Mã đầy đủ là file MDD [`tools/mdd-engine-launch.c`](code/mdd/tools/mdd-engine-launch.c). Các quyết định thiết kế:

- **Dấu `=p`, không `=ep`.** Launcher không tự `open()` file nên không cần effective. Nó chỉ cần cap trong permitted để chép sang inheritable rồi nâng ambient. `capset` và `prctl` không cần effective.
- **Đích `exec` cố định.** `TARGET` (`/usr/bin/nice`) và `ENGINE_PATH` là hằng lúc biên dịch, không nhận từ lúc chạy. Launcher chỉ chạy được đúng một chương trình. Nó không thành công cụ chạy lệnh tuỳ ý với cap như `setpriv` (mục 12).
- **Link tĩnh.** Không có ELF interpreter, không có RPATH, không có `.so` nào nạp vào process đang giữ cap. Chế độ an toàn xoá các biến `LD_*` cũng không làm hại nó.
- **Cất rồi khôi phục biến môi trường.** Wrapper `/bin/sh` chạy trước chốt nên không ở chế độ an toàn. Nó cất `LD_LIBRARY_PATH` và `TMPDIR` vào `MDD_STASH_*`. Launcher chạy sau chốt và đặt chúng lại.
- **Quyền file `0750 root:<group>`.** Chỉ user trong group được phép mới chạy được launcher.
- **`setcap` sau cùng.** `setcap` chạy sau `chown` và sau mỗi lần cài lại gói, vì hai thao tác đó xoá con dấu (mục 5.1).
- **Lỗi thì vẫn chạy.** Nếu nâng ambient thất bại, launcher in cảnh báo rồi vẫn `exec`. Engine chạy không có cap thay vì không chạy.

Hai bước nâng ambient nằm trong `raiseAmbient()` ([dòng 39-63](code/mdd/tools/mdd-engine-launch.c#L39-L63)):

```c
    unsigned idx = CAP_DAC_READ_SEARCH / 32;
    unsigned bit = 1u << (CAP_DAC_READ_SEARCH % 32);
    if (!(data[idx].permitted & bit)) {
        errno = EPERM;
        return -1;
    }

    data[idx].inheritable |= bit;
    if (syscall(SYS_capset, &hdr, data) != 0)
        return -1;

    if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_RAISE, CAP_DAC_READ_SEARCH, 0, 0) != 0)
        return -1;
```

`restoreEnv()` ([dòng 27-37](code/mdd/tools/mdd-engine-launch.c#L27-L37)) đọc biến đã cất bằng `getenv()` thường, rồi đặt lại tên gốc:

```c
static void restoreEnv(void)
{
    char stashName[64];
    for (int i = 0; Restored[i]; ++i) {
        snprintf(stashName, sizeof stashName, "%s%s", STASH_PREFIX, Restored[i]);
        const char *value = getenv(stashName);
        if (value)
            setenv(Restored[i], value, 1);
        unsetenv(stashName);
    }
}
```

Wrapper mà MDD cài lúc boot nằm trong [`mdd-init.sh`](code/mdd/mdd-drive-backend/scripts/mdd-init.sh#L120-L140). Lab dưới đây dùng một wrapper cùng logic, trỏ tới launcher build với `ENGINE_PATH` là chương trình đo:

<details>
<summary>Code</summary>

```bash
#!/bin/sh
# Stash the two variables glibc removes in secure-execution mode, then hand
# over to the launcher. Same logic as the wrapper MDD installs.
if [ "${LD_LIBRARY_PATH+set}" = set ]; then
    export MDD_STASH_LD_LIBRARY_PATH="$LD_LIBRARY_PATH"
fi
if [ "${TMPDIR+set}" = set ]; then
    export MDD_STASH_TMPDIR="$TMPDIR"
fi
exec ./launcher "$@"
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -O2 -Wall -static -DENGINE_PATH='"./probe"' -o launcher mdd-engine-launch.c
sudo chown root:$(id -gn) launcher && sudo chmod 0750 launcher && sudo setcap cap_dac_read_search=p launcher
./launcher secret/data.txt
# -> parent prm=0x4 eff=0x4 inh=0x4 amb=0x4 secure=0 llp=unset tmp=unset stash=unset dlopen=FAIL open=OK
# -> child  prm=0x4 eff=0x4 inh=0x4 amb=0x4 secure=0 llp=unset tmp=unset stash=unset dlopen=FAIL open=OK
./wrapper.sh secret/data.txt
# -> parent prm=0x4 eff=0x4 inh=0x4 amb=0x4 secure=0 llp=set tmp=set stash=unset dlopen=OK open=OK
# -> child  prm=0x4 eff=0x4 inh=0x4 amb=0x4 secure=0 llp=set tmp=set stash=unset dlopen=OK open=OK
```

</details>

Gọi launcher trực tiếp thì chương trình đo và process con đều có quyền, nhưng `LD_LIBRARY_PATH` đã mất ở chốt của launcher. Đi qua wrapper thì biến còn nguyên và `dlopen` thành công. Bước cất biến là bắt buộc.

> **Ranh giới an ninh:** ai chạy được launcher là có cap. `restoreEnv()` đặt `LD_LIBRARY_PATH` từ một biến do người gọi kiểm soát. Engine chạy không ở chế độ an toàn nên dùng biến đó. Người gọi có thể trỏ `LD_LIBRARY_PATH` vào thư viện của mình và chiếm process đang giữ cap. Vì vậy phải coi cả group được phép chạy launcher là group nắm `CAP_DAC_READ_SEARCH`. Launcher an toàn hơn một bản `setpriv` có dấu chỉ ở chỗ nó cố định đích `exec`. Quyền `0750 root:<group>` và một group hẹp là tuyến phòng thủ chính.

Một hiểu lầm hay gặp là launcher đã được root lo lúc boot. Lúc boot, root chỉ đóng dấu lên file launcher bằng `setcap`, không chạy launcher. Khi quét, chính Core với uid `metascan` mới chạy launcher, mỗi lần một process mới. Launcher là file có dấu và người chạy không phải root, nên kernel bật `AT_SECURE` và glibc xoá `LD_LIBRARY_PATH`. Capability thuộc về process đang chạy. Con dấu trên file chỉ là nguyên liệu để mỗi process tự dựng lại quyền.

## 12. So sánh các cách cấp capability

Bảng dưới so sánh các cách cấp một capability cho service non-root. "Tới con" là cap có đi xuống process con không. "Secure" là có bật `AT_SECURE`, tức có xoá các biến `LD_*` không.

<div align="center">

| Cách cấp | Tới con | Secure | Rủi ro | Giá và giới hạn |
|:---|:---:|:---:|:---|:---|
| Chạy service bằng root | Có | Không | Tối đa, có đủ 41 cap | Không tốn gì |
| setuid-root hoặc `sudo` | Có | Có | Cao, full root, mặt tấn công lớn | Mất các biến `LD_*` |
| Dấu `=ep` trên engine | Không | Có | Thấp, nhưng engine chết vì mất `LD_*` | Bị `chown` và cài gói xoá |
| `setcap` trên script | Không | - | Vô tác dụng, kernel bỏ qua | - |
| `setcap` trên interpreter | Có | Có | Cao, mọi script của mọi user nhận cap | Không tốn gì |
| Bản copy `setpriv` hay `capsh` có dấu | Có | Bản copy có, đích không | Cao, chạy được lệnh tuỳ ý với cap | `setpriv --ambient-caps` bỏ qua lỗi |
| systemd `AmbientCapabilities=` | Có | Không | Thấp | Vô hiệu nếu ExecStart có con dấu riêng |
| **Launcher và ambient** | **Có** | **Không** | Thấp, đích cố định, chỉ cap đọc | Một binary tĩnh khoảng 900 KB |

</div>

Một bản copy `setpriv` có dấu `=p` làm được việc giống launcher, nhưng nó chạy được cả lệnh `cat`:

<details>
<summary>Output</summary>

```bash
cp /usr/bin/setpriv sp && sudo setcap cap_dac_read_search=p sp
./sp --inh-caps +dac_read_search --ambient-caps +dac_read_search -- ./probe secret/data.txt
# -> parent prm=0x4 eff=0x4 inh=0x4 amb=0x4 secure=0 llp=unset tmp=unset stash=unset dlopen=FAIL open=OK
# -> child  prm=0x4 eff=0x4 inh=0x4 amb=0x4 secure=0 llp=unset tmp=unset stash=unset dlopen=FAIL open=OK
./sp --inh-caps +dac_read_search --ambient-caps +dac_read_search -- cat secret/data.txt
# -> data
```

</details>

Bản copy đó cũng ở chế độ an toàn, nên `LD_LIBRARY_PATH` mất y như khi gọi launcher trực tiếp. Các cách không dùng capability, như ACL, idmapped mount, bindfs, copy tạm hay truyền fd, chỉ áp cho bài toán đọc file. Chúng nằm ở [note `CAP_DAC_READ_SEARCH`](types/CAP_DAC_READ_SEARCH/CAP_DAC_READ_SEARCH.md).

> systemd `AmbientCapabilities=` nghe hợp lý nhất, nhưng không tới được engine nếu ExecStart (ở đây là `ometascan`) có con dấu riêng. Lúc `execve` ometascan, `has_fcap` đúng nên kernel xoá sạch ambient ($P'(\text{ambient}) = 0$, mục 6). Ambient và một binary có con dấu loại trừ nhau. Ngoài ra, `NoNewPrivileges=` vô hiệu hoá mọi con dấu trong chuỗi, và nhiều directive hardening của systemd ngầm bật nó cho unit chạy bằng `User=`.

## 13. Bảng tổng hợp lab

Bảng dưới gom mọi lần chạy chương trình đo ở các mục trên. Cột "Con" là process con mà chương trình đo chạy qua `CHILD`.

<div align="center">

| Lần chạy | Người chạy | `prm` | `eff` | `amb` | `secure` | `llp` | `dlopen` | `open` | Con `prm` | Con `open` |
|:---|:---|:---:|:---:|:---:|:---:|:---:|:---:|:---:|:---:|:---:|
| Không con dấu (mục 5) | user | `0x0` | `0x0` | `0x0` | 0 | set | OK | `EACCES` | `0x0` | `EACCES` |
| Dấu `=ep` (mục 5) | user | `0x4` | `0x4` | `0x0` | 1 | unset | FAIL | OK | `0x0` | `EACCES` |
| Dấu `=p` (mục 5) | user | `0x4` | `0x0` | `0x0` | 1 | unset | FAIL | `EACCES` | `0x0` | `EACCES` |
| Dấu `=ep` trên mount `nosuid` (mục 5.2) | user | `0x0` | `0x0` | `0x0` | 0 | set | OK | `EACCES` | `0x0` | `EACCES` |
| Root chạy bản dấu `=ep` (mục 6) | root | `0x1ffffffffff` | `0x1ffffffffff` | `0x0` | 0 | set | OK | OK | `0x1ffffffffff` | OK |
| Bản tĩnh dấu `=p` (mục 7.2) | user | `0x4` | `0x0` | `0x0` | 1 | unset | skip | `EACCES` | `0x0` | `EACCES` |
| Script dấu `=ep` (mục 9) | user | `0x0` | `0x0` | `0x0` | 0 | set | OK | `EACCES` | `0x0` | `EACCES` |
| Launcher gọi trực tiếp (mục 11) | user | `0x4` | `0x4` | `0x4` | 0 | unset | FAIL | OK | `0x4` | OK |
| Wrapper rồi launcher (mục 11) | user | `0x4` | `0x4` | `0x4` | 0 | set | OK | OK | `0x4` | OK |
| Bản copy `setpriv` dấu `=p` (mục 12) | user | `0x4` | `0x4` | `0x4` | 0 | unset | FAIL | OK | `0x4` | OK |

</div>

Chỉ dòng "Wrapper rồi launcher" vừa có quyền ở cả cha lẫn con, vừa giữ được `LD_LIBRARY_PATH`.

## 14. Sai lầm thường gặp

- **"setcap lên script là xong."** Con dấu và bit setuid trên script không bao giờ được đọc. Credential lấy từ interpreter (mục 9).
- **"setcap python3 hay bash để một script có cap."** Làm vậy là cấp cap cho mọi script và mọi user chạy interpreter đó.
- **"Inheritable là thứ process con sẽ thừa hưởng."** Với non-root, inheritable chỉ thành permitted qua `pI & fI` của file đích. `execve` một file thường giữ `CapInh` nhưng `CapPrm` về 0. Thứ thật sự đi qua `execve` thường là ambient (mục 6, 10).
- **"Cờ effective của file đặt riêng cho từng cap."** Nó là một bit duy nhất, không phải một tập (mục 5).
- **"Process có cap thì nâng ambient được."** `PR_CAP_AMBIENT_RAISE` cần cap trong cả permitted và inheritable, và securebit `NO_CAP_AMBIENT_RAISE` phải tắt (mục 10).
- **"Ambient đi qua mọi execve."** Ambient bị xoá khi `exec` file có con dấu được tôn trọng, kể cả con dấu rỗng, hoặc khi đổi set-ID (mục 6).
- **"Ambient bật chế độ an toàn."** Không. Ngược lại, con dấu file, kể cả `=p`, bật `AT_SECURE` với non-root (mục 7).
- **"AT_SECURE nghĩa là chương trình đã nhận cap."** Dưới `no_new_privs`, hoặc khi bị ptrace bởi tracer không đặc quyền, file có cờ effective vẫn cho `AT_SECURE = 1`. Nhưng permitted không được cấp thêm.
- **"Chương trình có con dấu vẫn dùng được `LD_LIBRARY_PATH` và `TMPDIR`."** glibc xoá chúng, và chương trình nó `exec` sau đó cũng không thấy chúng nữa (mục 7, 8).
- **"Test bằng root cho nhanh."** Root có đủ 41 cap, `AT_SECURE = 0` và giữ nguyên biến môi trường, nên mọi vấn đề bị giấu. Phải test bằng đúng user của service (mục 6).
- **"`access(2)` cho biết chương trình có đọc được file không."** Với real uid khác 0, `access()` xoá tập effective trước khi kiểm (`access_override_creds` trong [`fs/open.c`](https://raw.githubusercontent.com/torvalds/linux/v6.8/fs/open.c)). Nó bỏ qua capability. Hãy thử `open()` thật, hoặc dùng `faccessat(..., AT_EACCESS)`.
- **"`chown` chỉ xoá cap khi đổi owner."** Mọi `chown` lên file không phải thư mục đều xoá con dấu, kể cả `chown` sang chính owner cũ. `chmod` thì không (mục 5.1).
- **"Ghi vào binary có dấu luôn xoá cap."** Đúng trên tmpfs và ext4, sai trên OpenZFS 2.2.2 (mục 5.1).
- **"nosuid chỉ ảnh hưởng bit setuid."** Nó bỏ qua cả con dấu capability (mục 5.2).
- **"`getcap` in ra cap là cap có tác dụng."** Trên script, trên mount `nosuid`, hay với xattr bản 3 không khớp user namespace, kernel vẫn bỏ qua con dấu.
- **"`setpriv --ambient-caps` thất bại thì báo lỗi."** Khi `PR_CAP_AMBIENT_RAISE` trả `EPERM`, nó bỏ qua lỗi và vẫn trả mã 0, khác với `--inh-caps` và `--bounding-set`.

## 15. Tóm tắt nhanh (cheat sheet)

- **Capability** chia root thành 41 bit trên kernel `6.8`. Kernel chỉ kiểm tập effective. Capability thuộc về từng thread.
- **Năm tập**: permitted (kho), effective (đang cầm), inheritable (giấy giới thiệu, cần file đồng ý), bounding (trần cứng), ambient (đi qua `execve` thường, tự xuống con). Bất biến $A \subseteq P \cap I$.
- **`CAP_DAC_READ_SEARCH` (`0x4`)** cho đọc mọi file và đi vào mọi thư mục. Không ghi, không chạy. Chi tiết ở [note riêng](types/CAP_DAC_READ_SEARCH/CAP_DAC_READ_SEARCH.md).
- **`execve`** tính lại cap theo công thức, `fork` chép nguyên. Con dấu file không tới process con, ambient thì tới.
- **Chế độ an toàn** (`AT_SECURE = 1`): non-root được nâng quyền qua con dấu hay setuid thì glibc xoá `LD_LIBRARY_PATH`, `LD_PRELOAD`, `TMPDIR`, kể cả với binary tĩnh. Ambient không bật nó.
- **Script không mang cap**: credential lấy từ interpreter. Đừng `setcap` interpreter.
- **Launcher mẫu**: binary tĩnh, dấu `=p`, đích `exec` cố định, quyền `0750 root:<group>`, `setcap` sau `chown`. Gọi `capset` vào inheritable rồi `prctl(PR_CAP_AMBIENT_RAISE)`. Wrapper `/bin/sh` cất `LD_LIBRARY_PATH` và `TMPDIR` vào `MDD_STASH_*`, launcher đặt lại.
- **Hai kênh độc lập**: biến môi trường do user space truyền lúc `execve`, glibc lọc khi ở chế độ an toàn. Capability do kernel tính lại.
- **Ranh giới an ninh**: ai chạy được launcher là có cap. Coi group được phép là group nắm cap.
- **Kiểm chứng**: `getcap file`, `grep ^Cap /proc/PID/status`, `capsh --decode`, và `getauxval(AT_SECURE)` trong chương trình.
- **`setcap` thay cả bộ**: đọc `getcap` rồi nối thêm. `chown`, truncate và cài gói xoá con dấu, nên `setcap` chạy sau cùng. Mount `nosuid` bỏ qua con dấu.

## 16. Nguồn tham khảo

- Linux man-pages - [`capabilities(7)`](https://man7.org/linux/man-pages/man7/capabilities.7.html) - định nghĩa năm tập, công thức biến đổi khi `execve`, luật ambient. Tài liệu gốc quan trọng nhất.
- Linux man-pages - [`ld.so(8)`](https://man7.org/linux/man-pages/man8/ld.so.8.html) - mục "Secure-execution mode": khi nào bật và biến nào bị xoá.
- Linux man-pages - [`PR_CAP_AMBIENT(2const)`](https://man7.org/linux/man-pages/man2/PR_CAP_AMBIENT.2const.html) và [`PR_CAP_AMBIENT_RAISE(2const)`](https://man7.org/linux/man-pages/man2/PR_CAP_AMBIENT_RAISE.2const.html) - API nâng ambient và điều kiện có trong P và I.
- Linux man-pages - [`execve(2)`](https://man7.org/linux/man-pages/man2/execve.2.html) - interpreter script, bỏ qua setuid trên script, mount `nosuid`.
- Linux man-pages - [`cap_text_formats(7)`](https://man7.org/linux/man-pages/man7/cap_text_formats.7.html) - cú pháp `=p`, `=ep`, `+`, `-` của `setcap`.
- Linux kernel `v6.8` - [`security/commoncap.c`](https://raw.githubusercontent.com/torvalds/linux/v6.8/security/commoncap.c) - `cap_bprm_creds_from_file` hiện thực công thức `execve` và điều kiện `secureexec`.
- glibc 2.35 - [`sysdeps/generic/unsecvars.h`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/sysdeps/generic/unsecvars.h) và [`elf/rtld.c`](https://raw.githubusercontent.com/bminor/glibc/glibc-2.35/elf/rtld.c) - danh sách biến bị xoá và nơi xoá.
- Andy Lutomirski - [commit `58319057b784` "capabilities: ambient capabilities"](https://git.kernel.org/pub/scm/linux/kernel/git/torvalds/linux.git/commit/?id=58319057b7847667f0c9585b9de0e8932b0fdb08) (Linux 4.3, 2015) - vì sao ambient ra đời.
- LWN - [*Inheriting capabilities*](https://lwn.net/Articles/632520/) (Jake Edge, 2015) - động cơ thực tế của ambient.
