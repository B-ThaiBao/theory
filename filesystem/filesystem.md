# Filesystem

> Note này là note đầu của nhóm filesystem, chỉ cần biết file và thư mục ở mức người dùng. Note lấy ext4 làm ví dụ chính: mỗi cấu trúc được đọc ra từ byte thật, kèm link tới dòng kernel hay e2fsprogs định nghĩa nó. Các note sau đi sâu từng phần: [block_device.md](block_device/block_device.md) cho tầng ổ đĩa bên dưới, [inode.md](inode/inode.md) cho inode, [sparse_file.md](sparse_file/sparse_file.md) cho hole, [ntfs.md](ntfs.md) cho NTFS.
>
> Điều đáng ngạc nhiên nhất: `mount -o ro` vẫn ghi lên đĩa. Nếu journal còn transaction chưa replay, kernel replay nó lúc mount, kể cả khi mount chỉ đọc. Lab ở mục 9.3 mount read-only một image ext4 chụp lúc đang chạy, và 7 block của image đổi. Muốn chắc chắn không ghi gì thì phải thêm `noload` và đặt thiết bị read-only.
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel 6.8, e2fsprogs 1.46.5, util-linux 2.37.2, GCC 11.4, trên máy x86-64 có 22 CPU (Intel Core Ultra 7 165H). Lab không cần mount chạy thẳng trên file image, không cần root. Lab cần mount chạy trong container Docker `ubuntu:22.04` với cờ `--privileged`, trên loop device gắn vào file image, nên không đụng tới ổ thật. Khi cần, container cài thêm dosfstools 4.2, exfatprogs 1.1.3, ntfs-3g 2021.8.22, squashfs-tools 4.5, xfsprogs 5.13, btrfs-progs 5.16.2 và sqlite3 3.37.2. Code MDD được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/): backend ở commit `ee165fd3`, OPD ở commit `144ca299`, `make_disk.sh` ở umbrella commit `738497b4`, và `grub-default.cfg` lấy từ squashfs của repo `fs` commit `1fb07156`. Riêng trong `Utils.h`, hai hằng số dùng để làm rối mật khẩu được thay bằng chữ `redacted`, số dòng giữ nguyên.

## 1. Ý chính cần nắm

> Filesystem là một cấu trúc dữ liệu nằm trên dãy block của ổ. Ở ext4, superblock nằm ở vị trí cố định, byte 1024. Từ superblock tìm được bảng mô tả group, và từ đó tìm được bitmap và bảng inode của từng group. Mọi thao tác với file chỉ là đọc và sửa các bảng đó. Filesystem đúng khi các bảng khớp nhau, kể cả khi mất điện giữa hai lần ghi. Giữ cho chúng khớp nhau là việc của journal.

- **Là gì**: quy ước xếp tên, metadata và dữ liệu lên một block device, cùng phần mềm làm theo quy ước đó. Phần mềm gồm driver trong kernel và các công cụ như `mkfs`, `fsck`. Cùng một ổ format được thành ext4, FAT32 hay NTFS (mục 10).
- **Để làm gì**: biến một dãy block đánh số thành file có tên, có quyền, tìm được theo đường dẫn. Nhiều chương trình dùng chung một ổ mà không ghi đè lên nhau (mục 2).
- **Vì sao cần hiểu**: nhiều hành vi khó hiểu đến từ cấu trúc trên đĩa. File 1 byte tốn 4 KiB (mục 3). `rm` không xoá byte nào của dữ liệu (mục 7). `df` còn chỗ nhưng user không phải root không ghi được hết (mục 6.5). Rút USB ngay sau khi ghi thì file đã `fsync` vẫn còn, nhờ journal (mục 8). MDD chọn filesystem cho từng partition và kiểm ổ đích theo đúng các giới hạn này (mục 11).

## 2. Bài toán của filesystem

Ổ đĩa chỉ cho đọc ghi theo số block ([block_device.md](block_device/block_device.md) mục 2). Mọi thứ khác do filesystem dựng lên. Nó phải làm năm việc:

<div align="center">

| Việc | Ví dụ | ext4 làm thế này | Mục |
|:---|:---|:---|:---|
| Đặt tên | `/etc/hosts` nằm ở đâu | Thư mục là một file chứa các cặp tên và số inode | 5 |
| Cấp phát | Ghi 10 KiB thì dùng block nào | Bitmap đánh dấu block trống, cấp từng dải block liền nhau | 6 |
| Metadata | Ai sở hữu, cỡ bao nhiêu, sửa lúc nào | Mỗi file một inode trong bảng inode | [inode.md](inode/inode.md) |
| Nhất quán khi mất điện | Mất điện giữa hai lần ghi | Ghi vào journal trước, rồi mới ghi về vị trí chính (home location) | 8 |
| Gắn vào cây thư mục | USB hiện ra ở `/media/usb` | Mount gắn filesystem vào một thư mục | 9 |

</div>

Các việc này đụng tới nhiều block cùng lúc. Lab dưới đây format một image 64 MiB, mount rồi umount một lần để lấy trạng thái gốc, rồi chép image ra `base.img`. Sau đó nó mount lại, tạo một file 6 byte bằng `echo hello > /mnt/a.txt`, và umount. Cuối cùng nó so hai image theo từng block 4 KiB. Cột `bytes` là số byte khác nhau trong block đó. Vai trò của từng block lấy từ `dumpe2fs`, `debugfs` và nhật ký của journal. Các phần sau in byte nào của hai bitmap đổi, các entry của thư mục gốc, và trường chứa từng byte đổi. Lệnh cuối chạy lại cả lab 15 lần và đếm kết quả.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Creates one small file on a fresh ext4 image through the kernel and lists
# every 4096-byte block that changed, with the role of each block. Then it
# explains the byte counts: changed bitmap bytes, root directory entries,
# the on-disk field of every changed byte, and a check of the journal copies.
# The last line is a summary, so repeated runs can be counted.
# Mounting needs root, so run it in a privileged container:
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/onefile.sh
set -eu
export LC_ALL=C
cd /work

# A 64 MiB ext4 image; mkfs zeroes the inode table and the journal itself,
# so no background thread writes to the image later.
rm -f fs.img base.img
truncate -s 64M fs.img
mkfs.ext4 -q -F -b 4096 -E lazy_itable_init=0,lazy_journal_init=0 -L lab fs.img

loop=$(losetup --find --show fs.img)
if [[ ! $loop =~ ^/dev/loop[0-9]+$ ]]; then
    echo "unexpected loop device: $loop"
    exit 1
fi
trap 'umount /mnt 2>/dev/null || true; [ -z "$loop" ] || losetup -d "$loop"' EXIT

# Mount once without changes, so the baseline holds what any mount writes.
mount "$loop" /mnt
umount /mnt
cp --sparse=always fs.img base.img

# Mount again and create one file.
mount "$loop" /mnt
echo hello > /mnt/a.txt
umount /mnt
losetup -d "$loop"
loop=""

# Roles, one "first last role" line per area. Metadata areas from dumpe2fs:
layout() {
    dumpe2fs fs.img 2>/dev/null |
        grep -oE '(Primary superblock|Group descriptors|Reserved GDT blocks|Block bitmap|Inode bitmap|Inode table) at [0-9]+(-[0-9]+)?' |
        awk -F' at ' '{ n = split($2, r, "-"); print r[1], r[n], tolower($1) }'
}

# Blocks of one file or directory.
file_blocks() {
    debugfs -R "blocks $1" fs.img 2>/dev/null |
        awk -v role="$2" '{ for (i = 1; i <= NF; i++) print $i, $i, role }'
}

# Journal blocks: block 0 of inode 8 is the journal superblock, journal
# block i holds the log. logdump -O also reads transactions already checkpointed.
journal_roles() {
    local phys
    phys=$(debugfs -R 'blocks <8>' fs.img 2>/dev/null)
    debugfs -R 'logdump -aO' fs.img 2>/dev/null | awk -v phys="$phys" '
        BEGIN { split(phys, p, " "); print p[1], p[1], "journal superblock" }
        /^Found expected sequence/ {
            seq = $4 + 0; nr = $NF; kind = substr($7, 2)
            print p[nr + 1], p[nr + 1], "journal block " nr ": " kind ", transaction " seq
        }
        /logged at journal block/ {
            nr = $8
            print p[nr + 1], p[nr + 1], "journal block " nr ": copy of block " $3 ", transaction " seq
        }'
}

all_roles() {
    layout
    file_blocks / "root directory"
    file_blocks /a.txt "data of /a.txt"
    journal_roles
}

# Value of one dumpe2fs -h field, e.g. "Inode size".
sb_field() {
    dumpe2fs -h fs.img 2>/dev/null | awk -F':[ \t]*' -v f="$1" '$1 == f { print $2 }'
}

# The 4096 bytes of block $2 of image $1, one decimal value per line.
block_bytes() {
    od -An -v -tu1 -w1 -j $(($2 * 4096)) -N 4096 "$1"
}

# Directory entries of block $2 in image $1: "offset inode rec_len name".
dir_entries() {
    block_bytes "$1" "$2" | awk '
        { b[NR - 1] = $1 }
        END {
            for (off = 0; off < 4096; off += rec) {
                ino = b[off] + 256 * b[off + 1] + 65536 * b[off + 2] + 16777216 * b[off + 3]
                rec = b[off + 4] + 256 * b[off + 5]
                name = ""
                for (i = 0; i < b[off + 6]; i++) name = name sprintf("%c", b[off + 8 + i])
                if (b[off + 7] == 222) name = "(tail)"
                print off, ino, rec, name
                if (rec < 12) break
            }
        }'
}

inode_size=$(sb_field "Inode size")
root_block=$(debugfs -R "blocks /" fs.img 2>/dev/null | awk '{ print $1 }')
read -r bbitmap ibitmap itable < <(dumpe2fs fs.img 2>/dev/null | awk '
    /Block bitmap at/ { b = $4 } /Inode bitmap at/ { i = $4 } /Inode table at/ { split($4, t, "-") }
    END { print b, i, t[1] }')

# cmp -l prints one line per differing byte: 1-based offset, old, new (octal).
diffs=$(cmp -l base.img fs.img || true)

# Part 1: the changed blocks and their roles.
table=$(awk -v isz="$inode_size" '
    NR == FNR { first[NR] = $1; last[NR] = $2; $1 = $2 = ""; role[NR] = substr($0, 3); nroles = NR; next }
    {
        off = $1 - 1; b = int(off / 4096)
        if (!(b in bytes)) order[++nblocks] = b
        bytes[b]++
        slot = int((off % 4096) / isz)
        if (!((b, slot) in seen)) { seen[b, slot] = 1; slots[b] = slots[b] " " slot }
    }
    function describe(b,    i, j, s, n, k, list) {
        for (i = 1; i <= nroles; i++) {
            if (b < first[i] || b > last[i]) continue
            if (role[i] != "inode table") return role[i]
            s = (b - first[i]) * (4096 / isz) + 1
            n = split(slots[b], k, " ")
            list = ""
            for (j = 1; j <= n; j++) list = list " " (s + k[j])
            return "inode table, inodes " s "-" (s + 4096 / isz - 1) ", changed:" list
        }
        return "unknown"
    }
    END {
        for (i = 1; i <= nblocks; i++) printf "%5d  %5d  %s\n", order[i], bytes[order[i]], describe(order[i])
    }' <(all_roles) - <<<"$diffs")
echo "== changed blocks (4096 bytes each)"
printf "%5s  %5s  %s\n" block bytes role
echo "$table"

# Part 2: changed bitmap bytes. Bit i of byte k is block 8k+i or inode 8k+i+1.
echo "== changed bitmap bytes"
printf "%5s  %4s  %4s  %4s  %s\n" block byte old new "bits stand for"
awk -v bb="$bbitmap" -v ib="$ibitmap" '
    function oct(s,    i, n) { for (i = 1; i <= length(s); i++) n = n * 8 + substr(s, i, 1); return n }
    {
        off = $1 - 1; b = int(off / 4096); k = off % 4096
        if (b == bb) what = "blocks " (8 * k) "-" (8 * k + 7)
        else if (b == ib) what = "inodes " (8 * k + 1) "-" (8 * k + 8)
        else next
        printf "%5d  %4d  0x%02x  0x%02x  %s\n", b, k, oct($2), oct($3), what
    }' <<<"$diffs"

# Part 3: root directory entries before and after, as "inode (rec_len)".
echo "== root directory entries (block $root_block): inode (rec_len)"
printf "%5s  %-11s  %-10s  %s\n" off name base.img fs.img
{
    dir_entries base.img "$root_block" | sed 's/^/base /'
    dir_entries fs.img "$root_block" | sed 's/^/new /'
} | awk '
    { name[$2] = $5; val[$1, $2] = $3 " (" $4 ")" }
    END {
        for (k in name) {
            before = "-"
            if (("base", k) in val) before = val["base", k]
            printf "%5d  %-11s  %-10s  %s\n", k, name[k], before, val["new", k]
        }
    }' | sort -n

# Part 4: the on-disk field of every changed byte. One table row per field:
# structure, offset inside the structure (from the kernel's ext4 docs), size.
fields() {
    cat <<'EOF'
sb 0x0C 4 s_free_blocks_count_lo
sb 0x10 4 s_free_inodes_count
sb 0x2C 4 s_mtime
sb 0x30 4 s_wtime
sb 0x34 2 s_mnt_count
sb 0x3A 2 s_state
sb 0x60 4 s_feature_incompat
sb 0x88 64 s_last_mounted
sb 0x178 8 s_kbytes_written
sb 0x3FC 4 s_checksum
gd 0x0C 2 bg_free_blocks_count_lo
gd 0x0E 2 bg_free_inodes_count_lo
gd 0x10 2 bg_used_dirs_count_lo
gd 0x12 2 bg_flags
gd 0x18 2 bg_block_bitmap_csum_lo
gd 0x1A 2 bg_inode_bitmap_csum_lo
gd 0x1C 2 bg_itable_unused_lo
gd 0x1E 2 bg_checksum
gd 0x38 2 bg_block_bitmap_csum_hi
gd 0x3A 2 bg_inode_bitmap_csum_hi
dirent 0x0 4 inode
dirent 0x4 2 rec_len
dirent 0x6 1 name_len
dirent 0x7 1 file_type
dirent 0x8 255 name
tail 0x8 4 det_checksum
jsb 0x18 4 s_sequence
jsb 0x1C 4 s_start
jsb 0x28 4 s_feature_incompat
jsb 0x50 1 s_checksum_type
jsb 0x58 4 s_head
jsb 0xFC 4 s_checksum
inode 0x0 2 i_mode
inode 0x4 4 i_size_lo
inode 0x8 4 i_atime
inode 0xC 4 i_ctime
inode 0x10 4 i_mtime
inode 0x1A 2 i_links_count
inode 0x1C 4 i_blocks_lo
inode 0x20 4 i_flags
inode 0x24 4 l_i_version
inode 0x28 2 eh_magic
inode 0x2A 2 eh_entries
inode 0x2C 2 eh_max
inode 0x34 4 ee_block
inode 0x38 2 ee_len
inode 0x3C 4 ee_start_lo
inode 0x64 4 i_generation
inode 0x7C 2 l_i_checksum_lo
inode 0x80 2 i_extra_isize
inode 0x82 2 i_checksum_hi
inode 0x84 4 i_ctime_extra
inode 0x88 4 i_mtime_extra
inode 0x8C 4 i_atime_extra
inode 0x90 4 i_crtime
inode 0x94 4 i_crtime_extra
EOF
}

# Structures to look into: "block start length kind label".
structures() {
    echo "0 1024 1024 sb superblock"
    echo "1 0 64 gd descriptor of group 0"
    dir_entries fs.img "$root_block" | awk -v b="$root_block" '{
        if ($4 == "(tail)") print b, $1, $3, "tail", "dirent tail at " $1
        else print b, $1, $3, "dirent", "entry " $4 " at " $1
    }'
    debugfs -R 'blocks <8>' fs.img 2>/dev/null | awk '{ print $1, 0, 1024, "jsb", "journal superblock" }'
    for ((i = 0; i < 4096 / inode_size; i++)); do
        echo "$itable $((i * inode_size)) $inode_size inode inode $((i + 1))"
    done
}

echo "== changed bytes by field (block, structure: offset in it, field, bytes)"
awk '
    function hex(s,    i, n) { for (i = 3; i <= length(s); i++) n = n * 16 + index("0123456789ABCDEF", substr(s, i, 1)) - 1; return n }
    function oct(s,    i, n) { for (i = 1; i <= length(s); i++) n = n * 8 + substr(s, i, 1); return n }
    FILENAME == "-" {
        off = $1 - 1; b = int(off / 4096); k = off % 4096
        for (s = 1; s <= ns; s++)
            if (sb[s] == b && k >= sstart[s] && k < sstart[s] + slen[s]) break
        if (s > ns) next
        rel = k - sstart[s]; name = "(unlisted)"; fo = rel
        for (f = 1; f <= nf; f++)
            if (fkind[f] == skind[s] && rel >= foff[f] && rel < foff[f] + fsize[f]) { name = fname[f]; fo = foff[f]; break }
        key = s SUBSEP name
        if (!(key in cnt)) { forder[s] = forder[s] SUBSEP name; fstart[key] = fo }
        cnt[key]++; total[s]++
        next
    }
    NF == 4 { nf++; fkind[nf] = $1; foff[nf] = hex($2); fsize[nf] = $3; fname[nf] = $4; next }
    { ns++; sb[ns] = $1; sstart[ns] = $2; slen[ns] = $3; skind[ns] = $4; $1 = $2 = $3 = $4 = ""; slabel[ns] = substr($0, 5) }
    END {
        for (s = 1; s <= ns; s++) {
            if (!(s in total)) continue
            line = sprintf("%5d  %s, %d bytes:", sb[s], slabel[s], total[s])
            n = split(substr(forder[s], 2), names, SUBSEP)
            for (j = 1; j <= n; j++) {
                item = sprintf(" 0x%X %s %d", fstart[s, names[j]], names[j], cnt[s, names[j]])
                if (j < n) item = item ","
                if (length(line item) > 94) { print line; line = "      " }
                line = line item
            }
            print line
        }
    }' <(fields) <(structures) - <<<"$diffs"

# Part 5: the journal area was all zero in base.img, so for a log block the
# bytes column equals the number of non-zero bytes after. A bitmap copy has
# the group's part, then padding bits set to 1 for blocks/inodes that do not
# exist. The image has one group, so its part covers all blocks/inodes.
nonzero() {
    block_bytes "$1" "$2" | awk -v from="$3" -v to="$4" -v val="$5" '
        NR - 1 >= from && NR - 1 <= to && ($1 == val || (val == "nz" && $1 != 0)) { n++ }
        END { print n + 0 }'
}
nlog=0; zero_before=0; equal=0
while read -r blk nbytes rest; do
    [[ $rest == "journal block "* ]] || continue
    nlog=$((nlog + 1))
    [ "$(nonzero base.img "$blk" 0 4095 nz)" -eq 0 ] && zero_before=$((zero_before + 1))
    [ "$(nonzero fs.img "$blk" 0 4095 nz)" -eq "$nbytes" ] && equal=$((equal + 1))
done <<<"$table"
echo "== $nlog journal log blocks: all zero in base.img: $zero_before, bytes = non-zero bytes in fs.img: $equal"
printf "%5s  %13s  %5s  %10s  %8s  %9s  %4s\n" block "copy of block" bytes "group part" non-zero padding 0xff
while read -r blk nbytes rest; do
    copied=$(sed -n 's/.*copy of block \([0-9]*\),.*/\1/p' <<<"$rest")
    if [[ $copied == "$ibitmap" ]]; then
        part=$(( $(sb_field "Inodes per group") / 8 ))
    elif [[ $copied == "$bbitmap" ]]; then
        part=$(( $(sb_field "Block count") / 8 ))
    else
        continue
    fi
    printf "%5d  %13d  %5d  %10s  %8d  %9s  %4d\n" "$blk" "$copied" "$nbytes" "0-$((part - 1))" \
        "$(nonzero fs.img "$blk" 0 $((part - 1)) nz)" "$part-4095" "$(nonzero fs.img "$blk" "$part" 4095 255)"
done <<<"$table"

# Summary: which blocks changed outside the journal, how many inside it,
# and how many transactions the journal holds.
awk '
    $3 != "journal" { out++; list = list " " $1 }
    $3 == "journal" { in_j++ }
    / commit, / { tx++ }
    END {
        printf "== %d blocks changed outside the journal (%s), %d inside it, %d transaction%s\n",
            out, substr(list, 2), in_j, tx, (tx == 1 ? "" : "s")
    }
' <<<"$table"
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/onefile.sh
# -> == changed blocks (4096 bytes each)
# -> block  bytes  role
# ->     0     12  primary superblock
# ->     1     13  group descriptors
# ->     9      1  block bitmap
# ->    10     16  root directory
# ->    15      8  journal superblock
# ->    16     44  journal block 1: descriptor, transaction 2
# ->    17   2050  journal block 2: copy of block 25, transaction 2
# ->    18     21  journal block 3: copy of block 1, transaction 2
# ->    19    228  journal block 4: copy of block 41, transaction 2
# ->    20     41  journal block 5: copy of block 10, transaction 2
# ->    21    116  journal block 6: copy of block 0, transaction 2
# ->    22   2307  journal block 7: copy of block 9, transaction 2
# ->    23     18  journal block 8: commit, transaction 2
# ->    24     16  journal block 9: descriptor, transaction 3
# ->    25      1  inode bitmap
# ->    26    227  journal block 10: copy of block 41, transaction 3
# ->    27     18  journal block 11: commit, transaction 3
# ->    41     68  inode table, inodes 1-16, changed: 2 12
# ->  2065      6  data of /a.txt
# -> == changed bitmap bytes
# -> block  byte   old   new  bits stand for
# ->     9   258  0x01  0x03  blocks 2064-2071
# ->    25     1  0x07  0x0f  inodes 9-16
# -> == root directory entries (block 10): inode (rec_len)
# ->   off  name         base.img    fs.img
# ->     0  .            2 (12)      2 (12)
# ->    12  ..           2 (12)      2 (12)
# ->    24  lost+found   11 (4060)   11 (20)
# ->    44  a.txt        -           12 (4040)
# ->  4084  (tail)       0 (12)      0 (12)
# -> == changed bytes by field (block, structure: offset in it, field, bytes)
# ->     0  superblock, 12 bytes: 0xC s_free_blocks_count_lo 1, 0x10 s_free_inodes_count 1,
# ->        0x34 s_mnt_count 1, 0x88 s_last_mounted 4, 0x178 s_kbytes_written 1, 0x3FC s_checksum 4
# ->     1  descriptor of group 0, 13 bytes: 0xC bg_free_blocks_count_lo 1,
# ->        0xE bg_free_inodes_count_lo 1, 0x18 bg_block_bitmap_csum_lo 2,
# ->        0x1A bg_inode_bitmap_csum_lo 2, 0x1C bg_itable_unused_lo 1, 0x1E bg_checksum 2,
# ->        0x38 bg_block_bitmap_csum_hi 2, 0x3A bg_inode_bitmap_csum_hi 2
# ->    10  entry lost+found at 24, 2 bytes: 0x4 rec_len 2
# ->    10  entry a.txt at 44, 10 bytes: 0x0 inode 1, 0x4 rec_len 2, 0x6 name_len 1,
# ->        0x7 file_type 1, 0x8 name 5
# ->    10  dirent tail at 4084, 4 bytes: 0x8 det_checksum 4
# ->    15  journal superblock, 8 bytes: 0x18 s_sequence 1, 0x28 s_feature_incompat 1,
# ->        0x50 s_checksum_type 1, 0x58 s_head 1, 0xFC s_checksum 4
# ->    41  inode 2, 13 bytes: 0x24 l_i_version 1, 0x7C l_i_checksum_lo 2, 0x82 i_checksum_hi 2,
# ->        0x84 i_ctime_extra 4, 0x88 i_mtime_extra 4
# ->    41  inode 12, 55 bytes: 0x0 i_mode 2, 0x4 i_size_lo 1, 0x8 i_atime 4, 0xC i_ctime 4,
# ->        0x10 i_mtime 4, 0x1A i_links_count 1, 0x1C i_blocks_lo 1, 0x20 i_flags 1,
# ->        0x24 l_i_version 1, 0x28 eh_magic 2, 0x2A eh_entries 1, 0x2C eh_max 1, 0x38 ee_len 1,
# ->        0x3C ee_start_lo 2, 0x64 i_generation 4, 0x7C l_i_checksum_lo 2, 0x80 i_extra_isize 1,
# ->        0x82 i_checksum_hi 2, 0x84 i_ctime_extra 4, 0x88 i_mtime_extra 4, 0x8C i_atime_extra 4,
# ->        0x90 i_crtime 4, 0x94 i_crtime_extra 4
# -> == 11 journal log blocks: all zero in base.img: 11, bytes = non-zero bytes in fs.img: 11
# -> block  copy of block  bytes  group part  non-zero    padding  0xff
# ->    17             25   2050      0-2047         2  2048-4095  2048
# ->    22              9   2307      0-2047       259  2048-4095  2048
# -> == 7 blocks changed outside the journal (0 1 9 10 25 41 2065), 12 inside it, 2 transactions
for i in $(seq 15); do docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/onefile.sh | tail -n 1; done | sort | uniq -c
# ->      13 == 7 blocks changed outside the journal (0 1 9 10 25 41 2065), 12 inside it, 2 transactions
# ->       2 == 7 blocks changed outside the journal (0 1 9 10 25 41 2065), 9 inside it, 1 transaction
```

</details>

Bảng dưới giải thích cột `bytes`, theo phần `changed bytes by field` của output:

<div align="center">

| Block | Bytes | Byte nào đổi |
|:---|---:|:---|
| 0, superblock | 12 | Bộ đếm block trống và inode trống, `s_mnt_count`, `s_last_mounted` thành `/mnt` (4 byte), `s_kbytes_written`, checksum (4 byte) |
| 1, GDT | 13 | Hai bộ đếm của group 0, `bg_itable_unused`, checksum của hai bitmap (8 byte), checksum của descriptor (2 byte) |
| 9, block bitmap | 1 | Byte 258 từ `0x01` thành `0x03`: bit của block 2065 |
| 10, thư mục gốc | 16 | `rec_len` của `lost+found` (2 byte), entry `a.txt` (10 byte), checksum ở tail (4 byte) |
| 15, superblock của journal | 8 | `s_sequence`, `s_head`, cờ tính năng và loại checksum mà jbd2 chỉ ghi ở lần commit đầu, checksum (4 byte) |
| 25, inode bitmap | 1 | Byte 1 từ `0x07` thành `0x0f`: bit của inode 12 |
| 41, bảng inode | 68 | Inode 12 mới (55 byte), inode 2 của thư mục gốc đổi thời gian và checksum (13 byte) |
| 2065, data | 6 | `hello` và ký tự xuống dòng |
| 16-27, log của journal | - | Vùng log toàn 0 trước đó, nên `bytes` là số byte khác 0 của block mới |

</div>

Hai bản sao bitmap có 2048 byte `0xFF` ở nửa sau. Group 0 của image 64 MiB chỉ có 16384 block và 16384 inode, nên chỉ dùng 2048 byte đầu của mỗi bitmap. Các bit còn lại ứng với block và inode không tồn tại, và luôn được bật ([ialloc.c dòng 55-66](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L55-L66)). Vì vậy 2050 = 2 + 2048, với 2 byte đầu chứa bit của inode 1 tới 12. Còn 2307 = 259 + 2048, với 259 byte đầu chứa bit của block 0 tới 2065.

- **Bảy lần ghi ở bảy chỗ khác nhau.** Ổ chỉ ghi xong từng lần ghi một, và mất điện có thể xảy ra giữa hai lần ghi. Mất điện khi mới ghi block bitmap thì block 2065 bị đánh dấu đã dùng mà không file nào trỏ tới, nên chỗ đó bị mất cho tới khi `e2fsck` đếm lại bitmap. Mất điện khi mới ghi bảng inode thì inode 12 trỏ tới block 2065 mà bitmap vẫn báo trống, nên một file sau có thể được cấp đè lên. OSTEP gọi đây là bài toán nhất quán khi sự cố (crash consistency) ([Arpaci-Dusseau, chương 42, trang 4-5](https://pages.cs.wisc.edu/~remzi/OSTEP/file-journaling.pdf)).
- **Journal chép metadata thêm một lần.** 12 block còn lại nằm trong vùng journal. Đó là superblock của journal (block 15), transaction 2 gồm 8 block (descriptor, sáu bản sao của block 25, 1, 41, 10, 0, 9, và commit), và transaction 3 gồm 3 block (descriptor, bản sao của block 41, và commit). Đây là cách ext4 giải bài toán trên. Mục 8.1 đọc từng byte của chúng.
- **Số transaction đổi giữa các lần chạy.** Vòng lặp ở cuối output chạy cả lab 15 lần: 13 lần có transaction 3 (12 block journal), 2 lần không có (9 block). Bảy block ngoài journal thì giống nhau ở cả 15 lần. Transaction 3 chỉ chép lại block 41, mục 8.1 giải thích vì sao.

## 3. Sector và block

Ổ đĩa đọc ghi theo sector logic, thường 512 byte, có ổ 4096 byte ([block_device.md](block_device/block_device.md) mục 2.2). Filesystem không cấp phát theo sector. Nó gom các sector liền nhau thành block, và block là đơn vị nhỏ nhất mà một file được cấp. Theo tài liệu ext4, một block dài từ 1 KiB tới 64 KiB, và số sector trong block phải là luỹ thừa của 2 ([blocks.rst dòng 6-10](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/blocks.rst?plain=1#L6-L10)). Cỡ block được chọn một lần lúc `mkfs`, và ghi vào superblock dưới dạng số mũ ([super.rst dòng 54-57](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/super.rst?plain=1#L54-L57)):

$$
\text{block size} = 2^{\,10 + \texttt{s\_log\_block\_size}}\ \text{byte}
$$

Với sector 512 byte và block 4096 byte, một block là 8 sector liền nhau.

Lab dưới đây format cùng một image 64 MiB với ba cỡ block, ghi năm file từ 1 tới 10000 byte, rồi đọc `st_blocks`. `st_blocks` đếm theo đơn vị 512 byte, không phụ thuộc cỡ block ([stat(2), trường `st_blocks`](https://manpages.ubuntu.com/manpages/jammy/en/man2/stat.2.html)). Cột `fs_blocks` đổi số đó ra block của filesystem. Phần sau đọc bố cục từ `dumpe2fs`, tính lại số block GDT dự phòng, rồi thử hai cỡ block mà kernel từ chối.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows that ext4 allocates whole blocks, that the block size fixed at mkfs
# sets the group layout (the reserved GDT blocks are recomputed from it), and
# that the kernel refuses a block size it cannot use (larger than the page, or
# smaller than the device's logical sector).
# Needs root for mount and losetup; run it in a privileged container:
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/blocks.sh
set -u -o pipefail
export LC_ALL=C
cd /work
mnt=/mnt/b
mkdir -p "$mnt"
loops=()

cleanup() {
    umount "$mnt" 2>/dev/null
    for l in "${loops[@]}"; do [[ -n $l ]] && losetup -d "$l"; done
    rm -f fs-*.img
}
trap cleanup EXIT

# Attach an image to a free loop device and set $dev; options go first.
attach() {
    dev=$(losetup --find --show "$@") || exit 1
    [[ $dev =~ ^/dev/loop[0-9]+$ ]] || { echo "bad loop name"; exit 1; }
    loops+=("$dev")
}

detach() {
    losetup -d "$1"
    loops=("${loops[@]/$1}")
}

# Hide what changes between runs: the loop number and the filesystem UUID.
hide() { sed -E '/^$/d; s#(/dev/)?loop[0-9]+#<loop>#g; s#[0-9a-f-]{36}#<uuid>#g'; }

# Run a command and print its messages without the varying parts.
show() { "$@" 2>&1 | hide; }

# Mount, then print the kernel lines about this loop device written after
# a unique marker line.
try_mount() {
    local dev=$1 marker
    marker="lab-B mount $(date +%s%N)"
    echo "$marker" > /dev/kmsg
    show mount -t ext4 "$dev" "$mnt" && echo "mounted, logical sector $(blockdev --getss "$dev")"
    dmesg --notime | sed -n "/$marker/,\$p" | grep "(${dev#/dev/})" | hide
    umount "$mnt" 2>/dev/null
}

field() { dumpe2fs -h "$1" 2>/dev/null | awk -F: -v k="$2" '$1 == k { gsub(/[ \t]/, "", $2); print $2 }'; }

echo "== files: whole blocks"
printf '%6s %6s %9s %10s %9s\n' bs size st_blocks allocated fs_blocks
for bs in 1024 2048 4096; do
    img=fs-$bs.img
    truncate -s 64M "$img"
    mkfs.ext4 -q -F -b "$bs" "$img"
    attach "$img"
    mount -t ext4 "$dev" "$mnt"
    for n in 1 1024 4096 4097 10000; do head -c "$n" /dev/zero > "$mnt/f$n"; done
    sync
    for n in 1 1024 4096 4097 10000; do
        b=$(stat -c %b "$mnt/f$n")
        printf '%6s %6s %9s %10s %9s\n' "$bs" "$n" "$b" $((b * 512)) $((b * 512 / bs))
    done
    umount "$mnt"
    detach "$dev"
done

echo "== layout from dumpe2fs"
printf '%6s %6s %10s %10s %6s %6s %7s\n' bs first blk/group ino/group groups isize rsv_gdt
for bs in 1024 2048 4096; do
    img=fs-$bs.img
    groups=$(dumpe2fs "$img" 2>/dev/null | grep -c '^Group [0-9]')
    printf '%6s %6s %10s %10s %6s %6s %7s\n' "$(field "$img" 'Block size')" \
        "$(field "$img" 'First block')" "$(field "$img" 'Blocks per group')" \
        "$(field "$img" 'Inodes per group')" "$groups" \
        "$(field "$img" 'Inode size')" "$(field "$img" 'Reserved GDT blocks')"
done

# ceil(a / b) as ext2fs_div_ceil() computes it.
div_ceil() { echo $(( $1 == 0 ? 0 : ($1 - 1) / $2 + 1 )); }

# Recompute "Reserved GDT blocks" step by step like calc_reserved_gdt_blocks()
# in e2fsprogs lib/ext2fs/initialize.c, from dumpe2fs fields.
echo "== reserved GDT blocks recomputed"
printf '%6s %6s %10s %8s %8s %9s %8s %4s %6s %8s\n' \
    bs blocks max_blocks rsv_grps desc/blk desc_blks uncapped cap capped dumpe2fs
for bs in 1024 2048 4096; do
    img=fs-$bs.img
    blocks=$(field "$img" 'Block count')
    first=$(field "$img" 'First block')
    bpg=$(field "$img" 'Blocks per group')
    # dumpe2fs prints the descriptor size only with 64bit; otherwise it is 32.
    dsize=$(field "$img" 'Group descriptor size')
    dsize=${dsize:-32}
    # Room for 1024 times the current size, but at most 2^32 - 1 blocks.
    max_blocks=$((0xffffffff))
    if ((blocks < max_blocks / 1024)); then max_blocks=$((blocks * 1024)); fi
    rsv_groups=$(div_ceil $((max_blocks - first)) "$bpg")
    gdpb=$((bs / dsize))
    groups=$(div_ceil $((blocks - first)) "$bpg")
    desc_blocks=$(div_ceil "$groups" "$gdpb")
    uncapped=$(($(div_ceil "$rsv_groups" "$gdpb") - desc_blocks))
    # EXT2_ADDR_PER_BLOCK: how many 4-byte block numbers fit in one block.
    cap=$((bs / 4))
    capped=$((uncapped > cap ? cap : uncapped))
    printf '%6s %6s %10s %8s %8s %9s %8s %4s %6s %8s\n' "$bs" "$blocks" "$max_blocks" \
        "$rsv_groups" "$gdpb" "$desc_blocks" "$uncapped" "$cap" "$capped" \
        "$(field "$img" 'Reserved GDT blocks')"
done

echo "== (a) 64 KiB blocks on a 4 KiB-page kernel"
truncate -s 64M fs-a.img
show mkfs.ext4 -q -F -b 65536 fs-a.img
attach fs-a.img
try_mount "$dev"
detach "$dev"

echo "== (b) 1 KiB blocks on a 4096-byte-sector device"
truncate -s 64M fs-b.img
attach --sector-size 4096 fs-b.img
show mkfs.ext4 -q -F -b 1024 "$dev"
detach "$dev"
mkfs.ext4 -q -F -b 1024 fs-b.img
attach --sector-size 4096 fs-b.img
try_mount "$dev"
detach "$dev"

echo "== (c) 4 KiB blocks on the same kind of device"
attach --sector-size 4096 fs-b.img
mkfs.ext4 -q -F -b 4096 "$dev"
try_mount "$dev"
detach "$dev"
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/blocks.sh
# -> == files: whole blocks
# ->     bs   size st_blocks  allocated fs_blocks
# ->   1024      1         2       1024         1
# ->   1024   1024         2       1024         1
# ->   1024   4096         8       4096         4
# ->   1024   4097        10       5120         5
# ->   1024  10000        20      10240        10
# ->   2048      1         4       2048         1
# ->   2048   1024         4       2048         1
# ->   2048   4096         8       4096         2
# ->   2048   4097        12       6144         3
# ->   2048  10000        20      10240         5
# ->   4096      1         8       4096         1
# ->   4096   1024         8       4096         1
# ->   4096   4096         8       4096         1
# ->   4096   4097        16       8192         2
# ->   4096  10000        24      12288         3
# -> == layout from dumpe2fs
# ->     bs  first  blk/group  ino/group groups  isize rsv_gdt
# ->   1024      1       8192       2048      8    256     256
# ->   2048      0      16384       8192      2    256      63
# ->   4096      0      32768      16384      1    256       7
# -> == reserved GDT blocks recomputed
# ->     bs blocks max_blocks rsv_grps desc/blk desc_blks uncapped  cap capped dumpe2fs
# ->   1024  65536   67108864     8192       16         1      511  256    256      256
# ->   2048  32768   33554432     2048       32         1       63  512     63       63
# ->   4096  16384   16777216      512       64         1        7 1024      7        7
# -> == (a) 64 KiB blocks on a 4 KiB-page kernel
# -> Warning: blocksize 65536 not usable on most systems.
# -> Warning: 65536-byte blocks too big for system (max 4096), forced to continue
# -> Filesystem too small for a journal
# -> mount: /mnt/b: wrong fs type, bad option, bad superblock on <loop>, missing codepage or helper program, or other error.
# -> EXT4-fs (<loop>): bad block size 65536
# -> == (b) 1 KiB blocks on a 4096-byte-sector device
# -> mkfs.ext4: Invalid argument while setting blocksize; too small for device
# -> mount: /mnt/b: wrong fs type, bad option, bad superblock on <loop>, missing codepage or helper program, or other error.
# -> EXT4-fs (<loop>): bad block size 1024
# -> == (c) 4 KiB blocks on the same kind of device
# -> mounted, logical sector 4096
# -> EXT4-fs (<loop>): mounted filesystem <uuid> r/w with ordered data mode. Quota mode: none.
```

</details>

Chương trình thứ hai để `mkfs.ext4` tự chọn cỡ block ở bốn cỡ image, với file cấu hình của Ubuntu và với file cấu hình gốc của e2fsprogs.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows which block size and inode count mkfs.ext4 picks when no -b is given,
# for several filesystem sizes, first with Ubuntu's /etc/mke2fs.conf and then
# with the upstream e2fsprogs config (Ubuntu's file plus "blocksize = 1024"
# in the small and floppy types). Needs no root. Run:
#   bash default.sh
set -eu
export LC_ALL=C
work=$(mktemp -d ./default.XXXX)
trap 'rm -rf "$work"' EXIT

sed '/^\t\(small\|floppy\) = {$/a\\t\tblocksize = 1024' /etc/mke2fs.conf > "$work/upstream.conf"
echo "== diff /etc/mke2fs.conf upstream.conf"
diff /etc/mke2fs.conf "$work/upstream.conf" | tr -s '\t' ' '

field() { dumpe2fs -h "$1" 2>/dev/null | awk -F: -v k="$2" '$1 == k { gsub(/[ \t]/, "", $2); print $2 }'; }

# Make a filesystem of the given size with the given config; print
# block size, inode count and bytes per inode.
measure() {
    local size=$1 conf=$2 img=$work/fs.img bs inodes
    rm -f "$img"
    truncate -s "$size" "$img"
    MKE2FS_CONFIG=$conf mkfs.ext4 -q -F "$img"
    bs=$(field "$img" 'Block size')
    inodes=$(field "$img" 'Inode count')
    printf ' %5s %8s %6s' "$bs" "$inodes" $(($(stat -c %s "$img") / inodes))
}

echo "== default block size"
printf '%6s |%21s |%21s\n' '' '/etc/mke2fs.conf' 'upstream.conf'
printf '%6s | %5s %8s %6s | %5s %8s %6s\n' size bs inodes B/ino bs inodes B/ino
for size in 64M 511M 512M 8G; do
    printf '%6s |' "$size"
    measure "$size" /etc/mke2fs.conf
    printf ' |'
    measure "$size" "$work/upstream.conf"
    echo
done
```

</details>

<details>
<summary>Output</summary>

```bash
bash default.sh
# -> == diff /etc/mke2fs.conf upstream.conf
# -> 16a17
# -> > blocksize = 1024
# -> 19a21
# -> > blocksize = 1024
# -> == default block size
# ->        |     /etc/mke2fs.conf |        upstream.conf
# ->   size |    bs   inodes  B/ino |    bs   inodes  B/ino
# ->    64M |  4096    16384   4096 |  1024    16384   4096
# ->   511M |  4096   130816   4096 |  1024   130560   4104
# ->   512M |  4096    32768  16384 |  4096    32768  16384
# ->     8G |  4096   524288  16384 |  4096   524288  16384
```

</details>

- **File chiếm nguyên block.** File 1 byte chiếm 1024, 2048 hay 4096 byte, tuỳ cỡ block. File 4097 byte với block 4 KiB chiếm 2 block, tức 8192 byte, trong đó 4095 byte cuối bỏ trống. Chỗ bỏ trống này gọi là phân mảnh trong (internal fragmentation). Với file liền, không thưa, cỡ như trong lab, số block là kích thước chia cho cỡ block, làm tròn lên: 10000 byte cần 10, 5 hay 3 block.
- **Bố cục đi theo cỡ block.** ext4 chia các block thành từng group cùng cỡ, mỗi group có block bitmap và bảng inode riêng (mục 4). Block bitmap của một group chiếm đúng một block, mỗi bit một block. Vì vậy một group có tối đa 8 × block size block ([bitmaps.rst dòng 11-13](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/bitmaps.rst?plain=1#L11-L13)). Bảng `dumpe2fs` cho đúng 8192, 16384 và 32768. Kernel từ chối superblock ghi số lớn hơn ([super.c dòng 4448-4452](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L4448-L4452)). Với block 1 KiB, 1024 byte đầu của ổ chiếm trọn block 0, nên superblock nằm ở block 1 (cột `first`) ([super.rst dòng 49-53](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/super.rst?plain=1#L49-L53)).
- **Cột `rsv_gdt` cũng theo cỡ block.** Mỗi group có một descriptor 64 byte trong bảng mô tả group (GDT, mục 4.2). mke2fs chừa sẵn block cho GDT, đủ để filesystem lớn tới 1024 lần cỡ lúc `mkfs`, nhưng không quá block size / 4 block ([initialize.c dòng 58-79](https://github.com/tytso/e2fsprogs/blob/v1.46.5/lib/ext2fs/initialize.c#L58-L79)). Phần `reserved GDT blocks recomputed` của output tính lại theo đúng hàm đó:

$$
\begin{aligned}
\text{max} &= \min(1024 \times \text{blocks},\ 2^{32} - 1) \\
\text{groups} &= \lceil (\text{max} - \text{first}) / \text{blocks per group} \rceil \\
\text{rsv\_gdt} &= \min(\lceil \text{groups} / (\text{block size} / 64) \rceil - \text{desc\_blocks},\ \text{block size} / 4)
\end{aligned}
$$

Ở đây blocks là số block lúc `mkfs`, first là cột `first`, và desc_blocks là số block GDT đang dùng. Với block 1 KiB, 67108864 block chia 8192 block mỗi group ra 8192 group. Một block chứa 16 descriptor, nên cần 512 block GDT, trừ 1 block đang dùng còn 511, rồi bị cắt còn 256. Với block 2 KiB và 4 KiB, số chưa cắt là 63 và 7, nhỏ hơn mức cắt 512 và 1024.
- **Giới hạn của filesystem.** Không có tính năng `64bit`, số block là số 32 bit, nên một filesystem có tối đa 2 mũ 32 block ([blocks.rst dòng 12-13](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/blocks.rst?plain=1#L12-L13)). Với block 4 KiB, đó là 16 TiB. Một file dùng extent cũng tối đa 16 TiB với block 4 KiB, và chỉ 4 TiB với block 1 KiB ([blocks.rst dòng 68-71](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/blocks.rst?plain=1#L68-L71)).
- **mkfs của Ubuntu chọn 4096 ở cả bốn cỡ image.** Bảng cuối cho thấy bốn cỡ image đều ra block 4096 với `/etc/mke2fs.conf` của Ubuntu. mke2fs xếp filesystem vào một loại theo cỡ: `floppy` dưới 3 MiB, `small` dưới 512 MiB, `default` dưới 4 TiB, `big` dưới 16 TiB, còn lại là `huge` ([mke2fs.c dòng 1366-1376](https://github.com/tytso/e2fsprogs/blob/v1.46.5/misc/mke2fs.c#L1366-L1376)). File cấu hình gốc của e2fsprogs cho loại `small` và `floppy` block 1024 ([mke2fs.conf.in dòng 16-23](https://github.com/tytso/e2fsprogs/blob/v1.46.5/misc/mke2fs.conf.in#L16-L23)), và Ubuntu bỏ hai dòng `blocksize = 1024` đó (hai dòng `diff`). Ở bốn cỡ đo, kích thước image chỉ còn đổi tỉ lệ inode: 4096 byte mỗi inode cho loại `small`, 16384 byte cho loại `default`. Ba loại còn lại có tỉ lệ 8192, 32768 và 65536 byte ([mke2fs.conf.in dòng 16-29](https://github.com/tytso/e2fsprogs/blob/v1.46.5/misc/mke2fs.conf.in#L16-L29)).
- **Kernel từ chối block quá lớn.** Kernel 6.8 chỉ nhận block từ 512 byte tới cỡ page, và không nhỏ hơn sector logic ([bdev.c dòng 143-149](https://github.com/torvalds/linux/blob/v6.8/block/bdev.c#L143-L149)). Page trên x86-64 là 4096 byte, nên ext4 block 64 KiB báo `bad block size 65536` ([super.c dòng 5099-5101](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L5099-L5101)). mkfs chỉ cảnh báo rồi vẫn tạo khi có `-F`. 64 MiB lúc đó chỉ còn 1024 block. mke2fs cần ít nhất 2048 block để tạo journal, nên nó báo `Filesystem too small for a journal` ([mkjournal.c dòng 359-360](https://github.com/tytso/e2fsprogs/blob/v1.46.5/lib/ext2fs/mkjournal.c#L359-L360)).
- **Block không nhỏ hơn sector.** Trên loop device có sector logic 4096 byte, mke2fs từ chối block 1 KiB. Image tạo sẵn với block 1 KiB thì kernel báo `bad block size 1024`. Block 4 KiB trên cùng loại thiết bị thì mount được.

## 4. Bố cục ext4 trên đĩa

ext4 chia filesystem thành các group (block group) cùng cỡ, mỗi group 8 × block size block (mục 3). Ý tưởng này có từ ext2, mượn từ cylinder group của BSD FFS ([Card, Ts'o, Tweedie 1994](https://web.mit.edu/tytso/www/linux/ext2intro.html)). Mỗi group có bitmap và bảng inode riêng, nên kernel đặt được dữ liệu của file gần inode của nó (mục 6.3). Superblock và bảng mô tả group được chép sang nhiều group, nên hỏng bản chính vẫn còn bản sao. Thứ tự các phần trong một group là ([blockgroup.rst dòng 13-20](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/blockgroup.rst?plain=1#L13-L20)):

<div align="center">

| Phần | Cỡ | Nội dung |
|:---|:---|:---|
| Padding của group 0 | 1024 byte | Để trống cho boot sector, chỉ có ở group 0 |
| Superblock | 1 block | Thông số của cả filesystem (mục 4.1) |
| Bảng mô tả group (GDT) | nhiều block | Mỗi group một descriptor: bitmap và bảng inode ở đâu (mục 4.2) |
| GDT dự phòng | nhiều block | Chỗ cho GDT lớn thêm khi resize |
| Block bitmap | 1 block | Một bit cho mỗi block của group (mục 4.3) |
| Inode bitmap | 1 block | Một bit cho mỗi inode của group |
| Bảng inode | nhiều block | Các inode của group |
| Data | phần còn lại | Nội dung file và thư mục |

</div>

Từ ext4 có tính năng `flex_bg`: nhiều group liền nhau gom thành một flex group, và bitmap cùng bảng inode của cả flex group được xếp liền nhau trong group đầu của nó ([blockgroup.rst dòng 66-73](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/blockgroup.rst?plain=1#L66-L73)). Các group còn lại của flex group chỉ còn data, và có thể có bản sao superblock.

Hình dưới cho thấy bố cục của image 1 GiB mà lab bên dưới đọc ra: group 0 chứa metadata của cả 8 group, group 1, 3, 5, 7 mở đầu bằng bản sao superblock, và group 4 chứa journal.

<p align="center">
  <img src="images/ext4_layout.svg" alt="Bố cục ext4 trên image 1 GiB, block 4 KiB, 8 group mỗi group 32768 block, flex group 16 group. Hàng trên là 8 group: group 0 bắt đầu ở block 0 và chứa metadata của cả 8 group; group 1, 3, 5, 7 bắt đầu bằng bản sao superblock; group 4 chứa journal; group 2 và 6 chỉ có data. Hàng dưới phóng to group 0: superblock ở block 0 (byte 1024-2047), GDT ở block 1 (8 descriptor 64 byte), GDT dự phòng ở block 2-128 để resize, block bitmap của 8 group ở block 129-136, inode bitmap ở 137-144, bảng inode ở 145-4240, data từ 4241 tới 32767">
</p>

Chương trình dưới đây đọc image 1 GiB bằng byte thô, không qua kernel hay thư viện ext4 nào. Nó in các trường của superblock và tự tính lại checksum. Rồi nó đọc bảng mô tả group, kiểm checksum từng descriptor, và tìm bản sao superblock ở đầu mỗi group. Phần cuối làm hỏng superblock chính theo hai cách, xem `dumpe2fs` và `e2fsck` phản ứng ra sao, rồi sửa bằng bản sao. Các lệnh sau cùng in vài block bitmap trước và sau khi sửa, đầu block đầu tiên của journal, và các trường superblock đổi giữa hai lần `mkfs`.

<details>
<summary>Code</summary>

```cpp
// Reads an ext4 image file and checks its top-level structures from raw bytes:
// superblock fields at fixed offsets, the superblock checksum, the group
// descriptor table with per-group checksums, and the backup superblocks.
// Standard library only; CRC32C (Castagnoli) uses its own table.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra sb.cpp -o sb && ./sb fs.img

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

using Bytes = std::vector<uint8_t>;

// Reflected CRC32C, polynomial 0x82F63B78. No inversion inside: the caller
// passes the seed, like ext2fs_crc32c_le() and the kernel's ext4_chksum().
std::array<uint32_t, 256> make_crc_table() {
    std::array<uint32_t, 256> t{};
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) c = (c & 1) ? (c >> 1) ^ 0x82F63B78u : c >> 1;
        t[i] = c;
    }
    return t;
}

uint32_t crc32c(uint32_t crc, const uint8_t* p, size_t n) {
    static const std::array<uint32_t, 256> table = make_crc_table();
    for (size_t i = 0; i < n; i++) crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return crc;
}

uint32_t le16(const Bytes& b, size_t off) { return b[off] | b[off + 1] << 8; }
uint32_t le32(const Bytes& b, size_t off) { return le16(b, off) | le16(b, off + 2) << 16; }

Bytes read_at(std::ifstream& f, uint64_t off, size_t n) {
    Bytes b(n);
    f.seekg(off);
    f.read(reinterpret_cast<char*>(b.data()), n);
    return b;
}

struct Bit { uint32_t mask; const char* name; };
// Names as e2fsprogs lib/e2p/feature.c prints them (only bits mkfs.ext4 sets here).
const std::vector<Bit> compat_names = {
    {0x4, "has_journal"}, {0x8, "ext_attr"}, {0x10, "resize_inode"}, {0x20, "dir_index"}};
const std::vector<Bit> incompat_names = {
    {0x2, "filetype"}, {0x40, "extent"}, {0x80, "64bit"}, {0x200, "flex_bg"}, {0x2000, "metadata_csum_seed"}};
const std::vector<Bit> ro_compat_names = {
    {0x1, "sparse_super"}, {0x2, "large_file"}, {0x8, "huge_file"}, {0x20, "dir_nlink"},
    {0x40, "extra_isize"}, {0x400, "metadata_csum"}};
const std::vector<Bit> bg_flag_names = {
    {0x1, "INODE_UNINIT"}, {0x2, "BLOCK_UNINIT"}, {0x4, "ITABLE_ZEROED"}};

std::string bit_names(uint32_t v, const std::vector<Bit>& names) {
    std::string s;
    for (const Bit& b : names) {
        if (v & b.mask) { s += " "; s += b.name; v &= ~b.mask; }
    }
    if (v) { char x[24]; snprintf(x, sizeof x, " unknown:0x%x", v); s += x; }
    return s;
}

std::string hex(uint32_t v) { char x[16]; snprintf(x, sizeof x, "0x%x", v); return x; }

std::string raw_hex(const Bytes& sb, uint32_t off, uint32_t size) {
    std::string s;
    char x[4];
    for (uint32_t i = 0; i < size; i++) {
        snprintf(x, sizeof x, size > 4 || i == 0 ? "%02x" : " %02x", sb[off + i]);
        s += x;
    }
    return s;
}

std::string uuid_text(const Bytes& sb, uint32_t off) {
    std::string s = raw_hex(sb, off, 16);
    return s.substr(0, 8) + "-" + s.substr(8, 4) + "-" + s.substr(12, 4) + "-" + s.substr(16, 4) + "-" + s.substr(20);
}

// Decoded value of one superblock field (offsets: Linux Documentation/filesystems/ext4/super.rst).
std::string decode(const Bytes& sb, const std::string& name, uint32_t off, uint32_t size) {
    uint32_t v = 0;
    if (size == 1) v = sb[off];
    if (size == 2) v = le16(sb, off);
    if (size == 4) v = le32(sb, off);
    if (name == "s_log_block_size") return std::to_string(v) + " -> block size 1024 << " + std::to_string(v) + " = " + std::to_string(1024u << v);
    if (name == "s_magic") return hex(v);
    if (name == "s_checksum") { char x[16]; snprintf(x, sizeof x, "0x%08x", v); return x; }
    if (name == "s_state") return std::to_string(v) + (v & 1 ? " (clean)" : " (not clean)");
    if (name == "s_rev_level") return std::to_string(v) + (v == 1 ? " (dynamic)" : "");
    if (name == "s_feature_compat") return hex(v) + bit_names(v, compat_names);
    if (name == "s_feature_incompat") return hex(v) + bit_names(v, incompat_names);
    if (name == "s_feature_ro_compat") return hex(v) + bit_names(v, ro_compat_names);
    if (name == "s_checksum_type") return std::to_string(v) + (v == 1 ? " (crc32c)" : "");
    if (name == "s_uuid") return uuid_text(sb, off);
    if (name == "s_volume_name") return "\"" + std::string(reinterpret_cast<const char*>(&sb[off]), strnlen(reinterpret_cast<const char*>(&sb[off]), 16)) + "\"";
    return std::to_string(v);
}

struct Field { uint32_t off, size; const char* name; };
const std::vector<Field> fields = {
    {0x00, 4, "s_inodes_count"}, {0x04, 4, "s_blocks_count_lo"}, {0x08, 4, "s_r_blocks_count_lo"},
    {0x0C, 4, "s_free_blocks_count_lo"}, {0x10, 4, "s_free_inodes_count"}, {0x14, 4, "s_first_data_block"},
    {0x18, 4, "s_log_block_size"}, {0x20, 4, "s_blocks_per_group"}, {0x28, 4, "s_inodes_per_group"},
    {0x38, 2, "s_magic"}, {0x3A, 2, "s_state"}, {0x4C, 4, "s_rev_level"}, {0x54, 4, "s_first_ino"},
    {0x58, 2, "s_inode_size"}, {0x5C, 4, "s_feature_compat"}, {0x60, 4, "s_feature_incompat"},
    {0x64, 4, "s_feature_ro_compat"}, {0x68, 16, "s_uuid"}, {0x78, 16, "s_volume_name"},
    {0xE0, 4, "s_journal_inum"}, {0xFE, 2, "s_desc_size"}, {0x174, 1, "s_log_groups_per_flex"},
    {0x175, 1, "s_checksum_type"}, {0x3FC, 4, "s_checksum"}};

void print_fields(const Bytes& sb) {
    printf("== superblock at byte 1024\n%-5s %-22s %-11s %s\n", "off", "field", "raw", "value");
    for (const Field& f : fields)
        printf("0x%03X %-22s %-11s %s\n", f.off, f.name, raw_hex(sb, f.off, f.size).c_str(),
               decode(sb, f.name, f.off, f.size).c_str());
}

// Superblock: crc32c(~0) over bytes 0x000-0x3FB, the bytes before s_checksum.
bool check_sb_csum(const Bytes& sb) {
    uint32_t stored = le32(sb, 0x3FC);
    uint32_t calc = crc32c(~0u, sb.data(), 0x3FC);
    printf("== superblock checksum: crc32c(~0, bytes 0x000-0x3FB), no final inversion\n");
    printf("stored 0x%08x  computed 0x%08x  %s\n", stored, calc, stored == calc ? "match" : "MISMATCH");
    return stored == calc;
}

// Group descriptor: crc32c(seed, le32 group) then the descriptor with bg_checksum
// (0x1E) as zero; low 16 bits. seed = crc32c(~0, s_uuid) unless metadata_csum_seed.
uint16_t gd_csum(const Bytes& sb, Bytes gd, uint32_t group) {
    uint32_t seed = (le32(sb, 0x60) & 0x2000) ? le32(sb, 0x270) : crc32c(~0u, &sb[0x68], 16);
    uint8_t g[4] = {uint8_t(group), uint8_t(group >> 8), uint8_t(group >> 16), uint8_t(group >> 24)};
    gd[0x1E] = gd[0x1F] = 0;
    return crc32c(crc32c(seed, g, 4), gd.data(), gd.size()) & 0xFFFF;
}

bool hi_halves_zero(const Bytes& gd) {
    return le32(gd, 0x20) == 0 && le32(gd, 0x24) == 0 && le32(gd, 0x28) == 0 &&
           le16(gd, 0x2C) == 0 && le16(gd, 0x2E) == 0 && le16(gd, 0x30) == 0;
}

void print_groups(std::ifstream& f, const Bytes& sb, uint32_t bs, uint32_t ngroups) {
    uint32_t desc = (le32(sb, 0x60) & 0x80) ? le16(sb, 0xFE) : 32;
    uint32_t gdt_block = le32(sb, 0x14) + 1;
    Bytes table = read_at(f, uint64_t(gdt_block) * bs, ngroups * desc);
    bool hi_zero = le32(sb, 0x150) == 0;
    uint32_t good = 0;
    printf("== group descriptors: block %u, %u bytes each\n", gdt_block, desc);
    printf("grp bbitmap ibitmap itable free_blk free_ino dirs stored calc   flags\n");
    for (uint32_t g = 0; g < ngroups; g++) {
        Bytes gd(table.begin() + g * desc, table.begin() + (g + 1) * desc);
        uint32_t stored = le16(gd, 0x1E), calc = gd_csum(sb, gd, g);
        good += stored == calc;
        hi_zero = hi_zero && hi_halves_zero(gd);
        printf("%3u %7u %7u %6u %8u %8u %4u 0x%04x 0x%04x 0x%x%s\n", g, le32(gd, 0x0), le32(gd, 0x4),
               le32(gd, 0x8), le16(gd, 0xC), le16(gd, 0xE), le16(gd, 0x10), stored, calc,
               le16(gd, 0x12), bit_names(le16(gd, 0x12), bg_flag_names).c_str());
    }
    printf("group checksums matching: %u/%u; high halves (*_hi) all zero: %s\n",
           good, ngroups, hi_zero ? "yes, low halves are the full values" : "NO");
}

// A backup copy sits at byte 0 of its group's first block (the primary at byte 1024).
void print_backups(std::ifstream& f, const Bytes& sb, uint32_t bs, uint32_t ngroups) {
    printf("== superblock copies: magic at 0x38 of each group's first block\n");
    printf("grp block  magic  s_block_group_nr checksum\n");
    std::string found;
    for (uint32_t g = 0; g < ngroups; g++) {
        uint64_t block = uint64_t(g) * le32(sb, 0x20) + le32(sb, 0x14);
        Bytes copy = read_at(f, g == 0 ? 1024 : block * bs, 1024);
        uint32_t magic = le16(copy, 0x38);
        if (magic != 0xEF53) {
            printf("%3u %6llu 0x%04x -\n", g, (unsigned long long)block, magic);
            continue;
        }
        bool ok = crc32c(~0u, copy.data(), 0x3FC) == le32(copy, 0x3FC);
        printf("%3u %6llu 0x%04x %16u %s%s\n", g, (unsigned long long)block, magic, le16(copy, 0x5A),
               ok ? "match" : "MISMATCH", g == 0 ? " (primary, byte 1024)" : "");
        if (g > 0) found += " " + std::to_string(g);
    }
    printf("backup superblocks in groups:%s\n", found.c_str());
}

int main(int argc, char** argv) {
    if (argc != 2) { fprintf(stderr, "usage: %s IMAGE\n", argv[0]); return 2; }
    std::ifstream f(argv[1], std::ios::binary);
    if (!f) { fprintf(stderr, "cannot open %s\n", argv[1]); return 2; }
    const uint8_t check[] = "123456789";
    printf("crc32c self-test: ~crc32c(~0, \"123456789\") = 0x%08x (expected 0xe3069283)\n",
           ~crc32c(~0u, check, 9));
    Bytes sb = read_at(f, 1024, 1024);
    if (le16(sb, 0x38) != 0xEF53) {
        printf("== superblock at byte 1024: no ext4 magic (s_magic = 0x%04x), stop\n", le16(sb, 0x38));
        return 1;
    }
    print_fields(sb);
    bool sb_ok = check_sb_csum(sb);
    uint32_t bs = 1024u << le32(sb, 0x18);
    uint32_t bpg = le32(sb, 0x20);
    uint32_t ngroups = (le32(sb, 0x04) - le32(sb, 0x14) + bpg - 1) / bpg;
    print_groups(f, sb, bs, ngroups);
    print_backups(f, sb, bs, ngroups);
    return sb_ok ? 0 : 1;
}
```

</details>

<details>
<summary>Output</summary>

```bash
truncate -s 1G fs.img && mkfs.ext4 -q -F -b 4096 -L demo -U 0b0e8a37-4f5c-4a0a-9d7a-2f3c1e5b6a70 fs.img
g++ -std=c++17 -O2 -Wall -Wextra sb.cpp -o sb && ./sb fs.img
# -> crc32c self-test: ~crc32c(~0, "123456789") = 0xe3069283 (expected 0xe3069283)
# -> == superblock at byte 1024
# -> off   field                  raw         value
# -> 0x000 s_inodes_count         00 00 01 00 65536
# -> 0x004 s_blocks_count_lo      00 00 04 00 262144
# -> 0x008 s_r_blocks_count_lo    33 33 00 00 13107
# -> 0x00C s_free_blocks_count_lo 65 cd 03 00 249189
# -> 0x010 s_free_inodes_count    f5 ff 00 00 65525
# -> 0x014 s_first_data_block     00 00 00 00 0
# -> 0x018 s_log_block_size       02 00 00 00 2 -> block size 1024 << 2 = 4096
# -> 0x020 s_blocks_per_group     00 80 00 00 32768
# -> 0x028 s_inodes_per_group     00 20 00 00 8192
# -> 0x038 s_magic                53 ef       0xef53
# -> 0x03A s_state                01 00       1 (clean)
# -> 0x04C s_rev_level            01 00 00 00 1 (dynamic)
# -> 0x054 s_first_ino            0b 00 00 00 11
# -> 0x058 s_inode_size           00 01       256
# -> 0x05C s_feature_compat       3c 00 00 00 0x3c has_journal ext_attr resize_inode dir_index
# -> 0x060 s_feature_incompat     c2 02 00 00 0x2c2 filetype extent 64bit flex_bg
# -> 0x064 s_feature_ro_compat    6b 04 00 00 0x46b sparse_super large_file huge_file dir_nlink extra_isize metadata_csum
# -> 0x068 s_uuid                 0b0e8a374f5c4a0a9d7a2f3c1e5b6a70 0b0e8a37-4f5c-4a0a-9d7a-2f3c1e5b6a70
# -> 0x078 s_volume_name          64656d6f000000000000000000000000 "demo"
# -> 0x0E0 s_journal_inum         08 00 00 00 8
# -> 0x0FE s_desc_size            40 00       64
# -> 0x174 s_log_groups_per_flex  04          4
# -> 0x175 s_checksum_type        01          1 (crc32c)
# -> 0x3FC s_checksum             8d 18 6f 51 0x516f188d
# -> == superblock checksum: crc32c(~0, bytes 0x000-0x3FB), no final inversion
# -> stored 0x516f188d  computed 0x516f188d  match
# -> == group descriptors: block 1, 64 bytes each
# -> grp bbitmap ibitmap itable free_blk free_ino dirs stored calc   flags
# ->   0     129     137    145    28521     8181    2 0xffb7 0xffb7 0x4 ITABLE_ZEROED
# ->   1     130     138    657    32639     8192    0 0x0dc6 0x0dc6 0x7 INODE_UNINIT BLOCK_UNINIT ITABLE_ZEROED
# ->   2     131     139   1169    32768     8192    0 0xd31a 0xd31a 0x7 INODE_UNINIT BLOCK_UNINIT ITABLE_ZEROED
# ->   3     132     140   1681    32639     8192    0 0x6a05 0x6a05 0x7 INODE_UNINIT BLOCK_UNINIT ITABLE_ZEROED
# ->   4     133     141   2193    24576     8192    0 0x1538 0x1538 0x5 INODE_UNINIT ITABLE_ZEROED
# ->   5     134     142   2705    32639     8192    0 0x9888 0x9888 0x7 INODE_UNINIT BLOCK_UNINIT ITABLE_ZEROED
# ->   6     135     143   3217    32768     8192    0 0x4654 0x4654 0x7 INODE_UNINIT BLOCK_UNINIT ITABLE_ZEROED
# ->   7     136     144   3729    32639     8192    0 0x7268 0x7268 0x5 INODE_UNINIT ITABLE_ZEROED
# -> group checksums matching: 8/8; high halves (*_hi) all zero: yes, low halves are the full values
# -> == superblock copies: magic at 0x38 of each group's first block
# -> grp block  magic  s_block_group_nr checksum
# ->   0      0 0xef53                0 match (primary, byte 1024)
# ->   1  32768 0xef53                1 match
# ->   2  65536 0x0000 -
# ->   3  98304 0xef53                3 match
# ->   4 131072 0x7a9d -
# ->   5 163840 0xef53                5 match
# ->   6 196608 0x0000 -
# ->   7 229376 0xef53                7 match
# -> backup superblocks in groups: 1 3 5 7
printf 'D' | dd of=fs.img bs=1 seek=$((1024 + 0x78)) conv=notrunc status=none
./sb fs.img | grep -E 'volume_name|^stored'
# -> 0x078 s_volume_name          44656d6f000000000000000000000000 "Demo"
# -> stored 0x516f188d  computed 0xb2adbf18  MISMATCH
dumpe2fs -h fs.img > out.txt 2> err.txt; echo "exit $?"; cat err.txt; grep 'volume name' out.txt
# -> exit 152
# -> dumpe2fs 1.46.5 (30-Dec-2021)
# -> dumpe2fs: Superblock checksum does not match superblock while trying to open fs.img
# -> Filesystem volume name:   Demo
e2fsck -fn fs.img > out.txt 2>&1; echo "exit $?"; head -3 out.txt
# -> exit 4
# -> e2fsck 1.46.5 (30-Dec-2021)
# -> ext2fs_open2: Superblock checksum does not match superblock
# -> e2fsck: Superblock invalid, trying backup blocks...
dd if=/dev/zero of=fs.img bs=1 seek=1024 count=1024 conv=notrunc status=none
./sb fs.img; echo "exit $?"
# -> crc32c self-test: ~crc32c(~0, "123456789") = 0xe3069283 (expected 0xe3069283)
# -> == superblock at byte 1024: no ext4 magic (s_magic = 0x0000), stop
# -> exit 1
e2fsck -fn fs.img > out.txt 2>&1; echo "exit $?"; head -3 out.txt
# -> exit 4
# -> e2fsck 1.46.5 (30-Dec-2021)
# -> ext2fs_open2: Bad magic number in super-block
# -> e2fsck: Superblock invalid, trying backup blocks...
for b in 130 136 137 138; do echo "== block $b"; dd if=fs.img bs=4096 skip=$b count=1 status=none | od -A d -t x1; done
# -> == block 130
# -> 0000000 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> *
# -> 0004096
# -> == block 136
# -> 0000000 ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff
# -> 0000016 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> 0000032 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> *
# -> 0004096
# -> == block 137
# -> 0000000 ff 07 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> 0000016 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> *
# -> 0001024 ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff
# -> *
# -> 0004096
# -> == block 138
# -> 0000000 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> *
# -> 0004096
dumpe2fs -o superblock=32768 -o blocksize=4096 fs.img 2>/dev/null | grep -E '^Group [0-9]' | cut -d' ' -f1,2,7-
# -> Group 0: [ITABLE_ZEROED]
# -> Group 1: [ITABLE_ZEROED]
# -> Group 2: [ITABLE_ZEROED]
# -> Group 3: [ITABLE_ZEROED]
# -> Group 4: [ITABLE_ZEROED]
# -> Group 5: [ITABLE_ZEROED]
# -> Group 6: [ITABLE_ZEROED]
# -> Group 7: [ITABLE_ZEROED]
e2fsck -fy -b 32768 fs.img > out.txt 2>&1; echo "exit $?"; grep -E 'differences|Fix|MODIFIED' out.txt
# -> exit 1
# -> Block bitmap differences:  +(32768--32896) +(98304--98432) +(163840--163968)
# -> Fix? yes
# -> Padding at end of inode bitmap is not set. Fix? yes
# -> demo: ***** FILE SYSTEM WAS MODIFIED *****
./sb fs.img | grep -E '^0x038|volume_name|^stored|^group checksums|^backup'
# -> 0x038 s_magic                53 ef       0xef53
# -> 0x078 s_volume_name          64656d6f000000000000000000000000 "demo"
# -> stored 0x4dae0a6b  computed 0x4dae0a6b  match
# -> group checksums matching: 8/8; high halves (*_hi) all zero: yes, low halves are the full values
# -> backup superblocks in groups: 1 3 5 7
e2fsck -fn fs.img > out.txt 2>&1; echo "exit $?"
# -> exit 0
./sb fs.img | sed -n '/^grp bbitmap/,/^  7 /p'
# -> grp bbitmap ibitmap itable free_blk free_ino dirs stored calc   flags
# ->   0     129     137    145    28521     8181    2 0xffb7 0xffb7 0x4 ITABLE_ZEROED
# ->   1     130     138    657    32639     8192    0 0xdf4a 0xdf4a 0x5 INODE_UNINIT ITABLE_ZEROED
# ->   2     131     139   1169    32768     8192    0 0xd31a 0xd31a 0x7 INODE_UNINIT BLOCK_UNINIT ITABLE_ZEROED
# ->   3     132     140   1681    32639     8192    0 0xb889 0xb889 0x5 INODE_UNINIT ITABLE_ZEROED
# ->   4     133     141   2193    24576     8192    0 0x1538 0x1538 0x5 INODE_UNINIT ITABLE_ZEROED
# ->   5     134     142   2705    32639     8192    0 0x4a04 0x4a04 0x5 INODE_UNINIT ITABLE_ZEROED
# ->   6     135     143   3217    32768     8192    0 0x4654 0x4654 0x7 INODE_UNINIT BLOCK_UNINIT ITABLE_ZEROED
# ->   7     136     144   3729    32639     8192    0 0x7268 0x7268 0x5 INODE_UNINIT ITABLE_ZEROED
for b in 130 138; do echo "== block $b"; dd if=fs.img bs=4096 skip=$b count=1 status=none | od -A d -t x1; done
# -> == block 130
# -> 0000000 ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff ff
# -> 0000016 01 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> 0000032 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> *
# -> 0004096
# -> == block 138
# -> 0000000 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> *
# -> 0004096
dd if=fs.img bs=4096 skip=131072 count=1 status=none | od -A x -t x1 -N 64
# -> 000000 c0 3b 39 98 00 00 00 04 00 00 00 00 00 00 10 00
# -> 000010 00 00 20 00 00 00 00 01 00 00 00 01 00 00 00 00
# -> 000020 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> 000030 0b 0e 8a 37 4f 5c 4a 0a 9d 7a 2f 3c 1e 5b 6a 70
# -> 000040
debugfs -R 'stat <8>' fs.img 2>/dev/null | grep -A1 EXTENTS
# -> EXTENTS:
# -> (0-8191):131072-139263
for i in 1 2; do truncate -s 1G r$i.img && mkfs.ext4 -q -F -b 4096 -L demo -U 0b0e8a37-4f5c-4a0a-9d7a-2f3c1e5b6a70 r$i.img; sleep 1; done
diff <(dumpe2fs -h r1.img 2>/dev/null) <(dumpe2fs -h r2.img 2>/dev/null) | sed -n 's/^< \([^:]*\):.*/\1/p'
# -> Filesystem created
# -> Last write time
# -> Last checked
# -> Directory Hash Seed
# -> Checksum
cmp -l <(dd if=r1.img bs=1024 skip=1 count=1 status=none) <(dd if=r2.img bs=1024 skip=1 count=1 status=none) | awk '{printf "0x%03X\n", int(($1 - 1) / 4) * 4}' | uniq | paste -sd' '
# -> 0x030 0x040 0x0EC 0x0F0 0x0F4 0x0F8 0x108 0x3FC
```

</details>

### 4.1. Superblock

Superblock luôn bắt đầu ở byte 1024 của filesystem, bất kể cỡ block ([blockgroup.rst dòng 30-34](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/blockgroup.rst?plain=1#L30-L34)). Nó dài 1024 byte, và là cấu trúc duy nhất tìm được mà không cần biết gì trước. Bảng dưới gồm các trường lab in ra, offset tính từ đầu superblock, số nguyên lưu little-endian. Cột Lab là giá trị đọc từ image 1 GiB.

<div align="center">

| Offset | Trường | Lab | Ý nghĩa |
|:---|:---|:---|:---|
| `0x000` | `s_inodes_count` | 65536 | Tổng số inode ([super.rst dòng 29-32](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/super.rst?plain=1#L29-L32)) |
| `0x004` | `s_blocks_count_lo` | 262144 | Tổng số block, 1 GiB / 4 KiB |
| `0x008` | `s_r_blocks_count_lo` | 13107 | Block chỉ root được dùng, 5% của 262144 (mục 6.5) |
| `0x00C` | `s_free_blocks_count_lo` | 249189 | Block trống |
| `0x010` | `s_free_inodes_count` | 65525 | Inode trống: inode 1 tới 11 đã dùng |
| `0x014` | `s_first_data_block` | 0 | Block chứa superblock, 1 nếu block 1 KiB |
| `0x018` | `s_log_block_size` | 2 | Block size = 2¹⁰⁺² = 4096 |
| `0x020` | `s_blocks_per_group` | 32768 | 8 × 4096 |
| `0x028` | `s_inodes_per_group` | 8192 | 65536 / 8 group |
| `0x038` | `s_magic` | `0xEF53` | Chữ ký của ext2, ext3, ext4 ([super.rst dòng 92-95](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/super.rst?plain=1#L92-L95)) |
| `0x03A` | `s_state` | 1 | Cờ `0x0001` bật nghĩa là đã umount sạch ([super.rst dòng 503-508](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/super.rst?plain=1#L503-L508)) |
| `0x054` | `s_first_ino` | 11 | Inode đầu tiên không dành riêng |
| `0x058` | `s_inode_size` | 256 | Cỡ một inode trong bảng inode |
| `0x05C` | `s_feature_compat` | `0x3c` | Tính năng mà code cũ bỏ qua được (mục 9.2) |
| `0x060` | `s_feature_incompat` | `0x2c2` | Tính năng mà thiếu thì không được mount |
| `0x064` | `s_feature_ro_compat` | `0x46b` | Tính năng mà thiếu thì chỉ được mount đọc |
| `0x068` | `s_uuid` | 16 byte | UUID, chính là giá trị của `-U` |
| `0x078` | `s_volume_name` | `demo` | Nhãn, tối đa 16 byte, chính là giá trị của `-L` |
| `0x0E0` | `s_journal_inum` | 8 | Inode của journal (mục 8) |
| `0x0FE` | `s_desc_size` | 64 | Cỡ một descriptor trong GDT |
| `0x174` | `s_log_groups_per_flex` | 4 | Flex group gồm 2⁴ = 16 group |
| `0x175` | `s_checksum_type` | 1 | crc32c, giá trị hợp lệ duy nhất |
| `0x3FC` | `s_checksum` | `0x516f188d` | Checksum của 1020 byte đứng trước |

</div>

Offset của từng trường nằm trong bảng của [super.rst](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/super.rst?plain=1#L29-L491), mỗi trường một hàng. Vài trường cần giải thích thêm:

- **Ba nhóm tính năng.** Mỗi bit là một tính năng, như `extent` hay `metadata_csum`. Kernel gặp bit lạ trong nhóm compat thì vẫn đọc ghi bình thường. Bit lạ trong nhóm incompat thì kernel phải từ chối mount. Bit lạ trong nhóm ro_compat thì kernel chỉ được mount đọc ([super.rst dòng 157-174](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/super.rst?plain=1#L157-L174)). `e2fsck` chặt hơn: nó dừng khi gặp bit lạ ở cả nhóm compat ([super.rst dòng 141-143](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/super.rst?plain=1#L141-L143)). Mục 9.2 bật một bit lạ trong mỗi nhóm và xem kernel phản ứng.
- **UUID và nhãn nằm trong superblock.** `blkid` đọc hai trường này để tìm filesystem theo `UUID=` hay `LABEL=`. Ở MDD, live-boot tìm p3 theo nhãn `persistence`. GRUB tìm p3 theo một file đánh dấu, rồi kiểm UUID của nó bằng `search --fs-uuid` ([boot.md](../os/boot/boot.md) mục 8.2).
- **Checksum tính trên chính superblock.** Với `metadata_csum`, `s_checksum` là crc32c của mọi byte đứng trước nó, bắt đầu từ giá trị `~0` ([super.c dòng 287-290](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L287-L290)):

$$
\texttt{s\_checksum} = \mathrm{crc32c}(\texttt{0xFFFFFFFF},\ \text{bytes } \texttt{0x000} \ldots \texttt{0x3FB})
$$

Kernel dùng crc32c thô, không đảo bit ở cuối, nên kết quả là phần bù của CRC-32C chuẩn. Dòng đầu của output tự kiểm hàm CRC bằng chuỗi `123456789`: đảo bit kết quả thì ra `0xe3069283`, đúng giá trị kiểm chuẩn của CRC-32C. Kernel từ chối mount khi checksum sai, và in `invalid superblock checksum` ([super.c dòng 4639-4642](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L4639-L4642)). Mục 9.2 chạy đúng ca này.

Checksum đổi giữa các lần chạy lab. Hai lệnh cuối của output tạo hai image cách nhau một giây rồi so superblock: các trường khác nhau là `s_wtime` (`0x030`), `s_lastcheck` (`0x040`), `s_hash_seed` (`0x0EC` tới `0x0FB`), `s_mkfs_time` (`0x108`) và `s_checksum`. Mỗi lần `mkfs` ghi thời điểm tạo và một hash seed ngẫu nhiên, nên điều cần thấy là giá trị lưu bằng giá trị tính lại.

### 4.2. Bảng mô tả group

Bảng mô tả group (group descriptor table, GDT) nằm ở block ngay sau superblock, tức block 1 khi block 4 KiB. Mỗi group có một descriptor 64 byte, nên 8 descriptor của lab chiếm 512 byte đầu của block 1. Descriptor cho biết bitmap và bảng inode của group nằm ở block nào, kèm các bộ đếm ([group_descr.rst dòng 53-104](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/group_descr.rst?plain=1#L53-L104)):

<div align="center">

| Offset | Trường | Group 0 trong lab | Ý nghĩa |
|:---|:---|---:|:---|
| `0x00` | `bg_block_bitmap_lo` | 129 | Block chứa block bitmap |
| `0x04` | `bg_inode_bitmap_lo` | 137 | Block chứa inode bitmap |
| `0x08` | `bg_inode_table_lo` | 145 | Block đầu của bảng inode |
| `0x0C` | `bg_free_blocks_count_lo` | 28521 | Block trống trong group |
| `0x0E` | `bg_free_inodes_count_lo` | 8181 | Inode trống trong group |
| `0x10` | `bg_used_dirs_count_lo` | 2 | Số thư mục: `/` và `lost+found` |
| `0x12` | `bg_flags` | `0x4` | Cờ khởi tạo, giải thích bên dưới |
| `0x1E` | `bg_checksum` | `0xffb7` | 16 bit thấp của crc32c |

</div>

Bảng group trong output giải thích được từng số:

- **Metadata của cả 8 group nằm ở group 0.** Block bitmap của group 0 tới 7 là block 129 tới 136, inode bitmap là 137 tới 144. Bảng inode của mỗi group dài 8192 × 256 / 4096 = 512 block, xếp liền nhau từ block 145. Flex group có 16 group, nên cả 8 group của image nằm trong một flex group.
- **Số block trống kể lại bố cục.** Group 0 còn 28521 block, vì nó chứa metadata của cả 8 group. Group 1, 3, 5, 7 còn 32639 = 32768 − 129: một bản sao superblock, một block GDT và 127 block GDT dự phòng. Group 4 còn 24576 = 32768 − 8192, vì journal 32 MiB nằm ở đó. mke2fs chọn journal 8192 block cho filesystem 262144 block ([mkjournal.c dòng 357-376](https://github.com/tytso/e2fsprogs/blob/v1.46.5/lib/ext2fs/mkjournal.c#L357-L376)), và đặt nó vào group ở giữa filesystem ([mkjournal.c dòng 249-273](https://github.com/tytso/e2fsprogs/blob/v1.46.5/lib/ext2fs/mkjournal.c#L249-L273)). Lệnh `debugfs -R 'stat <8>'` ở cuối output in extent của journal: block 131072 tới 139263, tức 8192 block đầu của group 4. Group 2 và 6 trống hoàn toàn.
- **Cờ cho phép bỏ qua group chưa dùng.** `INODE_UNINIT` (0x1) nghĩa là bảng inode và inode bitmap chưa khởi tạo. `BLOCK_UNINIT` (0x2) nghĩa là block bitmap chưa khởi tạo. `ITABLE_ZEROED` (0x4) nghĩa là bảng inode đã được ghi 0 ([group_descr.rst dòng 168-173](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/group_descr.rst?plain=1#L168-L173)). Đó là tên `dumpe2fs` in ra ([dumpe2fs.c dòng 132](https://github.com/tytso/e2fsprogs/blob/v1.46.5/misc/dumpe2fs.c#L132)), còn trong kernel cờ này là `EXT4_BG_INODE_ZEROED` ([ext4.h dòng 438](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4.h#L438)). Nhờ các cờ này, mkfs không phải ghi bitmap của group trống. Group 4 không có `BLOCK_UNINIT` vì journal đã chiếm block của nó. Group 7 không có vì e2fsprogs không bao giờ đặt cờ này cho group cuối ([initialize.c dòng 524-531](https://github.com/tytso/e2fsprogs/blob/v1.46.5/lib/ext2fs/initialize.c#L524-L531)). Comment ở đó nói group cuối có thể ngắn hơn các group khác, và khi đó block bitmap của nó cần bit đệm. Ở image này group 7 đủ 32768 block, nên bitmap của nó không có bit đệm nào.
- **Checksum gắn descriptor với filesystem và vị trí của nó.** Seed là crc32c của UUID ([super.c dòng 4646-4650](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L4646-L4650)). Sau đó crc32c chạy tiếp qua số group 32 bit, rồi qua descriptor với trường checksum coi như bằng 0. Chỉ 16 bit thấp được giữ ([super.c dòng 3237-3247](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L3237-L3247)):

$$
\begin{aligned}
\text{seed} &= \mathrm{crc32c}(\texttt{0xFFFFFFFF},\ \text{uuid}) \\
\texttt{bg\_checksum} &= \mathrm{crc32c}(\text{seed},\ \text{group} \,\|\, \text{descriptor}) \bmod 2^{16}
\end{aligned}
$$

Ở đây group là số thứ tự group dạng 32 bit little-endian, và ‖ là phép nối byte. Vì có UUID và số group trong phép tính, descriptor chép nhầm sang filesystem khác hay sang vị trí của group khác đều bị phát hiện. Cả 8 checksum lab tính lại đều khớp. Kernel kiểm checksum của từng descriptor lúc mount, mục 9.2 làm sai một descriptor để xem kernel phản ứng.

### 4.3. Bitmap và bảng inode

Bitmap là một block, mỗi bit ứng với một block hay một inode của group: 1 là đã dùng, 0 là trống ([bitmaps.rst dòng 11-13](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/bitmaps.rst?plain=1#L11-L13)). Cấp một block là bật một bit và giảm hai bộ đếm, ở descriptor và ở superblock (mục 6.1). Phần `changed bitmap bytes` của lab ở mục 2 cho thấy đúng thay đổi đó: byte 258 của block bitmap đổi từ `0x01` thành `0x03` khi block 2065 được cấp, vì 2065 = 258 × 8 + 1.

Bảng inode là một mảng inode cỡ cố định, `s_inode_size` byte mỗi inode. Số inode mỗi group do `mkfs` chọn một lần theo tỉ lệ byte cho mỗi inode (mục 3), và không đổi về sau. Tổng số inode chỉ tăng khi resize thêm group, mỗi group mới mang thêm chừng ấy inode ([resize.c dòng 1453-1454](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/resize.c#L1453-L1454)). Từ số inode N, kernel tính ra group, rồi block và offset của inode trong bảng inode của group đó. Cách tính và nội dung từng trường của inode có ở [inode.md](inode/inode.md).

### 4.4. Bản sao superblock

Superblock và GDT không được chép sang mọi group. Với tính năng `sparse_super`, bản sao chỉ nằm ở group 1 và các group là luỹ thừa của 3, 5 hay 7 ([super.rst dòng 10-13](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/super.rst?plain=1#L10-L13)). Kernel dùng đúng quy tắc này ([balloc.c dòng 866-871](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/balloc.c#L866-L871)). Với 8 group đó là group 1, 3, 5, 7, đúng như output. Bản sao bắt đầu ngay ở byte 0 của block đầu tiên trong group, còn bản chính bắt đầu ở byte 1024. Trường `s_block_group_nr` ghi bản sao thuộc group nào. Group 4 đọc ra `0x7a9d` ở offset `0x38`, vì block 131072 là superblock của journal. mke2fs chép UUID của filesystem vào trường `s_uuid` ở offset `0x30` của superblock này ([mkjournal.c dòng 73](https://github.com/tytso/e2fsprogs/blob/v1.46.5/lib/ext2fs/mkjournal.c#L73)). Byte `0x38` và `0x39` vì vậy là byte 8 và 9 của UUID, `9d 7a`, như lệnh `od` ở cuối output cho thấy.

Phần cuối của lab làm hỏng bản chính hai lần:

- **Đổi một byte của nhãn.** `demo` thành `Demo` làm checksum tính lại thành `0xb2adbf18`, khác `0x516f188d` đã lưu. `dumpe2fs` báo `Superblock checksum does not match superblock`. Nó mở lại image với cờ bỏ qua checksum, nên vẫn in được header. Exit status là mã lỗi đó ([dumpe2fs.c dòng 699-703 và 767-772](https://github.com/tytso/e2fsprogs/blob/v1.46.5/misc/dumpe2fs.c#L699-L772)). Exit status chỉ giữ 8 bit thấp, và 8 bit thấp của mã lỗi này là 152, số thứ tự của nó trong bảng lỗi ([ext2_err.et.in dòng 467](https://github.com/tytso/e2fsprogs/blob/v1.46.5/lib/ext2fs/ext2_err.et.in#L467)). `e2fsck -fn` tự chuyển sang bản sao ([unix.c dòng 1517-1542](https://github.com/tytso/e2fsprogs/blob/v1.46.5/e2fsck/unix.c#L1517-L1542)).
- **Ghi 0 cả superblock chính.** Chương trình không còn thấy magic `0xEF53`. `e2fsck -fn` báo `Bad magic number in super-block` rồi cũng chuyển sang bản sao, và trả 4, tức còn lỗi chưa sửa ([e2fsck.h dòng 82-87](https://github.com/tytso/e2fsprogs/blob/v1.46.5/e2fsck/e2fsck.h#L82-L87)). `e2fsck -fy -b 32768` đọc bản sao ở group 1, ghi lại bản chính, và trả 1, tức lỗi đã được sửa. Sau đó chương trình thấy lại magic, nhãn `demo` và checksum khớp, và `e2fsck -fn` trả 0.

Hai dòng còn lại của `e2fsck -fy -b 32768` không phải lỗi mới. Khi đọc từ bản sao, e2fsprogs xoá cờ `BLOCK_UNINIT` và `INODE_UNINIT` của mọi group ([openfs.c dòng 474-489](https://github.com/tytso/e2fsprogs/blob/v1.46.5/lib/ext2fs/openfs.c#L474-L489)). Lệnh `dumpe2fs -o superblock=32768` cho thấy điều đó: mọi group chỉ còn `ITABLE_ZEROED`. Các bitmap mà mkfs chưa từng ghi vì vậy bị đọc như bitmap thật, toàn số 0:

- **`Block bitmap differences`.** Block 130, block bitmap của group 1, toàn 0. Nhưng block 32768 tới 32896 của group 1 đang chứa bản sao superblock và GDT, và group 3, 5 cũng vậy. e2fsck bật lại các bit đó. Group 7 không có trong dòng này, vì nó không có cờ `BLOCK_UNINIT` (mục 4.2): block 136 là bitmap thật, với 129 bit đầu đã bật.
- **`Padding at end of inode bitmap is not set`.** Group có 8192 inode, nên inode bitmap chỉ dùng 1024 byte đầu của block 4096 byte, và 3072 byte còn lại phải là `0xFF`. Block 137 của group 0 đúng như vậy. Block 138 của group 1 chưa từng được ghi nên toàn 0. Bộ đọc bitmap thấy phần đệm không phải `0xFF` thì đặt cờ lỗi ([rw_bitmaps.c dòng 425-427](https://github.com/tytso/e2fsprogs/blob/v1.46.5/lib/ext2fs/rw_bitmaps.c#L425-L427)), và pass 5 của e2fsck in dòng này ([pass5.c dòng 888-891](https://github.com/tytso/e2fsprogs/blob/v1.46.5/e2fsck/pass5.c#L888-L891)).

Trước khi ghi, e2fsck đặt lại cờ cho từng group. Group không có block nào đã dùng, trừ group cuối, lấy lại `BLOCK_UNINIT`, và group không có inode nào đã dùng lấy lại `INODE_UNINIT` ([csum.c dòng 842-848](https://github.com/tytso/e2fsprogs/blob/v1.46.5/lib/ext2fs/csum.c#L842-L848)). Vì vậy sau khi sửa, group 1, 3, 5 chỉ còn `INODE_UNINIT` và `ITABLE_ZEROED`, và block 130 có 129 bit đầu đã bật. Block 138 vẫn toàn 0, nhưng group 1 lại có `INODE_UNINIT`, nên không ai đọc block đó nữa.

## 5. Thư mục

Thư mục là một file như mọi file khác: có inode, có block dữ liệu. Chỉ khác ở nội dung: block của thư mục chứa một dãy entry, mỗi entry nối một tên với một số inode. Tên file vì vậy nằm trong thư mục cha, không nằm trong inode. Một inode có thể có nhiều tên, mỗi tên là một entry ở đâu đó (hard link, ở [inode.md](inode/inode.md)).

### 5.1. Entry thư mục

ext4 lưu mỗi entry theo cấu trúc `ext4_dir_entry_2` ([directory.rst dòng 76-95](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/directory.rst?plain=1#L76-L95)):

<div align="center">

| Offset | Cỡ (byte) | Trường | Ý nghĩa |
|:---|---:|:---|:---|
| `0x0` | 4 | `inode` | Số inode mà tên trỏ tới, 0 là entry không dùng |
| `0x4` | 2 | `rec_len` | Số byte từ đầu entry này tới đầu entry kế tiếp |
| `0x6` | 1 | `name_len` | Độ dài tên, tối đa 255 ([ext4.h dòng 2293](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4.h#L2293)) |
| `0x7` | 1 | `file_type` | 1 file thường, 2 thư mục, 7 symlink ([directory.rst dòng 107-122](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/directory.rst?plain=1#L107-L122)) |
| `0x8` | `name_len` | `name` | Tên, không có byte 0 kết thúc |

</div>

Ba quy tắc giữ cho block đọc được tuần tự từ đầu tới cuối:

- **`rec_len` là bội của 4, và entry không vắt qua hai block** ([directory.rst dòng 20-27](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/directory.rst?plain=1#L20-L27)). Kernel kiểm cả hai khi đọc, sai thì báo `rec_len % 4 != 0` hay `directory entry overrun` ([dir.c dòng 93-99](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/dir.c#L93-L99)).
- **Entry cuối kéo tới hết block.** `rec_len` của nó phủ cả phần trống còn lại. Thêm tên mới là cắt bớt phần dư của một entry đang có.
- **12 byte cuối là tail.** Với `metadata_csum`, cuối mỗi block là một entry giả: inode 0, `rec_len` 12, `name_len` 0, `file_type` `0xDE`, rồi 4 byte checksum `det_checksum` ([directory.rst dòng 149-184](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/directory.rst?plain=1#L149-L184)).

Lab dưới đây tạo thư mục `/d` với năm entry đủ loại: ba file, một thư mục con và một symlink. Script dưới đây làm các bước cần kernel: tạo `/d`, `rm /d/notes.txt`, đọc lại `/d` sau khi một byte bị sửa, và tạo rồi xoá một tên trong thư mục `/big` hai block.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Mount an image through a loop device and change one directory.
#   create: make /d with a file, a longer name, a subdirectory and a symlink
#   rm:     remove /d/notes.txt
#   check:  list /d, stat /d/a, print the ext4 errors and warnings of this
#           mount (the loop device name is printed as loopN)
#   big:    make /big with 210 names entry-0001 .. entry-0210, enough for
#           a second directory block
#   rmbig:  remove /big/entry-0204
# The image is fs.img unless a second argument names another one.
# Mounting needs root, so run it in a privileged container, from the
# directory that holds the image and this script:
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/mnt.sh create
set -u
export LC_ALL=C

loop=$(losetup --find --show "/work/${2:-fs.img}")
if [[ ! $loop =~ ^/dev/loop[0-9]+$ ]]; then
  echo "unexpected loop device: $loop"
  exit 1
fi
trap 'umount /mnt 2>/dev/null; losetup -d "$loop"' EXIT
name=${loop#/dev/}

# Mark the kernel log so that only lines of this run are printed.
tag="mnt.sh $name $(date +%s%N)"
echo "$tag" > /dev/kmsg
mount "$loop" /mnt

case "$1" in
  create)
    mkdir /mnt/d
    touch /mnt/d/a
    echo "meeting at 10" > /mnt/d/notes.txt
    touch /mnt/d/report-2026.pdf
    mkdir /mnt/d/img
    ln -s notes.txt /mnt/d/last
    sync
    find /mnt/d -printf '%i %y %p\n' | sort -n
    ;;
  rm)
    rm /mnt/d/notes.txt
    sync
    ;;
  check)
    echo "== ls /mnt/d"
    ls -m /mnt/d 2>&1
    echo "== stat /mnt/d/a"
    stat -c '%i %F %n' /mnt/d/a 2>&1
    umount /mnt
    echo "== kernel errors and warnings"
    dmesg --notime | sed -n "/$tag/,\$p" | grep "EXT4-fs.*$name)" | grep -E 'error|warning' | sed "s/$name/loopN/g"
    ;;
  big)
    mkdir /mnt/big
    for i in $(seq 1 210); do
      touch "/mnt/big/$(printf 'entry-%04d' "$i")"
    done
    sync
    echo "$(ls /mnt/big | wc -l) names, /big is $(stat -c %s /mnt/big) bytes"
    ;;
  rmbig)
    rm /mnt/big/entry-0204
    sync
    ;;
esac
```

</details>

<details>
<summary>Output</summary>

```bash
truncate -s 64M fs.img && mkfs.ext4 -q -F -b 4096 -U 3f9c2d1e-7a4b-4c8d-9e0f-1a2b3c4d5e6f fs.img
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/mnt.sh create
# -> 12 d /mnt/d
# -> 13 f /mnt/d/a
# -> 14 f /mnt/d/notes.txt
# -> 15 f /mnt/d/report-2026.pdf
# -> 16 d /mnt/d/img
# -> 17 l /mnt/d/last
```

</details>

Chương trình C++ dưới đây đọc một block thư mục thẳng từ image, in từng entry và tự tính lại checksum ở tail. Output của nó đọc block của `/d` trước `rm`, sau `rm` và sau khi sửa một byte. Phần sau tìm các chỗ tên cũ còn sót, rồi xoá entry đứng đầu block thứ hai của `/big`.

<details>
<summary>Code</summary>

```cpp
// Parse one ext4 directory block straight from the image file: print every
// entry (offset, inode, rec_len, name_len, file type, name, and the minimum
// length 8 + name_len rounded up to 4), then the 12-byte tail entry and its
// checksum, stored and recomputed.
// Checksum rule (metadata_csum without the csum_seed feature):
//   seed = crc32c(~0, superblock uuid)
//   csum = crc32c(seed, le32 inode, le32 generation, block[0, size - 12))
//   no final inversion.
// The block number, inode number and generation come from debugfs.
// Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra dirent.cpp -o dirent && ./dirent fs.img BLOCK INODE GENERATION
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

static uint32_t crc_table[256];

// CRC32C (Castagnoli), reflected polynomial 0x82F63B78.
static void make_crc_table() {
  for (uint32_t i = 0; i < 256; i++) {
    uint32_t c = i;
    for (int k = 0; k < 8; k++) {
      c = (c & 1) ? (c >> 1) ^ 0x82F63B78 : c >> 1;
    }
    crc_table[i] = c;
  }
}

static uint32_t crc32c(uint32_t crc, const uint8_t *p, size_t n) {
  for (size_t i = 0; i < n; i++) {
    crc = crc_table[(crc ^ p[i]) & 0xff] ^ (crc >> 8);
  }
  return crc;
}

static uint32_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }

static uint32_t le32(const uint8_t *p) {
  return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
}

static std::vector<uint8_t> read_at(std::ifstream &f, uint64_t pos, size_t n) {
  std::vector<uint8_t> buf(n);
  f.seekg(pos);
  f.read((char *)buf.data(), n);
  return buf;
}

static const char *type_name(uint8_t t) {
  static const char *names[] = {"unknown", "file", "dir",  "chrdev",
                                "blkdev",  "fifo", "sock", "symlink"};
  if (t < 8) return names[t];
  return "?";
}

int main(int argc, char **argv) {
  if (argc != 5) {
    std::fprintf(stderr, "usage: %s IMAGE BLOCK INODE GENERATION\n", argv[0]);
    return 1;
  }
  std::ifstream f(argv[1], std::ios::binary);
  uint64_t block = std::stoull(argv[2]);
  uint32_t ino = std::stoul(argv[3]);
  uint32_t gen = std::stoul(argv[4]);

  // Superblock at byte 1024: s_log_block_size at 0x18, s_uuid at 0x68.
  std::vector<uint8_t> sb = read_at(f, 1024, 1024);
  uint32_t bs = 1024u << le32(&sb[0x18]);
  std::vector<uint8_t> b = read_at(f, block * bs, bs);
  uint32_t tail = bs - 12;

  std::printf("off   inode  rec_len  name_len  type     min  name\n");
  uint32_t off = 0;
  while (off < tail) {
    const uint8_t *e = &b[off];
    uint32_t rec_len = le16(e + 4);
    uint8_t name_len = e[6];
    uint32_t min = (8 + name_len + 3) & ~3u;
    std::string name((const char *)e + 8, name_len);
    std::printf("%4u  %5u  %7u  %8u  %-7s  %3u  %s\n", off, le32(e), rec_len,
                name_len, type_name(e[7]), min, name.c_str());
    if (rec_len < 12) break;
    off += rec_len;
  }

  const uint8_t *t = &b[tail];
  std::printf("tail at %u: inode %u rec_len %u name_len %u type 0x%02X\n",
              tail, le32(t), le16(t + 4), t[6], t[7]);

  make_crc_table();
  uint8_t ino_le[4] = {uint8_t(ino), uint8_t(ino >> 8), uint8_t(ino >> 16),
                       uint8_t(ino >> 24)};
  uint8_t gen_le[4] = {uint8_t(gen), uint8_t(gen >> 8), uint8_t(gen >> 16),
                       uint8_t(gen >> 24)};
  uint32_t csum = crc32c(~0u, &sb[0x68], 16);
  csum = crc32c(csum, ino_le, 4);
  csum = crc32c(csum, gen_le, 4);
  csum = crc32c(csum, b.data(), tail);
  uint32_t stored = le32(t + 8);
  std::printf("checksum stored 0x%08x computed 0x%08x -> %s\n", stored, csum,
              stored == csum ? "match" : "MISMATCH");
  return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
debugfs -R 'stat /d' fs.img 2>/dev/null | grep -E '^(Inode|Generation):'
# -> Inode: 12   Type: directory    Mode:  0755   Flags: 0x80000
# -> Generation: 768503381    Version: 0x00000000:00000006
debugfs -R 'blocks /d' fs.img 2>/dev/null
# -> 2065
g++ -std=c++17 -O2 -Wall -Wextra dirent.cpp -o dirent && ./dirent fs.img 2065 12 768503381
# -> off   inode  rec_len  name_len  type     min  name
# ->    0     12       12         1  dir       12  .
# ->   12      2       12         2  dir       12  ..
# ->   24     13       12         1  file      12  a
# ->   36     14       20         9  file      20  notes.txt
# ->   56     15       24        15  file      24  report-2026.pdf
# ->   80     16       12         3  dir       12  img
# ->   92     17     3992         4  symlink   12  last
# -> tail at 4084: inode 0 rec_len 12 name_len 0 type 0xDE
# -> checksum stored 0x80cbf5ae computed 0x80cbf5ae -> match
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/mnt.sh rm
./dirent fs.img 2065 12 768503381
# -> off   inode  rec_len  name_len  type     min  name
# ->    0     12       12         1  dir       12  .
# ->   12      2       12         2  dir       12  ..
# ->   24     13       32         1  file      12  a
# ->   56     15       24        15  file      24  report-2026.pdf
# ->   80     16       12         3  dir       12  img
# ->   92     17     3992         4  symlink   12  last
# -> tail at 4084: inode 0 rec_len 12 name_len 0 type 0xDE
# -> checksum stored 0x7dc428ef computed 0x7dc428ef -> match
xxd -s $((2065*4096+24)) -l 32 fs.img
# -> 00811018: 0d00 0000 2000 0101 6100 0000 0000 0000  .... ...a.......
# -> 00811028: 0000 0000 0000 0000 0000 0000 0000 0000  ................
debugfs -R 'ls -d /d' fs.img 2>/dev/null
# ->  12  (12) .    2  (12) ..    13  (32) a    15  (24) report-2026.pdf
# ->  16  (12) img    17  (3992) last
grep -abo 'notes.txt' fs.img
# -> 86060:notes.txt
# -> 106536:notes.txt
# -> 172072:notes.txt
printf R | dd of=fs.img bs=1 seek=$((2065*4096+64)) conv=notrunc status=none
./dirent fs.img 2065 12 768503381 | tail -n 1
# -> checksum stored 0x7dc428ef computed 0xb9fae523 -> MISMATCH
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/mnt.sh check
# -> == ls /mnt/d
# -> ls: reading directory '/mnt/d': Bad message
# -> == stat /mnt/d/a
# -> stat: cannot statx '/mnt/d/a': Bad message
# -> == kernel errors and warnings
# -> EXT4-fs error (device loopN): htree_dirblock_to_tree:1082: inode #12: comm ls: Directory block failed checksum
# -> EXT4-fs error (device loopN): __ext4_find_entry:1693: inode #12: comm stat: checksumming directory block 0
e2fsck -fn fs.img 2>/dev/null | grep -B1 -A1 'fails checksum'
# -> Pass 2: Checking directory structure
# -> Directory inode 12, block #0: directory passes checks but fails checksum.
# -> Fix? no
dumpe2fs -h fs.img 2>/dev/null | grep 'error err'
# -> First error err:          EFSBADCRC
# -> Last error err:           EFSBADCRC
printf r | dd of=fs.img bs=1 seek=$((2065*4096+64)) conv=notrunc status=none
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/mnt.sh check
# -> == ls /mnt/d
# -> a, img, last, report-2026.pdf
# -> == stat /mnt/d/a
# -> 13 regular empty file /mnt/d/a
# -> == kernel errors and warnings
# -> EXT4-fs (loopN): warning: mounting fs with errors, running e2fsck is recommended
echo '== where notes.txt survives'; debugfs -R 'stat <8>' fs.img 2>/dev/null | grep -A1 '^EXTENTS'
# -> == where notes.txt survives
# -> EXTENTS:
# -> (0-9):15-24, (10-24):26-40, (25-1023):1066-2064
debugfs -R 'logdump -aO' fs.img 2>/dev/null | grep -E 'descriptor block\) at|FS block (2065|42) '
# -> Found expected sequence 2, type 1 (descriptor block) at block 1
# ->   FS block 2065 logged at journal block 6 (flags 0x2)
# ->   FS block 42 logged at journal block 10 (flags 0xa)
# -> Found expected sequence 3, type 1 (descriptor block) at block 12
# -> Found expected sequence 6, type 1 (descriptor block) at block 15
# ->   FS block 2065 logged at journal block 16 (flags 0x0)
# -> Found expected sequence 9, type 1 (descriptor block) at block 23
for o in 86060 106536 172072; do echo "$o = $((o/4096)) * 4096 + $((o%4096))"; done
# -> 86060 = 21 * 4096 + 44
# -> 106536 = 26 * 4096 + 40
# -> 172072 = 42 * 4096 + 40
./dirent fs.img 21 12 768503381 | grep -E 'notes|checksum'
# ->   36     14       20         9  file      20  notes.txt
# -> checksum stored 0x80cbf5ae computed 0x80cbf5ae -> match
debugfs -R 'imap <17>' fs.img 2>/dev/null | grep -o 'located.*'; debugfs -R 'stat <17>' fs.img 2>/dev/null | grep -E 'Type|Fast link'
# -> located at block 42, offset 0x0000
# -> Inode: 17   Type: symlink    Mode:  0777   Flags: 0x0
# -> Fast link dest: "notes.txt"
cmp -i $((26*4096)):$((42*4096)) -n 256 fs.img fs.img && echo "blocks 26 and 42: first 256 bytes equal"
# -> blocks 26 and 42: first 256 bytes equal
echo '== removing the first entry of a block'; truncate -s 16M lin.img && mkfs.ext4 -q -F -b 4096 -O ^dir_index -U 3f9c2d1e-7a4b-4c8d-9e0f-1a2b3c4d5e70 lin.img
# -> == removing the first entry of a block
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/mnt.sh big lin.img
# -> 210 names, /big is 8192 bytes
debugfs -R 'stat /big' lin.img 2>/dev/null | grep -E '^(Inode|Generation):'
# -> Inode: 12   Type: directory    Mode:  0755   Flags: 0x80000
# -> Generation: 3253201705    Version: 0x00000000:000000d3
debugfs -R 'blocks /big' lin.img 2>/dev/null
# -> 1291 1292
xxd -s $((1292*4096)) -l 20 -c 20 lin.img && ./dirent lin.img 1292 12 3253201705 | head -n 3
# -> 0050c000: d800 0000 1400 0a01 656e 7472 792d 3032 3034 0000  ........entry-0204..
# -> off   inode  rec_len  name_len  type     min  name
# ->    0    216       20        10  file      20  entry-0204
# ->   20    217       20        10  file      20  entry-0205
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/mnt.sh rmbig lin.img
xxd -s $((1292*4096)) -l 20 -c 20 lin.img && ./dirent lin.img 1292 12 3253201705 | head -n 3
# -> 0050c000: 0000 0000 1400 0000 0000 0000 0000 0000 0000 0000  ....................
# -> off   inode  rec_len  name_len  type     min  name
# ->    0      0       20         0  unknown    8
# ->   20    217       20        10  file      20  entry-0205
```

</details>

Hình dưới vẽ block của `/d` trước và sau `rm`:

<p align="center">
  <img src="images/dir_block.svg" alt="Block 2065 của thư mục /d, 4096 byte, hai hàng. Trước rm: entry . ở offset 0 (inode 12, rec_len 12), .. ở 12 (inode 2, rec_len 12), a ở 24 (inode 13, rec_len 12), notes.txt ở 36 (inode 14, rec_len 20), report-2026.pdf ở 56 (inode 15, rec_len 24), img ở 80 (inode 16, rec_len 12), last ở 92 (inode 17, rec_len 3992, chỉ cần 12 byte, phần còn lại trống), tail ở 4084 (type 0xDE, crc32c). Sau rm notes.txt: entry a có rec_len 32, phủ cả 20 byte của notes.txt nay đã ghi 0; các entry khác giữ nguyên offset; tail có checksum mới">
</p>

- **`rec_len` lớn hơn chỗ entry cần.** Cột `min` là 8 byte header cộng tên, làm tròn lên bội của 4. `notes.txt` cần 8 + 9 = 17, tròn thành 20. Entry `last` ở offset 92 cần 12 byte nhưng có `rec_len` 3992, kéo tới offset 4084 nơi tail bắt đầu. Tên mới được đặt vào phần dư như vậy. Phần `root directory entries` của lab ở mục 2 cho thấy đúng điều đó: `rec_len` của `lost+found` giảm từ 4060 còn 20, và `a.txt` nằm ở offset 44 với `rec_len` 4040.
- **Checksum gắn block với thư mục chủ.** Phép tính bắt đầu từ seed của filesystem (mục 4.2). crc32c chạy tiếp qua số inode và generation của thư mục, rồi qua 4084 byte đầu của block ([directory.rst dòng 186-189](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/directory.rst?plain=1#L186-L189)). Code ở [inode.c dòng 4735-4740](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4735-L4740) và [namei.c dòng 376-382](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L376-L382). Generation là một số 32 bit trong inode, ext4 chọn ngẫu nhiên mỗi khi cấp inode cho file mới ([ialloc.c dòng 1284](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L1284)), và lab lấy nó bằng `debugfs`. Vì có số inode và generation, block chép nhầm sang thư mục khác cũng bị phát hiện, kể cả thư mục mới dùng lại số inode của một thư mục đã xoá.

$$
\texttt{det\_checksum} = \mathrm{crc32c}(\text{seed},\ \text{inode} \,\|\, \text{generation} \,\|\, \text{block}[0 \ldots 4083])
$$

- **`rm` gộp chỗ vào entry đứng trước, rồi ghi 0.** Sau `rm notes.txt`, `rec_len` của `a` tăng từ 12 lên 32, đúng bằng 12 + 20. Kernel cộng `rec_len` của entry bị xoá vào entry đứng trước, rồi ghi 0 lên cả entry bị xoá ([namei.c dòng 2679-2690](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L2679-L2690)). Dòng `xxd` cho thấy 20 byte từ offset 36 toàn số 0, nên `debugfs ls -d` không còn thấy tên cũ. Entry bị xoá đứng đầu block thì không có entry trước nó. Kernel giữ `rec_len` để vẫn đi tiếp được sang entry sau, và ghi 0 lên phần còn lại của entry, kể cả `inode` và tên ([namei.c dòng 2691-2698](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L2691-L2698)). Phần cuối của output chạy đúng ca này. Thư mục `/big` nằm trên image tạo với `-O ^dir_index`, nên vẫn là thư mục tuyến tính, và tên được xếp theo thứ tự tạo. Sau `rm`, entry `entry-0204` ở offset 0 của block thứ hai chỉ còn `rec_len` 20, mọi byte khác của nó là 0, và entry kế tiếp giữ nguyên chỗ.
- **Tên cũ vẫn còn ở chỗ khác.** `grep` thấy `notes.txt` ở ba offset, và phần `where notes.txt survives` kiểm từng chỗ. Journal có ba extent: journal block 0 tới 9 là block 15 tới 24, journal block 10 tới 24 là block 26 tới 40. `logdump` cho thấy transaction 2, lúc tạo `/d`, chép block 2065 vào journal block 6 và block 42 vào journal block 10. 86060 = 21 × 4096 + 44, và block 21 là journal block 6: `dirent` đọc nó ra đúng block thư mục trước `rm`, checksum khớp. 106536 = 26 × 4096 + 40, và block 26 là journal block 10, bản sao của block 42 (`cmp` thấy 256 byte đầu bằng nhau). 172072 = 42 × 4096 + 40: block 42 chứa inode 17 ở offset 0, và offset 40 của inode là trường `i_block`, nơi symlink `last` lưu đích `notes.txt` ngay trong inode ([inode.md](inode/inode.md)).
- **Sai một byte là kernel từ chối cả block.** Lab đổi `r` thành `R` trong `report-2026.pdf`, và checksum tính lại thành `0xb9fae523`. `ls` và `stat` đều báo `Bad message`, vì ext4 dùng mã `EBADMSG` cho lỗi checksum, dưới tên `EFSBADCRC` ([ext4.h dòng 3844-3845](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4.h#L3844-L3845)). Kernel ghi hai dòng log khác nhau cho cùng block hỏng. `ls` đọc thư mục qua đường của htree, kể cả khi thư mục chỉ có một block. Khi có `dir_index`, `is_dx_dir` coi thư mục đúng một block như thư mục có chỉ mục ([dir.c dòng 45-56](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/dir.c#L45-L56)), dù `/d` không có cờ `INDEX` (Flags `0x80000`). Block vì vậy được đọc trong `htree_dirblock_to_tree`, và lỗi in ra là `Directory block failed checksum` ([namei.c dòng 204-208](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L204-L208)). `stat` thì tìm tên qua `__ext4_find_entry`, hàm này tự kiểm checksum của từng block và in `checksumming directory block 0` ([namei.c dòng 1689-1699](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L1689-L1699)). Kernel còn ghi lỗi vào superblock, nên `dumpe2fs` in `First error err: EFSBADCRC`. Sửa lại byte đó thì `ls` chạy được. Nhưng cho tới khi chạy `e2fsck`, mỗi lần mount kernel vẫn cảnh báo `mounting fs with errors` ([super.c dòng 3102-3105](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L3102-L3105)).

### 5.2. Tìm tên theo đường dẫn

Trong thư mục không có chỉ mục, tìm một tên là đọc lần lượt từng block. Trong mỗi block, đi theo `rec_len` từ entry này sang entry kế, bỏ qua entry có `inode` bằng 0. ext4 so tên trong `ext4_match` ([namei.c dòng 1487-1527](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L1487-L1527)). Trừ thư mục bật tính năng không phân biệt hoa thường (casefold), hai tên bằng nhau khi cùng độ dài và cùng từng byte ([fname.c dòng 543-547](https://github.com/torvalds/linux/blob/v6.8/fs/crypto/fname.c#L543-L547)). Vì vậy, mặc định `A.txt` và `a.txt` là hai tên khác nhau.

Đi theo đường dẫn là lặp lại phép tìm đó cho từng thành phần. Phép đi bắt đầu từ thư mục gốc, luôn là inode 2 ([special_inodes.rst dòng 18-19](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/special_inodes.rst?plain=1#L18-L19)). Với mỗi thành phần, kernel tìm tên trong thư mục hiện tại rồi đọc inode tìm được. Process phải có quyền search, tức bit `x`, trên mỗi thư mục đi qua ([path_resolution(7), bước 2 "walk along the path"](https://manpages.ubuntu.com/manpages/jammy/en/man7/path_resolution.7.html)). Cách kernel kiểm quyền này sẽ viết ở `filesystem/virtualfs/`.

Lab dưới đây đi đường dẫn trên image mà không qua kernel. Script đầu tạo `/etc/hosts` và thư mục `/big` chứa 5000 file.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Fill fs.img (an empty ext4 image in the current directory) for the
# path-lookup lab: /etc/hosts and a directory /big with 5000 files.
# It mounts the image, so it runs as root inside a throwaway container:
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/create.sh
set -euo pipefail
export LC_ALL=C
cd /work

mnt=$(mktemp -d)
dev=$(losetup --find --show fs.img)
[[ $dev =~ ^/dev/loop[0-9]+$ ]] || { echo "unexpected device $dev"; exit 1; }
trap 'umount "$mnt" || true; losetup -d "$dev"' EXIT
mount "$dev" "$mnt"

mkdir "$mnt/etc"
echo '127.0.0.1 localhost' > "$mnt/etc/hosts"

mkdir "$mnt/big"
for i in $(seq -f '%05g' 0 4999); do
    : > "$mnt/big/f$i"
done
echo found > "$mnt/big/f03141"

echo "files in /big: $(ls "$mnt/big" | wc -l)"
echo "/big size: $(stat -c %s "$mnt/big") bytes"
```

</details>

<details>
<summary>Output</summary>

```bash
truncate -s 256M fs.img && mkfs.ext4 -q -F -b 4096 -U 5a1d6c3e-2b7f-4e9a-8c0d-4f3e2a1b0c9d -E hash_seed=3c1f9a2e-5b6d-4e8f-9a0b-1c2d3e4f5a6b fs.img
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/create.sh
# -> files in /big: 5000
# -> /big size: 131072 bytes
```

</details>

Chương trình C++ dưới đây đọc superblock và bảng mô tả group (mục 4), tìm inode theo số, đọc các block của thư mục, rồi so từng entry. Phần đọc inode và extent được viết gọn, chi tiết của nó ở [inode.md](inode/inode.md). Phần sau của output dùng `debugfs` để xem chỉ mục của `/big` (mục 5.3).

<details>
<summary>Code</summary>

```cpp
// Path lookup on an ext4 image without the kernel: start at the root
// directory (inode 2), and for each path component read the directory's
// blocks one by one, scan the entries linearly, and follow the matching
// entry to the next inode. It ignores the htree index on purpose.
// fs.img comes from create.sh. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra walk.cpp -o walk && ./walk fs.img /etc/hosts
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

using Bytes = std::vector<uint8_t>;

uint32_t le16(const uint8_t* p) { return p[0] | p[1] << 8; }
uint32_t le32(const uint8_t* p) { return le16(p) | le16(p + 2) << 16; }

void fail(const std::string& msg) { throw std::runtime_error(msg); }

// ---- image, superblock, inodes, extents (minimal) ----

struct Fs {
    std::ifstream img;
    uint64_t block_size = 0;
    uint32_t inodes_per_group = 0;
    uint32_t inode_size = 0;
    uint32_t desc_size = 32;

    Bytes read(uint64_t offset, size_t len) {
        Bytes buf(len);
        img.seekg(offset);
        if (!img.read(reinterpret_cast<char*>(buf.data()), len)) fail("short read");
        return buf;
    }
    Bytes block(uint64_t n) { return read(n * block_size, block_size); }
};

void open_fs(Fs& fs, const char* path) {
    fs.img.open(path, std::ios::binary);
    if (!fs.img) fail("cannot open image");
    Bytes sb = fs.read(1024, 1024);
    if (le16(&sb[56]) != 0xEF53) fail("not an ext2/3/4 superblock");
    fs.block_size = 1024u << le32(&sb[24]);
    fs.inodes_per_group = le32(&sb[40]);
    fs.inode_size = le16(&sb[88]);
    if (le32(&sb[96]) & 0x80) fs.desc_size = le16(&sb[254]);  // INCOMPAT_64BIT
}

struct Inode {
    uint32_t mode = 0;
    uint64_t size = 0;
    Bytes i_block;  // 60 bytes: the extent tree root
};

Inode read_inode(Fs& fs, uint32_t n) {
    uint32_t group = (n - 1) / fs.inodes_per_group;
    uint32_t index = (n - 1) % fs.inodes_per_group;
    uint64_t gdt = (fs.block_size == 1024 ? 2 : 1) * fs.block_size;
    Bytes gd = fs.read(gdt + uint64_t(group) * fs.desc_size, fs.desc_size);
    uint64_t table = le32(&gd[8]);
    if (fs.desc_size >= 64) table |= uint64_t(le32(&gd[0x28])) << 32;
    Bytes raw = fs.read(table * fs.block_size + uint64_t(index) * fs.inode_size, fs.inode_size);
    Inode ino;
    ino.mode = le16(&raw[0]);
    ino.size = le32(&raw[4]) | uint64_t(le32(&raw[108])) << 32;
    ino.i_block.assign(raw.begin() + 40, raw.begin() + 100);
    return ino;
}

// Physical block numbers of the inode's logical blocks 0, 1, 2, ...
std::vector<uint64_t> data_blocks(const Inode& ino) {
    const uint8_t* h = ino.i_block.data();
    if (le16(h) != 0xF30A) fail("no extent header in i_block");
    if (le16(h + 6) != 0) fail("extent tree depth > 0: not handled here");
    std::vector<uint64_t> blocks;
    for (uint32_t i = 0; i < le16(h + 2); i++) {
        const uint8_t* e = h + 12 + 12 * i;
        uint32_t logical = le32(e), len = le16(e + 4);
        uint64_t start = uint64_t(le16(e + 6)) << 32 | le32(e + 8);
        if (len > 32768) fail("uninitialized extent");
        if (logical != blocks.size()) fail("hole in the block list");
        for (uint32_t k = 0; k < len; k++) blocks.push_back(start + k);
    }
    return blocks;
}

// ---- the directory walk ----

struct Lookup {
    uint32_t found = 0;  // inode number, 0 = not found
    uint8_t type = 0;
    size_t blocks_read = 0;
    size_t compared = 0;
};

Lookup find_entry(Fs& fs, const Inode& dir, const std::string& name) {
    Lookup r;
    for (uint64_t pblk : data_blocks(dir)) {
        Bytes b = fs.block(pblk);
        r.blocks_read++;
        for (size_t off = 0; off < b.size();) {
            uint32_t inode = le32(&b[off]), rec_len = le16(&b[off + 4]);
            uint32_t name_len = b[off + 6];
            if (rec_len < 12 || off + rec_len > b.size()) fail("bad rec_len");
            if (inode != 0) {
                r.compared++;
                if (name_len == name.size() && memcmp(&b[off + 8], name.data(), name_len) == 0) {
                    r.found = inode;
                    r.type = b[off + 7];
                    return r;
                }
            }
            off += rec_len;
        }
    }
    return r;
}

const char* type_name(uint8_t t) {
    if (t == 1) return "file";
    if (t == 2) return "dir";
    return "other";
}

int main(int argc, char** argv) {
    if (argc != 3 || argv[2][0] != '/') {
        fprintf(stderr, "usage: %s IMAGE /ABS/PATH\n", argv[0]);
        return 2;
    }
    try {
        Fs fs;
        open_fs(fs, argv[1]);
        uint32_t cur = 2;  // the root directory is always inode 2
        printf("%-8s %8s %10s %11s %8s %7s %5s\n", "name", "dir_ino", "dir_blocks",
               "blocks_read", "compared", "found", "type");
        std::stringstream path(argv[2] + 1);
        std::string name;
        while (std::getline(path, name, '/')) {
            Inode dir = read_inode(fs, cur);
            if ((dir.mode & 0xF000) != 0x4000) fail("not a directory");
            Lookup r = find_entry(fs, dir, name);
            printf("%-8s %8u %10zu %11zu %8zu ", name.c_str(), cur,
                   size_t(dir.size / fs.block_size), r.blocks_read, r.compared);
            if (r.found == 0) {
                printf("%7s\n", "-");
                printf("%s: not found\n", name.c_str());
                return 1;
            }
            printf("%7u %5s\n", r.found, type_name(r.type));
            cur = r.found;
        }
        Inode target = read_inode(fs, cur);
        std::string text;
        std::vector<uint64_t> blocks = data_blocks(target);
        if (!blocks.empty()) {
            Bytes b = fs.block(blocks[0]);
            text.assign(b.begin(), b.begin() + std::min<uint64_t>(target.size, 32));
        }
        if (!text.empty() && text.back() == '\n') text.pop_back();
        printf("inode %u: %llu bytes, data block %llu: \"%s\"\n", cur,
               (unsigned long long)target.size,
               (unsigned long long)(blocks.empty() ? 0 : blocks[0]), text.c_str());
    } catch (const std::exception& e) {
        fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra walk.cpp -o walk && ./walk fs.img /etc/hosts
# -> name      dir_ino dir_blocks blocks_read compared   found  type
# -> etc             2          1           1        4      12   dir
# -> hosts          12          1           1        3      13  file
# -> inode 13: 20 bytes, data block 37888: "127.0.0.1 localhost"
./walk fs.img /big/f03141
# -> name      dir_ino dir_blocks blocks_read compared   found  type
# -> big             2          1           1        5   32769   dir
# -> f03141      32769         32          16     2427    3155  file
# -> inode 3155: 6 bytes, data block 37376: "found"
./walk fs.img /big/nope
# -> name      dir_ino dir_blocks blocks_read compared   found  type
# -> big             2          1           1        5   32769   dir
# -> nope        32769         32          32     5002       -
# -> nope: not found
dumpe2fs -h fs.img 2>/dev/null | grep -E '^(Filesystem flags|Default directory hash|Directory Hash Seed):' | sed 's/ *$//'
# -> Filesystem flags:         signed_directory_hash
# -> Default directory hash:   half_md4
# -> Directory Hash Seed:      3c1f9a2e-5b6d-4e8f-9a0b-1c2d3e4f5a6b
debugfs -R 'stat /big' fs.img 2>/dev/null | grep -o 'Flags: 0x[0-9a-f]*'
# -> Flags: 0x81000
debugfs -R 'htree /big' fs.img 2>/dev/null > htree.txt
sed -n -e 's/^[[:space:]]*//' -e '/^Hash Version\|^Indirect levels\|^Number of entries/p' htree.txt
# -> Hash Version: 1
# -> Indirect levels: 0
# -> Number of entries (count): 31
# -> Number of entries (limit): 507
seed=$(dumpe2fs -h fs.img 2>/dev/null | awk '/^Directory Hash Seed:/ {print $4}')
debugfs -R "dx_hash -h half_md4 -s $seed f03141" fs.img 2>/dev/null | tee hash.txt
# -> Hash of f03141 is 0xd2628fee (minor 0xc63a9805)
h=$(printf '0x%08x' "$(awk '{print $5}' hash.txt)")
{ sed -n '/^Entry/p; /^$/q' htree.txt; echo "name f03141: Hash $h"; } | LC_ALL=C sort -k4,4 | grep -B1 -A1 '^name'
# -> Entry #25: Hash 0xd17f870e, block 15
# -> name f03141: Hash 0xd2628fee
# -> Entry #26: Hash 0xd8aa6a60, block 29
sed -n '/^Reading directory block 15,/,/^Entry/p' htree.txt | grep -o -E '^Reading.*|[0-9]+ 0x[0-9a-f-]+ \([0-9]+\) f03141'
# -> Reading directory block 15, phys 4155
# -> 3155 0xd2628fee-c63a9805 (16) f03141
blk=$(debugfs -R 'bmap /big 0' fs.img 2>/dev/null)
xxd -s $((blk * 4096)) -l 40 -c 12 fs.img
# -> 0102c000: 0180 0000 0c00 0102 2e00 0000  ............
# -> 0102c00c: 0200 0000 f40f 0202 2e2e 0000  ............
# -> 0102c018: 0000 0000 0108 0000 fb01 1f00  ............
# -> 0102c024: 0100 0000                      ....
lin=$(./walk fs.img /big/f03141 | awk '$1 == "f03141" {print $4 " of " $3}')
lvl=$(awk '/Indirect levels/ {print $3}' htree.txt)
echo "f03141: linear walk reads $lin blocks, htree reads $((lvl + 2)) (root + leaf)"
# -> f03141: linear walk reads 16 of 32 blocks, htree reads 2 (root + leaf)
```

</details>

- **Mỗi thành phần là một lần tìm.** Với `/etc/hosts`, chương trình so 4 entry trong block duy nhất của thư mục gốc: `.`, `..`, `lost+found` và `etc`. Tên `etc` dẫn tới inode 12. Trong `/etc`, nó so 3 entry để ra inode 13, rồi đọc block 37888 chứa nội dung file.
- **Thư mục lớn tốn nhiều lần đọc.** `/big` có 5002 entry trong 32 block. Tìm `f03141` phải đọc 16 block và so 2427 entry. Tên không có, như `nope`, thì phải đọc hết 32 block và so cả 5002 entry mới biết là không có.
- **Kernel đi cùng đường, nhưng có cache.** Kernel tìm trong dentry cache trước, và chỉ hỏi ext4 khi cache không có tên đó ([namei.c dòng 1617-1651](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L1617-L1651)). Dentry cache sẽ viết ở `filesystem/virtualfs/`.

### 5.3. Thư mục lớn và htree

Tìm tuần tự trong thư mục 5000 tên tốn tới 32 lần đọc block. Với tính năng `dir_index`, thư mục lớn hơn một block được đánh chỉ mục bằng một cây băm (htree). Block đầu của thư mục thành gốc của cây ([directory.rst dòng 206-209](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/directory.rst?plain=1#L206-L209)). Gốc vẫn bắt đầu bằng entry `.` và `..`. Nhưng `rec_len` của `..` bằng block size trừ 12, phủ hết phần còn lại của block ([directory.rst dòng 271-275](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/directory.rst?plain=1#L271-L275)). Code đọc tuần tự vì vậy thấy gốc như một block chỉ có `.` và `..`. Nó đọc tiếp các block lá như thư mục thường ([directory.rst dòng 231-234](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/directory.rst?plain=1#L231-L234)). Chương trình `walk` ở mục 5.2 tìm được `f03141` chính nhờ điều này.

Phần được `..` phủ chứa một mảng cặp (hash, block), sắp theo hash. Tìm một tên theo ba bước:

1. Băm tên. Thuật toán lấy từ trường `hash_version` trong gốc, không lấy từ superblock ([namei.c dòng 850-853](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L850-L853)). Superblock cho seed `s_hash_seed`, và cờ trong `s_flags` chọn biến thể có dấu hay không dấu của thuật toán. `s_def_hash_version` của superblock chỉ được chép vào gốc một lần, lúc thư mục đổi sang htree ([namei.c dòng 2304-2306](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L2304-L2306)). Image của lab dùng `half_md4`, biến thể có dấu. Bit thấp của hash luôn bị xoá ([hash.c dòng 286-288](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/hash.c#L286-L288)).
2. Tìm nhị phân trong mảng, lấy cặp cuối cùng có hash nhỏ hơn hay bằng hash của tên ([namei.c dòng 908-921](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L908-L921)).
3. Đọc block lá mà cặp đó chỉ tới, rồi tìm tuần tự trong block đó như mục 5.2.

Vì hash của tên luôn chẵn, bit thấp của hash trong cặp được dùng làm cờ. Khi tách một lá mà ranh giới rơi giữa hai tên cùng hash, cặp mới ghi hash đó cộng 1 ([namei.c dòng 2046-2047](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L2046-L2047), [dòng 2077](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L2077)). Lúc tìm, nếu cặp kế tiếp mang đúng hash của tên với bit thấp bật, kernel đọc tiếp cả block sau ([namei.c dòng 1043-1046](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L1043-L1046)).

Chương trình C++ dưới đây chạy ba bước đó trên `fs.img` của mục 5.2 mà không qua kernel. Nó đọc seed và cờ từ superblock, đọc gốc của `/big`, tính hash `half_md4` theo code của [hash.c](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/hash.c#L33-L292), tìm nhị phân như `dx_probe`, rồi đọc block lá. Cuối cùng nó tính lại checksum ở đuôi gốc. Các lệnh sau đối chiếu kết quả với `debugfs`.

<details>
<summary>Code</summary>

```cpp
// Htree lookup on an ext4 image without the kernel: read the hash seed and
// flags from the superblock, parse the dx_root block of a directory, hash
// the name with a port of half_md4 from linux v6.8 fs/ext4/hash.c, pick the
// leaf with the binary search of dx_probe, find the name in that leaf, and
// recompute the dx_tail checksum of the root.
// fs.img comes from create.sh. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra htree.cpp -o htree && ./htree fs.img big f03141
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

using Bytes = std::vector<uint8_t>;

uint32_t le16(const uint8_t* p) { return p[0] | p[1] << 8; }
uint32_t le32(const uint8_t* p) { return le16(p) | le16(p + 2) << 16; }

void fail(const std::string& msg) { throw std::runtime_error(msg); }

// ---- image, superblock, inodes, extents (as in walk.cpp) ----

struct Fs {
    std::ifstream img;
    uint64_t block_size = 0;
    uint32_t inodes_per_group = 0;
    uint32_t inode_size = 0;
    uint32_t desc_size = 32;
    Bytes sb;  // the 1024-byte superblock

    Bytes read(uint64_t offset, size_t len) {
        Bytes buf(len);
        img.seekg(offset);
        if (!img.read(reinterpret_cast<char*>(buf.data()), len)) fail("short read");
        return buf;
    }
    Bytes block(uint64_t n) { return read(n * block_size, block_size); }
};

void open_fs(Fs& fs, const char* path) {
    fs.img.open(path, std::ios::binary);
    if (!fs.img) fail("cannot open image");
    fs.sb = fs.read(1024, 1024);
    if (le16(&fs.sb[56]) != 0xEF53) fail("not an ext2/3/4 superblock");
    fs.block_size = 1024u << le32(&fs.sb[24]);
    fs.inodes_per_group = le32(&fs.sb[40]);
    fs.inode_size = le16(&fs.sb[88]);
    if (le32(&fs.sb[96]) & 0x80) fs.desc_size = le16(&fs.sb[254]);
}

struct Inode {
    uint32_t number = 0;
    uint64_t size = 0;
    uint32_t flags = 0;       // i_flags, offset 0x20
    uint32_t generation = 0;  // i_generation, offset 0x64
    Bytes i_block;
};

Inode read_inode(Fs& fs, uint32_t n) {
    uint32_t group = (n - 1) / fs.inodes_per_group;
    uint32_t index = (n - 1) % fs.inodes_per_group;
    uint64_t gdt = (fs.block_size == 1024 ? 2 : 1) * fs.block_size;
    Bytes gd = fs.read(gdt + uint64_t(group) * fs.desc_size, fs.desc_size);
    uint64_t table = le32(&gd[8]);
    if (fs.desc_size >= 64) table |= uint64_t(le32(&gd[0x28])) << 32;
    Bytes raw = fs.read(table * fs.block_size + uint64_t(index) * fs.inode_size, fs.inode_size);
    Inode ino;
    ino.number = n;
    ino.size = le32(&raw[4]) | uint64_t(le32(&raw[108])) << 32;
    ino.flags = le32(&raw[0x20]);
    ino.generation = le32(&raw[0x64]);
    ino.i_block.assign(raw.begin() + 40, raw.begin() + 100);
    return ino;
}

std::vector<uint64_t> data_blocks(const Inode& ino) {
    const uint8_t* h = ino.i_block.data();
    if (le16(h) != 0xF30A) fail("no extent header in i_block");
    if (le16(h + 6) != 0) fail("extent tree depth > 0: not handled here");
    std::vector<uint64_t> blocks;
    for (uint32_t i = 0; i < le16(h + 2); i++) {
        const uint8_t* e = h + 12 + 12 * i;
        uint32_t len = le16(e + 4);
        uint64_t start = uint64_t(le16(e + 6)) << 32 | le32(e + 8);
        if (len > 32768 || le32(e) != blocks.size()) fail("unexpected extent");
        for (uint32_t k = 0; k < len; k++) blocks.push_back(start + k);
    }
    return blocks;
}

// Linear scan of one directory block: offset of the live entry `name`, or -1.
int find_in_block(const Bytes& b, const std::string& name, int* live) {
    int found = -1;
    *live = 0;
    for (size_t off = 0; off < b.size();) {
        uint32_t inode = le32(&b[off]), rec_len = le16(&b[off + 4]);
        if (rec_len < 12 || off + rec_len > b.size()) fail("bad rec_len");
        if (inode != 0) {
            (*live)++;
            if (b[off + 6] == name.size() && memcmp(&b[off + 8], name.data(), name.size()) == 0)
                found = off;
        }
        off += rec_len;
    }
    return found;
}

// ---- half_md4 directory hash, ported from linux v6.8 fs/ext4/hash.c ----

uint32_t rol32(uint32_t x, int s) { return x << s | x >> (32 - s); }
uint32_t F(uint32_t x, uint32_t y, uint32_t z) { return z ^ (x & (y ^ z)); }
uint32_t G(uint32_t x, uint32_t y, uint32_t z) { return (x & y) + ((x ^ y) & z); }
uint32_t H(uint32_t x, uint32_t y, uint32_t z) { return x ^ y ^ z; }

// hash.c lines 33-100: F, G, H, ROUND, K1-K3 and half_md4_transform.
void half_md4_transform(uint32_t buf[4], const uint32_t in[8]) {
    const uint32_t K1 = 0, K2 = 013240474631u, K3 = 015666365641u;
    uint32_t a = buf[0], b = buf[1], c = buf[2], d = buf[3];
    auto round = [](auto f, uint32_t& w, uint32_t x, uint32_t y, uint32_t z, uint32_t v, int s) {
        w = rol32(w + f(x, y, z) + v, s);
    };
    round(F, a, b, c, d, in[0] + K1, 3);  round(F, d, a, b, c, in[1] + K1, 7);
    round(F, c, d, a, b, in[2] + K1, 11); round(F, b, c, d, a, in[3] + K1, 19);
    round(F, a, b, c, d, in[4] + K1, 3);  round(F, d, a, b, c, in[5] + K1, 7);
    round(F, c, d, a, b, in[6] + K1, 11); round(F, b, c, d, a, in[7] + K1, 19);
    round(G, a, b, c, d, in[1] + K2, 3);  round(G, d, a, b, c, in[3] + K2, 5);
    round(G, c, d, a, b, in[5] + K2, 9);  round(G, b, c, d, a, in[7] + K2, 13);
    round(G, a, b, c, d, in[0] + K2, 3);  round(G, d, a, b, c, in[2] + K2, 5);
    round(G, c, d, a, b, in[4] + K2, 9);  round(G, b, c, d, a, in[6] + K2, 13);
    round(H, a, b, c, d, in[3] + K3, 3);  round(H, d, a, b, c, in[7] + K3, 9);
    round(H, c, d, a, b, in[2] + K3, 11); round(H, b, c, d, a, in[6] + K3, 15);
    round(H, a, b, c, d, in[1] + K3, 3);  round(H, d, a, b, c, in[5] + K3, 9);
    round(H, c, d, a, b, in[0] + K3, 11); round(H, b, c, d, a, in[4] + K3, 15);
    buf[0] += a; buf[1] += b; buf[2] += c; buf[3] += d;
}

// hash.c lines 135-185: str2hashbuf_signed and str2hashbuf_unsigned. They
// differ only in whether a name byte >= 0x80 is read as negative.
void str2hashbuf(const char* msg, int len, uint32_t* buf, int num, bool is_signed) {
    uint32_t pad = uint32_t(len) | uint32_t(len) << 8;
    pad |= pad << 16;
    uint32_t val = pad;
    if (len > num * 4) len = num * 4;
    for (int i = 0; i < len; i++) {
        int c = is_signed ? int(static_cast<signed char>(msg[i])) : int(static_cast<unsigned char>(msg[i]));
        val = uint32_t(c) + (val << 8);
        if (i % 4 == 3) {
            *buf++ = val;
            val = pad;
            num--;
        }
    }
    if (--num >= 0) *buf++ = val;
    while (--num >= 0) *buf++ = pad;
}

// hash.c lines 200-292 (__ext4fs_dirhash), half_md4 cases (234-247) only,
// with the low-bit clearing and EOF check at lines 286-288.
void dirhash(int version, const std::string& name, const uint32_t seed[4],
             uint32_t* hash, uint32_t* minor) {
    if (version != 1 && version != 4) fail("hash version not ported");
    uint32_t buf[4] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476};
    if (seed[0] | seed[1] | seed[2] | seed[3]) memcpy(buf, seed, sizeof(buf));
    const char* p = name.data();
    for (int len = name.size(); len > 0; len -= 32, p += 32) {
        uint32_t in[8];
        str2hashbuf(p, len, in, 8, version == 1);
        half_md4_transform(buf, in);
    }
    *minor = buf[2];
    *hash = buf[1] & ~1u;
    if (*hash == (0x7fffffffu << 1)) *hash = (0x7fffffffu - 1) << 1;
}

// ---- crc32c as ext4_chksum uses it (ext4.h lines 2463-2479): the caller
// passes the start value and nothing is inverted before or after ----

uint32_t crc32c(uint32_t crc, const uint8_t* p, size_t len) {
    while (len--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0x82F63B78u & (0u - (crc & 1)));
    }
    return crc;
}

uint32_t crc32c_le32(uint32_t crc, uint32_t v) {
    uint8_t b[4] = {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)};
    return crc32c(crc, b, 4);
}

// ---- the lookup, step by step ----

struct HashParams {
    uint32_t seed[4];
    int hash_unsigned;  // 3 if the superblock says unsigned, else 0
};

HashParams read_hash_params(const Fs& fs) {
    HashParams hp;
    for (int i = 0; i < 4; i++) hp.seed[i] = le32(&fs.sb[0xEC + 4 * i]);
    uint32_t s_flags = le32(&fs.sb[0x160]);
    hp.hash_unsigned = (s_flags & 0x2) ? 3 : 0;
    printf("== superblock\n");
    printf("0x0ec s_hash_seed         %08x %08x %08x %08x (le32 words)\n",
           hp.seed[0], hp.seed[1], hp.seed[2], hp.seed[3]);
    printf("0x0fc s_def_hash_version  %u\n", fs.sb[0xFC]);
    printf("0x160 s_flags             0x%08x (signed %u, unsigned %u) -> s_hash_unsigned %d\n",
           s_flags, s_flags & 1, (s_flags >> 1) & 1, hp.hash_unsigned);
    return hp;
}

struct Root {
    Bytes b;
    uint32_t version, levels, limit, count;
    uint32_t hash(int i) const { return le32(&b[0x20 + 8 * i]); }  // pair i, i >= 1
    uint32_t block(int i) const { return le32(&b[0x24 + 8 * i]) & 0x0fffffff; }
};

Root read_root(Fs& fs, uint64_t pblk) {
    Root r;
    r.b = fs.block(pblk);
    r.version = r.b[0x1C];
    r.levels = r.b[0x1E];
    r.limit = le16(&r.b[0x20]);
    r.count = le16(&r.b[0x22]);
    const uint8_t* b = r.b.data();
    printf("== dx_root\n");
    printf("0x00 .   inode %u rec_len %u    0x0c ..  inode %u rec_len %u\n",
           le32(b), le16(b + 4), le32(b + 12), le16(b + 16));
    printf("0x18 reserved_zero %u  0x1c hash_version %u  0x1d info_length %u\n",
           le32(b + 0x18), r.version, b[0x1D]);
    printf("0x1e indirect_levels %u  0x1f unused_flags %u  0x20 limit %u  0x22 count %u\n",
           r.levels, b[0x1F], r.limit, r.count);
    if (r.levels != 0) fail("indirect levels > 0: not handled here");
    uint32_t odd = 0;
    for (uint32_t i = 1; i < r.count; i++) odd += r.hash(i) & 1;
    printf("0x24 block for hash 0: %u; pairs with low bit set: %u of %u\n",
           r.block(0), odd, r.count - 1);
    return r;
}

// dx_probe, namei.c lines 908-921: the last pair whose hash <= the name's hash.
int probe(const Root& r, uint32_t hash) {
    printf("== dx_probe binary search over entries 1..%u\n", r.count - 1);
    printf("%3s %3s %3s %10s\n", "p", "q", "m", "hash(m)");
    int p = 1, q = r.count - 1;
    while (p <= q) {
        int m = p + (q - p) / 2;
        bool greater = r.hash(m) > hash;
        printf("%3d %3d %3d 0x%08x %s hash\n", p, q, m, r.hash(m), greater ? ">" : "<=");
        if (greater) q = m - 1;
        else p = m + 1;
    }
    int at = p - 1;
    for (int i = at - 1; i <= at + 2; i++)
        if (i >= 1 && i < int(r.count))
            printf("pair #%-2d 0x%08x block %2u%s\n", i, r.hash(i), r.block(i),
                   i == at ? "  <- at = p - 1" : "");
    return at;
}

// Search the chosen leaf; check that every name in it hashes into the pair's range.
void search_leaf(Fs& fs, const Root& r, const std::vector<uint64_t>& blocks, int at,
                 const std::string& name, uint32_t hash, int version, const uint32_t seed[4]) {
    uint32_t lblk = r.block(at);
    Bytes leaf = fs.block(blocks[lblk]);
    int live = 0, off = find_in_block(leaf, name, &live);
    printf("== leaf: logical block %u -> physical %llu, %d live entries\n", lblk,
           (unsigned long long)blocks[lblk], live);
    bool has_next = at + 1 < int(r.count);
    if (off >= 0)
        printf("%s at offset %d: inode %u rec_len %u name_len %u type %u\n", name.c_str(), off,
               le32(&leaf[off]), le16(&leaf[off + 4]), leaf[off + 6], leaf[off + 7]);
    else if (has_next && (r.hash(at + 1) & ~1u) == hash)
        printf("%s not in this leaf; next pair hash & ~1 == hash: read the next leaf\n", name.c_str());
    else
        printf("%s not in this leaf; next pair hash & ~1 != hash: not found\n", name.c_str());
    uint32_t lo = at == 0 ? 0 : r.hash(at), inside = 0;
    uint64_t hi = has_next ? r.hash(at + 1) : 0x100000000ull;
    for (size_t o = 0; o < leaf.size(); o += le16(&leaf[o + 4])) {
        if (le32(&leaf[o]) == 0) continue;
        uint32_t h, minor;
        dirhash(version, std::string(reinterpret_cast<char*>(&leaf[o + 8]), leaf[o + 6]), seed, &h, &minor);
        inside += h >= lo && h < hi;
    }
    printf("names in the leaf with 0x%08x <= hash < 0x%08llx: %u of %d\n", lo,
           (unsigned long long)hi, inside, live);
}

// ext4_dx_csum, namei.c lines 471-487, seeded as in super.c 4649 and inode.c 4737-4740.
void check_tail(const Fs& fs, const Root& r, const Inode& dir) {
    uint32_t tail = 32 + r.limit * 8;  // count_offset 32 for a root (namei.c 462, 511)
    uint32_t size = 32 + r.count * 8;
    uint32_t s_csum_seed = crc32c(~0u, &fs.sb[0x68], 16);
    uint32_t i_csum_seed = crc32c_le32(crc32c_le32(s_csum_seed, dir.number), dir.generation);
    uint32_t csum = crc32c(i_csum_seed, r.b.data(), size);
    csum = crc32c(csum, &r.b[tail], 4);
    csum = crc32c_le32(csum, 0);
    uint32_t stored = le32(&r.b[tail + 4]);
    printf("== dx_tail (root: count_offset 32)\n");
    printf("tail at 0x%03x = 32 + limit*8; dt_reserved 0x%08x; i_generation %u\n", tail,
           le32(&r.b[tail]), dir.generation);
    printf("crc32c over bytes 0..%u, dt_reserved, 4 zero bytes\n", size - 1);
    printf("stored 0x%08x  computed 0x%08x  %s\n", stored, csum, stored == csum ? "match" : "MISMATCH");
}

int main(int argc, char** argv) {
    if (argc != 4) {
        fprintf(stderr, "usage: %s IMAGE TOPDIR NAME\n", argv[0]);
        return 2;
    }
    try {
        Fs fs;
        open_fs(fs, argv[1]);
        const std::string dirname = argv[2], name = argv[3];
        HashParams hp = read_hash_params(fs);

        int live = 0;
        Bytes rootdir = fs.block(data_blocks(read_inode(fs, 2))[0]);
        int off = find_in_block(rootdir, dirname, &live);
        if (off < 0) fail("directory not found in /");
        Inode dir = read_inode(fs, le32(&rootdir[off]));
        std::vector<uint64_t> blocks = data_blocks(dir);
        printf("== /%s: inode %u, i_flags 0x%x (INDEX_FL %s), %zu blocks, block 0 at %llu\n",
               dirname.c_str(), dir.number, dir.flags, (dir.flags & 0x1000) ? "set" : "clear",
               blocks.size(), (unsigned long long)blocks[0]);
        if (!(dir.flags & 0x1000)) fail("not an htree directory");
        Root root = read_root(fs, blocks[0]);

        // dx_probe, namei.c lines 850-853: the version comes from dx_root.
        int version = root.version <= 2 ? root.version + hp.hash_unsigned : root.version;
        printf("== hash of %s\n", name.c_str());
        printf("version = hash_version %u + s_hash_unsigned %d = %d\n", root.version,
               hp.hash_unsigned, version);
        uint32_t in[8], hash, minor, h1, h4;
        str2hashbuf(name.data(), name.size(), in, 8, version == 1);
        printf("in[0..7]:");
        for (uint32_t w : in) printf(" %08x", w);
        printf("\n");
        dirhash(version, name, hp.seed, &hash, &minor);
        printf("hash 0x%08x  minor 0x%08x\n", hash, minor);
        std::string stem = name.substr(0, name.size() - 1);
        for (const std::string& n : {name, stem + "\xe9"}) {
            dirhash(1, n, hp.seed, &h1, &minor);
            dirhash(4, n, hp.seed, &h4, &minor);
            printf("%s: signed (1) 0x%08x, unsigned (4) 0x%08x\n",
                   n == name ? name.c_str() : (stem + "\\xe9").c_str(), h1, h4);
        }

        int at = probe(root, hash);
        search_leaf(fs, root, blocks, at, name, hash, version, hp.seed);
        check_tail(fs, root, dir);
    } catch (const std::exception& e) {
        fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra htree.cpp -o htree && ./htree fs.img big f03141
# -> == superblock
# -> 0x0ec s_hash_seed         2e9a1f3c 8f4e6d5b 2d1c0b9a 6b5a4f3e (le32 words)
# -> 0x0fc s_def_hash_version  1
# -> 0x160 s_flags             0x00000001 (signed 1, unsigned 0) -> s_hash_unsigned 0
# -> == /big: inode 32769, i_flags 0x81000 (INDEX_FL set), 32 blocks, block 0 at 4140
# -> == dx_root
# -> 0x00 .   inode 32769 rec_len 12    0x0c ..  inode 2 rec_len 4084
# -> 0x18 reserved_zero 0  0x1c hash_version 1  0x1d info_length 8
# -> 0x1e indirect_levels 0  0x1f unused_flags 0  0x20 limit 507  0x22 count 31
# -> 0x24 block for hash 0: 1; pairs with low bit set: 0 of 30
# -> == hash of f03141
# -> version = hash_version 1 + s_hash_unsigned 0 = 1
# -> in[0..7]: 66303331 06063431 06060606 06060606 06060606 06060606 06060606 06060606
# -> hash 0xd2628fee  minor 0xc63a9805
# -> f03141: signed (1) 0xd2628fee, unsigned (4) 0xd2628fee
# -> f0314\xe9: signed (1) 0x6c5ecea6, unsigned (4) 0xa9a334b4
# -> == dx_probe binary search over entries 1..30
# ->   p   q   m    hash(m)
# ->   1  30  15 0x7b931d24 <= hash
# ->  16  30  23 0xc0699d26 <= hash
# ->  24  30  27 0xdfc5a374 > hash
# ->  24  26  25 0xd17f870e <= hash
# ->  26  26  26 0xd8aa6a60 > hash
# -> pair #24 0xc8ff81ae block 23
# -> pair #25 0xd17f870e block 15  <- at = p - 1
# -> pair #26 0xd8aa6a60 block 29
# -> pair #27 0xdfc5a374 block  6
# -> == leaf: logical block 15 -> physical 4155, 139 live entries
# -> f03141 at offset 1456: inode 3155 rec_len 16 name_len 6 type 1
# -> names in the leaf with 0xd17f870e <= hash < 0xd8aa6a60: 139 of 139
# -> == dx_tail (root: count_offset 32)
# -> tail at 0xff8 = 32 + limit*8; dt_reserved 0xde00000c; i_generation 2060598240
# -> crc32c over bytes 0..279, dt_reserved, 4 zero bytes
# -> stored 0x166bc908  computed 0x166bc908  match
./htree fs.img big nope | grep -E '^hash |^== leaf|not in this leaf'
# -> hash 0xa3b1c39a  minor 0xcbadd7e8
# -> == leaf: logical block 7 -> physical 4147, 157 live entries
# -> nope not in this leaf; next pair hash & ~1 != hash: not found
seed=$(dumpe2fs -h fs.img 2>/dev/null | awk '/^Directory Hash Seed:/ {print $4}')
debugfs -R "dx_hash -h half_md4 -s $seed f03141" fs.img 2>/dev/null
# -> Hash of f03141 is 0xd2628fee (minor 0xc63a9805)
for v in half_md4 HASHALG_4; do debugfs -R "dx_hash -h $v -s $seed $(printf 'f0314\351')" fs.img 2>/dev/null | cut -d" " -f5-; done
# -> 0x6c5ecea6 (minor 0xf97914ed)
# -> 0xa9a334b4 (minor 0x7577797a)
debugfs -R 'htree /big' fs.img 2>/dev/null | grep '^Checksum'
# -> Checksum: 0x166bc908
debugfs -R 'dirsearch /big f03141' fs.img 2>/dev/null | grep '^Entry'
# -> Entry found at logical block 15, phys 4155, offset 1456
```

</details>

- **Gốc có 31 cặp, tối đa 507.** Mỗi cặp 8 byte. Block 4096 byte trừ đi `.` và `..` (12 byte mỗi entry), phần thông tin 8 byte và 8 byte đuôi checksum. Còn lại 4056 byte, tức 507 cặp ([namei.c dòng 608-617](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L608-L617)). 31 cặp trỏ tới 31 block lá, cộng block gốc là đủ 32 block của `/big`. `indirect_levels` 0 nghĩa là gốc trỏ thẳng tới block lá. Kernel từ chối cây có `indirect_levels` từ 2 trở lên, hay từ 3 khi có tính năng `largedir` ([namei.c dòng 872-883](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L872-L883), [ext4.h dòng 2569-2576](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4.h#L2569-L2576)). Giữa gốc và lá vì vậy có tối đa 1 tầng index, hay 2 với `largedir`. Tài liệu ext4 ghi giới hạn lỏng hơn code một tầng ([directory.rst dòng 300-304](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/directory.rst?plain=1#L300-L304)).
- **40 byte đầu của gốc.** Entry `.` có inode 32769 và `rec_len` 12. Entry `..` có inode 2 và `rec_len` 4084. Phần thông tin 8 byte ở `0x18` gồm 4 byte 0, `hash_version` 1 (half_md4), `info_length` 8, `indirect_levels` 0 và một byte cờ ([directory.rst dòng 292-308](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/directory.rst?plain=1#L292-L308)). Tiếp theo là `limit` 507, `count` 31, và block 1 ứng với hash 0 ([directory.rst dòng 309-322](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/directory.rst?plain=1#L309-L322)). Cặp đầu không lưu hash, chỗ đó chứa `limit` và `count`.
- **Hash tính lại khớp với `debugfs`.** Chương trình đổi tên thành 8 word 32 bit, chạy `half_md4` với seed, rồi xoá bit thấp. Kết quả `0xd2628fee` đúng bằng giá trị `dx_hash` của `debugfs`. Hai biến thể chỉ khác nhau khi tên có byte từ `0x80` trở lên: `f03141` ra cùng hash ở cả hai, còn `f0314\xe9` thì không. `debugfs` chọn biến thể theo tên thuật toán: `half_md4` là bản có dấu, `HASHALG_4` là bản không dấu.
- **Hash chọn đúng một block lá.** Tìm nhị phân dừng ở cặp #25 (`0xd17f870e`), vì cặp #26 (`0xd8aa6a60`) đã lớn hơn hash của tên. Cặp #25 trỏ tới block 15 của thư mục. Cả 139 tên trong block đó có hash nằm giữa hai cặp, và `f03141` ở offset 1456, đúng như `debugfs dirsearch` báo. Tìm theo htree đọc 2 block là gốc và lá, còn tìm tuần tự đọc 16 trong 32 block. Tên không có, như `nope`, cũng chỉ tốn 2 block: lá không có tên đó, và cặp kế tiếp không mang hash của nó.
- **Checksum ở đuôi gốc.** 8 byte cuối của gốc là `dx_tail`: 4 byte `dt_reserved` rồi 4 byte checksum ([namei.c dòng 288-291](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L288-L291)). crc32c bắt đầu từ seed của inode, tức seed của filesystem chạy tiếp qua số inode và generation như ở mục 5.1. Nó chỉ chạy qua 32 byte đầu và các cặp đang dùng, tức 32 + 31 × 8 = 280 byte, rồi qua `dt_reserved` và 4 byte 0 thay cho checksum ([namei.c dòng 471-487](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L471-L487)). `dt_reserved` đọc ra `0xde00000c`: đó là phần còn lại của tail cũ, từ lúc block này còn là block thư mục thường.

Htree lớn lên theo hai quy tắc:

- **Thư mục một block đổi sang htree khi block đầy.** Thêm một tên mà block duy nhất hết chỗ thì kernel gọi `make_indexed_dir` ([namei.c dòng 2445-2456](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L2445-L2456)). Hàm này chép mọi entry sau `..` sang một block mới, biến block đầu thành gốc, rồi tách block mới làm hai lá ([namei.c dòng 2225-2360](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L2225-L2360)).
- **Lá đầy thì tách làm hai theo hash.** Kernel sắp các entry của lá theo hash, rồi chuyển các entry có hash lớn nhất sang một block mới, tới khi phần chuyển đi chiếm gần nửa block ([namei.c dòng 2024-2044](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L2024-L2044)). Cặp mới, gồm hash nhỏ nhất của phần chuyển đi và block mới, được chèn ngay sau cặp của lá cũ, nên mảng cặp luôn sắp theo hash ([namei.c dòng 1378-1390](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L1378-L1390)).

Script dưới đây thêm tên `fNNNNN` vào một thư mục mới, trên image cùng UUID và seed với `fs.img`. Lúc đầu nó thêm từng tên một tới khi thư mục có cờ `INDEX`, rồi thêm từng đợt 500 tên tới 5000 tên, và đọc cây bằng `debugfs htree` sau mỗi đợt.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Watch a directory become an htree and grow. On a fresh grow.img (same UUID
# and hash seed as fs.img) it adds empty files f00000, f00001, ... to /big:
# one at a time until the directory gets the INDEX flag, then in batches up
# to 5000, printing the htree shape after each batch (read by debugfs while
# the filesystem is unmounted). It mounts, so it runs as root in a container:
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/grow.sh
set -euo pipefail
export LC_ALL=C
cd /work

truncate -s 256M grow.img
mkfs.ext4 -q -F -b 4096 -U 5a1d6c3e-2b7f-4e9a-8c0d-4f3e2a1b0c9d \
    -E hash_seed=3c1f9a2e-5b6d-4e8f-9a0b-1c2d3e4f5a6b grow.img
mnt=$(mktemp -d)
dev=$(losetup --find --show grow.img)
[[ $dev =~ ^/dev/loop[0-9]+$ ]] || { echo "unexpected device $dev"; exit 1; }
trap 'umount "$mnt" 2>/dev/null || true; losetup -d "$dev"' EXIT
mount "$dev" "$mnt"
mkdir "$mnt/big"

# One line: names so far, directory size, lsattr flags (e = extents, I = indexed).
state() {
    printf '%5d %6d %s\n' "$1" "$(stat -c %s "$mnt/big")" "$(lsattr -d "$mnt/big" | cut -d' ' -f1)"
}

# Run debugfs htree and stat on the unmounted filesystem, then mount again.
htree() {
    umount "$mnt"
    debugfs -R 'htree /big' "$dev" 2>/dev/null > htree.txt
    debugfs -R 'stat /big' "$dev" 2>/dev/null | grep -o 'Flags: 0x[0-9a-f]*' > flags.txt
    mount "$dev" "$mnt"
}

# Per leaf: number of names listed under each "Reading directory block" line.
leaf_counts() {
    awk '/^Reading directory block/ {if (n) print n; n = 0; next}
         {n += gsub(/\([0-9]+\) f[0-9]+/, "")}
         END {if (n) print n}' htree.txt
}

echo "== one name at a time until INDEX_FL (lsattr I) appears"
echo "names   size lsattr"
prev=$(state 0)
n=0
while :; do
    : > "$mnt/big/$(printf 'f%05d' $n)"
    n=$((n + 1))
    cur=$(state $n)
    if [[ ${cur##* } == *I* ]]; then
        echo "$prev"
        echo "$cur"
        break
    fi
    prev=$cur
done
htree
cat flags.txt
sed -n -e 's/^[[:space:]]*//' -e '/^Indirect levels\|^Number of entries/p' -e '/^Entry/p' htree.txt |
    awk '!seen[$0]++'
echo "names per leaf: $(leaf_counts | paste -sd' ')"

echo "== batches up to 5000 names (leaf capacity 255)"
printf '%5s %6s %5s %5s %5s %6s %5s %5s\n' names blocks count leaves min avg max fill
for target in $(seq 500 500 5000); do
    while ((n < target)); do
        : > "$mnt/big/$(printf 'f%05d' $n)"
        n=$((n + 1))
    done
    htree
    count=$(awk '/^Number of entries \(count\)/ {print $5}' htree.txt)
    leaf_counts | awk -v names=$n -v blocks=$(($(stat -c %s "$mnt/big") / 4096)) -v count=$count '
        {sum += $1; if (min == "" || $1 < min) min = $1; if ($1 > max) max = $1; leaves++}
        END {printf "%5d %6d %5d %5d %5d %6.1f %5d %4.0f%%\n",
             names, blocks, count, leaves, min, sum / leaves, max, 100 * sum / leaves / 255}'
done
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/grow.sh
# -> == one name at a time until INDEX_FL (lsattr I) appears
# -> names   size lsattr
# ->   253   4096 --------------e-------
# ->   254  12288 -----------I--e-------
# -> Flags: 0x81000
# -> Indirect levels: 0
# -> Number of entries (count): 2
# -> Number of entries (limit): 507
# -> Entry #0: Hash 0x00000000, block 1
# -> Entry #1: Hash 0x84c2d874, block 2
# -> names per leaf: 128 126
# -> == batches up to 5000 names (leaf capacity 255)
# -> names blocks count leaves   min    avg   max  fill
# ->   500      3     2     2   245  250.0   255   98%
# ->  1000      6     5     5   132  200.0   253   78%
# ->  1500      9     8     8   170  187.5   222   74%
# ->  2000     11    10    10   136  200.0   253   78%
# ->  2500     17    16    16   127  156.2   196   61%
# ->  3000     17    16    16   143  187.5   238   74%
# ->  3500     19    18    18   129  194.4   243   76%
# ->  4000     24    23    23   127  173.9   251   68%
# ->  4500     29    28    28   130  160.7   250   63%
# ->  5000     32    31    31   131  161.3   252   63%
tree() { debugfs -R 'htree /big' "$1" 2>/dev/null | grep -o -E '^Entry #[0-9]+: Hash 0x[0-9a-f]+, block [0-9]+|\) f[0-9]+'; }
cmp <(tree fs.img) <(tree grow.img) && echo "/big in fs.img and grow.img: same pairs, same names in each leaf"
# -> /big in fs.img and grow.img: same pairs, same names in each leaf
```

</details>

- **Tên thứ 254 làm thư mục đổi sang htree.** Block 4096 byte trừ 12 byte tail còn 4084 byte cho entry. `.` và `..` chiếm 24 byte, mỗi tên 6 ký tự chiếm 16 byte, nên 253 tên chiếm 4072 byte và không còn chỗ cho tên thứ 254. Thư mục nhảy lên 3 block: gốc và hai lá với 128 và 126 tên. Cờ `I` của `lsattr` là cờ `INDEX` (`0x1000` trong Flags).
- **Lá chỉ đầy khoảng hai phần ba.** Một lá chứa tối đa (4096 − 12) / 16 = 255 tên. Sau mỗi lần tách, hai lá mỗi lá còn chừng một nửa, rồi đầy dần tới lần tách sau. Vì vậy cột `fill` dao động từ 61% tới 98%, và ở 5000 tên là 63%. Xếp đầy thì 5002 entry chỉ cần 20 lá, nhưng cây có 31 lá.
- **Cây ở 5000 tên giống hệt `/big`.** Lệnh cuối so cây của hai image: cùng 31 cặp, cùng tên trong từng lá. Hai image cùng seed và tên được thêm cùng thứ tự, nên cùng các lần tách.

## 6. Cấp phát block

Cấp một block là bật một bit trong bitmap (mục 4.3). Câu hỏi khó hơn là chọn block nào, và chọn lúc nào. Chọn kém thì file bị chia thành nhiều mảnh rời nhau (fragmentation), và đọc tuần tự phải nhảy nhiều chỗ. ext4 dùng ba cách: cấp nhiều block một lần (multi-block allocation), cấp trễ (delayed allocation), và đặt dữ liệu gần inode của nó ([allocators.rst dòng 17-39](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/allocators.rst?plain=1#L17-L39)).

### 6.1. Bitmap và bộ đếm

Mỗi lần cấp hay trả block, kernel sửa ba chỗ: bit trong block bitmap, bộ đếm của group trong GDT, và bộ đếm của cả filesystem. Lab ở mục 2 thấy cả ba. Bộ đếm của cả filesystem thật ra nằm trong RAM. Kernel chỉ chép nó vào superblock khi ghi superblock ra đĩa, như lúc umount ([super.c dòng 6121-6128](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L6121-L6128)). Bản superblock trong journal vì vậy có thể mang bộ đếm cũ. Bitmap mới là nguồn đúng: `e2fsck` đếm lại từ bitmap, và sửa bộ đếm sai (mục 8.2).

### 6.2. Cấp phát trễ

`write()` không ghi thẳng xuống đĩa. Kernel chép dữ liệu vào page cache trong RAM, rồi ghi xuống đĩa sau: khi có `fsync` hay `sync`, hay khi kernel tự ghi dần các page đã sửa (writeback). Với `delalloc`, mặc định của ext4, `write()` chỉ chép dữ liệu vào page cache và giữ chỗ (reservation). Block thật được chọn ngay trước khi dữ liệu được ghi xuống đĩa ([ext4.rst dòng 289-291](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/ext4.rst?plain=1#L289-L291)). Lúc đó kernel thấy cả dải dữ liệu cần ghi, nên cấp được một dải block liền. Với `nodelalloc`, block được cấp ngay khi `write()` chép dữ liệu vào page cache ([ext4.rst dòng 294-297](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/ext4.rst?plain=1#L294-L297)).

Dù chọn block lúc nào, bộ cấp phát của ext4 (mballoc) cũng theo ba quy tắc, tính theo block 4 KiB:

- **Ai giữ trước.** Yêu cầu của một file không quá 16 block (`mb_stream_req`) lấy từ vùng giữ trước (preallocation) chung của CPU đang chạy, gọi là locality group. Mỗi vùng như vậy dài 512 block (`mb_group_prealloc`). File lớn hơn và đang mở để ghi thì được giữ trước một vùng riêng cho inode. File đã đóng, với yêu cầu phủ tới cuối file, thì không được giữ trước gì ([mballoc.c dòng 5724-5774](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/mballoc.c#L5724-L5774)). Vùng riêng của inode bị bỏ khi file đóng ([file.c dòng 173-178](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/file.c#L173-L178)).
- **Cửa sổ dài bao nhiêu.** Với vùng riêng, kernel lấy vị trí cuối của yêu cầu và làm tròn lên mốc gần nhất trong dãy 16 KiB, 32 KiB, 64 KiB, ..., 1 MiB. Cửa sổ bắt đầu từ đầu file ([mballoc.c dòng 4444-4490](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/mballoc.c#L4444-L4490)). Phần đầu cửa sổ đã có block thì bị cắt đi ([dòng 4508-4511](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/mballoc.c#L4508-L4511)). Ví dụ yêu cầu kết thúc ở block 17, tức 68 KiB: làm tròn lên 128 KiB là 32 block, trừ 16 block đã có, còn cửa sổ 16 block.
- **Tìm ở đâu.** Trước hết kernel thử block ngay sau extent liền trước của file (block đích). Không được thì nó quét group. Cửa sổ dài một luỹ thừa của 2 thì kernel lấy khúc trống đầu tiên có ít nhất cỡ đó và căn theo cỡ đó, như buddy allocator ([mballoc.c dòng 2818-2848](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/mballoc.c#L2818-L2848)). File thường bắt đầu quét từ group 1 (mục 6.3).

Lab dưới đây ghi 1 MiB vào một file mới, rồi đọc trạng thái trước và sau `sync`. Trạng thái lấy từ ba chỗ. Bản đồ extent đọc qua FIEMAP (`filefrag -v`). Số block đang giữ chỗ đọc từ `/sys/fs/ext4/<thiết bị>/delayed_allocation_blocks`. Cuối cùng là các bộ đếm block trống. Phần 0 in các tham số của mballoc và các khúc trống của group 1. Dòng `req` liệt kê từng yêu cầu cấp phát của một file, đọc từ tracepoint của mballoc, mỗi yêu cầu một ký hiệu:

<div align="center">

| Ký hiệu | Nghĩa |
|:---|:---|
| `p` | Lấy từ vùng giữ trước đã có, không phải tìm |
| `Ng` | Tìm cửa sổ N block, lấy được ngay ở block đích |
| `Nb` | Tìm cửa sổ N block bằng buddy |
| `T*K` | Ký hiệu `T` lặp K lần liền nhau |

</div>

Dòng `lg PAs` liệt kê các vùng giữ trước của locality group, dạng `cpu:block+độ dài`. Phần 2 ghi xen kẽ hai file, giải thích ở mục 6.4. Phần 3 ghi tới khi hết chỗ. Mỗi trường hợp chạy trên một image 1 GiB mới.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Block allocation in ext4, read from the kernel's own counters and from
# the mballoc trace events:
#  1. delayed allocation: right after write() the file has a reservation but
#     no block; the blocks are chosen at writeback. nodelalloc allocates them
#     inside write().
#  2. two files A and B appended in turns, 16 chunks each, with and without
#     fsync after every chunk: how many extents each file ends up with.
#  3. a buffered write() that fails with ENOSPC because the delayed
#     allocation reservation fails.
# A "req" line lists the allocation requests of one file in order, one token
# each, from the ext4_mballoc_alloc and ext4_mballoc_prealloc events:
#   p     served from an existing preallocation, no search
#   Ng    search for a window of N blocks, found at the goal block
#   Nb    search for N blocks, found as the first free buddy chunk of
#         order >= log2(N) (criterion CR_POWER2_ALIGNED)
#   Ns    search for N blocks with another criterion
#   T*K   the same token T, K times in a row
# "lg PAs" lists the locality group preallocations created, as cpu:block+len;
# cpu is where the request started (ext4_request_blocks event), whose
# per-CPU locality group gets the preallocation.
# Every case starts on a fresh 1 GiB image alloc.img in the current
# directory. Mounting and tracing need root, so it runs in a throwaway
# container:
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/alloc.sh
set -euo pipefail
export LC_ALL=C
cd /work

mnt=/mnt
dev=""
tracefs=/sys/kernel/tracing
inst=$tracefs/instances/lab-f-alloc
detach() {
    if [[ -n $dev ]]; then
        umount "$mnt" || true
        losetup -d "$dev"
        dev=""
    fi
}
cleanup() {
    detach
    rmdir "$inst" 2>/dev/null || true
}
trap cleanup EXIT

# A private trace instance, so that other tracing users are not disturbed
mountpoint -q "$tracefs" || mount -t tracefs nodev "$tracefs"
rmdir "$inst" 2>/dev/null || true
mkdir "$inst"

# Record the mballoc events of the current loop device only, from now on
trace_start() {
    local devt e
    devt=$(((0x$(stat -c %t "$dev") << 20) | 0x$(stat -c %T "$dev")))
    for e in ext4_request_blocks ext4_mballoc_alloc ext4_mballoc_prealloc; do
        echo "dev == $devt" >"$inst/events/ext4/$e/filter"
        echo 1 >"$inst/events/ext4/$e/enable"
    done
    : >"$inst/trace"
}

# fresh_fs MOUNT_OPTIONS: new image, attach it to a loop device, mount it
fresh_fs() {
    detach
    rm -f alloc.img
    truncate -s 1G alloc.img
    mkfs.ext4 -q -F -b 4096 alloc.img
    dev=$(losetup --find --show alloc.img)
    [[ $dev =~ ^/dev/loop[0-9]+$ ]] || { echo "unexpected device $dev"; exit 1; }
    mount -o "$1" "$dev" "$mnt"
    trace_start
}

# Blocks written but not allocated yet, in the whole filesystem
delalloc_blocks() {
    cat "/sys/fs/ext4/${dev#/dev/}/delayed_allocation_blocks"
}

# Free blocks of group 1 in its group descriptor, read from the device.
group1_free() {
    dumpe2fs "$dev" 2>/dev/null |
        awk '/^Group 1:/ {g = 1} g && /free blocks,/ {print $1; exit}'
}

# row LABEL FILE: the counters, then the extent lines of filefrag -v
row() {
    local stat_b
    stat_b=$(stat -c %b "$2" 2>/dev/null || echo -)
    printf '%-14s %8s %8s %12s %12s\n' "$1" "$(delalloc_blocks)" "$stat_b" \
        "$(stat -f -c %f "$mnt")" "$(group1_free)"
    if [[ -e $2 ]]; then
        filefrag -v "$2" | grep -E '^ +[0-9]+:' | sed 's/ *$//'
    fi
}

# start+length of every extent of FILE, 8 per line
ranges() {
    filefrag -v "$1" | awk '/^ +[0-9]+:/ {
        if (n > 0 && n % 8 == 0) printf "\n     "
        sub(/\.\./, "", $4); sub(/:/, "", $6); printf " %s+%s", $4, $6; n++ }'
}

# Number of extents of FILE
extents() {
    filefrag "$1" | awk '{print $2}'
}

# The tokens of the allocation requests of FILE (see the header)
requests() {
    awk -v ino="$(stat -c %i "$1")" '
        function put(t) {
            if (t == last) { k++; return }
            flush(); last = t; k = 1
        }
        function flush() {
            if (k == 1) printf " %s", last
            if (k > 1) printf " %s*%d", last, k
        }
        / ext4_mballoc_(pre)?alloc: / {
            delete f
            for (i = 1; i < NF; i++) f[$i] = $(i + 1)
            if (f["inode"] != ino) next
            if (/ext4_mballoc_prealloc:/) { put("p"); next }
            if (f["flags"] !~ /HINT_DATA/) next
            split(f["goal"], goal, "[/@]")
            how = "s"
            if (f["cr"] == "CR_POWER2_ALIGNED") how = "b"
            if (f["grps"] == 0) how = "g"
            put(goal[3] how)
        }
        END { flush(); print "" }' "$inst/trace"
}

# Locality group preallocations created on this filesystem, cpu:block+len
lg_pas() {
    awk '{
        for (i = 1; i < NF; i++) {
            if ($i ~ /^\[[0-9]+\]$/) cpu = substr($i, 2, length($i) - 2)
            if ($i == "ino" || $i == "inode") ino = $(i + 1)
            if ($i == "result") split($(i + 1), r, "[/@]")
        }
    }
    / ext4_request_blocks: / { start[ino] = cpu }
    / ext4_mballoc_alloc: / && /HINT_GRP_ALLOC/ {
        if (n > 0 && n % 6 == 0) printf "\n          "
        printf " %d:%d+%d", start[ino], r[1] * 32768 + r[2], r[3]; n++ }
    END { if (n == 0) printf " none"; print "" }' "$inst/trace"
}

# interleave CHUNK SYNC CPU: on a fresh image append CHUNK to A, then to B,
# 16 times. SYNC: each = fsync after every chunk, end = one sync at the end.
# CPU: 0 = every dd pinned to CPU 0, any = no pinning.
# Sets pending = delayed_allocation_blocks just before the final sync.
interleave() {
    local conv=notrunc pin=()
    [[ $2 == each ]] && conv=notrunc,fsync
    [[ $3 == any ]] || pin=(taskset -c "$3")
    fresh_fs defaults
    for i in $(seq 16); do
        for f in A B; do
            "${pin[@]}" dd if=/dev/urandom of="$mnt/$f" bs="$1" count=1 \
                oflag=append conv="$conv" status=none
        done
    done
    pending=$(delalloc_blocks)
    sync
}

# case_row CHUNK SYNC CPU: one row of part 2 and its details
case_row() {
    interleave "$@"
    printf '%-6s %-6s %-4s %8s %10s %10s\n' "$1" "$2" "$3" "$pending" \
        "$(extents "$mnt/A")" "$(extents "$mnt/B")"
    echo "   A:$(ranges "$mnt/A")"
    echo "   B:$(ranges "$mnt/B")"
    echo "   A req:$(requests "$mnt/A")"
    echo "   B req:$(requests "$mnt/B")"
    echo "   lg PAs:$(lg_pas)"
}

fresh_fs defaults
d=/sys/fs/ext4/${dev#/dev/}
echo "== 0. mballoc settings, group 1 of a fresh image"
echo "nproc $(nproc)  mb_group_prealloc $(cat "$d/mb_group_prealloc")" \
    " mb_stream_req $(cat "$d/mb_stream_req")  mb_order2_req $(cat "$d/mb_order2_req")"
awk '$1 == "#1" { printf "group 1: free %s, first free %s, free chunks of order 0..13:", $3, $5
    for (i = 7; i <= 20; i++) printf " %s", $i; print "" }' "/proc/fs/ext4/${dev#/dev/}/mb_groups"

echo "== 1. delayed allocation (mount defaults)"
printf '%-14s %8s %8s %12s %12s\n' when delalloc stat_%b statfs_free group1_free
row "before write" "$mnt/f"
dd if=/dev/urandom of="$mnt/f" bs=1M count=1 status=none
row "after write" "$mnt/f"
sync
row "after sync" "$mnt/f"
echo "   f req:$(requests "$mnt/f")"
echo "== 1. same write, mount -o nodelalloc"
fresh_fs nodelalloc
# on one CPU, so that dd uses one per-CPU locality group
taskset -c 0 dd if=/dev/urandom of="$mnt/f" bs=1M count=1 status=none
row "after write" "$mnt/f"
echo "   f req:$(requests "$mnt/f")"
echo "   lg PAs:$(lg_pas)"

echo "== 2. A and B appended in turns, 16 chunks each"
printf '%-6s %-6s %-4s %8s %10s %10s\n' chunk fsync cpu delalloc extents_A extents_B
case_row 4K  each 0
case_row 4K  end  0
case_row 64K each 0
case_row 64K end  0
case_row 4K  each any
echo "== 2. 4K each any, 8 more runs: count, extents_A, extents_B"
pas=""
for run in $(seq 8); do
    interleave 4K each any
    echo "$(extents "$mnt/A") $(extents "$mnt/B")" >>runs.txt
    pas="$pas $(lg_pas | wc -w)"
done
sort runs.txt | uniq -c
rm -f runs.txt
echo "   lg PAs per run:$pas"

echo "== 3. ENOSPC in write(): user nobody, 1 MiB buffered write"
fresh_fs defaults
chmod 777 "$mnt"
r_blocks=$(dumpe2fs -h "$dev" 2>/dev/null | awk '/^Reserved block count:/ {print $4}')
resv=$(cat "/sys/fs/ext4/${dev#/dev/}/reserved_clusters")
# leave 100 blocks above the root reserve and the reserved clusters
fallocate -l $((($(stat -f -c %f "$mnt") - r_blocks - resv - 100) * 4096)) "$mnt/fill"
echo "r_blocks $r_blocks  reserved_clusters $resv"
printf '%-14s %8s %12s %12s %8s\n' when delalloc statfs_free statfs_avail f_size
printf '%-14s %8s %12s %12s %8s\n' "before write" "$(delalloc_blocks)" \
    "$(stat -f -c %f "$mnt")" "$(stat -f -c %a "$mnt")" -
(cd "$mnt" && setpriv --reuid=65534 --regid=65534 --clear-groups \
    dd if=/dev/zero of=f bs=1M count=1 status=none 2>&1) || true
printf '%-14s %8s %12s %12s %8s\n' "after write" "$(delalloc_blocks)" \
    "$(stat -f -c %f "$mnt")" "$(stat -f -c %a "$mnt")" "$(stat -c %s "$mnt/f")"
detach
rm -f alloc.img
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/alloc.sh
# -> == 0. mballoc settings, group 1 of a fresh image
# -> nproc 22  mb_group_prealloc 512  mb_stream_req 16  mb_order2_req 2
# -> group 1: free 32639, first free 129, free chunks of order 0..13: 1 1 1 1 1 1 1 0 1 1 1 1 1 3
# -> == 1. delayed allocation (mount defaults)
# -> when           delalloc  stat_%b  statfs_free  group1_free
# -> before write          0        -       249189        32639
# -> after write         256     2048       248933        32639
# ->    0:        0..     255:          0..         0:      0:             last,unknown_loc,delalloc,eof
# -> after sync            0     2048       248933        32383
# ->    0:        0..     255:      33024..     33279:    256:             last,eof
# ->    f req: 256b
# -> == 1. same write, mount -o nodelalloc
# -> after write           0     2048       248933        32383
# ->    0:        0..      15:      33280..     33295:     16:
# ->    1:       16..     255:      32912..     33151:    240:      33296: last,eof
# ->    f req: 512b p*15 16b p*15 32g p*31 64g p*63 128g p*127
# ->    lg PAs: 0:33280+512
# -> == 2. A and B appended in turns, 16 chunks each
# -> chunk  fsync  cpu  delalloc  extents_A  extents_B
# -> 4K     each   0           0         16         16
# ->    A: 33280+1 33282+1 33284+1 33286+1 33288+1 33290+1 33292+1 33294+1
# ->       33296+1 33298+1 33300+1 33302+1 33304+1 33306+1 33308+1 33310+1
# ->    B: 33281+1 33283+1 33285+1 33287+1 33289+1 33291+1 33293+1 33295+1
# ->       33297+1 33299+1 33301+1 33303+1 33305+1 33307+1 33309+1 33311+1
# ->    A req: 512b p*15
# ->    B req: p*16
# ->    lg PAs: 0:33280+512
# -> 4K     end    0          32          1          1
# ->    A: 33280+16
# ->    B: 33792+16
# ->    A req: 512b
# ->    B req: 512b
# ->    lg PAs: 2:33280+512 10:33792+512
# -> 64K    each   0           0          5          5
# ->    A: 33280+16 32912+16 32960+32 33024+64 33152+128
# ->    B: 33296+16 32928+16 32992+32 33088+64 33792+128
# ->    A req: 512b 16b 32b 16g 64b 48g 32g 16g 128b 112g 96g 80g 64g 48g 32g 16g
# ->    B req: p 16b 32b 16g 64b 48g 32g 16g 128b 112g 96g 80g 64g 48g 32g 16g
# ->    lg PAs: 0:33280+512
# -> 64K    end    0         512          1          1
# ->    A: 33024+256
# ->    B: 33280+256
# ->    A req: 256b
# ->    B req: 256b
# ->    lg PAs: none
# -> 4K     each   any         0         15         15
# ->    A: 33280+2 34816+1 35840+1 34817+1 33282+1 36864+1 37888+1 38401+1
# ->       38912+1 39936+1 35329+1 38913+1 40450+1 35330+1 37889+1
# ->    B: 33792+1 34304+1 35328+1 33793+1 34305+1 36352+1 37376+1 38400+1
# ->       38402+1 39424+1 35841+1 40448+2 38403+1 35331+1 38914+1
# ->    A req: 512b p 512b*2 p*2 512b*2 p 512b*2 p*5
# ->    B req: 512b*3 p*2 512b*3 p 512b p 512b p*4
# ->    lg PAs: 16:33280+512 6:33792+512 13:34304+512 8:34816+512 12:35328+512 17:35840+512
# ->            5:36352+512 9:36864+512 19:37376+512 4:37888+512 18:38400+512 14:38912+512
# ->            3:39424+512 11:39936+512 15:40448+512
# -> == 2. 4K each any, 8 more runs: count, extents_A, extents_B
# ->       1 12 14
# ->       2 14 14
# ->       1 14 16
# ->       1 15 14
# ->       1 16 11
# ->       1 16 15
# ->       1 16 16
# ->    lg PAs per run: 16 11 14 12 13 13 11 15
# -> == 3. ENOSPC in write(): user nobody, 1 MiB buffered write
# -> r_blocks 13107  reserved_clusters 4096
# -> when           delalloc  statfs_free statfs_avail   f_size
# -> before write          0        17302           99        -
# -> dd: error writing 'f': No space left on device
# -> after write          99        17203            0   405504
```

</details>

- **Ngay sau `write()`, file chưa có block.** `filefrag` in extent 0..255 với vị trí vật lý 0 và cờ `unknown_loc,delalloc`. Cờ đó nghĩa là dữ liệu đã có nhưng chưa có chỗ trên đĩa ([fiemap.rst dòng 130-134](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/fiemap.rst?plain=1#L130-L134)). `delayed_allocation_blocks` là 256, đúng 1 MiB / 4 KiB ([sysfs.c dòng 378-381](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/sysfs.c#L378-L381)). Bộ đếm của group 1 vẫn là 32639.
- **Chỗ giữ đã được tính như đã dùng.** `stat` báo 2048 đơn vị 512 byte. Lý do là ext4 cộng số block đang giữ chỗ vào `st_blocks` ([inode.c dòng 5587-5594](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L5587-L5594)). `statfs` cũng trừ chúng khỏi số block trống ([super.c dòng 6822-6825](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L6822-L6825)), nên 249189 giảm còn 248933.
- **Group 1 có một khúc trống ở mỗi cỡ.** Dòng `free chunks of order 0..13` đếm các khúc trống theo bậc (order): khúc bậc k dài 2 mũ k block, từ 1 tới 8192 block. 129 block đầu của group 1 chứa bản sao superblock và GDT (mục 4.2). Các khúc trống nhỏ nằm ngay sau chúng: khúc 16 block ở offset 144, khúc 32 block ở 160, khúc 64 block ở 192, khúc 256 block ở 256, khúc 512 block ở 512. Group 1 bắt đầu ở block 32768, nên offset 144 là block 32912.
- **`sync` mới chọn block.** Sau `sync`, file có đúng một extent 256 block bắt đầu ở block 33024. Số block giữ chỗ về 0, và group 1 giảm còn 32383, tức 32639 trừ 256. Lúc `sync` file đã đóng, nên kernel chỉ tìm đúng 256 block (`256b`). Khúc 256 block đầu tiên của group 1 ở offset 256, tức block 32768 + 256 = 33024.
- **`nodelalloc` chọn block trong `write()`.** Ngay sau `write()` file đã có block, nhưng chia làm hai extent: 16 block ở 33280 và 240 block ở 32912. `write()` xin block từng page một, nên kernel chỉ thấy file dài dần lên. 16 block đầu là yêu cầu nhỏ, lấy từ vùng giữ trước 512 block của CPU 0, đặt ở khúc 512 block ở offset 512, tức block 33280. Từ block thứ 17, file vượt 16 block nên được giữ trước vùng riêng. Cửa sổ lần lượt dài 16, 32, 64 và 128 block, ứng với các mốc 128 KiB, 256 KiB, 512 KiB và 1 MiB. Cửa sổ đầu là khúc 16 block ở 32912, ba cửa sổ sau lấy được ngay ở block đích, nên 240 block thành một extent từ 32912 tới 33151.
- **Hết chỗ thì `write()` báo lỗi ngay.** Phần 3 ghi 1 MiB bằng user `nobody`, khi filesystem chỉ còn 99 block cho user không phải root. `write()` giữ chỗ cho từng page trước khi chép dữ liệu, và giữ chỗ không được thì trả `ENOSPC` ([inode.c dòng 1455-1481](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L1455-L1481)). `dd` vì vậy báo `No space left on device` khi file mới 405504 byte, đúng 99 × 4096, và 99 block đó đang ở trạng thái giữ chỗ. Lỗi đến ngay trong `write()`, không đợi tới lúc ghi xuống đĩa. Phần chỗ dành cho root và cho kernel giải thích ở mục 6.5.

### 6.3. Chỗ đặt dữ liệu

Kernel tìm block trống bắt đầu từ một block đích (goal). Khi flex group có từ 4 group trở lên, block đích là đầu group thứ nhất của flex group chứa inode ([balloc.c dòng 972-993](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/balloc.c#L972-L993), [ext4.h dòng 2288](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4.h#L2288)). Nếu inode là file thường, block đích chuyển sang đầu group thứ hai của flex group. Comment trong code nói group đầu dành cho thư mục và file đặc biệt, để đọc thư mục và chạy fsck nhanh hơn ([balloc.c dòng 975-978](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/balloc.c#L975-L978)).

Lab dưới đây tạo `/dir1` và file 1 MiB `/dir1/file`, rồi in group của từng inode và của block dữ liệu đầu tiên. Lần thứ hai format với `-G 2`, tức mỗi flex group chỉ có 2 group.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Where ext4 puts a directory's block and a regular file's data: create
# /dir1 and a 1 MiB /dir1/file on a fresh image, then print the group of
# each inode and of each first data block. Once with the default flex_bg
# size (16), once with mkfs -G 2.
# The images goal.img are made in the current directory; mounting needs
# root, so it runs in a throwaway container:
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/goal.sh
set -euo pipefail
export LC_ALL=C
cd /work

mnt=/mnt
dev=""
detach() {
    if [[ -n $dev ]]; then
        umount "$mnt" || true
        losetup -d "$dev"
        dev=""
    fi
}
trap detach EXIT

# show PATH: inode, its group, first data block, its group
show() {
    local ino block
    ino=$(stat -c %i "$1")
    block=$(filefrag -v "$1" | awk '$1 == "0:" {sub(/\.\./, "", $4); print $4}')
    printf '%-10s %6s %7s %8s %7s\n' "${1#$mnt/}" "$ino" $(((ino - 1) / ipg)) \
        "$block" $((block / bpg))
}

for flex in default 2; do
    rm -f goal.img
    truncate -s 1G goal.img
    # A fixed hash seed: Orlov picks the flex group of a top-level
    # directory from a hash of its name, so the result repeats.
    opts=(-q -F -b 4096 -E hash_seed=3c1f9a2e-5b6d-4e8f-9a0b-1c2d3e4f5a6b)
    [[ $flex == default ]] || opts+=(-G "$flex")
    mkfs.ext4 "${opts[@]}" goal.img
    ipg=$(dumpe2fs -h goal.img 2>/dev/null | awk '/^Inodes per group:/ {print $4}')
    bpg=$(dumpe2fs -h goal.img 2>/dev/null | awk '/^Blocks per group:/ {print $4}')
    groups=$(dumpe2fs goal.img 2>/dev/null | grep -c '^Group [0-9]')
    echo "== mkfs -G $flex: flex_bg size $(dumpe2fs -h goal.img 2>/dev/null |
        awk '/^Flex block group size:/ {print $5}'), $groups groups x $bpg blocks, $ipg inodes/group"
    dev=$(losetup --find --show goal.img)
    [[ $dev =~ ^/dev/loop[0-9]+$ ]] || { echo "unexpected device $dev"; exit 1; }
    mount "$dev" "$mnt"
    mkdir "$mnt/dir1"
    dd if=/dev/urandom of="$mnt/dir1/file" bs=1M count=1 status=none
    sync
    printf '%-10s %6s %7s %8s %7s\n' name inode i_group block b_group
    show "$mnt/dir1"
    show "$mnt/dir1/file"
    detach
done
rm -f goal.img
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/goal.sh
# -> == mkfs -G default: flex_bg size 16, 8 groups x 32768 blocks, 8192 inodes/group
# -> name        inode i_group    block b_group
# -> dir1           12       0     4247       0
# -> dir1/file      13       0    33024       1
# -> == mkfs -G 2: flex_bg size 2, 8 groups x 32768 blocks, 8192 inodes/group
# -> name        inode i_group    block b_group
# -> dir1        49153       6   197636       6
# -> dir1/file   49154       6   197888       6
```

</details>

- **Flex group 16 group: thư mục ở group 0, file ở group 1.** Cả hai inode nằm ở group 0. Block của `dir1` là 4247, thuộc group 0. Block đầu của `file` là 33024, thuộc group 1.
- **Flex group 2 group: cả hai theo group của inode.** 2 nhỏ hơn 4, nên quy tắc trên không áp dụng. Cả block thư mục lẫn block của file đều nằm ở group 6, group của hai inode.
- **Thư mục con của `/` được rải ra.** Với `-G 2`, `dir1` nhận inode 49153 ở group 6, không ở group 0. Kernel rải các thư mục con trực tiếp của `/` sang các flex group khác nhau. Nó băm tên thư mục để chọn flex group bắt đầu tìm ([ialloc.c dòng 403-405](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L403-L405), [dòng 456-468](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L456-L468)). Cách chọn này có tên là thuật toán Orlov. Với flex group 16 group, cả 8 group của image chỉ là một flex group, nên `dir1` ở lại group 0.

### 6.4. Phân mảnh

Phần 2 của lab ở mục 6.2 ghi xen kẽ hai file A và B, mỗi file 16 lần. Mỗi dòng của bảng là một cách ghi. Cột `chunk` là cỡ mỗi lần ghi. Cột `fsync` là `each` khi có `fsync` sau mỗi lần, `end` khi chỉ `sync` ở cuối. Cột `cpu` là CPU mà `dd` được ghim vào. Ba quy tắc ở mục 6.2 giải thích vị trí của từng extent.

- **Ghi 4 KiB, mỗi lần một `fsync`: 16 extent mỗi file.** Mỗi `fsync` buộc kernel cấp block cho đúng 4 KiB vừa ghi. Cả hai file đều không quá 16 block, nên cùng lấy từ vùng giữ trước của CPU 0 ở 33280. Block của chúng xen kẽ nhau: A ở 33280, B ở 33281, A ở 33282.
- **Ghi 4 KiB, `sync` ở cuối: 1 extent mỗi file.** Cấp phát trễ giữ cả 16 lần ghi tới lúc `sync`. Khi đó mỗi file là một yêu cầu 16 block, cấp liền một lần. Yêu cầu lúc `sync` không chạy trong `dd`, nên không theo CPU đã ghim: ở lần chạy này hai yêu cầu chạy trên CPU 2 và CPU 10, nên mỗi file có vùng giữ trước riêng, ở 33280 và 33792.
- **Ghi 64 KiB, mỗi lần một `fsync`: 5 extent.** Lần ghi đầu, 16 block, lấy từ vùng chung. Từ lần thứ hai, file dài hơn 16 block nên mỗi lần ghi là một yêu cầu vùng riêng. `dd` đóng file sau mỗi lần ghi, vùng riêng bị bỏ, nên lần ghi sau tính lại cửa sổ. Bảng dưới tính cửa sổ của A theo quy tắc ở mục 6.2:

<div align="center">

| Lần ghi | Cuối yêu cầu | Làm tròn | Đã có block | Cửa sổ | `req` | Block |
|---:|---:|---:|---:|---:|:---|:---|
| 2 | 128 KiB | 32 block | 16 | 16 | `16b` | 32912 |
| 3 | 192 KiB | 64 block | 32 | 32 | `32b` | 32960 |
| 4 | 256 KiB | 64 block | 48 | 16 | `16g` | liền sau |
| 5 | 320 KiB | 128 block | 64 | 64 | `64b` | 33024 |
| 6 tới 8 | 384 tới 512 KiB | 128 block | 80 tới 112 | 48, 32, 16 | `g` | liền sau |
| 9 | 576 KiB | 256 block | 128 | 128 | `128b` | 33152 |
| 10 tới 16 | 640 KiB tới 1 MiB | 256 block | 144 tới 240 | 112 tới 16 | `g` | liền sau |

</div>

Mỗi `b` mở một extent mới, còn mỗi `g` nối vào extent trước. Vì vậy A có 5 extent dài 16, 16, 32, 64 và 128 block: extent đầu ở vùng chung, bốn extent sau bắt đầu ở các lần ghi 2, 3, 5, 9. B có cùng dãy cửa sổ, nên cũng có 5 extent cùng độ dài.
- **Ghi 64 KiB, `sync` ở cuối: 1 extent mỗi file**, 256 block mỗi file. Lúc `sync` mỗi file là một yêu cầu 256 block. A lấy khúc 256 block ở 33024. Không còn khúc 256 block nào, nên B lấy nửa đầu của khúc 512 block ở 33280.
- **Không ghim CPU thì còn rời hơn.** Dòng `4K each any` chạy `dd` trên CPU nào cũng được. Mỗi yêu cầu lấy từ vùng giữ trước của CPU nó đang chạy. CPU nào chưa có vùng thì tạo một vùng 512 block ở khúc 512 block trống kế tiếp: 33280, 33792, 34304, và cứ thế. Lần chạy này tạo 15 vùng trên 15 CPU. Block của mỗi file rải trên nhiều vùng xa nhau, nên mỗi file có 15 extent. Phần `8 more runs` chạy dòng này thêm 8 lần: số extent mỗi file từ 11 tới 16, và số vùng tạo ra mỗi lần từ 11 tới 16.

Vì vậy, chương trình gọi `fsync` sau mỗi lần ghi nhỏ dễ làm file bị chia nhỏ. Chương trình biết trước cỡ file thì có thể xin cả dải một lần bằng `fallocate` ([sparse_file.md](sparse_file/sparse_file.md) mục 5).

### 6.5. Chỗ trống và chỗ dành riêng

`df` đọc ba con số của `statfs`: tổng số block (`f_blocks`), số block trống (`f_bfree`), và số block mà user không phải root còn dùng được (`f_bavail`) ([statfs(2), các trường `f_bfree` và `f_bavail`](https://manpages.ubuntu.com/manpages/jammy/en/man2/statfs.2.html)). ext4 tính chúng từ bộ đếm block trống và hai phần dành riêng ([super.c dòng 6815-6829](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L6815-L6829)):

$$
\begin{aligned}
\texttt{f\_blocks} &= \text{blocks} - \text{overhead} \\
\texttt{f\_bfree} &= \text{free} - \text{dirty} \\
\texttt{f\_bavail} &= \max(\texttt{f\_bfree} - \text{r\_blocks} - \text{resv},\ 0)
\end{aligned}
$$

Ở đây overhead là số block metadata cố định: bản sao superblock, GDT, bitmap, bảng inode và journal. free là bộ đếm block trống, dirty là số block đang giữ chỗ (mục 6.2). r_blocks là phần của root, `s_r_blocks_count` trong superblock (mục 4.1), mặc định 5% số block ([mke2fs(8), tuỳ chọn `-m`](https://manpages.ubuntu.com/manpages/jammy/en/man8/mke2fs.8.html)). resv là phần kernel giữ cho chính nó: 2% số block, nhưng không quá 4096 ([super.c dòng 4255-4283](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L4255-L4283)). Comment ở đó nói phần này dành cho các lần cấp không được phép thất bại, như khi đục lỗ hay khi đổi extent chưa ghi lúc writeback.

Mỗi lần xin n block, kernel quyết định theo người xin ([balloc.c dòng 620-666](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/balloc.c#L620-L666)):

<div align="center">

| Người xin | Được cấp khi | Dừng khi `f_bfree` còn |
|:---|:---|---:|
| User thường | `f_bfree` ≥ r_blocks + resv + n | r_blocks + resv |
| Root, process có `CAP_SYS_RESOURCE`, hay đúng `resuid`, `resgid` | `f_bfree` ≥ resv + n | resv |
| Kernel, với cờ `EXT4_MB_USE_RESERVED` | `f_bfree` ≥ n | 0 |

</div>

Lab dưới đây đọc các bộ đếm của hai image mới, 128 MiB và 1 GiB. Trên image 128 MiB, user 1000 ghi tới khi hết chỗ, rồi root ghi tiếp tới khi hết chỗ. Cuối cùng nó bỏ phần của root bằng `tune2fs -m 0` và cho user 1000 ghi lại.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Why df shows free space that a non-root user cannot use on ext4.
#   1. Counters of a fresh ext4 (128 MiB and 1 GiB): Block count, Reserved
#      block count, Overhead clusters (dumpe2fs), reserved_clusters (sysfs),
#      and statfs total/free/avail (stat -f).
#   2. On 128 MiB: uid 1000 writes until ENOSPC, then root writes until ENOSPC.
#      free/avail are printed right at ENOSPC and again after sync.
#   3. tune2fs -m 0: uid 1000 writes again until ENOSPC.
#   4. Steps 2-3 five times per mount option (delalloc, nodelalloc) on fresh
#      images: count of each outcome.
# Run as root in a throwaway container (it uses loop devices):
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/space.sh
set -u
export LC_ALL=C

W=/work/space-tmp
MNT=/mnt/s
DEV=
cleanup() {
    cd /
    mountpoint -q "$MNT" && umount "$MNT"
    [ -n "$DEV" ] && losetup -d "$DEV"
    rm -rf "$W"
}
trap cleanup EXIT
mkdir -p "$W" "$MNT"

# Create an image, attach it, mkfs.ext4 it, mount it on MNT, add dir u for uid 1000.
new_fs() {  # new_fs <size> [mount options]
    truncate -s "$1" "$W/fs.img"
    DEV=$(losetup --find --show "$W/fs.img")
    [[ $DEV =~ ^/dev/loop[0-9]+$ ]] || { echo "bad loop name: $DEV"; exit 1; }
    mkfs.ext4 -q -F "$DEV" || exit 1
    mount ${2:+-o "$2"} "$DEV" "$MNT" || exit 1
    mkdir "$MNT/u" && chown 1000:1000 "$MNT/u"
    cd "$MNT" || exit 1
}

drop_fs() {
    cd /
    umount "$MNT" && losetup -d "$DEV" && DEV=
    rm -f "$W/fs.img"
}

sb() {  # sb <dumpe2fs field name>
    dumpe2fs -h "$DEV" 2>/dev/null | awk -F: -v k="$1" '$1 == k {print $2 + 0}'
}

as_user() { setpriv --reuid 1000 --regid 1000 --clear-groups "$@"; }

# Write zeros with dd until it fails; print dd's error line.
fill() {  # fill <who> <file> [command prefix...]
    local who=$1 file=$2; shift 2
    "$@" dd if=/dev/zero of="$file" bs=1M 2>&1 | grep error | sed "s/^/$who: /"
}

# statfs free and avail blocks now, then after sync: "f a f2 a2"
free_avail() {
    local now
    now=$(stat -f -c '%f %a' "$MNT")
    sync
    echo "$now $(stat -f -c '%f %a' "$MNT")"
}

state() {  # state <who>
    read -r f a f2 a2 < <(free_avail)
    printf '%-9s at ENOSPC free %4d avail %d; after sync free %4d avail %d\n' "$1:" "$f" "$a" "$f2" "$a2"
}

echo "== fresh mkfs.ext4 -q -F (counters in 4096-byte blocks)"
printf '%-5s %7s %8s %8s %8s %7s %7s %7s %6s\n' \
    size blocks reserved resv_cl overhead total free avail f-a
for size in 128M 1G; do
    new_fs "$size"
    n=$(sb "Block count") r=$(sb "Reserved block count") o=$(sb "Overhead clusters")
    rc=$(cat "/sys/fs/ext4/${DEV#/dev/}/reserved_clusters")
    sync
    read -r t f a < <(stat -f -c '%b %f %a' "$MNT")
    printf '%-5s %7d %8d %8d %8d %7d %7d %7d %6d\n' "$size" "$n" "$r" "$rc" "$o" "$t" "$f" "$a" $((f - a))
    echo "      total = $n - $o = $((n - o)); resv_cl = min($n / 50, 4096) = $(( n / 50 < 4096 ? n / 50 : 4096 )); f-a = $r + $rc = $((r + rc))"
    drop_fs
done

echo "== 128M: uid 1000 fills, then root fills"
new_fs 128M
as_user awk '/^CapEff/ {print "uid 1000: CapEff " $2}' /proc/self/status
fill "uid 1000" u/fill as_user
state "uid 1000"
fill root root.fill
state root

echo "== rm root.fill; tune2fs -m 0; uid 1000 fills again"
rm root.fill
tune2fs -m 0 "$DEV" >/dev/null
read -r f a f2 a2 < <(free_avail)
echo "Reserved block count $(sb "Reserved block count"): free $f2 - avail $a2 = $((f2 - a2))"
fill "uid 1000" u/fill2 as_user
state "uid 1000"
drop_fs

echo "== 5 runs per mount option: free at ENOSPC/after sync"
for opt in delalloc nodelalloc; do
    for run in 1 2 3 4 5; do
        new_fs 128M "$opt"
        fill x u/fill as_user >/dev/null;  read -r u x u2 x < <(free_avail)
        fill x root.fill >/dev/null;       read -r r x r2 x < <(free_avail)
        rm root.fill; tune2fs -m 0 "$DEV" >/dev/null
        fill x u/fill2 as_user >/dev/null; read -r m x m2 x < <(free_avail)
        echo "$opt: uid 1000 $u/$u2  root $r/$r2  uid 1000 (-m 0) $m/$m2"
        drop_fs
    done
done > "$W/runs.txt"
sort "$W/runs.txt" | uniq -c
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/space.sh
# -> == fresh mkfs.ext4 -q -F (counters in 4096-byte blocks)
# -> size   blocks reserved  resv_cl overhead   total    free   avail    f-a
# -> 128M    32768     1638      655     6163   26605   26598   24305   2293
# ->       total = 32768 - 6163 = 26605; resv_cl = min(32768 / 50, 4096) = 655; f-a = 1638 + 655 = 2293
# -> 1G     262144    13107     4096    12949  249195  249188  231985  17203
# ->       total = 262144 - 12949 = 249195; resv_cl = min(262144 / 50, 4096) = 4096; f-a = 13107 + 4096 = 17203
# -> == 128M: uid 1000 fills, then root fills
# -> uid 1000: CapEff 0000000000000000
# -> uid 1000: dd: error writing 'u/fill': No space left on device
# -> uid 1000: at ENOSPC free 2293 avail 0; after sync free 2294 avail 1
# -> root: dd: error writing 'root.fill': No space left on device
# -> root:     at ENOSPC free  655 avail 0; after sync free  655 avail 0
# -> == rm root.fill; tune2fs -m 0; uid 1000 fills again
# -> Reserved block count 0: free 2294 - avail 1639 = 655
# -> uid 1000: dd: error writing 'u/fill2': No space left on device
# -> uid 1000: at ENOSPC free  655 avail 0; after sync free  655 avail 0
# -> == 5 runs per mount option: free at ENOSPC/after sync
# ->       1 delalloc: uid 1000 2292/2293  root 655/655  uid 1000 (-m 0) 655/655
# ->       4 delalloc: uid 1000 2293/2294  root 655/655  uid 1000 (-m 0) 655/655
# ->       5 nodelalloc: uid 1000 2293/2293  root 655/655  uid 1000 (-m 0) 655/655
```

</details>

- **Hai phần dành riêng khớp với `f_bfree` trừ `f_bavail`.** Image 128 MiB có 32768 block: phần của root là 1638, phần của kernel là 32768 / 50 = 655, cộng lại 2293. Image 1 GiB có 262144 block: phần của root là 13107, còn 262144 / 50 = 5242 vượt mức trần, nên phần của kernel là 4096, cộng lại 17203.
- **Tổng không gồm metadata.** `f_blocks` là 32768 − 6163 = 26605. 6163 là `Overhead clusters` mà mke2fs ghi vào superblock, và kernel tính lại ra cùng giá trị lúc mount ([super.c dòng 4195-4251](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L4195-L4251)).
- **User 1000 dừng ở 2293, root dừng ở 655.** User 1000 không có capability nào (`CapEff` toàn 0). `dd` của nó báo hết chỗ khi `f_bfree` còn đúng 2293 = 1638 + 655, dù `df` vẫn báo 2293 block trống. Root ghi tiếp được 1638 block nữa, tới khi chỉ còn 655 block của kernel.
- **`tune2fs -m 0` bỏ phần của root.** Sau đó `f_bfree` trừ `f_bavail` chỉ còn 655, và user 1000 cũng ghi được tới 655.
- **Delalloc làm con số lệch một block.** Với `nodelalloc`, cả 5 lần chạy đều dừng ở 2293. Với delalloc, lúc `dd` báo lỗi `f_bfree` là 2293 ở 4 lần và 2292 ở 1 lần, và sau `sync` nhiều hơn 1 block. Lúc gần đầy, ext4 ghi phần cuối bằng extent chưa ghi, cây extent tạm cần một block lá, và block đó được trả lại khi các extent được gộp ([extents.c dòng 1842-1882](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/extents.c#L1842-L1882)).

## 7. Xoá dữ liệu

`rm` gọi `unlink`, bỏ một tên khỏi thư mục. Khi inode không còn tên nào và không còn ai mở, ext4 trả inode và các block của nó ([inode.md](inode/inode.md)). Trả lại chỉ là sửa metadata. ext4 gom các thay đổi metadata thành transaction, và một transaction chỉ có hiệu lực khi đã commit vào journal (mục 8).

Lab dưới đây ghi một file 8192 byte chứa chuỗi `SECRET-0042` lặp lại, rồi xoá nó qua kernel. Nó so metadata trước và sau, và đếm chuỗi đó trên image. Rồi nó ghi một file mới cùng cỡ để xem block cũ có được dùng lại không. Phần sau xoá với discard, trên image đặt trong tmpfs. Hai phần cuối lặp lại phần dùng lại block trên 5 image mới cho mỗi cách ghi, và đọc transaction của `rm` trong journal.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows what rm changes on ext4: only metadata (bitmap bits, free counters,
# the inode, the directory entry). The file's bytes stay in its blocks until
# a new file reuses them, or until discard (mount -o discard, or fstrim) makes
# the loop driver punch a hole in the backing file, which then reads as zeros.
# The last parts repeat the reuse on fresh images (a freed block is reused
# only after the rm transaction commits) and show the rm's journal blocks.
# Needs root for mount and losetup; run it in a privileged container:
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/delete.sh
set -u
export LC_ALL=C
cd /work
mnt=/mnt/g
mkdir -p "$mnt" /ram
mount -t tmpfs -o size=128M tmpfs /ram
dev=

cleanup() {
    umount "$mnt" 2>/dev/null
    [[ -n $dev ]] && losetup -d "$dev"
    umount /ram
    rm -f fs.img
}
trap cleanup EXIT

attach() {
    dev=$(losetup --find --show "$1") || exit 1
    [[ $dev =~ ^/dev/loop[0-9]+$ ]] || { echo "bad loop name"; exit 1; }
}

detach() {
    losetup -d "$dev"
    dev=
}

# Physical block of extent 0 of a file, from filefrag -v.
first_block() {
    filefrag -v "$1" | awk '$1 == "0:" { sub(/\.\./, "", $4); print $4 }'
}

# Make a 64 MiB ext4 image, attach it, write secret.txt, unmount.
# Sets $dev (still attached), $ino and $blk (the file's first block).
make_fs() {
    truncate -s 64M "$1"
    mkfs.ext4 -q -F -b 4096 "$1"
    attach "$1"
    mount "$dev" "$mnt"
    yes SECRET-0042 | head -c 8192 > "$mnt/secret.txt"
    sync
    ino=$(stat -c %i "$mnt/secret.txt")
    blk=$(first_block "$mnt/secret.txt")
    echo "secret.txt: inode $ino, size $(stat -c %s "$mnt/secret.txt")"
    filefrag -v "$mnt/secret.txt" | grep -E '^ *(ext|0):'
    umount "$mnt"
}

count_image() { grep -a -o SECRET-0042 "$1" | wc -l; }
count_range() { dd if="$1" bs=4096 skip="$blk" count=2 status=none | grep -a -o SECRET-0042 | wc -l; }
nonzero_range() { dd if="$1" bs=4096 skip="$blk" count=2 status=none | tr -d '\000' | wc -c; }
sb_field() { dumpe2fs -h "$1" 2>/dev/null | awk -F': *' -v k="$2" '$1 == k { print $2 }'; }

# Print "offset = block N, owner inode I (role)" for every copy of the name.
name_hits() {
    local off b owner role
    for off in $(grep -a -o -b secret.txt "$1" | cut -d: -f1); do
        b=$((off / 4096))
        owner=$(debugfs -R "icheck $b" "$1" 2>/dev/null | awk 'NR == 2 { print $2 }')
        case $owner in
            2) role="root directory" ;;
            8) role="journal" ;;
            *) role="other" ;;
        esac
        echo "    offset $off = block $b, inode $owner ($role)"
    done
}

# Fill the associative array named $2 with the deletion-related state.
snapshot() {
    local img=$1
    local -n s=$2
    local st
    st=$(debugfs -R "stat <$ino>" "$img" 2>/dev/null)
    s[testi]=$(debugfs -R "testi <$ino>" "$img" 2>/dev/null | sed 's/.* is //')
    s[testb]="$(debugfs -R "testb $blk 2" "$img" 2>/dev/null | grep -c 'marked in use') of 2 in use"
    s[sb]="$(sb_field "$img" 'Free blocks') / $(sb_field "$img" 'Free inodes')"
    s[group]=$(dumpe2fs "$img" 2>/dev/null | awk '/free blocks,/ { print $1 " / " $4 }')
    s[links]=$(echo "$st" | awk '/^Links:/ { print $2 " / " $4 }')
    s[size]=$(echo "$st" | awk '/^User:/ { print $NF }')
    s[dtime]=absent
    echo "$st" | grep -q '^ *dtime:' && s[dtime]=set
    s[extents]=$(echo "$st" | sed -n '/^EXTENTS:/{n;p}')
    s[extents]=${s[extents]:-(empty)}
    s[image]=$(count_image "$img")
    s[range]=$(count_range "$img")
}

row() { printf '%-28s %-16s %s\n' "$1" "${before[$2]}" "${after[$2]}"; }

echo "== write"
make_fs fs.img
declare -A before after
snapshot fs.img before
echo "name 'secret.txt' in the image before rm:"
name_hits fs.img

mount "$dev" "$mnt"
rm "$mnt/secret.txt"
umount "$mnt"
snapshot fs.img after
echo "== rm: before / after"
row "testi <$ino>" testi
row "testb $blk 2" testb
row "sb free blocks / inodes" sb
row "group 0 free blocks / inodes" group
row "Links / Blockcount" links
row "Size" size
row "dtime" dtime
row "EXTENTS" extents
row "SECRET-0042 in image" image
row "SECRET-0042 in $blk-$((blk + 1))" range
echo "name 'secret.txt' in the image after rm:"
name_hits fs.img

echo "== reuse: new.txt, 8192 bytes of OTHER-0099"
mount "$dev" "$mnt"
yes OTHER-0099 | head -c 8192 > "$mnt/new.txt"
sync
new=$(first_block "$mnt/new.txt")
umount "$mnt"
detach
echo "new.txt blocks $new-$((new + 1)), SECRET-0042 in $blk-$((blk + 1)): $(count_range fs.img)"

# One fresh image on tmpfs per variant: rm with mount options $2, then
# $3: none, fstrim, or sync (commit the rm) and fstrim.
# %b is the image's allocated size in 512-byte units.
discard_run() {
    local img=/ram/d.img b1 b2 trim=""
    make_fs "$img" > /dev/null
    b1=$(stat -c %b "$img")
    mount -o "$2" "$dev" "$mnt"
    rm "$mnt/secret.txt"
    [[ $3 == sync ]] && sync
    [[ $3 != none ]] && trim=$(fstrim -v "$mnt")
    umount "$mnt"
    detach
    b2=$(stat -c %b "$img")
    printf '%-18s %6s %6s %7s %8s %8s\n' "$1" "$blk" "$b1" "$b2" \
        "$(count_range "$img")" "$(nonzero_range "$img")"
    [[ -n $trim ]] && echo "fstrim: $trim"
    rm -f "$img"
}

echo "== discard (image on tmpfs)"
printf '%-18s %6s %6s %7s %8s %8s\n' variant block '%b' '%b' SECRET nonzero
printf '%-18s %6s %6s %7s %8s %8s\n' "" "" before after in-range in-range
discard_run "rm" defaults none
discard_run "rm, -o discard" discard none
discard_run "rm, fstrim" defaults fstrim
discard_run "rm, sync, fstrim" defaults sync

# Fresh image on tmpfs: rm in a mount with options $1, then $2 (remount,
# sync or none), then write new.txt. Sets $new to its first block.
reuse_run() {
    local img=/ram/r.img
    make_fs "$img" > /dev/null
    mount -o "$1" "$dev" "$mnt"
    rm "$mnt/secret.txt"
    [[ $2 == remount ]] && { umount "$mnt"; mount -o "$1" "$dev" "$mnt"; }
    [[ $2 == sync ]] && sync
    yes OTHER-0099 | head -c 8192 > "$mnt/new.txt"
    sync
    new=$(first_block "$mnt/new.txt")
    umount "$mnt"
    detach
    rm -f "$img"
}

# Run reuse_run 5 times; print how often each first block came out.
reuse_count() {
    local i list=""
    for i in 1 2 3 4 5; do
        reuse_run "$2" "$3"
        list+="$new"$'\n'
    done
    printf '%-26s %s\n' "$1" "$(printf '%s' "$list" | sort | uniq -c |
        awk '{ print $1 " x " $2 }' | paste -sd ' ')"
}

echo "== reuse, 5 fresh images each (image on tmpfs): runs x first block"
reuse_count "rm, remount, write" defaults remount
reuse_count "rm, write (one mount)" defaults none
reuse_count "rm, sync, write" defaults sync
reuse_count "rm, write, data=writeback" data=writeback none

# Allocated 4 KiB pages of a file, from lseek SEEK_DATA (3) / SEEK_HOLE (4).
pages() {
    perl -e 'open(F, "<", $ARGV[0]) or die; $o = 0; @r = ();
        while (defined($d = sysseek(F, $o, 3))) {
            $h = sysseek(F, $d, 4); $s = $d / 4096; $e = $h / 4096 - 1;
            push @r, $s == $e ? $s : "$s-$e"; $o = $h;
        }
        print "@r"' "$1"
}

# Last transaction in the journal of image $1 (logdump -O reads the log
# from journal block 1 on, -a lists the logged fs blocks), and the fs
# blocks that hold its journal blocks.
last_transaction() {
    local d c j1 j2 fs j map=""
    read -r d c j1 j2 fs < <(debugfs -R 'logdump -Oa' "$1" 2>/dev/null | awk '
        /descriptor block\) at block/ { d = $NF; j1 = ""; fs = "" }
        /logged at journal block/ { if (j1 == "") j1 = $8; j2 = $8; fs = fs " " $3 }
        /commit block\) at block/ { c = $NF }
        END { print d, c, j1, j2, fs }')
    echo "rm transaction: descriptor $d, copies of fs blocks $fs at $j1-$j2, commit $c"
    for ((j = d; j <= c; j++)); do
        map+="$(debugfs -R "bmap <8> $j" "$1" 2>/dev/null) "
    done
    echo "journal blocks $d-$c are fs blocks ${map% }"
}

# Fresh image on tmpfs: rm in a mount with options $2, umount, print %b
# and the allocated pages. Plain rm also prints the before row and keeps
# the journal summary in $tx.
journal_run() {
    local img=/ram/j.img
    make_fs "$img" > /dev/null
    [[ $2 == defaults ]] && printf '%-22s %4s  %s\n' "before rm" "$(stat -c %b "$img")" "$(pages "$img")"
    mount -o "$2" "$dev" "$mnt"
    rm "$mnt/secret.txt"
    umount "$mnt"
    detach
    printf '%-22s %4s  %s\n' "$1" "$(stat -c %b "$img")" "$(pages "$img")"
    [[ $2 == defaults ]] && tx=$(last_transaction "$img")
    rm -f "$img"
}

echo "== journal of the rm (image on tmpfs): %b, allocated 4 KiB pages"
journal_run "rm" defaults
journal_run "rm, -o discard" discard
echo "$tx"
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/delete.sh
# -> == write
# -> secret.txt: inode 12, size 8192
# ->  ext:     logical_offset:        physical_offset: length:   expected: flags:
# ->    0:        0..       1:       2065..      2066:      2:             last,eof
# -> name 'secret.txt' in the image before rm:
# ->     offset 41012 = block 10, inode 2 (root directory)
# ->     offset 81972 = block 20, inode 8 (journal)
# -> == rm: before / after
# -> testi <12>                   marked in use    not in use
# -> testb 2065 2                 2 of 2 in use    0 of 2 in use
# -> sb free blocks / inodes      14317 / 16372    14319 / 16373
# -> group 0 free blocks / inodes 14317 / 16372    14319 / 16373
# -> Links / Blockcount           1 / 16           0 / 0
# -> Size                         8192             0
# -> dtime                        absent           set
# -> EXTENTS                      (0-1):2065-2066  (empty)
# -> SECRET-0042 in image         682              682
# -> SECRET-0042 in 2065-2066     682              682
# -> name 'secret.txt' in the image after rm:
# ->     offset 81972 = block 20, inode 8 (journal)
# -> == reuse: new.txt, 8192 bytes of OTHER-0099
# -> new.txt blocks 2065-2066, SECRET-0042 in 2065-2066: 0
# -> == discard (image on tmpfs)
# -> variant             block     %b      %b   SECRET  nonzero
# ->                           before   after in-range in-range
# -> rm                   2065    232     296      682     8192
# -> rm, -o discard       2065    232     280        0        0
# -> rm, fstrim           2065    232     296      682     8192
# -> fstrim: /mnt/g: 55.9 MiB (58642432 bytes) trimmed
# -> rm, sync, fstrim     2065    232     280        0        0
# -> fstrim: /mnt/g: 55.9 MiB (58650624 bytes) trimmed
# -> == reuse, 5 fresh images each (image on tmpfs): runs x first block
# -> rm, remount, write         5 x 2065
# -> rm, write (one mount)      5 x 2067
# -> rm, sync, write            5 x 2065
# -> rm, write, data=writeback  5 x 2065
# -> == journal of the rm (image on tmpfs): %b, allocated 4 KiB pages
# -> before rm               232  0-23 25 41 1065 2065-2066
# -> rm                      296  0-32 41 1065 2065-2066
# -> rm, -o discard          280  0-32 41 1065
# -> rm transaction: descriptor 9, copies of fs blocks 10 41 0 9 1 25 at 10-15, commit 16
# -> journal blocks 9-16 are fs blocks 24 26 27 28 29 30 31 32
```

</details>

- **`rm` chỉ sửa metadata.** Inode 12 và block 2065, 2066 được đánh dấu trống, và bộ đếm tăng 1 inode và 2 block. Inode còn lại với số link 0, cỡ 0, thời điểm xoá (`dtime`) và danh sách extent rỗng.
- **Dữ liệu còn nguyên.** Cả 682 lần lặp `SECRET-0042` (12 byte mỗi lần, 8192 / 12 làm tròn xuống) vẫn nằm trong block 2065-2066. Không còn tên hay inode nào trỏ tới chúng, nhưng ai đọc thẳng thiết bị vẫn thấy. Công cụ khôi phục dữ liệu tìm lại file bằng cách quét nội dung như vậy.
- **Tên còn trong journal.** Entry trong block 10 đã bị ghi 0 (mục 5.1), nhưng block 20 vẫn chứa `secret.txt`. Block 20 là bản sao của block 10 mà journal ghi lúc tạo file (mục 8).
- **Block được dùng lại, nhưng chỉ sau commit.** File mới cùng cỡ nhận lại block 2065-2066, và chuỗi cũ biến mất. Block vừa trả chỉ được cấp lại sau khi transaction xoá đã commit, trừ block dữ liệu của file ở chế độ `data=writeback` ([mballoc.c dòng 6464-6472](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/mballoc.c#L6464-L6472)). Phần `reuse, 5 fresh images each` thấy đúng quy tắc đó. Khi có umount hay `sync` giữa `rm` và lần ghi, cả 5 lần file mới bắt đầu ở 2065. Khi `rm` và lần ghi nằm trong cùng một lần mount mà chưa commit, cả 5 lần file mới bắt đầu ở 2067, ngay sau hai block vừa trả. Với `data=writeback`, cả 5 lần lại ở 2065.
- **Discard làm dữ liệu biến mất thật.** Với `-o discard`, ext4 gửi lệnh discard, hay TRIM, cho các block vừa trả ([ext4.rst dòng 354-357](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/ext4.rst?plain=1#L354-L357)). Loop device đổi discard thành lệnh đục lỗ (punch hole) trên file image ([loop.c dòng 485-486](https://github.com/torvalds/linux/blob/v6.8/drivers/block/loop.c#L485-L486)), nên dải block đọc ra toàn số 0. Cột `%b` là số sector 512 byte mà file image chiếm. Với `rm` không có discard, `%b` tăng 64 sector, tức 8 block. Phần `journal of the rm` cho thấy 8 block đó là transaction của `rm` trong journal: descriptor, bản sao của 6 block metadata và commit, nằm ở block 24 và 26 tới 32 của image. Với discard, `%b` tăng ít hơn đúng 16 sector, vì 2 block 2065-2066 bị đục lỗ.
- **`fstrim` chỉ thấy block đã commit.** `fstrim` chạy ngay sau `rm` trim 58642432 byte, tức 14317 block, đúng số block trống trước `rm`. Hai block vừa trả chưa có trong đó, và chuỗi cũ vẫn còn. Sau `sync`, `fstrim` trim 58650624 byte, nhiều hơn đúng 2 block, và dải block đọc ra toàn 0.

## 8. Journaling

Mục 2 cho thấy tạo một file sửa 7 block ở 7 chỗ. Journaling giải bài toán nhất quán bằng cách ghi trước (write-ahead logging). Trước khi ghi các block đã sửa về vị trí chính, kernel ghi bản sao của chúng vào một vùng riêng gọi là journal, rồi ghi một block commit đánh dấu chúng đã đủ. Ở chế độ mặc định của ext4, đó là các block metadata (mục 8.3). Chỉ sau đó các block mới được ghi về vị trí chính ([journal.rst dòng 11-17](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/journal.rst?plain=1#L11-L17)). Mất điện trước commit thì transaction bị bỏ, như chưa từng xảy ra. Mất điện sau commit thì lần mount sau ghi lại các bản sao từ journal (replay). Ghi cùng nội dung lên cùng block bao nhiêu lần cũng ra một kết quả, nên replay lặp lại được.

Journal của ext4 do lớp jbd2 quản lý. Journal là một file ẩn. Số inode của nó ghi trong `s_journal_inum` của superblock (mục 4.1), và mkfs đặt là 8 ([journal.rst dòng 42-44](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/journal.rst?plain=1#L42-L44)). Mọi trường của jbd2 là big-endian, ngược với ext4 ([journal.rst dòng 48-49](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/journal.rst?plain=1#L48-L49)).

### 8.1. Transaction trên đĩa

Một transaction gồm một descriptor, các bản sao block, và một block commit ([journal.rst dòng 65-76](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/journal.rst?plain=1#L65-L76)). Descriptor và commit gọi chung là block điều khiển. Descriptor chứa một tag cho mỗi bản sao, ghi bản sao đó thuộc block nào của filesystem. Mỗi block điều khiển bắt đầu bằng header 12 byte: magic `0xC03B3998`, loại block, và số thứ tự transaction ([journal.rst dòng 119-131](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/journal.rst?plain=1#L119-L131)). Loại 1 là descriptor, 2 là commit, 4 là superblock của journal, 5 là block thu hồi (revoke) ([jbd2.h dòng 122-126](https://github.com/torvalds/linux/blob/v6.8/include/linux/jbd2.h#L122-L126)).

Lab dưới đây tạo `a.txt` rồi `fsync` nó, như ở mục 2. Ngay sau `fsync`, nó chép file image ra `crash.img`. Bản chép này là trạng thái của đĩa nếu máy mất điện đúng lúc đó. Lab chép file image, tức đúng những gì loop device đã ghi xuống, chứ không đọc `/dev/loopN`. Sau đó lab đọc journal của `crash.img` từng byte, replay nó bằng `e2fsck`, và lặp lại với ba chế độ dữ liệu (mục 8.3). Phần 3 làm hỏng journal theo ba cách (mục 8.2). Phần 4 đọc `s_start` ở bốn trạng thái của đĩa, và phần 5 ghi một block cần escape.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# What jbd2 writes into the ext4 journal on fsync, and what a crash right
# after the fsync leaves on the disk. The "crash copy" is a copy of the image
# FILE taken while the filesystem is still mounted: it holds exactly what the
# loop device has written so far (reading /dev/loopN would show the page cache).
# Part 1: data=ordered, a 6-byte file, the journal blocks byte by byte, replay.
# Part 2: one 16 KiB file in each data mode, what goes into the journal.
# Part 3: the part 1 crash copy with one damaged journal block, replayed by
# the kernel (mount) and by e2fsck, each on its own fresh copy.
# Part 4: s_start, s_sequence and needs_recovery in four disk states.
# Part 5: data=journal, a file block that starts with the jbd2 magic.
# It keeps hello.img (part 1 crash copy) and esc.img (part 5) for jcsum.cpp.
# It mounts images, so it runs as root inside a throwaway container:
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/journal.sh
set -euo pipefail
export LC_ALL=C
cd /work
apt-get -qq update && DEBIAN_FRONTEND=noninteractive apt-get -qq install -y --no-install-recommends xxd >/dev/null 2>&1

mnt=$(mktemp -d)
dev=""
cleanup() {
    if mountpoint -q "$mnt"; then umount "$mnt"; fi
    if [[ -n $dev ]]; then losetup -d "$dev"; fi
}
trap cleanup EXIT

new_image() {
    rm -f fs.img crash.img
    truncate -s 64M fs.img
    mkfs.ext4 -q -F -b 4096 -J size=4 fs.img
}

write_hello() { echo hello > "$mnt/a.txt" && sync "$mnt/a.txt"; }
write_16k() { head -c 16384 /dev/zero | tr '\0' 'D' > "$mnt/f" && sync "$mnt/f"; }
write_nothing() { :; }
# EXT4_IOC_CHECKPOINT = _IOW('f', 43, __u32) = 0x4004662b: checkpoint the
# whole journal now (jbd2_journal_flush), while the fs stays mounted.
write_checkpoint() {
    write_hello
    perl -e 'open(my $d, "<", $ARGV[0]) or die; my $f = pack("L", 0);
             ioctl($d, 0x4004662b, $f) or die "ioctl: $!\n"' "$mnt"
}
write_magic() {
    { printf '\xc0\x3b\x39\x98'; head -c 4092 /dev/zero | tr '\0' 'E'; } > "$mnt/e" && sync "$mnt/e"
}

# Fresh image, mount with data=$1, run writer $2 (it ends with an fsync),
# copy the image file at once (crash.img), then unmount normally.
crash_copy() {
    new_image
    dev=$(losetup --find --show fs.img)
    [[ $dev =~ ^/dev/loop[0-9]+$ ]] || { echo "unexpected device $dev"; exit 1; }
    mount -o "data=$1" "$dev" "$mnt"
    $2
    cp --sparse=always fs.img crash.img
    umount "$mnt"
    losetup -d "$dev"
    dev=""
}

dbg() { debugfs -R "$1" "$2" 2>/dev/null; }
names() { dbg 'ls -l /' crash.img | awk 'NF {print $NF}' | xargs; }
logdump() { dbg 'logdump -a' crash.img | grep -v -e '^    ' -e '^Dumping'; }

# Print $2 bytes of journal block $1, found through the journal inode <8>.
show_jblock() {
    local fsblk
    fsblk=$(dbg "bmap <8> $1" crash.img)
    echo "journal block $1 = fs block $fsblk = offset $((fsblk * 4096))"
    xxd -g4 -s $((fsblk * 4096)) -l "$2" crash.img
}

echo "== part 1: data=ordered, echo hello > a.txt, fsync, crash copy"
crash_copy ordered write_hello
cp --sparse=always crash.img hello.img
cp --sparse=always fs.img umount.img
if dumpe2fs -h crash.img 2>/dev/null | grep -q needs_recovery; then
    echo "feature needs_recovery: set"
else
    echo "feature needs_recovery: not set"
fi
dumpe2fs -h crash.img 2>/dev/null | grep -E '^Journal (features|sequence|start):'
echo "names in / before replay: $(names)"
echo "journal inode <8> extents: $(dbg 'stat <8>' crash.img | grep '^(')"
logdump | tee log.txt
desc=$(awk '/descriptor block/ {print $NF}' log.txt)
commit=$(awk '/commit block/ {print $NF}' log.txt)
echo "== journal superblock"
show_jblock 0 48
echo "== descriptor block"
show_jblock "$desc" 48
echo "== commit block"
show_jblock "$commit" 64
echo "== replay"
rc=0
e2fsck -fy crash.img > fsck.txt 2>&1 || rc=$?
grep -E 'journal|count wrong' fsck.txt
echo "e2fsck exit code $rc"
echo "names in / after replay: $(names)"
echo "cat /a.txt: $(dbg 'cat /a.txt' crash.img)"

before=0
after=0
for run in 1 2 3 4 5; do
    crash_copy ordered write_hello
    if names | grep -qw a.txt; then before=$((before + 1)); fi
    e2fsck -fy crash.img > /dev/null 2>&1 || true
    if names | grep -qw a.txt; then after=$((after + 1)); fi
done
echo "5 more crash copies: a.txt before replay $before/5, after replay $after/5"

echo "== part 2: 16 KiB file + fsync in each data mode"
printf '%-10s %-13s %-15s %s\n' mode transactions "journal blocks" "file data blocks as tags"
for mode in ordered writeback journal; do
    crash_copy "$mode" write_16k
    logdump > log.txt
    start=$(awk '/^Journal starts at block/ {print $5}' log.txt | tr -d ,)
    end=$(awk '/^No magic number at block/ {print $6}' log.txt | tr -d :)
    commits=$(grep -c 'commit block' log.txt)
    tagged=0
    for blk in $(dbg 'blocks /f' fs.img); do
        if grep -q "FS block $blk logged" log.txt; then tagged=$((tagged + 1)); fi
    done
    printf '%-10s %-13s %-15s %s\n' "$mode" "$commits" $((end - start)) "$tagged of 4"
done

# Names in directory $1 of image $2, without . and .. and empty slots
list() {
    local out
    out=$(dbg "ls -p $1" "$2" | awk -F/ '$6 != "" && $6 != "." && $6 != ".." {print $6}' | xargs)
    echo "${out:-(empty)}"
}
recover_flag() {
    if dumpe2fs -h "$1" 2>/dev/null | grep -q needs_recovery; then echo set; else echo clear; fi
}
# Journal superblock field from dumpe2fs: jfield image start|sequence
jfield() { echo $(( $(dumpe2fs -h "$1" 2>/dev/null | awk -v k="$2" '$0 ~ "^Journal " k ":" {print $NF}') )); }
fsblk() { dbg "bmap <8> $1" hello.img; }

# Part 3 targets, found in the part 1 crash copy: the commit block, and the
# journal copy of the root directory block (through its tag).
dbg 'logdump -a' hello.img > log.txt
cjblk=$(awk '/commit block/ {print $NF}' log.txt)
root=$(dbg 'blocks /' hello.img | xargs)
rjblk=$(awk -v b="$root" '$1 == "FS" && $3 == b {print $8}' log.txt)
ino=$(dbg 'ls -l /' umount.img | awk '$NF == "a.txt" {print $1}')

# Flip the lowest bit of the byte at offset $2 of file $1.
flip() {
    local old
    old=$(xxd -p -s "$2" -l 1 "$1")
    printf "\\x$(printf %02x $((0x$old ^ 1)))" | dd of="$1" bs=1 seek="$2" conv=notrunc status=none
}
damage() {
    case $2 in
    a) dd if=/dev/zero of="$1" bs=4096 seek="$(fsblk "$cjblk")" count=1 conv=notrunc status=none ;;
    b) flip "$1" $(($(fsblk "$cjblk") * 4096 + 0x3b)) ;;
    c) flip "$1" $(($(fsblk "$rjblk") * 4096 + 0x800)) ;;
    esac
}
describe() {
    case $1 in
    a) echo "commit block zeroed (journal block $cjblk = fs block $(fsblk "$cjblk"))" ;;
    b) echo "commit block byte 0x3b flipped (last byte of h_commit_nsec)" ;;
    c) echo "byte 0x800 of the copy of fs block $root flipped (journal block $rjblk = fs block $(fsblk "$rjblk"))" ;;
    esac
}

# Mount image $1 (the kernel replays the journal), print the kernel lines.
kernel_replay() {
    local name marker rc=0
    dev=$(losetup --find --show "$1")
    [[ $dev =~ ^/dev/loop[0-9]+$ ]] || { echo "unexpected device $dev"; exit 1; }
    name=${dev#/dev/}
    marker="lab-H-$RANDOM$RANDOM"
    echo "$marker" > /dev/kmsg
    mount "$dev" "$mnt" 2> err.txt || rc=$?
    dmesg --notime | sed -n "/$marker/,\$p" | grep -E "$name|JBD2" |
        sed -E "s/$name/loopN/g; s/[0-9a-f]{8}(-[0-9a-f]{4}){3}-[0-9a-f]{12}/<uuid>/; s/^/kernel: /" || true
    if mountpoint -q "$mnt"; then
        echo "mount exit 0, ls -A /: $(ls -A "$mnt" | xargs)"
        umount "$mnt"
    else
        echo "mount exit $rc: $(sed "s|^mount: $mnt: ||; s|$dev|/dev/loopN|" err.txt)"
    fi
    losetup -d "$dev"
    dev=""
    echo "on disk now: / has $(list / "$1"), inode $ino $(dbg "testi <$ino>" "$1" | grep -o 'marked in use\|not in use')," \
        "needs_recovery $(recover_flag "$1"), s_start $(jfield "$1" start)"
}

e2fsck_replay() {
    local rc=0
    e2fsck -fy "$1" > fsck.txt 2>&1 || rc=$?
    grep -E 'JBD2|corrupt|checksum|Unattached' fsck.txt | sed 's/^/e2fsck: /' || true
    echo "e2fsck exit $rc, / has $(list / "$1"), /lost+found has $(list /lost+found "$1")"
}

for c in a b c; do
    echo "== part 3$c: $(describe $c)"
    cp --sparse=always hello.img k.img
    damage k.img $c
    kernel_replay k.img
    cp --sparse=always hello.img e.img
    damage e.img $c
    e2fsck_replay e.img
done

echo "== part 4: s_start, s_sequence and needs_recovery in four disk states"
crash_copy ordered write_nothing
cp --sparse=always crash.img mounted.img
crash_copy ordered write_checkpoint
cp --sparse=always crash.img ckpt.img
printf '%-34s %-8s %-11s %-15s %-11s %s\n' image s_start s_sequence needs_recovery "a.txt in /" "e2fsck: recovering journal"
row() {
    local seen=no
    if list / "$2" | grep -qw a.txt; then seen=yes; fi
    cp --sparse=always "$2" t.img
    e2fsck -fy t.img > fsck.txt 2>&1 || true
    printf '%-34s %-8s %-11s %-15s %-11s %s\n' "$1" "$(jfield "$2" start)" "$(jfield "$2" sequence)" \
        "$(recover_flag "$2")" "$seen" "$(grep -q 'recovering journal' fsck.txt && echo yes || echo no)"
}
row "crash copy right after mount" mounted.img
row "crash copy after fsync (part 1)" hello.img
row "crash copy after fsync+checkpoint" ckpt.img
row "after normal umount (part 1)" umount.img

echo "== part 5: data=journal, a 4 KiB file whose first 4 bytes are c0 3b 39 98"
crash_copy journal write_magic
cp --sparse=always crash.img esc.img
blk=$(dbg 'blocks /e' fs.img | xargs)
dbg 'logdump -a' esc.img | grep "FS block $blk logged"
echo "fs block $blk after umount starts with: $(xxd -p -s $((blk * 4096)) -l 8 fs.img)"
rm -f log.txt fsck.txt err.txt fs.img crash.img umount.img k.img e.img t.img mounted.img ckpt.img
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/journal.sh
# -> == part 1: data=ordered, echo hello > a.txt, fsync, crash copy
# -> feature needs_recovery: set
# -> Journal features:         journal_64bit journal_checksum_v3
# -> Journal sequence:         0x00000002
# -> Journal start:            1
# -> names in / before replay: . .. lost+found
# -> journal inode <8> extents: (0-9):15-24, (10-24):26-40, (25-1023):1066-2064
# -> Journal starts at block 1, transaction 2
# -> Found expected sequence 2, type 1 (descriptor block) at block 1
# ->   FS block 25 logged at journal block 2 (flags 0x0)
# ->   FS block 1 logged at journal block 3 (flags 0x2)
# ->   FS block 41 logged at journal block 4 (flags 0x2)
# ->   FS block 10 logged at journal block 5 (flags 0x2)
# ->   FS block 0 logged at journal block 6 (flags 0x2)
# ->   FS block 9 logged at journal block 7 (flags 0xa)
# -> Found expected sequence 2, type 2 (commit block) at block 8
# -> No magic number at block 9: end of journal.
# -> == journal superblock
# -> journal block 0 = fs block 15 = offset 61440
# -> 0000f000: c03b3998 00000004 00000000 00001000  .;9.............
# -> 0000f010: 00000400 00000001 00000002 00000001  ................
# -> 0000f020: 00000000 00000000 00000012 00000000  ................
# -> == descriptor block
# -> journal block 1 = fs block 16 = offset 65536
# -> 00010000: c03b3998 00000001 00000002 00000019  .;9.............
# -> 00010010: 00000000 00000000 72ca5405 00000000  ........r.T.....
# -> 00010020: 00000000 00000000 00000000 00000001  ................
# -> == commit block
# -> journal block 8 = fs block 23 = offset 94208
# -> 00017000: c03b3998 00000002 00000002 00000000  .;9.............
# -> 00017010: e798bcef 00000000 00000000 00000000  ................
# -> 00017020: 00000000 00000000 00000000 00000000  ................
# -> 00017030: 00000000 6b0d2744 1485bdaf 00000000  ....k.'D........
# -> == replay
# -> crash.img: recovering journal
# -> Free blocks count wrong (14319, counted=14318).
# -> Free inodes count wrong (16373, counted=16372).
# -> e2fsck exit code 1
# -> names in / after replay: . .. lost+found a.txt
# -> cat /a.txt: hello
# -> 5 more crash copies: a.txt before replay 0/5, after replay 5/5
# -> == part 2: 16 KiB file + fsync in each data mode
# -> mode       transactions  journal blocks  file data blocks as tags
# -> ordered    1             8               0 of 4
# -> writeback  1             8               0 of 4
# -> journal    1             12              4 of 4
# -> == part 3a: commit block zeroed (journal block 8 = fs block 23)
# -> kernel: EXT4-fs (loopN): recovery complete
# -> kernel: EXT4-fs (loopN): mounted filesystem <uuid> r/w with ordered data mode. Quota mode: none.
# -> mount exit 0, ls -A /: lost+found
# -> on disk now: / has lost+found, inode 12 not in use, needs_recovery clear, s_start 0
# -> e2fsck exit 0, / has lost+found, /lost+found has (empty)
# -> == part 3b: commit block byte 0x3b flipped (last byte of h_commit_nsec)
# -> kernel: JBD2: journal transaction 2 on loopN-8 is corrupt.
# -> kernel: EXT4-fs (loopN): error loading journal
# -> mount exit 32: mount(2) system call failed: Structure needs cleaning.
# -> on disk now: / has lost+found, inode 12 not in use, needs_recovery set, s_start 1
# -> e2fsck: Journal transaction 2 was corrupt, replay was aborted.
# -> e2fsck exit 0, / has lost+found, /lost+found has (empty)
# -> == part 3c: byte 0x800 of the copy of fs block 10 flipped (journal block 5 = fs block 20)
# -> kernel: JBD2: Invalid checksum recovering data block 10 in journal block 5
# -> kernel: JBD2: journal recovery failed
# -> kernel: EXT4-fs (loopN): error loading journal
# -> mount exit 32: cannot mount; probably corrupted filesystem on /dev/loopN.
# -> on disk now: / has lost+found, inode 12 marked in use, needs_recovery set, s_start 1
# -> e2fsck: JBD2: Invalid checksum recovering data block 10 in log
# -> e2fsck: Journal checksum error found in e.img
# -> e2fsck: Unattached inode 12
# -> e2fsck exit 1, / has lost+found, /lost+found has #12
# -> == part 4: s_start, s_sequence and needs_recovery in four disk states
# -> image                              s_start  s_sequence  needs_recovery  a.txt in /  e2fsck: recovering journal
# -> crash copy right after mount       0        1           set             no          yes
# -> crash copy after fsync (part 1)    1        2           set             no          yes
# -> crash copy after fsync+checkpoint  0        3           set             yes         yes
# -> after normal umount (part 1)       0        4           clear           yes         no
# -> == part 5: data=journal, a 4 KiB file whose first 4 bytes are c0 3b 39 98
# ->   FS block 2065 logged at journal block 8 (flags 0xb)
# -> fs block 2065 after umount starts with: c03b399845454545
```

</details>

Hình dưới vẽ transaction mà `logdump` in ra:

<p align="center">
  <img src="images/journal_transaction.svg" alt="Journal block 0 tới 8, là block 15 tới 23 của filesystem. Block 0 là superblock của journal với s_start 1 và s_sequence 2. Block 1 là descriptor của transaction 2 với 6 tag. Block 2 tới 7 là bản sao của block 25, 1, 41, 10, 0, 9. Block 8 là commit của transaction 2. Mũi tên từ mỗi bản sao xuống vị trí chính của nó: block 25 inode bitmap, block 1 GDT, block 41 bảng inode, block 10 thư mục gốc, block 0 superblock, block 9 block bitmap; checkpoint hay replay là ghi bản sao về vị trí chính. Bốn bước: ghi descriptor và bản sao; khi cả transaction đã nằm trong journal mới ghi commit; checkpoint về sau mới ghi về vị trí chính, mất điện trước đó thì replay làm lại; checkpoint xong thì s_start dời qua và vùng journal được dùng lại">
</p>

Ba block điều khiển, đọc từ dòng `xxd`:

<div align="center">

| Block | Offset | Trường | Giá trị | Ý nghĩa |
|:---|:---|:---|:---|:---|
| Superblock | `0x00` | `h_magic` | `c03b3998` | Magic của jbd2 ([jbd2.h dòng 112](https://github.com/torvalds/linux/blob/v6.8/include/linux/jbd2.h#L112)) |
| Superblock | `0x04` | `h_blocktype` | 4 | Superblock v2 |
| Superblock | `0x0C` | `s_blocksize` | `0x1000` = 4096 | Cỡ block của journal |
| Superblock | `0x10` | `s_maxlen` | `0x400` = 1024 | Journal 4 MiB chia block 4 KiB |
| Superblock | `0x14` | `s_first` | 1 | Block 0 là chính superblock, log bắt đầu từ block 1 |
| Superblock | `0x18` | `s_sequence` | 2 | Transaction đầu tiên còn trong log |
| Superblock | `0x1C` | `s_start` | 1 | Block đầu tiên của log còn phải replay, 0 là log không còn gì để replay |
| Superblock | `0x28` | `s_feature_incompat` | `0x12` | 64bit (`0x2`) và checksum v3 (`0x10`) ([jbd2.h dòng 282-285](https://github.com/torvalds/linux/blob/v6.8/include/linux/jbd2.h#L282-L285)) |
| Descriptor | `0x00` | header | `c03b3998` 1 2 | Magic, loại 1, transaction 2 |
| Descriptor | `0x0C` | `t_blocknr` | `0x19` = 25 | Vị trí chính của bản sao đầu tiên |
| Descriptor | `0x10` | `t_flags` | 0 | Tag đầu, có UUID theo sau |
| Descriptor | `0x14` | `t_blocknr_high` | 0 | 32 bit cao của số block |
| Descriptor | `0x18` | `t_checksum` | `72ca5405` | Checksum của bản sao mà tag chỉ tới |
| Descriptor | `0x1C` | UUID | 16 byte 0 | UUID của journal theo sau tag đầu |
| Commit | `0x00` | header | `c03b3998` 2 2 | Magic, loại 2, transaction 2 |
| Commit | `0x10` | `h_chksum[0]` | `e798bcef` | Checksum của block commit |
| Commit | `0x30` | `h_commit_sec` | `0x6b0d2744` | Thời điểm commit, giây từ 1970 |

</div>

- **Superblock của journal chỉ chỗ bắt đầu replay.** `s_start` khác 0 nghĩa là log còn transaction chưa checkpoint. Comment trong code nói nó bằng 0 khi và chỉ khi journal được umount sạch ([recovery.c dòng 296-300](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/recovery.c#L296-L300)), nhưng tài liệu ext4 ghi rõ điều đó không đúng ([journal.rst dòng 203-207](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/journal.rst?plain=1#L203-L207)). Phần 4 của lab cho thấy vì sao: ngay sau mount, và sau khi checkpoint hết log, `s_start` cũng là 0 trong khi filesystem vẫn đang mount. Dấu hiệu umount sạch là cờ `needs_recovery` của ext4 đã xoá (mục 8.2). Offset của các trường lấy từ [journal.rst dòng 183-207](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/journal.rst?plain=1#L183-L207).
- **Tag chỉ vị trí chính của từng bản sao.** Với checksum v3, mỗi tag dài 16 byte ([journal.rst dòng 375-406](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/journal.rst?plain=1#L375-L406)). Tag gồm số block ở vị trí chính chia hai nửa 32 bit, cờ, và checksum của bản sao. Sáu tag theo đúng thứ tự sáu bản sao ở journal block 2 tới 7. Cờ `0x2` nghĩa là cùng UUID với tag trước, nên không lặp lại UUID. Cờ `0xa` của tag cuối là `0x2` cộng `0x8`, tag cuối của descriptor ([jbd2.h dòng 217-220](https://github.com/torvalds/linux/blob/v6.8/include/linux/jbd2.h#L217-L220)).
- **UUID sau tag đầu toàn 0.** Tag đầu không có cờ `0x2`, nên 16 byte UUID theo sau nó. Kernel chép `j_uuid`, trường UUID của journal trong bộ nhớ, vào đó ([commit.c dòng 690-691](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/commit.c#L690-L691)). Với journal nằm trong filesystem, không chỗ nào trong `fs/jbd2` và `fs/ext4` gán `j_uuid`, nên trường này toàn 0. UUID mà mke2fs chép vào superblock của journal (mục 4.4) là trường khác, `s_uuid`.
- **Block commit mang checksum và thời điểm.** Với checksum v3, checksum nằm ở `h_chksum[0]` ([journal.rst dòng 616-621](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/journal.rst?plain=1#L616-L621)), nên hai byte `h_chksum_type` và `h_chksum_size` ở offset `0x0C` bằng 0. `h_commit_sec` là số giây big-endian 8 byte ([journal.rst dòng 625-628](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/journal.rst?plain=1#L625-L628)).
- **Block nào nhìn giống header thì được escape.** Có khi 4 byte đầu của một bản sao trùng magic `0xC03B3998`. Khi đó jbd2 ghi 0 vào 4 byte đó và đặt cờ escape `0x1` trong tag ([journal.rst dòng 514-516](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/journal.rst?plain=1#L514-L516)). Nhờ vậy lúc replay, không bản sao nào bị nhầm là block điều khiển. Phần 5 của lab ghi một file `data=journal` có 4 byte đầu đúng bằng magic: tag của bản sao có cờ `0xb`, tức escape `0x1` cộng `0x2` và `0x8`, còn block ở vị trí chính vẫn bắt đầu bằng magic.

Với checksum v3, jbd2 tính bốn loại checksum bằng crc32c thô, như ext4 (mục 4.1). Ba loại đầu bắt đầu từ seed là crc32c của `s_uuid` trong superblock của journal ([journal.c dòng 1492-1494](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/journal.c#L1492-L1494)):

$$
\begin{aligned}
\text{seed} &= \mathrm{crc32c}(\texttt{0xFFFFFFFF},\ \texttt{s\_uuid}) \\
\texttt{t\_checksum} &= \mathrm{crc32c}(\text{seed},\ \text{tid} \,\|\, \text{copy}) \\
\text{tail} &= \mathrm{crc32c}(\text{seed},\ \text{descriptor}) \\
\texttt{h\_chksum[0]} &= \mathrm{crc32c}(\text{seed},\ \text{commit}) \\
\texttt{s\_checksum} &= \mathrm{crc32c}(\texttt{0xFFFFFFFF},\ \text{journal superblock})
\end{aligned}
$$

Ở đây tid là số thứ tự transaction dạng 32 bit big-endian, copy là 4096 byte của bản sao đúng như nằm trong journal. Descriptor và commit được tính trọn block, với chính trường checksum coi như bằng 0. Superblock của journal chỉ tính 1024 byte, cũng với `s_checksum` bằng 0. Code tính tag ở [commit.c dòng 320-341](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/commit.c#L320-L341), đuôi descriptor ở [journal.c dòng 1026-1039](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/journal.c#L1026-L1039), commit ở [commit.c dòng 88-102](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/commit.c#L88-L102), superblock ở [journal.c dòng 118-129](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/journal.c#L118-L129). Replay kiểm lại tag, descriptor và commit ([recovery.c dòng 179-196](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/recovery.c#L179-L196), [dòng 428-464](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/recovery.c#L428-L464)).

Chương trình C++ dưới đây tính lại bốn loại checksum của transaction đầu trong journal, rồi so với giá trị lưu. Hàm `map` trong Output in block vật lý của journal block 0 tới 15 bằng `debugfs bmap`. Lần chạy đầu dùng bản chép lúc sự cố của phần 1, lần chạy sau dùng bản chép của phần 5.

<details>
<summary>Code</summary>

```cpp
// Recompute the jbd2 checksums (journal checksum v3) of the first
// transaction in an ext4 journal and compare them with the stored values:
// the journal superblock, every block tag, the descriptor tail and the
// commit block. Standard library only, with its own crc32c.
// The journal is a file (inode 8) and need not be contiguous, so the caller
// passes the fs block of journal block 0, 1, 2, ... (from debugfs bmap):
//   g++ -std=c++17 -O2 -Wall -Wextra jcsum.cpp -o jcsum
//   map() { for j in $(seq 0 15); do debugfs -R "bmap <8> $j" "$1" 2>/dev/null; done; }
//   ./jcsum hello.img $(map hello.img)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

using Block = std::vector<uint8_t>;

const uint32_t Magic = 0xc03b3998;
const uint32_t FlagEscape = 0x1, FlagSameUuid = 0x2, FlagLastTag = 0x8;
const uint32_t IncompatCsumV3 = 0x10;

// crc32c (Castagnoli, reflected polynomial 0x82f63b78) without the final
// inversion, like the kernel's crc32c shash update: crc in, crc out.
uint32_t crc32c(uint32_t crc, const uint8_t* p, size_t n) {
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++)
            crc = (crc & 1) ? (crc >> 1) ^ 0x82f63b78 : crc >> 1;
    }
    return crc;
}

uint32_t be32(const Block& b, size_t off) {
    return uint32_t(b[off]) << 24 | uint32_t(b[off + 1]) << 16 |
           uint32_t(b[off + 2]) << 8 | uint32_t(b[off + 3]);
}

void put_be32(Block& b, size_t off, uint32_t v) {
    for (int i = 0; i < 4; i++) b[off + i] = uint8_t(v >> (24 - 8 * i));
}

// Checksum of a whole block whose 4-byte checksum field at `off` counts as 0.
uint32_t csum_with_hole(uint32_t seed, Block b, size_t off, size_t len) {
    put_be32(b, off, 0);
    return crc32c(seed, b.data(), len);
}

struct Journal {
    std::ifstream img;
    std::vector<uint64_t> map;  // journal block -> fs block
    size_t bs = 4096;

    Block read(size_t jblock) {
        if (jblock >= map.size()) {
            std::fprintf(stderr, "need the fs block of journal block %zu\n", jblock);
            std::exit(1);
        }
        Block b(bs);
        img.seekg(map[jblock] * bs);
        img.read(reinterpret_cast<char*>(b.data()), bs);
        return b;
    }
};

const char* verdict(uint32_t stored, uint32_t computed) {
    return stored == computed ? "ok" : "MISMATCH";
}

void report(const std::string& block, const char* field, uint32_t stored, uint32_t computed) {
    std::printf("%-20s %-16s stored %08x  computed %08x  %s\n", block.c_str(), field, stored,
                computed, verdict(stored, computed));
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s image fsblock-of-jblock0 [fsblock-of-jblock1 ...]\n", argv[0]);
        return 1;
    }
    Journal j;
    j.img.open(argv[1], std::ios::binary);
    for (int i = 2; i < argc; i++) j.map.push_back(std::stoull(argv[i]));

    // Journal superblock: s_checksum at 0xfc covers the 1024-byte struct.
    Block sb = j.read(0);
    if (be32(sb, 0) != Magic || !(be32(sb, 0x28) & IncompatCsumV3)) {
        std::fprintf(stderr, "no jbd2 superblock with checksum v3\n");
        return 1;
    }
    uint32_t seed = crc32c(0xffffffff, &sb[0x30], 16);  // s_uuid
    uint32_t start = be32(sb, 0x1c), tid = be32(sb, 0x18);
    std::printf("s_start %u, s_sequence %u, seed = crc32c(~0, s_uuid) = %08x\n", start, tid, seed);
    uint32_t sb_csum = csum_with_hole(0xffffffff, sb, 0xfc, 1024);
    report("journal superblock", "s_checksum", be32(sb, 0xfc), sb_csum);

    // Descriptor block of transaction `tid`, then one 16-byte tag per copy.
    Block d = j.read(start);
    if (be32(d, 0) != Magic || be32(d, 4) != 1 || be32(d, 8) != tid) {
        std::fprintf(stderr, "no descriptor of transaction %u at journal block %u\n", tid, start);
        return 1;
    }
    std::printf("tag  home  jblock  flags  bytes 0-3  stored    computed\n");
    size_t off = 12, jblock = start + 1;
    for (int n = 1;; n++, jblock++) {
        uint64_t home = uint64_t(be32(d, off + 8)) << 32 | be32(d, off);
        uint32_t flags = be32(d, off + 4), stored = be32(d, off + 12);
        Block copy = j.read(jblock);
        uint8_t seq[4] = {uint8_t(tid >> 24), uint8_t(tid >> 16), uint8_t(tid >> 8), uint8_t(tid)};
        uint32_t c = crc32c(crc32c(seed, seq, 4), copy.data(), j.bs);
        std::printf("%-4d %-5llu %-7zu 0x%-4x %08x   %08x  %08x  %s\n", n, (unsigned long long)home,
                    jblock, flags, be32(copy, 0), stored, c, verdict(stored, c));
        if (flags & FlagEscape) {
            put_be32(copy, 0, Magic);
            uint32_t r = crc32c(crc32c(seed, seq, 4), copy.data(), j.bs);
            std::printf("     same copy with bytes 0-3 = c03b3998:      %08x  %s\n", r, verdict(stored, r));
        }
        off += 16;
        if (!(flags & FlagSameUuid)) off += 16;
        if (flags & FlagLastTag) break;
    }

    // Descriptor tail (last 4 bytes) and commit block h_chksum[0] (offset 0x10).
    uint32_t dt = csum_with_hole(seed, d, j.bs - 4, j.bs);
    report("descriptor jblock " + std::to_string(start), "tail t_checksum", be32(d, j.bs - 4), dt);
    Block cb = j.read(jblock + 1);
    if (be32(cb, 0) != Magic || be32(cb, 4) != 2 || be32(cb, 8) != tid) {
        std::fprintf(stderr, "no commit block of transaction %u at journal block %zu\n", tid, jblock + 1);
        return 1;
    }
    uint32_t cc = csum_with_hole(seed, cb, 0x10, j.bs);
    report("commit jblock " + std::to_string(jblock + 1), "h_chksum[0]", be32(cb, 0x10), cc);
    return 0;
}
```

</details>

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra jcsum.cpp -o jcsum
map() { for j in $(seq 0 15); do debugfs -R "bmap <8> $j" "$1" 2>/dev/null; done; }
./jcsum hello.img $(map hello.img)
# -> s_start 1, s_sequence 2, seed = crc32c(~0, s_uuid) = 50b68437
# -> journal superblock   s_checksum       stored cfc3b121  computed cfc3b121  ok
# -> tag  home  jblock  flags  bytes 0-3  stored    computed
# -> 1    25    2       0x0    ff0f0000   72ca5405  72ca5405  ok
# -> 2    1     3       0x2    09000000   6a099df7  6a099df7  ok
# -> 3    41    4       0x2    00000000   ad7ca7ca  ad7ca7ca  ok
# -> 4    10    5       0x2    02000000   0db0de8b  0db0de8b  ok
# -> 5    0     6       0x2    00000000   f539babe  f539babe  ok
# -> 6    9     7       0xa    ffffffff   ef804a12  ef804a12  ok
# -> descriptor jblock 1  tail t_checksum  stored 22ca6ff4  computed 22ca6ff4  ok
# -> commit jblock 8      h_chksum[0]      stored e798bcef  computed e798bcef  ok
./jcsum esc.img $(map esc.img)
# -> s_start 1, s_sequence 2, seed = crc32c(~0, s_uuid) = 051c1759
# -> journal superblock   s_checksum       stored 59f9d522  computed 59f9d522  ok
# -> tag  home  jblock  flags  bytes 0-3  stored    computed
# -> 1    25    2       0x0    ff0f0000   f7a7aa1d  f7a7aa1d  ok
# -> 2    1     3       0x2    09000000   2f9de285  2f9de285  ok
# -> 3    41    4       0x2    00000000   5c8f695c  5c8f695c  ok
# -> 4    10    5       0x2    02000000   13d34418  13d34418  ok
# -> 5    0     6       0x2    00000000   705444a6  705444a6  ok
# -> 6    9     7       0x2    ffffffff   6aedb40a  6aedb40a  ok
# -> 7    2065  8       0xb    00000000   f313110d  f313110d  ok
# ->      same copy with bytes 0-3 = c03b3998:      1379fd38  MISMATCH
# -> descriptor jblock 1  tail t_checksum  stored 5e254336  computed 5e254336  ok
# -> commit jblock 9      h_chksum[0]      stored b7f5e464  computed b7f5e464  ok
```

</details>

- **Cả bốn loại checksum khớp.** Seed khác nhau giữa hai image vì mỗi lần `mkfs` chọn một UUID ngẫu nhiên. `t_checksum` của tag 1 là `72ca5405` và `h_chksum[0]` là `e798bcef`, đúng các giá trị `xxd` in ra ở phần 1.
- **Checksum tính trên bản sao đã escape.** Ở bản chép của phần 5, 4 byte đầu của bản sao block 2065 trong journal là 0, và checksum chỉ khớp khi tính trên đúng các byte đó. Đặt lại magic vào 4 byte đầu thì checksum không khớp. Replay kiểm checksum trên bản sao trong journal, rồi mới đặt lại magic trước khi ghi về vị trí chính ([recovery.c dòng 691-694](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/recovery.c#L691-L694)).

Thứ tự ghi là điều làm journal đúng. Block commit chỉ được ghi khi cả transaction đã nằm trong journal, và chỉ sau đó các block mới được ghi về vị trí chính ([journal.rst dòng 583-586](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/journal.rst?plain=1#L583-L586)). Ghi về vị trí chính gọi là checkpoint. Checkpoint xong, phần đầu log được giải phóng và vùng journal được dùng lại. Khi log không còn gì, jbd2 ghi `s_start` bằng 0 ([journal.c dòng 1900-1918](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/journal.c#L1900-L1918)), như dòng `after fsync+checkpoint` ở phần 4.

Ở lab mục 2, transaction 3 chỉ chép lại block 41. Lúc cấp, ext4 đánh dấu extent của `a.txt` là chưa ghi (unwritten) ([inode.c dòng 2157-2158](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L2157-L2158)). Khi dữ liệu đã xuống đĩa, một workqueue đổi extent sang đã ghi ([page-io.c dòng 222-236](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/page-io.c#L222-L236)). Thay đổi đó sửa inode trong block 41, và rơi vào transaction 3 nếu transaction 2 đã bắt đầu commit.

### 8.2. Replay sau sự cố

`crash.img` có cờ `needs_recovery`, bit `0x4` của nhóm incompat ([super.rst dòng 632-633](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/super.rst?plain=1#L632-L633)). ext4 bật cờ này mỗi lần mount ghi được với journal ([super.c dòng 3124-3125](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L3124-L3125)). Nó chỉ xoá cờ khi umount sạch ([super.c dòng 1336-1339](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L1336-L1339)). Vì đây là bit incompat, driver hay công cụ không biết replay journal sẽ từ chối mount filesystem này (mục 9.2).

Lúc mount, kernel chỉ replay khi cờ `needs_recovery` bật và `s_start` của journal khác 0. Cờ đã xoá thì kernel bỏ những gì còn trong log mà không replay ([super.c dòng 6035-6036](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L6035-L6036), [recovery.c dòng 296-306](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/recovery.c#L296-L306)). `e2fsck` thì chạy recovery mỗi khi cờ bật ([unix.c dòng 1772-1791](https://github.com/tytso/e2fsprogs/blob/v1.46.5/e2fsck/unix.c#L1772-L1791)). Cột cuối của phần 4 cho thấy điều đó: hai bản chép có `s_start` bằng 0 vẫn làm `e2fsck` in `recovering journal`, nhưng không có gì để replay.

Trước replay, `debugfs` chỉ thấy `.`, `..` và `lost+found` trong `/`: block thư mục ở vị trí chính vẫn là nội dung trước khi tạo file. Bản mới chỉ có trong journal, cùng block commit của nó. Replay chạy ba lượt ([recovery.c dòng 281-284](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/recovery.c#L281-L284)):

1. Lượt đầu (`PASS_SCAN`) đi từ `s_start`, kiểm từng descriptor và block commit, tìm transaction cuối cùng có commit hợp lệ. Gặp block không mang magic, như commit chưa kịp ghi, thì quét dừng, và transaction đó coi như chưa xảy ra ([journal.rst dòng 73-76](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/journal.rst?plain=1#L73-L76)). Commit sai checksum cũng làm quét dừng, nhưng kernel coi đó là journal hỏng và trả lỗi ([recovery.c dòng 809-826](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/recovery.c#L809-L826), [journal.c dòng 2091-2095](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/journal.c#L2091-L2095)).
2. Lượt hai (`PASS_REVOKE`) gom các block thu hồi. Block bị thu hồi thì không được replay từ transaction cũ hơn ([journal.rst dòng 521-523](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/journal.rst?plain=1#L521-L523)).
3. Lượt ba (`PASS_REPLAY`) kiểm checksum của từng bản sao, rồi ghi bản sao về vị trí chính mà tag chỉ tới ([recovery.c dòng 502-505](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/recovery.c#L502-L505)). Bản sao sai checksum bị bỏ qua, các bản sao khác vẫn được ghi, và recovery trả lỗi ([recovery.c dòng 658-669](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/recovery.c#L658-L669)).

`e2fsck` dùng cùng thuật toán và in `recovering journal`. Sau replay, `a.txt` có mặt với nội dung `hello`. Qua 5 bản chép thêm, `a.txt` vắng trước replay ở cả 5 bản, và có mặt sau replay ở cả 5 bản. `e2fsck` còn sửa hai bộ đếm rồi trả 1, tức đã sửa lỗi: bản superblock trong journal mang bộ đếm cũ (mục 6.1). Nội dung `hello` đã nằm trong block dữ liệu của file từ trước replay, vì ở chế độ mặc định, dữ liệu được ghi xuống trước khi metadata được commit (mục 8.3).

Phần 3 của lab làm hỏng ba bản chép của `crash.img` theo ba cách, rồi cho kernel và `e2fsck` replay:

<div align="center">

| Chỗ hỏng | Kernel | `e2fsck` | `a.txt` sau đó |
|:---|:---|:---|:---|
| Block commit ghi 0 | Mount được, không replay gì | Không replay, trả 0 | Không có |
| Một byte trong commit | Báo transaction 2 hỏng, mount thất bại với `EUCLEAN` | Báo `replay was aborted`, trả 0 | Không có |
| Một byte trong bản sao của block 10 | Ghi 5 bản sao kia, mount thất bại với `EBADMSG` | Ghi 5 bản sao kia, nối inode 12 vào `lost+found`, trả 1 | Chỉ còn `/lost+found/#12` |

</div>

- **Commit ghi 0 giống hệt mất điện trước commit.** Block commit không còn magic, nên quét dừng ở đó và transaction 2 bị bỏ. Không ai báo lỗi.
- **Commit sai checksum làm kernel từ chối mount.** Quét dừng ở transaction 2 như ca trên, nhưng kernel nhớ transaction hỏng và trả `EUCLEAN`, tức `Structure needs cleaning` ([journal.c dòng 2091-2095](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/journal.c#L2091-L2095)). Code chỉ bỏ qua commit sai checksum khi `h_commit_sec` của nó cũ hơn transaction trước, điều không xảy ra được ở transaction đầu ([recovery.c dòng 809-826](https://github.com/torvalds/linux/blob/v6.8/fs/jbd2/recovery.c#L809-L826)). Đĩa không đổi và `needs_recovery` vẫn bật, nên lần mount sau cũng thất bại như vậy. `e2fsck` thì bỏ replay, xoá cờ, và trả 0.
- **Bản sao sai checksum làm replay chỉ xong một phần.** Kernel ghi 5 bản sao còn lại, bỏ bản sao của block 10, rồi trả `EBADMSG`. Inode 12 đã được ghi, nhưng entry `a.txt` trong block 10 thì không. `needs_recovery` vẫn bật, nên mỗi lần mount sau lại replay rồi thất bại. `e2fsck` cũng ghi 5 bản sao, rồi kiểm toàn bộ: inode 12 không có tên nào, nên nó được nối vào `lost+found` với tên `#12`.

### 8.3. Ba chế độ dữ liệu

Tuỳ chọn `data=` của ext4 quyết định dữ liệu của file có đi qua journal không. Phần 2 của lab ghi 16 KiB vào một file mới rồi `fsync`, ở cả ba chế độ:

<div align="center">

| Chế độ | Định nghĩa | Block journal | Block dữ liệu trong journal |
|:---|:---|---:|---:|
| `ordered` (mặc định) | Dữ liệu được ghi xuống trước khi metadata được commit ([ext4.rst dòng 177-179](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/ext4.rst?plain=1#L177-L179)) | 8 | 0 / 4 |
| `writeback` | Không giữ thứ tự, dữ liệu có thể xuống sau commit ([ext4.rst dòng 181-183](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/ext4.rst?plain=1#L181-L183)) | 8 | 0 / 4 |
| `journal` | Cả dữ liệu cũng ghi vào journal trước ([ext4.rst dòng 172-175](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/ext4.rst?plain=1#L172-L175)) | 12 | 4 / 4 |

</div>

- **8 block là một transaction metadata.** Descriptor, 6 bản sao như ở mục 8.1, và block commit. Với `data=journal`, 4 block dữ liệu của file được thêm vào cùng transaction, thành 12. Dữ liệu vì vậy được ghi hai lần: một lần vào journal, một lần về vị trí chính.
- **`ordered` và `writeback` giống nhau sau `fsync`.** `fsync` ghi và chờ dữ liệu của file trước khi chờ commit, ở mọi chế độ ([fsync.c dòng 158](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/fsync.c#L158)). Khác biệt chỉ lộ ra với dữ liệu chưa `fsync`. Ở chế độ `writeback`, sau sự cố và replay, file vừa ghi có thể chứa dữ liệu sai ([ext4.rst dòng 411-414](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/ext4.rst?plain=1#L411-L414)).
- **Journal chỉ bảo vệ những gì đã commit.** Transaction đang mở được commit chậm nhất sau 5 giây, mặc định của `commit=` ([ext4.rst dòng 185-187](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/ext4.rst?plain=1#L185-L187)), hay ngay khi có `fsync`. Thay đổi sau lần commit cuối thì chưa được bảo vệ: mất điện lúc đó có thể làm mất chúng, ở chế độ nào cũng vậy.

## 9. Mount

Mount gắn một filesystem vào một thư mục của cây thư mục chung. Từ đó, đường dẫn dưới thư mục ấy đi vào filesystem đó. Trước khi gắn, kernel phải biết loại filesystem, rồi driver của loại đó kiểm superblock. Với ext4, mount còn là lúc journal được replay.

### 9.1. Nhận diện loại filesystem

Không có `-t`, `mount` nhờ libblkid đoán loại filesystem. Không nhận ra loại nào thì nó thử lần lượt các loại ghi trong `/etc/filesystems`, hay `/proc/filesystems` ([mount(8), tuỳ chọn `-t, --types`](https://manpages.ubuntu.com/manpages/jammy/en/man8/mount.8.html)). libblkid nhận ra một loại nhờ chữ ký (magic) ở offset cố định. Lab dưới đây tạo một image cho mỗi loại, rồi xoá chữ ký bằng `wipefs` để in đúng offset và byte mà libblkid dựa vào ([wipefs(8), tuỳ chọn `-a, --all`](https://manpages.ubuntu.com/manpages/jammy/en/man8/wipefs.8.html)).

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows that blkid recognises a filesystem by a magic value at a fixed
# offset: for each mkfs it prints the TYPE blkid finds, then erases the
# signatures with wipefs, which prints the offset and bytes it erased, and
# probes again. Needs no root and no mount; run it in a container:
#   docker run --rm -v "$PWD:/work" ubuntu:22.04 bash /work/sig.sh
set -u -o pipefail
export LC_ALL=C
apt-get -qq update && DEBIAN_FRONTEND=noninteractive apt-get -qq install -y \
    --no-install-recommends dosfstools exfatprogs ntfs-3g squashfs-tools \
    xfsprogs btrfs-progs >/dev/null 2>&1
cd "$(mktemp -d)"

# Create one image per filesystem; the name of the image is the mkfs used.
make_images() {
    local t
    for t in ext4 vfat exfat ntfs xfs btrfs; do truncate -s 320M "$t.img"; done
    mkfs.ext4 -q -F ext4.img
    mkfs.vfat -F 32 vfat.img >/dev/null
    mkfs.exfat exfat.img >/dev/null
    mkfs.ntfs -F -Q ntfs.img >/dev/null 2>&1
    mkfs.xfs -q xfs.img
    mkfs.btrfs -q btrfs.img >/dev/null 2>&1
    mkdir dir && echo hello > dir/f
    mksquashfs dir squashfs.img -quiet >/dev/null
}

# TYPE found by a low-level probe of the image, "-" when there is none.
fstype() {
    local t
    t=$(blkid -p -o value -s TYPE "$1")
    echo "${t:--}"
}

# Turn "53 ef" into the bytes as text, "." for a byte that is not printable.
as_text() { printf "$(sed 's/\([0-9a-f]\{2\}\) */\\x\1/g' <<< "$1")" | tr -c '[:print:]' '.'; }

make_images
echo "== blkid TYPE, then every signature wipefs --all erases"
printf '%-12s %-8s %-8s %-23s %-10s %s\n' image blkid offset bytes text after
for t in ext4 vfat exfat ntfs squashfs xfs btrfs; do
    before=$(fstype "$t.img")
    # wipefs line: "<img>: 2 bytes were erased at offset 0x00000438 (ext4): 53 ef"
    erased=$(wipefs --all "$t.img" 2>/dev/null | sed -E 's/.*offset 0x0*([0-9a-f]+) .*\): (.*)/\1|\2/')
    after=$(fstype "$t.img")
    while IFS='|' read -r off bytes; do
        printf '%-12s %-8s %-8s %-23s %-10s %s\n' "$t.img" "$before" "0x$off" "$bytes" \
            "\"$(as_text "$bytes")\"" "$after"
    done <<< "$erased"
done
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm -v "$PWD:/work" ubuntu:22.04 bash /work/sig.sh
# -> == blkid TYPE, then every signature wipefs --all erases
# -> image        blkid    offset   bytes                   text       after
# -> ext4.img     ext4     0x438    53 ef                   "S."       -
# -> vfat.img     vfat     0x52     46 41 54 33 32 20 20 20 "FAT32   " -
# -> vfat.img     vfat     0x0      eb                      "."        -
# -> vfat.img     vfat     0x1fe    55 aa                   "U."       -
# -> exfat.img    exfat    0x3      45 58 46 41 54 20 20 20 "EXFAT   " -
# -> ntfs.img     ntfs     0x3      4e 54 46 53 20 20 20 20 "NTFS    " -
# -> squashfs.img squashfs 0x0      68 73 71 73             "hsqs"     -
# -> xfs.img      xfs      0x0      58 46 53 42             "XFSB"     -
# -> btrfs.img    btrfs    0x10040  5f 42 48 52 66 53 5f 4d "_BHRfS_M" -
```

</details>

Chương trình thứ hai đi qua các bước kiểm của ext4 ở mục 9.2 và mục 9.4, mỗi ca trên một bản chép mới của image. Các ca lần lượt xoá magic, bật một bit lạ trong từng nhóm tính năng, làm sai checksum của superblock và của một descriptor, rồi thử umount khi một file đang mở. Ca (h) chép boot sector của một ổ FAT32 vào đầu image ext4.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows what happens between "mount" and a usable filesystem: mount finds
# the type with blkid, the ext4 driver checks the superblock magic, the
# feature bits and the checksums of the superblock and the group
# descriptors, and umount refuses while a file is open, while a lazy umount
# (-l) only removes the name and the filesystem stays alive until the last
# file is closed. Needs root for mount and losetup; run it in a container:
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/mount.sh
set -u -o pipefail
export LC_ALL=C
apt-get -qq update && DEBIAN_FRONTEND=noninteractive apt-get -qq install -y \
    --no-install-recommends psmisc dosfstools >/dev/null 2>&1
cd /work
mnt=/mnt/i
mkdir -p "$mnt"
dev=""
holder=""

cleanup() {
    [[ -n $holder ]] && kill "$holder" 2>/dev/null
    umount "$mnt" 2>/dev/null
    [[ -n $dev ]] && losetup -d "$dev"
    rm -f base.img case.img fat.img fsck.txt
}
trap cleanup EXIT

# Attach case.img to a free loop device and set $dev.
attach() {
    dev=$(losetup --find --show case.img) || exit 1
    [[ $dev =~ ^/dev/loop[0-9]+$ ]] || { echo "bad loop name"; exit 1; }
}

detach() { losetup -d "$dev" && dev=""; }

# Hide what changes between runs: the loop number and the filesystem UUID.
hide() { sed -E 's#(/dev/)?loop[0-9]+#<loop>#g; s#[0-9a-f-]{36}#<uuid>#g'; }

# Write a unique marker into the kernel log; klines prints the lines about
# this loop device logged after it.
mark() { marker="lab-I $(date +%s%N)"; echo "$marker" > /dev/kmsg; }
klines() {
    local lines
    lines=$(dmesg --notime | sed -n "/$marker/,\$p" | grep -w "${dev#/dev/}" | hide)
    sed 's/^/kernel: /' <<< "${lines:-(no line)}"
}

# Run a command, print its messages (or "ok") without the varying parts.
try() {
    local out
    if out=$("$@" 2>&1); then echo "${out:-ok}"; else echo "${out:-exit $?}"; fi | hide
}

# Like try, but a failing command also prints its exit code.
tryrc() {
    local out rc=0
    out=$("$@" 2>&1) || rc=$?
    if ((rc == 0)); then echo "${out:-ok}"; else echo "exit $rc, $out"; fi | hide
}

fstype() { local t; t=$(blkid -p -o value -s TYPE case.img); echo "${t:--}"; }

# Read a 32-bit little-endian superblock field at byte offset $1 of case.img.
sb32() { printf '0x%x' "$(od -An -tu4 -j $(($1)) -N4 case.img)"; }

# Read and write a 16-bit little-endian value at byte offset $1 of case.img.
get16() { od -An -tu2 -j $(($1)) -N2 case.img | tr -d ' '; }
put16() {
    printf "$(printf '\\x%02x\\x%02x' $(($2 & 255)) $(($2 >> 8)))" |
        dd of=case.img bs=1 seek=$(($1)) conv=notrunc status=none
}

# One line of "dumpe2fs -h" output, e.g. field "Block size".
sbfield() { dumpe2fs -h case.img 2>/dev/null | sed -n "s/^$1: *//p"; }

features() { dumpe2fs -h "$1" 2>/dev/null | sed -n 's/^Filesystem features: *//p'; }

truncate -s 64M base.img
mkfs.ext4 -q -F base.img

echo "== intact image"
cp base.img case.img && attach
echo "blkid -p TYPE:       $(fstype)"
echo "mount (no -t):       $(try mount "$dev" "$mnt"), type $(findmnt -n -o FSTYPE "$mnt")"
umount "$mnt" && detach

echo "== (a) magic at 0x438 zeroed"
cp base.img case.img
printf '\0\0' | dd of=case.img bs=1 seek=$((0x438)) conv=notrunc status=none
attach
echo "blkid -p TYPE:       $(fstype)"
echo "types mount tries:   $(grep -v nodev /proc/filesystems | xargs)"
mark
echo "mount (no -t):       $(try mount "$dev" "$mnt")"
klines
mark
echo "mount -t ext4:       $(try mount -t ext4 "$dev" "$mnt")"
klines
detach

echo "== (b) unsupported incompat bit 0x1000 (dirdata)"
cp base.img case.img
old=$(sb32 0x460)
debugfs -w -R "ssv feature_incompat $((old | 0x1000))" case.img 2>/dev/null
echo "feature_incompat:    $old -> $(sb32 0x460)"
echo "blkid -p TYPE:       $(fstype)"
e2fsck -n case.img > fsck.txt 2>&1
echo "e2fsck -n:           exit $?, $(grep -h unsupported fsck.txt)"
attach
mark
echo "mount -t ext4:       $(try mount -t ext4 "$dev" "$mnt")"
klines
detach

echo "== (c) unknown ro_compat bit 0x80"
cp base.img case.img
old=$(sb32 0x464)
debugfs -w -R "ssv feature_ro_compat $((old | 0x80))" case.img 2>/dev/null
echo "feature_ro_compat:   $old -> $(sb32 0x464)"
attach
mark
echo "mount -t ext4 (rw):  $(try mount -t ext4 "$dev" "$mnt")"
klines
mark
echo "mount -t ext4 -o ro: $(try mount -t ext4 -o ro "$dev" "$mnt")"
klines
umount "$mnt" && detach

echo "== (d) unknown compat bit 0x80"
cp base.img case.img
old=$(sb32 0x45c)
debugfs -w -R "ssv feature_compat $((old | 0x80))" case.img 2>/dev/null
echo "feature_compat:      $old -> $(sb32 0x45c)"
attach
mark
echo "mount -t ext4 (rw):  $(try mount -t ext4 "$dev" "$mnt")"
klines
echo "write a file:        $(try cp /etc/hostname "$mnt/f")"
umount "$mnt" && detach
echo "after umount:        feature_compat $(sb32 0x45c)"
e2fsck -fn case.img > fsck.txt 2>&1
echo "e2fsck -fn:          exit $?, $(grep -h unsupported fsck.txt)"

echo "== (e) one byte of the label changed, s_checksum left as it was"
cp base.img case.img
printf 'X' | dd of=case.img bs=1 seek=$((0x478)) conv=notrunc status=none
echo "dumpe2fs -h:         $(dumpe2fs -h case.img 2>&1 >/dev/null | grep -v '^dumpe2fs [0-9]' | head -n 1)"
attach
mark
echo "mount -t ext4:       $(tryrc mount -t ext4 "$dev" "$mnt")"
klines
detach

echo "== (f) free count of group 3 changed, bg_checksum left as it was"
# The 64 MiB base image has one block group; -g 4096 gives it four. The
# checksums are seeded with the UUID, so a fixed UUID keeps them the same.
rm -f case.img && truncate -s 64M case.img
mkfs.ext4 -q -F -g 4096 -U 11111111-2222-3333-4444-555555555555 case.img
bs=$(sbfield "Block size")
gd=$(( ($(sbfield "First block") + 1) * bs + 3 * $(sbfield "Group descriptor size") ))
free=$(get16 $((gd + 0xc)))
put16 $((gd + 0xc)) $((free - 1))
printf 'descriptor 3 at:     0x%x, free blocks %d -> %d, bg_checksum %d\n' \
    "$gd" "$free" "$(get16 $((gd + 0xc)))" "$(get16 $((gd + 0x1e)))"
e2fsck -fn case.img > fsck.txt 2>&1
echo "e2fsck -fn:          $(grep -h 'descriptor 3 checksum' fsck.txt)"
attach
mark
echo "mount -t ext4 (rw):  $(tryrc mount -t ext4 "$dev" "$mnt")"
klines
mark
echo "mount -t ext4 -o ro: $(tryrc mount -t ext4 -o ro "$dev" "$mnt")"
klines
mark
echo "mount -o remount,rw: $(tryrc mount -o remount,rw "$mnt")"
klines
umount "$mnt" && detach

echo "== (h) ext4 image that also carries a FAT32 boot sector"
cp base.img case.img
printf 'FAT32   ' | dd of=case.img bs=1 seek=$((0x52)) conv=notrunc status=none
printf '\x55\xaa' | dd of=case.img bs=1 seek=$((0x1fe)) conv=notrunc status=none
echo "magic only, blkid:   $(tryrc blkid -p -s TYPE -s PTTYPE case.img)"
truncate -s 64M fat.img
mkfs.vfat -F 32 fat.img >/dev/null
dd if=fat.img of=case.img bs=512 count=1 conv=notrunc status=none
echo "whole boot sector:   $(tryrc blkid -p -s TYPE case.img)"
attach
echo "mount (no -t):       $(tryrc mount "$dev" "$mnt")"
echo "mount -t ext4:       $(tryrc mount -t ext4 "$dev" "$mnt")"
umount "$mnt" && detach

# Print whether the mount has a name, whether the ext4 superblock is alive
# (it has a /sys/fs/ext4/<dev> directory) and the needs_recovery flag.
state() {
    local name=no alive=no
    grep -q "^$dev " /proc/mounts && name=yes
    [[ -d /sys/fs/ext4/${dev#/dev/} ]] && alive=yes
    echo "in /proc/mounts: $name, /sys/fs/ext4/<loop>: $alive," \
        "needs_recovery: $(features "$dev" | grep -c needs_recovery)"
}

echo "== busy umount"
cp base.img case.img && attach
mount -t ext4 "$dev" "$mnt"
echo hello > "$mnt/f"
sleep 300 < "$mnt/f" &
holder=$!
echo "umount:              $(try umount "$mnt")"
echo "fuser -m holders:    $(for p in $(fuser -m "$mnt" 2>/dev/null); do cat "/proc/$p/comm"; done)"
mark
echo "umount -l:           $(try umount -l "$mnt")"
state
echo "holder reads fd 0:   $(cat "/proc/$holder/fd/0")"
klines
mark
kill "$holder"
{ wait "$holder"; } 2>/dev/null
holder=""
echo "-- holder killed"
state
klines
echo "losetup -d:          $(try losetup -d "$dev")"
dev=""
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/mount.sh
# -> == intact image
# -> blkid -p TYPE:       ext4
# -> mount (no -t):       ok, type ext4
# -> == (a) magic at 0x438 zeroed
# -> blkid -p TYPE:       -
# -> types mount tries:   ext3 ext2 ext4 squashfs vfat fuseblk exfat ntfs ntfs3
# -> mount (no -t):       mount: /mnt/i: wrong fs type, bad option, bad superblock on <loop>, missing codepage or helper program, or other error.
# -> kernel: exFAT-fs (<loop>): invalid boot record signature
# -> kernel: exFAT-fs (<loop>): failed to read boot sector
# -> kernel: exFAT-fs (<loop>): failed to recognize exfat type
# -> kernel: ntfs3: <loop>: Primary boot signature is not NTFS.
# -> kernel: ntfs3: <loop>: try to read out of volume at offset 0x3fffe00
# -> mount -t ext4:       mount: /mnt/i: wrong fs type, bad option, bad superblock on <loop>, missing codepage or helper program, or other error.
# -> kernel: EXT4-fs (<loop>): VFS: Can't find ext4 filesystem
# -> == (b) unsupported incompat bit 0x1000 (dirdata)
# -> feature_incompat:    0x2c2 -> 0x12c2
# -> blkid -p TYPE:       ext4
# -> e2fsck -n:           exit 8, case.img has unsupported feature(s): dirdata
# -> mount -t ext4:       mount: /mnt/i: wrong fs type, bad option, bad superblock on <loop>, missing codepage or helper program, or other error.
# -> kernel: EXT4-fs (<loop>): Couldn't mount because of unsupported optional features (1000)
# -> == (c) unknown ro_compat bit 0x80
# -> feature_ro_compat:   0x46b -> 0x4eb
# -> mount -t ext4 (rw):  mount: /mnt/i: wrong fs type, bad option, bad superblock on <loop>, missing codepage or helper program, or other error.
# -> kernel: EXT4-fs (<loop>): couldn't mount RDWR because of unsupported optional features (80)
# -> mount -t ext4 -o ro: ok
# -> kernel: EXT4-fs (<loop>): mounted filesystem <uuid> ro with ordered data mode. Quota mode: none.
# -> == (d) unknown compat bit 0x80
# -> feature_compat:      0x3c -> 0xbc
# -> mount -t ext4 (rw):  ok
# -> kernel: EXT4-fs (<loop>): mounted filesystem <uuid> r/w with ordered data mode. Quota mode: none.
# -> write a file:        ok
# -> after umount:        feature_compat 0xbc
# -> e2fsck -fn:          exit 12, case.img has unsupported feature(s): FEATURE_C7
# -> == (e) one byte of the label changed, s_checksum left as it was
# -> dumpe2fs -h:         dumpe2fs: Superblock checksum does not match superblock while trying to open case.img
# -> mount -t ext4:       exit 32, mount: /mnt/i: cannot mount; probably corrupted filesystem on <loop>.
# -> kernel: EXT4-fs (<loop>): VFS: Found ext4 filesystem with invalid superblock checksum.  Run e2fsck?
# -> == (f) free count of group 3 changed, bg_checksum left as it was
# -> descriptor 3 at:     0x10c0, free blocks 4031 -> 4030, bg_checksum 4898
# -> e2fsck -fn:          Group descriptor 3 checksum is 0x1322, should be 0xe788.  IGNORED.
# -> mount -t ext4 (rw):  exit 32, mount: /mnt/i: mount(2) system call failed: Structure needs cleaning.
# -> kernel: EXT4-fs (<loop>): ext4_check_descriptors: Checksum for group 3 failed (59272!=4898)
# -> kernel: EXT4-fs (<loop>): group descriptors corrupted!
# -> mount -t ext4 -o ro: ok
# -> kernel: EXT4-fs (<loop>): ext4_check_descriptors: Checksum for group 3 failed (59272!=4898)
# -> kernel: EXT4-fs (<loop>): mounted filesystem <uuid> ro with ordered data mode. Quota mode: none.
# -> mount -o remount,rw: exit 32, mount: /mnt/i: cannot mount; probably corrupted filesystem on <loop>.
# -> kernel: EXT4-fs (<loop>): ext4_remount: Checksum for group 3 failed (59272!=4898)
# -> == (h) ext4 image that also carries a FAT32 boot sector
# -> magic only, blkid:   case.img: TYPE="ext4" PTTYPE="dos"
# -> whole boot sector:   exit 8, blkid: case.img: ambivalent result (probably more filesystems on the device, use wipefs(8) to see more details)
# -> mount (no -t):       exit 1, mount: /mnt/i: more filesystems detected on <loop>; use -t <type> or wipefs(8).
# -> mount -t ext4:       ok
# -> == busy umount
# -> umount:              umount: /mnt/i: target is busy.
# -> fuser -m holders:    sleep
# -> umount -l:           ok
# -> in /proc/mounts: no, /sys/fs/ext4/<loop>: yes, needs_recovery: 1
# -> holder reads fd 0:   hello
# -> kernel: (no line)
# -> -- holder killed
# -> in /proc/mounts: no, /sys/fs/ext4/<loop>: no, needs_recovery: 0
# -> kernel: EXT4-fs (<loop>): unmounting filesystem <uuid>.
# -> losetup -d:          ok
```

</details>

- **ext4: hai byte ở `0x438`.** Đó là byte 1024 cộng `0x38`, trường `s_magic` của superblock (mục 4.1), lưu little-endian nên `0xEF53` thành `53 ef`.
- **FAT32: chuỗi ở offset 82 và hai byte cuối sector 0.** `FAT32` cộng 3 dấu cách nằm ở trường `BS_FilSysType` ([fatgen103](https://download.microsoft.com/download/1/6/1/161ba512-40e2-4cc9-843a-923143f3456c/fatgen103.doc), bảng của boot sector FAT32). Sector 0 phải kết thúc bằng `55 aa` (cùng tài liệu). Byte `eb` ở offset 0 là lệnh nhảy x86 mở đầu boot sector (trường `BS_jmpBoot`, cùng tài liệu).
- **exFAT và NTFS: tên ở offset 3.** Cả hai ghi tên filesystem ở offset 3. Với exFAT, đó là trường `FileSystemName` 8 byte, đứng sau lệnh nhảy 3 byte `JumpBoot` ([exFAT spec mục 3.1.1 và 3.1.2](https://learn.microsoft.com/en-us/windows/win32/fileio/exfat-specification#311-jumpboot-field)).
- **squashfs, XFS và Btrfs.** squashfs bắt đầu bằng `hsqs`, tức số `0x73717368` lưu little-endian, cũng là giá trị `statfs` trả về cho squashfs ([magic.h dòng 20](https://github.com/torvalds/linux/blob/v6.8/include/uapi/linux/magic.h#L20)). XFS bắt đầu bằng `XFSB` ([xfs.c dòng 187](https://github.com/util-linux/util-linux/blob/v2.37.2/libblkid/src/superblocks/xfs.c#L187)). Magic `_BHRfS_M` của Btrfs nằm ở `0x10040`: libblkid tìm nó ở offset `0x40` của superblock Btrfs, bắt đầu ở 64 KiB ([btrfs.c dòng 90](https://github.com/util-linux/util-linux/blob/v2.37.2/libblkid/src/superblocks/btrfs.c#L90)).
- **Không có chữ ký thì không có loại.** Khi chữ ký ext4 bị xoá, `blkid -p` không ra gì. `mount` không `-t` thử lần lượt từng loại kernel đang có, và gọi mount với cờ `MS_SILENT` cho mỗi lần thử ([context_mount.c dòng 806-807](https://github.com/util-linux/util-linux/blob/v2.37.2/libmount/src/context_mount.c#L806-L807)). Driver ext4, vfat và squashfs chỉ ghi log khi không có cờ đó, nên im lặng ([ext4/super.c dòng 5217](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L5217), [fat/inode.c dòng 1489-1494](https://github.com/torvalds/linux/blob/v6.8/fs/fat/inode.c#L1489-L1494), [squashfs/super.c dòng 229-231](https://github.com/torvalds/linux/blob/v6.8/fs/squashfs/super.c#L229-L231)). exFAT và ntfs3 không xét cờ này, nên vẫn ghi log từ chối ([exfat/super.c dòng 432-435](https://github.com/torvalds/linux/blob/v6.8/fs/exfat/super.c#L432-L435), [ntfs3/super.c dòng 77-96](https://github.com/torvalds/linux/blob/v6.8/fs/ntfs3/super.c#L77-L96)). `mount -t ext4` không đặt `MS_SILENT`, nên ext4 in `VFS: Can't find ext4 filesystem` ([super.c dòng 5059-5061](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L5059-L5061)).
- **Offset `0x3fffe00` của ntfs3.** Không thấy boot sector NTFS ở sector 0, ntfs3 thử boot sector dự phòng ở sector 512 byte cuối của image 64 MiB: `0x4000000` trừ `0x200` là `0x3fffe00` ([ntfs3/super.c dòng 1125-1139](https://github.com/torvalds/linux/blob/v6.8/fs/ntfs3/super.c#L1125-L1139)). Sector đó vẫn nằm trong image. ntfs3 từ chối vì so số sector 512 byte với số block 4 KiB của volume ([ntfs3/super.c dòng 886](https://github.com/torvalds/linux/blob/v6.8/fs/ntfs3/super.c#L886), [fsntfs.c dòng 1018-1022](https://github.com/torvalds/linux/blob/v6.8/fs/ntfs3/fsntfs.c#L1018-L1022)).
- **Hai chữ ký trên một ổ thì `mount` không đoán.** Ca (h) chép 512 byte đầu của một image FAT32 thật vào đầu image ext4, phần ext4 với block 4 KiB không dùng. Cả vfat lẫn ext4 đều khớp, nên `blkid -p` báo `ambivalent result` và trả 8 ([superblocks.c dòng 462-505](https://github.com/util-linux/util-linux/blob/v2.37.2/libblkid/src/superblocks/superblocks.c#L462-L505)). `mount` không `-t` từ chối với `more filesystems detected` ([context.c dòng 2011-2014](https://github.com/util-linux/util-linux/blob/v2.37.2/libmount/src/context.c#L2011-L2014)), còn `mount -t ext4` vẫn chạy. Chỉ ghi magic `FAT32` và `55 aa` thì chưa đủ, vì vfat còn kiểm các trường khác của boot sector ([vfat.c dòng 216-218](https://github.com/util-linux/util-linux/blob/v2.37.2/libblkid/src/superblocks/vfat.c#L216-L218)).

### 9.2. Kiểm tra superblock

Lúc mount, ext4 kiểm superblock trước khi dùng nó. Magic phải là `0xEF53`. Cỡ block phải hợp lệ (mục 3). Checksum của superblock phải khớp (mục 4.1). Bit tính năng trong nhóm incompat, và trong nhóm ro_compat khi mount ghi được, phải là bit kernel hiểu ([super.c dòng 3603-3637](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L3603-L3637)). Sau đó kernel kiểm checksum của từng descriptor (mục 4.2). Chương trình thứ hai ở mục 9.1 chạy từng bước kiểm này:

- **Bit compat lạ: mount bình thường.** Bit `0x80` không được định nghĩa trong kernel 6.8 ([ext4.h dòng 2000-2016](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4.h#L2000-L2016)). Kernel không xét bit compat, nên vẫn mount ghi được, ghi file được, và giữ nguyên bit đó khi umount. `e2fsck -fn` thì từ chối với `unsupported feature(s): FEATURE_C7` và trả 12, tức 8 (lỗi vận hành) cộng 4 (còn lỗi chưa sửa) ([unix.c dòng 1810-1834](https://github.com/tytso/e2fsprogs/blob/v1.46.5/e2fsck/unix.c#L1810-L1834), [e2fsck.h dòng 83-90](https://github.com/tytso/e2fsprogs/blob/v1.46.5/e2fsck/e2fsck.h#L83-L90)).

- **Bit incompat lạ: không mount.** Bit `0x1000` là tính năng `dirdata`. Kernel 6.8 có định nghĩa nó ([ext4.h dòng 2050](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4.h#L2050)), nhưng không đưa vào danh sách tính năng hỗ trợ ([ext4.h dòng 2173-2185](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4.h#L2173-L2185)). Kernel báo `Couldn't mount because of unsupported optional features (1000)`. `e2fsck -n` cũng từ chối, trả 8 và nêu tên `dirdata`.
- **Bit ro_compat lạ: chỉ mount đọc.** Bit `0x80` không có trong danh sách ro_compat của kernel 6.8 ([ext4.h dòng 2018-2038](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4.h#L2018-L2038)). Mount ghi được thì báo `couldn't mount RDWR because of unsupported optional features (80)`, còn `-o ro` thì mount bình thường. Đây đúng là quy tắc ở mục 4.1: kernel không hiểu một tính năng ro_compat vẫn đọc được, chỉ không được ghi.
- **Checksum superblock sai: không mount.** Lab đổi một byte của nhãn mà không tính lại checksum. `dumpe2fs` báo checksum không khớp. Kernel in `Found ext4 filesystem with invalid superblock checksum` và trả `EBADMSG` ([super.c dòng 4638-4643](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L4638-L4643)), và `mount` in thông báo đó thành `cannot mount; probably corrupted filesystem`.
- **Checksum descriptor sai: chỉ mount đọc.** Image của ca này có 4 group (`mkfs -g 4096`). Lab giảm bộ đếm block trống của group 3 đi 1 mà không tính lại `bg_checksum`. `e2fsck -fn` tính ra `0xe788`, khác `0x1322` đang lưu. Kernel in đúng hai số đó dạng thập phân, 59272 và 4898, rồi từ chối mount ghi được với `EUCLEAN` ([super.c dòng 3387-3396](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L3387-L3396), [dòng 4891-4894](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L4891-L4894)). Mount `ro` thì chỉ ghi log rồi chạy tiếp, nhưng `remount,rw` bị từ chối cho tới khi `e2fsck` sửa descriptor ([super.c dòng 6584-6606](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L6584-L6606)).

Nhờ ba nhóm bit này, một tính năng mới không làm kernel cũ ghi hỏng filesystem. Kernel cũ hoặc từ chối mount, hoặc chỉ mount đọc, hoặc bỏ qua tính năng compat, loại tính năng mà bỏ qua cũng không hỏng gì.

### 9.3. Mount read-only và journal

Kernel replay journal ngay trong lúc mount. Tài liệu ext4 ghi rõ: ext4 replay journal, tức có ghi lên partition, kể cả khi mount `ro` ([ext4.rst dòng 144-147](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/ext4.rst?plain=1#L144-L147)). man page của `mount` nói cùng điều đó ([mount(8), tuỳ chọn `-r, --read-only`](https://manpages.ubuntu.com/manpages/jammy/en/man8/mount.8.html)). Lab dưới đây làm một bản `crash.img` như ở mục 8.1, rồi mount bốn bản chép của nó theo bốn cách. Hai ca cuối dùng một image khác, có một file bị xoá trong lúc vẫn đang mở. Lab so sha256 của image trước và sau mỗi lần mount.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Show that "mount -o ro" can still write to an ext4 device.
#   crash:  make a 64 MiB ext4 image, mount it, create a.txt, fsync it and
#           copy the backing file at once: the copy is a crash state whose
#           journal is not yet checkpointed (needs_recovery is set)
#   case 1: mount a copy with -o ro: the kernel replays the journal and
#           writes the image; list the 4 KiB blocks that changed and their role
#   case 2: mount a copy with -o ro,noload: no replay, no write
#   case 3: attach a copy as a read-only loop device and mount -o ro:
#           the kernel refuses to mount
#   case 4: read-only loop device and mount -o ro,noload: mounts, no write
#   orphan: a second image where a file is unlinked while still open, then
#           frozen and copied: the journal is clean but the superblock lists
#           an orphan inode
#   case 5: mount the orphan copy -o ro,noload: ext4 still frees the orphan
#   case 6: the same on a read-only loop device: the cleanup is skipped
# Kernel lines are those of this run's loop device, printed as loopN.
# Mounting needs root, so run it in a privileged container, from the
# directory that holds this script:
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/ro.sh
set -u
export LC_ALL=C
cd /work

loop=""
trap 'umount /mnt 2>/dev/null; [ -n "$loop" ] && losetup -d "$loop"' EXIT

attach() {
  loop=$(losetup --find --show "$@")
  if [[ ! $loop =~ ^/dev/loop[0-9]+$ ]]; then
    echo "unexpected loop device: $loop"
    exit 1
  fi
  name=${loop#/dev/}
  tag="ro.sh $name $(date +%s%N)"
  echo "$tag" > /dev/kmsg
}

detach() {
  umount /mnt 2>/dev/null
  losetup -d "$loop"
  loop=""
}

# Kernel lines of this loop device since attach(), without unmount lines.
kernel_lines() {
  dmesg --notime | sed -n "/$tag/,\$p" | grep "EXT4-fs ($name)" |
    grep -v unmounting | sed -e "s/$name/loopN/" -e 's/ [0-9a-f-]\{36\} / <uuid> /'
}

short_hash() {
  sha256sum "$1" | cut -c1-16
}

# Numbers of the 4 KiB blocks where images $1 and $2 differ.
changed_blocks() {
  cmp -l "$1" "$2" | awk '{ print int(($1 - 1) / 4096) }' | uniq
}

# Inode numbers whose bytes differ inside inode table block $1.
changed_inodes() {
  local first=$(( ($1 - itable_start) * 4096 / inode_size + 1 ))
  cmp -l crash.img c1.img | awk -v b="$1" -v s="$inode_size" -v f="$first" '
    int(($1 - 1) / 4096) == b { print f + int((($1 - 1) % 4096) / s) }' | uniq | paste -sd' '
}

role() {
  local b=$1
  if (( b == 0 )); then echo "primary superblock"
  elif (( b >= 1 && b <= gdt_end )); then echo "group descriptors"
  elif (( b == block_bitmap )); then echo "block bitmap of group 0"
  elif (( b == inode_bitmap )); then echo "inode bitmap of group 0"
  elif (( b >= itable_start && b <= itable_end )); then echo "inode table, inodes changed: $(changed_inodes "$b")"
  elif (( b == journal_sb )); then echo "journal superblock (journal block 0)"
  elif [[ " $root_blocks " == *" $b "* ]]; then echo "directory block of /"
  elif [[ " $a_blocks " == *" $b "* ]]; then echo "data of a.txt"
  else echo "other"
  fi
}

echo "== crash copy"
rm -f fs.img crash.img c1.img c2.img c3.img c4.img ofs.img orphan.img c5.img c6.img
truncate -s 64M fs.img
mkfs.ext4 -q -F -b 4096 fs.img
attach /work/fs.img
mount "$loop" /mnt
echo hello > /mnt/a.txt && sync /mnt/a.txt
cp --sparse=always fs.img crash.img
detach
dumpe2fs -h crash.img 2>/dev/null | grep -o needs_recovery | sed 's/^/crash.img feature: /'
echo "journal of crash.img logs FS blocks: $(debugfs -R 'logdump -a' crash.img 2>/dev/null |
  awk '/FS block/ { print $3 }' | paste -sd' ')"

echo "== case 1: mount -o ro"
cp --sparse=always crash.img c1.img
before=$(short_hash c1.img)
attach /work/c1.img
mount -o ro "$loop" /mnt
kernel_lines
echo "ls /mnt: $(ls /mnt | paste -sd' ')"
detach
echo "sha256 before $before  after $(short_hash c1.img)"
group0=$(dumpe2fs c1.img 2>/dev/null | sed -n '/^Group 0:/,/^Group 1:/p')
gdt_end=$(echo "$group0" | sed -n 's/.*Group descriptors at [0-9]*-\([0-9]*\).*/\1/p')
block_bitmap=$(echo "$group0" | sed -n 's/.*Block bitmap at \([0-9]*\).*/\1/p')
inode_bitmap=$(echo "$group0" | sed -n 's/.*Inode bitmap at \([0-9]*\).*/\1/p')
itable_start=$(echo "$group0" | sed -n 's/.*Inode table at \([0-9]*\)-.*/\1/p')
itable_end=$(echo "$group0" | sed -n 's/.*Inode table at [0-9]*-\([0-9]*\).*/\1/p')
inode_size=$(dumpe2fs -h c1.img 2>/dev/null | awk '/^Inode size:/ { print $3 }')
journal_sb=$(debugfs -R 'bmap <8> 0' c1.img 2>/dev/null)
root_blocks=$(debugfs -R 'blocks /' c1.img 2>/dev/null)
a_blocks=$(debugfs -R 'blocks /a.txt' c1.img 2>/dev/null)
blocks=$(changed_blocks crash.img c1.img)
echo "changed 4 KiB blocks: $(echo "$blocks" | wc -l)"
for b in $blocks; do
  printf '  block %-5s %s\n' "$b" "$(role "$b")"
done

echo "== case 2: mount -o ro,noload"
cp --sparse=always crash.img c2.img
before=$(short_hash c2.img)
attach /work/c2.img
mount -o ro,noload "$loop" /mnt
kernel_lines
echo "ls /mnt: $(ls /mnt | paste -sd' ')"
detach
echo "sha256 before $before  after $(short_hash c2.img)"

echo "== case 3: read-only loop device, mount -o ro"
cp --sparse=always crash.img c3.img
before=$(short_hash c3.img)
attach --read-only /work/c3.img
mount -o ro "$loop" /mnt 2>&1 | sed "s/$name/loopN/g"
kernel_lines
detach
echo "sha256 before $before  after $(short_hash c3.img)"

echo "== case 4: read-only loop device, mount -o ro,noload"
cp --sparse=always crash.img c4.img
before=$(short_hash c4.img)
attach --read-only /work/c4.img
echo "blockdev --getro loopN: $(blockdev --getro "$loop")"
mount -o ro,noload "$loop" /mnt
kernel_lines
echo "ls /mnt: $(ls /mnt | paste -sd' ')"
detach
echo "sha256 before $before  after $(short_hash c4.img)"

truncate -s 64M ofs.img
mkfs.ext4 -q -F -b 4096 ofs.img
attach /work/ofs.img
mount "$loop" /mnt
head -c 1048576 /dev/zero > /mnt/b.bin && sync /mnt/b.bin
exec 3< /mnt/b.bin
rm /mnt/b.bin
fsfreeze -f /mnt
cp --sparse=always ofs.img orphan.img
fsfreeze -u /mnt
exec 3<&-
detach
orphan=$(dumpe2fs -h orphan.img 2>/dev/null | awk '/^First orphan inode:/ { print $4 }')

echo "== case 5: orphan copy (first orphan inode $orphan), mount -o ro,noload"
cp --sparse=always orphan.img c5.img
before=$(short_hash c5.img)
attach /work/c5.img
mount -o ro,noload "$loop" /mnt
kernel_lines
detach
echo "sha256 before $before  after $(short_hash c5.img)  changed blocks: $(changed_blocks orphan.img c5.img | paste -sd' ')"

echo "== case 6: orphan copy, read-only loop device, mount -o ro,noload"
cp --sparse=always orphan.img c6.img
before=$(short_hash c6.img)
attach --read-only /work/c6.img
mount -o ro,noload "$loop" /mnt
kernel_lines
detach
echo "sha256 before $before  after $(short_hash c6.img)"
rm -f fs.img crash.img c1.img c2.img c3.img c4.img ofs.img orphan.img c5.img c6.img
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/ro.sh
# -> == crash copy
# -> crash.img feature: needs_recovery
# -> journal of crash.img logs FS blocks: 25 1 41 10 0 9
# -> == case 1: mount -o ro
# -> EXT4-fs (loopN): INFO: recovery required on readonly filesystem
# -> EXT4-fs (loopN): write access will be enabled during recovery
# -> EXT4-fs (loopN): recovery complete
# -> EXT4-fs (loopN): mounted filesystem <uuid> ro with ordered data mode. Quota mode: none.
# -> ls /mnt: a.txt lost+found
# -> sha256 before 79fa49b8ae255f1e  after ce6eddc9dd312fbf
# -> changed 4 KiB blocks: 7
# ->   block 0     primary superblock
# ->   block 1     group descriptors
# ->   block 9     block bitmap of group 0
# ->   block 10    directory block of /
# ->   block 15    journal superblock (journal block 0)
# ->   block 25    inode bitmap of group 0
# ->   block 41    inode table, inodes changed: 2 12
# -> == case 2: mount -o ro,noload
# -> EXT4-fs (loopN): mounted filesystem <uuid> ro without journal. Quota mode: none.
# -> ls /mnt: lost+found
# -> sha256 before 79fa49b8ae255f1e  after 79fa49b8ae255f1e
# -> == case 3: read-only loop device, mount -o ro
# -> mount: /mnt: cannot mount /dev/loopN read-only.
# -> EXT4-fs (loopN): INFO: recovery required on readonly filesystem
# -> EXT4-fs (loopN): write access unavailable, cannot proceed (try mounting with noload)
# -> sha256 before 79fa49b8ae255f1e  after 79fa49b8ae255f1e
# -> == case 4: read-only loop device, mount -o ro,noload
# -> blockdev --getro loopN: 1
# -> EXT4-fs (loopN): mounted filesystem <uuid> ro without journal. Quota mode: none.
# -> ls /mnt: lost+found
# -> sha256 before 79fa49b8ae255f1e  after 79fa49b8ae255f1e
# -> == case 5: orphan copy (first orphan inode 12), mount -o ro,noload
# -> EXT4-fs (loopN): orphan cleanup on readonly fs
# -> EXT4-fs (loopN): 1 orphan inode deleted
# -> EXT4-fs (loopN): mounted filesystem <uuid> ro without journal. Quota mode: none.
# -> sha256 before 5365fbee6a53a3a8  after 1391ff9548f78b9e  changed blocks: 0 1 9 25 41
# -> == case 6: orphan copy, read-only loop device, mount -o ro,noload
# -> EXT4-fs (loopN): write access unavailable, skipping orphan cleanup
# -> EXT4-fs (loopN): mounted filesystem <uuid> ro without journal. Quota mode: none.
# -> sha256 before 5365fbee6a53a3a8  after 5365fbee6a53a3a8
```

</details>

- **`ro` vẫn ghi 7 block.** Kernel in `recovery required on readonly filesystem` rồi `write access will be enabled during recovery` ([super.c dòng 6016-6028](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L6016-L6028)). Sáu block được replay về vị trí chính, đúng sáu block mà journal ghi ở mục 8.1. Block thứ bảy là superblock của journal, được ghi lại sau khi replay xong. `ls` thấy `a.txt`, và sha256 đổi.
- **`ro,noload` không ghi gì, nhưng thấy trạng thái cũ.** Kernel mount `without journal`, `ls` chỉ thấy `lost+found`, và sha256 giữ nguyên. Tài liệu ext4 cảnh báo bỏ replay trên filesystem chưa umount sạch có thể để lại chỗ không nhất quán ([ext4.rst dòng 166-169](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/ext4.rst?plain=1#L166-L169)).
- **Thiết bị read-only thì từ chối.** Với loop device read-only, kernel không có cách replay. Nó báo `write access unavailable, cannot proceed (try mounting with noload)`, và mount trả `EROFS` ([super.c dòng 6020-6024](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L6020-L6024)). Kernel kiểm điều này bằng `bdev_read_only` ([super.c dòng 6002](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L6002)). Image vẫn nguyên.
- **Thiết bị read-only cộng `ro,noload`: mount được, không ghi gì.** Ca 4 cho kết quả như ca 2: kernel mount `without journal`, `ls` chỉ thấy `lost+found`, và sha256 giữ nguyên. `blockdev --getro` báo 1.
- **`ro,noload` vẫn có thể ghi.** Ca 5 dùng một image mà superblock còn danh sách orphan: inode 12 bị xoá khi vẫn đang được mở, nên chưa được giải phóng ([inode.md](inode/inode.md)). Journal của image này sạch. Mount `ro,noload` trên thiết bị ghi được vẫn dọn orphan: kernel in `orphan cleanup on readonly fs` và `1 orphan inode deleted`, và block 0, 1, 9, 25, 41 của image đổi. `noload` chỉ bỏ replay journal, còn việc dọn orphan chỉ dừng khi thiết bị read-only ([orphan.c dòng 398-402](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/orphan.c#L398-L402), [dòng 421-424](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/orphan.c#L421-L424)). Ca 6 làm lại trên thiết bị read-only: kernel in `write access unavailable, skipping orphan cleanup`, và image giữ nguyên.

Hệ quả: muốn đọc một ổ ext4 mà chắc chắn không ghi gì lên nó, như khi thu thập bằng chứng, thì `-o ro` chưa đủ, và `ro,noload` cũng chưa đủ. Tài liệu ext4 và mount(8) chỉ nói tới replay journal, nhưng ca 5 cho thấy việc dọn orphan vẫn ghi. Kernel còn ghi lỗi vào superblock khi gặp lỗi filesystem lúc mount `ro`, nếu thiết bị ghi được ([super.c dòng 725-737](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L725-L737)). Đặt thiết bị read-only, như `blockdev --setro` hay `losetup --read-only`, chặn cả các lần ghi đó. Với thiết bị read-only, journal chưa replay lại bắt buộc phải có `noload` (ca 3), nên cần cả hai lớp.

### 9.4. Umount

Umount tách filesystem khỏi cây thư mục, ghi các block dirty còn trong RAM, và đánh dấu filesystem sạch. Với ext4, bước cuối là xoá cờ `needs_recovery` và ghi superblock ([super.c dòng 1336-1339](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L1336-L1339)). Phần cuối của lab ở mục 9.1 giữ một file mở trên filesystem rồi thử umount:

- **File đang mở thì `umount` báo bận.** `umount` trả `target is busy`, tức `EBUSY` ([umount(2), lỗi `EBUSY`](https://manpages.ubuntu.com/manpages/jammy/en/man2/umount.2.html)). `fuser -m` tìm ra process đang giữ: `sleep`, với stdin là file trên filesystem đó.
- **`umount -l` chỉ gỡ tên.** Lazy umount tách filesystem khỏi cây ngay, rồi dọn khi không còn ai dùng ([umount(8), tuỳ chọn `-l, --lazy`](https://manpages.ubuntu.com/manpages/jammy/en/man8/umount.8.html)). Sau `umount -l`, mount không còn trong `/proc/mounts`. Nhưng `/sys/fs/ext4/<loop>` vẫn còn, `needs_recovery` vẫn là 1, và `sleep` vẫn đọc được file qua fd đang mở.
- **Filesystem chỉ được umount thật khi process cuối đóng file trên nó.** Khi `sleep` bị kill, kernel in `unmounting filesystem`. `needs_recovery` về 0, và `losetup -d` mới gỡ được loop device.

Rút USB sau `umount -l` mà process kia chưa thoát thì cũng như rút khi đang mount: filesystem chưa được đánh dấu sạch.

## 10. Các loại filesystem

Mọi filesystem phải giải cùng các bài toán ở mục 2, nhưng mỗi loại chọn một cấu trúc khác. Bảng dưới so các loại hay gặp trên Linux và trên USB:

<div align="center">

| Filesystem | Cấu trúc chính | Khi mất điện | Điểm cần nhớ |
|:---|:---|:---|:---|
| ext4 | Group cố định: bitmap, bảng inode, data (mục 4) | Journal metadata (mục 8) | Số inode mỗi group chọn một lần lúc `mkfs` |
| XFS | Allocation group, chỗ trống theo hai B+tree, theo số block và theo cỡ ([XFS ADS mục 13.2](https://mirrors.edge.kernel.org/pub/linux/utils/fs/xfs/docs/xfs_filesystem_structure.pdf)) | Journal metadata ([XFS ADS chương 1](https://mirrors.edge.kernel.org/pub/linux/utils/fs/xfs/docs/xfs_filesystem_structure.pdf)) | Inode cấp động theo cụm 64 ([XFS ADS mục 13.4](https://mirrors.edge.kernel.org/pub/linux/utils/fs/xfs/docs/xfs_filesystem_structure.pdf)) |
| Btrfs | Copy-on-write ([btrfs.rst dòng 7-8](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/btrfs.rst?plain=1#L7-L8)) | Không ghi đè block đang dùng | Checksum cả dữ liệu lẫn metadata, có snapshot ([btrfs.rst dòng 18-21](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/btrfs.rst?plain=1#L18-L21)) |
| FAT32 | Bảng FAT nối các cluster của file, entry thư mục 32 byte ([fatgen103](https://download.microsoft.com/download/1/6/1/161ba512-40e2-4cc9-843a-923143f3456c/fatgen103.doc)) | Chỉ có bit dirty, sửa bằng công cụ kiểm đĩa (cùng tài liệu) | File tối đa 4 GiB trừ 1 byte, không có symlink (mục 11.1, 11.2) |
| exFAT | Allocation Bitmap, mỗi bit một cluster ([exFAT spec mục 7.1.5](https://learn.microsoft.com/en-us/windows/win32/fileio/exfat-specification#715-allocation-bitmap)) | Chỉ có cờ `VolumeDirty` ([exFAT spec mục 3.1.13.2](https://learn.microsoft.com/en-us/windows/win32/fileio/exfat-specification#31132-volumedirty-field)) | Cỡ file là số 64 bit ([exFAT spec mục 7.6](https://learn.microsoft.com/en-us/windows/win32/fileio/exfat-specification#76-stream-extension-directory-entry)) |
| NTFS | Mỗi file một record trong MFT ([ntfs.md](ntfs.md) mục 4) | Journal `$LogFile` ([ntfs.md](ntfs.md) mục 9) | Kernel 6.8 có hai driver, [`ntfs`](https://github.com/torvalds/linux/tree/v6.8/fs/ntfs) cũ và ntfs3 ([ntfs3.rst dòng 10-15](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ntfs3.rst?plain=1#L10-L15)), ngoài ra có ntfs-3g chạy qua FUSE |
| squashfs | Nén cả file, inode và thư mục ([squashfs.rst dòng 9-12](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/squashfs.rst?plain=1#L9-L12)) | Chỉ đọc nên không cần | Chỉ đọc ([squashfs.rst dòng 7](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/squashfs.rst?plain=1#L7)), block tối đa 1 MiB |
| tmpfs | Nằm trong page cache và swap ([tmpfs.rst dòng 37](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/tmpfs.rst?plain=1#L37)) | Mất hết khi umount ([tmpfs.rst dòng 7-12](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/tmpfs.rst?plain=1#L7-L12)) | `size=` mặc định bằng nửa RAM ([tmpfs.rst dòng 78-79](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/tmpfs.rst?plain=1#L78-L79)) |
| overlayfs | Lớp ghi (upper) đè lên lớp chỉ đọc (lower) ([overlayfs.rst dòng 100-104](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/overlayfs.rst?plain=1#L100-L104)) | Theo filesystem của lớp upper | Upper phải hỗ trợ xattr `trusted.*` hay `user.*` (cùng chỗ) |

</div>

Ba cách giữ nhất quán khi mất điện hiện ra trong bảng. ext4, XFS và NTFS ghi journal trước rồi mới ghi về vị trí chính. Btrfs không ghi đè block đang dùng. FAT và exFAT chỉ đánh dấu volume chưa được umount sạch, việc sửa để cho công cụ kiểm đĩa. Ba loại cuối không ghi lên một block device riêng như các loại trên: squashfs là image chỉ đọc, tmpfs nằm trong RAM, overlayfs ghép từ filesystem khác. Hệ điều hành của MDD dùng hai loại trong số đó: squashfs chứa hệ điều hành, và overlayfs với lớp ghi trên ext4 làm `/` ([boot.md](../os/boot/boot.md) mục 7 và mục 8.3).

## 11. Ứng dụng trong MDD

### 11.1. Filesystem cho từng partition USB

**Bài toán.** USB của MDD có ba partition với ba việc khác nhau, và mỗi việc cần một tính năng riêng. Không filesystem nào có đủ cả ba. p2 phải được firmware UEFI đọc lúc boot. p1 chứa dữ liệu như gói cập nhật. p3 chứa hệ điều hành và lớp ghi của nó, với hard link, symlink và overlay.

**Cách làm.** `make_disk.sh` format từng partition bằng một filesystem khác ([dòng 228-236](code/mdd/scripts/make_disk.sh#L228-L236)):

<div align="center">

| Partition | Filesystem | Nhãn | Cần tính năng gì |
|:---|:---|:---|:---|
| p2 | FAT32 (`mkfs.vfat -F32`) | không có | Firmware UEFI đọc được FAT ([boot.md](../os/boot/boot.md) mục 4.1) |
| p1, x86_64 | NTFS (`mkfs.ntfs`) | `MetaDefender Drive` | Partition dữ liệu, chứa `updates/` |
| p1, arm64 | FAT32 (`mkfs.vfat -F32`) | `data` | Như trên |
| p3 | ext4 (`mkfs.ext4 -U -L`) | `persistence` | Hard link ([boot.md](../os/boot/boot.md) mục 8.4), symlink ([dòng 275](code/mdd/scripts/make_disk.sh#L275)), lớp ghi của overlay ([dòng 251](code/mdd/scripts/make_disk.sh#L251)) |

</div>

UUID và nhãn của p3 nằm trong superblock (mục 4.1). live-boot tìm p3 theo nhãn `persistence`, còn GRUB tìm p3 theo một file đánh dấu rồi kiểm UUID của nó ([boot.md](../os/boot/boot.md) mục 8.2). Trên arm64, p1 là FAT32, và FAT32 không chứa được symlink. Thư mục `fs/data` lúc build có `updates` là symlink, nên `cp -r` sẽ thất bại trên p1 FAT32. Script vì vậy chép bằng `cp -Lr`: chép nội dung mà symlink trỏ tới, thay cho chính symlink ([dòng 256-262](code/mdd/scripts/make_disk.sh#L256-L262)).

Lab ở mục 11.2 tái hiện đúng lỗi đó. Trên vfat, `ln -s` và `cp -r` đều báo `Operation not permitted`. Kernel trả `EPERM` khi thư mục không có thao tác tạo symlink ([namei.c dòng 4477-4478](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L4477-L4478)), và bảng thao tác thư mục của vfat không có thao tác đó ([namei_vfat.c dòng 1177-1187](https://github.com/torvalds/linux/blob/v6.8/fs/fat/namei_vfat.c#L1177-L1187)). `cp -Lr` chạy được, và entry chép sang thành file thường. Trên ext4, `ln -s` chạy bình thường.

### 11.2. Kiểm ổ đích thu thập forensic

**Bài toán.** Một lần thu thập forensic ghi các file gom được vào ổ đích, rồi đóng gói chúng thành một file zip bên cạnh. Ổ đích vì vậy phải chứa được hai lần dữ liệu. Ổ FAT32 còn không chứa được file từ 4 GiB trở lên, dù còn bao nhiêu chỗ trống ([ForensicSpace.h dòng 3-15](code/mdd/mdd-drive-backend/Forensics/ForensicSpace.h#L3-L15)). MDD phải biết hai điều này trước khi chép gì.

**Cách làm.** `Inspect()` hỏi kernel hai lần ([dòng 44-71](code/mdd/mdd-drive-backend/Forensics/ForensicSpace.h#L44-L71)):

- **Chỗ trống từ `statvfs`.** Số byte dùng được là `f_bavail * f_frsize`, tức số block user không phải root còn được dùng nhân cỡ block ([dòng 47-48](code/mdd/mdd-drive-backend/Forensics/ForensicSpace.h#L47-L48)). `f_bfree` thì tính cả phần chỉ root dùng được ([statfs(2), các trường `f_bfree` và `f_bavail`](https://manpages.ubuntu.com/manpages/jammy/en/man2/statfs.2.html)).
- **Loại filesystem từ `statfs`.** Trường `f_type` là một magic cho từng loại ([dòng 50-66](code/mdd/mdd-drive-backend/Forensics/ForensicSpace.h#L50-L66)). Với ext4, nó chính là `0xEF53`, magic trong superblock ([super.c dòng 6819](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L6819)). Gặp vfat, MDD đặt giới hạn file là `0xFFFFFFFF` byte ([dòng 28](code/mdd/mdd-drive-backend/Forensics/ForensicSpace.h#L28)).

`Obstacle()` từ chối khi gói zip dự kiến chạm giới hạn đó ([dòng 103-126](code/mdd/mdd-drive-backend/Forensics/ForensicSpace.h#L103-L126)). Trước khi thu thập, nó từ chối khi chỗ trống ít hơn hai lần dữ liệu ước tính cộng 1 MiB ([dòng 75-77](code/mdd/mdd-drive-backend/Forensics/ForensicSpace.h#L75-L77)). Trước khi đóng gói, các file rời đã nằm trên ổ, nên nó chỉ đòi dữ liệu đã thu cộng 1 MiB ([dòng 113-124](code/mdd/mdd-drive-backend/Forensics/ForensicSpace.h#L113-L124)). Lab dưới đây đo đúng các giá trị mà hai hàm này đọc, trên từng loại filesystem. Phần sau thử giới hạn cỡ file của FAT32 và lỗi symlink ở mục 11.1.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows the filesystem facts behind a forensic destination check:
#   1. statfs() per filesystem type: f_type, block size, total/free/avail blocks,
#      and why free and avail differ on ext4.
#   2. FAT32 keeps a file size in 32 bits: no file can reach 4 GiB.
#   3. vfat has no symlinks: ln -s and cp -r fail, cp -Lr copies the target.
# Run as root in a throwaway container (it uses loop devices):
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/fsfacts.sh
set -u
export LC_ALL=C
apt-get -qq update && DEBIAN_FRONTEND=noninteractive apt-get -qq install -y \
    --no-install-recommends dosfstools exfatprogs ntfs-3g squashfs-tools >/dev/null 2>&1

W=/work/fsfacts-tmp
LOOPS=()
cleanup() {
    for m in /mnt/*; do mountpoint -q "$m" && umount "$m"; done
    for d in "${LOOPS[@]}"; do losetup -d "$d"; done
    rm -rf "$W"
}
trap cleanup EXIT
mkdir -p "$W"

# Attach an image file to a new loop device, put its name in DEV.
attach() {
    DEV=$(losetup --find --show "$1")
    [[ $DEV =~ ^/dev/loop[0-9]+$ ]] || { echo "bad loop name: $DEV"; exit 1; }
    LOOPS+=("$DEV")
}

# Create a sparse image of the given size, attach it, run mkfs on it.
make_fs() {  # make_fs <name> <size> <mkfs command...>
    local name=$1 size=$2; shift 2
    truncate -s "$size" "$W/$name.img"
    attach "$W/$name.img"
    "$@" "$DEV" >/dev/null 2>&1 || { echo "mkfs failed: $name"; exit 1; }
    mkdir -p "/mnt/$name"
}

# One row of the statfs table for the filesystem mounted at $2.
row() {
    local hex name bs fr b f a
    hex=$(stat -f -c %t "$2")
    name=$(stat -f -c %T "$2")
    read -r bs fr b f a < <(stat -f -c '%s %S %b %f %a' "$2")
    printf '%-8s %-8s %-20s %6s %6s %6s %6s %6s\n' "$1" "$hex" "$name" "$bs" "$fr" "$b" "$f" "$a"
}

echo "== statfs: stat -f -c '%t %T %s %S %b %f %a'"
printf '%-8s %-8s %-20s %6s %6s %6s %6s %6s\n' type f_type name bsize frsize total free avail

make_fs ext4 128M mkfs.ext4 -F
EXT4=$DEV
mount "$EXT4" /mnt/ext4 && row ext4 /mnt/ext4

make_fs vfat 128M mkfs.vfat -F 32
mount -t vfat "$DEV" /mnt/vfat && row vfat /mnt/vfat

make_fs exfat 128M mkfs.exfat
mount -t exfat "$DEV" /mnt/exfat && row exfat /mnt/exfat

make_fs ntfs 128M mkfs.ntfs -Q -F
mount -i -t ntfs -o ro "$DEV" /mnt/ntfs && row ntfs /mnt/ntfs && umount /mnt/ntfs
mount -i -t ntfs3 "$DEV" /mnt/ntfs && row ntfs3 /mnt/ntfs && umount /mnt/ntfs
ntfs-3g "$DEV" /mnt/ntfs && row ntfs-3g /mnt/ntfs && umount /mnt/ntfs

mkdir -p /mnt/tmpfs
mount -t tmpfs -o size=128M tmpfs /mnt/tmpfs && row tmpfs /mnt/tmpfs

mkdir -p "$W/sqdir" /mnt/squashfs
echo hello > "$W/sqdir/hello.txt"
mksquashfs "$W/sqdir" "$W/sq.img" -quiet >/dev/null
attach "$W/sq.img"
mount -t squashfs "$DEV" /mnt/squashfs && row squashfs /mnt/squashfs

echo "== ext4: free - avail"
reserved=$(dumpe2fs -h "$EXT4" 2>/dev/null | awk -F: '/^Reserved block count/ {print $2+0}')
resv_clusters=$(cat "/sys/fs/ext4/${EXT4#/dev/}/reserved_clusters")
read -r f a < <(stat -f -c '%f %a' /mnt/ext4)
echo "free $f - avail $a = $((f - a)); Reserved block count $reserved + reserved_clusters $resv_clusters = $((reserved + resv_clusters))"
tune2fs -m 0 "$EXT4" >/dev/null
read -r f a < <(stat -f -c '%f %a' /mnt/ext4)
echo "after tune2fs -m 0: free $f avail $a, free - avail = $((f - a))"

echo "== write byte 2^32-1 (dd seek=4294967295)"
for fs in vfat ext4; do
    out=$(dd if=/dev/zero of=/mnt/$fs/big bs=1 count=1 seek=4294967295 conv=notrunc 2>&1)
    rc=$? err=$(echo "$out" | grep error)
    echo "$fs: exit $rc${err:+, $err}"
done
stat -c 'ext4: size %s, st_blocks %b (512-byte units)' /mnt/ext4/big

echo "== vfat 4.1 GiB: write 4294967295 bytes, then one more"
make_fs vfat4g 4200M mkfs.vfat -F 32
mount -t vfat "$DEV" /mnt/vfat4g
head -c 4294967295 /dev/zero > /mnt/vfat4g/full
echo "head -c 4294967295: exit $?, size $(stat -c %s /mnt/vfat4g/full)"
out=$(dd if=/dev/zero of=/mnt/vfat4g/full bs=1 count=1 oflag=append conv=notrunc 2>&1)
rc=$? err=$(echo "$out" | grep error)
echo "append 1 byte: exit $rc${err:+, $err}"

echo "== symlinks"
mkdir -p "$W/tree" && echo data > "$W/tree/file.txt" && ln -s file.txt "$W/tree/link"
cd /mnt/vfat || exit 1
ln -s file.txt link 2>&1; echo "vfat ln -s: exit $?"
cp -r "$W/tree" t1 2>&1 | sed "s#$W#<work>#"
echo "vfat cp -r: exit ${PIPESTATUS[0]}"
cp -Lr "$W/tree" t2; echo "vfat cp -Lr: exit $?, t2/link is a $(stat -c %F t2/link)"
cd /mnt/ext4 || exit 1
ln -s file.txt link 2>&1; echo "ext4 ln -s: exit $?, link is a $(stat -c %F link)"
cd /
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/fsfacts.sh
# -> == statfs: stat -f -c '%t %T %s %S %b %f %a'
# -> type     f_type   name                  bsize frsize  total   free  avail
# -> ext4     ef53     ext2/ext3              4096   4096  26605  26599  24306
# -> vfat     4d44     msdos                   512    512 258078 258077 258077
# -> exfat    2011bab0 UNKNOWN (0x2011bab0)   4096   4096  32256  32252  32252
# -> ntfs     5346544e ntfs                   4096   4096  32767  32142  32142
# -> ntfs3    7366746e UNKNOWN (0x7366746e)   4096   4096  32767  32142  32142
# -> ntfs-3g  65735546 fuseblk                4096   4096  32767  32142  32142
# -> tmpfs    1021994  tmpfs                  4096   4096  32768  32768  32768
# -> squashfs 73717368 squashfs             131072 131072      1      0      0
# -> == ext4: free - avail
# -> free 26599 - avail 24306 = 2293; Reserved block count 1638 + reserved_clusters 655 = 2293
# -> after tune2fs -m 0: free 26599 avail 25944, free - avail = 655
# -> == write byte 2^32-1 (dd seek=4294967295)
# -> vfat: exit 1, dd: error writing '/mnt/vfat/big': File too large
# -> ext4: exit 0
# -> ext4: size 4294967296, st_blocks 8 (512-byte units)
# -> == vfat 4.1 GiB: write 4294967295 bytes, then one more
# -> head -c 4294967295: exit 0, size 4294967295
# -> append 1 byte: exit 1, dd: error writing '/mnt/vfat4g/full': File too large
# -> == symlinks
# -> ln: failed to create symbolic link 'link': Operation not permitted
# -> vfat ln -s: exit 1
# -> cp: cannot create symbolic link 't1/link': Operation not permitted
# -> vfat cp -r: exit 1
# -> vfat cp -Lr: exit 0, t2/link is a regular file
# -> ext4 ln -s: exit 0, link is a symbolic link
```

</details>

- **`f_type` của từng loại.** `ef53` cho ext4, `4d44` cho vfat, `2011bab0` cho exFAT, `1021994` cho tmpfs và `73717368` cho squashfs, đúng các hằng trong [magic.h](https://github.com/torvalds/linux/blob/v6.8/include/uapi/linux/magic.h#L18-L48). Ba driver NTFS trả ba giá trị khác nhau. Driver `ntfs` cũ trả `5346544e` ([ntfs/super.c dòng 2611](https://github.com/torvalds/linux/blob/v6.8/fs/ntfs/super.c#L2611)). ntfs3 trả `7366746e` ([ntfs3/super.c dòng 1173](https://github.com/torvalds/linux/blob/v6.8/fs/ntfs3/super.c#L1173)). ntfs-3g chạy qua FUSE nên trả magic của FUSE `65735546` ([fuse/inode.c dòng 585](https://github.com/torvalds/linux/blob/v6.8/fs/fuse/inode.c#L585)). `ForensicSpace.h` coi `5346544e` và `65735546` là ntfs ([dòng 59-61](code/mdd/mdd-drive-backend/Forensics/ForensicSpace.h#L59-L61)).
- **ext4 giữ lại chỗ cho root và cho chính nó.** `free` trừ `avail` ra 2293 block: 1638 block của root và 655 block kernel giữ cho chính nó (mục 6.5). Sau `tune2fs -m 0`, phần của root mất đi nhưng 655 block vẫn còn.
- **Tổng block không gồm metadata.** ext4 báo tổng 26605 block, không phải 32768, vì `statfs` trừ phần metadata cố định khỏi tổng (mục 6.5).
- **FAT32 dừng ở 4 GiB trừ 1 byte.** Ghi một byte ở offset 4294967295 trên vfat báo `File too large`, tức `EFBIG`. Trên ext4, cùng lệnh tạo một file thưa 4 GiB chỉ tốn 8 sector. Một file đúng 4294967295 byte ghi được trên vfat, nhưng thêm 1 byte thì báo lỗi. Cỡ file trong entry thư mục FAT là số 32 bit ([msdos_fs.h dòng 172-182](https://github.com/torvalds/linux/blob/v6.8/include/uapi/linux/msdos_fs.h#L172-L182)), nên driver đặt cỡ file tối đa `0xffffffff` ([fat/inode.c dòng 1713](https://github.com/torvalds/linux/blob/v6.8/fs/fat/inode.c#L1713)). Ghi bắt đầu từ cỡ đó thì kernel trả `EFBIG` ([read_write.c dòng 1649-1664](https://github.com/torvalds/linux/blob/v6.8/fs/read_write.c#L1649-L1664)).

### 11.3. Mount ổ cần quét

**Bài toán.** MDD mount từng volume trước khi quét nó: NTFS, FAT32, exFAT hay ext4, không biết trước loại nào. Tên file có thể có dấu tiếng Việt, và MDD phải mở được từng file theo đúng tên.

**Cách làm.** `MountDrive()` mount theo hai bước, không truyền `-t` ([MediaManager.cpp dòng 758-774](code/mdd/mdd-drive-backend/MediaManager.cpp#L758-L774)). Ở chế độ chỉ đọc, bước đầu là `mount -o ro,iocharset=utf8 <dev> <dir>`. Không có `-t` thì libblkid nhận ra loại filesystem (mục 9.1). Bước đầu thất bại thì MDD thử lại `mount -o ro`. Lab dưới đây chạy đúng hai bước đó trên một ổ FAT32 có tên tiếng Việt và trên một ổ ext4.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Why MDD mounts a volume with "mount -o ro,iocharset=utf8" first and
# falls back to "mount -o ro": FAT keeps long names in UTF-16 and the
# kernel turns them into bytes with the iocharset; ext4 has no such option.
# It mounts images, so it runs as root inside a throwaway container:
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/iocharset.sh
set -euo pipefail
export LC_ALL=C
apt-get -qq update && DEBIAN_FRONTEND=noninteractive apt-get -qq install -y --no-install-recommends dosfstools >/dev/null 2>&1
cd /work

# File names as UTF-8 byte escapes, to keep this file ASCII:
# "Bao cao.txt" with a-acute (in Latin-1),
# "Ho so.txt" with o-circumflex-grave and o-horn (not in Latin-1).
names=(a.txt $'B\xc3\xa1o c\xc3\xa1o.txt' $'H\xe1\xbb\x93 s\xc6\xa1.txt')
mnt=/mnt
dev=""

attach() {
    dev=$(losetup --find --show "$1")
    [[ $dev =~ ^/dev/loop[0-9]+$ ]] || { echo "unexpected device $dev"; exit 1; }
}
detach() {
    umount "$mnt" 2>/dev/null || true
    if [[ -n $dev ]]; then losetup -d "$dev"; dev=""; fi
}
trap detach EXIT

# Run mount, print its error line and exit code, and the new kernel lines.
try_mount() {
    local before rc=0 out
    before=$(dmesg | wc -l)
    out=$(mount "$@" "$dev" "$mnt" 2>&1) || rc=$?
    [[ -z $out ]] || echo "$out" | sed "s|$dev|<loop>|g"
    echo "exit code: $rc"
    dmesg --notime | tail -n +"$((before + 1))" |
        { grep -e "${dev#/dev/}" -e iocharset || true; } | sed "s|${dev#/dev/}|<loop>|g; s|^|kernel: |"
}

# Print the iocharset the kernel uses, the names as bytes, and cat each name.
show() {
    awk -v d="$dev" '$1 == d { print $4 }' /proc/mounts | tr , '\n' |
        grep -E '^(codepage|iocharset)=' | paste -sd ' ' | sed 's/^/options: /'
    echo "names (ls -b): $(ls -b "$mnt" | paste -sd '|' | sed 's/|/   /g')"
    local n out
    for n in "${names[@]}"; do
        if out=$(cat "$mnt/$n" 2>&1); then :; else out=${out##*: }; fi
        printf 'cat %-32s -> %s\n' "$(printf '%q' "$n")" "$out"
    done
}

truncate -s 64M fat.img
mkfs.vfat -F 32 -i 4d444431 fat.img >/dev/null
attach fat.img
mount -o iocharset=utf8 "$dev" "$mnt"
for i in 0 1 2; do echo "content $i" > "$mnt/${names[i]}"; done
detach

echo "== vfat: mount -o ro (kernel default iocharset)"
attach fat.img
try_mount -o ro
show
detach

echo "== vfat: mount -o ro,iocharset=utf8"
attach fat.img
try_mount -o ro,iocharset=utf8
show
detach

truncate -s 64M ext4.img
mkfs.ext4 -q -F -U 4d444431-0000-4000-8000-000000000002 ext4.img
echo "== ext4: mount -o ro,iocharset=utf8"
attach ext4.img
try_mount -o ro,iocharset=utf8
echo "== ext4: mount -o ro"
try_mount -o ro
awk -v d="$dev" '$1 == d { print "type: " $3 "   options: " $4 }' /proc/mounts
detach
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/iocharset.sh
# -> == vfat: mount -o ro (kernel default iocharset)
# -> exit code: 0
# -> options: codepage=437 iocharset=iso8859-1
# -> names (ls -b): B\341o\ c\341o.txt   H?\ s?.txt   a.txt
# -> cat a.txt                            -> content 0
# -> cat $'B\303\241o c\303\241o.txt'     -> No such file or directory
# -> cat $'H\341\273\223 s\306\241.txt'   -> No such file or directory
# -> == vfat: mount -o ro,iocharset=utf8
# -> exit code: 0
# -> kernel: FAT-fs (<loop>): utf8 is not a recommended IO charset for FAT filesystems, filesystem will be case sensitive!
# -> options: codepage=437 iocharset=utf8
# -> names (ls -b): B\303\241o\ c\303\241o.txt   H\341\273\223\ s\306\241.txt   a.txt
# -> cat a.txt                            -> content 0
# -> cat $'B\303\241o c\303\241o.txt'     -> content 1
# -> cat $'H\341\273\223 s\306\241.txt'   -> content 2
# -> == ext4: mount -o ro,iocharset=utf8
# -> mount: /mnt: wrong fs type, bad option, bad superblock on <loop>, missing codepage or helper program, or other error.
# -> exit code: 32
# -> kernel: ext4: Unknown parameter 'iocharset'
# -> == ext4: mount -o ro
# -> exit code: 0
# -> kernel: EXT4-fs (<loop>): mounted filesystem 4d444431-0000-4000-8000-000000000002 ro with ordered data mode. Quota mode: none.
# -> type: ext4   options: ro,relatime
```

</details>

- **FAT lưu tên dạng Unicode, kernel phải đổi sang byte.** Tên dài trên FAT là UTF-16. Tuỳ chọn `iocharset` chọn bảng mã dùng để đổi tên đó sang byte cho chương trình ([vfat.rst dòng 61-67](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/vfat.rst?plain=1#L61-L67)). Kernel của Ubuntu dùng mặc định `iso8859-1`, như dòng `options` cho thấy.
- **Với `iso8859-1`, tên tiếng Việt hỏng.** `á` có trong Latin-1 nên thành một byte `\341`, không phải UTF-8. `ồ` và `ơ` không có trong Latin-1 nên thành `?` ([vfat.rst dòng 87-88](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/vfat.rst?plain=1#L87-L88)). `cat` theo tên UTF-8 báo `No such file or directory` cho cả hai file.
- **Với `iocharset=utf8`, tên đúng.** Tên ra đúng byte UTF-8, và cả ba file mở được. Kernel kèm một cảnh báo: với bảng mã utf8, vfat so tên có phân biệt chữ hoa và chữ thường ([fat/inode.c dòng 1370-1374](https://github.com/torvalds/linux/blob/v6.8/fs/fat/inode.c#L1370-L1374)).
- **ext4 từ chối tuỳ chọn lạ, nên cần bước hai.** ext4 không có tuỳ chọn `iocharset`, vì tên trên ext4 vốn là byte (mục 5.2). Kernel báo `ext4: Unknown parameter 'iocharset'` ([fs_context.c dòng 158-159](https://github.com/torvalds/linux/blob/v6.8/fs/fs_context.c#L158-L159)), và `mount` trả 32. Bước hai `mount -o ro` mount được, và libblkid nhận ra ext4.

### 11.4. Report đóng gói bằng squashfs

**Bài toán.** Mỗi lần quét để lại một report, là một database SQLite. Report phải chiếm ít chỗ trên USB, và mở xem được nhiều lần mà không phải giải nén ra đĩa.

**Cách làm.** Khi quét xong, `SquashDatabase()` nén file database thành một image squashfs bằng `mksquashfs <db> <out> -comp lzo` ([Utils.h dòng 253-263](code/mdd/mdd-drive-backend/Utils.h#L253-L263)). Khi xem report, `ReportInstance` mount image đó bằng `mount <file> <dir> -t squashfs -o loop` ([ReportInstance.cpp dòng 143-158](code/mdd/mdd-drive-backend/database/ReportInstance.cpp#L143-L158)). Sau đó nó mở `database.db3` trong thư mục mount với `SQLite::OPEN_READONLY` ([dòng 166](code/mdd/mdd-drive-backend/database/ReportInstance.cpp#L166)). Lab dưới đây làm lại đúng ba bước với một database 20000 dòng.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Packs a SQLite report into a squashfs image the way MetaDefender Drive does
# (mksquashfs ... -comp lzo), mounts it with "mount ... -t squashfs -o loop",
# reads it with sqlite3 and shows that writes fail and the loop device goes away.
# Run (needs root for mount, so in a privileged container):
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/report.sh
set -eu
export LC_ALL=C
apt-get -qq update && DEBIAN_FRONTEND=noninteractive apt-get -qq install -y \
    --no-install-recommends squashfs-tools sqlite3 >/dev/null 2>&1

mkdir -p /lab && cd /lab
trap 'mountpoint -q /mnt && umount /mnt' EXIT

echo "== database.db3"
sqlite3 database.db3 "
create table files(filename TEXT, sha256 TEXT, result TEXT);
with recursive n(i) as (select 1 union all select i + 1 from n where i < 20000)
insert into files
select printf('/media/u1/docs/file%05d.pdf', i),
       lower(hex(sha3('content of file ' || i, 256))),
       case when i % 500 = 0 then 'Infected' else 'Clean' end
from n;"
sqlite3 database.db3 'select * from files limit 1'
db_size=$(stat -c %s database.db3)
echo "size: $db_size bytes"

echo "== mksquashfs database.db3 report.sqsh -comp lzo -quiet -no-progress"
mksquashfs database.db3 report.sqsh -comp lzo -quiet -no-progress
img_size=$(stat -c %s report.sqsh)
echo "size: $img_size bytes, ratio $(awk -v a="$img_size" -v b="$db_size" 'BEGIN { printf "%.1f%%", 100 * a / b }')"
unsquashfs -s report.sqsh | grep -E '^(Compression|Block size)'

echo "== mount report.sqsh /mnt -t squashfs -o loop"
mount report.sqsh /mnt -t squashfs -o loop
loop=$(findmnt -no SOURCE /mnt)
[[ $loop =~ ^/dev/loop[0-9]+$ ]] || { echo "unexpected source $loop"; exit 1; }
findmnt -no SOURCE,FSTYPE,OPTIONS /mnt
losetup -nO NAME,AUTOCLEAR,RO "$loop"
stat -f -c '%t %T' /mnt
stat -c "%n %s bytes" /mnt/database.db3
sqlite3 -readonly /mnt/database.db3 'select count(*), sum(result="Infected") from files'
sqlite3 /mnt/database.db3 "insert into files values('x','y','z')" 2>&1 || true
touch /mnt/x 2>&1 || true

echo "== umount /mnt"
umount /mnt
echo "loop devices backed by report.sqsh: $(losetup -nj report.sqsh | wc -l)"
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/report.sh
# -> == database.db3
# -> /media/u1/docs/file00001.pdf|b875577ac8e8d404cb868e4c12092b72a27e88ceb9616a93afc78bdaa9064c05|Clean
# -> size: 2183168 bytes
# -> == mksquashfs database.db3 report.sqsh -comp lzo -quiet -no-progress
# -> size: 1163264 bytes, ratio 53.3%
# -> Compression lzo
# -> Block size 131072
# -> == mount report.sqsh /mnt -t squashfs -o loop
# -> /dev/loop36 squashfs ro,relatime,errors=continue,threads=single
# -> /dev/loop36         1  0
# -> 73717368 squashfs
# -> /mnt/database.db3 2183168 bytes
# -> 20000|40
# -> Error: stepping, attempt to write a readonly database (8)
# -> touch: cannot touch '/mnt/x': Read-only file system
# -> == umount /mnt
# -> loop devices backed by report.sqsh: 0
```

</details>

- **Còn khoảng một nửa.** Database 2183168 byte nén thành image 1163264 byte, bằng 53.3%. Superblock của squashfs ghi kiểu nén `lzo` và block 128 KiB. squashfs nén theo block, tối đa 1 MiB, và nén cả inode lẫn thư mục ([squashfs.rst dòng 9-12](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/squashfs.rst?plain=1#L9-L12)).
- **Đọc tại chỗ, không giải nén ra đĩa.** `-o loop` để `mount` tự tìm một loop device trống ([mount(8), mục LOOP-DEVICE SUPPORT](https://manpages.ubuntu.com/manpages/jammy/en/man8/mount.8.html)), ở đây là `/dev/loop36`. SQLite đọc thẳng file trong thư mục mount, ra đủ 20000 dòng và 40 dòng `Infected`.
- **Filesystem tự chặn ghi.** Mount tự thành `ro` dù lệnh không ghi `ro`, vì squashfs là filesystem chỉ đọc ([squashfs.rst dòng 7](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/squashfs.rst?plain=1#L7)). Thêm dòng vào database báo `attempt to write a readonly database`, và `touch` báo `Read-only file system`. Dòng `losetup -nO NAME,AUTOCLEAR,RO` in `1 0`: loop device vẫn ghi được, nên việc chặn ghi đến từ filesystem, không từ thiết bị.
- **Loop device tự gỡ.** Số 1 trên cùng dòng đó là cờ autoclear, nên umount xong thì loop device được gỡ. Sau umount, không còn loop device nào gắn với `report.sqsh`.

### 11.5. Kiểm p3 và p1 lúc boot

**Bài toán.** USB có thể bị rút, hay máy mất điện, khi p3 đang được mount ghi, vì p3 chứa lớp ghi của hệ điều hành. Lần boot sau, journal của p3 có thể còn transaction chưa replay (mục 8.2). p1 là NTFS và cũng có thể bị rút khi đang mount. Linux phải mount được nó ở lần boot sau, mà không làm Windows đòi quét sửa ổ mỗi lần cắm.

**Cách làm.**

- **`forcefsck` cho p3.** Cmdline mà GRUB truyền cho kernel có `forcefsck` ([grub-default.cfg dòng 169](code/mdd/squashfs/boot/grub/grub-default.cfg#L169)). live-boot, bản 20210208 mà MDD dùng, thấy tham số này thì chạy `fsck -a -f` trên partition chứa hệ điều hành trước khi mount nó ([9990-misc-helpers.sh dòng 217-242](https://salsa.debian.org/live-team/live-boot/-/blob/debian/1%2520210208/components/9990-misc-helpers.sh#L217-L242)). Với ext4, `fsck` gọi `e2fsck`. `e2fsck` replay journal như lab ở mục 8.2, rồi kiểm toàn bộ vì có `-f`. `-a` cho nó tự sửa những lỗi sửa được an toàn ([e2fsck(8), tuỳ chọn `-p` và `-a`](https://manpages.ubuntu.com/manpages/jammy/en/man8/e2fsck.8.html)).
- **`ntfsfix -d` cho p1 NTFS.** `init-mount.sh` chạy `ntfsfix -d` trước khi mount p1 ([dòng 31-38](code/mdd/opd/scripts/opd-scripts/init-mount.sh#L31-L38)). Comment trong script nói `-d` xoá journal của NTFS mà không bật cờ dirty. `ntfsfix` không có `-d` thì bật cờ dirty ở mỗi lần boot, và Windows sẽ đòi quét sửa ổ mỗi lần cắm. Journal của NTFS là `$LogFile` ([ntfs.md](ntfs.md) mục 9).

## 12. Sai lầm thường gặp

1. **Nghĩ `rm` xoá dữ liệu.** `rm` chỉ sửa metadata. Byte của file còn trên đĩa tới khi block được dùng lại hay được discard (mục 7).
2. **Tin `chattr +s` hay `shred` xoá sạch trên ext4.** ext2, ext3 và ext4 không thực hiện thuộc tính `s` ([chattr(1), mục BUGS AND LIMITATIONS](https://manpages.ubuntu.com/manpages/jammy/en/man1/chattr.1.html)). `shred` kém hiệu quả trên ext4 ở chế độ `data=journal`, vì dữ liệu còn bản sao trong journal ([coreutils manual, mục `shred` invocation](https://git.savannah.gnu.org/cgit/coreutils.git/tree/doc/coreutils.texi?h=v8.32#n10089)).
3. **Mount `ro` để chắc chắn không ghi.** ext4 vẫn replay journal và dọn inode orphan. Đặt thiết bị read-only và mount `ro,noload` (mục 9.3).
4. **Xem `ls -l` để biết file tốn bao nhiêu chỗ.** `st_size` không phải chỗ trên đĩa. File 1 byte tốn cả một block (mục 3), file thưa thì tốn ít hơn cỡ của nó ([sparse_file.md](sparse_file/sparse_file.md) mục 2).
5. **Lấy `f_bfree` làm chỗ trống của user không phải root.** User không phải root chỉ dùng được `f_bavail`. ext4 giữ 5% cho root và thêm tới 4096 block cho chính kernel (mục 6.5).
6. **Chép file từ 4 GiB trở lên vào FAT32.** Lệnh ghi báo `File too large` khi ghi tới offset 4294967295, tức khi file vượt 4294967295 byte (mục 11.2). Dùng exFAT hay NTFS.
7. **Chép cây có symlink lên FAT.** `cp -r` báo `Operation not permitted`. Dùng `cp -L` nếu cần nội dung mà symlink trỏ tới (mục 11.1).
8. **Rút USB ngay sau khi chép.** Thay đổi chưa commit có thể còn trong RAM, và journal chỉ bảo vệ những gì đã commit (mục 8.3). Chạy `sync` hay umount trước khi rút.
9. **`umount -l` rồi rút ổ.** Filesystem vẫn được dùng tới khi process cuối đóng file, và chưa được đánh dấu sạch (mục 9.4).
10. **Chạy `e2fsck` trên filesystem đang mount.** Không an toàn, trừ khi chỉ đọc với `-n` ([e2fsck(8), phần DESCRIPTION](https://manpages.ubuntu.com/manpages/jammy/en/man8/e2fsck.8.html)).

## 13. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh |
|:---|:---|
| Xem superblock | `dumpe2fs -h fs.img` |
| Xem từng group | `dumpe2fs fs.img`, các dòng `Group N` |
| Liệt kê thư mục, mỗi entry kèm `rec_len` | `debugfs -R 'ls /dir' fs.img` |
| Xem block của một file | `debugfs -R 'blocks /f' fs.img`, hay `filefrag -v f` khi đang mount |
| Đọc thẳng một block | `debugfs -R 'bd 2065' fs.img` |
| Xem journal | `debugfs -R logdump fs.img` |
| Xem htree của thư mục | `debugfs -R 'htree /dir' fs.img` |
| Tìm chữ ký filesystem | `blkid -p dev`, `wipefs --no-act dev` |
| Loại và chỗ trống của filesystem đang mount | `stat -f -c '%t %T %S %b %f %a' dir` |
| Đếm block đang giữ chỗ | `cat /sys/fs/ext4/<dev>/delayed_allocation_blocks` |
| Mount đọc mà không ghi gì | `blockdev --setro dev`, rồi `mount -o ro,noload dev dir` |
| Sửa khi superblock chính hỏng | `e2fsck -b 32768 dev` với block 4 KiB |
| Xoá hẳn block đã trả | `sync` rồi `fstrim -v dir`, hay mount `-o discard` |
| Tìm process giữ filesystem | `fuser -m dir` |

</div>

<div align="center">

| Cấu trúc | Con số cần nhớ |
|:---|:---|
| Superblock ext4 | Bắt đầu ở byte 1024, magic `53 ef` ở byte `0x438` |
| Block group | 8 × block size block, bitmap mỗi loại 1 block |
| Bản sao superblock | Group 1 và các luỹ thừa của 3, 5, 7 |
| Entry thư mục | 8 byte header cộng tên, `rec_len` là bội của 4 |
| Tail của block thư mục | 12 byte cuối, `file_type` `0xDE`, crc32c |
| Journal | Inode 8, magic `0xC03B3998`, big-endian, commit mặc định sau 5 giây |
| FAT32 | File tối đa 4294967295 byte |
| Cỡ block ext4 | 1 KiB tới 64 KiB, nhưng kernel x86-64 chỉ mount tới 4 KiB |

</div>

## 14. Nguồn tham khảo

- Linux kernel, *ext4 Data Structures and Algorithms*, tài liệu trong cây v6.8, 2024, các phần blocks, blockgroup, super, group_descr, bitmaps, directory, journal, allocators, special_inodes. [github.com](https://github.com/torvalds/linux/tree/v6.8/Documentation/filesystems/ext4)
- Linux kernel, *ext4 General Information*, v6.8, 2024, các tuỳ chọn mount `ro`, `noload`, `data=`, `commit=`, `delalloc`, `discard`. [github.com](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/ext4.rst)
- Linux kernel, *Linux kernel source tree*, v6.8, 2024: `fs/ext4` (super.c, namei.c, dir.c, hash.c, balloc.c, mballoc.c, ialloc.c, inode.c, extents.c, file.c, page-io.c, orphan.c, resize.c, fsync.c, sysfs.c, ext4.h), `fs/jbd2` (journal.c, commit.c, recovery.c), `include/linux/jbd2.h`, `fs/crypto/fname.c`, `fs/namei.c`, `fs/read_write.c`, `fs/fs_context.c`, `fs/fat`, `fs/exfat/super.c`, `fs/ntfs`, `fs/ntfs3`, `fs/fuse/inode.c`, `fs/squashfs/super.c`, `include/uapi/linux/magic.h`, `include/uapi/linux/msdos_fs.h`, `block/bdev.c`, `drivers/block/loop.c`. [github.com](https://github.com/torvalds/linux/tree/v6.8)
- Linux kernel, tài liệu v6.8 về *FIEMAP*, *VFAT*, *Squashfs*, *Tmpfs*, *Overlay Filesystem*, *BTRFS* và *NTFS3*, 2024. [github.com](https://github.com/torvalds/linux/tree/v6.8/Documentation/filesystems)
- T. Ts'o và cộng sự, *e2fsprogs* 1.46.5, 2021: `misc/mke2fs.c`, `misc/mke2fs.conf.in`, `misc/dumpe2fs.c`, `lib/ext2fs/initialize.c`, `lib/ext2fs/mkjournal.c`, `lib/ext2fs/openfs.c`, `lib/ext2fs/rw_bitmaps.c`, `lib/ext2fs/csum.c`, `lib/ext2fs/ext2_err.et.in`, `e2fsck/unix.c`, `e2fsck/pass5.c`, `e2fsck/e2fsck.h`. [github.com](https://github.com/tytso/e2fsprogs/tree/v1.46.5)
- K. Zak và cộng sự, *util-linux* 2.37.2, 2021: `libmount/src/context.c`, `libmount/src/context_mount.c`, `libblkid/src/superblocks/superblocks.c`, `libblkid/src/superblocks/vfat.c`, `xfs.c`, `btrfs.c`. [github.com](https://github.com/util-linux/util-linux/tree/v2.37.2)
- Ubuntu, *Ubuntu 22.04 manual pages*, 2022: `stat(2)`, `statfs(2)`, `umount(2)`, `path_resolution(7)`, `mount(8)`, `umount(8)`, `wipefs(8)`, `mke2fs(8)`, `e2fsck(8)`, `chattr(1)`, mục được dùng ghi trong từng câu dẫn. [manpages.ubuntu.com](https://manpages.ubuntu.com/manpages/jammy/)
- R. Card, T. Ts'o, S. Tweedie, *Design and Implementation of the Second Extended Filesystem*, 1994, phần Physical Structure về block group. [web.mit.edu](https://web.mit.edu/tytso/www/linux/ext2intro.html)
- R. H. Arpaci-Dusseau, A. C. Arpaci-Dusseau, *Operating Systems: Three Easy Pieces*, bản 1.10, 2023, chương 42 *Crash Consistency: FSCK and Journaling*, trang 4-5. [pages.cs.wisc.edu](https://pages.cs.wisc.edu/~remzi/OSTEP/file-journaling.pdf)
- XFS developers, *XFS Algorithms & Data Structures*, ấn bản 3, bản sửa tháng 2/2023, chương 1, mục 13.2 và 13.4. [kernel.org](https://mirrors.edge.kernel.org/pub/linux/utils/fs/xfs/docs/xfs_filesystem_structure.pdf)
- Microsoft, *Microsoft Extensible Firmware Initiative FAT32 File System Specification*, 2000, boot sector, bảng FAT và entry thư mục. [microsoft.com](https://download.microsoft.com/download/1/6/1/161ba512-40e2-4cc9-843a-923143f3456c/fatgen103.doc)
- Microsoft, *exFAT file system specification*, bản cập nhật 2025, mục 3.1, 7.1.5 và 7.6. [learn.microsoft.com](https://learn.microsoft.com/en-us/windows/win32/fileio/exfat-specification)
- Debian Live, *live-boot* 1:20210208, 2021, `components/9990-misc-helpers.sh`, hàm `check_dev`. [salsa.debian.org](https://salsa.debian.org/live-team/live-boot/-/blob/debian/1%2520210208/components/9990-misc-helpers.sh)
- GNU, *GNU Coreutils manual*, bản 8.32, 2020, mục `shred` invocation. [git.savannah.gnu.org](https://git.savannah.gnu.org/cgit/coreutils.git/tree/doc/coreutils.texi?h=v8.32#n10026)
