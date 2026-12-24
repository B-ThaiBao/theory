# Inode (index node)

> Note này đọc sau [filesystem.md](../filesystem.md). Note đó dựng bố cục ext4 trên đĩa: superblock, group, bitmap, bảng inode và thư mục. Note này đi vào từng inode: tìm nó theo số, đọc từng byte của nó, theo nó tới dữ liệu, và theo dõi nó từ lúc được cấp tới lúc được trả. Mỗi cấu trúc được đọc ra từ byte thật, kèm link tới dòng kernel hay e2fsprogs định nghĩa nó.
>
> Điều đáng ngạc nhiên nhất: xoá một file đang mở không trả lại chỗ trên đĩa. Lab ở mục 10.2 xoá một file 32 MiB trong lúc process còn mở nó. `du` giảm ngay, còn `df` đứng yên tới khi process đóng file. Inode sống theo số tên **và** số lần mở, không theo lệnh `rm`.
>
> Số đo là output thật, chạy trên Ubuntu 22.04.5, kernel 6.8, x86_64, e2fsprogs 1.46.5, util-linux 2.37.2, coreutils 8.32, GCC 11.4. Lab không cần mount chạy thẳng trên file image, không cần root. Lab cần mount chạy trong container Docker `ubuntu:22.04` với cờ `--privileged`, trên loop device gắn vào file image, nên không đụng tới ổ thật. Khi cần, container cài thêm acl 2.3.1, attr 2.5.1, dosfstools 4.2, exfatprogs 1.1.3, exfat-fuse 1.3.0 (dùng libfuse 2.9.9), ntfs-3g 2021.8.22 và squashfs-tools 4.5. Mỗi script dùng tên image riêng, nên các lab chạy được trong cùng một thư mục. Code MDD được chép nguyên văn, cả file, vào [`code/mdd/`](code/mdd/).

## 1. Ý chính cần nắm

> Inode là bản ghi cỡ cố định chứa mọi thứ về một file, trừ tên. Tên nằm trong thư mục và chỉ trỏ tới số inode. Từ số inode, kernel tính ra chỗ của bản ghi bằng phép chia, không phải tìm. File còn tồn tại khi còn ít nhất một tên trỏ tới inode, hoặc còn process mở nó.

- **Là gì**: một bản ghi 256 byte trong bảng inode của ext4, cỡ mặc định của `mkfs` (mục 4). Nó giữ kiểu file, quyền, chủ, cỡ, các timestamp, số tên trỏ tới nó (link count) và chỗ của dữ liệu. Mỗi inode có một số, duy nhất trong một filesystem (mục 2).
- **Để làm gì**: tách tên khỏi file. Nhờ vậy một file có nhiều tên (hard link, mục 8), đổi tên không chạm tới dữ liệu, và file đã mất tên vẫn dùng được qua file descriptor đang mở (mục 10).
- **Vì sao cần hiểu**: nhiều hành vi khó hiểu đến từ inode. Filesystem còn block trống mà không tạo được file, vì hết inode (mục 11). Editor lưu file làm số inode đổi, nên process mở file từ trước vẫn đọc nội dung cũ (mục 13.2). Ba bản hệ điều hành trên USB của MDD chỉ tốn chỗ của một bản, nhờ hard link (mục 13.1).

## 2. Số inode

Mỗi inode có một số. Bảng trường ở mục 4 không có trường nào chứa số này: số inode chính là vị trí của inode trong bảng inode (mục 3). Entry thư mục cũng chỉ lưu số này cho mỗi tên ([filesystem.md](../filesystem.md#51-entry-thư-mục) mục 5.1).

Script dưới đây đo số inode trong một container, qua sáu phần. Phần 1 so số inode trên hai filesystem. Phần 2 liệt kê các inode dành riêng trên image mới. Phần 3 xem inode mới được đặt ở group nào trên image 4 GiB. Phần 4 và 5 xoá một file rồi tạo file khác, có và không có journal, để xem số cũ có được dùng lại không. Phần 5 chạy thêm hai ngoại lệ của quy tắc đó. Phần 6 tạo thư mục cấp đỉnh đầu tiên trên image 1 GiB, có và không có file tạo trước nó.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows how ext4 numbers inodes: a number is unique only inside one
# filesystem, inodes 1-11 are reserved, where the kernel puts a new inode,
# and when the number of a deleted file is given to a new file.
# Mounting needs root, so run it in a privileged container:
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/numbers.sh
set -euo pipefail
export LC_ALL=C
img_dir=/work/img-numbers
mkdir -p "$img_dir"
declare -A dev_of

mount_img() {    # mount_img <image> <dir>: attach a loop device, mount it
    local dev
    dev=$(losetup --find --show "$1")
    [[ $dev =~ ^/dev/loop[0-9]+$ ]] || { echo "unexpected device $dev"; exit 1; }
    dev_of[$2]=$dev
    mkdir -p "$2"
    mount "$dev" "$2"
}

umount_img() {   # umount_img <dir>: unmount and detach its loop device
    umount "$1"
    losetup -d "${dev_of[$1]}"
    unset "dev_of[$1]"
}

cleanup() {
    for dir in "${!dev_of[@]}"; do umount_img "$dir"; done
    rm -rf "$img_dir"
}
trap cleanup EXIT

new_img() {      # new_img <name> <size> [mkfs options]: fresh ext4 image
    local img=$img_dir/$1.img size=$2
    shift 2
    rm -f "$img"
    truncate -s "$size" "$img"
    mkfs.ext4 -q -F "$@" "$img"
}

ino() { stat -c %i "$1"; }

echo "== part 1: the same numbers on two filesystems"
new_img one 64M
new_img two 64M
mount_img "$img_dir/one.img" /mnt/one
mount_img "$img_dir/two.img" /mnt/two
touch /mnt/one/file /mnt/two/file
stat -c '%i %n' /mnt/one /mnt/one/file /mnt/two /mnt/two/file
if [[ $(stat -c %d /mnt/one) == $(stat -c %d /mnt/two) ]]; then
    echo "st_dev of the two roots: equal"
else
    echo "st_dev of the two roots: different"
fi
umount_img /mnt/one
umount_img /mnt/two

echo "== part 2: reserved inodes on a fresh image"
new_img res 64M
printf '%-3s %-9s %-5s %-5s %s\n' ino type mode links size
for n in $(seq 1 11); do
    debugfs -R "stat <$n>" "$img_dir/res.img" 2>/dev/null | awk -v n="$n" '
        /^Inode:/ { type = $4; mode = $6
                    if (type == "bad") { type = "unused"; mode = $7 } }
        /^Links:/ { links = $2 }
        /^User:/  { size = $NF }
        END { printf "%-3s %-9s %-5s %-5s %s\n", n, type, mode, links, size }'
done
dumpe2fs -h "$img_dir/res.img" 2>/dev/null | grep '^First inode'

echo "== part 3: where new inodes go (4 GiB image)"
uuid=8c4b6c1e-6d3a-4f0e-9a51-0e2b7c9d1f42
seed=5a2f9e13-0c7b-4d68-8e14-b3a6f0c2d975
paths="/f1 /f2 /d1 /d2 /d3 /d4 /d5 /d6 /d1/x /d2/x /d3/x /d4/x /d5/x /d6/x /d1/sub /d1/sub/y"
run_placement() {   # prints one table: path inode group flex
    new_img big 4G -U "$uuid" -E hash_seed="$seed"
    local ipg flex
    ipg=$(dumpe2fs -h "$img_dir/big.img" 2>/dev/null | awk '/^Inodes per group/ {print $4}')
    flex=$(dumpe2fs -h "$img_dir/big.img" 2>/dev/null | awk '/^Flex block group size/ {print $5}')
    mount_img "$img_dir/big.img" /mnt/big
    touch /mnt/big/f1 /mnt/big/f2
    mkdir /mnt/big/d{1..6}
    for d in 1 2 3 4 5 6; do touch "/mnt/big/d$d/x"; done
    mkdir /mnt/big/d1/sub
    touch /mnt/big/d1/sub/y
    for p in $paths; do
        local i
        i=$(ino "/mnt/big$p")
        printf '%-9s %-7s %-6s %s\n' "$p" "$i" $(( (i - 1) / ipg )) $(( (i - 1) / ipg / flex ))
    done
    umount_img /mnt/big
}
new_img big 4G -U "$uuid" -E hash_seed="$seed"
dumpe2fs -h "$img_dir/big.img" 2>/dev/null | awk '
    /^Inode count/           { n = $3 }
    /^Inodes per group/      { ipg = $4 }
    /^Flex block group size/ { flex = $5 }
    END { printf "groups %d  inodes per group %d  flex_bg %d  flex groups %d\n",
                 n / ipg, ipg, flex, n / ipg / flex }'
printf '%-9s %-7s %-6s %s\n' path inode group flex
run_placement > "$img_dir/table1"
cat "$img_dir/table1"
same=1
for run in 2 3 4 5; do
    run_placement > "$img_dir/table$run"
    cmp -s "$img_dir/table1" "$img_dir/table$run" && same=$((same + 1))
done
echo "identical tables: $same/5 runs"

echo "== part 4: reuse with a journal"
gen() { lsattr -v "$1" | awk '{print $1}'; }
reused=0
for run in 1 2 3 4 5; do
    new_img j 64M
    mount_img "$img_dir/j.img" /mnt/j
    touch /mnt/j/a /mnt/j/b /mnt/j/c
    b=$(ino /mnt/j/b)
    if [[ $run == 1 ]]; then
        echo "a $(ino /mnt/j/a)  b $b  c $(ino /mnt/j/c)  generation(b) $(gen /mnt/j/b)"
    fi
    rm /mnt/j/b
    touch /mnt/j/d
    if [[ $run == 1 ]]; then
        echo "rm b; touch d:  d $(ino /mnt/j/d)  generation(d) $(gen /mnt/j/d)"
    fi
    [[ $(ino /mnt/j/d) == "$b" ]] && reused=$((reused + 1))
    umount_img /mnt/j
done
echo "d got b's number: $reused/5 runs"

echo "== part 5: reuse without a journal"
now_ns() { date +%s%N; }
disk_dtime() {   # is i_dtime of inode $b set in the image file (on disk)?
    if debugfs -R "stat <$b>" "$1" 2>/dev/null | grep -q dtime; then
        echo set
    else
        echo 0
    fi
}
for run in 1 2 3 4 5; do
    for mode in sync nosync; do
        new_img "$mode$run" 64M -O ^has_journal
        mount_img "$img_dir/$mode$run.img" "/mnt/$mode$run"
        touch "/mnt/$mode$run/"{a,b,c}
    done
done
echo "a $(ino /mnt/sync1/a)  b $(ino /mnt/sync1/b)  c $(ino /mnt/sync1/c)"
b=$(ino /mnt/sync1/b)
rm /mnt/{sync,nosync}{1,2,3,4,5}/b
rm_ns=$(now_ns)
sleep 2
touch /mnt/{sync,nosync}{1,2,3,4,5}/d
echo "rm b; sleep 2; touch d:  d $(ino /mnt/sync1/d)"
for run in 1 2 3 4 5; do sync -f "/mnt/sync$run"; done
sleep 59
written=0
for run in 1 2 3 4 5; do
    [[ $(disk_dtime "$img_dir/nosync$run.img") == set ]] && written=$((written + 1))
done
echo "no-sync runs with i_dtime of b in the image file at 61 s: $written/5"
touch /mnt/{sync,nosync}{1,2,3,4,5}/e
echo "sync; waited $(( ($(now_ns) - rm_ns) / 1000000000 )) s since rm; touch e:  e $(ino /mnt/sync1/e)"
echo "no sync, same wait; touch e:  e $(ino /mnt/nosync1/e)"
echo "vm.dirty_expire_centisecs $(cat /proc/sys/vm/dirty_expire_centisecs)"
count() {   # count <name> <mode>: runs where file <name> got b's number
    local n=0 run
    for run in 1 2 3 4 5; do
        [[ $(ino "/mnt/$2$run/$1") == "$b" ]] && n=$((n + 1))
    done
    echo "$n/5"
}
echo "d got b's number: $(count d sync) (sync runs) $(count d nosync) (no-sync runs)"
echo "e got b's number: $(count e sync) (sync runs) $(count e nosync) (no-sync runs)"
for run in 1 2 3 4 5; do
    umount_img "/mnt/sync$run"
    umount_img "/mnt/nosync$run"
done
same_second=0
for run in 1 2 3 4 5; do
    new_img s 64M -O ^has_journal
    mount_img "$img_dir/s.img" /mnt/s
    touch /mnt/s/{a,b,c}
    sleep "0.$(printf '%09d' $(( 1000000000 - 10#$(date +%N) )))"
    rm /mnt/s/b
    touch /mnt/s/d
    [[ $(ino /mnt/s/d) == "$b" ]] && same_second=$((same_second + 1))
    umount_img /mnt/s
done
echo "rm b and touch d in the same second: d got b's number $same_second/5 runs"
evicted=0
for run in 1 2 3 4 5; do
    new_img evict 64M -O ^has_journal
    mount_img "$img_dir/evict.img" /mnt/evict
    touch /mnt/evict/{a,b,c}
    rm /mnt/evict/b
    sync -f /mnt/evict
    blockdev --flushbufs "${dev_of[/mnt/evict]}"
    sleep 2
    touch /mnt/evict/d
    [[ $(ino /mnt/evict/d) == "$b" ]] && evicted=$((evicted + 1))
    umount_img /mnt/evict
done
echo "rm b; sync; blockdev --flushbufs; sleep 2; touch d: d got b's number $evicted/5 runs"
full_reused=0
for run in 1 2 3 4 5; do
    new_img fullgrp 64M -N 16 -O ^has_journal
    if [[ $run == 1 ]]; then
        dumpe2fs -h "$img_dir/fullgrp.img" 2>/dev/null | awk '
            /^Inode count/      { n = $3 }
            /^Inodes per group/ { ipg = $4 }
            END { printf "mkfs -N 16: groups %d  inodes per group %d\n", n / ipg, ipg }'
    fi
    mount_img "$img_dir/fullgrp.img" /mnt/fullgrp
    k=0
    while touch "/mnt/fullgrp/f$((k + 1))" 2>/dev/null; do k=$((k + 1)); done
    if [[ $run == 1 ]]; then
        echo "files created until ENOSPC: $k, inodes $(stat -c %i /mnt/fullgrp/f* | sort -n | xargs)"
    fi
    rm "$(find /mnt/fullgrp -inum "$b")"
    sleep 2
    touch /mnt/fullgrp/d
    [[ $(ino /mnt/fullgrp/d) == "$b" ]] && full_reused=$((full_reused + 1))
    umount_img /mnt/fullgrp
done
echo "full group: rm the file with inode $b; sleep 2; touch d: d got $b $full_reused/5 runs"

echo "== part 6: one flex group, first top-level directory"
uuid=6c1f2e9a-4b7d-4c3e-9a51-2d8f0b7e3c41
seed=0f3b8d2e-71a4-4e6c-b95d-c4a2e1f07d98
new_flex1() { new_img flex1 1G -b 4096 -U "$uuid" -E "hash_seed=$seed,lazy_itable_init=0"; }
new_flex1
dumpe2fs -h "$img_dir/flex1.img" 2>/dev/null | awk '
    /^Inode count/           { n = $3 }
    /^Inodes per group/      { ipg = $4 }
    /^Flex block group size/ { flex = $5 }
    END { printf "groups %d  inodes per group %d  flex_bg %d  flex groups %d\n",
                 n / ipg, ipg, flex, (n / ipg + flex - 1) / flex }'
ipg=$(dumpe2fs -h "$img_dir/flex1.img" 2>/dev/null | awk '/^Inodes per group/ {print $4}')
place_dir() {   # place_dir <variant>: fresh image, run the variant, print "inode group" of /dir
    new_flex1
    mount_img "$img_dir/flex1.img" /mnt/flex1
    if [[ $1 != A ]]; then touch /mnt/flex1/f; fi
    if [[ $1 == C ]]; then
        umount_img /mnt/flex1
        mount_img "$img_dir/flex1.img" /mnt/flex1
    fi
    mkdir /mnt/flex1/dir
    local i
    i=$(ino /mnt/flex1/dir)
    echo "$i $(( (i - 1) / ipg ))"
    umount_img /mnt/flex1
}
declare -A steps=([A]="mkdir dir" [B]="touch f; mkdir dir" [C]="touch f; remount; mkdir dir")
printf '%-30s %-6s %-6s %s\n' variant dir group runs
for v in A B C; do
    for run in 1 2 3 4 5; do place_dir "$v" >> "$img_dir/result$v"; done
    sort "$img_dir/result$v" | uniq -c | while read -r n i g; do
        printf '%-30s %-6s %-6s %s\n' "$v: ${steps[$v]}" "$i" "$g" "$n/5"
    done
done
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/numbers.sh
# -> == part 1: the same numbers on two filesystems
# -> 2 /mnt/one
# -> 12 /mnt/one/file
# -> 2 /mnt/two
# -> 12 /mnt/two/file
# -> st_dev of the two roots: different
# -> == part 2: reserved inodes on a fresh image
# -> ino type      mode  links size
# -> 1   unused    0000  0     0
# -> 2   directory 0755  3     4096
# -> 3   unused    0000  0     0
# -> 4   unused    0000  0     0
# -> 5   unused    0000  0     0
# -> 6   unused    0000  0     0
# -> 7   regular   0600  1     4299210752
# -> 8   regular   0600  1     4194304
# -> 9   unused    0000  0     0
# -> 10  unused    0000  0     0
# -> 11  directory 0700  2     16384
# -> First inode:              11
# -> == part 3: where new inodes go (4 GiB image)
# -> groups 32  inodes per group 8192  flex_bg 16  flex groups 2
# -> path      inode   group  flex
# -> /f1       12      0      0
# -> /f2       13      0      0
# -> /d1       131073  16     1
# -> /d2       131074  16     1
# -> /d3       131075  16     1
# -> /d4       131076  16     1
# -> /d5       131077  16     1
# -> /d6       131078  16     1
# -> /d1/x     131079  16     1
# -> /d2/x     131080  16     1
# -> /d3/x     131081  16     1
# -> /d4/x     131082  16     1
# -> /d5/x     131083  16     1
# -> /d6/x     131084  16     1
# -> /d1/sub   131085  16     1
# -> /d1/sub/y 131086  16     1
# -> identical tables: 5/5 runs
# -> == part 4: reuse with a journal
# -> a 12  b 13  c 14  generation(b) 3442656901
# -> rm b; touch d:  d 13  generation(d) 40596946
# -> d got b's number: 5/5 runs
# -> == part 5: reuse without a journal
# -> a 12  b 13  c 14
# -> rm b; sleep 2; touch d:  d 15
# -> no-sync runs with i_dtime of b in the image file at 61 s: 5/5
# -> sync; waited 61 s since rm; touch e:  e 13
# -> no sync, same wait; touch e:  e 13
# -> vm.dirty_expire_centisecs 3000
# -> d got b's number: 0/5 (sync runs) 0/5 (no-sync runs)
# -> e got b's number: 5/5 (sync runs) 5/5 (no-sync runs)
# -> rm b and touch d in the same second: d got b's number 5/5 runs
# -> rm b; sync; blockdev --flushbufs; sleep 2; touch d: d got b's number 5/5 runs
# -> mkfs -N 16: groups 1  inodes per group 16
# -> files created until ENOSPC: 5, inodes 12 13 14 15 16
# -> full group: rm the file with inode 13; sleep 2; touch d: d got 13 5/5 runs
# -> == part 6: one flex group, first top-level directory
# -> groups 8  inodes per group 8192  flex_bg 16  flex groups 1
# -> variant                        dir    group  runs
# -> A: mkdir dir                   12     0      5/5
# -> B: touch f; mkdir dir          8193   1      5/5
# -> C: touch f; remount; mkdir dir 13     0      5/5
```

</details>

### 2.1. Số inode và st_dev

Phần 1 của output: thư mục gốc của cả hai filesystem đều là inode 2, và file đầu tiên trên mỗi filesystem đều là inode 12. Số inode chỉ duy nhất trong một filesystem. Các filesystem khác nhau có thể dùng cùng số, và đó là lý do hard link không đi qua ranh giới filesystem ([inode(7), mục Inode number](https://manpages.ubuntu.com/manpages/jammy/en/man7/inode.7.html)).

Thứ phân biệt hai file cùng số là `st_dev`, số của thiết bị chứa filesystem ([inode(7), mục Device where inode resides](https://manpages.ubuntu.com/manpages/jammy/en/man7/inode.7.html)). Dòng cuối của phần 1 cho thấy `st_dev` của hai thư mục gốc khác nhau. Ghép hai điều trên lại: muốn biết hai đường dẫn có phải cùng một file, phải so cả cặp (`st_dev`, `st_ino`), không chỉ `st_ino`. MDD so đúng cặp này (mục 13.2). `st_dev` không nằm trên đĩa: nó là số của thiết bị đang chứa filesystem. Cùng một filesystem gắn vào loop device khác, hay USB cắm lại thành thiết bị khác, sẽ có `st_dev` khác, và `st_dev` của overlay ở mục 12 đổi giữa các lần chạy lab. Vì vậy cặp này chỉ so được trong một lần mount. Muốn nhận lại một filesystem qua các lần cắm, dùng UUID trong superblock ([filesystem.md](../filesystem.md#41-superblock) mục 4.1).

### 2.2. Inode dành riêng

Không có inode 0. Inode 1 tới 10 được dành cho các vai trò cố định, và inode 11 theo truyền thống là `lost+found` ([special_inodes.rst dòng 14-37](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/special_inodes.rst?plain=1#L14-L37)). Số inode đầu tiên không dành riêng nằm trong superblock, ở trường `s_first_ino` ([super.rst dòng 145-148](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/super.rst?plain=1#L145-L148)). Phần 2 của output in `First inode: 11`. Cột cuối của bảng dưới là trạng thái đọc được trên image 64 MiB vừa `mkfs`:

<div align="center">

| Inode | Vai trò | Trên image mới |
|---:|:---|:---|
| 1 | Danh sách block hỏng | chưa dùng |
| 2 | Thư mục gốc | thư mục 0755, 3 link, 4096 byte |
| 3, 4 | Quota của user, của group | chưa dùng |
| 5 | Boot loader | chưa dùng |
| 6 | Thư mục undelete | chưa dùng |
| 7 | Resize inode: giữ các block GDT dự phòng | file 0600, 1 link, 4299210752 byte |
| 8 | Journal | file 0600, 1 link, 4194304 byte |
| 9 | Inode `exclude`, cho snapshot | chưa dùng |
| 10 | Inode replica, cho một tính năng ngoài kernel upstream | chưa dùng |
| 11 | `lost+found` | thư mục 0700, 2 link, 16384 byte |

</div>

Mỗi con số trong cột cuối đều giải thích được:

- **Gốc có 3 link.** Một từ entry `.` của chính nó, một từ `..` của chính nó (`..` của gốc trỏ về gốc), một từ `..` của `lost+found`. Quy tắc đếm link của thư mục ở mục 8.2.
- **Journal 4194304 byte** là 1024 block 4 KiB. `mkfs` chọn 1024 block cho filesystem dưới 32768 block ([mkjournal.c dòng 361-362](https://github.com/tytso/e2fsprogs/blob/v1.46.5/lib/ext2fs/mkjournal.c#L361-L362)), và image 64 MiB có 16384 block.
- **`lost+found` 16384 byte** vì `mkfs` mở rộng nó tới ít nhất 16 KiB, để `e2fsck` có sẵn chỗ ghi entry khi cứu file ([mke2fs.c dòng 522-526](https://github.com/tytso/e2fsprogs/blob/v1.46.5/misc/mke2fs.c#L522-L526)).
- **Resize inode 4299210752 byte** là cỡ danh nghĩa. `mkfs` đặt cỡ bằng (1024 × 1024 + 1024 + 12) × 4096 ([res_gdt.c dòng 133-134](https://github.com/tytso/e2fsprogs/blob/v1.46.5/lib/ext2fs/res_gdt.c#L133-L134)). Đó là toàn bộ dải mà block map phủ được bằng 12 con trỏ trực tiếp, một block gián tiếp và một block gián tiếp hai tầng, mỗi block 1024 con trỏ (mục 7.5). Hầu hết dải này là hole, tức vùng của file không có block nào trên đĩa ([sparse_file.md](../sparse_file/sparse_file.md#2-hole-và-kích-thước-file) mục 2).

Gặp một inode dành riêng bị đánh dấu trống trong bitmap, kernel không cấp số đó. Nó báo `reserved inode found cleared`, đánh dấu inode bitmap của group 0 là hỏng, rồi chuyển sang group kế tiếp ([ialloc.c dòng 1068-1074](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L1068-L1074)). Trong lần mount đó, kernel không cấp inode nào trong group 0 nữa ([dòng 1055-1060](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L1055-L1060)).

### 2.3. Cách chọn số cho inode mới

Kernel chọn số cho inode mới qua hai bước: chọn group, rồi chọn bit trống đầu tiên trong inode bitmap của group đó. Số inode là group × `s_inodes_per_group` + chỉ số bit + 1. Bước chọn group đếm theo flex group. Flex group là 2 mũ `s_log_groups_per_flex` group liên tiếp, có bitmap và bảng inode xếp chung ở group đầu (flex_bg, [filesystem.md](../filesystem.md#4-bố-cục-ext4-trên-đĩa) mục 4). `mkfs` mặc định ghép 16 group, như dòng `flex_bg 16` ở phần 3 của output. Với flex_bg, hai hàm chọn group dưới đây so số inode trống, số block trống và số thư mục của từng flex group, không của từng group ([dòng 442-453](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L442-L453)). Hàm nào được gọi tùy kiểu của inode mới ([ialloc.c dòng 1014-1017](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L1014-L1017)):

<div align="center">

| Inode mới là | Hàm chọn group | Quy tắc |
|:---|:---|:---|
| File, symlink, device | `find_group_other` | Group đầu tiên còn inode trống trong flex group của thư mục cha ([dòng 584-613](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L584-L613)) |
| Thư mục con của gốc | `find_group_orlov` | Rải ra flex group khác, theo luật Orlov bên dưới ([dòng 456-508](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L456-L508)) |
| Thư mục ở sâu hơn | `find_group_orlov` | Flex group đầu tiên qua ba ngưỡng bên dưới, tính từ flex group mà thư mục cha cấp inode lần trước ([dòng 512-538](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L512-L538)) |

</div>

Luật Orlov cho thư mục cấp đỉnh gồm ba bước:

1. **Điểm bắt đầu.** Băm tên thư mục bằng half-MD4 với `s_hash_seed` của superblock, rồi lấy dư cho số flex group ([dòng 462-468](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L462-L468)). Cùng tên và cùng seed thì cùng điểm bắt đầu.
2. **Lọc và chọn.** Đi vòng qua mọi flex group từ điểm đó. Bỏ flex group có số inode trống dưới trung bình, hay số block trống dưới trung bình. Trong số còn lại, giữ flex group có ít thư mục nhất ([dòng 469-483](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L469-L483)).
3. **Group cụ thể.** Lấy group đầu tiên còn inode trống trong flex group đã chọn ([dòng 486-508](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L486-L508)). Không flex group nào qua bước 2 thì đi nhánh dự phòng: group đầu tiên, tính từ group của thư mục cha, có số inode trống không dưới trung bình của mọi group ([dòng 540-555](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L540-L555)).

Thư mục ở sâu hơn không qua bước 2. Kernel lấy flex group đầu tiên qua cả ba ngưỡng sau ([dòng 512-537](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L512-L537)):

$$
\begin{aligned}
\texttt{max\_dirs} &= \texttt{ndirs} / n + \texttt{ipg} \cdot \texttt{flex} / 16 \\
\texttt{min\_inodes} &= \texttt{avefreei} - \texttt{ipg} \cdot \texttt{flex} / 4 \\
\texttt{min\_clusters} &= \texttt{avefreec} - \texttt{cpg} \cdot \texttt{flex} / 4
\end{aligned}
$$

Ở đây n là số flex group, ndirs là tổng số thư mục, ipg và cpg là số inode và số block của một group, flex là số group trong một flex group. avefreei và avefreec là số inode trống và số block trống trung bình của một flex group. Flex group bị bỏ qua khi có từ `max_dirs` thư mục trở lên, khi số inode trống dưới `min_inodes`, hay khi số block trống dưới `min_clusters`.

Trong group đã chọn, `find_inode_bit` lấy bit 0 đầu tiên của inode bitmap ([dòng 717-748](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L717-L748)). Phần 3 của output cho thấy cả ba hàng của bảng trên, trên image 4 GiB có 32 group, tức 2 flex group:

- **File ở gốc nằm ở group 0.** `/f1` và `/f2` nhận 12 và 13, hai bit trống đầu tiên của group 0, ngay sau 11 inode dành riêng.
- **Cả sáu thư mục cấp đỉnh vào flex group 1.** Lúc tạo `/d1`, 13 inode đã dùng đều thuộc flex group 0. Flex group 0 còn 16 × 8192 − 13 = 131059 inode trống, dưới trung bình (32 × 8192 − 13) / 2 = 131065 (chia nguyên). Tính từ bộ đếm xấp xỉ ở phần 6 bên dưới, trung bình có thể là (32 × 8192 − 11) / 2 = 131066, vẫn lớn hơn 131059. Flex group 1 là ứng viên duy nhất, nên tên băm ra gì cũng không đổi kết quả. Bước 3 lấy group 16, group đầu của flex group 1, và bit trống đầu tiên của nó là inode 16 × 8192 + 1 = 131073.
- **Con của thư mục ở cùng flex group với cha.** File `x` trong mỗi `/dN`, thư mục `/d1/sub` và file `y` trong nó đều ở group 16. `/d1/sub` ở lại flex group 1 của cha, tức flex group đó qua cả ba ngưỡng. Nó có 6 thư mục, trong khi `max_dirs` không dưới 8192 × 16 / 16 = 8192. Nó còn 16 × 8192 − 12 = 131060 inode trống, trong khi `min_inodes` không quá 131072 − 32768 = 98304.
- **Kết quả lặp lại.** Script chạy phần này 5 lần, mỗi lần một image mới cùng UUID và cùng seed, và cả 5 lần ra cùng một bảng.

Phần 6 cho thấy bước 2 của luật Orlov còn phụ thuộc cách kernel đếm inode trống. Image 1 GiB có 8 group, tức một flex group duy nhất. Thư mục cấp đỉnh đầu tiên được tạo trong ba ca, mỗi ca 5 lần trên image mới, và mỗi ca cho một kết quả ở cả 5 lần:

1. **`mkdir` là thao tác đầu tiên: inode 12, group 0.** Trung bình là tổng inode trống chia cho một flex group, nên bằng đúng số inode trống của flex group đó, 65536 − 11 = 65525. Flex group không dưới trung bình, nên qua bước 2.
2. **`touch f` rồi `mkdir`: inode 8193, group 1.** Trung bình lấy từ bộ đếm inode trống của cả filesystem, đọc bằng `percpu_counter_read_positive` ([dòng 449-450](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L449-L450)). Bộ đếm này giữ phần thay đổi riêng ở từng CPU, và chỉ cộng vào tổng khi phần đó vượt một ngưỡng ([percpu_counter.c dòng 94-98](https://github.com/torvalds/linux/blob/v6.8/lib/percpu_counter.c#L94-L98)). Vì vậy nó còn đọc 65525 dù `f` đã lấy một inode. `f` rỗng nên không lấy block nào, và điều kiện về block trống của bước 2 vẫn qua. Số inode trống của flex group thì chính xác, 65524, dưới trung bình, nên flex group bị loại. Nhánh dự phòng so với trung bình theo group, 65525 / 8 = 8190 khi chia nguyên. Group 0 còn 8192 − 12 = 8180 inode trống, dưới trung bình, nên thư mục vào group 1.
3. **`touch f`, mount lại, rồi `mkdir`: inode 13, group 0.** Lúc mount, kernel đặt bộ đếm bằng tổng chính xác đọc từ các descriptor ([super.c dòng 1230-1233](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L1230-L1233)). Trung bình thành 65524, bằng số của flex group, nên flex group lại qua bước 2.

Ca 2 và ca 3 chỉ khác nhau ở lần mount lại. Mount lại không đổi gì trên đĩa, chỉ đặt lại bộ đếm. Kernel không in bộ đếm ra, nên bằng chứng là sự khác nhau giữa hai ca đó.

Hệ quả thực tế: số inode cho biết inode nằm ở group nào, và kernel đặt dữ liệu của file gần group của inode ([filesystem.md](../filesystem.md#63-chỗ-đặt-dữ-liệu) mục 6.3). Tài liệu ext4 nêu ý đồ của hai quy tắc ([allocators.rst dòng 38-53](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/allocators.rst?plain=1#L38-L53)). Người thiết kế giả định rằng các file trong một thư mục có thể liên quan nhau, nên giữ chúng trong cùng một group. Thư mục con của gốc được đặt vào group ít tải nhất, để thư mục cấp đỉnh rải đều ra cả đĩa.

### 2.4. Dùng lại số inode

Xoá một file trả bit của nó trong inode bitmap. Có journal thì bit đó lại là ứng viên ngay ở lần cấp kế tiếp, và được chọn nếu nó là bit trống đầu tiên của group. Phần 4 của output: `b` là inode 13, sau `rm b` thì `d` nhận đúng 13, ở cả 5 lần chạy. Không có journal thì `find_inode_bit` bỏ qua inode vừa xoá ([dòng 717-748](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L717-L748)). Comment trong source nêu lý do: chưa chắc block bảng inode chứa nó đã được ghi xuống đĩa ([dòng 665-672](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L665-L672)). Có journal thì không cần chờ, vì thay đổi trên bảng inode của cả lần xoá lẫn lần tạo đều đi qua journal, và replay sau sự cố ghi lại chúng theo đúng thứ tự commit ([filesystem.md](../filesystem.md#82-replay-sau-sự-cố) mục 8.2). Kernel chỉ bật phép kiểm này khi filesystem không có journal ([dòng 720](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L720)).

Quy tắc "vừa xoá" nằm ở hàm `recently_deleted`. Hàm tìm block bảng inode chứa inode đó trong buffer cache. Không thấy thì nó coi block đã được ghi ra đĩa, và inode không bị coi là vừa xoá ([dòng 688-694](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L688-L694)). Thấy thì inode là vừa xoá khi ([dòng 704-711](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L704-L711)):

$$
\texttt{dtime} < \text{now} < \texttt{dtime} + 60 + 300 \cdot [\text{inode table block dirty}]
$$

Ở đây `dtime` là thời điểm xoá ghi trong inode (mục 4.1), now là thời điểm tạo file mới, cả hai tính bằng giây. Số 60 là `RECENTCY_MIN`. Số 300 là `RECENTCY_DIRTY`, chỉ cộng thêm khi block đó chưa được ghi xuống đĩa. Còn một ngoại lệ: group không còn bit trống nào khác thì `find_inode_bit` vẫn lấy inode vừa xoá ([dòng 739-748](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L739-L748)). Phần 5 của output chạy từng nhánh:

<div align="center">

| Lần tạo | Điều kiện | Kết quả | Số lần |
|:---|:---|:---|---:|
| `touch d` 2 giây sau `rm b` | dtime < now < dtime + 60 | `d` nhận 15, không nhận 13 | 0/5 nhận 13 |
| `touch e` 61 giây sau `rm b`, có `sync` | now ≥ dtime + 60 | `e` nhận 13 | 5/5 |
| `touch e` 61 giây sau `rm b`, không `sync` | như trên, block đã được writeback ghi | `e` nhận 13 | 5/5 |
| `touch d` cùng giây với `rm b` | dtime = now, vế trái sai | `d` nhận 13 | 5/5 |
| `touch d` 2 giây sau `rm b; sync; blockdev --flushbufs` | block không còn trong buffer cache | `d` nhận 13 | 5/5 |
| `touch d` 2 giây sau khi xoá inode 13, trên image 16 inode đã đầy | group không còn bit trống khác | `d` nhận 13 | 5/5 |

</div>

Nhánh +300 giây không xảy ra trong lab. Writeback của kernel ghi block bẩn sau 30 giây (`vm.dirty_expire_centisecs 3000` trong output), nên tới giây thứ 61 block đã sạch. Nhánh đó chỉ có tác dụng khi writeback bị chậm hơn 60 giây.

Số được dùng lại, nhưng inode mới khác inode cũ ở trường `i_generation`. Phần 4 in generation của `b` là 3442656901, của `d` là 40596946. Kernel đặt generation bằng một số ngẫu nhiên mỗi khi cấp inode ([ialloc.c dòng 1284](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L1284)). NFS dùng cặp số inode và generation làm file handle: handle mang generation cũ thì bị từ chối với `ESTALE` ([super.c dòng 1541-1556](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L1541-L1556)).

> **Số inode được cấp lại.** Cặp (`st_dev`, `st_ino`) chỉ định danh một file trong lúc file đó còn tồn tại. Lưu cặp này để nhận lại file về sau có thể trỏ nhầm sang một file mới.

## 3. Vị trí inode trên đĩa

Kernel tìm inode theo số bằng ba phép tính, không cần bảng tra. Không có inode 0, nên phép tính bắt đầu từ n − 1 ([inodes.rst dòng 484-491](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/inodes.rst?plain=1#L484-L491)):

$$
\begin{aligned}
\text{group} &= \lfloor (n - 1) / \texttt{s\_inodes\_per\_group} \rfloor \\
\text{index} &= (n - 1) \bmod \texttt{s\_inodes\_per\_group} \\
\text{byte} &= \texttt{bg\_inode\_table} \times \text{block size} + \text{index} \times \texttt{s\_inode\_size}
\end{aligned}
$$

Ở đây n là số inode. `s_inodes_per_group` và `s_inode_size` nằm trong superblock ở offset `0x28` và `0x58` ([super.rst dòng 72-75](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/super.rst?plain=1#L72-L75), [dòng 149-152](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/super.rst?plain=1#L149-L152)). `bg_inode_table` là block đầu của bảng inode của group đó, đọc từ descriptor của group: 32 bit thấp ở offset `0x8`, 32 bit cao ở offset `0x28` khi descriptor dài 64 byte ([group_descr.rst dòng 61-64](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/group_descr.rst?plain=1#L61-L64), [dòng 121-124](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/group_descr.rst?plain=1#L121-L124)). Bảng mô tả group bắt đầu ở block ngay sau superblock khi filesystem không bật tính năng `meta_bg` ([filesystem.md](../filesystem.md#42-bảng-mô-tả-group) mục 4.2). Có `meta_bg` thì descriptor nằm rải theo từng meta group, nên hai chương trình trong note từ chối image đó với dòng `meta_bg is not supported`. Kernel tính đúng như vậy trong `__ext4_get_inode_loc` ([inode.c dòng 4347-4367](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4347-L4367)).

Script dưới đây tạo image `locate.img` 1 GiB cho mục 3, 4 và 5. Nó tạo qua kernel một file 13 byte, một thư mục, một FIFO, một device file, một file set-uid, một thư mục sticky và một symlink, rồi in số inode và `i_mode` của từng file. Phần cuối đổi một byte của inode 12 trên một bản sao `bad.img`, dùng cho mục 4.2. Năm bản sao khác mỗi bản sửa một trường của inode đó, dùng cho mục 4.3.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Builds locate.img (1 GiB ext4), creates one file of each type in a fixed order
# and prints each file's inode number with its raw mode. Then it copies the
# image to bad.img, changes one byte of /hello.txt's inode (i_size_lo
# 13 -> 12) and shows how the kernel reacts when it reads that inode.
# Five more copies each get one bad field of that inode, with a valid
# checksum, to run the other field checks of the kernel's __ext4_iget().
# Runs as root in a throwaway container, from the directory that holds it:
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/locate.sh
set -euo pipefail
export LC_ALL=C
cd /work

uuid=6c1f2e9a-4b7d-4c3e-9a51-2d8f0b7e3c41
seed=0f3b8d2e-71a4-4e6c-b95d-c4a2e1f07d98
loop=""

cleanup() {
    if mountpoint -q /mnt; then umount /mnt; fi
    if [ -n "$loop" ]; then losetup -d "$loop"; fi
}
trap cleanup EXIT

attach() {
    loop=$(losetup --find --show "$@")
    if ! [[ $loop =~ ^/dev/loop[0-9]+$ ]]; then echo "unexpected device $loop"; exit 1; fi
}

detach() {
    umount /mnt
    losetup -d "$loop"
    loop=""
}

# Mounts image $1 read-only, reads /hello.txt, prints the error and the
# kernel lines this read produced for the loop device.
read_hello() {
    attach --read-only "$1"
    local name=${loop#/dev/}
    mount -o ro "$loop" /mnt
    # A unique line in the kernel log separates the messages of this cat from older ones.
    local marker="inode-lab-mark-$(date +%s%N)"
    echo "$marker" > /dev/kmsg
    if cat /mnt/hello.txt; then echo "cat: ok"; else echo "cat exit status $?"; fi 2>&1
    echo "kernel:"
    dmesg --notime | awk -v m="$marker" 'found { print } index($0, m) { found = 1 }' |
        grep -wF "$name" | sed "s/$name/<loop>/g"
    detach
}

make_files() {
    printf 'hello, inode\n' > hello.txt
    mkdir dir
    mkfifo fifo
    mknod null c 1 3
    touch suid && chmod 4755 suid
    mkdir sticky && chmod 1777 sticky
    ln -s hello.txt link
}

echo "== mkfs.ext4 -q -F -b 4096 -U $uuid -E hash_seed=$seed,lazy_itable_init=0 locate.img"
rm -f locate.img bad.img case.img
truncate -s 1G locate.img
mkfs.ext4 -q -F -b 4096 -U "$uuid" -E "hash_seed=$seed,lazy_itable_init=0" locate.img

attach locate.img
mount "$loop" /mnt
(cd /mnt && make_files)
echo "== stat -c '%i %f %A %n'"
printf '%-5s %-6s %-10s %s\n' ino mode ls-mode name
for f in hello.txt dir fifo null suid sticky link; do
    stat -c '%i %f %A %n' "/mnt/$f" | while read -r ino mode text name; do
        printf '%-5s %-6s %-10s %s\n' "$ino" "$mode" "$text" "${name#/mnt/}"
    done
done
detach

echo "== flip i_size_lo of inode 12 in bad.img"
cp --sparse=always locate.img bad.img
imap=$(debugfs -R "imap <12>" bad.img 2>/dev/null)
echo "$imap" | sed 's/^\t/  /'
block=$(echo "$imap" | sed -n 's/.*located at block \([0-9]*\), offset \(0x[0-9a-f]*\).*/\1/p')
offset=$(echo "$imap" | sed -n 's/.*located at block \([0-9]*\), offset \(0x[0-9a-f]*\).*/\2/p')
pos=$((block * 4096 + offset + 4))
before=$(od -An -tu1 -j "$pos" -N1 bad.img | tr -d ' ')
printf '\x0c' | dd of=bad.img bs=1 seek="$pos" conv=notrunc status=none
after=$(od -An -tu1 -j "$pos" -N1 bad.img | tr -d ' ')
echo "byte $block*4096 + $offset + 4 = $pos: $before -> $after"

echo "== mount bad.img read-only, cat /mnt/hello.txt"
read_hello bad.img

# Five more cases: debugfs changes one field and recomputes the inode checksum,
# so only the check of that field in the kernel can fail.
for change in "extra_isize 34" "links_count 0" "size_hi 0x80000000" "mode 0xf1a4" "file_acl 1"; do
    echo "== sif <12> $change, mount read-only, cat /mnt/hello.txt"
    cp --sparse=always locate.img case.img
    debugfs -w -R "sif <12> $change" case.img 2>/dev/null
    stat=$(debugfs -R "stat <12>" case.img 2>&1)
    shown='Type: [a-z]+( [a-z]+)?|Project: +[0-9]+ +Size: [0-9]+|^File ACL: [0-9]+|^Links: [0-9]+'
    echo "$stat" | grep -oE "$shown|^Size of extra inode fields: [0-9]+" |
        sed 's/Project: *[0-9]* *//' | paste -sd ',' | sed 's/,/, /g; s/^/debugfs stat: /'
    echo "debugfs stat: $(echo "$stat" | grep -c "checksum does not match" || true) checksum errors"
    read_hello case.img
done
rm -f case.img
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/locate.sh
# -> == mkfs.ext4 -q -F -b 4096 -U 6c1f2e9a-4b7d-4c3e-9a51-2d8f0b7e3c41 -E hash_seed=0f3b8d2e-71a4-4e6c-b95d-c4a2e1f07d98,lazy_itable_init=0 locate.img
# -> == stat -c '%i %f %A %n'
# -> ino   mode   ls-mode    name
# -> 12    81a4   -rw-r--r-- hello.txt
# -> 8193  41ed   drwxr-xr-x dir
# -> 13    11a4   prw-r--r-- fifo
# -> 14    21a4   crw-r--r-- null
# -> 15    89ed   -rwsr-xr-x suid
# -> 8194  43ff   drwxrwxrwt sticky
# -> 16    a1ff   lrwxrwxrwx link
# -> == flip i_size_lo of inode 12 in bad.img
# -> Inode 12 is part of block group 0
# ->   located at block 145, offset 0x0b00
# -> byte 145*4096 + 0x0b00 + 4 = 596740: 13 -> 12
# -> == mount bad.img read-only, cat /mnt/hello.txt
# -> cat: /mnt/hello.txt: Bad message
# -> cat exit status 1
# -> kernel:
# -> EXT4-fs error (device <loop>): ext4_lookup:1855: inode #12: comm cat: iget: checksum invalid
# -> == sif <12> extra_isize 34, mount read-only, cat /mnt/hello.txt
# -> debugfs stat: Type: regular, Size: 13, File ACL: 0, Links: 1, Size of extra inode fields: 34
# -> debugfs stat: 0 checksum errors
# -> cat: /mnt/hello.txt: Structure needs cleaning
# -> cat exit status 1
# -> kernel:
# -> EXT4-fs error (device <loop>): ext4_lookup:1855: inode #12: comm cat: iget: bad extra_isize 34 (inode size 256)
# -> == sif <12> links_count 0, mount read-only, cat /mnt/hello.txt
# -> debugfs stat: Type: regular, Size: 13, File ACL: 0, Links: 0, Size of extra inode fields: 32
# -> debugfs stat: 0 checksum errors
# -> cat: /mnt/hello.txt: Structure needs cleaning
# -> cat exit status 1
# -> kernel:
# -> EXT4-fs error (device <loop>): ext4_lookup:1857: inode #2: comm cat: deleted inode referenced: 12
# -> == sif <12> size_hi 0x80000000, mount read-only, cat /mnt/hello.txt
# -> debugfs stat: Type: regular, Size: 9223372036854775821, File ACL: 0, Links: 1, Size of extra inode fields: 32
# -> debugfs stat: 0 checksum errors
# -> cat: /mnt/hello.txt: Structure needs cleaning
# -> cat exit status 1
# -> kernel:
# -> EXT4-fs error (device <loop>): ext4_lookup:1855: inode #12: comm cat: iget: bad i_size value: -9223372036854775795
# -> == sif <12> mode 0xf1a4, mount read-only, cat /mnt/hello.txt
# -> debugfs stat: Type: bad type, Size: 13, File ACL: 0, Links: 1, Size of extra inode fields: 32
# -> debugfs stat: 0 checksum errors
# -> cat: /mnt/hello.txt: Structure needs cleaning
# -> cat exit status 1
# -> kernel:
# -> EXT4-fs error (device <loop>): ext4_lookup:1855: inode #12: comm cat: iget: bogus i_mode (170644)
# -> == sif <12> file_acl 1, mount read-only, cat /mnt/hello.txt
# -> debugfs stat: Type: regular, Size: 13, File ACL: 1, Links: 1, Size of extra inode fields: 32
# -> debugfs stat: 0 checksum errors
# -> cat: /mnt/hello.txt: Structure needs cleaning
# -> cat exit status 1
# -> kernel:
# -> EXT4-fs error (device <loop>): ext4_lookup:1855: inode #12: comm cat: iget: bad extended attribute block 1
```

</details>

Các file nhận 12 tới 16 theo thứ tự tạo. Hai thư mục cấp đỉnh nhận 8193 và 8194, hai inode đầu của group 1. Image này giống image ở phần 6 của mục 2, và `hello.txt` được tạo trước `/dir`, như ca 2 ở mục 2.3: luật Orlov loại flex group duy nhất, rồi nhánh dự phòng chọn group 1.

Chương trình C++ dưới đây đọc image bằng byte thô, không qua kernel hay thư viện ext4 nào. Chế độ `loc` làm đúng ba phép tính trên và in từng bước. Chế độ `dump` và `fields` in và giải mã cả 256 byte (mục 4.1). Chế độ `csum` tự tính lại checksum (mục 4.2).

<details>
<summary>Code</summary>

```cpp
// Finds an ext4 inode from its number with arithmetic only, dumps its raw
// bytes, decodes every field of struct ext4_inode (offsets 0x00-0x9F), and
// recomputes its metadata_csum checksum the way Linux 6.8 does.
// Standard library only. locate.img and bad.img come from locate.sh. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra inode.cpp -o inode && ./inode locate.img 12
// Usage: ./inode IMAGE INO [loc|dump|fields|csum]   (no mode = all four)

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <string>
#include <vector>

using Bytes = std::vector<uint8_t>;

uint32_t le16(const Bytes& b, size_t off) { return b[off] | b[off + 1] << 8; }
uint32_t le32(const Bytes& b, size_t off) { return le16(b, off) | le16(b, off + 2) << 16; }

// Reflected CRC32C, polynomial 0x82F63B78. No inversion inside: the caller
// passes the seed, like the kernel's ext4_chksum().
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

// ---- image and superblock ----

struct Fs {
    std::ifstream file;
    Bytes sb;
    uint32_t block_size = 0;
    uint32_t inodes_per_group = 0;
    uint32_t inode_size = 0;
    uint32_t desc_size = 32;

    Bytes read(uint64_t off, size_t n) {
        Bytes b(n);
        file.seekg(off);
        file.read(reinterpret_cast<char*>(b.data()), n);
        return b;
    }
};

bool open_fs(Fs& fs, const char* path) {
    fs.file.open(path, std::ios::binary);
    if (!fs.file) return false;
    fs.sb = fs.read(1024, 1024);
    if (le16(fs.sb, 0x38) != 0xEF53) return false;
    if (le32(fs.sb, 0x60) & 0x10) {  // INCOMPAT_META_BG: the descriptor table is split up
        fprintf(stderr, "%s: meta_bg is not supported\n", path);
        exit(1);
    }
    fs.block_size = 1024u << le32(fs.sb, 0x18);
    fs.inodes_per_group = le32(fs.sb, 0x28);
    fs.inode_size = le16(fs.sb, 0x58);
    if (le32(fs.sb, 0x60) & 0x80) fs.desc_size = le16(fs.sb, 0xFE);  // INCOMPAT_64BIT
    return true;
}

// ---- loc: where inode n lives ----

struct Location {
    uint32_t group, index;
    uint64_t desc_off, table_lo, table_hi, table, block, in_block, abs;
};

Location locate(Fs& fs, uint32_t n) {
    Location l{};
    l.group = (n - 1) / fs.inodes_per_group;
    l.index = (n - 1) % fs.inodes_per_group;
    uint64_t gdt = uint64_t(le32(fs.sb, 0x14) + 1) * fs.block_size;  // block after the superblock
    l.desc_off = gdt + uint64_t(l.group) * fs.desc_size;
    Bytes gd = fs.read(l.desc_off, fs.desc_size);
    l.table_lo = le32(gd, 0x08);
    l.table_hi = fs.desc_size >= 64 ? le32(gd, 0x28) : 0;
    l.table = l.table_hi << 32 | l.table_lo;
    uint64_t byte_in_table = uint64_t(l.index) * fs.inode_size;
    l.block = l.table + byte_in_table / fs.block_size;
    l.in_block = byte_in_table % fs.block_size;
    l.abs = l.block * fs.block_size + l.in_block;
    return l;
}

void print_loc(Fs& fs, uint32_t n, const Location& l) {
    printf("== loc: inode %u\n", n);
    printf("s_inodes_per_group %u, s_inode_size %u, s_desc_size %u, block size %u\n",
           fs.inodes_per_group, fs.inode_size, fs.desc_size, fs.block_size);
    printf("group = (n - 1) / s_inodes_per_group = (%u - 1) / %u = %u\n", n, fs.inodes_per_group, l.group);
    printf("index = (n - 1) %% s_inodes_per_group = (%u - 1) %% %u = %u\n", n, fs.inodes_per_group, l.index);
    printf("descriptor at byte %u * %u + %u * %u = %llu\n", le32(fs.sb, 0x14) + 1, fs.block_size,
           l.group, fs.desc_size, (unsigned long long)l.desc_off);
    printf("bg_inode_table = lo %llu | hi %llu << 32 = %llu\n", (unsigned long long)l.table_lo,
           (unsigned long long)l.table_hi, (unsigned long long)l.table);
    printf("block  = %llu + %u * %u / %u = %llu\n", (unsigned long long)l.table, l.index,
           fs.inode_size, fs.block_size, (unsigned long long)l.block);
    printf("offset = %u * %u %% %u = 0x%04llx\n", l.index, fs.inode_size, fs.block_size,
           (unsigned long long)l.in_block);
    printf("byte in image = %llu * %u + 0x%04llx = %llu\n", (unsigned long long)l.block, fs.block_size,
           (unsigned long long)l.in_block, (unsigned long long)l.abs);
}

// ---- dump ----

void print_dump(const Bytes& raw) {
    printf("== dump: %zu bytes\n", raw.size());
    for (size_t off = 0; off < raw.size(); off += 16) {
        printf("%03zx:", off);
        for (size_t i = off; i < off + 16; i++) printf(i % 16 == 8 ? "  %02x" : " %02x", raw[i]);
        printf("\n");
    }
}

// ---- fields ----

std::string fmt(const char* f, unsigned long long a, unsigned long long b = 0, unsigned long long c = 0) {
    char s[160];
    snprintf(s, sizeof s, f, a, b, c);
    return s;
}

std::string raw_bytes(const Bytes& raw, uint32_t off, uint32_t size) {
    std::string s;
    for (uint32_t i = 0; i < size; i++) s += fmt(i ? " %02llx" : "%02llx", raw[off + i]);
    return s;
}

std::string utc_date(int64_t sec) {
    time_t t = sec;
    char s[40];
    strftime(s, sizeof s, "%Y-%m-%d %H:%M:%S UTC", gmtime(&t));
    return s;
}

std::string mode_text(uint32_t m) {
    struct Type { uint32_t v; const char* name; };
    const Type types[] = {{0x1000, "fifo"}, {0x2000, "char dev"}, {0x4000, "directory"}, {0x6000, "block dev"},
                          {0x8000, "regular"}, {0xA000, "symlink"}, {0xC000, "socket"}};
    std::string s = fmt("0x%04llx = 0x%04llx", m, m & 0xF000);
    for (const Type& t : types)
        if ((m & 0xF000) == t.v) s += std::string(" (") + t.name + ")";
    if (m & 0x800) s += " + 0x800 (set-uid)";
    if (m & 0x400) s += " + 0x400 (set-gid)";
    if (m & 0x200) s += " + 0x200 (sticky)";
    return s + fmt(" + 0%03llo", m & 0777);
}

std::string flag_text(uint32_t f) {
    struct Bit { uint32_t v; const char* name; };
    const Bit bits[] = {{0x10, "IMMUTABLE"}, {0x20, "APPEND"}, {0x80, "NOATIME"}, {0x1000, "INDEX"},
                        {0x40000, "HUGE_FILE"}, {0x80000, "EXTENTS"}, {0x200000, "EA_INODE"},
                        {0x10000000, "INLINE_DATA"}};
    std::string s = fmt("0x%llx", f);
    for (const Bit& b : bits)
        if (f & b.v) { s += std::string(" ") + b.name; f &= ~b.v; }
    if (f) s += fmt(" other:0x%llx", f);
    return s;
}

std::string time_extra(uint32_t x) {
    return fmt("ns %llu, epoch bits %llu", x >> 2, x & 3);
}

struct Field { uint32_t off, size; const char* name; };

const std::vector<Field> fields = {
    {0x00, 2, "i_mode"}, {0x02, 2, "i_uid"}, {0x04, 4, "i_size_lo"}, {0x08, 4, "i_atime"},
    {0x0C, 4, "i_ctime"}, {0x10, 4, "i_mtime"}, {0x14, 4, "i_dtime"}, {0x18, 2, "i_gid"},
    {0x1A, 2, "i_links_count"}, {0x1C, 4, "i_blocks_lo"}, {0x20, 4, "i_flags"}, {0x24, 4, "l_i_version"},
    {0x28, 60, "i_block"}, {0x64, 4, "i_generation"}, {0x68, 4, "i_file_acl_lo"}, {0x6C, 4, "i_size_high"},
    {0x70, 4, "i_obso_faddr"}, {0x74, 2, "l_i_blocks_high"}, {0x76, 2, "l_i_file_acl_high"},
    {0x78, 2, "l_i_uid_high"}, {0x7A, 2, "l_i_gid_high"}, {0x7C, 2, "l_i_checksum_lo"},
    {0x7E, 2, "l_i_reserved"}, {0x80, 2, "i_extra_isize"}, {0x82, 2, "i_checksum_hi"},
    {0x84, 4, "i_ctime_extra"}, {0x88, 4, "i_mtime_extra"}, {0x8C, 4, "i_atime_extra"},
    {0x90, 4, "i_crtime"}, {0x94, 4, "i_crtime_extra"}, {0x98, 4, "i_version_hi"}, {0x9C, 4, "i_projid"}};

std::string blocks_text(Fs& fs, const Bytes& raw) {
    uint64_t lo = le32(raw, 0x1C), hi = le16(raw, 0x74);
    if (!(le32(fs.sb, 0x64) & 0x8)) return fmt("%llu x 512-byte sectors (no huge_file feature)", lo);
    uint64_t n = hi << 32 | lo;
    if (le32(raw, 0x20) & 0x40000) return fmt("lo | hi << 32 = %llu fs blocks (HUGE_FILE)", n);
    return fmt("lo | hi << 32 = %llu x 512-byte sectors = %llu bytes", n, n * 512);
}

std::string decode(Fs& fs, const Bytes& raw, const Field& f) {
    std::string name = f.name;
    uint32_t v = f.size == 2 ? le16(raw, f.off) : f.size == 4 ? le32(raw, f.off) : 0;
    if (name == "i_mode") return mode_text(v);
    if (name == "i_uid") return fmt("uid = lo | l_i_uid_high << 16 = %llu", v | le16(raw, 0x78) << 16);
    if (name == "i_gid") return fmt("gid = lo | l_i_gid_high << 16 = %llu", v | le16(raw, 0x7A) << 16);
    if (name == "i_size_lo")
        return fmt("size = lo | i_size_high << 32 = %llu bytes", uint64_t(le32(raw, 0x6C)) << 32 | v);
    if (name == "i_atime" || name == "i_ctime" || name == "i_mtime" || name == "i_crtime")
        return std::to_string(int32_t(v)) + " = " + utc_date(int32_t(v));
    if (name == "i_dtime") return v ? std::to_string(v) + " = " + utc_date(v) : "0 (not deleted)";
    if (name == "i_blocks_lo") return blocks_text(fs, raw);
    if (name == "i_flags") return flag_text(v);
    if (name == "i_block") return "first 12: " + raw_bytes(raw, 0x28, 12);
    if (name == "i_generation") return fmt("%llu = 0x%08llx", v, v);
    if (name == "i_file_acl_lo")
        return fmt("xattr block = lo | hi << 32 = %llu", uint64_t(le16(raw, 0x76)) << 32 | v);
    if (name == "l_i_checksum_lo" || name == "i_checksum_hi") return fmt("0x%04llx", v);
    if (name == "i_extra_isize") return fmt("%llu: fields end at 128 + %llu = %llu", v, v, 128 + v);
    if (name.size() > 6 && name.compare(name.size() - 6, 6, "_extra") == 0) return time_extra(v);
    if (name == "i_version_hi")
        return fmt("i_version = hi << 32 | l_i_version = %llu", uint64_t(v) << 32 | le32(raw, 0x24));
    return std::to_string(v);
}

void print_fields(Fs& fs, const Bytes& raw) {
    uint32_t end = 128 + le16(raw, 0x80);
    printf("== fields\n%-4s %-4s %-17s %-11s %s\n", "off", "size", "name", "raw", "value");
    for (const Field& f : fields) {
        std::string raw_col = f.size > 4 ? fmt("(%llu bytes)", f.size) : raw_bytes(raw, f.off, f.size);
        std::string value = f.off >= end ? "(beyond i_extra_isize: not part of this inode)" : decode(fs, raw, f);
        printf("0x%02x %-4u %-17s %-11s %s\n", f.off, f.size, f.name, raw_col.c_str(), value.c_str());
    }
    bool magic = end + 4 <= raw.size() && le32(raw, end) == 0xEA020000u;
    printf("0x%02x %-4u %-17s %-11s %s\n", end, fs.inode_size - end, "(in-inode xattrs)",
           end + 4 <= raw.size() ? raw_bytes(raw, end, 4).c_str() : "",
           magic ? "magic 0xEA020000: xattrs present" : "no magic 0xEA020000: no xattrs");
}

// ---- csum: Linux 6.8 ext4_inode_csum() with the seed from __ext4_iget() ----

void csum_line(const char* label, const std::string& expr, uint32_t v) {
    printf("%-11s = %-41s = 0x%08x\n", label, expr.c_str(), v);
}

void print_csum(Fs& fs, uint32_t n, Bytes raw) {
    printf("== csum\n");
    const uint8_t test[] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    printf("self-test: ~crc32c(~0, \"123456789\") = 0x%08x\n", ~crc32c(~0u, test, 9));
    uint32_t seed;
    if (le32(fs.sb, 0x60) & 0x2000) {
        seed = le32(fs.sb, 0x270);
        csum_line("seed", "s_checksum_seed (INCOMPAT_CSUM_SEED)", seed);
    } else {
        seed = crc32c(~0u, &fs.sb[0x68], 16);
        csum_line("seed", "crc32c(0xffffffff, s_uuid)", seed);
    }
    Bytes ino = {uint8_t(n), uint8_t(n >> 8), uint8_t(n >> 16), uint8_t(n >> 24)};
    uint32_t c = crc32c(seed, ino.data(), 4);
    csum_line("+ inode no", fmt("crc32c(seed, le32(%llu) = ", n) + raw_bytes(ino, 0, 4) + ")", c);
    uint32_t i_csum_seed = crc32c(c, &raw[0x64], 4);
    csum_line("i_csum_seed", "crc32c(prev, i_generation " + raw_bytes(raw, 0x64, 4) + ")", i_csum_seed);
    bool has_hi = fs.inode_size > 128 && 0x84 <= 128 + le16(raw, 0x80);
    uint32_t stored = le16(raw, 0x7C) | (has_hi ? le16(raw, 0x82) << 16 : 0);
    raw[0x7C] = raw[0x7D] = 0;
    if (has_hi) raw[0x82] = raw[0x83] = 0;
    uint32_t calc = crc32c(i_csum_seed, raw.data(), raw.size());
    csum_line("computed", fmt("crc32c(i_csum_seed, %llu inode bytes)", raw.size()), calc);
    printf("%-11s   (bytes 0x7c-0x7d%s read as zero)\n", "", has_hi ? " and 0x82-0x83" : "");
    if (!has_hi) calc &= 0xFFFF;
    csum_line("stored", "i_checksum_hi << 16 | l_i_checksum_lo", stored);
    printf("%s\n", calc == stored ? "match" : "MISMATCH");
}

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s IMAGE INO [loc|dump|fields|csum]\n", argv[0]);
        return 2;
    }
    Fs fs;
    if (!open_fs(fs, argv[1])) {
        fprintf(stderr, "%s: not an ext4 image\n", argv[1]);
        return 1;
    }
    uint32_t n = std::stoul(argv[2]);
    std::string mode = argc > 3 ? argv[3] : "all";
    Location l = locate(fs, n);
    Bytes raw = fs.read(l.abs, fs.inode_size);
    if (mode == "loc" || mode == "all") print_loc(fs, n, l);
    if (mode == "dump" || mode == "all") print_dump(raw);
    if (mode == "fields" || mode == "all") print_fields(fs, raw);
    if (mode == "csum" || mode == "all") print_csum(fs, n, raw);
    return 0;
}
```

</details>

Output dưới đây tính vị trí của inode 12 và inode 8200, rồi so với lệnh `imap` của debugfs ([debugfs(8), mục COMMANDS](https://manpages.ubuntu.com/manpages/jammy/en/man8/debugfs.8.html)):

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra inode.cpp -o inode && ./inode locate.img 12 loc
# -> == loc: inode 12
# -> s_inodes_per_group 8192, s_inode_size 256, s_desc_size 64, block size 4096
# -> group = (n - 1) / s_inodes_per_group = (12 - 1) / 8192 = 0
# -> index = (n - 1) % s_inodes_per_group = (12 - 1) % 8192 = 11
# -> descriptor at byte 1 * 4096 + 0 * 64 = 4096
# -> bg_inode_table = lo 145 | hi 0 << 32 = 145
# -> block  = 145 + 11 * 256 / 4096 = 145
# -> offset = 11 * 256 % 4096 = 0x0b00
# -> byte in image = 145 * 4096 + 0x0b00 = 596736
debugfs -R "imap <12>" locate.img
# -> debugfs 1.46.5 (30-Dec-2021)
# -> Inode 12 is part of block group 0
# -> 	located at block 145, offset 0x0b00
./inode locate.img 8200 loc
# -> == loc: inode 8200
# -> s_inodes_per_group 8192, s_inode_size 256, s_desc_size 64, block size 4096
# -> group = (n - 1) / s_inodes_per_group = (8200 - 1) / 8192 = 1
# -> index = (n - 1) % s_inodes_per_group = (8200 - 1) % 8192 = 7
# -> descriptor at byte 1 * 4096 + 1 * 64 = 4160
# -> bg_inode_table = lo 657 | hi 0 << 32 = 657
# -> block  = 657 + 7 * 256 / 4096 = 657
# -> offset = 7 * 256 % 4096 = 0x0700
# -> byte in image = 657 * 4096 + 0x0700 = 2692864
debugfs -R "imap <8200>" locate.img
# -> debugfs 1.46.5 (30-Dec-2021)
# -> Inode 8200 is part of block group 1
# -> 	located at block 657, offset 0x0700
```

</details>

Hai phép tính khớp với debugfs từng số:

- **Inode 12.** Group 0, index 11. Descriptor của group 0 nằm ở byte 4096, đầu block 1. Bảng inode của group 0 bắt đầu ở block 145. Một block 4096 byte chứa 4096 / 256 = 16 inode, nên inode có index 11 nằm trong block đầu của bảng, ở offset 11 × 256 = 2816 = `0x0b00`.
- **Inode 8200.** Group 1, index 7, descriptor ở byte 4096 + 64 = 4160. Bảng inode của group 1 bắt đầu ở block 657, vẫn nằm trong group 0. Đó là flex_bg: bảng inode của 8 group xếp liền nhau từ block 145, mỗi bảng dài 8192 × 256 / 4096 = 512 block, nên bảng thứ hai bắt đầu ở 145 + 512 = 657.
- **Inode chưa dùng vẫn có chỗ.** Inode 8200 chưa được cấp, nhưng chỗ của nó đã có sẵn trong bảng từ lúc `mkfs`. Số lượng inode của mỗi group vì vậy cố định (mục 11).

Hình dưới vẽ lại đường đi từ số inode tới byte trên đĩa của hai inode trên:

<p align="center">
  <img src="images/locate.svg" alt="Tìm inode 12 và inode 8200 trên image 1 GiB. Inode 12: group 0, index 11, descriptor của group 0 ở byte 4096 cho bg_inode_table 145, inode nằm ở block 145 offset 0xb00, byte 596736. Inode 8200: group 1, index 7, descriptor ở byte 4160 cho bg_inode_table 657, inode ở block 657 offset 0x700. Dải bên dưới là đầu group 0: superblock block 0, GDT block 1, GDT dự phòng 2-128, bitmap 129-144, bảng inode group 0 ở 145-656 và bảng inode group 1 ở 657-1168, liền nhau nhờ flex_bg">
</p>

## 4. Cấu trúc inode ext4

Inode ext2 dài đúng 128 byte. ext4 giữ nguyên 128 byte đó, và cho phép bản ghi trong bảng inode dài hơn: cỡ bản ghi nằm ở `s_inode_size` của superblock, mặc định 256 byte ([inodes.rst dòng 463-479](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/inodes.rst?plain=1#L463-L479)). Trường `i_extra_isize` ở byte 128 cho biết phần mở rộng sau 128 byte gốc dài bao nhiêu. Kernel 6.8 dùng 32 byte, nên các trường kết thúc ở byte 160. Phần còn lại tới hết bản ghi là chỗ cho extended attribute nằm ngay trong inode ([attributes.rst dòng 14-18](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/attributes.rst?plain=1#L14-L18)). Định nghĩa C của cấu trúc là `struct ext4_inode` ([ext4.h dòng 768-827](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4.h#L768-L827)).

Hình dưới xếp 256 byte của một inode thành 16 hàng 16 byte, tô màu theo vai trò của trường:

<p align="center">
  <img src="images/inode_record.svg" alt="256 byte của inode ext4 xếp thành 16 hàng 16 byte. Hàng 0x00 tới 0x70 là 128 byte gốc như inode ext2: i_mode, i_uid, i_size_lo, i_atime, i_ctime, i_mtime, i_dtime, i_gid, links, i_blocks_lo, i_flags, version, i_block 60 byte từ 0x28 tới 0x63, i_generation, file_acl, i_size_high, faddr, các nửa cao blocks_hi acl_hi uid_hi gid_hi, csum_lo và rsv. Hàng 0x80 và 0x90 là 32 byte mở rộng: extra_isize, csum_hi, ctime_extra, mtime_extra, atime_extra, i_crtime, crtime_extra, version_hi, i_projid. Hàng 0xa0 tới 0xf0 là 96 byte trống cho extended attribute">
</p>

### 4.1. Các trường

Output dưới đây chạy chương trình ở mục 3 với chế độ `dump` và `fields` trên inode 12, tức `/hello.txt` 13 byte:

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra inode.cpp -o inode && ./inode locate.img 12 dump
# -> == dump: 256 bytes
# -> 000: a4 81 00 00 0d 00 00 00  cb 3b 0d 6b cb 3b 0d 6b
# -> 010: cb 3b 0d 6b 00 00 00 00  00 00 01 00 08 00 00 00
# -> 020: 00 00 08 00 01 00 00 00  0a f3 01 00 04 00 00 00
# -> 030: 00 00 00 00 00 00 00 00  01 00 00 00 00 82 00 00
# -> 040: 00 00 00 00 00 00 00 00  00 00 00 00 00 00 00 00
# -> 050: 00 00 00 00 00 00 00 00  00 00 00 00 00 00 00 00
# -> 060: 00 00 00 00 53 3b ca 55  00 00 00 00 00 00 00 00
# -> 070: 00 00 00 00 00 00 00 00  00 00 00 00 1d 8a 00 00
# -> 080: 20 00 ab 5a 10 41 93 46  10 41 93 46 10 41 93 46
# -> 090: cb 3b 0d 6b 10 41 93 46  00 00 00 00 00 00 00 00
# -> 0a0: 00 00 00 00 00 00 00 00  00 00 00 00 00 00 00 00
# -> 0b0: 00 00 00 00 00 00 00 00  00 00 00 00 00 00 00 00
# -> 0c0: 00 00 00 00 00 00 00 00  00 00 00 00 00 00 00 00
# -> 0d0: 00 00 00 00 00 00 00 00  00 00 00 00 00 00 00 00
# -> 0e0: 00 00 00 00 00 00 00 00  00 00 00 00 00 00 00 00
# -> 0f0: 00 00 00 00 00 00 00 00  00 00 00 00 00 00 00 00
./inode locate.img 12 fields
# -> == fields
# -> off  size name              raw         value
# -> 0x00 2    i_mode            a4 81       0x81a4 = 0x8000 (regular) + 0644
# -> 0x02 2    i_uid             00 00       uid = lo | l_i_uid_high << 16 = 0
# -> 0x04 4    i_size_lo         0d 00 00 00 size = lo | i_size_high << 32 = 13 bytes
# -> 0x08 4    i_atime           cb 3b 0d 6b 1796029387 = 2026-11-30 09:03:07 UTC
# -> 0x0c 4    i_ctime           cb 3b 0d 6b 1796029387 = 2026-11-30 09:03:07 UTC
# -> 0x10 4    i_mtime           cb 3b 0d 6b 1796029387 = 2026-11-30 09:03:07 UTC
# -> 0x14 4    i_dtime           00 00 00 00 0 (not deleted)
# -> 0x18 2    i_gid             00 00       gid = lo | l_i_gid_high << 16 = 0
# -> 0x1a 2    i_links_count     01 00       1
# -> 0x1c 4    i_blocks_lo       08 00 00 00 lo | hi << 32 = 8 x 512-byte sectors = 4096 bytes
# -> 0x20 4    i_flags           00 00 08 00 0x80000 EXTENTS
# -> 0x24 4    l_i_version       01 00 00 00 1
# -> 0x28 60   i_block           (60 bytes)  first 12: 0a f3 01 00 04 00 00 00 00 00 00 00
# -> 0x64 4    i_generation      53 3b ca 55 1439316819 = 0x55ca3b53
# -> 0x68 4    i_file_acl_lo     00 00 00 00 xattr block = lo | hi << 32 = 0
# -> 0x6c 4    i_size_high       00 00 00 00 0
# -> 0x70 4    i_obso_faddr      00 00 00 00 0
# -> 0x74 2    l_i_blocks_high   00 00       0
# -> 0x76 2    l_i_file_acl_high 00 00       0
# -> 0x78 2    l_i_uid_high      00 00       0
# -> 0x7a 2    l_i_gid_high      00 00       0
# -> 0x7c 2    l_i_checksum_lo   1d 8a       0x8a1d
# -> 0x7e 2    l_i_reserved      00 00       0
# -> 0x80 2    i_extra_isize     20 00       32: fields end at 128 + 32 = 160
# -> 0x82 2    i_checksum_hi     ab 5a       0x5aab
# -> 0x84 4    i_ctime_extra     10 41 93 46 ns 296013892, epoch bits 0
# -> 0x88 4    i_mtime_extra     10 41 93 46 ns 296013892, epoch bits 0
# -> 0x8c 4    i_atime_extra     10 41 93 46 ns 296013892, epoch bits 0
# -> 0x90 4    i_crtime          cb 3b 0d 6b 1796029387 = 2026-11-30 09:03:07 UTC
# -> 0x94 4    i_crtime_extra    10 41 93 46 ns 296013892, epoch bits 0
# -> 0x98 4    i_version_hi      00 00 00 00 i_version = hi << 32 | l_i_version = 1
# -> 0x9c 4    i_projid          00 00 00 00 0
# -> 0xa0 96   (in-inode xattrs) 00 00 00 00 no magic 0xEA020000: no xattrs
```

</details>

Bảng dưới đi qua từng trường của output, theo bảng của [inodes.rst dòng 40-173](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/inodes.rst?plain=1#L40-L173). Số nguyên lưu little-endian: 4 byte `0d 00 00 00` là 13.

<div align="center">

| Offset | Trường | Lab | Ý nghĩa |
|:---|:---|:---|:---|
| `0x00` | `i_mode` | `0x81a4` | Kiểu file và quyền (mục 5) |
| `0x02` | `i_uid` | 0 | 16 bit thấp của uid chủ file |
| `0x04` | `i_size_lo` | 13 | 32 bit thấp của cỡ file, tính bằng byte |
| `0x08` | `i_atime` | 1796029387 | Lần đọc gần nhất, giây từ 1970 (mục 6) |
| `0x0C` | `i_ctime` | 1796029387 | Lần đổi inode gần nhất |
| `0x10` | `i_mtime` | 1796029387 | Lần đổi dữ liệu gần nhất |
| `0x14` | `i_dtime` | 0 | Thời điểm xoá, 0 là chưa xoá (mục 10.3) |
| `0x18` | `i_gid` | 0 | 16 bit thấp của gid |
| `0x1A` | `i_links_count` | 1 | Số tên trỏ tới inode (mục 8) |
| `0x1C` | `i_blocks_lo` | 8 | Chỗ đã cấp, theo đơn vị 512 byte: 8 × 512 = 4096, một block |
| `0x20` | `i_flags` | `0x80000` | Cờ của inode, bảng cờ ở cuối mục. `0x80000` là `EXTENTS`: `i_block` chứa cây extent |
| `0x24` | `l_i_version` | 1 | 32 bit thấp của bộ đếm phiên bản inode. Inode mới mang 1 ([super.c dòng 1412](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L1412)) |
| `0x28` | `i_block` | 60 byte | Gốc của cây extent (mục 7) |
| `0x64` | `i_generation` | `0x55ca3b53` | Số ngẫu nhiên đặt lúc cấp inode (mục 2.4) |
| `0x68` | `i_file_acl_lo` | 0 | Block chứa extended attribute, 0 là không có |
| `0x6C` | `i_size_high` | 0 | 32 bit cao của cỡ file |
| `0x70` | `i_obso_faddr` | 0 | Đã bỏ |
| `0x74` | `l_i_blocks_high` | 0 | 16 bit cao của `i_blocks` |
| `0x76` | `l_i_file_acl_high` | 0 | 16 bit cao của `i_file_acl` |
| `0x78`, `0x7A` | `l_i_uid_high`, `l_i_gid_high` | 0 | 16 bit cao của uid và gid |
| `0x7C` | `l_i_checksum_lo` | `0x8a1d` | 16 bit thấp của checksum (mục 4.2) |
| `0x80` | `i_extra_isize` | 32 | Phần mở rộng dài 32 byte, trường kết thúc ở 128 + 32 = 160 |
| `0x82` | `i_checksum_hi` | `0x5aab` | 16 bit cao của checksum |
| `0x84`, `0x88`, `0x8C` | `i_ctime_extra`, `i_mtime_extra`, `i_atime_extra` | `0x46934110` | Nano giây và epoch bit của ctime, mtime, atime (mục 6.3) |
| `0x90` | `i_crtime` | 1796029387 | Thời điểm tạo inode |
| `0x94` | `i_crtime_extra` | `0x46934110` | Nano giây và epoch bit của crtime |
| `0x98` | `i_version_hi` | 0 | 32 bit cao của bộ đếm phiên bản |
| `0x9C` | `i_projid` | 0 | Project id, dùng cho quota theo project |
| `0xA0`-`0xFF` | (vùng xattr) | toàn 0 | Không có magic `0xEA020000`, nên chưa có attribute nào trong inode |

</div>

Ba điểm cần để đọc đúng bảng trên:

- **Nhiều trường bị chẻ làm hai nửa.** uid, gid, cỡ file, số block và block xattr đều có nửa thấp ở 128 byte gốc. Nửa cao nằm ở vùng `osd2` hay ở vùng mở rộng sau byte 128 ([inodes.rst dòng 378-403](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/inodes.rst?plain=1#L378-L403)). `osd2` là 12 byte từ `0x74` tới `0x7F`, tức bốn hàng từ `l_i_blocks_high` tới `l_i_checksum_lo` của bảng. Lý do là inode ext2 chỉ có chỗ cho 16 hay 32 bit, và ext4 thêm nửa cao vào chỗ còn trống mà không dời trường cũ. Bộ đọc phải ghép hai nửa, như cột value của output ghi `lo | hi << 32`.
- **`i_blocks` đếm theo đơn vị 512 byte**, trừ khi filesystem có tính năng `huge_file` và inode có cờ `HUGE_FILE` ([inodes.rst dòng 90-100](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/inodes.rst?plain=1#L90-L100)). Đây cũng là đơn vị của `st_blocks` mà `stat` trả về. Nó đếm cả block metadata của file, như block lá của cây extent (mục 7.2).
- **Bốn timestamp của inode mới bằng nhau**, tới cả nano giây: cả bốn trường extra đều là `10 41 93 46`. Lúc tạo inode, kernel lấy thời điểm hiện tại một lần, gán cho ctime, atime, mtime ([libfs.c dòng 1967-1974](https://github.com/torvalds/linux/blob/v6.8/fs/libfs.c#L1967-L1974)), rồi chép mtime sang crtime ([ialloc.c dòng 1253-1254](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L1253-L1254)). Phần nano giây đọc từ extra là `0x46934110 >> 2` = 296013892.

Bảng dưới là các cờ của `i_flags` mà chương trình ở mục 3 giải mã ([inodes.rst dòng 245-297](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/inodes.rst?plain=1#L245-L297)). Cột `lsattr` là chữ mà lệnh đó in cho cờ ([pf.c dòng 30-54](https://github.com/tytso/e2fsprogs/blob/v1.46.5/lib/e2p/pf.c#L30-L54)):

<div align="center">

| Bit | Tên | `lsattr` | Ý nghĩa |
|:---|:---|:---|:---|
| `0x10` | `IMMUTABLE` | `i` | File không sửa được |
| `0x20` | `APPEND` | `a` | Chỉ ghi nối vào cuối file |
| `0x80` | `NOATIME` | `A` | Không cập nhật atime |
| `0x1000` | `INDEX` | `I` | Thư mục có chỉ mục htree (mục 8.2) |
| `0x40000` | `HUGE_FILE` | không có | `i_blocks` đếm theo block của filesystem |
| `0x80000` | `EXTENTS` | `e` | `i_block` chứa cây extent (mục 7) |
| `0x200000` | `EA_INODE` | không có | Inode chứa giá trị của một extended attribute lớn |
| `0x10000000` | `INLINE_DATA` | `N` | Dữ liệu nằm ngay trong inode (mục 7.6) |

</div>

### 4.2. Checksum

Với tính năng `metadata_csum`, mỗi inode có checksum crc32c 32 bit. Phép tính phủ UUID của filesystem, số inode, generation và cả bản ghi inode, với trường checksum coi như bằng 0 ([checksums.rst dòng 64-67](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/checksums.rst?plain=1#L64-L67)). Kernel tính nó qua ba lần crc32c nối tiếp ([super.c dòng 4646-4650](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L4646-L4650), [inode.c dòng 4732-4741](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4732-L4741), [inode.c dòng 58-79](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L58-L79)):

$$
\begin{aligned}
\text{seed} &= \mathrm{crc32c}(\texttt{0xFFFFFFFF},\ \text{uuid}) \\
\text{iseed} &= \mathrm{crc32c}(\mathrm{crc32c}(\text{seed},\ \text{ino}),\ \text{generation}) \\
\text{checksum} &= \mathrm{crc32c}(\text{iseed},\ \text{inode})
\end{aligned}
$$

Ở đây ino và generation là hai số 32 bit little-endian, và inode là `s_inode_size` byte của bản ghi với 4 byte checksum đọc như 0. crc32c là bản thô, không đảo bit ở cuối, như ở superblock ([filesystem.md](../filesystem.md#41-superblock) mục 4.1). Checksum được cất thành hai nửa: 16 bit thấp ở `0x7C`, 16 bit cao ở `0x82`. Nửa cao chỉ có khi `i_extra_isize` đủ dài để chứa offset `0x82`. Không đủ thì kernel chỉ so 16 bit thấp ([inode.c dòng 94-102](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L94-L102)).

Tính năng `metadata_csum_seed` đổi bước đầu: seed không tính từ UUID, mà đọc thẳng từ trường `s_checksum_seed` của superblock ([super.c dòng 4646-4650](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L4646-L4650)). Lúc bật tính năng, `tune2fs` chép seed đang dùng, tức crc32c của UUID lúc đó, vào trường này ([tune2fs.c dòng 1492-1502](https://github.com/tytso/e2fsprogs/blob/v1.46.5/misc/tune2fs.c#L1492-L1502)). Từ đó đổi UUID không làm sai checksum nào.

Output dưới đây chạy chế độ `csum` của chương trình ở mục 3 trên inode 12 của `locate.img` và của `bad.img`, rồi xem debugfs và e2fsck nói gì về `bad.img`. Hai lệnh `dumpe2fs` sau đó in các số của dòng tóm tắt e2fsck. Phần cuối chép image thành `seed.img`, bật `metadata_csum_seed`, đổi UUID, rồi tính lại checksum:

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra inode.cpp -o inode && ./inode locate.img 12 csum
# -> == csum
# -> self-test: ~crc32c(~0, "123456789") = 0xe3069283
# -> seed        = crc32c(0xffffffff, s_uuid)                = 0xbb0a6935
# -> + inode no  = crc32c(seed, le32(12) = 0c 00 00 00)      = 0x3fbc913a
# -> i_csum_seed = crc32c(prev, i_generation 53 3b ca 55)    = 0x966d5c42
# -> computed    = crc32c(i_csum_seed, 256 inode bytes)      = 0x5aab8a1d
# ->               (bytes 0x7c-0x7d and 0x82-0x83 read as zero)
# -> stored      = i_checksum_hi << 16 | l_i_checksum_lo     = 0x5aab8a1d
# -> match
./inode bad.img 12 csum
# -> == csum
# -> self-test: ~crc32c(~0, "123456789") = 0xe3069283
# -> seed        = crc32c(0xffffffff, s_uuid)                = 0xbb0a6935
# -> + inode no  = crc32c(seed, le32(12) = 0c 00 00 00)      = 0x3fbc913a
# -> i_csum_seed = crc32c(prev, i_generation 53 3b ca 55)    = 0x966d5c42
# -> computed    = crc32c(i_csum_seed, 256 inode bytes)      = 0x4e8d2208
# ->               (bytes 0x7c-0x7d and 0x82-0x83 read as zero)
# -> stored      = i_checksum_hi << 16 | l_i_checksum_lo     = 0x5aab8a1d
# -> MISMATCH
debugfs -R "stat <12>" bad.img
# -> debugfs 1.46.5 (30-Dec-2021)
# -> stat: Inode checksum does not match inode while reading inode 12
e2fsck -fn bad.img; echo "exit status $?"
# -> e2fsck 1.46.5 (30-Dec-2021)
# -> Pass 1: Checking inodes, blocks, and sizes
# -> Inode 12 passes checks, but checksum does not match inode.  Fix? no
# ->
# -> Pass 2: Checking directory structure
# -> Pass 3: Checking directory connectivity
# -> Pass 4: Checking reference counts
# -> Pass 5: Checking group summary information
# ->
# -> bad.img: ********** WARNING: Filesystem still has errors **********
# ->
# -> bad.img: 18/65536 files (0.0% non-contiguous), 12958/262144 blocks
# -> exit status 4
dumpe2fs -h locate.img 2>/dev/null | grep -E '^(Reserved GDT blocks|Inode blocks per group|Total journal blocks):'
# -> Reserved GDT blocks:      127
# -> Inode blocks per group:   512
# -> Total journal blocks:     8192
dumpe2fs locate.img 2>/dev/null | awk '/^Group/ { g = $2 + 0 } /superblock at/ { sb = sb " " g }
    /Block bitmap at/ { bb = bb " " $4 } /Inode bitmap at/ { ib = ib " " $4 }
    END { print "superblock in groups:" sb; print "block bitmaps:" bb; print "inode bitmaps:" ib }'
# -> superblock in groups: 0 1 3 5 7
# -> block bitmaps: 129 130 131 132 133 134 135 136
# -> inode bitmaps: 137 138 139 140 141 142 143 144
cp --sparse=always locate.img seed.img && tune2fs -O metadata_csum_seed seed.img && tune2fs -U 3d5e7a10-8c2b-4f6a-b1d4-9e0c5a7f2b63 seed.img
# -> tune2fs 1.46.5 (30-Dec-2021)
# -> tune2fs 1.46.5 (30-Dec-2021)
dumpe2fs -h locate.img 2>/dev/null | grep -E '^(Filesystem UUID|Checksum seed):'
# -> Filesystem UUID:          6c1f2e9a-4b7d-4c3e-9a51-2d8f0b7e3c41
dumpe2fs -h seed.img 2>/dev/null | grep -E '^(Filesystem UUID|Checksum seed):'
# -> Filesystem UUID:          3d5e7a10-8c2b-4f6a-b1d4-9e0c5a7f2b63
# -> Checksum seed:            0xbb0a6935
./inode seed.img 12 csum
# -> == csum
# -> self-test: ~crc32c(~0, "123456789") = 0xe3069283
# -> seed        = s_checksum_seed (INCOMPAT_CSUM_SEED)      = 0xbb0a6935
# -> + inode no  = crc32c(seed, le32(12) = 0c 00 00 00)      = 0x3fbc913a
# -> i_csum_seed = crc32c(prev, i_generation 53 3b ca 55)    = 0x966d5c42
# -> computed    = crc32c(i_csum_seed, 256 inode bytes)      = 0x5aab8a1d
# ->               (bytes 0x7c-0x7d and 0x82-0x83 read as zero)
# -> stored      = i_checksum_hi << 16 | l_i_checksum_lo     = 0x5aab8a1d
# -> match
```

</details>

Từng dòng của output:

- **Ba bước của phép tính.** seed `0xbb0a6935` chỉ phụ thuộc UUID, nên giống nhau ở mọi lần chạy với cùng `-U`. iseed `0x966d5c42` phụ thuộc thêm generation `53 3b ca 55`, một số ngẫu nhiên, nên đổi mỗi lần chạy.
- **Khớp.** Giá trị tính lại `0x5aab8a1d` bằng giá trị lưu: nửa cao `0x5aab` ở `0x82` ghép với nửa thấp `0x8a1d` ở `0x7C`. Dòng self-test đầu tiên kiểm hàm CRC bằng chuỗi `123456789`: đảo bit kết quả ra `0xe3069283`, giá trị kiểm chuẩn của CRC-32C.
- **Một byte đổi, checksum không khớp.** `bad.img` đổi byte 596740 = 145 × 4096 + `0xb00` + 4, tức byte thấp của `i_size_lo`, từ 13 thành 12. seed và iseed không đổi, vì UUID, số inode và generation không đổi. Giá trị tính lại thành `0x4e8d2208`, khác giá trị lưu.
- **Kernel từ chối inode.** Output của script ở mục 3 có `cat: /mnt/hello.txt: Bad message` và dòng kernel `iget: checksum invalid` ([inode.c dòng 4743-4750](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4743-L4750)). `ext4_lookup:1855` trong dòng đó là hàm và dòng gọi `ext4_iget`, vì `ext4_iget` là macro truyền `__func__` và `__LINE__` ([ext4.h dòng 2986-2987](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4.h#L2986-L2987)).
- **debugfs từ chối đọc inode.** Lỗi `Inode checksum does not match inode` là mã `EXT2_ET_INODE_CSUM_INVALID` của thư viện e2fsprogs ([ext2_err.et.in dòng 449-450](https://github.com/tytso/e2fsprogs/blob/v1.46.5/lib/ext2fs/ext2_err.et.in#L449-L450)).
- **e2fsck phân biệt hai loại lỗi.** `passes checks, but checksum does not match` nghĩa là mọi trường đều hợp lý, chỉ checksum sai ([problem.c dòng 1074-1077](https://github.com/tytso/e2fsprogs/blob/v1.46.5/e2fsck/problem.c#L1074-L1077)). Cỡ 12 vẫn hợp với một block dữ liệu, nên e2fsck không thấy trường nào sai. Với `-n` nó không sửa, và trả 4: còn lỗi chưa sửa.
- **Dòng tóm tắt của e2fsck.** 18 inode đang dùng là 11 inode dành riêng cộng 7 file của script. 12958 là số block đang dùng, tổng của bảy phần trong bảng ngay sau danh sách này.
- **`seed.img`: UUID đổi, checksum vẫn khớp.** `dumpe2fs` in UUID mới, và `Checksum seed: 0xbb0a6935`, đúng seed của UUID cũ. Chương trình đọc seed từ `s_checksum_seed`, tính ra `0x5aab8a1d` và khớp, dù inode không được ghi lại.

Bảng dưới tách 12958 block theo hai lệnh `dumpe2fs`. Group 0, 1, 3, 5, 7 giữ bản sao superblock và GDT theo quy tắc `sparse_super` ([filesystem.md](../filesystem.md#44-bản-sao-superblock) mục 4.4):

<div align="center">

| Phần | Block | Cách tính |
|:---|---:|:---|
| Journal | 8192 | `Total journal blocks` |
| Resize inode | 636 | 127 block GDT dự phòng (`Reserved GDT blocks`) × 5 group, cộng block gián tiếp hai tầng của nó |
| Bảng inode | 4096 | 512 block mỗi group (`Inode blocks per group`) × 8 group |
| Bitmap | 16 | block bitmap 129-136, inode bitmap 137-144 |
| Superblock và GDT | 10 | 1 superblock + 1 block GDT, × 5 group |
| `lost+found` | 4 | 16384 byte (mục 2.2) |
| Dữ liệu | 4 | thư mục gốc, `/dir`, `/sticky`, `/hello.txt` |
| Tổng | 12958 | 8192 + 636 + 4096 + 16 + 10 + 4 + 4 |

</div>

Journal ở đây dài 8192 block, không phải 1024 như ở mục 2.2, vì `mkfs` chọn cỡ journal theo cỡ filesystem. Dưới 32768 block thì journal dài 1024 block. Image 1 GiB có 262144 block, rơi vào khoảng từ 262144 tới dưới 524288 block, nên journal dài 8192 block ([mkjournal.c dòng 357-366](https://github.com/tytso/e2fsprogs/blob/v1.46.5/lib/ext2fs/mkjournal.c#L357-L366)).

Vì số inode và generation nằm trong phép tính, một bản ghi inode bị chép sang vị trí của inode khác không còn khớp checksum. Một bản ghi cũ của số inode đã được cấp lại cũng không khớp, vì generation đã đổi (mục 2.4).

### 4.3. Bước kiểm khi nạp inode

Mục 4.2 cho thấy kernel từ chối `bad.img` vì checksum. Checksum chỉ là một trong các bước kiểm mà `__ext4_iget` chạy khi nạp inode lần đầu, trước khi tin nội dung của nó. Bảng dưới liệt kê các bước kiểm trường theo thứ tự trong source. Cột Lab là ca của script ở mục 3 chạy bước đó:

<div align="center">

| Bước | Kiểm gì | Lỗi trả về | Lab |
|:---|:---|:---|:---|
| 1 | Số inode từ 2 tới `s_inodes_count`, và không phải inode dành riêng khác gốc khi nạp file thường ([inode.c dòng 4673-4687](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4673-L4687)) | `EFSCORRUPTED` | không chạy |
| 2 | 128 + `i_extra_isize` không vượt `s_inode_size`, và `i_extra_isize` chia hết cho 4 ([dòng 4715-4727](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4715-L4727)) | `EFSCORRUPTED` | `extra_isize 34` |
| 3 | Checksum của inode ([dòng 4743-4750](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4743-L4750)) | `EFSBADCRC` | `bad.img` |
| 4 | `i_links_count` khác 0, trừ lúc dọn danh sách orphan ([dòng 4780-4792](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4780-L4792)) | `ESTALE` | `links_count 0` |
| 5 | Cỡ file 64 bit không âm ([dòng 4808-4813](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4808-L4813)) | `EFSCORRUPTED` | `size_hi 0x80000000` |
| 6 | Cờ `INDEX` chỉ có khi filesystem bật `dir_index`, kiểm khi có `metadata_csum` ([dòng 4819-4825](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4819-L4825)) | `EFSCORRUPTED` | không chạy |
| 7 | Xattr trong inode và inline data đọc được ([dòng 4874-4876](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4874-L4876)) | lỗi của bước đọc | không chạy |
| 8 | `i_file_acl` khác 0 thì là block hợp lệ, ngoài vùng metadata ([dòng 4897-4903](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4897-L4903)) | `EFSCORRUPTED` | `file_acl 1` |
| 9 | Gốc cây extent (mục 7.7), hay 12 con trỏ trực tiếp của block map ([dòng 4904-4917](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4904-L4917)) | `EFSCORRUPTED` | mục 7.7 |
| 10 | Symlink không mang cờ `IMMUTABLE` hay `APPEND` ([dòng 4926-4934](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4926-L4934)) | `EFSCORRUPTED` | không chạy |
| 11 | 4 bit kiểu của `i_mode` là một trong bảy kiểu ở mục 5.1 ([dòng 4956-4961](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4956-L4961)) | `EFSCORRUPTED` | `mode 0xf1a4` |
| 12 | Cờ casefold chỉ có khi filesystem bật casefold ([dòng 4962-4967](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4962-L4967)) | `EFSCORRUPTED` | không chạy |
| 13 | Cờ `EA_INODE` khớp với cách inode được nạp ([dòng 4968-4972](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4968-L4972), [dòng 4637-4653](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4637-L4653)) | `EFSCORRUPTED` | không chạy |

</div>

`EFSCORRUPTED` là tên ext4 đặt cho `EUCLEAN`, thông báo `Structure needs cleaning`. `EFSBADCRC` là tên cho `EBADMSG`, thông báo `Bad message` ([ext4.h dòng 3844-3845](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4.h#L3844-L3845)). `i_extra_isize` phải được kiểm trước checksum, vì nó quyết định checksum phủ những byte nào (mục 4.2). Script ở mục 3 chạy sáu bước, mỗi bước trên một bản sao của image. Bước 3 dùng `bad.img`. Năm bước còn lại sửa trường bằng `debugfs -w -R "sif ..."`. debugfs tính lại checksum sau khi sửa, và dòng `0 checksum errors` xác nhận checksum vẫn đúng. Nhờ vậy lỗi đến từ đúng bước đang thử, không phải từ bước 3. Dòng `debugfs stat:` đầu của mỗi ca in các trường vừa sửa:

- **`extra_isize 34`.** 34 không chia hết cho 4, nên bước 2 báo `iget: bad extra_isize 34 (inode size 256)`, và `cat` nhận `Structure needs cleaning`.
- **`links_count 0`.** Bước 4 trả `ESTALE`, nghĩa là inode đã bị xoá. Nhưng thư mục gốc vẫn có một tên trỏ tới nó. `ext4_lookup` coi đó là thư mục hỏng, báo lỗi trên inode 2: `deleted inode referenced: 12`, rồi trả `EFSCORRUPTED` ([namei.c dòng 1855-1860](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L1855-L1860)).
- **`size_hi 0x80000000`.** Cỡ file thành `0x800000000000000D`. debugfs in nó như số không dấu, 9223372036854775821. Kernel đọc nó như số có dấu: −9223372036854775808 + 13 = −9223372036854775795, âm, nên bước 5 báo `bad i_size value`.
- **`mode 0xf1a4`.** 4 bit kiểu là `0xF`, không phải kiểu nào trong bảy kiểu, và debugfs in `Type: bad type`. Bước 11 báo `iget: bogus i_mode (170644)`: 170644 là `0xf1a4` viết theo hệ 8.
- **`file_acl 1`.** debugfs in `File ACL: 1`. Block 1 là block chứa bảng mô tả group. Nó thuộc vùng metadata của group 0 mà kernel ghi lại lúc mount (system zone, [block_validity.c dòng 295-330](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/block_validity.c#L295-L330)), nên bước 8 báo `iget: bad extended attribute block 1`.

## 5. Kiểu file và quyền

Trường `i_mode` 16 bit ở offset `0x00` giữ cả kiểu file lẫn quyền ([inodes.rst dòng 185-224](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/inodes.rst?plain=1#L185-L224)). 4 bit cao là kiểu file. 12 bit thấp là quyền: 3 bit đặc biệt, rồi 3 bộ rwx cho chủ file, cho group và cho người khác ([inode(7), mục The file type and mode](https://manpages.ubuntu.com/manpages/jammy/en/man7/inode.7.html)).

### 5.1. Trường i_mode

Output dưới đây đọc `i_mode` của từng file mà script ở mục 3 tạo ra, bằng chương trình ở mục 3. Dòng cuối là `i_block` của device file `/null`:

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra inode.cpp -o inode
for n in 12 13 14 15 16 8193 8194; do printf "%-5s" $n; ./inode locate.img $n fields | grep " i_mode " | cut -c 29-; done
# -> 12   a4 81       0x81a4 = 0x8000 (regular) + 0644
# -> 13   a4 11       0x11a4 = 0x1000 (fifo) + 0644
# -> 14   a4 21       0x21a4 = 0x2000 (char dev) + 0644
# -> 15   ed 89       0x89ed = 0x8000 (regular) + 0x800 (set-uid) + 0755
# -> 16   ff a1       0xa1ff = 0xa000 (symlink) + 0777
# -> 8193 ed 41       0x41ed = 0x4000 (directory) + 0755
# -> 8194 ff 43       0x43ff = 0x4000 (directory) + 0x200 (sticky) + 0777
./inode locate.img 14 fields | grep " i_block "
# -> 0x28 60   i_block           (60 bytes)  first 12: 03 01 00 00 00 00 00 00 00 00 00 00
```

</details>

Bảng dưới gom các giá trị của trường này. Cột cuối là inode trong output có bit đó:

<div align="center">

| Bit | Giá trị | Ý nghĩa | Trong lab |
|:---|:---|:---|:---|
| Kiểu file | `0x1000` | FIFO | 13 |
| Kiểu file | `0x2000` | Character device | 14 |
| Kiểu file | `0x4000` | Thư mục | 8193, 8194 |
| Kiểu file | `0x6000` | Block device | không có |
| Kiểu file | `0x8000` | File thường | 12, 15 |
| Kiểu file | `0xA000` | Symlink | 16 |
| Kiểu file | `0xC000` | Socket | không có |
| Đặc biệt | `0x800` | set-user-ID: chương trình chạy với uid của chủ file | 15 |
| Đặc biệt | `0x400` | set-group-ID | không có |
| Đặc biệt | `0x200` | sticky: trong thư mục này chỉ chủ mới xoá được file (mục 5.2) | 8194 |
| Quyền | `0x1C0`, `0x38`, `0x7` | rwx của chủ, của group, của người khác | mọi inode |

</div>

Ví dụ, `0x89ed` của inode 15 là `0x8000` (file thường) cộng `0x800` (set-user-ID) cộng `0x1ed`. `0x1ed` viết theo hệ 8 là `0755`, tức `rwxr-xr-x`. Bit set-user-ID làm `execve` chạy chương trình với uid hiệu dụng bằng uid của chủ file ([execve(2), mục DESCRIPTION](https://manpages.ubuntu.com/manpages/jammy/en/man2/execve.2.html)).

Device file không có dữ liệu. Kernel cất số device ngay trong `i_block`: kiểu mã hoá cũ `major << 8 | minor` vào `i_block[0]` khi số đủ nhỏ, nếu không thì kiểu mới vào `i_block[1]` ([inode.c dòng 4285-4296](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4285-L4296)). Lúc đọc, kernel giải mã theo thứ tự ngược lại ([dòng 4945-4954](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4945-L4954)). Với `/null`, số device là 1, 3, nên 4 byte đầu của `i_block` là `03 01 00 00`, tức `0x0103` = 1 × 256 + 3.

Kiểu file còn có một bản sao 1 byte trong entry thư mục, để `ls` biết kiểu mà không phải đọc inode ([inodes.rst dòng 11-13](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/inodes.rst?plain=1#L11-L13), [filesystem.md](../filesystem.md#51-entry-thư-mục) mục 5.1). Bản gốc vẫn là `i_mode`.

### 5.2. Kiểm quyền

Mỗi lần tra đường dẫn, mở, chạy, tạo hay xoá file, kernel so uid và gid của process với chủ file và 9 bit quyền. Với `open`, phép kiểm nằm ở `may_open` ([namei.c dòng 3272](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L3272)). `read` và `write` trên file descriptor đã mở không kiểm lại: chúng chỉ kiểm file đã được mở để đọc hay để ghi ([read_write.c dòng 456-469](https://github.com/torvalds/linux/blob/v6.8/fs/read_write.c#L456-L469)). Quy tắc nằm ở `acl_permission_check` và `generic_permission` trong `fs/namei.c`:

1. **Chủ file chỉ xét 3 bit của chủ.** Process có fsuid bằng uid của file thì kernel lấy 3 bit của chủ và dừng ở đó ([namei.c dòng 345-351](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L345-L351)). Bit của group và người khác không được xét, kể cả khi chúng cho nhiều quyền hơn. fsuid là uid mà kernel dùng để kiểm quyền file, và thường bằng uid hiệu dụng ([credentials(7), mục User and group identifiers](https://manpages.ubuntu.com/manpages/jammy/en/man7/credentials.7.html)).
2. **Không phải chủ thì xét ACL, rồi group, rồi tới người khác.** Inode có POSIX ACL và 3 bit group khác 0 thì ACL quyết định ([dòng 353-358](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L353-L358)). ACL nằm trong xattr `system.posix_acl_access` của inode, và 3 bit group lúc đó là mask của ACL. Không có ACL thì process thuộc group của file dùng 3 bit group, không thì dùng 3 bit cuối ([dòng 360-375](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L360-L375)). Kernel chỉ tra danh sách group của process khi bit group và bit người khác khác nhau ở quyền đang xin.
3. **Bị từ chối thì thử capability.** `CAP_DAC_READ_SEARCH` bỏ qua kiểm quyền khi đọc file, khi liệt kê thư mục và khi search thư mục. `CAP_DAC_OVERRIDE` cho đọc ghi mọi thứ, nhưng chỉ cho chạy file có ít nhất một bit x ([dòng 412-442](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L412-L442)). root có cả hai capability.
4. **Mỗi thư mục trên đường dẫn cần bit x.** Bit x của thư mục là quyền search, tức quyền tra một tên trong nó ([path_resolution(7), mục Step 2: walk along the path](https://manpages.ubuntu.com/manpages/jammy/en/man7/path_resolution.7.html), [namei.c dòng 1715-1728](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L1715-L1728)). Bit r chỉ cho đọc danh sách tên.
5. **Thư mục sticky.** Trong thư mục có bit sticky, chỉ chủ file, chủ thư mục, hay process có `CAP_FOWNER` mới xoá hay đổi tên được file ([namei.c dòng 2931-2941](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L2931-L2941)). Vi phạm trả `EPERM`, không phải `EACCES` ([dòng 2989-2992](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L2989-L2992)).

Script dưới đây chạy từng nhánh của năm quy tắc trên, rồi đọc tiếp qua một file descriptor sau khi quyền bị gỡ. Mỗi phép thử chạy dưới một uid và gid khác bằng `setpriv`. Mỗi dòng output gồm số ca, quyền dạng `ls -ld`, `i_mode` thô, chủ file, uid:gid của process, thao tác và kết quả. Dòng thứ hai của ca 8 là xattr chứa ACL, đọc bằng debugfs:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows how the kernel decides a permission from the 16-bit i_mode: owner,
# group or other class, directory read vs search, root capabilities and the
# sticky bit, a POSIX ACL, and a file kept open across a chmod. Every test
# runs as another uid/gid through setpriv.
# Op "-DO": the command runs with CAP_DAC_OVERRIDE dropped from its bounding set.
# Run (needs root for mount, so inside a privileged container):
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/perm.sh
set -u
export LC_ALL=C
apt-get -qq update && DEBIAN_FRONTEND=noninteractive apt-get -qq install -y \
    --no-install-recommends acl >/dev/null 2>&1
img=/work/perm.img
mnt=/mnt
dev=""

cleanup() {
    cd /
    umount "$mnt" 2>/dev/null
    [ -n "$dev" ] && losetup -d "$dev"
    rm -f "$img"
}
trap cleanup EXIT

truncate -s 64M "$img"
dev=$(losetup --find --show "$img")
[[ "$dev" =~ ^/dev/loop[0-9]+$ ]] || { echo "bad loop device: $dev"; exit 1; }
mkfs.ext4 -q "$dev"
mount "$dev" "$mnt"
cd "$mnt" || exit 1

# make <path> <mode> <uid:gid>: a file holding "hi" (or a script printing "ran")
make() {
    if [[ "$1" == s* ]]; then printf '#!/bin/sh\necho ran\n' > "$1"; else echo hi > "$1"; fi
    chmod "$2" "$1"
    chown "$3" "$1"
}

# meta <path>: "mode i_mode owner"; mode as ls shows it (a + means an ACL)
meta() {
    echo "$(ls -ld "$1" | cut -d' ' -f1) $(stat -c '%f %u:%g' "$1")"
}

# row <case> <object> <meta> <uid:gid> <op text> <result>: print one table row
row() {
    set -- "$1" "$2" $3 "$4" "$5" "$6"
    printf '%-4s %-6s %-11s %-6s %-9s %-9s %-14s %s\n' "$@"
}

# run <case> <object> <uid:gid> <op text> <command...>: one table row
run() {
    local id=$1 obj=$2 who=$3 op=$4 out err res
    shift 4
    local uid=${who%%:*} gid=${who##*:}
    local m
    m=$(meta "$obj")
    out=$(setpriv --reuid="$uid" --regid="$gid" --clear-groups -- "$@" 2>/tmp/err)
    if [ $? -eq 0 ]; then
        res="OK"
        [ -n "$out" ] && res="OK ($(echo $out))"
    else
        err=$(tail -n 1 /tmp/err)
        res=${err##*: }
    fi
    row "$id" "$obj" "$m" "$who" "$op" "$res"
}

printf '%-4s %-6s %-11s %-6s %-9s %-9s %-14s %s\n' case object mode i_mode owner as op result

make f1 0640 0:0
run 1 f1 1000:1000 "cat f1" cat f1

make f2 0640 0:1000
run 2 f2 1000:1000 "cat f2" cat f2

make f3 0070 1000:1000
run 3 f3 1000:1000 "cat f3" cat f3
run 3 f3 1001:1000 "cat f3" cat f3

make f4 0600 1000:1000
run 4 f4 1000:1000 "cat f4" cat f4

mkdir d && make d/f 0644 1000:1000 && chown 1000:1000 d
chmod 0600 d
run 5 d 1000:1000 "ls d" ls d
run 5 d 1000:1000 "cat d/f" cat d/f
chmod 0100 d
run 5 d 1000:1000 "ls d" ls d
run 5 d 1000:1000 "cat d/f" cat d/f

make z 0000 1000:1000
make s644 0644 1000:1000
make s744 0744 1000:1000
run 6 z 0:0 "cat z" cat z
run 6 s644 0:0 "exec s644" ./s644
run 6 s744 0:0 "exec s744" ./s744
run 6 z 0:0 "cat z -DO" setpriv --bounding-set=-dac_override cat z
run 6 s744 0:0 "exec s744 -DO" setpriv --bounding-set=-dac_override sh -c ./s744

mkdir t u && chmod 1777 t && chmod 0777 u
run 7 t 1000:1000 "create t/f" sh -c ': > t/f'
run 7 t/f 1001:1001 "unlink t/f" unlink t/f
run 7 u 1000:1000 "create u/f" sh -c ': > u/f'
run 7 u/f 1001:1001 "unlink u/f" unlink u/f

# Case 8: the case 1 file f1, plus an ACL entry that lets uid 1000 read it
setfacl -m u:1000:r f1
run 8 f1 1000:1000 "cat f1" cat f1
sync && blockdev --flushbufs "$dev"
ea=$(debugfs -R "ea_list /f1" "$dev" 2>/dev/null | grep posix_acl_access)
printf '%-4s %-6s %s\n' 8 f1 "$(echo $ea)"

# Case 9: a uid 1000 shell opens f9 as fd 3, says OK, waits for a line on
# stdin, then reads fd 3. Between the open and the read, root does chmod 000.
make f9 0600 1000:1000
coproc setpriv --reuid=1000 --regid=1000 --clear-groups -- \
    sh -c 'exec 3< f9 && echo OK && read go && cat <&3' 2>/tmp/err
pid=$COPROC_PID
# copy the coprocess pipes: bash closes COPROC[0/1] once the coprocess exits
exec 4<&"${COPROC[0]}" 5>&"${COPROC[1]}"
read -r res <&4
row 9 f9 "$(meta f9)" 1000:1000 "open f9 (fd 3)" "$res"
run 9 f9 0:0 "chmod 000 f9" chmod 000 f9
m=$(meta f9)
echo go >&5
read -r out <&4
if wait "$pid"; then
    res="OK ($out)"
else
    err=$(tail -n 1 /tmp/err)
    res=${err##*: }
fi
exec 4<&- 5>&-
row 9 f9 "$m" 1000:1000 "read fd 3" "$res"
run 9 f9 1000:1000 "cat f9" cat f9
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/perm.sh
# -> case object mode        i_mode owner     as        op             result
# -> 1    f1     -rw-r-----  81a0   0:0       1000:1000 cat f1         Permission denied
# -> 2    f2     -rw-r-----  81a0   0:1000    1000:1000 cat f2         OK (hi)
# -> 3    f3     ----rwx---  8038   1000:1000 1000:1000 cat f3         Permission denied
# -> 3    f3     ----rwx---  8038   1000:1000 1001:1000 cat f3         OK (hi)
# -> 4    f4     -rw-------  8180   1000:1000 1000:1000 cat f4         OK (hi)
# -> 5    d      drw-------  4180   1000:1000 1000:1000 ls d           OK (f)
# -> 5    d      drw-------  4180   1000:1000 1000:1000 cat d/f        Permission denied
# -> 5    d      d--x------  4040   1000:1000 1000:1000 ls d           Permission denied
# -> 5    d      d--x------  4040   1000:1000 1000:1000 cat d/f        OK (hi)
# -> 6    z      ----------  8000   1000:1000 0:0       cat z          OK (hi)
# -> 6    s644   -rw-r--r--  81a4   1000:1000 0:0       exec s644      Permission denied
# -> 6    s744   -rwxr--r--  81e4   1000:1000 0:0       exec s744      OK (ran)
# -> 6    z      ----------  8000   1000:1000 0:0       cat z -DO      OK (hi)
# -> 6    s744   -rwxr--r--  81e4   1000:1000 0:0       exec s744 -DO  Permission denied
# -> 7    t      drwxrwxrwt  43ff   0:0       1000:1000 create t/f     OK
# -> 7    t/f    -rw-r--r--  81a4   1000:1000 1001:1001 unlink t/f     Operation not permitted
# -> 7    u      drwxrwxrwx  41ff   0:0       1000:1000 create u/f     OK
# -> 7    u/f    -rw-r--r--  81a4   1000:1000 1001:1001 unlink u/f     OK
# -> 8    f1     -rw-r-----+ 81a0   0:0       1000:1000 cat f1         OK (hi)
# -> 8    f1     system.posix_acl_access (28) = 01 00 00 00 01 00 06 00 02 00 04 00 e8 03 00 00 04 00 04 00 10 00 04 00 20 00 00 00
# -> 9    f9     -rw-------  8180   1000:1000 1000:1000 open f9 (fd 3) OK
# -> 9    f9     -rw-------  8180   1000:1000 0:0       chmod 000 f9   OK
# -> 9    f9     ----------  8000   1000:1000 1000:1000 read fd 3      OK (hi)
# -> 9    f9     ----------  8000   1000:1000 1000:1000 cat f9         Permission denied
```

</details>

Từng ca khớp với một nhánh:

- **Ca 1 và 2: lớp người khác và lớp group.** Cùng mode `0640`, uid 1000 không đọc được file của `0:0`, nhưng đọc được file của `0:1000`, vì nó thuộc group 1000.
- **Ca 3: lớp chủ thắng.** File `0070` của `1000:1000` cho group đủ rwx. Chủ file uid 1000 vẫn bị từ chối, vì quy tắc 1 chỉ xét 3 bit của chủ, mà 3 bit đó bằng 0. Uid 1001 cùng group 1000 thì đọc được.
- **Ca 4: đối chứng của ca 3.** File `0600` của chính uid 1000: 3 bit của chủ có r, nên chủ đọc được.
- **Ca 5: r và x của thư mục.** Thư mục `drw-------` cho `ls` ra tên `f`, nhưng `cat d/f` bị từ chối vì thiếu x. Thư mục `d--x------` thì ngược lại: biết tên thì mở được file, nhưng không liệt kê được.
- **Ca 6: root.** root đọc được file `0000`. Dòng `-DO` chạy với `CAP_DAC_OVERRIDE` bị bỏ khỏi bounding set, và vẫn đọc được: quyền đọc đến từ `CAP_DAC_READ_SEARCH`. root không chạy được `s644`, vì file không có bit x nào. root chạy được `s744` của uid 1000, nhưng hết chạy được khi mất `CAP_DAC_OVERRIDE`.
- **Ca 7: sticky.** Trong `t` mode `1777`, uid 1001 không xoá được file của uid 1000, và lỗi là `Operation not permitted`, tức `EPERM`. Trong `u` mode `0777` thì xoá được.
- **Ca 8: ACL.** `setfacl -m u:1000:r f1` thêm một entry cho uid 1000 vào `f1` của ca 1. uid 1000 vẫn không thuộc lớp chủ hay group 0, nhưng giờ đọc được, vì ACL được xét trước bit group. `ls -ld` đánh dấu file có ACL bằng `+`. `i_mode` vẫn là `81a0`, vì mask mà `setfacl` tính ra là r--, bằng 3 bit group cũ.
- **Ca 8, 28 byte của ACL.** ext4 lưu ACL theo định dạng riêng ([acl.h dòng 10-35](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/acl.h#L10-L35)): header `01 00 00 00` là version 1, rồi 5 entry. Entry của chủ, group, mask và người khác dài 4 byte: tag 2 byte rồi quyền 2 byte, ví dụ `10 00 04 00` là mask r--. Entry `02 00 04 00 e8 03 00 00` của uid 1000 dài 8 byte, thêm id `0x3e8` = 1000. Tổng 4 + 4 × 4 + 8 = 28.
- **Ca 9: quyền chỉ được kiểm lúc mở.** uid 1000 mở `f9` thành fd 3, rồi root đổi mode thành `000`. Đọc qua fd 3 vẫn được. `cat f9` mở lại file, nên bị từ chối.

## 6. Timestamp

ext4 lưu năm timestamp trong inode ([inodes.rst dòng 496-517](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/inodes.rst?plain=1#L496-L517)):

<div align="center">

| Trường | Tên thường gọi | Đổi khi | Đọc bằng |
|:---|:---|:---|:---|
| `i_atime` | atime | Dữ liệu được đọc, theo luật relatime (mục 6.2) | `stat` |
| `i_mtime` | mtime | Dữ liệu đổi: `write`, `truncate` | `stat` |
| `i_ctime` | ctime | Inode đổi: dữ liệu, quyền, chủ, số link, tên | `stat` |
| `i_crtime` | crtime, btime | Chỉ đặt một lần, lúc tạo inode | `statx` |
| `i_dtime` | dtime | Inode bị xoá (mục 10) | chỉ debugfs |

</div>

inodes.rst viết rằng crtime và dtime không đọc được qua `stat()`. Điều đó đúng với `stat(2)`, nhưng `statx(2)` trả crtime ở trường `stx_btime` khi xin `STATX_BTIME` ([statx(2), mục The returned information](https://manpages.ubuntu.com/manpages/jammy/en/man2/statx.2.html)). Lệnh `stat` của coreutils in btime qua định dạng `%w` và `%W`, và in `-` khi không biết btime ([stat(1), mục DESCRIPTION](https://manpages.ubuntu.com/manpages/jammy/en/man1/stat.1.html)). Lab ở mục 6.1 đọc btime theo cách đó.

### 6.1. Thao tác và timestamp

inode(7) nêu thao tác nào đổi timestamp nào ([inode(7), các mục Last access timestamp, Last modification timestamp, Last status change timestamp](https://manpages.ubuntu.com/manpages/jammy/en/man7/inode.7.html)). atime đổi khi đọc, mtime đổi khi dữ liệu đổi. ctime đổi khi ghi, hoặc khi thông tin của inode đổi, như chủ, group, số link, mode. Script dưới đây kiểm từng thao tác trên một file. Sau mỗi thao tác, nó so bốn timestamp với lần trước và in `*` cho timestamp đã đổi. Phần sau đổi option mount, rồi đọc mã hoá thô bằng debugfs.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Follows one file on ext4 and shows which of atime, mtime, ctime, btime each
# operation changes, which relatime rule each read hits, the strictatime and
# noatime mount options, the on-disk seconds:extra encoding and the clamp
# to the representable range (256-byte and 128-byte inodes).
# Run (needs root for mount, so inside a privileged container):
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/times.sh
set -u
export LC_ALL=C TZ=GMT
img=/work/times.img
mnt=/mnt/ic-$RANDOM$RANDOM
gap=0.05
dev=""

cleanup() {
    cd /
    umount "$mnt" 2>/dev/null
    [ -n "$dev" ] && losetup -d "$dev"
    rm -f "$img"
}
trap cleanup EXIT

# new_fs <mkfs options...>: fresh 64 MiB ext4 on a new loop device, not mounted
new_fs() {
    cd /
    umount "$mnt" 2>/dev/null
    [ -n "$dev" ] && losetup -d "$dev"
    rm -f "$img"
    truncate -s 64M "$img"
    dev=$(losetup --find --show "$img")
    [[ "$dev" =~ ^/dev/loop[0-9]+$ ]] || { echo "bad loop device: $dev"; exit 1; }
    mkfs.ext4 -q "$@" "$dev" 2>&1 | sed 's/^/mkfs: /'
}

mount_at() {
    mkdir -p "$mnt"
    mount "$@" "$dev" "$mnt" && cd "$mnt"
}

# ns <file>: "atime mtime ctime btime" as nanosecond integers
ns() {
    stat -c '%.9X %.9Y %.9Z %.9W' "$1" | tr -d .
}

# why <file>: the relatime_need_update() branch a read will take now
why() {
    local a m c b now
    read -r a m c b < <(ns "$1")
    now=$(date +%s)
    if [ "$m" -ge "$a" ]; then echo "mtime>=atime"
    elif [ "$c" -ge "$a" ]; then echo "ctime>=atime"
    elif [ $(( now - a / 1000000000 )) -ge 86400 ]; then echo "atime>=24h old"
    else echo "skip"
    fi
}

prev=""
# step <name> <file> <why>: print * for each of A M C B that changed
step() {
    local cur flags="" i
    cur=($(ns "$2"))
    for i in 0 1 2 3; do
        if [ -z "$prev" ] || [ "${cur[$i]}" != "${prev[$i]}" ]; then flags+="* "; else flags+="- "; fi
    done
    printf '%-24s %s\n' "$1" "${flags% }${3:+  $3}"
    prev=("${cur[@]}")
    sleep "$gap"
}

# read_step <name> <file>: cat the file, report the rule it hit
read_step() {
    local w
    w=$(why "$2")
    cat "$2" > /dev/null
    step "$1" "$2" "$w"
}

echo "== mount options and step gap"
new_fs
mount_at
awk -v m="$mnt" '$2 == m {print "options:", $4}' /proc/mounts
echo "gap between steps: ${gap} s"

echo "== one file, A M C B changed (* yes, - no)"
printf '%-24s %s\n' "step" "A M C B  why"
: > f;                           step "create : > f" f ""
echo line >> f;                  step "write (append)" f ""
read_step "read 1" f
read_step "read 2" f
chmod 600 f;                     step "chmod 600" f ""
read_step "read 3" f
ln f g;                          step "link ln f g" f ""
mv f h;                          step "rename mv f h" h ""
truncate -s 2 h;                 step "truncate -s 2" h ""
touch -a -d '25 hours ago' h;    step "touch -a 25 hours ago" h ""
read_step "read 4" h
touch -m -d '2020-01-01 00:00:00' h; step "touch -m 2020-01-01" h ""
touch -a -d '25 hours ago' h;    step "touch -a 25 hours ago" h ""
cd / && umount "$mnt"
debugfs -w -R "sif /h ctime 20200102000000" "$dev" 2>/dev/null
mount_at;                        step "debugfs ctime 2020-01-02" h ""
read_step "read 5" h

echo "== read twice under each atime option (* = atime changed)"
for opt in strictatime noatime relatime; do
    new_fs
    mount_at -o "$opt"
    echo x > p
    sleep "$gap"
    a0=$(stat -c %.9X p); cat p > /dev/null; sleep "$gap"
    a1=$(stat -c %.9X p); cat p > /dev/null
    a2=$(stat -c %.9X p)
    r1="-"; [ "$a1" != "$a0" ] && r1="*"
    r2="-"; [ "$a2" != "$a1" ] && r2="*"
    printf '%-12s %-22s read1 %s  read2 %s\n' "$opt" \
        "$(awk -v m="$mnt" '$2 == m {print $4}' /proc/mounts)" "$r1" "$r2"
done

echo "== raw mtime seconds:extra (256-byte inodes)"
new_fs
mount_at
touch -m -d '2020-01-01 12:00:00.123456789 UTC' t2020
touch -m -d '2040-01-01 00:00:00 UTC' t2040
touch -m -d '1960-01-01 00:00:00 UTC' t1960
touch -m -d '2500-01-01 00:00:00 UTC' t2500
for f in t2020 t2040 t1960 t2500; do
    printf '%-6s stat: %s  %s\n' "$f" "$(stat -c %y $f)" "$(stat -c %.9Y $f)"
done
cd / && umount "$mnt"
for f in t2020 t2040 t1960 t2500; do
    printf '%-6s debugfs:%s\n' "$f" "$(debugfs -R "stat /$f" "$dev" 2>/dev/null | grep ' mtime:')"
done

echo "== 128-byte inodes"
new_fs -I 128
mount_at
dmesg --notime | grep "being mounted at $mnt " | sed "s|$mnt|<mnt>|"
touch -m -d '2040-01-01 00:00:00 UTC' t2040
: > fresh
echo "t2040  mtime: $(stat -c %y t2040)"
echo "fresh  mtime: $(stat -c %y fresh)  btime: $(stat -c %w fresh)"
cd / && umount "$mnt"
debugfs -R "stat /t2040" "$dev" 2>/dev/null | grep 'mtime:' | sed 's/^/t2040  debugfs: /'
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/times.sh
# -> == mount options and step gap
# -> options: rw,relatime
# -> gap between steps: 0.05 s
# -> == one file, A M C B changed (* yes, - no)
# -> step                     A M C B  why
# -> create : > f             * * * *
# -> write (append)           - * * -
# -> read 1                   * - - -  mtime>=atime
# -> read 2                   - - - -  skip
# -> chmod 600                - - * -
# -> read 3                   * - - -  ctime>=atime
# -> link ln f g              - - * -
# -> rename mv f h            - - * -
# -> truncate -s 2            - * * -
# -> touch -a 25 hours ago    * - * -
# -> read 4                   * - - -  mtime>=atime
# -> touch -m 2020-01-01      - * * -
# -> touch -a 25 hours ago    * - * -
# -> debugfs ctime 2020-01-02 - - * -
# -> read 5                   * - - -  atime>=24h old
# -> == read twice under each atime option (* = atime changed)
# -> strictatime  rw                     read1 *  read2 *
# -> noatime      rw,noatime             read1 -  read2 -
# -> relatime     rw,relatime            read1 *  read2 -
# -> == raw mtime seconds:extra (256-byte inodes)
# -> t2020  stat: 2020-01-01 12:00:00.123456789 +0000  1577880000.123456789
# -> t2040  stat: 2040-01-01 00:00:00.000000000 +0000  2208988800.000000000
# -> t1960  stat: 1960-01-01 00:00:00.000000000 +0000  -315619200.000000000
# -> t2500  stat: 2446-05-10 22:38:55.000000000 +0000  15032385535.000000000
# -> t2020  debugfs: mtime: 0x5e0c89c0:1d6f3454 -- Wed Jan  1 12:00:00 2020
# -> t2040  debugfs: mtime: 0x83aa7e80:00000001 -- Sun Jan  1 00:00:00 2040
# -> t1960  debugfs: mtime: 0xed300880:00000000 -- Fri Jan  1 00:00:00 1960
# -> t2500  debugfs: mtime: 0x7fffffff:00000003 -- Thu May 10 22:38:55 2446
# -> == 128-byte inodes
# -> mkfs: 128-byte inodes cannot handle dates beyond 2038 and are deprecated
# -> ext4 filesystem being mounted at <mnt> supports timestamps until 2038-01-19 (0x7fffffff)
# -> t2040  mtime: 2038-01-19 03:14:07.000000000 +0000
# -> fresh  mtime: 2026-11-30 06:17:11.000000000 +0000  btime: -
# -> t2040  debugfs: mtime: 0x7fffffff -- Tue Jan 19 03:14:07 2038
```

</details>

Bảng `one file` của output khớp với inode(7), và cho thấy vài điều dễ bỏ sót:

- **Tạo file đặt cả bốn timestamp.** btime không đổi ở bất kỳ bước nào sau đó.
- **Mọi thao tác sửa đều đổi ctime.** Ghi, `chmod`, `ln`, `mv` và `truncate` đều đổi ctime. `ln` đổi ctime vì số link đổi: `__ext4_link` đặt ctime rồi mới tăng số link ([namei.c dòng 3456-3471](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L3456-L3471)). `mv` không chạm tới inode của file, nhưng `ext4_rename` vẫn đặt ctime cho inode bị đổi tên ([namei.c dòng 3950-3954](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L3950-L3954)).
- **`touch -a` và `touch -m` cũng đổi ctime.** `utimensat` luôn xin đổi ctime ([utimes.c dòng 40](https://github.com/torvalds/linux/blob/v6.8/fs/utimes.c#L40)), và `notify_change` đặt ctime bằng thời điểm hiện tại ([attr.c dòng 421](https://github.com/torvalds/linux/blob/v6.8/fs/attr.c#L421)). `utimensat` nhận giá trị mới cho atime và mtime, nhưng không có tham số cho ctime ([utimensat(2), mục DESCRIPTION](https://manpages.ubuntu.com/manpages/jammy/en/man2/utimensat.2.html)). Vì vậy ctime đáng tin hơn mtime khi cần biết inode bị đổi lúc nào.
- **Đọc chỉ đổi atime, và không phải lần nào cũng đổi.** Lần đọc thứ hai không đổi gì: đó là luật relatime ở mục 6.2.

Thư mục cũng có các timestamp này. Thêm một tên vào thư mục làm mtime và ctime của thư mục đổi, như mục 8.1 đo được khi `ln`. Xoá một tên cũng đặt lại cả hai ([namei.c dòng 3277](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L3277)).

### 6.2. atime và relatime

Cập nhật atime ở mỗi lần đọc biến mọi lần đọc thành một lần ghi inode. Option mount mặc định `relatime` giảm số lần ghi đó ([mount(8), mục FILESYSTEM-INDEPENDENT MOUNT OPTIONS](https://manpages.ubuntu.com/manpages/jammy/en/man8/mount.8.html)). Output in `options: rw,relatime` cho mount không ghi option nào. Quy tắc nằm ở `relatime_need_update` ([inode.c dòng 1801-1832](https://github.com/torvalds/linux/blob/v6.8/fs/inode.c#L1801-L1832)). Một lần đọc đổi atime khi một trong ba điều kiện đúng, xét theo thứ tự:

<div align="center">

| Nhánh | Điều kiện | Lần đọc trong output |
|:---|:---|:---|
| 1 | mtime ≥ atime: dữ liệu đổi sau lần đọc trước | `read 1`, `read 4` |
| 2 | ctime ≥ atime: inode đổi sau lần đọc trước | `read 3` |
| 3 | atime cũ hơn 24 giờ | `read 5` |
| Bỏ qua | không điều kiện nào đúng | `read 2` |

</div>

Nhánh 3 khó tạo nhất. `touch -a -d '25 hours ago'` đưa atime về 25 giờ trước, nhưng đồng thời đặt ctime bằng hiện tại (mục 6.1). Lần đọc ngay sau đó vì vậy rơi vào nhánh 1 hoặc 2, như `read 4`. Script phải đặt mtime về 2020 bằng `touch -m`, rồi umount và sửa ctime thành 2020-01-02 bằng `debugfs -w`, vì `utimensat` không đặt được ctime. Sau đó `read 5` mới rơi vào nhánh 3.

Option mount được xét trước luật relatime. Với `noatime`, `atime_needs_update` trả "không cập nhật" trước khi gọi hàm trên ([inode.c dòng 1951-1959](https://github.com/torvalds/linux/blob/v6.8/fs/inode.c#L1951-L1959)). Với `strictatime`, tức không có `relatime`, hàm trên trả "cần cập nhật" ngay ở dòng đầu ([dòng 1806-1807](https://github.com/torvalds/linux/blob/v6.8/fs/inode.c#L1806-L1807)). Phần `read twice under each atime option` của output đọc cùng một file hai lần dưới mỗi option: `strictatime` đổi atime ở cả hai lần, `noatime` không đổi lần nào, `relatime` chỉ đổi lần đầu.

### 6.3. Mã hoá trên đĩa

Mỗi timestamp có một trường 32 bit ở 128 byte gốc, là số giây có dấu tính từ 1970-01-01 UTC. Trường đó tràn vào tháng 1 năm 2038 ([inodes.rst dòng 496-500](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/inodes.rst?plain=1#L496-L500)). Inode 256 byte có thêm trường `_extra` 32 bit cho ctime, mtime, atime và crtime ([dòng 507-516](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/inodes.rst?plain=1#L507-L516)). 2 bit thấp của trường extra nối dài số giây, 30 bit cao là nano giây. Kernel giải mã như sau ([ext4.h dòng 870-885](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4.h#L870-L885)):

$$
\begin{aligned}
\texttt{tv\_sec} &= \mathrm{s32}(\text{base}) + (\text{extra} \mathbin{\&} 3) \cdot 2^{32} \\
\texttt{tv\_nsec} &= \text{extra} \gg 2
\end{aligned}
$$

Ở đây base là trường 32 bit, ví dụ `i_mtime`, và s32 là phép đọc nó như số có dấu. Phần `raw mtime seconds:extra` của output in dòng `mtime` của debugfs, dạng base:extra, cho bốn thời điểm. Bảng dưới giải mã từng dòng:

<div align="center">

| File | base | extra | s32(base) | Epoch bit | Giây | Nano giây |
|:---|:---|:---|---:|---:|---:|---:|
| `t2020` | `0x5e0c89c0` | `0x1d6f3454` | 1577880000 | 0 | 1577880000 | 123456789 |
| `t2040` | `0x83aa7e80` | `0x00000001` | −2085978496 | 1 | 2208988800 | 0 |
| `t1960` | `0xed300880` | `0x00000000` | −315619200 | 0 | −315619200 | 0 |
| `t2500` | `0x7fffffff` | `0x00000003` | 2147483647 | 3 | 15032385535 | 0 |

</div>

Hai dòng cần giải thích thêm:

- **2040 cần epoch bit.** 2208988800 vượt 2147483647, số có dấu 32 bit lớn nhất, nên s32(base) ra số âm. Epoch bit 1 cộng thêm 4294967296, và −2085978496 + 4294967296 = 2208988800.
- **2500 bị kẹp.** Năm 2500 nằm ngoài dải mã hoá được. Kernel kẹp timestamp vào `s_time_max` của filesystem ([inode.c dòng 2465-2467](https://github.com/torvalds/linux/blob/v6.8/fs/inode.c#L2465-L2467)). Với inode 256 byte, `s_time_max` là `0x37fffffff` = 15032385535, tức 2446-05-10 22:38:55 UTC ([ext4.h dòng 1992-1994](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4.h#L1992-L1994), [super.c dòng 4521-4529](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L4521-L4529)). Đó đúng là giá trị `stat` in ra: 2147483647 + 3 × 4294967296 = 15032385535.

Đoạn cuối của inodes.rst viết rằng kernel 64 bit ghi epoch bit `11` cho ngày từ 1901 tới 1970 ([inodes.rst dòng 572-578](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/inodes.rst?plain=1#L572-L578)). Kernel 6.8 không làm vậy: `t1960` mang epoch bit 0, đúng với hàm mã hoá hiện tại ở [ext4.h dòng 870-874](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4.h#L870-L874).

Phần cuối của output dùng image `mkfs.ext4 -I 128`. Inode 128 byte không có chỗ cho các trường extra, nên:

- `mkfs` cảnh báo rằng inode 128 byte không chứa được ngày sau 2038 ([mke2fs(8), mục OPTIONS, -I](https://manpages.ubuntu.com/manpages/jammy/en/man8/mke2fs.8.html)).
- Kernel đặt `s_time_max` thành `0x7fffffff` ([super.c dòng 4521-4529](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L4521-L4529)) và cảnh báo lúc mount ([namespace.c dòng 2801-2811](https://github.com/torvalds/linux/blob/v6.8/fs/namespace.c#L2801-L2811)).
- `touch -d 2040-01-01` bị kẹp về 2038-01-19 03:14:07, nano giây luôn bằng 0, và không có btime, vì `i_crtime` nằm ngoài 128 byte.

## 7. Từ inode tới dữ liệu

Trường `i_block` 60 byte nối số block logic của file (block 0, 1, 2 tính từ đầu file) với số block vật lý trên đĩa ([ifork.rst dòng 6-9](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/ifork.rst?plain=1#L6-L9)). Nội dung của nó có ba dạng, tuỳ cờ trong `i_flags`:

<div align="center">

| Cờ | Nội dung của `i_block` | Ở đâu |
|:---|:---|:---|
| `EXTENTS` (`0x80000`) | Gốc của cây extent, mặc định của ext4 | mục 7.1 tới 7.4 |
| không có cờ nào | 15 con trỏ block kiểu ext2 và ext3 | mục 7.5 |
| `INLINE_DATA` (`0x10000000`) | Chính dữ liệu của file | mục 7.6 |

</div>

Ngoài ba dạng này, `i_block` của symlink ngắn chứa đường dẫn đích (mục 9.1), và của device file chứa số device (mục 5.1).

Script dưới đây tạo ba image qua kernel. `data.img` dùng cấu hình mặc định và chứa sáu file cho mục 7 và 9. Nó được mount thêm một lần với `-o dioread_lock` để tạo file thứ bảy, `prealloc2.bin` (mục 7.3). `map.img` tắt tính năng extent để có block map kiểu cũ. `inline.img` bật `inline_data` và dò cỡ file lớn nhất còn nằm gọn trong inode, khi file không có và khi có xattr `user.x` (mục 7.6). Phần cuối làm hỏng cây extent theo bốn cách trên bốn bản sao, rồi mount bản sao thứ tư thêm một lần với `noblock_validity` (mục 7.7).

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Builds three ext4 images in the current directory and shows how an inode
# reaches its data: data.img (extents: a tiny file, a sparse file, a
# preallocated file, a big file, two symlinks, then the preallocated file
# again under -o dioread_lock), map.img (no extent feature: the old block
# map) and inline.img (inline_data, without and with another xattr). Then it
# damages four copies of data.img and shows what the kernel says when the
# file is read.
# It mounts images, so it runs as root inside a throwaway container
# (about half a minute):
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/data.sh
set -euo pipefail
export LC_ALL=C
apt-get -qq update && DEBIAN_FRONTEND=noninteractive apt-get -qq install -y --no-install-recommends attr >/dev/null 2>&1
cd /work
mnt=/mnt/lab
mkdir -p "$mnt"
dev=""

detach() {
    if [[ -n $dev ]]; then
        umount "$mnt" 2>/dev/null || true
        losetup -d "$dev"
        dev=""
    fi
}
trap detach EXIT

# attach IMAGE OPTIONS: loop-mount an image file on $mnt
attach() {
    dev=$(losetup --find --show "$1")
    [[ $dev =~ ^/dev/loop[0-9]+$ ]] || { echo "unexpected device $dev"; exit 1; }
    mount -o "$2" "$dev" "$mnt"
}

# new_image NAME SIZE UUID [MKFS OPTIONS]
new_image() {
    rm -f "$1"
    truncate -s "$2" "$1"
    mkfs.ext4 -q -F -U "$3" "${@:4}" "$1"
}

# show FILE...: inode number, size, st_blocks (512-byte units)
show() {
    printf '%-5s %9s %9s %s\n' ino size st_blocks name
    local f
    for f in "$@"; do
        printf '%-5s %9s %9s %s\n' $(stat -c '%i %s %b' "$f") "$f"
    done
}

# prealloc FILE: fallocate 64 KiB (16 blocks), then write 4 KiB of P at
# offset 16384 (logical block 4)
prealloc() {
    fallocate -l 64K "$1"
    head -c 4096 /dev/zero | tr '\0' P | dd of="$1" bs=4096 seek=4 conv=notrunc status=none
}

# read_prealloc FILE: 16 bytes at three offsets, read through the mount
read_prealloc() {
    echo "== $1 through the mount: od -An -tx1 -N 16 -j OFFSET"
    local off
    for off in 0 16384 20480; do
        printf '%5d:%s\n' "$off" "$(od -An -tx1 -N 16 -j "$off" "$1")"
    done
}

echo "== data.img: 1 GiB, default mkfs.ext4"
new_image data.img 1G ab991abd-326b-4d57-b13c-6665275f613d
attach data.img rw
cd "$mnt"
printf 'hello, world\n' > one.txt
for pair in 0:A 2:B 4:C 6:D 8:E; do
    head -c 4096 /dev/zero | tr '\0' "${pair#*:}" |
        dd of=sparse.bin bs=4096 seek="${pair%:*}" conv=notrunc status=none
done
prealloc prealloc.bin
dd if=/dev/zero of=big.bin bs=1M count=160 status=none
target=/srv/backups/2026/11/30/projects/reports/monthly-summary-v1
ln -s "$target" short
ln -s "${target}0" long
sync
show one.txt sparse.bin prealloc.bin big.bin short long
echo "readlink length: short ${#target}, long $(readlink long | tr -d '\n' | wc -c)"
read_prealloc prealloc.bin
ino_one=$(stat -c %i one.txt)
ino_sparse=$(stat -c %i sparse.bin)
cd /work
detach

echo "== data.img again, -o dioread_lock: prealloc2.bin, the same two steps"
attach data.img rw,dioread_lock
echo "/sys/fs/ext4/<loop>/extent_max_zeroout_kb: $(cat "/sys/fs/ext4/${dev#/dev/}/extent_max_zeroout_kb")"
cd "$mnt"
prealloc prealloc2.bin
sync
show prealloc2.bin
read_prealloc prealloc2.bin
cd /work
detach

echo "== map.img: 64 MiB, mkfs.ext4 -O ^extent,^64bit"
new_image map.img 64M 896c9fed-6cd9-4207-9e54-ceab0c75fb1f -O ^extent,^64bit
attach map.img rw
head -c $((12 * 4096)) /dev/zero | tr '\0' T > "$mnt/twelve.bin"
head -c $((13 * 4096)) /dev/zero | tr '\0' T > "$mnt/thirteen.bin"
sync
(cd "$mnt" && show twelve.bin thirteen.bin)
detach

# scan_inline PREFIX: checks files PREFIX1..PREFIX256 with lsattr; flag N =
# EXT4_INLINE_DATA_FL (the data lives in the inode). Sets inline (count),
# last (largest inline size) and first (smallest size with a data block).
scan_inline() {
    local n
    last=0 first=0 inline=0
    for n in $(seq 1 256); do
        if lsattr "$1$n" | awk '{print $1}' | grep -q N; then
            inline=$((inline + 1))
            if (( first == 0 )); then last=$n; fi
        elif (( first == 0 )); then
            first=$n
        fi
    done
}

echo "== inline.img: 64 MiB, mkfs.ext4 -O inline_data, files of 1..256 bytes"
new_image inline.img 64M 4f3a53f8-cbfc-4673-ba07-e3f79156b7ea -O inline_data
echo "inode size: $(dumpe2fs -h inline.img 2>/dev/null | awk '/^Inode size/ {print $3}')"
attach inline.img rw
abc=$(printf 'abcdefghijklmnopqrstuvwxyz%.0s' {1..10})
for n in $(seq 1 256); do
    printf '%s' "${abc:0:n}" > "$mnt/f$n"
done
sync
cd "$mnt"
scan_inline f
printf '%-5s %5s %9s %-22s %s\n' ino size st_blocks lsattr name
for f in f40 f60 f61 "f$last" "f$first"; do
    printf '%-5s %5s %9s %-22s %s\n' $(stat -c '%i %s %b' "$f") $(lsattr "$f")
done
echo "files with flag N: $inline of 256 (sizes 1..$last)"
echo "largest inline file: $last bytes; first file with a data block: $first bytes"
# the same sizes again, each file empty when it gets the xattr user.x
for n in $(seq 1 256); do
    : > "x$n"
    setfattr -n user.x -v 1234 "x$n"
    printf '%s' "${abc:0:n}" >> "x$n"
done
sync
scan_inline x
echo "with user.x=1234: flag N on $inline of 256, largest inline x$last (inode $(stat -c %i "x$last")), first with a data block x$first"
cd /work
detach

# read_back IMAGE OPTIONS COMMAND...: mount read-only with OPTIONS, run the
# command in the mount, print its output, its error and the kernel lines
# logged for this loop device (each distinct line once); ext4's error rate
# limit is switched off for this mount so that every error is logged
read_back() {
    local name marker
    attach "$1" "$2"
    shift 2
    name=${dev#/dev/}
    echo 0 > "/sys/fs/ext4/$name/err_ratelimit_interval_ms"
    marker="lab-iH-$RANDOM-$RANDOM"
    echo "$marker" > /dev/kmsg
    (cd "$mnt" && "$@") 2>&1 || true
    dmesg --notime | sed -n "/$marker/,\$p" | grep "device $name)" |
        sed "s/$name/<loop>/g" | awk '!seen[$0]++' || true
    detach
}

echo "== case 1: /one.txt (inode $ino_one), i_block[0] = 0x00011234 (eh_magic 0x1234, eh_entries 1)"
cp --sparse=always data.img bad-magic.img
debugfs -w -R "sif <$ino_one> block[0] 0x00011234" bad-magic.img 2>/dev/null
echo "debugfs inode checksum errors: $(debugfs -R "stat <$ino_one>" bad-magic.img 2>&1 | grep -c 'checksum does not match' || true)"
read_back bad-magic.img ro cat one.txt

leaf=$(debugfs -R "stat <$ino_sparse>" data.img 2>/dev/null | grep -o '(ETB0):[0-9]*' | cut -d: -f2)
off=$((leaf * 4096 + 20))
old=$(od -An -tu1 -N1 -j "$off" data.img | tr -d ' ')
new=$((old ^ 1))
echo "== case 2: /sparse.bin (inode $ino_sparse), leaf block $leaf, byte 20 (ee_start_lo of extent 0): $(printf '0x%02x -> 0x%02x' "$old" "$new")"
cp --sparse=always data.img bad-csum.img
printf "\\x$(printf %02x "$new")" | dd of=bad-csum.img bs=1 seek="$off" conv=notrunc status=none
read_back bad-csum.img ro cat sparse.bin
read_back bad-csum.img ro dd if=sparse.bin bs=4096 count=1 iflag=direct status=none

echo "== case 3: /one.txt (inode $ino_one), i_block[5] (ee_start_lo) = 262144 = blocks count"
cp --sparse=always data.img bad-range.img
debugfs -w -R "sif <$ino_one> block[5] 262144" bad-range.img 2>/dev/null
echo "debugfs inode checksum errors: $(debugfs -R "stat <$ino_one>" bad-range.img 2>&1 | grep -c 'checksum does not match' || true)"
read_back bad-range.img ro cat one.txt

itable=$(dumpe2fs data.img 2>/dev/null | awk '/Inode table at/ && !n++ {split($4, a, "-"); print a[1]}')
echo "== case 4: /one.txt (inode $ino_one), i_block[5] (ee_start_lo) = $itable = first block of group 0's inode table"
cp --sparse=always data.img bad-zone.img
debugfs -w -R "sif <$ino_one> block[5] $itable" bad-zone.img 2>/dev/null
echo "debugfs inode checksum errors: $(debugfs -R "stat <$ino_one>" bad-zone.img 2>&1 | grep -c 'checksum does not match' || true)"
echo "block $itable, first 13 bytes:$(od -An -tx1 -N 13 -j $((itable * 4096)) data.img)"
read_back bad-zone.img ro cat one.txt
echo "== case 4 mounted with -o ro,noblock_validity: od -An -tx1 one.txt"
read_back bad-zone.img ro,noblock_validity od -An -tx1 one.txt

chown --reference=/work data.img map.img inline.img bad-magic.img bad-csum.img bad-range.img bad-zone.img
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/data.sh
# -> == data.img: 1 GiB, default mkfs.ext4
# -> ino        size st_blocks name
# -> 12           13         8 one.txt
# -> 13        36864        48 sparse.bin
# -> 14        65536       128 prealloc.bin
# -> 15    167772160    327680 big.bin
# -> 16           59         0 short
# -> 17           60         8 long
# -> readlink length: short 59, long 60
# -> == prealloc.bin through the mount: od -An -tx1 -N 16 -j OFFSET
# ->     0: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> 16384: 50 50 50 50 50 50 50 50 50 50 50 50 50 50 50 50
# -> 20480: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> == data.img again, -o dioread_lock: prealloc2.bin, the same two steps
# -> /sys/fs/ext4/<loop>/extent_max_zeroout_kb: 32
# -> ino        size st_blocks name
# -> 18        65536       128 prealloc2.bin
# -> == prealloc2.bin through the mount: od -An -tx1 -N 16 -j OFFSET
# ->     0: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> 16384: 50 50 50 50 50 50 50 50 50 50 50 50 50 50 50 50
# -> 20480: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
# -> == map.img: 64 MiB, mkfs.ext4 -O ^extent,^64bit
# -> ino        size st_blocks name
# -> 12        49152        96 twelve.bin
# -> 13        53248       112 thirteen.bin
# -> == inline.img: 64 MiB, mkfs.ext4 -O inline_data, files of 1..256 bytes
# -> inode size: 256
# -> ino    size st_blocks lsattr                 name
# -> 51       40         1 ------------------N--- f40
# -> 71       60         1 ------------------N--- f60
# -> 72       61         1 ------------------N--- f61
# -> 139     128         1 ------------------N--- f128
# -> 140     129         8 --------------e------- f129
# -> files with flag N: 128 of 256 (sizes 1..128)
# -> largest inline file: 128 bytes; first file with a data block: 129 bytes
# -> with user.x=1234: flag N on 104 of 256, largest inline x104 (inode 371), first with a data block x105
# -> == case 1: /one.txt (inode 12), i_block[0] = 0x00011234 (eh_magic 0x1234, eh_entries 1)
# -> debugfs inode checksum errors: 0
# -> cat: one.txt: Structure needs cleaning
# -> EXT4-fs error (device <loop>): ext4_ext_check_inode:520: inode #12: comm cat: pblk 0 bad header/extent: invalid magic - magic 1234, entries 1, max 4(0), depth 0(0)
# -> == case 2: /sparse.bin (inode 13), leaf block 32897, byte 20 (ee_start_lo of extent 0): 0x00 -> 0x01
# -> cat: sparse.bin: Input/output error
# -> EXT4-fs error (device <loop>): ext4_find_extent:936: inode #13: comm cat: pblk 32897 bad header/extent: extent tree corrupted - magic f30a, entries 5, max 340(340), depth 0(0)
# -> dd: error reading 'sparse.bin': Bad message
# -> EXT4-fs error (device <loop>): ext4_find_extent:936: inode #13: comm dd: pblk 32897 bad header/extent: extent tree corrupted - magic f30a, entries 5, max 340(340), depth 0(0)
# -> == case 3: /one.txt (inode 12), i_block[5] (ee_start_lo) = 262144 = blocks count
# -> debugfs inode checksum errors: 0
# -> cat: one.txt: Structure needs cleaning
# -> EXT4-fs error (device <loop>): ext4_ext_check_inode:520: inode #12: comm cat: pblk 0 bad header/extent: invalid extent entries - magic f30a, entries 1, max 4(4), depth 0(0)
# -> == case 4: /one.txt (inode 12), i_block[5] (ee_start_lo) = 145 = first block of group 0's inode table
# -> debugfs inode checksum errors: 0
# -> block 145, first 13 bytes: 00 00 00 00 00 00 00 00 71 3e 0d 6b 71
# -> cat: one.txt: Structure needs cleaning
# -> EXT4-fs error (device <loop>): ext4_ext_check_inode:520: inode #12: comm cat: pblk 0 bad header/extent: invalid extent entries - magic f30a, entries 1, max 4(4), depth 0(0)
# -> == case 4 mounted with -o ro,noblock_validity: od -An -tx1 one.txt
# ->  00 00 00 00 00 00 00 00 71 3e 0d 6b 71
```

</details>

Chương trình C++ dưới đây theo một inode tới dữ liệu, không qua kernel. Nó tìm inode theo số như ở mục 3, rồi giải mã `i_block` theo đúng dạng mà cờ của inode chỉ ra. Với cây extent, nó đọc cả các block con và tự tính lại checksum ở đuôi mỗi block, với seed lấy như ở mục 4.2.

<details>
<summary>Code</summary>

```cpp
// Follows one inode of an ext4 image to its data without the kernel. It
// finds the inode in its group's inode table and decodes the 60-byte i_block
// in the way the inode flags say: inline data (+ the system.data extended
// attribute), a fast symlink, an extent tree (with the tail checksum of
// every tree block), or the old block map of ext2/ext3.
// The images come from data.sh. Build and run:
//   g++ -std=c++17 -O2 -Wall -Wextra extent.cpp -o extent && ./extent data.img 13
#include <array>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

using Bytes = std::vector<uint8_t>;

const uint32_t inline_data_fl = 0x10000000;  // EXT4_INLINE_DATA_FL
const uint32_t extents_fl = 0x80000;         // EXT4_EXTENTS_FL
const uint32_t init_max_len = 32768;         // EXT_INIT_MAX_LEN

uint32_t le16(const uint8_t* p) { return p[0] | p[1] << 8; }
uint32_t le32(const uint8_t* p) { return le16(p) | le16(p + 2) << 16; }

// Reflected CRC32C, polynomial 0x82F63B78, no final inversion (like ext4_chksum).
uint32_t crc32c(uint32_t crc, const uint8_t* p, size_t n) {
    static std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = (c & 1) ? (c >> 1) ^ 0x82F63B78u : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    for (size_t i = 0; i < n; i++) crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return crc;
}

uint32_t crc32c_le32(uint32_t crc, uint32_t v) {
    uint8_t b[4] = {uint8_t(v), uint8_t(v >> 8), uint8_t(v >> 16), uint8_t(v >> 24)};
    return crc32c(crc, b, 4);
}

struct Fs {
    std::ifstream file;
    uint32_t block_size = 0, inodes_per_group = 0, inode_size = 0;
    uint32_t desc_size = 32, first_data_block = 0;
    uint32_t seed = 0;  // s_checksum_seed, or crc32c(~0, s_uuid)

    Bytes read(uint64_t off, size_t len) {
        Bytes b(len);
        file.seekg(off);
        if (!file.read(reinterpret_cast<char*>(b.data()), len)) throw std::runtime_error("short read");
        return b;
    }
    Bytes block(uint64_t n) { return read(n * block_size, block_size); }
};

void open_fs(Fs& fs, const char* path) {
    fs.file.open(path, std::ios::binary);
    if (!fs.file) throw std::runtime_error("cannot open image");
    Bytes sb = fs.read(1024, 1024);
    if (le16(&sb[0x38]) != 0xEF53) throw std::runtime_error("no ext4 superblock");
    fs.first_data_block = le32(&sb[0x14]);
    fs.block_size = 1024u << le32(&sb[0x18]);
    fs.inodes_per_group = le32(&sb[0x28]);
    fs.inode_size = le16(&sb[0x58]);
    uint32_t incompat = le32(&sb[0x60]);
    if (incompat & 0x10)  // INCOMPAT_META_BG
        throw std::runtime_error("meta_bg is not supported: the group descriptors are not one table");
    if (incompat & 0x80) fs.desc_size = le16(&sb[0xFE]);  // INCOMPAT_64BIT
    if (incompat & 0x2000)  // INCOMPAT_CSUM_SEED
        fs.seed = le32(&sb[0x270]);
    else
        fs.seed = crc32c(~0u, &sb[0x68], 16);
}

Bytes read_inode(Fs& fs, uint32_t ino) {
    uint32_t group = (ino - 1) / fs.inodes_per_group;
    uint32_t index = (ino - 1) % fs.inodes_per_group;
    uint64_t gdt = uint64_t(fs.first_data_block + 1) * fs.block_size;
    Bytes gd = fs.read(gdt + uint64_t(group) * fs.desc_size, fs.desc_size);
    uint64_t table = le32(&gd[0x8]);
    if (fs.desc_size >= 64) table |= uint64_t(le32(&gd[0x28])) << 32;
    printf("inode %u: group %u, index %u, inode table block %llu, byte %u of the table\n",
           ino, group, index, (unsigned long long)table, index * fs.inode_size);
    return fs.read(table * fs.block_size + uint64_t(index) * fs.inode_size, fs.inode_size);
}

std::string text(const uint8_t* p, size_t n) {
    std::string s;
    for (size_t i = 0; i < n; i++) s += (p[i] >= 32 && p[i] < 127) ? char(p[i]) : '.';
    return s;
}

// ---- inline data: i_block, then the system.data xattr in the inode body ----

void show_inline(const Bytes& raw, uint64_t size) {
    uint32_t in_iblock = size < 60 ? uint32_t(size) : 60;
    printf("== inline data: i_block holds %u bytes\n\"%s\"\n", in_iblock, text(&raw[40], in_iblock).c_str());
    uint32_t start = 128 + le16(&raw[0x80]);  // EXT4_GOOD_OLD_INODE_SIZE + i_extra_isize
    printf("== in-inode xattr area at byte %u: magic 0x%08x\n", start, le32(&raw[start]));
    uint32_t first = start + 4;  // e_value_offs counts from the first entry
    uint32_t value_size = 0;
    printf("entry name         name_len index value_offs value_inum value_size\n");
    for (uint32_t e = first; e + 16 <= raw.size() && le32(&raw[e]) != 0;) {
        uint32_t name_len = raw[e], index = raw[e + 1];
        std::string name = text(&raw[e + 16], name_len);
        if (index == 1) name = "user." + name;    // EXT4_XATTR_INDEX_USER
        if (index == 7) name = "system." + name;  // EXT4_XATTR_INDEX_SYSTEM
        printf("%-5u %-12s %8u %5u %10u %10u %10u\n", e, name.c_str(), name_len, index,
               le16(&raw[e + 2]), le32(&raw[e + 4]), le32(&raw[e + 8]));
        if (name == "system.data") {
            value_size = le32(&raw[e + 8]);
            uint32_t at = first + le16(&raw[e + 2]);
            if (value_size > 0) printf("value at byte %u: \"%s\"\n", at, text(&raw[at], value_size).c_str());
        }
        e += (16 + name_len + 3) & ~3u;  // EXT4_XATTR_LEN: entry padded to 4 bytes
    }
    printf("total: %u in i_block + %u in system.data = %u bytes (i_size %llu)\n", in_iblock,
           value_size, in_iblock + value_size, (unsigned long long)size);
}

// ---- extent tree ----

void show_node(Fs& fs, const uint8_t* h, uint32_t csum_seed) {
    uint32_t entries = le16(h + 2), depth = le16(h + 6);
    printf("header: magic 0x%04x entries %u max %u depth %u generation %u\n", le16(h),
           entries, le16(h + 4), depth, le32(h + 8));
    if (depth == 0) {
        printf("ext logical   len ee_len  physical\n");
        for (uint32_t i = 0; i < entries; i++) {
            const uint8_t* e = h + 12 + 12 * i;
            uint32_t logical = le32(e), ee_len = le16(e + 4);
            uint64_t phys = uint64_t(le16(e + 6)) << 32 | le32(e + 8);
            bool unwritten = ee_len > init_max_len;
            uint32_t len = unwritten ? ee_len - init_max_len : ee_len;
            printf("%3u %7u %5u %6u %9llu%s\n", i, logical, len, ee_len, (unsigned long long)phys,
                   unwritten ? " unwritten" : "");
        }
        return;
    }
    for (uint32_t i = 0; i < entries; i++) {
        const uint8_t* x = h + 12 + 12 * i;
        uint64_t leaf = uint64_t(le16(x + 8)) << 32 | le32(x + 4);
        printf("index %u: ei_block %u -> block %llu (ei_leaf_hi %u, ei_leaf_lo %u)\n", i, le32(x),
               (unsigned long long)leaf, le16(x + 8), le32(x + 4));
        Bytes child = fs.block(leaf);
        uint32_t tail = 12 + 12 * le16(&child[4]);
        uint32_t stored = le32(&child[tail]);
        uint32_t calc = crc32c(csum_seed, child.data(), tail);
        printf("== block %llu: magic %s, tail at byte %u = 12 + 12 * eh_max\n",
               (unsigned long long)leaf, le16(&child[0]) == 0xF30A ? "ok" : "BAD", tail);
        printf("tail checksum: stored 0x%08x computed 0x%08x %s\n", stored, calc,
               stored == calc ? "match" : "MISMATCH");
        show_node(fs, child.data(), csum_seed);
    }
}

void show_extents(Fs& fs, const Bytes& raw, uint32_t ino) {
    uint32_t gen = le32(&raw[0x64]);
    uint32_t csum_seed = crc32c_le32(crc32c_le32(fs.seed, ino), gen);
    printf("i_generation %u, i_csum_seed 0x%08x\n", gen, csum_seed);
    printf("== i_block: extent tree root\n");
    show_node(fs, &raw[40], csum_seed);
}

// Like ext4_inode_is_fast_symlink: a symlink without inline data whose
// i_blocks counts no block except its xattr block (the EA_INODE case is
// left out).
bool is_fast_symlink(const Fs& fs, const Bytes& raw, uint64_t sectors) {
    uint32_t mode = le16(&raw[0]), flags = le32(&raw[0x20]);
    uint64_t file_acl = le32(&raw[0x68]) | uint64_t(le16(&raw[0x76])) << 32;
    uint64_t ea_sectors = file_acl ? fs.block_size / 512 : 0;
    if (flags & inline_data_fl) return false;
    return (mode & 0xF000) == 0xA000 && sectors - ea_sectors == 0;
}

// First data block of a one-extent file (enough for a slow symlink).
uint64_t first_block(const Bytes& raw) {
    const uint8_t* e = &raw[40 + 12];
    return uint64_t(le16(e + 6)) << 32 | le32(e + 8);
}

// ---- block map: 12 direct pointers, then single, double, triple indirect ----

void show_block_map(Fs& fs, const Bytes& raw) {
    printf("== i_block: block map, 15 pointers of 4 bytes\n[0..11] direct:");
    for (int i = 0; i < 12; i++) printf(" %u", le32(&raw[40 + 4 * i]));
    printf("\n");
    const char* names[3] = {"single", "double", "triple"};
    for (int i = 12; i < 15; i++) {
        uint32_t b = le32(&raw[40 + 4 * i]);
        printf("[%d] %s indirect: %u\n", i, names[i - 12], b);
        if (b == 0) continue;
        Bytes blk = fs.block(b);
        uint32_t used = 0;
        std::string list;
        for (uint32_t k = 0; k < fs.block_size / 4; k++) {
            uint32_t v = le32(&blk[4 * k]);
            if (v == 0) continue;
            used++;
            list += " [" + std::to_string(k) + "]=" + std::to_string(v);
        }
        printf("block %u: %u of %u entries non-zero:%s\n", b, used, fs.block_size / 4, list.c_str());
    }
}

int main(int argc, char** argv) {
    if (argc != 3) {
        fprintf(stderr, "usage: %s IMAGE INODE\n", argv[0]);
        return 2;
    }
    try {
        Fs fs;
        open_fs(fs, argv[1]);
        uint32_t ino = std::stoul(argv[2]);
        Bytes raw = read_inode(fs, ino);
        uint32_t mode = le16(&raw[0]), flags = le32(&raw[0x20]);
        uint64_t size = le32(&raw[0x4]) | uint64_t(le32(&raw[0x6C])) << 32;
        uint64_t sectors = le32(&raw[0x1C]) | uint64_t(le16(&raw[0x74])) << 32;
        bool is_link = (mode & 0xF000) == 0xA000;
        printf("type %s, i_size %llu, i_blocks %llu sectors (%llu blocks), i_flags 0x%08x\n",
               is_link ? "symlink" : "file", (unsigned long long)size, (unsigned long long)sectors,
               (unsigned long long)(sectors * 512 / fs.block_size), flags);
        if (flags & inline_data_fl) {
            show_inline(raw, size);
        } else if (is_fast_symlink(fs, raw, sectors)) {
            printf("== fast symlink: target in i_block, %llu bytes\n\"%s\"\n",
                   (unsigned long long)size, text(&raw[40], size).c_str());
        } else if (flags & extents_fl) {
            show_extents(fs, raw, ino);
            if (is_link) {
                Bytes b = fs.block(first_block(raw));
                printf("== slow symlink: target in block %llu, %llu bytes\n\"%s\"\n",
                       (unsigned long long)first_block(raw), (unsigned long long)size,
                       text(b.data(), size).c_str());
            }
        } else {
            show_block_map(fs, raw);
        }
    } catch (const std::exception& e) {
        fprintf(stderr, "error: %s\n", e.what());
        return 1;
    }
    return 0;
}
```

</details>

### 7.1. Extent trong i_block

Một extent mô tả một dải block liền nhau: block logic đầu, số block, block vật lý đầu. File ghi liền một mạch chỉ cần một extent, dù dài tới 32768 block. Cây extent bắt đầu bằng một header 12 byte, theo sau là các entry 12 byte ([ifork.rst dòng 56-65](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/ifork.rst?plain=1#L56-L65)). Trong `i_block` có chỗ cho header và (60 − 12) / 12 = 4 entry. Hai cấu trúc như sau ([ifork.rst dòng 67-97](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/ifork.rst?plain=1#L67-L97), [dòng 133-163](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/ifork.rst?plain=1#L133-L163)):

<div align="center">

| Offset | Trường | Ý nghĩa | Bộ đọc kiểm |
|:---|:---|:---|:---|
| header `0x0` | `eh_magic` | Luôn `0xF30A` | Khác là hỏng (mục 7.7) |
| header `0x2` | `eh_entries` | Số entry đang dùng | Không vượt `eh_max` |
| header `0x4` | `eh_max` | Số entry tối đa: 4 trong `i_block`, 340 trong một block 4 KiB | Không vượt sức chứa thật |
| header `0x6` | `eh_depth` | 0 là entry trỏ thẳng tới dữ liệu, lớn hơn 0 là trỏ tới tầng dưới | Đúng độ sâu đang đi |
| header `0x8` | `eh_generation` | Không dùng trong ext4 chuẩn | |
| extent `0x0` | `ee_block` | Block logic đầu tiên extent phủ | Các extent tăng dần, không chồng nhau |
| extent `0x4` | `ee_len` | Số block; trên 32768 nghĩa là extent chưa ghi (mục 7.3) | |
| extent `0x6` | `ee_start_hi` | 16 bit cao của block vật lý đầu | Dải block nằm trong filesystem |
| extent `0x8` | `ee_start_lo` | 32 bit thấp của block vật lý đầu | |

</div>

Định nghĩa C nằm ở `ext4_extents.h`, cùng giới hạn độ sâu `EXT4_MAX_EXTENT_DEPTH` bằng 5 ([ext4_extents.h dòng 85-94](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4_extents.h#L85-L94)). Output dưới đây giải mã `/one.txt`, file 13 byte:

<details>
<summary>Output</summary>

```bash
g++ -std=c++17 -O2 -Wall -Wextra extent.cpp -o extent && ./extent data.img 12
# -> inode 12: group 0, index 11, inode table block 145, byte 2816 of the table
# -> type file, i_size 13, i_blocks 8 sectors (1 blocks), i_flags 0x00080000
# -> i_generation 3978856669, i_csum_seed 0x500b26ab
# -> == i_block: extent tree root
# -> header: magic 0xf30a entries 1 max 4 depth 0 generation 0
# -> ext logical   len ee_len  physical
# ->   0       0     1      1     33280
```

</details>

Header mang magic `0xf30a`, 1 entry trên tối đa 4, độ sâu 0. Extent duy nhất nói block logic 0 của file nằm ở block vật lý 33280. Block 33280 do bộ cấp phát block chọn ([filesystem.md](../filesystem.md#6-cấp-phát-block) mục 6), và giống nhau ở cả 7 lần chạy script. 12 byte đầu của `i_block` ở mục 4.1 là header của cùng dạng này: `0a f3 01 00 04 00 00 00 00 00 00 00`.

### 7.2. Cây extent hai tầng

File có hơn 4 extent không còn vừa `i_block`. Khi đó gốc trong inode chứa các entry chỉ mục (index), mỗi entry trỏ tới một block chứa header và tối đa (4096 − 12) / 12 = 340 entry. Entry chỉ mục cũng dài 12 byte: `ei_block` là block logic đầu mà nhánh đó phủ, `ei_leaf_lo` và `ei_leaf_hi` ghép thành số block của tầng dưới ([ifork.rst dòng 103-131](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/ifork.rst?plain=1#L103-L131)).

Mỗi block của cây, ngoài gốc trong inode, kết thúc bằng 4 byte checksum `ext4_extent_tail`, đặt ngay sau chỗ của entry cuối cùng mà block chứa được ([ifork.rst dòng 165-187](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/ifork.rst?plain=1#L165-L187), [ext4_extents.h dòng 96-98](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4_extents.h#L96-L98)). Với block 4 KiB, offset đó là 12 + 12 × 340 = 4092. Checksum dùng cùng iseed với checksum của inode (mục 4.2), rồi chạy qua 4092 byte đầu của block ([extents.c dòng 49-59](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/extents.c#L49-L59)):

$$
\text{tail} = \mathrm{crc32c}(\text{iseed},\ \text{block}[0 \ldots 4091])
$$

`/sparse.bin` được ghi 5 lần, mỗi lần 4 KiB ở block logic 0, 2, 4, 6, 8. Giữa chúng là hole, phần file không có block nào ([sparse_file.md](../sparse_file/sparse_file.md#2-hole-và-kích-thước-file) mục 2). Không có extent nào phủ được hai block cách nhau một hole, nên file cần 5 extent. Output dưới đây giải mã nó, trên `data.img` và trên bản sao bị đổi một byte trong block lá:

<details>
<summary>Output</summary>

```bash
./extent data.img 13
# -> inode 13: group 0, index 12, inode table block 145, byte 3072 of the table
# -> type file, i_size 36864, i_blocks 48 sectors (6 blocks), i_flags 0x00080000
# -> i_generation 237704305, i_csum_seed 0x8859b74c
# -> == i_block: extent tree root
# -> header: magic 0xf30a entries 1 max 4 depth 1 generation 0
# -> index 0: ei_block 0 -> block 32897 (ei_leaf_hi 0, ei_leaf_lo 32897)
# -> == block 32897: magic ok, tail at byte 4092 = 12 + 12 * eh_max
# -> tail checksum: stored 0xd4164eb0 computed 0xd4164eb0 match
# -> header: magic 0xf30a entries 5 max 340 depth 0 generation 0
# -> ext logical   len ee_len  physical
# ->   0       0     1      1     33792
# ->   1       2     1      1     33793
# ->   2       4     1      1     33794
# ->   3       6     1      1     33795
# ->   4       8     1      1     33796
./extent bad-csum.img 13
# -> inode 13: group 0, index 12, inode table block 145, byte 3072 of the table
# -> type file, i_size 36864, i_blocks 48 sectors (6 blocks), i_flags 0x00080000
# -> i_generation 237704305, i_csum_seed 0x8859b74c
# -> == i_block: extent tree root
# -> header: magic 0xf30a entries 1 max 4 depth 1 generation 0
# -> index 0: ei_block 0 -> block 32897 (ei_leaf_hi 0, ei_leaf_lo 32897)
# -> == block 32897: magic ok, tail at byte 4092 = 12 + 12 * eh_max
# -> tail checksum: stored 0xd4164eb0 computed 0x1b103ed5 MISMATCH
# -> header: magic 0xf30a entries 5 max 340 depth 0 generation 0
# -> ext logical   len ee_len  physical
# ->   0       0     1      1     33793
# ->   1       2     1      1     33793
# ->   2       4     1      1     33794
# ->   3       6     1      1     33795
# ->   4       8     1      1     33796
```

</details>

Gốc trong inode giờ có độ sâu 1 và một entry chỉ mục trỏ tới block 32897. Block 32897 là lá: header với 5 entry trên tối đa 340, độ sâu 0, rồi 5 extent một block, ở block vật lý 33792 tới 33796. Chỗ đặt của năm block này đổi giữa các lần chạy: trong 7 lần chạy script, 3 lần ra 33792-33796, 1 lần ra 33281-33285, 3 lần lẫn cả hai vùng. Hình dưới vẽ lại cây của lần chạy trong output:

<p align="center">
  <img src="images/extent_tree.svg" alt="Cây extent hai tầng của sparse.bin, inode 13. i_block chứa header độ sâu 1, 1 entry trên tối đa 4, và một entry chỉ mục ei_block 0 trỏ tới block 32897; ba chỗ còn lại trống. Block 32897 là lá 4096 byte: header độ sâu 0, 5 entry trên tối đa 340, năm extent nối block logic 0, 2, 4, 6, 8 với block vật lý 33792 tới 33796, 335 chỗ trống ở byte 72 tới 4091, và checksum ở byte 4092. Hàng dưới là 9 block logic của file, block 1, 3, 5, 7 là hole; năm block dữ liệu nằm liền nhau trên đĩa">
</p>

Cây lớn lên khi extent mới không còn chỗ trong node của nó ([extents.c dòng 1411-1435](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/extents.c#L1411-L1435)). Kernel đi ngược lên tìm một node chỉ mục còn chỗ. Tìm thấy thì `ext4_ext_split` tách phần sau của node đầy sang block mới, và thêm entry chỉ mục trỏ tới block đó vào node còn chỗ. Không tìm thấy thì `ext4_ext_grow_indepth` chép toàn bộ gốc vào một block mới, biến gốc thành một entry chỉ mục duy nhất trỏ tới block đó, và tăng độ sâu thêm 1 ([dòng 1303-1385](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/extents.c#L1303-L1385)). `sparse.bin` đi đường thứ hai: extent thứ 5 không vừa 4 chỗ của gốc, nên 4 extent cũ chuyển xuống block 32897, và extent mới vào cùng block đó.

Các con số của output khớp với cấu trúc:

- **`i_blocks 48` là 6 block**: 5 block dữ liệu và block lá 32897. Block metadata của file được tính vào `i_blocks`, nên vào cả `st_blocks` và `du`.
- **`i_size 36864` là 9 × 4096**: file dài tới hết block logic 8, dù chỉ 5 block có dữ liệu.
- **Đuôi block ở byte 4092**, và checksum tính lại `0xd4164eb0` bằng giá trị lưu.
- **Bản sao hỏng.** Byte 20 của block lá là byte thấp của `ee_start_lo` của extent 0, vì 12 byte header + 4 + 2 + 2 = 20. Script đảo bit thấp nhất của byte đó. Ở lần chạy này, byte đổi từ `0x00` thành `0x01`, biến 33792 thành 33793, block của chính extent 1. Chương trình đọc ra extent trỏ tới 33793, và checksum tính lại `0x1b103ed5` không còn khớp. Block 33793 vẫn nằm trong filesystem, nên chỉ có checksum phát hiện được lỗi này. Mục 7.7 cho thấy kernel phản ứng ra sao.

### 7.3. Extent chưa ghi

`fallocate` cấp block cho file mà không ghi gì vào chúng. Đọc vùng đã cấp nhưng chưa ghi phải ra số 0 ([fallocate(2), mục Allocating disk space](https://manpages.ubuntu.com/manpages/jammy/en/man2/fallocate.2.html)). Ghi số 0 thật lên đĩa thì tốn thời gian, nên ext4 đánh dấu extent là chưa ghi (unwritten): bit cao của `ee_len` bật lên. `ee_len` trên 32768 nghĩa là extent chưa ghi, dài `ee_len` − 32768 block ([ifork.rst dòng 133-163](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/ifork.rst?plain=1#L133-L163)). Đọc qua filesystem thì extent chưa ghi ra toàn số 0, còn đọc thẳng thiết bị thì ra nội dung cũ còn trên đĩa ([fiemap.rst dòng 166-169](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/fiemap.rst?plain=1#L166-L169)).

`/prealloc.bin` được `fallocate` 64 KiB, tức 16 block, rồi ghi 4 KiB chữ `P` ở offset 16384, tức block logic 4. Output dưới đây giải mã nó, rồi giải mã `/prealloc2.bin`, file tạo y hệt trên mount `-o dioread_lock`:

<details>
<summary>Output</summary>

```bash
./extent data.img 14
# -> inode 14: group 0, index 13, inode table block 145, byte 3328 of the table
# -> type file, i_size 65536, i_blocks 128 sectors (16 blocks), i_flags 0x00080000
# -> i_generation 3274809470, i_csum_seed 0xc177d60e
# -> == i_block: extent tree root
# -> header: magic 0xf30a entries 3 max 4 depth 0 generation 0
# -> ext logical   len ee_len  physical
# ->   0       0     4  32772     32912 unwritten
# ->   1       4     1      1     32916
# ->   2       5    11  32779     32917 unwritten
./extent data.img 18
# -> inode 18: group 0, index 17, inode table block 145, byte 4352 of the table
# -> type file, i_size 65536, i_blocks 128 sectors (16 blocks), i_flags 0x00080000
# -> i_generation 872959156, i_csum_seed 0x74d75b31
# -> == i_block: extent tree root
# -> header: magic 0xf30a entries 2 max 4 depth 0 generation 0
# -> ext logical   len ee_len  physical
# ->   0       0     5      5     98448
# ->   1       5    11  32779     98453 unwritten
```

</details>

Ở `/prealloc.bin`, extent duy nhất của `fallocate` bị chẻ làm ba:

- **Block 0-3**: `ee_len` 32772 = 32768 + 4, chưa ghi, ở block vật lý 32912 tới 32915.
- **Block 4**: `ee_len` 1, đã ghi, ở block 32916.
- **Block 5-15**: `ee_len` 32779 = 32768 + 11, chưa ghi, ở 32917 tới 32927.

Ba extent nằm liền nhau trên đĩa: 32912 + 4 = 32916, 32916 + 1 = 32917. `i_blocks 128` = 16 block × 8, vì cả 16 block đều đã cấp. Phần `od` trong output của script đọc qua mount: offset 0 và 20480 ra toàn `00`, offset 16384 ra `50`, mã ASCII của chữ `P`. Cũng vì bit cao của `ee_len` dùng làm cờ, extent chưa ghi dài tối đa 32767 block, còn extent đã ghi dài tối đa 32768 block ([ext4_extents.h dòng 153-157](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4_extents.h#L153-L157)).

Cách chẻ tùy option mount. Mount mặc định bật `dioread_nolock` (mục 7.4). Khi đó writeback chẻ extent chưa ghi quanh vùng sắp ghi trước khi gửi I/O, thành tối đa ba extent chưa ghi ([extents.c dòng 3649-3688](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/extents.c#L3649-L3688), [dòng 3849-3850](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/extents.c#L3849-L3850)). Extent ở giữa được đổi thành đã ghi khi I/O xong, nên ra ba extent như trên. Với `dioread_lock`, kernel đi qua `ext4_ext_convert_to_initialized`. Hàm này ghi số 0 thật lên phần đầu hay phần đuôi ngắn hơn `extent_max_zeroout_kb`, rồi gộp phần đó vào vùng đã ghi thay vì chẻ ra ([dòng 3555-3592](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/extents.c#L3555-L3592)). Output in giá trị này từ sysfs là 32 KiB, tức 8 block, mặc định của kernel ([super.c dòng 5327](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L5327)). Ở `/prealloc2.bin`, phần đầu cộng block được ghi là 4 + 1 = 5 block, dưới 8. Block 0-3 vì vậy được ghi số 0 lên đĩa và gộp với block 4 thành extent đã ghi 0-4, ở 98448. Phần đuôi dài 11 block, trên 8, nên vẫn là extent chưa ghi 5-15, ở 98453. Đọc qua mount, `/prealloc2.bin` cho cùng các dòng `od` như `/prealloc.bin`.

### 7.4. Chiều dài tối đa của extent

Một extent đã ghi phủ tối đa 32768 block, tức 128 MiB với block 4 KiB. File liền mạch dài hơn thế cần nhiều extent. `/big.bin` dài 160 MiB = 40960 block:

<details>
<summary>Output</summary>

```bash
./extent data.img 15
# -> inode 15: group 0, index 14, inode table block 145, byte 3584 of the table
# -> type file, i_size 167772160, i_blocks 327680 sectors (40960 blocks), i_flags 0x00080000
# -> i_generation 3373713340, i_csum_seed 0xf2ff03ab
# -> == i_block: extent tree root
# -> header: magic 0xf30a entries 2 max 4 depth 0 generation 0
# -> ext logical   len ee_len  physical
# ->   0       0 32768  32768     34816
# ->   1   32768  8192   8192     67584
```

</details>

Extent đầu dài đúng 32768 block, extent sau 8192 block. Hai extent liền nhau trên đĩa: 34816 + 32768 = 67584. File cắt làm hai chỉ vì giới hạn chiều dài, không vì phân mảnh.

Chỗ cắt không luôn là 32768. Mount mặc định trên kernel 6.8 bật `dioread_nolock` khi block không lớn hơn page, dù ext4.rst ghi là tắt ([super.c dòng 4404-4405](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L4404-L4405)). Với option này, writeback chèn file thành từng mảnh tối đa 2048 block dưới dạng extent chưa ghi, rồi đổi mảnh thành đã ghi khi I/O của nó xong ([ext4.rst dòng 371-380](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/ext4.rst?plain=1#L371-L380), [inode.c dòng 1925-1926](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L1925-L1926)). Mảnh vừa đổi được gộp với extent đã ghi liền kề, miễn tổng không vượt 32768 block ([extents.c dòng 1762-1789](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/extents.c#L1762-L1789), [dòng 3739-3744](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/extents.c#L3739-L3744)). Vì vậy chỗ cắt phụ thuộc thứ tự các mảnh được đổi. `dioread_lock` tắt cơ chế này: extent được chèn đã ghi, theo thứ tự block logic. Writeback và cấp phát trễ nói chung ở [filesystem.md](../filesystem.md#62-cấp-phát-trễ) mục 6.2.

Script dưới đây ghi file 160 MiB 40 lần dưới mỗi option, mỗi lần trên image mới. Sau đó nó lặp lại mount mặc định với tracepoint của ext4 và của block layer, tới khi có một lần cắt ở 32768 và một lần cắt chỗ khác. Mỗi lần chạy có trace in thứ tự các mảnh được đổi, và tính lại chỗ cắt bằng quy tắc gộp:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Where does ext4 cut a 160 MiB file (40960 blocks) into extents?
# Part 1 writes the file 40 times per mount option, each time on a fresh
# 1 GiB image, and counts the extent lengths. Part 2 repeats the default
# mount with ext4 and block tracepoints until it has one run cut at 32768
# and one cut elsewhere, then traces one dioread_lock run. For each traced
# run it lists the 2048-block ranges writeback mapped, the order in which
# they were converted to written, and replays the merge rule of
# ext4_ext_try_to_merge (two written extents merge while the sum stays
# <= 32768) to predict the cut, next to what debugfs reads from disk.
# Tracing uses its own tracefs instance, removed on exit.
# It mounts images and traces, so it runs as root in a throwaway container
# (about 10 minutes):
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/split.sh
set -euo pipefail
export LC_ALL=C
cd /work
mnt=/mnt/split
mkdir -p "$mnt"
tr=/sys/kernel/tracing
inst=$tr/instances/inode-split-$$
dev=""

cleanup() {
    if [[ -d $inst ]]; then
        echo 0 > "$inst/tracing_on"
        echo 0 > "$inst/events/enable"
        rmdir "$inst"
    fi
    if [[ -n $dev ]]; then
        umount "$mnt" 2>/dev/null || true
        losetup -d "$dev"
        dev=""
    fi
}
trap cleanup EXIT

# write_file OPTIONS: fresh image, mount, write the file, sync, unmount,
# set cut to the extent lengths that debugfs reads, e.g. 32768+8192
write_file() {
    rm -f split.img
    truncate -s 1G split.img
    mkfs.ext4 -q -F -U ab991abd-326b-4d57-b13c-6665275f613d split.img
    dev=$(losetup --find --show split.img)
    [[ $dev =~ ^/dev/loop[0-9]+$ ]] || { echo "unexpected device $dev"; exit 1; }
    mount -o "$1" "$dev" "$mnt"
    if [[ -d $inst ]]; then trace_on; fi
    dd if=/dev/zero of="$mnt/big.bin" bs=1M count=160 status=none
    sync
    if [[ -d $inst ]]; then
        echo 0 > "$inst/tracing_on"
        [[ $(stat -c %i "$mnt/big.bin") == 12 ]] || { echo "big.bin is not inode 12"; exit 1; }
    fi
    umount "$mnt"
    losetup -d "$dev"
    dev=""
    cut=$(debugfs -R "ex /big.bin" split.img 2>/dev/null |
        awk 'NR > 1 && $1 + 0 == $2 + 0 {print $11}' | paste -sd+)
}

# trace_on: record, for this loop device only, every block mapping of
# inode 12 that may create or convert extents (flag CREATE), and every
# request issued to and completed by the device
trace_on() {
    local kdev=$(( (16#$(stat -c %t "$dev") << 20) | 16#$(stat -c %T "$dev") ))
    local ev=$inst/events
    echo > "$inst/trace"
    echo "dev == $kdev && ino == 12 && flags & 1" > "$ev/ext4/ext4_ext_map_blocks_exit/filter"
    echo "dev == $kdev" > "$ev/block/block_rq_issue/filter"
    echo "dev == $kdev" > "$ev/block/block_rq_complete/filter"
    echo 1 > "$ev/ext4/ext4_ext_map_blocks_exit/enable"
    echo 1 > "$ev/block/block_rq_issue/enable"
    echo 1 > "$ev/block/block_rq_complete/enable"
    echo 1 > "$inst/tracing_on"
}

# explain DEBUGFS_CUT < trace: summary of one traced run (see header)
explain() {
    awk -v disk="$1" '
    function rng(sec,   r) {
        for (r = 1; r <= ni; r++)
            if (sec >= ipb[r] * 8 && sec < (ipb[r] + ilen[r]) * 8) return r
        return 0
    }
    function can(a, b) {
        return ew[a] == ew[b] && es[a] + en[a] == es[b] && ep[a] + en[a] == ep[b] &&
               en[a] + en[b] <= (ew[a] ? 32768 : 32767)
    }
    function merge_right(a,   m, k) {
        m = 0
        while (a < ne && can(a, a + 1)) {
            en[a] += en[a + 1]
            for (k = a + 1; k < ne; k++) { es[k] = es[k + 1]; en[k] = en[k + 1]; ep[k] = ep[k + 1]; ew[k] = ew[k + 1] }
            ne--
            m = 1
        }
        return m
    }
    # ext4_ext_try_to_merge(x): first ex-1 with ex (and on to the right),
    # else ex with the extents on its right; a written neighbour that
    # stays apart because the sum would pass 32768 is named in brackets
    function try_merge(   before, act, l) {
        before = ne
        l = 0
        if (x > 1 && merge_right(x - 1)) {
            x--
            act = (before - ne > 1) ? "left, right" : "left"
        } else {
            l = x > 1 && ew[x - 1] && es[x - 1] + en[x - 1] == es[x]
            act = merge_right(x) ? "right" : "none"
        }
        if (l)
            act = act sprintf(" (%d+%d: %d > 32768)", es[x - 1], en[x - 1], en[x - 1] + en[x])
        if (x < ne && ew[x + 1] && es[x] + en[x] == es[x + 1])
            act = act sprintf(" (%d+%d: %d > 32768)", es[x + 1], en[x + 1], en[x] + en[x + 1])
        return act
    }
    function written(   k, s) {
        s = ""
        for (k = 1; k <= ne; k++) if (ew[k]) s = s " " es[k] "+" en[k]
        return substr(s, 2)
    }
    # place extent L+N at pblk P (state W) at its sorted position, return it
    function insert(l, n, p, w,   k) {
        for (k = ne; k >= 1 && es[k] > l; k--) { es[k + 1] = es[k]; en[k + 1] = en[k]; ep[k + 1] = ep[k]; ew[k + 1] = ew[k] }
        es[k + 1] = l; en[k + 1] = n; ep[k + 1] = p; ew[k + 1] = w
        ne++
        return k + 1
    }
    {
        for (i = 1; i <= NF; i++) if ($i ~ /^(ext4_ext_map_blocks_exit|block_rq_issue|block_rq_complete):$/) break
        if (i > NF) next
        if ($i ~ /^ext4/) {
            for (j = i + 1; j < NF; j++) kv[$j] = $(j + 1)
            if (kv["flags"] ~ /CONVERT/) { nc++; cl[nc] = kv["lblk"] + 0; cn[nc] = kv["len"] + 0; ct[nc] = $1 }
            else { ni++; ilb[ni] = kv["lblk"] + 0; ilen[ni] = kv["len"] + 0; ipb[ni] = kv["pblk"] + 0; iwr[ni] = kv["mflags"] !~ /U/; it[ni] = $1 }
            next
        }
        for (j = i + 1; j <= NF && $j != "+"; j++) ;
        if ($i == "block_rq_issue:") iss[++nis] = $(j - 1) + 0
        else cmp[++ncp] = $(j - 1) + 0
    }
    END {
        inorder = 1
        for (r = 2; r <= ni; r++) if (ilb[r] != ilb[r - 1] + ilen[r - 1]) inorder = 0
        nu = 0
        for (r = 1; r <= ni; r++) nu += !iwr[r]
        printf "mapped: %d ranges, lblk 0..%d in logical order: %s; inserted unwritten: %d\n",
            ni, ilb[ni] + ilen[ni] - 1, inorder ? "yes" : "no", nu
        for (k = 1; k <= nis; k++) {
            r = rng(iss[k])
            if (!r) continue
            if (iss[k] < top[r]) desc[r] = 1
            if (iss[k] > top[r]) top[r] = iss[k]
        }
        nd = 0
        for (r = 1; r <= ni; r++) nd += desc[r]
        printf "ranges with requests issued in descending sector order: %d\n", nd
        for (k = 1; k <= ncp; k++) if ((r = rng(cmp[k]))) last[r] = k
        same = 1
        other = 0
        for (c = 1; c <= nc; c++) {
            for (r = 1; r <= ni && ilb[r] != cl[c]; r++) ;
            cr[c] = r
            other += ct[c] != it[r]
            if (c > 1 && last[cr[c - 1]] > last[r]) same = 0
        }
        if (nc)
            printf "converted: %d ranges, %d of them by a thread other than the one that mapped them\n", nc, other
        if (nc)
            printf "conversion order = order in which the last request of each range completed: %s\n", same ? "yes" : "no"
        printf "%4s %-11s %-5s %-30s %s\n", (nc ? "conv" : "ins"), "lblk+len", "issue", "written extents after", "merged with"
        ne = 0
        if (nc) {
            for (r = 1; r <= ni; r++) insert(ilb[r], ilen[r], ipb[r], 0)
            for (c = 1; c <= nc; c++) {
                for (x = 1; x <= ne && es[x] != cl[c]; x++) ;
                if (x > ne || en[x] != cn[c]) { print "conversion " cl[c] "+" cn[c] " matches no range"; continue }
                ew[x] = 1
                show(c, cl[c], cn[c], desc[cr[c]], try_merge())
            }
        } else {
            for (r = 1; r <= ni; r++) {
                x = insert(ilb[r], ilen[r], ipb[r], iwr[r])
                show(r, ilb[r], ilen[r], desc[r], try_merge())
            }
        }
        s = ""
        for (k = 1; k <= ne; k++) s = s "+" en[k]
        printf "merge rule gives %s, debugfs reads %s\n", substr(s, 2), disk
        if (substr(s, 2) != disk) print "MISMATCH"
        if (nc && !same) print "ORDER-DIFFERS"
    }
    # print only steps other than a plain merge into the extent on the left
    function show(step, l, n, d, act) {
        if (act == "left") return
        printf "%4d %-11s %-5s %-30s %s\n", step, l "+" n, d ? "desc" : "asc", written(), act
    }'
}

echo "== 40 runs per mount option: extent lengths of a 160 MiB file"
for opt in rw rw,dioread_lock; do
    for run in $(seq 40); do write_file "$opt"; echo "$cut"; done > cuts.txt
    sort cuts.txt | uniq -c | sort -k1,1nr | awk -v o="$opt" '{printf "-o %-15s %-12s x%s\n", o, $2, $1}'
done

[[ -d $tr/instances ]] || mount -t tracefs nodev "$tr"
mkdir "$inst"
echo global > "$inst/trace_clock"
echo 1024 > "$inst/buffer_size_kb"

# traced_run OPTIONS: write the file with tracing on, explain it into report
traced_run() {
    write_file "$1"
    grep -v '^#' "$inst/trace" > trace.txt
    explain "$cut" < trace.txt > report.txt
}

runs=0 mismatch=0 order=0 at=0 other=0
while (( runs < 60 && (at == 0 || other == 0) )); do
    runs=$((runs + 1))
    traced_run rw
    mismatch=$((mismatch + $(grep -c '^MISMATCH' report.txt || true)))
    order=$((order + $(grep -c '^ORDER-DIFFERS' report.txt || true)))
    if [[ $cut == 32768+* ]]; then at=$((at + 1)); n=$at; else other=$((other + 1)); n=$other; fi
    if (( n == 1 )); then
        echo "== traced run $runs, -o rw: debugfs $cut"
        cat report.txt
    fi
done
echo "== traced -o rw runs: $runs, cut at 32768: $at, elsewhere: $other"
echo "runs where the merge rule != debugfs: $mismatch, conversion order != completion order: $order"
traced_run rw,dioread_lock
echo "== traced run, -o rw,dioread_lock: debugfs $cut"
cat report.txt
rm -f split.img cuts.txt trace.txt report.txt
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/split.sh
# -> == 40 runs per mount option: extent lengths of a 160 MiB file
# -> -o rw              32768+8192   x38
# -> -o rw              30720+10240  x2
# -> -o rw,dioread_lock 32768+8192   x40
# -> == traced run 1, -o rw: debugfs 32768+8192
# -> mapped: 20 ranges, lblk 0..40959 in logical order: yes; inserted unwritten: 20
# -> ranges with requests issued in descending sector order: 10
# -> converted: 20 ranges, 20 of them by a thread other than the one that mapped them
# -> conversion order = order in which the last request of each range completed: yes
# -> conv lblk+len    issue written extents after          merged with
# ->    1 0+2048      asc   0+2048                         none
# ->    4 8192+2048   asc   0+6144 8192+2048               none
# ->    5 6144+2048   desc  0+10240                        left, right
# ->   13 26624+2048  desc  0+24576 26624+2048             none
# ->   14 24576+2048  desc  0+28672                        left, right
# ->   16 32768+2048  desc  0+30720 32768+2048             none
# ->   17 30720+2048  desc  0+32768 32768+2048             left (32768+2048: 34816 > 32768)
# -> merge rule gives 32768+8192, debugfs reads 32768+8192
# -> == traced run 42, -o rw: debugfs 30720+10240
# -> mapped: 20 ranges, lblk 0..40959 in logical order: yes; inserted unwritten: 20
# -> ranges with requests issued in descending sector order: 7
# -> converted: 20 ranges, 20 of them by a thread other than the one that mapped them
# -> conversion order = order in which the last request of each range completed: yes
# -> conv lblk+len    issue written extents after          merged with
# ->    1 0+2048      asc   0+2048                         none
# ->   15 36864+2048  desc  0+28672 36864+2048             none
# ->   16 34816+2048  desc  0+28672 34816+4096             right
# ->   17 32768+2048  desc  0+28672 32768+6144             right
# ->   18 30720+2048  desc  0+28672 30720+8192             right
# ->   19 28672+2048  desc  0+30720 30720+8192             left (30720+8192: 38912 > 32768)
# -> merge rule gives 30720+10240, debugfs reads 30720+10240
# -> == traced -o rw runs: 42, cut at 32768: 41, elsewhere: 1
# -> runs where the merge rule != debugfs: 0, conversion order != completion order: 0
# -> == traced run, -o rw,dioread_lock: debugfs 32768+8192
# -> mapped: 20 ranges, lblk 0..40959 in logical order: yes; inserted unwritten: 0
# -> ranges with requests issued in descending sector order: 3
# ->  ins lblk+len    issue written extents after          merged with
# ->    1 0+2048      asc   0+2048                         none
# ->   17 32768+2048  asc   0+32768 32768+2048             none (0+32768: 34816 > 32768)
# -> merge rule gives 32768+8192, debugfs reads 32768+8192
```

</details>

Output cho thấy:

- **Mount mặc định cắt ở 32768 trong 38 trên 40 lần, ở 30720 trong 2 lần. `dioread_lock` cắt ở 32768 cả 40 lần.** Ở lần chạy có trace của `dioread_lock`, mọi extent được chèn đã ghi (`inserted unwritten: 0`), nên extent đầu dài tới đúng 32768 rồi dừng.
- **Mảnh được đổi theo thứ tự request cuối của nó hoàn tất**, ở mọi lần chạy có trace. Thứ tự đó không theo block logic. Trong một đợt, request của writeback được gửi theo sector giảm dần, như cột `issue` ghi `desc`. Lý do là block layer gom request vào một danh sách, rồi gửi từ phần tử mới nhất ([blk-mq.c dòng 1296-1313](https://github.com/torvalds/linux/blob/v6.8/block/blk-mq.c#L1296-L1313), [dòng 2699-2706](https://github.com/torvalds/linux/blob/v6.8/block/blk-mq.c#L2699-L2706)).
- **Đổi lệch thứ tự chưa đủ dời chỗ cắt.** Ở lần chạy 1, mảnh 32768 được đổi trước mảnh 30720, nhưng extent trái đã dài tới 30720. Mảnh 30720 gộp vào trái thành đúng 32768 block, và mảnh 32768 không gộp thêm được.
- **Chỗ cắt dời khi các mảnh ngay trên ranh giới gộp với nhau trước.** Ở lần chạy 42, các mảnh từ 36864 xuống 30720 được đổi trước, và gộp thành 30720+8192 trong lúc extent trái mới dài 28672 block. Mảnh 28672 gộp vào trái thành 30720 block, nhưng không gộp tiếp được với 30720+8192, vì 30720 + 8192 = 38912 > 32768. Chỗ cắt 30720 = 15 × 2048 là đầu mảnh đầu tiên đã gộp sang phải. Vì vậy chỗ cắt lệch đổi theo thứ tự hoàn tất của từng lần ghi, không cố định ở 30720.
- **Quy tắc gộp dự đoán đúng chỗ cắt ở cả 43 lần chạy có trace**: 42 lần với mount mặc định, 1 lần với `dioread_lock`.

### 7.5. Block map

Không có cờ `EXTENTS`, `i_block` là 15 con trỏ 32 bit kiểu ext2 và ext3. Con trỏ 0 tới 11 trỏ thẳng tới 12 block dữ liệu đầu. Con trỏ 12 trỏ tới một block gián tiếp, chứa toàn con trỏ tới block dữ liệu. Con trỏ 13 và 14 trỏ tới block gián tiếp hai và ba tầng ([blockmap.rst dòng 6-30](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/blockmap.rst?plain=1#L6-L30)). Block 4 KiB chứa 4096 / 4 = 1024 con trỏ. Output dưới đây đọc hai file trên `map.img`, một file 12 block và một file 13 block:

<details>
<summary>Output</summary>

```bash
./extent map.img 12
# -> inode 12: group 0, index 11, inode table block 37, byte 2816 of the table
# -> type file, i_size 49152, i_blocks 96 sectors (12 blocks), i_flags 0x00000000
# -> == i_block: block map, 15 pointers of 4 bytes
# -> [0..11] direct: 2062 2063 2064 2065 2066 2067 2068 2069 2070 2071 2072 2073
# -> [12] single indirect: 0
# -> [13] double indirect: 0
# -> [14] triple indirect: 0
./extent map.img 13
# -> inode 13: group 0, index 12, inode table block 37, byte 3072 of the table
# -> type file, i_size 53248, i_blocks 112 sectors (14 blocks), i_flags 0x00000000
# -> == i_block: block map, 15 pointers of 4 bytes
# -> [0..11] direct: 2574 2575 2576 2577 2578 2579 2580 2581 2582 2583 2584 2585
# -> [12] single indirect: 3086
# -> block 3086: 1 of 1024 entries non-zero: [0]=2586
# -> [13] double indirect: 0
# -> [14] triple indirect: 0
```

</details>

File 12 block dùng hết 12 con trỏ trực tiếp, không cần block gián tiếp. File 13 block cần thêm block gián tiếp 3086, trong đó chỉ entry 0 khác 0, trỏ tới block dữ liệu thứ 13 là 2586. Block gián tiếp được tính vào `i_blocks`: 13 + 1 = 14 block = 112 đơn vị 512 byte, trong khi file 12 block có 96. Dòng `twelve.bin` và `thirteen.bin` trong output của script cho cùng hai số 96 và 112 qua `stat`. Số block cụ thể do bộ cấp phát block chọn, và có thể khác giữa các lần chạy.

Block map tốn một con trỏ cho mỗi block, dù các block liền nhau. Tính cho một file 1 GiB liền mạch, tức 262144 block. 12 block đầu dùng con trỏ trực tiếp, 1024 block sau dùng block gián tiếp. 261108 block còn lại (262144 − 12 − 1024) cần ⌈261108 / 1024⌉ = 255 block gián tiếp, nằm dưới một block gián tiếp hai tầng. Tổng cộng 1 + 1 + 255 = 257 block metadata. Cùng file đó bằng extent cần 262144 / 32768 = 8 extent, tức một block lá. Đó là lý do ext4 chuyển sang extent.

### 7.6. Inline data

Với tính năng `inline_data`, file đủ nhỏ được cất ngay trong inode, không tốn block nào. 60 byte đầu nằm trong `i_block`. Phần còn lại nằm trong extended attribute `system.data`, ở vùng trống sau byte 160 của inode. File lớn hơn sức chứa đó thì được chuyển sang block thường ([inlinedata.rst dòng 6-15](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/inlinedata.rst?plain=1#L6-L15)). Output dưới đây đọc file 128 byte, file lớn nhất còn inline, và file 129 byte:

<details>
<summary>Output</summary>

```bash
./extent inline.img 139
# -> inode 139: group 0, index 138, inode table block 41, byte 35328 of the table
# -> type file, i_size 128, i_blocks 0 sectors (0 blocks), i_flags 0x10000000
# -> == inline data: i_block holds 60 bytes
# -> "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefgh"
# -> == in-inode xattr area at byte 160: magic 0xea020000
# -> entry name         name_len index value_offs value_inum value_size
# -> 164   system.data         4     7         24          0         68
# -> value at byte 188: "ijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwx"
# -> total: 60 in i_block + 68 in system.data = 128 bytes (i_size 128)
./extent inline.img 140
# -> inode 140: group 0, index 139, inode table block 41, byte 35584 of the table
# -> type file, i_size 129, i_blocks 8 sectors (1 blocks), i_flags 0x00080000
# -> i_generation 1605285034, i_csum_seed 0x0ffc5a9b
# -> == i_block: extent tree root
# -> header: magic 0xf30a entries 1 max 4 depth 0 generation 0
# -> ext logical   len ee_len  physical
# ->   0       0     1      1      2064
```

</details>

File 128 byte có cờ `0x10000000` và `i_blocks` 0. 60 byte đầu nằm trong `i_block`. Vùng xattr bắt đầu ở byte 160 bằng magic `0xea020000`. Entry đầu ở byte 164 có tên `system.data`: chỉ số tên 7 là nhóm `system.`, độ dài tên 4 là chuỗi `data`. Giá trị 68 byte nằm ở byte 164 + 24 = 188, vì `e_value_offs` tính từ entry đầu. Tổng là 60 + 68 = 128 byte. File 129 byte thì có một extent và một block dữ liệu như file thường.

Con số 128 tính lại được từ source. Kernel lấy chỗ trống sau header xattr, trừ đi giá trị và entry của các xattr đang có, 4 byte 0 đánh dấu hết danh sách entry, và entry của `system.data` ([inline.c dòng 31-100](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inline.c#L31-L100)). Một entry gồm 16 byte cố định cộng tên, làm tròn lên bội 4 ([xattr.h dòng 44-64](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/xattr.h#L44-L64)). Cột cuối là file đã có xattr `user.x` với giá trị 4 byte, như dòng `with user.x=1234` trong output của script:

<div align="center">

| Bước | Không có xattr khác | Có `user.x` |
|:---|---:|---:|
| Vùng xattr sau header magic: 256 − 128 − 32 − 4 | 92 | 92 |
| Trừ giá trị của `user.x`, xếp từ cuối vùng | | 88 |
| Trừ entry `user.x`: 16 + 1, làm tròn lên 20 | | 68 |
| Trừ 4 byte 0 đánh dấu hết entry | 88 | 64 |
| Trừ entry `system.data`: 16 + 4 | 68 | 44 |
| Trừ 3 (`EXT4_XATTR_ROUND`) rồi làm tròn lên bội 4 | 68 | 44 |
| Cộng 60 byte trong `i_block` | 128 | 104 |

</div>

Output dưới đây đọc `x104`, file lớn nhất còn inline khi có `user.x`. Vùng xattr giờ có hai entry, `user.x` rồi `system.data`, và `system.data` chỉ còn chỗ cho 44 byte:

<details>
<summary>Output</summary>

```bash
./extent inline.img 371
# -> inode 371: group 0, index 370, inode table block 41, byte 94720 of the table
# -> type file, i_size 104, i_blocks 0 sectors (0 blocks), i_flags 0x10000000
# -> == inline data: i_block holds 60 bytes
# -> "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefgh"
# -> == in-inode xattr area at byte 160: magic 0xea020000
# -> entry name         name_len index value_offs value_inum value_size
# -> 164   user.x              1     1         88          0          4
# -> 184   system.data         4     7         44          0         44
# -> value at byte 208: "ijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyz"
# -> total: 60 in i_block + 44 in system.data = 104 bytes (i_size 104)
```

</details>

Hai chỗ lệch với tài liệu và với trực giác:

- **inlinedata.rst đưa ra số khác.** Tài liệu viết rằng inode 256 byte sẽ chứa được 160 byte khi có một thay đổi thu gọn khoá của attribute, và trước đó giới hạn là 156 byte ([dòng 17-20](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/inlinedata.rst?plain=1#L17-L20)). Kernel 6.8 với `i_extra_isize` 32 cho 128 byte, như lab đo và như phép tính trên.
- **`stat` báo `st_blocks` 1, không phải 0**, cho mọi file inline trong bảng của script. Kernel cố ý cộng `(size + 511) >> 9` vào số block báo ra cho file inline, để các công cụ như `tar` không tưởng file rỗng ruột ([inode.c dòng 5576-5580](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L5576-L5580)). Trên đĩa, `i_blocks` vẫn là 0.

### 7.7. Bước kiểm cây extent

Mỗi lần đọc một node của cây, `__ext4_ext_check` kiểm node đó theo thứ tự dưới đây ([extents.c dòng 454-513](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/extents.c#L454-L513)). Sai ở bước nào thì dòng lỗi `bad header/extent` của kernel mang thông báo của bước đó:

1. `eh_magic` là `0xF30A` (`invalid magic`).
2. `eh_depth` đúng độ sâu đang đi (`unexpected eh_depth`).
3. `eh_max` khác 0 (`invalid eh_max`) và không vượt sức chứa của node (`too large eh_max`).
4. `eh_entries` không vượt `eh_max` (`invalid eh_entries`), và khác 0 khi độ sâu lớn hơn 0.
5. Từng entry hợp lệ (`invalid extent entries`). Extent phải dài hơn 0 block và nằm trong filesystem. Các entry tăng dần và không chồng nhau ([dòng 363-452](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/extents.c#L363-L452)). Khi bật `block_validity`, mặc định bật, extent còn không được chồng lên vùng metadata như bảng inode, bitmap hay journal ([block_validity.c dòng 343-347](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/block_validity.c#L343-L347), [super.c dòng 4388-4389](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L4388-L4389)).
6. Độ sâu không quá 32 (`too large eh_depth`).
7. Node không phải gốc có checksum đuôi đúng (`extent tree corrupted`).

Bước 1 tới 6 trả `EFSCORRUPTED`, bước 7 trả `EFSBADCRC` ([dòng 494-500](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/extents.c#L494-L500)). Bốn ca cuối trong output của script chạy bước 1, 5 và 7. Ca 1, 3 và 4 sửa `i_block` bằng `debugfs -w`, nên checksum của inode vẫn đúng: dòng `debugfs inode checksum errors: 0`.

<div align="center">

| Ca | Sửa gì | Kernel báo | `cat` nhận |
|:---|:---|:---|:---|
| 1 | `eh_magic` thành `0x1234` | `invalid magic` | `Structure needs cleaning` |
| 2 | Một byte của extent trong block lá | `extent tree corrupted` | `Input/output error` |
| 3 | `ee_start_lo` thành 262144, ngoài filesystem | `invalid extent entries` | `Structure needs cleaning` |
| 4 | `ee_start_lo` thành 145, block đầu của bảng inode | `invalid extent entries` | `Structure needs cleaning` |

</div>

Các chi tiết trong dòng kernel:

- **`pblk 0` ở ca 1, 3 và 4** nghĩa là node hỏng là gốc nằm trong inode, không phải một block. Ca 2 ghi `pblk 32897`, block lá.
- **`max 4(0)` ở ca 1.** 4 là `eh_max` đọc trên đĩa. Số trong ngoặc là sức chứa kernel mong đợi, còn 0 vì kiểm magic thất bại trước khi kernel tính nó. Ở ca 3, kiểm magic đã qua, nên ngoặc ghi 4.
- **262144 ở ca 3** là tổng số block của image 1 GiB, nên block 262144 là block đầu tiên nằm ngoài filesystem.
- **Ca 4 chỉ sai vì `block_validity`.** Block 145 nằm trong filesystem, nhưng thuộc bảng inode. Mount cùng bản sao với `-o noblock_validity` thì `cat` không lỗi: `od` in 13 byte đầu của block 145, giống dòng `block 145` của output, tức các trường đầu của inode 1.
- **Ca 2 qua `dd iflag=direct` nhận `Bad message`**, tức `EBADMSG`, đúng mã `EFSBADCRC`. `cat` đọc qua page cache. Đường đó đánh dấu trang lỗi khi map block thất bại ([readpage.c dòng 290-296](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/readpage.c#L290-L296)), rồi trả `EIO` cho mọi trang lỗi ([filemap.c dòng 2333-2337](https://github.com/torvalds/linux/blob/v6.8/mm/filemap.c#L2333-L2337)). Mã lỗi gốc mất ở đó.

## 8. Hard link và link count

Hard link là thêm một entry thư mục trỏ tới cùng số inode. Mọi tên của một inode ngang hàng nhau: không thể biết tên nào là tên "gốc" ([link(2), mục DESCRIPTION](https://manpages.ubuntu.com/manpages/jammy/en/man2/link.2.html)). Inode đếm số tên của nó trong `i_links_count` ([inodes.rst dòng 80-89](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/inodes.rst?plain=1#L80-L89)). `rm` gọi `unlink`, bỏ một entry và giảm số đếm đi 1. Inode chỉ được trả khi số đếm về 0 và không process nào còn giữ nó (mục 10).

Script dưới đây đo cách `ln` và `rm` đổi số link, cách thư mục đếm link, rồi chạy từng lỗi mà `link(2)` có thể trả. Để lấy đúng errno của system call, không qua các bước kiểm riêng của lệnh `ln`, script gọi `link` và `mkdir` qua perl.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows link counts on ext4: what ln and rm change, the link count of
# directories, every error of link(2), EMLINK at 65000 links and the
# dir_nlink switch of a directory to 1 after 64999 subdirectories.
# Run from the directory that holds this script:
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/links.sh
set -eu
export LC_ALL=C
cd /work

loops=()
cleanup() {
  cd /work
  umount /mnt /mnt2 2>/dev/null || true
  for dev in "${loops[@]}"; do losetup -d "$dev"; done
  rm -f links.img links-small.img
}
trap cleanup EXIT

# Attach image $1 to a new loop device and mount it on $2.
attach() {
  local dev
  dev=$(losetup --find --show "$1")
  if [[ ! $dev =~ ^/dev/loop[0-9]+$ ]]; then
    echo "unexpected device: $dev"
    exit 1
  fi
  loops+=("$dev")
  mkdir -p "$2"
  mount "$dev" "$2"
}

# Call link(2) directly; print OK or the errno name and message.
link_code='
  if (link($ARGV[0], $ARGV[1])) { print "OK\n"; exit }
  my ($name) = grep { $!{$_} } keys %!;
  print "$name $!\n";'

# Print "inode links ctime" of $1 (time of day only).
inode_line() {
  stat -c '%i %h %z' "$1" | awk '{ printf "ino=%-3s links=%-2s ctime=%s\n", $1, $2, $4 }'
}

# Print "mtime=... ctime=..." of directory $1 (time of day only).
dir_times() {
  stat -c '%y %z' "$1" | awk '{ printf "mtime=%s ctime=%s\n", $2, $5 }'
}

truncate -s 1G links.img
mkfs.ext4 -q -F -N 131072 links.img
truncate -s 16M links-small.img
mkfs.ext4 -q -F links-small.img
root_ls=$(debugfs -R 'ls /' links.img 2>/dev/null | tr -s ' ' | sed 's/^ //; s/ $//')
features=$(dumpe2fs -h links.img 2>/dev/null | grep -ow -e dir_index -e dir_nlink | paste -sd' ')
attach links.img /mnt
attach links-small.img /mnt2
cd /mnt

echo "== 1. ln a b"
echo hello > a
echo "before a: $(inode_line a)  dir $(dir_times .)"
sleep 1
ln a b
echo "after  a: $(inode_line a)  dir $(dir_times .)"
echo "after  b: $(inode_line b)"

echo "== 2. rm a"
rm a
echo "b: $(inode_line b)  content=$(cat b)"

echo "== 3. directory link counts"
mkdir d
echo "mkdir d            d links=$(stat -c %h d)"
mkdir d/s1 d/s2
echo "mkdir d/s1 d/s2    d links=$(stat -c %h d)"
touch d/f
echo "touch d/f          d links=$(stat -c %h d)"
echo "root ino=$(stat -c %i /mnt) links=$(stat -c %h /mnt) subdirs: $(find . -mindepth 1 -maxdepth 1 -type d -printf '%f\n' | sort | paste -sd' ')"
echo "root entries after mkfs (debugfs ls /): $root_ls"

echo "== 4. link(2) errors"
mkdir u
chown 1000:1000 u
echo secret > u/root600
chmod 600 u/root600
echo mine > u/mine
chown 1000:1000 u/mine
printf '%-34s %s\n' "other fs: b -> /mnt2/b" "$(perl -e "$link_code" b /mnt2/b)"
printf '%-34s %s\n' "directory: d -> d2" "$(perl -e "$link_code" d d2)"
printf '%-34s %s\n' "name exists: b -> d/f" "$(perl -e "$link_code" b d/f)"
printf '%-34s %s\n' "source missing: nosuch -> x" "$(perl -e "$link_code" nosuch x)"
echo "protected_hardlinks = $(cat /proc/sys/fs/protected_hardlinks)"
as_user() { setpriv --reuid=1000 --regid=1000 --clear-groups "$@"; }
printf '%-34s %s\n' "uid 1000: root 0600 file -> link" "$(as_user perl -e "$link_code" u/root600 u/l1)"
printf '%-34s %s\n' "uid 1000: own file -> link" "$(as_user perl -e "$link_code" u/mine u/l2)"

echo "== 5. EMLINK"
mkdir e
echo x > e/f
perl -e '
  my $n = 0;
  $n++ while link("e/f", "e/l$n");
  my $err = $!;
  printf "new links: %d  st_nlink: %d  error: %s\n", $n, (stat "e/f")[3], $err;'

echo "== 6. dir_nlink"
echo "features: $features"
mkdir many
perl -e '
  for my $i (1 .. 64999) {
    mkdir "many/s$i" or die "mkdir s$i: $!\n";
    printf "after %d subdirs: st_nlink=%d\n", $i, (stat "many")[3] if $i >= 64998;
  }
  rmdir "many/s1" or die;
  printf "after rmdir s1:      st_nlink=%d\n", (stat "many")[3];'
echo "flags of many: $(lsattr -d many | cut -d' ' -f1)"
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/links.sh
# -> == 1. ln a b
# -> before a: ino=12  links=1  ctime=09:37:18.154329091  dir mtime=09:37:18.154329091 ctime=09:37:18.154329091
# -> after  a: ino=12  links=2  ctime=09:37:19.160335329  dir mtime=09:37:19.160335329 ctime=09:37:19.160335329
# -> after  b: ino=12  links=2  ctime=09:37:19.160335329
# -> == 2. rm a
# -> b: ino=12  links=1  ctime=09:37:19.166335366  content=hello
# -> == 3. directory link counts
# -> mkdir d            d links=2
# -> mkdir d/s1 d/s2    d links=4
# -> touch d/f          d links=4
# -> root ino=2 links=4 subdirs: d lost+found
# -> root entries after mkfs (debugfs ls /): 2 (12) . 2 (12) .. 11 (4060) lost+found
# -> == 4. link(2) errors
# -> other fs: b -> /mnt2/b             EXDEV Invalid cross-device link
# -> directory: d -> d2                 EPERM Operation not permitted
# -> name exists: b -> d/f              EEXIST File exists
# -> source missing: nosuch -> x        ENOENT No such file or directory
# -> protected_hardlinks = 1
# -> uid 1000: root 0600 file -> link   EPERM Operation not permitted
# -> uid 1000: own file -> link         OK
# -> == 5. EMLINK
# -> new links: 64999  st_nlink: 65000  error: Too many links
# -> == 6. dir_nlink
# -> features: dir_index dir_nlink
# -> after 64998 subdirs: st_nlink=65000
# -> after 64999 subdirs: st_nlink=1
# -> after rmdir s1:      st_nlink=1
# -> flags of many: -----------I--e-------
```

</details>

### 8.1. Tạo và xoá tên

Phần 1 và 2 của output:

- **`ln a b` không tạo inode mới.** `a` và `b` cùng là inode 12, và số link lên 2. Ba giá trị đổi theo: ctime của inode, vì số link là thông tin của inode, và mtime cùng ctime của thư mục, vì thư mục có thêm một entry. `__ext4_link` đặt ctime của inode rồi tăng số link ([namei.c dòng 3456-3471](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L3456-L3471)). Thêm entry thì đặt mtime và ctime của thư mục ([namei.c dòng 2210](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L2210)). Ba giá trị bằng nhau tới nano giây, `09:37:19.160335329`. Kernel lấy giờ cho timestamp từ coarse clock, loại đồng hồ chỉ nhích mỗi tick ([inode.c dòng 2492-2498](https://github.com/torvalds/linux/blob/v6.8/fs/inode.c#L2492-L2498)). Các lần đặt rơi vào cùng một tick.
- **`rm a` chỉ bỏ một tên.** `b` vẫn đọc ra `hello`, số link về 1, và ctime của inode lại đổi. `__ext4_unlink` xoá entry, giảm số link, rồi đặt ctime của inode ([namei.c dòng 3273-3292](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L3273-L3292)). Cũng ở đó, inode vừa về 0 link được đưa vào danh sách orphan (mục 10.3).

### 8.2. Link count của thư mục

Thư mục có ít nhất 2 link: entry của nó trong thư mục cha, và entry `.` của chính nó. Mỗi thư mục con thêm 1 link, từ entry `..` của thư mục con ([inodes.rst dòng 83-89](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/inodes.rst?plain=1#L83-L89)). Vì vậy số link của thư mục là 2 cộng số thư mục con. Phần 3 của output khớp với quy tắc này:

- **`d` mới có 2 link**, có 2 thư mục con thì 4 link. File `d/f` không thêm link nào cho `d`, vì file không có entry `..`.
- **Thư mục gốc có 4 link.** Gốc không có thư mục cha, và `..` của gốc trỏ về chính nó. Dòng `debugfs ls /` cho thấy điều đó: cả `.` lẫn `..` đều là inode 2. 4 link gồm `.`, `..`, `..` của `lost+found` và `..` của `d`. Số trong ngoặc là `rec_len` của từng entry: 12, 12, và 4060 = 4096 − 12 − 12 − 12. 12 byte cuối là entry giả chứa checksum của block thư mục ([filesystem.md](../filesystem.md#51-entry-thư-mục) mục 5.1).

`i_links_count` là số 16 bit, và ext4 giới hạn mỗi inode 65000 link (`EXT4_LINK_MAX`, [ext4.h dòng 327](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4.h#L327)). Một thư mục vì vậy chỉ chứa được 64998 thư mục con, nếu số link phải đếm đúng. Tính năng `dir_nlink` bỏ giới hạn này: thư mục vượt 65000 link được ghi số link bằng 1, nghĩa là "không đếm" ([namei.c dòng 2752-2768](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L2752-L2768)). Phần 6 của output tạo thư mục con cho tới khi vượt giới hạn:

- **64998 thư mục con: 65000 link**, đúng 2 + 64998.
- **64999 thư mục con: 1 link.** Số đếm sẽ thành 65001, vượt giới hạn, nên kernel ghi 1.
- **Xoá một thư mục con, số link vẫn là 1.** Khi giảm, kernel không đụng tới thư mục có từ 2 link trở xuống ([namei.c dòng 2775-2779](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L2775-L2779)). Một khi đã thành 1, số link không quay lại đếm đúng nữa.

Quy tắc về 1 link chỉ áp dụng cho thư mục có chỉ mục htree. Thư mục không có htree, ví dụ khi tắt `dir_index`, thì `mkdir` thứ 64999 trả `EMLINK` ([ext4.h dòng 2447-2450](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4.h#L2447-L2450), [namei.c dòng 3004-3005](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L3004-L3005)). Dòng `flags of many` có chữ `I`, tức cờ `INDEX` `0x1000` của htree ([inodes.rst dòng 262-263](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/inodes.rst?plain=1#L262-L263)), và chữ `e` của cờ `EXTENTS`. Thư mục 65000 entry đã có htree, như chữ `I` xác nhận ([filesystem.md](../filesystem.md#53-thư-mục-lớn-và-htree) mục 5.3).

### 8.3. Lỗi khi tạo hard link

Phần 4 và 5 của output chạy từng lỗi. Bảng dưới gom chúng, cùng dòng kernel trả ra mỗi lỗi:

<div align="center">

| Trường hợp | errno | Kernel kiểm ở |
|:---|:---|:---|
| Tên mới ở filesystem khác | `EXDEV` | `do_linkat` so mount của hai đường dẫn ([namei.c dòng 4669-4673](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L4669-L4673)) |
| Tên cũ là thư mục | `EPERM` | `vfs_link` từ chối thư mục ([dòng 4575-4593](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L4575-L4593)) |
| Tên mới đã có | `EEXIST` | `filename_create` thấy tên mới đã có ([namei.c dòng 3901-3903](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L3901-L3903)), vì `link` không ghi đè ([link(2), mục DESCRIPTION](https://manpages.ubuntu.com/manpages/jammy/en/man2/link.2.html)) |
| Tên cũ không có | `ENOENT` | `do_linkat` tra tên cũ bằng `filename_lookup` ([namei.c dòng 4659-4663](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L4659-L4663)) |
| File không thuộc mình, khi `protected_hardlinks` = 1 | `EPERM` | `may_linkat` ([dòng 1187-1208](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L1187-L1208)) |
| Inode đã có 65000 link | `EMLINK` | `ext4_link` ([namei.c dòng 3494-3501](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L3494-L3501)) |

</div>

Ba lỗi cần giải thích thêm:

- **`EXDEV` đến từ việc số inode chỉ có nghĩa trong một filesystem** (mục 2.1). Entry thư mục chỉ chứa số inode, nên không trỏ được sang filesystem khác. Kernel từ chối cả khi hai đường dẫn ở hai mount point của cùng một filesystem ([link(2), mục ERRORS](https://manpages.ubuntu.com/manpages/jammy/en/man2/link.2.html)).
- **`protected_hardlinks`** chặn một kiểu tấn công: user tạo hard link tới file của root trong thư mục ai cũng ghi được như `/tmp`, rồi chờ một process của root đi theo tên đó ([fs.rst dòng 188-203](https://github.com/torvalds/linux/blob/v6.8/Documentation/admin-guide/sysctl/fs.rst?plain=1#L188-L203)). Máy đo đặt giá trị 1, như dòng `protected_hardlinks = 1` của output. Khi đó user chỉ được tạo hard link tới file mình sở hữu, hoặc file mình có quyền đọc và ghi. uid 1000 vì vậy không link được file `0600` của root, nhưng link được file của chính nó.
- **`EMLINK` đến sau 64999 link mới.** File bắt đầu với 1 link, cộng 64999 thành 65000 = `EXT4_LINK_MAX`, và lần tiếp theo bị từ chối với `Too many links`.

Còn hai lỗi nữa mà script này không chạy: filesystem không có hard link, như FAT, trả `EPERM` (mục 12). Inode đã mất hết tên trả `ENOENT`, kể cả khi còn mở (mục 10.5).

## 9. Symlink

Symlink là một file riêng, có inode riêng, mà nội dung là một chuỗi đường dẫn ([symlink(7), mục DESCRIPTION](https://manpages.ubuntu.com/manpages/jammy/en/man7/symlink.7.html)). Khi đi theo đường dẫn mà gặp symlink, kernel đọc chuỗi đó và đi tiếp từ nó ([path_resolution(7), mục Step 2: walk along the path](https://manpages.ubuntu.com/manpages/jammy/en/man7/path_resolution.7.html)). Khác với hard link, symlink trỏ tới một tên, không trỏ tới inode. Tên đó có thể không tồn tại, hay nằm ở filesystem khác.

Script dưới đây so hai cách lưu symlink, so symlink với hard link khi file đích bị đổi tên, và tìm giới hạn số symlink trên một đường dẫn:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows symbolic links on ext4: fast (target in the inode) vs slow (target
# in a data block), a symlink as its own inode, what happens when the target
# is renamed, and the ELOOP limit of 40 followed links.
# Run from the directory that holds this script:
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/symlinks.sh
set -eu
export LC_ALL=C
cd /work

dev=""
cleanup() {
  cd /work
  umount /mnt 2>/dev/null || true
  if [[ -n $dev ]]; then losetup -d "$dev"; fi
  rm -f sym.img
}
trap cleanup EXIT

truncate -s 64M sym.img
mkfs.ext4 -q -F sym.img
dev=$(losetup --find --show sym.img)
if [[ ! $dev =~ ^/dev/loop[0-9]+$ ]]; then
  echo "unexpected device: $dev"
  exit 1
fi
mount "$dev" /mnt
cd /mnt

echo "== 1. fast and slow symlink"
t59=/srv/data/projects/inode-lab/symlink-target/target-59-chars
t60=/srv/data/projects/inode-lab/symlink-targets/target-60-chars
ln -s "$t59" fast
ln -s "$t60" slow
echo "target lengths: ${#t59} ${#t60}"
stat -c '%s %b %n' fast slow
cd /work
umount /mnt
for name in fast slow; do
  echo "debugfs stat /$name:"
  debugfs -R "stat /$name" sym.img 2>/dev/null |
    grep -e '^Inode:' -e '^Fast link dest' -e '^EXTENTS' -e '^(0)' | tr -s ' ' | sed 's/^/  /'
done
echo "debugfs block_dump -f /slow 0:"
debugfs -R "block_dump -f /slow 0" sym.img 2>/dev/null | head -5 | sed 's/^/  /'
mount "$dev" /mnt
cd /mnt

echo "== 2. a symlink is its own inode"
echo data > file
chmod 644 file
ln -s file lnk
stat -c '%-4n ino=%i %A' lnk file
chmod 600 lnk
echo "after chmod 600 lnk:"
stat -c '%-4n ino=%i %A' lnk file

echo "== 3. rename the target"
echo hello > orig
ln orig hard
ln -s orig soft
mv orig moved
echo "cat hard: $(cat hard 2>&1)"
echo "cat soft: $(cat soft 2>&1 || true)"
echo "stat soft: $(stat -c '%N %F' soft)"

echo "== 4. ELOOP"
for n in 38 39 40 41 42; do
  mkdir "c$n"
  echo ok > "c$n/file"
  for ((i = 1; i < n; i++)); do ln -s "l$((i + 1))" "c$n/l$i"; done
  ln -s file "c$n/l$n"
  printf 'N=%s  %s\n' "$n" "$(cat "c$n/l1" 2>&1 || true)"
done
ln -s b a
ln -s a b
echo "cycle a->b->a: $(cat a 2>&1 || true)"
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/symlinks.sh
# -> == 1. fast and slow symlink
# -> target lengths: 59 60
# -> 59 0 fast
# -> 60 8 slow
# -> debugfs stat /fast:
# ->   Inode: 12 Type: symlink Mode: 0777 Flags: 0x0
# ->   Fast link dest: "/srv/data/projects/inode-lab/symlink-target/target-59-chars"
# -> debugfs stat /slow:
# ->   Inode: 13 Type: symlink Mode: 0777 Flags: 0x80000
# ->   EXTENTS:
# ->   (0):2065
# -> debugfs block_dump -f /slow 0:
# ->   0000  2f73 7276 2f64 6174 612f 7072 6f6a 6563  /srv/data/projec
# ->   0020  7473 2f69 6e6f 6465 2d6c 6162 2f73 796d  ts/inode-lab/sym
# ->   0040  6c69 6e6b 2d74 6172 6765 7473 2f74 6172  link-targets/tar
# ->   0060  6765 742d 3630 2d63 6861 7273 0000 0000  get-60-chars....
# ->   0100  0000 0000 0000 0000 0000 0000 0000 0000  ................
# -> == 2. a symlink is its own inode
# -> lnk  ino=15 lrwxrwxrwx
# -> file ino=14 -rw-r--r--
# -> after chmod 600 lnk:
# -> lnk  ino=15 lrwxrwxrwx
# -> file ino=14 -rw-------
# -> == 3. rename the target
# -> cat hard: hello
# -> cat soft: cat: soft: No such file or directory
# -> stat soft: 'soft' -> 'orig' symbolic link
# -> == 4. ELOOP
# -> N=38  ok
# -> N=39  ok
# -> N=40  ok
# -> N=41  cat: c41/l1: Too many levels of symbolic links
# -> N=42  cat: c42/l1: Too many levels of symbolic links
# -> cycle a->b->a: cat: a: Too many levels of symbolic links
```

</details>

### 9.1. Fast và slow symlink

ext4 cất đường đích ngay trong `i_block` khi nó vừa: đó là fast symlink. Đường dài hơn thì cần một block dữ liệu: slow symlink. Điều kiện nằm ở `ext4_symlink`: độ dài tính cả byte 0 kết thúc chuỗi lớn hơn 60 thì dùng block ([namei.c dòng 3413-3433](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L3413-L3433)). Độ dài đó là `strlen` + 1 ([hooks.c dòng 234-241](https://github.com/torvalds/linux/blob/v6.8/fs/crypto/hooks.c#L234-L241)):

<div align="center">

| Đích | `strlen` + 1 | So với 60 | Cách lưu | `st_size` | `st_blocks` |
|:---|---:|:---|:---|---:|---:|
| 59 ký tự | 60 | không lớn hơn | Fast, trong `i_block` | 59 | 0 |
| 60 ký tự | 61 | lớn hơn | Slow, một block dữ liệu | 60 | 8 |

</div>

Hai cột cuối là số đo ở phần 1 của output. Fast symlink không có cờ `EXTENTS`: kernel xoá cờ đó trước khi chép chuỗi vào `i_block`. Kernel nhận ra fast symlink khi inode không có inline data, và `i_blocks` trừ phần của block xattr, nếu `i_file_acl` khác 0, bằng 0 ([inode.c dòng 146-158](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L146-L158)). debugfs in `Flags: 0x0` và `Fast link dest` cho symlink 59 ký tự. Symlink 60 ký tự có `Flags: 0x80000` và một extent tới block 2065. `block_dump` in nội dung block đó: chuỗi đích rồi toàn số 0. Cột offset của `block_dump` viết theo hệ 8: `0020` là byte 16.

Chương trình ở mục 7 đọc thẳng hai symlink trên image của mục 7, cùng độ dài 59 và 60 ký tự:

<details>
<summary>Output</summary>

```bash
./extent data.img 16
# -> inode 16: group 0, index 15, inode table block 145, byte 3840 of the table
# -> type symlink, i_size 59, i_blocks 0 sectors (0 blocks), i_flags 0x00000000
# -> == fast symlink: target in i_block, 59 bytes
# -> "/srv/backups/2026/11/30/projects/reports/monthly-summary-v1"
./extent data.img 17
# -> inode 17: group 0, index 16, inode table block 145, byte 4096 of the table
# -> type symlink, i_size 60, i_blocks 8 sectors (1 blocks), i_flags 0x00080000
# -> i_generation 546075627, i_csum_seed 0xbddffec9
# -> == i_block: extent tree root
# -> header: magic 0xf30a entries 1 max 4 depth 0 generation 0
# -> ext logical   len ee_len  physical
# ->   0       0     1      1      4247
# -> == slow symlink: target in block 4247, 60 bytes
# -> "/srv/backups/2026/11/30/projects/reports/monthly-summary-v10"
```

</details>

Symlink 59 ký tự có `i_blocks 0`, cờ `0x00000000`, và chuỗi đích nằm trong `i_block`. Symlink 60 ký tự có `i_blocks 8`, cờ `EXTENTS`, và chuỗi đích nằm trong block 4247.

### 9.2. Inode của symlink

Symlink có inode riêng. Phần 2 của output: symlink là inode 15, file đích là inode 14. Symlink luôn có quyền `lrwxrwxrwx`. Trên Linux, quyền của symlink không được dùng ở thao tác nào, luôn là `0777` và không đổi được ([symlink(7), mục Symbolic link ownership, permissions, and timestamps](https://manpages.ubuntu.com/manpages/jammy/en/man7/symlink.7.html)). `chmod 600 lnk` đi theo symlink và đổi quyền của file đích thành `-rw-------`, còn symlink giữ nguyên.

Phần 3 đổi tên file đích, để thấy khác biệt cốt lõi giữa hai loại link. Hình dưới vẽ lại trạng thái trước và sau `mv orig moved`:

<p align="center">
  <img src="images/hard_symlink.svg" alt="Hard link và symlink khi đổi tên file đích. Trước mv orig moved: entry orig và hard cùng trỏ tới inode của file, links 2, nội dung hello; entry soft trỏ tới inode của symlink có i_block bằng chuỗi orig, kernel đi lại đường dẫn để tìm tên orig. Sau mv: entry moved và hard vẫn trỏ tới inode của file, links 2; symlink vẫn chứa chuỗi orig, nhưng không còn tên orig, nên cat soft báo No such file or directory">
</p>

`hard` vẫn đọc ra `hello`, vì nó trỏ tới inode, và inode không đổi khi đổi tên. `soft` báo `No such file or directory`, vì nó chứa chuỗi `orig`, và tên `orig` không còn. Symlink đó gọi là symlink treo (dangling). Bản thân nó vẫn còn: `stat soft` không đi theo link, và in `'soft' -> 'orig'`.

### 9.3. Giới hạn 40 symlink

Mỗi lần đi theo đường dẫn, kernel đếm số symlink đã đi qua. Lần đi qua symlink thứ 41 trả `ELOOP`, vì kiểm `total_link_count++ >= MAXSYMLINKS` với `MAXSYMLINKS` bằng 40 ([namei.c dòng 1730-1733](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L1730-L1733), [namei.h dòng 13](https://github.com/torvalds/linux/blob/v6.8/include/linux/namei.h#L13)). Phần 4 của output tạo chuỗi N symlink nối nhau, symlink cuối trỏ tới một file thường:

- **N = 38, 39, 40 mở được file.** Với N = 40, lúc đi qua symlink cuối, bộ đếm mới là 39, nhỏ hơn 40.
- **N = 41 và 42 báo `Too many levels of symbolic links`.** Lúc tới symlink thứ 41, bộ đếm đã là 40.
- **Vòng `a -> b -> a` cũng báo `ELOOP`.** Kernel không dò vòng lặp. Nó chỉ đi tới khi bộ đếm chạm 40.

## 10. Vòng đời inode

Inode có hai bản trong lúc được dùng: bản trên đĩa trong bảng inode, và bản trong bộ nhớ mà kernel thao tác. Bản trong bộ nhớ có hai bộ đếm. `i_nlink` đếm số tên, như `i_links_count` trên đĩa. `i_count` đếm số chỗ đang tham chiếu tới inode, như file đang mở hay dentry trong cache ([fs.h dòng 662-675](https://github.com/torvalds/linux/blob/v6.8/include/linux/fs.h#L662-L675), [dòng 715](https://github.com/torvalds/linux/blob/v6.8/include/linux/fs.h#L715)). Inode chỉ bị xoá khi cả hai về 0. Script dưới đây theo dõi một inode qua các trạng thái đó. Mỗi "snapshot" là một bản sao của file image chụp trong lúc filesystem vẫn mount, rồi đọc bằng debugfs.

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows the life of an ext4 inode: the in-memory inode runs ahead of the
# on-disk inode, an unlinked file lives on while open (orphan list chained
# through i_dtime), mount and e2fsck clean orphans after a crash, and an
# O_TMPFILE inode (via ./tmpfile). Run from the directory of this script:
#   gcc -static -O2 -Wall -Wextra tmpfile.c -o tmpfile
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/lifetime.sh
set -euo pipefail
export LC_ALL=C
cd /work
loop=""
loop2=""

cleanup() {
    fsfreeze -u /mnt 2>/dev/null || true
    umount /mnt2 2>/dev/null || true
    umount /mnt 2>/dev/null || true
    if [ -n "$loop2" ]; then losetup -d "$loop2"; fi
    if [ -n "$loop" ]; then losetup -d "$loop"; fi
    rm -f life.img snap*.img crash*.img
}
trap cleanup EXIT

attach() {
    local dev
    dev=$(losetup --find --show "$1")
    if [[ ! $dev =~ ^/dev/loop[0-9]+$ ]]; then
        echo "unexpected loop device name" >&2
        exit 1
    fi
    echo "$dev"
}

# Copy the image as it is now on the backing file.
snap() { cp --sparse=always life.img "$1"; }

# Copy the image while the filesystem is frozen (journal checkpointed).
freeze_snap() {
    fsfreeze -f /mnt
    cp --sparse=always life.img "$1"
    fsfreeze -u /mnt
}

# Number after "<name>:" in debugfs stat of inode $2 in image $1.
field() { debugfs -R "stat <$2>" "$1" 2>/dev/null | sed -n "s/.*$3: *\([0-9]*\).*/\1/p" | head -1; }

# i_dtime of inode $2 as a decimal number (debugfs prints it in hex).
raw_dtime() {
    local hex
    hex=$(debugfs -R "stat <$2>" "$1" 2>/dev/null | sed -n 's/.*dtime: 0x\([0-9a-f]*\).*/\1/p')
    echo $((16#${hex:-0}))
}

# Inode bitmap bit of inode $2.
in_use() {
    if debugfs -R "testi <$2>" "$1" 2>/dev/null | grep -q 'marked in use'; then
        echo yes
    else
        echo no
    fi
}

# Committed transactions that the journal still holds (not checkpointed).
commits() { debugfs -R logdump "$1" 2>/dev/null | grep -c 'commit block' || true; }

# Head of the orphan list (s_last_orphan); dumpe2fs omits the line when 0.
orphan_head() {
    dumpe2fs -h "$1" 2>/dev/null | grep 'First orphan inode' || echo "First orphan inode:       (none)"
}

df_used() { df -k --output=used "$1" | tail -1 | tr -d ' '; }

# Extent list of inode $2, "-" when it has none.
extents() {
    debugfs -R "stat <$2>" "$1" 2>/dev/null | sed -n '/^EXTENTS:/{n;p;}' | grep . || echo -
}

# First 4 bytes of one 4 KiB block of an image, NUL shown as 0.
block_head() { dd if="$1" bs=4096 skip="$2" count=1 2>/dev/null | head -c 4 | tr '\0' '0'; }

row_format='%-10s %-6s %-5s %-5s %-6s %-16s %-6s %s\n'

# One row: what the home location of inode $2 holds in image $3.
home_row() {
    local ino=$2
    printf "$row_format" "$1" "$(in_use "$3" "$ino")" \
        "$(field "$3" "$ino" Links)" "$(field "$3" "$ino" Size)" \
        "$(field "$3" "$ino" Blockcount)" "$(extents "$3" "$ino")" \
        "$(block_head "$3" "$data_blk")" "$(commits "$3")"
}

orphan_row() {
    printf '  ino %-3s links=%s dtime(raw)=%-10s blocks=%-6s extents=%s\n' "$2" \
        "$(field "$1" "$2" Links)" "$(raw_dtime "$1" "$2")" \
        "$(field "$1" "$2" Blockcount)" "$(extents "$1" "$2")"
}

# Run e2fsck with option $1 on image $2; drop blank, version and pass lines.
run_fsck() {
    local rc=0 out
    out=$(e2fsck "$1" "$2" 2>&1) || rc=$?
    echo "$out" | grep -v -e '^$' -e '^e2fsck 1' -e '^Pass '
    echo "exit=$rc"
}

# Kernel lines of loop device $2 logged after marker $1. The "mounted
# filesystem" line is rate limited by ext4, so it is not always there: drop it.
new_kernel_lines() {
    dmesg --notime | sed -n "/$1/,\$p" | grep "(${2#/dev/})" | grep -v 'mounted filesystem' |
        sed 's/(loop[0-9]*)/(<loop>)/'
}

mkfs.ext4 -q -F -U 0e000000-0000-4000-8000-00000000000e \
    -E lazy_itable_init=0,lazy_journal_init=0 life.img 256M > /dev/null
echo "== image"
dumpe2fs -h life.img 2>/dev/null | grep -E '^(Filesystem features|Inode count|Block size|Inode size)' | expand
loop=$(attach life.img)
mkdir -p /mnt /mnt2
mount "$loop" /mnt

echo "== A: in-memory inode vs home location"
head -c 8192 /dev/zero | tr '\0' 'a' > /mnt/new.txt
a_ino=$(stat -c %i /mnt/new.txt)
echo "kernel (stat): $(stat -c 'ino=%i size=%s blocks=%b' /mnt/new.txt)"
snap snap1.img
sync /mnt/new.txt
snap snap2.img
sync
snap snap3.img
data_blk=$(extents snap3.img "$a_ino" | sed 's/.*://; s/-.*//')
echo "data block (from snapshot 3): $data_blk"
printf "$row_format" snapshot in_use links size blocks extents data commits
home_row "1 no sync" "$a_ino" snap1.img
home_row "2 fsync" "$a_ino" snap2.img
home_row "3 sync" "$a_ino" snap3.img

echo "== B: unlink of an open file"
exec 3> /mnt/big
head -c 32M /dev/zero >&3
sync
b_ino=$(stat -c %i /mnt/big)
echo "before rm: df_used=$(df_used /mnt) du=$(du -sk /mnt | cut -f1)"
rm /mnt/big
echo "after rm:  df_used=$(df_used /mnt) du=$(du -sk /mnt | cut -f1)"
stat -c '%N' /proc/$$/fd/3 | sed "s|/proc/$$/|/proc/<pid>/|"
echo "stat -L fd 3: $(stat -L -c 'ino=%i links=%h size=%s' /proc/$$/fd/3)"
freeze_snap snapB1.img
orphan_head snapB1.img
orphan_row snapB1.img "$b_ino"
exec 4> /mnt/big2
head -c 32M /dev/zero >&4
b2_ino=$(stat -c %i /mnt/big2)
rm /mnt/big2
echo "-- second orphan"
echo "after rm big2: df_used=$(df_used /mnt) du=$(du -sk /mnt | cut -f1)"
freeze_snap snapB2.img
orphan_head snapB2.img
orphan_row snapB2.img "$b2_ino"
orphan_row snapB2.img "$b_ino"
exec 3>&- 4>&-
echo "-- after closing fd 3 and fd 4"
echo "df_used=$(df_used /mnt) du=$(du -sk /mnt | cut -f1)"
freeze_snap snapB3.img
orphan_head snapB3.img
orphan_row snapB3.img "$b2_ino"
orphan_row snapB3.img "$b_ino"
echo "now=$(date +%s)"

echo "== C: crash with two orphans (copies of the second snapshot)"
cp --sparse=always snapB2.img crash1.img
cp --sparse=always snapB2.img crash2.img
loop2=$(attach crash1.img)
mark="lab-iE-$(date +%s%N)"
echo "$mark" > /dev/kmsg
mount "$loop2" /mnt2
new_kernel_lines "$mark" "$loop2"
echo "df_used=$(df_used /mnt2)"
umount /mnt2
losetup -d "$loop2"
loop2=""
echo "-- e2fsck -fn"
run_fsck -fn crash2.img
echo "-- e2fsck -fy"
run_fsck -fy crash2.img

echo "== D: recover a deleted file that is still open"
exec 5> /mnt/lost
head -c 1M /dev/zero >&5
echo "lost ino=$(stat -c %i /mnt/lost)"
rm /mnt/lost
cp /proc/$$/fd/5 /mnt/restored
echo "restored ino=$(stat -c %i /mnt/restored) size=$(stat -c %s /mnt/restored)"
ln -L /proc/$$/fd/5 /mnt/x 2>&1 | sed "s|/proc/$$/|/proc/<pid>/|" || true
exec 5>&-

echo "== E: O_TMPFILE"
./tmpfile /mnt 'fsfreeze -f /mnt && cp --sparse=always life.img snapE.img && fsfreeze -u /mnt && dumpe2fs -h snapE.img 2>/dev/null | grep "First orphan"'
```

</details>

Chương trình C dưới đây tạo inode không có tên bằng `O_TMPFILE`, cho mục 10.5. Script ở trên gọi nó ở phần E.

<details>
<summary>Code</summary>

```c
// Shows an O_TMPFILE inode: born with 0 links, linkable into a name
// unless O_EXCL was given, and kept on the orphan list while unnamed.
// Build on the host, run inside the container by lifetime.sh:
//   gcc -static -O2 -Wall -Wextra tmpfile.c -o tmpfile
//   ./tmpfile /mnt 'command run while an unnamed inode is open'
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *dir;

static int open_tmp(int extra_flags)
{
    int fd = open(dir, O_TMPFILE | O_RDWR | extra_flags, 0600);
    if (fd < 0) {
        perror("open O_TMPFILE");
        exit(1);
    }
    return fd;
}

static void print_fd(const char *label, int fd)
{
    struct stat st;
    fstat(fd, &st);
    printf("%-26s ino=%lu nlink=%lu size=%ld\n", label,
           (unsigned long)st.st_ino, (unsigned long)st.st_nlink,
           (long)st.st_size);
}

static int link_fd(int fd, const char *name)
{
    char proc_path[64];
    char new_path[256];
    snprintf(proc_path, sizeof proc_path, "/proc/self/fd/%d", fd);
    snprintf(new_path, sizeof new_path, "%s/%s", dir, name);
    int rc = linkat(AT_FDCWD, proc_path, AT_FDCWD, new_path,
                    AT_SYMLINK_FOLLOW);
    if (rc == 0)
        printf("%-26s 0\n", "linkat");
    else
        printf("%-26s -1 %s\n", "linkat", strerror(errno));
    return rc;
}

static void case_link(void)
{
    char data[5000];
    char path[256];
    struct stat st;
    memset(data, 'x', sizeof data);
    int fd = open_tmp(0);
    if (write(fd, data, sizeof data) != (ssize_t)sizeof data)
        perror("write");
    print_fd("O_TMPFILE, after write", fd);
    link_fd(fd, "named");
    print_fd("after linkat", fd);
    snprintf(path, sizeof path, "%s/named", dir);
    stat(path, &st);
    printf("%-26s ino=%lu size=%ld\n", "stat named",
           (unsigned long)st.st_ino, (long)st.st_size);
    close(fd);
}

static void case_excl(void)
{
    int fd = open_tmp(O_EXCL);
    print_fd("O_TMPFILE|O_EXCL", fd);
    link_fd(fd, "named_excl");
    close(fd);
}

static void case_orphan(const char *hook)
{
    int fd = open_tmp(0);
    print_fd("O_TMPFILE, held open", fd);
    fflush(stdout);
    if (system(hook) != 0)
        printf("hook failed\n");
    close(fd);
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s DIR HOOK_COMMAND\n", argv[0]);
        return 2;
    }
    dir = argv[1];
    printf("-- case 1: link an unnamed inode\n");
    case_link();
    printf("-- case 2: O_EXCL forbids the link\n");
    case_excl();
    printf("-- case 3: unnamed inode during a snapshot\n");
    case_orphan(argv[2]);
    return 0;
}
```

</details>

Output của cả hai, chạy trong một container:

<details>
<summary>Output</summary>

```bash
gcc -static -O2 -Wall -Wextra tmpfile.c -o tmpfile
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/lifetime.sh
# -> == image
# -> Filesystem features:      has_journal ext_attr resize_inode dir_index filetype extent 64bit flex_bg sparse_super large_file huge_file dir_nlink extra_isize metadata_csum
# -> Inode count:              65536
# -> Block size:               4096
# -> Inode size:               256
# -> == A: in-memory inode vs home location
# -> kernel (stat): ino=12 size=8192 blocks=16
# -> data block (from snapshot 3): 4139
# -> snapshot   in_use links size  blocks extents          data   commits
# -> 1 no sync  no     0     0     0      -                0000   0
# -> 2 fsync    no     0     0     0      -                aaaa   1
# -> 3 sync     yes    1     8192  16     (0-1):4139-4140  aaaa   1
# -> == B: unlink of an open file
# -> before rm: df_used=32800 du=32796
# -> after rm:  df_used=32800 du=28
# -> '/proc/<pid>/fd/3' -> '/mnt/big (deleted)'
# -> stat -L fd 3: ino=13 links=0 size=33554432
# -> First orphan inode:       13
# ->   ino 13  links=0 dtime(raw)=0          blocks=65536  extents=(0-8191):38912-47103
# -> -- second orphan
# -> after rm big2: df_used=65568 du=28
# -> First orphan inode:       14
# ->   ino 14  links=0 dtime(raw)=13         blocks=65536  extents=(0-8191):47104-55295
# ->   ino 13  links=0 dtime(raw)=0          blocks=65536  extents=(0-8191):38912-47103
# -> -- after closing fd 3 and fd 4
# -> df_used=32 du=28
# -> First orphan inode:       (none)
# ->   ino 14  links=0 dtime(raw)=1796031522 blocks=0      extents=-
# ->   ino 13  links=0 dtime(raw)=1796031522 blocks=0      extents=-
# -> now=1796031522
# -> == C: crash with two orphans (copies of the second snapshot)
# -> EXT4-fs (<loop>): 2 orphan inodes deleted
# -> EXT4-fs (<loop>): recovery complete
# -> df_used=32
# -> -- e2fsck -fn
# -> Deleted inode 13 has zero dtime.  Fix? no
# -> Inodes that were part of a corrupted orphan linked list found.  Fix? no
# -> Inode 14 was part of the orphaned inode list.  IGNORED.
# -> Block bitmap differences:  -(38912--55295)
# -> Fix? no
# -> Inode bitmap differences:  -(13--14)
# -> Fix? no
# -> crash2.img: ********** WARNING: Filesystem still has errors **********
# -> crash2.img: 14/65536 files (0.0% non-contiguous), 24654/65536 blocks
# -> exit=4
# -> -- e2fsck -fy
# -> Clearing orphaned inode 14 (uid=0, gid=0, mode=0100644, size=33554432)
# -> Clearing orphaned inode 13 (uid=0, gid=0, mode=0100644, size=33554432)
# -> crash2.img: ***** FILE SYSTEM WAS MODIFIED *****
# -> crash2.img: 12/65536 files (0.0% non-contiguous), 8270/65536 blocks
# -> exit=0
# -> == D: recover a deleted file that is still open
# -> lost ino=13
# -> restored ino=14 size=1048576
# -> ln: failed to create hard link '/mnt/x' => '/proc/<pid>/fd/5': No such file or directory
# -> == E: O_TMPFILE
# -> -- case 1: link an unnamed inode
# -> O_TMPFILE, after write     ino=13 nlink=0 size=5000
# -> linkat                     0
# -> after linkat               ino=13 nlink=1 size=5000
# -> stat named                 ino=13 size=5000
# -> -- case 2: O_EXCL forbids the link
# -> O_TMPFILE|O_EXCL           ino=15 nlink=0 size=0
# -> linkat                     -1 No such file or directory
# -> -- case 3: unnamed inode during a snapshot
# -> O_TMPFILE, held open       ino=15 nlink=0 size=0
# -> First orphan inode:       15
```

</details>

### 10.1. Inode trong bộ nhớ

Khi một đường dẫn được tra tới số inode, kernel tìm inode trong bộ nhớ theo cặp (superblock, số inode). Chỉ khi không có, nó mới đọc bản trên đĩa một lần ([inode.c dòng 1246-1261](https://github.com/torvalds/linux/blob/v6.8/fs/inode.c#L1246-L1261), [ext4 inode.c dòng 4689-4707](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L4689-L4707)). Mọi thay đổi sau đó, như cỡ file, timestamp hay số link, đi vào bản trong bộ nhớ trước. Bản trên đĩa được cập nhật sau, qua journal ([filesystem.md](../filesystem.md#8-journaling) mục 8). ext4 còn giữ riêng `i_disksize`, cỡ file đã ghi xuống đĩa, khác với `i_size` mà `stat` thấy ([ext4.h dòng 1065-1080](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4.h#L1065-L1080)).

Phần A của output ghi 8192 byte vào `/new.txt`, rồi chụp image ở ba thời điểm. Mỗi hàng là những gì debugfs đọc được ở chỗ của inode 12 trong bảng inode, cột `data` là 4 byte đầu của block dữ liệu 4139, cột `commits` là số transaction còn trong journal:

<div align="center">

| Snapshot | Bản trên đĩa | Vì sao |
|:---|:---|:---|
| 1, chưa sync | Chỗ của inode toàn 0, block dữ liệu toàn 0, journal rỗng | Mọi thứ còn trong bộ nhớ, block còn chưa được chọn ([filesystem.md](../filesystem.md#62-cấp-phát-trễ) mục 6.2) |
| 2, sau fsync | Block dữ liệu có `aaaa`, journal có 1 transaction, chỗ của inode vẫn toàn 0 | `fsync` ghi dữ liệu rồi commit journal ([fsync.c dòng 158-167](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/fsync.c#L158-L167)) |
| 3, sau sync | Inode có ở chỗ của nó, journal vẫn còn transaction | `sync` còn ghi mọi buffer của block device, gồm block bảng inode ([sync.c dòng 97-109](https://github.com/torvalds/linux/blob/v6.8/fs/sync.c#L97-L109)) |

</div>

Ở snapshot 1, kernel đã báo `size=8192 blocks=16`, trong khi trên đĩa chưa có gì. 16 đơn vị 512 byte là 2 block, chưa được cấp mà chỉ được giữ chỗ: `stat` cộng số block cấp trễ vào kết quả ([inode.c dòng 5588-5594](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L5588-L5594)). Snapshot 3 cho thấy hai block đó là 4139 và 4140, đúng 16 đơn vị. Sau sự cố, thay đổi đã commit vào journal, như ở snapshot 2 và 3, được replay ở lần mount sau ([filesystem.md](../filesystem.md#82-replay-sau-sự-cố) mục 8.2). Thay đổi chỉ có trong bộ nhớ, như ở snapshot 1, thì mất.

> **Đọc thẳng thiết bị của filesystem đang mount có thể thấy bản cũ.** debugfs hay bất kỳ công cụ nào đọc block device đều chỉ thấy bản trên đĩa, như ba snapshot trên. Inode có thể chưa có ở chỗ của nó, dù `stat` đã thấy file.

Khi tham chiếu cuối cùng được trả, kernel gọi `iput_final` ([inode.c dòng 1708-1739](https://github.com/torvalds/linux/blob/v6.8/fs/inode.c#L1708-L1739)). Inode còn tên thì được giữ trong cache, để lần tra sau khỏi đọc đĩa ([dòng 1713-1719](https://github.com/torvalds/linux/blob/v6.8/fs/inode.c#L1713-L1719)). Inode không còn tên thì bị loại khỏi bộ nhớ ([fs.h dòng 2944-2947](https://github.com/torvalds/linux/blob/v6.8/include/linux/fs.h#L2944-L2947)). Lúc đó `ext4_evict_inode` trả block, ghi `i_dtime`, và trả inode ([ext4 inode.c dòng 161-185](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L161-L185), [dòng 289-303](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/inode.c#L289-L303)).

### 10.2. Xoá file đang mở

Xoá tên cuối cùng của một file mà process vẫn còn mở nó thì file còn tồn tại, tới khi file descriptor cuối cùng đóng ([unlink(2), mục DESCRIPTION](https://manpages.ubuntu.com/manpages/jammy/en/man2/unlink.2.html)). Mapping của file cũng giữ file như vậy, kể cả khi fd đã đóng: block chỉ được trả sau `munmap()` ([mmap.md mục 2.4](../../memory/mmap/mmap.md#24-vòng-đời-của-mapping)). Phần B của output ghi 32 MiB vào `/big` qua fd 3, rồi `rm /big`. Sau đó nó làm lại y hệt với `/big2` qua fd 4, cho mục 10.3:

- **`du` giảm, `df` đứng yên.** Trước `rm`, `df` báo 32800 KiB đã dùng và `du` báo 32796 KiB. Sau `rm`, `du` còn 28 KiB, `df` vẫn 32800 KiB. `du` cộng cỡ của các file nó tìm được theo tên, mà `/big` không còn tên. `df` đọc bộ đếm block trống của filesystem, mà block của `/big` vẫn đang được dùng.
- **Hai số còn lại.** `df` không tính block metadata cố định như journal, bảng inode, bitmap và GDT: `ext4_statfs` trừ chúng khỏi tổng ([super.c dòng 6816-6821](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L6816-L6821)). Phần `df` tính, 32800 KiB, là 32768 KiB của `/big` cộng 32 KiB nền: thư mục gốc 1 block, `lost+found` 4 block, block gián tiếp hai tầng của resize inode 1 block, `/new.txt` 2 block, tổng 8 block. `du` không thấy block của resize inode, vì inode 7 không có tên. Vì vậy, khi không có file đã xoá mà còn mở, `du` kém `df` 4 KiB, như dòng trước `rm`.
- **`/proc` vẫn thấy file.** Link `/proc/<pid>/fd/3` trỏ tới `/mnt/big (deleted)`. Hậu tố ` (deleted)` do `d_path` thêm khi dentry đã bị xoá ([d_path.c dòng 285-291](https://github.com/torvalds/linux/blob/v6.8/fs/d_path.c#L285-L291)). `stat -L` qua link đó cho inode 13, 0 link, cỡ 33554432 = 32 × 1048576.
- **Đóng file thì chỗ được trả.** Sau `rm /big2`, `df` là 65568 KiB còn `du` vẫn 28 KiB: hai file đều mất tên mà vẫn giữ block. Sau khi đóng fd 3 và fd 4, `df` về 32 KiB, tức giảm 65568 − 32 = 65536 KiB, đúng hai file 32 MiB.

### 10.3. Danh sách orphan

Inode đã mất hết tên nhưng còn mở có một rủi ro: máy mất điện trước khi file được đóng. Lần mount sau, không entry nào trỏ tới inode, nhưng bitmap vẫn đánh dấu inode và các block của nó là đang dùng. ext4 tránh rò rỉ này bằng danh sách orphan. Ngay lúc `unlink` đưa số link về 0, `__ext4_unlink` đưa inode vào danh sách ([namei.c dòng 3273-3292](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L3273-L3292)). Không còn ai mở thì inode bị loại ngay sau đó, và rời danh sách trong `ext4_evict_inode`. Inode còn link cũng có thể nằm trong danh sách, khi ext4 đang cắt ngắn nó. Lúc mount, inode như vậy được cắt về `i_size` thay vì bị xoá, và kernel báo `N truncates cleaned up` ([orphan.c dòng 330-350](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/orphan.c#L330-L350), [dòng 496-498](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/orphan.c#L496-L498)).

Khi filesystem không có tính năng `orphan_file`, danh sách là một chuỗi qua các inode ([orphan.rst dòng 6-22](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/orphan.rst?plain=1#L6-L22)). e2fsprogs 1.46.5 không bật `orphan_file`, như dòng `Filesystem features` ở đầu output cho thấy. Đầu chuỗi nằm ở `s_last_orphan` trong superblock ([super.rst dòng 228-231](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/super.rst?plain=1#L228-L231)). Mỗi inode trong chuỗi dùng trường `i_dtime` để chứa số của inode kế tiếp, vì inode chưa bị xoá thì `i_dtime` chưa có việc gì ([inodes.rst dòng 501-505](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/inodes.rst?plain=1#L501-L505), [ext4.h dòng 1971](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ext4.h#L1971)). Inode mới được chèn vào đầu chuỗi ([orphan.c dòng 153-158](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/orphan.c#L153-L158)). Phần B chụp image khi có một rồi hai orphan:

- **Một orphan.** `First orphan inode: 13`, và inode 13 có 0 link, `i_dtime` 0, tức hết chuỗi. Nó vẫn giữ 65536 đơn vị 512 byte = 32 MiB, trong một extent 8192 block ở 38912 tới 47103.
- **Hai orphan.** Sau khi xoá `/big2` lúc vẫn mở trên fd 4, đầu chuỗi thành 14, và `i_dtime` của inode 14 là 13. Chuỗi là superblock → 14 → 13 → hết.
- **Đóng cả hai file.** Không còn dòng `First orphan inode`. Cả hai inode có 0 link, 0 block, không extent, và `i_dtime` thành 1796031522, bằng `now` mà script in ngay sau khi đóng file. Đó là thời điểm xoá thật, ghi bởi `ext4_evict_inode`. Trong 10 lần chạy, 2 lần `now` muộn hơn `i_dtime` 1 giây, vì script đọc `now` sau các lệnh đóng file.

Hình dưới vẽ chuỗi lúc có hai orphan:

<p align="center">
  <img src="images/orphan_list.svg" alt="Danh sách orphan qua i_dtime. Superblock có s_last_orphan bằng 14. Inode 14 (big2) có links 0 và i_dtime bằng 13, trỏ tới inode 13 (big) có links 0 và i_dtime bằng 0, nghĩa là hết danh sách. Inode xoá sau đứng đầu. Mỗi inode vẫn giữ 32 MiB block cho tới khi file đóng lần cuối">
</p>

### 10.4. Sự cố khi còn orphan

Phần C dùng snapshot có hai orphan như một ổ bị rút điện khi hai file vẫn đang mở, rồi xử lý nó theo ba cách:

- **Mount.** Lúc mount, `ext4_orphan_cleanup` đi theo chuỗi từ `s_last_orphan` và xoá từng inode ([orphan.c dòng 456-474](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/orphan.c#L456-L474)). Kernel báo `2 orphan inodes deleted` ([dòng 493-498](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/orphan.c#L493-L498)), và `df` về 32 KiB. Dòng `recovery complete` đi kèm, vì `s_last_orphan` khác 0 cũng được tính là cần recovery ([super.c dòng 5358-5360](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L5358-L5360), [dòng 5592-5593](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L5592-L5593)).
- **`e2fsck -fn`.** Với `-n`, e2fsck không được sửa gì, nên bỏ qua bước dọn orphan ([super.c dòng 1003](https://github.com/tytso/e2fsprogs/blob/v1.46.5/e2fsck/super.c#L1003)). Nó thấy hai inode 0 link mà vẫn giữ block, và báo chúng như lỗi. Inode 13 có 0 link, `i_dtime` 0 và `i_mode` khác 0, nên bị báo `zero dtime` ([pass1.c dòng 1461-1474](https://github.com/tytso/e2fsprogs/blob/v1.46.5/e2fsck/pass1.c#L1461-L1474)). Inode 14 có `i_dtime` 13, nhỏ hơn tổng số inode của filesystem là 65536. e2fsck vì vậy hiểu 13 là số của inode kế tiếp trong một chuỗi orphan, không phải một thời điểm ([dòng 1450-1454](https://github.com/tytso/e2fsprogs/blob/v1.46.5/e2fsck/pass1.c#L1450-L1454)). Câu `Inodes that were part of a corrupted orphan linked list found` là câu hỏi gộp (latch): e2fsck hỏi một lần cho mọi inode loại này. Câu trả lời `no` áp cho các inode sau, nên dòng của inode 14 in `IGNORED` ([problem.c dòng 2278](https://github.com/tytso/e2fsprogs/blob/v1.46.5/e2fsck/problem.c#L2278), [dòng 2535-2552](https://github.com/tytso/e2fsprogs/blob/v1.46.5/e2fsck/problem.c#L2535-L2552)). Block 38912 tới 55295 và inode 13, 14 lệch với bitmap. Dòng tóm tắt đếm 14 inode, tức 11 dành riêng cộng 12, 13, 14. e2fsck trả 4.
- **`e2fsck -fy`.** e2fsck đi theo chuỗi như kernel, theo thứ tự 14 rồi 13, và in `Clearing orphaned inode` cho mỗi inode ([super.c dòng 375-380](https://github.com/tytso/e2fsprogs/blob/v1.46.5/e2fsck/super.c#L375-L380), [problem.c dòng 266-269](https://github.com/tytso/e2fsprogs/blob/v1.46.5/e2fsck/problem.c#L266-L269)). Còn 12 inode và 8270 block, kém 16384 block so với bản `-n`: 24654 − 16384 = 8270. e2fsck trả 0, không phải 1. Nó chỉ đặt cờ "đã sửa lỗi", ứng với mã 1, khi trả lời yes cho một prompt như `Fix?` ([problem.c dòng 2566-2570](https://github.com/tytso/e2fsprogs/blob/v1.46.5/e2fsck/problem.c#L2566-L2570), [unix.c dòng 2035-2039](https://github.com/tytso/e2fsprogs/blob/v1.46.5/e2fsck/unix.c#L2035-L2039)). `Clearing orphaned inode` chỉ là thông báo, không phải prompt, nên dọn orphan được coi là recovery bình thường.

### 10.5. Inode không tên

Phần D cho thấy file đã mất tên mà còn mở thì vẫn đọc được qua `/proc`. `cp /proc/<pid>/fd/5 /mnt/restored` chép 1048576 byte, tức 1 MiB, sang một file mới. File mới là inode 14, không phải inode cũ: đó là bản chép, không phải khôi phục. Gắn lại một tên cho chính inode cũ thì không được: `ln -L` qua link trong `/proc` báo `No such file or directory`. `vfs_link` từ chối inode có 0 link, trừ khi inode mang cờ `I_LINKABLE` ([namei.c dòng 4600-4615](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L4600-L4615)).

`O_TMPFILE` dùng đúng cờ đó. `open` với `O_TMPFILE` trên một thư mục tạo inode không có tên ngay từ đầu, trên filesystem của thư mục đó ([open(2), mục O_TMPFILE](https://manpages.ubuntu.com/manpages/jammy/en/man2/open.2.html)). ext4 đưa nó vào danh sách orphan ([namei.c dòng 2905-2910](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/namei.c#L2905-L2910)). Kernel đặt `I_LINKABLE` cho nó, trừ khi có thêm `O_EXCL` ([namei.c dòng 3704-3709](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L3704-L3709)). Phần E chạy ba ca:

- **Ca 1.** Inode 13 sinh ra với 0 link, nhận 5000 byte, rồi `linkat` qua `/proc/self/fd` với `AT_SYMLINK_FOLLOW` trả 0. Inode giờ có 1 link và tên `/mnt/named`, cùng số 13 và cùng 5000 byte.
- **Ca 2.** Với `O_EXCL`, `linkat` thất bại với `No such file or directory`, đúng nhánh `ENOENT` ở trên.
- **Ca 3.** Snapshot chụp khi một inode `O_TMPFILE` còn mở cho thấy `First orphan inode: 15`. Máy sập lúc đó thì lần mount sau xoá inode này như mọi orphan khác.

Inode `O_TMPFILE` gắn được tên bằng `linkat` (ca 1), và nằm trong danh sách orphan khi chưa có tên (ca 3). Hai tính chất đó cho một cách tạo file an toàn: ghi đủ nội dung vào inode không tên, rồi mới gắn tên bằng `linkat`. Process khác không bao giờ thấy file viết dở, và sự cố giữa chừng không để lại file rác.

## 11. Hết inode

Số lượng inode của mỗi group do `mkfs` quyết định một lần, vì bảng inode được cấp sẵn đủ chỗ cho chừng đó inode (mục 3). `mkfs` tạo một inode cho mỗi `inode_ratio` byte của filesystem ([mke2fs(8), mục OPTIONS, -i](https://manpages.ubuntu.com/manpages/jammy/en/man8/mke2fs.8.html)). Tỉ lệ mặc định là 16384 byte ([mke2fs.conf.in dòng 1-7](https://github.com/tytso/e2fsprogs/blob/v1.46.5/misc/mke2fs.conf.in#L1-L7)). Filesystem dưới 512 MiB thuộc loại `small` ([mke2fs.c dòng 1366-1376](https://github.com/tytso/e2fsprogs/blob/v1.46.5/misc/mke2fs.c#L1366-L1376)), có tỉ lệ 4096 byte ([mke2fs.conf.in dòng 16-19](https://github.com/tytso/e2fsprogs/blob/v1.46.5/misc/mke2fs.conf.in#L16-L19), [mke2fs.conf(5), mục THE [fs_types] STANZA](https://manpages.ubuntu.com/manpages/jammy/en/man5/mke2fs.conf.5.html)). Bản upstream còn đặt block 1024 byte cho loại `small`, nhưng `/etc/mke2fs.conf` của Ubuntu 22.04 bỏ dòng đó, như phần 1 của output in ra ([filesystem.md](../filesystem.md#3-sector-và-block) mục 3). [mke2fs(8), mục OPTIONS, -I](https://manpages.ubuntu.com/manpages/jammy/en/man8/mke2fs.8.html) ghi rằng filesystem nhỏ dùng inode 128 byte, nhưng cả hai bản cấu hình đều không đặt `inode_size` cho `small`, nên inode vẫn là 256 byte của mục `defaults` ([mke2fs.conf.in dòng 6](https://github.com/tytso/e2fsprogs/blob/v1.46.5/misc/mke2fs.conf.in#L6)). Filesystem chỉ có thêm inode khi resize thêm group: mỗi group mới mang theo `s_inodes_per_group` inode ([resize.c dòng 1453-1456](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/resize.c#L1453-L1456)).

Script dưới đây in số lượng inode mà `mkfs` chọn cho ba cỡ image, làm đầy một filesystem chỉ có 64 inode, rồi resize nó:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows how mkfs.ext4 chooses the inode count, what happens when the inodes
# run out while blocks are still free, and how resize2fs grows the count.
# Mounting needs root, so run it in a privileged container:
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/full.sh
set -euo pipefail
export LC_ALL=C
img_dir=/work/img-full
mkdir -p "$img_dir"
dev=""

cleanup() {
    if [[ -n $dev ]]; then
        umount /mnt/full 2>/dev/null || true
        losetup -d "$dev"
    fi
    rm -rf "$img_dir"
}
trap cleanup EXIT

field() {   # field <image> <label>: value of that line in dumpe2fs -h
    dumpe2fs -h "$1" 2>/dev/null | awk -F':[ \t]*' -v k="$2" '$1 == k {print $2}'
}

echo "== part 1: inode count chosen by mkfs"
printf '%-4s %-10s %-8s %-7s %-11s %-12s %s\n' \
    size type blocks inodes bytes/inode inodes/group "inode size"
for size in 64M 1G 8G; do
    img=$img_dir/s$size.img
    truncate -s "$size" "$img"
    type=$(mkfs.ext4 -F -v "$img" 2>&1 | sed -n 's/^fs_types for mke2fs.conf resolution: //p' | tr -d "' ")
    inodes=$(field "$img" "Inode count")
    printf '%-4s %-10s %-8s %-7s %-11s %-12s %s\n' "$size" "$type" \
        "$(field "$img" "Block count")" "$inodes" \
        $(( $(stat -c %s "$img") / inodes )) \
        "$(field "$img" "Inodes per group")" "$(field "$img" "Inode size")"
done
echo "/etc/mke2fs.conf:"
awk '/^\[defaults\]/ { name = "defaults" }
     /^\t[a-z0-9]+ = \{/ { name = $1 }
     /blocksize|inode_size|inode_ratio/ && name ~ /^(defaults|small|big)$/ {
         $1 = $1; print "  " name ": " $0 }' /etc/mke2fs.conf

echo "== part 2: running out of inodes"
img=$img_dir/full.img
truncate -s 64M "$img"
mkfs.ext4 -q -F -N 100 "$img"
echo "mkfs -N 100: inode count $(field "$img" "Inode count")"
mkfs.ext4 -q -F -N 64 "$img"
echo "mkfs -N 64:  inode count $(field "$img" "Inode count")"
dev=$(losetup --find --show "$img")
[[ $dev =~ ^/dev/loop[0-9]+$ ]] || { echo "unexpected device $dev"; exit 1; }
mkdir -p /mnt/full
mount "$dev" /mnt/full
n=0
while err=$(touch "/mnt/full/f$((n + 1))" 2>&1); do
    n=$((n + 1))
done
echo "created $n files; $err" | sed 's|/mnt/full/||'
df --output=itotal,iused,iavail,ipcent,target /mnt/full
df -B4096 --output=size,used,avail,pcent,target /mnt/full
loop=${dev#/dev/}
echo "/sys/fs/ext4/<loop>/reserved_clusters: $(cat "/sys/fs/ext4/$loop/reserved_clusters")"
umount /mnt/full
losetup -d "$dev"
dev=""
echo "dumpe2fs: blocks that df leaves out of its total"
dumpe2fs "$img" 2>/dev/null > "$img_dir/dump.txt"
grep -E '^  (Primary superblock|Reserved GDT blocks|Block bitmap|Inode bitmap|Inode table) at' \
    "$img_dir/dump.txt" | sed 's/, csum .*//'
grep '^Total journal blocks:' "$img_dir/dump.txt"
grep '^Overhead clusters:' "$img_dir/dump.txt"

echo "== part 3: resize2fs (offline) from 64 MiB to 256 MiB"
counts() {
    local n ipg
    n=$(field "$img" "Inode count")
    ipg=$(field "$img" "Inodes per group")
    echo "$1: groups $(( n / ipg ))  inodes per group $ipg  inodes $n"
}
counts before
e2fsck -f -y "$img" >/dev/null 2>&1
resize2fs "$img" 256M >/dev/null 2>&1
counts after
echo "image file size: $(( $(stat -c %s "$img") / 1048576 )) MiB"
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/full.sh
# -> == part 1: inode count chosen by mkfs
# -> size type       blocks   inodes  bytes/inode inodes/group inode size
# -> 64M  ext4,small 16384    16384   4096        16384        256
# -> 1G   ext4       262144   65536   16384       8192         256
# -> 8G   ext4       2097152  524288  16384       8192         256
# -> /etc/mke2fs.conf:
# ->   defaults: blocksize = 4096
# ->   defaults: inode_size = 256
# ->   defaults: inode_ratio = 16384
# ->   small: inode_ratio = 4096
# ->   big: inode_ratio = 32768
# -> == part 2: running out of inodes
# -> mkfs -N 100: inode count 112
# -> mkfs -N 64:  inode count 64
# -> created 53 files; touch: cannot touch 'f54': No space left on device
# -> Inodes IUsed IFree IUse% Mounted on
# ->     64    64     0  100% /mnt/full
# -> 4K-blocks  Used Avail Use% Mounted on
# ->     15345     6 14193   1% /mnt/full
# -> /sys/fs/ext4/<loop>/reserved_clusters: 327
# -> dumpe2fs: blocks that df leaves out of its total
# ->   Primary superblock at 0, Group descriptors at 1-1
# ->   Reserved GDT blocks at 2-8
# ->   Block bitmap at 9 (+9)
# ->   Inode bitmap at 25 (+25)
# ->   Inode table at 41-44 (+41)
# -> Total journal blocks:     1024
# -> Overhead clusters:        1039
# -> == part 3: resize2fs (offline) from 64 MiB to 256 MiB
# -> before: groups 1  inodes per group 64  inodes 64
# -> after: groups 2  inodes per group 64  inodes 128
# -> image file size: 256 MiB
```

</details>

Phần 1: số lượng inode bằng cỡ image chia cho tỉ lệ. Image 64 MiB thuộc loại `small` theo `/etc/mke2fs.conf`, nên 67108864 / 4096 = 16384 inode. Image 1 GiB và 8 GiB dùng tỉ lệ 16384: 1073741824 / 16384 = 65536 và 8589934592 / 16384 = 524288. Mỗi group 32768 block, nên image 8 GiB có 64 group, mỗi group 524288 / 64 = 8192 inode.

Phần 2:

- **`-N` bị làm tròn lên cho kín block.** `-N 100` cho 112 inode. 100 inode × 256 byte = 25600 byte, cần 7 block bảng inode. 7 block chứa 7 × 4096 / 256 = 112 inode, và `mkfs` dùng hết chỗ đó ([initialize.c dòng 349-363](https://github.com/tytso/e2fsprogs/blob/v1.46.5/lib/ext2fs/initialize.c#L349-L363)). `-N 64` thì vừa khít 4 block, không phải làm tròn.
- **Hết inode sau 53 file.** 64 inode trừ 11 inode dành riêng còn 53. File thứ 54 nhận `No space left on device`, cùng lỗi `ENOSPC` như khi hết block ([ialloc.c dòng 1115-1120](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/ialloc.c#L1115-L1120)). `df -i` báo 64 inode dùng hết, 100%.
- **Block vẫn còn nhiều.** `df -B4096` báo 15345 block, 6 đã dùng, 14193 còn dùng được. 15345 là 16384 block trừ 1039 block cấu trúc cố định mà `df` không tính ([super.c dòng 6816-6821](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L6816-L6821)). Các dòng `dumpe2fs` cuối phần 2 tách 1039 thành 1 superblock, 1 block GDT, 7 block GDT dự phòng, 1 block bitmap, 1 inode bitmap, 4 block bảng inode và 1024 block journal. Tổng đó khớp dòng `Overhead clusters: 1039` ([super.c dòng 4142-4145](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L4142-L4145), [dòng 4236-4237](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L4236-L4237)). 6 block đã dùng là thư mục gốc, 4 block `lost+found` và block gián tiếp hai tầng của resize inode. 14193 = 15345 − 6 − 819 − 327. 819 block, tức 5% của 16384, dành cho root ([mke2fs(8), mục OPTIONS, -m](https://manpages.ubuntu.com/manpages/jammy/en/man8/mke2fs.8.html)). 327 block kernel giữ lại cho chính nó, như dòng `reserved_clusters` in ra: kernel giữ min(2% số block, 4096) block, và 16384 / 50 = 327 khi chia nguyên ([super.c dòng 4269-4280](https://github.com/torvalds/linux/blob/v6.8/fs/ext4/super.c#L4269-L4280)).

Phần 3: `resize2fs` nâng image từ 64 MiB lên 256 MiB khi chưa mount. Số group tăng từ 1 lên 2, số lượng inode mỗi group giữ 64, nên tổng số inode tăng từ 64 lên 128. mke2fs(8) ghi rõ hai điều: tỉ lệ byte mỗi inode không đổi được sau khi tạo filesystem, và resize đổi số inode để giữ tỉ lệ đó ([mke2fs(8), mục OPTIONS, -i](https://manpages.ubuntu.com/manpages/jammy/en/man8/mke2fs.8.html)). Muốn nhiều inode hơn trên cùng một cỡ thì phải `mkfs` lại với `-i` hay `-N` khác.

> **Hết inode trả cùng lỗi với hết chỗ.** `touch` nhận `No space left on device` trong khi `df` còn 14193 block dùng được. Lỗi `ENOSPC` mà `df` vẫn còn chỗ thì xem `df -i`.

Inode hết trước block khi cỡ trung bình của file nhỏ hơn tỉ lệ byte mỗi inode. Ví dụ với tỉ lệ 16384, filesystem chứa toàn file 4 KiB hết inode khi mới dùng một phần tư số block: mỗi file tốn một inode ứng với 16384 byte, nhưng chỉ một block 4096 byte. `df -i` cho biết ngay tình trạng này ([df(1), mục OPTIONS](https://manpages.ubuntu.com/manpages/jammy/en/man1/df.1.html)).

## 12. Inode trên filesystem khác

Kernel Linux làm việc với mọi filesystem qua cùng một `struct inode` trong bộ nhớ, và `stat` luôn trả một `st_ino`. Filesystem không có inode trên đĩa, như FAT, phải tự tạo ra số đó. Lớp chung này là VFS, chủ đề của note `filesystem/virtualfs/`. Script dưới đây tạo ba file `a`, `b`, `c` trên tám filesystem, rồi so số inode, hard link và độ ổn định của số qua hai lần mount:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# What st_ino means on filesystems that have no ext4 inode table.
# For ext4, tmpfs, vfat, exfat, NTFS (kernel ntfs3 and FUSE ntfs-3g), squashfs
# and overlay (squashfs lower + ext4 upper) it prints the root st_ino, the
# st_ino of three new files a b c, the result of "ln a h", and whether a keeps
# its st_ino after umount + mount. Details per numbering scheme follow.
# Run from the directory that holds this script (needs loop devices, FUSE):
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/others.sh
set -euo pipefail
export LC_ALL=C
apt-get -qq update
DEBIAN_FRONTEND=noninteractive apt-get -qq install -y --no-install-recommends \
  dosfstools exfatprogs ntfs-3g squashfs-tools >/dev/null 2>&1

img=/work/img                     # image files, next to the script
mnt=/mnt/t                        # mount points, inside the container only
mkdir -p $img $mnt
declare -A dev                    # name -> its loop device
loops=()

cleanup() {
  local m
  for m in $(awk -v p="$mnt/" 'index($2, p) == 1 {print $2}' /proc/mounts | tac); do
    umount "$m"
  done
  for m in "${loops[@]}"; do losetup -d "$m"; done
}
trap cleanup EXIT

attach() {                        # attach <name> <image>: sets dev[name]
  local d
  d=$(losetup --find --show "$2")
  [[ $d =~ ^/dev/loop[0-9]+$ ]] || { echo "unexpected loop name"; exit 1; }
  loops+=("$d")
  dev[$1]=$d
}

ino() { stat -c %i "$1"; }

do_mount() {                      # mount fs $1 at $mnt/$1
  local d=$mnt/$1
  mkdir -p "$d"
  case $1 in
    tmpfs)    mount -t tmpfs none "$d" ;;
    ntfs-3g)  ntfs-3g "${dev[ntfs-3g]}" "$d" ;;
    squashfs) mount -t squashfs -o ro "${dev[squashfs]}" "$d" ;;
    overlay)  mount -t overlay overlay \
                -o lowerdir=$mnt/lower,upperdir=$mnt/up/u0,workdir=$mnt/up/w0 "$d" ;;
    *)        mount -t "$1" "${dev[$1]}" "$d" ;;
  esac
}

make_squashfs() {                 # make_squashfs <image> <file>...: files created in that order
  local src=/tmp/src-$1 f
  mkdir -p $src
  for f in "${@:2}"; do mkdir -p "$(dirname "$src/$f")"; echo "$f" > "$src/$f"; done
  mksquashfs $src $img/$1 -quiet -noappend >/dev/null
}

prepare() {                       # build every image and the overlay layers
  local f
  truncate -s 16M $img/iF-ext4.img $img/iF-exfat.img $img/iF-ntfs3.img $img/iF-ntfs-3g.img $img/iF-up.img
  truncate -s 64M $img/iF-vfat.img
  mkfs.ext4 -q -F $img/iF-ext4.img
  mkfs.ext4 -q -F $img/iF-up.img
  mkfs.fat -F 32 $img/iF-vfat.img >/dev/null
  mkfs.exfat $img/iF-exfat.img >/dev/null
  mkntfs -q -F -Q $img/iF-ntfs3.img >/dev/null 2>&1
  mkntfs -q -F -Q $img/iF-ntfs-3g.img >/dev/null 2>&1
  make_squashfs iF-squashfs.img a b c
  make_squashfs iF-rev.img c b a d/e
  make_squashfs iF-lower.img l
  for f in ext4 vfat exfat ntfs3 ntfs-3g squashfs rev lower up; do attach $f $img/iF-$f.img; done
  mkdir -p $mnt/lower $mnt/up
  mount -t squashfs -o ro "${dev[lower]}" $mnt/lower
  mount -t ext4 "${dev[up]}" $mnt/up
  mkdir -p $mnt/up/u0 $mnt/up/w0
}

row() {                           # one table row for fs $1
  local fs=$1 d=$mnt/$1 a b c out link again
  do_mount "$fs"
  [ "$fs" = squashfs ] || { touch "$d/a"; touch "$d/b"; touch "$d/c"; }
  a=$(ino "$d/a"); b=$(ino "$d/b"); c=$(ino "$d/c")
  if out=$(ln "$d/a" "$d/h" 2>&1); then
    link="st_nlink $(stat -c %h "$d/a")"
  else
    link=${out##*: }
  fi
  printf '%-9s %-5s %-6s %-6s %-6s %-24s ' "$fs" "$(ino "$d")" "$a" "$b" "$c" "$link"
  umount "$d"
  do_mount "$fs"
  if [ ! -e "$d/a" ]; then
    again="a is gone"
  elif [ "$(ino "$d/a")" = "$a" ]; then
    again=same
  else
    again="different ($(ino "$d/a"))"
  fi
  echo "$again"
  umount "$d"
}

ntfs_detail() {                   # st_ino via the driver vs ntfsinfo on the unmounted volume
  local fs=$1 d=$mnt/$1 st info rec seq
  do_mount "$fs"
  st=$(ino "$d/a")
  umount "$d"
  info=$(ntfsinfo -F /a "${dev[$fs]}")
  rec=$(awk '/^Dumping Inode/ {print $3; exit}' <<< "$info")
  seq=$(awk -F'\t' '/^MFT Record Seq. Numb./ {split($2, w, " "); print w[1]}' <<< "$info")
  printf '%-8s st_ino(a)=%-3s ntfsinfo: record %s, sequence %s -> file reference 0x%016x\n' \
    "$fs" "$st" "$rec" "$seq" $(( (seq << 48) | rec ))
}

fat_detail() {                    # file a: two stats per mount, five mounts
  local fs=$1 d=$mnt/$1 i s1 s2 list="" changed=0 prev="" root
  for i in 1 2 3 4 5; do
    do_mount "$fs"
    root=$(ino "$d")
    s1=$(ino "$d/a")
    s2=$(ino "$d/a")
    if [ -n "$prev" ] && [ "$prev" != "$s1" ]; then changed=$((changed + 1)); fi
    prev=$s1
    list="$list $s1/$s2"
    umount "$d"
  done
  printf '%-6s root=%s  a per mount (stat1/stat2):%s  changed between mounts: %d/4\n' \
    "$fs" "$root" "$list" "$changed"
}

tmpfs_detail() {                  # numbers on fresh mounts, inode32 vs inode64
  local d=$mnt/tmpfs opt
  mkdir -p $d
  for opt in "" inode32; do
    mount -t tmpfs ${opt:+-o $opt} none $d
    touch $d/a $d/b $d/c
    rm $d/b
    touch $d/d
    printf 'mount -o %-8s root=%s a=%s c=%s d(after rm b)=%s  options: %s\n' "${opt:-(none)}" \
      "$(ino $d)" "$(ino $d/a)" "$(ino $d/c)" "$(ino $d/d)" \
      "$(awk -v p=$d '$2 == p {print $4}' /proc/mounts)"
    umount $d
  done
}

mount_dev() { awk -v p="$1" '$5 == p {print $3}' /proc/self/mountinfo; }

show_dev() {                      # print major:minor, hiding the loop number (major 7)
  if [[ $1 == 7:* ]]; then echo "7:<loop>"; else echo "$1"; fi
}

which_dev() {                     # st_dev of $1 as major:minor, and whose it is
  local n mm
  n=$(stat -c %d "$1")
  mm="$(( (n >> 8) & 0xfff )):$(( (n & 0xff) | ((n >> 12) & 0xfff00) ))"
  case $mm in
    "$(mount_dev $mnt/overlay)") echo "$mm (= overlay)" ;;
    "$(mount_dev $mnt/lower)")   echo "$(show_dev $mm) (= lower)" ;;
    "$(mount_dev $mnt/up)")      echo "$(show_dev $mm) (= upper)" ;;
    *)                           echo "$mm (none of them)" ;;
  esac
}

overlay_detail() {                # lower-only file l before and after copy-up
  local d=$mnt/overlay opt n=0 mark
  echo "xino_auto=$(cat /sys/module/overlay/parameters/xino_auto)"
  echo "l in lower squashfs: st_ino=$(ino $mnt/lower/l)"
  for opt in "" ",xino=on"; do
    n=$((n + 1))
    mkdir -p $mnt/up/u$n $mnt/up/w$n
    mark=iF-$(cat /proc/sys/kernel/random/uuid)   # unique marker in the kernel log
    echo "$mark" > /dev/kmsg
    mount -t overlay overlay -o lowerdir=$mnt/lower,upperdir=$mnt/up/u$n,workdir=$mnt/up/w$n$opt $d
    if [ -n "$opt" ]; then echo "-- mount with xino=on"; else echo "-- mount without a xino option"; fi
    dmesg --notime | sed -n "/$mark/,\$p" | grep '^overlayfs:' || true
    echo "options: $(awk -v p=$d '$2 == p {print $4}' /proc/mounts)"
    echo "devices: overlay=$(mount_dev $d) lower=$(show_dev "$(mount_dev $mnt/lower)")" \
      "upper=$(show_dev "$(mount_dev $mnt/up)")"
    touch $d/u
    printf '%-17s st_ino=%-20s st_dev=%s  (upper dir: st_ino=%s)\n' "root dir" \
      "$(ino $d)" "$(which_dev $d)" "$(ino $mnt/up/u$n)"
    printf '%-17s st_ino=%-20s st_dev=%s\n' "u (upper only)" "$(ino $d/u)" "$(which_dev $d/u)"
    printf '%-17s st_ino=%-20s st_dev=%s\n' "l before copy-up" "$(ino $d/l)" "$(which_dev $d/l)"
    echo -n x >> $d/l
    printf '%-17s st_ino=%-20s st_dev=%s  (upper copy: st_ino=%s)\n' "l after copy-up" \
      "$(ino $d/l)" "$(which_dev $d/l)" "$(ino $mnt/up/u$n/l)"
    umount $d
  done
}

squashfs_detail() {               # numbers stored by mksquashfs
  local d=$mnt/rev
  mkdir -p $d
  mount -t squashfs -o ro "${dev[rev]}" $d
  echo "built from files created in order c b a d/e:" \
    "$(cd $d && stat -c '%n=%i' a b c d d/e . | paste -sd ' ')"
  echo "unsquashfs -stat: $(unsquashfs -stat $img/iF-rev.img | grep '^Number of inodes')"
  umount $d
}

prepare
printf '%-9s %-5s %-6s %-6s %-6s %-24s %s\n' fs root a b c "ln a h" "a after remount"
for fs in ext4 tmpfs vfat exfat ntfs3 ntfs-3g squashfs overlay; do row $fs; done
echo "== ntfs"
ntfs_detail ntfs3
ntfs_detail ntfs-3g
echo "== vfat, exfat"
fat_detail vfat
fat_detail exfat
echo "== tmpfs"
tmpfs_detail
echo "== overlay"
overlay_detail
echo "== squashfs"
squashfs_detail
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/others.sh
# -> fs        root  a      b      c      ln a h                   a after remount
# -> ext4      2     12     13     14     st_nlink 2               same
# -> tmpfs     1     2      3      4      st_nlink 2               a is gone
# -> vfat      1     495    496    497    Operation not permitted  different (498)
# -> exfat     1     499    500    501    Operation not permitted  different (502)
# -> ntfs3     5     27     28     29     st_nlink 2               same
# -> ntfs-3g   5     64     65     66     st_nlink 2               same
# -> squashfs  4     1      2      3      Read-only file system    same
# -> overlay   2     15     16     17     st_nlink 2               same
# -> == ntfs
# -> ntfs3    st_ino(a)=27  ntfsinfo: record 27, sequence 1 -> file reference 0x000100000000001b
# -> ntfs-3g  st_ino(a)=64  ntfsinfo: record 64, sequence 1 -> file reference 0x0001000000000040
# -> == vfat, exfat
# -> vfat   root=1  a per mount (stat1/stat2): 503/503 504/504 505/505 506/506 507/507  changed between mounts: 4/4
# -> exfat  root=1  a per mount (stat1/stat2): 508/508 509/509 510/510 511/511 512/512  changed between mounts: 4/4
# -> == tmpfs
# -> mount -o (none)   root=1 a=2 c=4 d(after rm b)=5  options: rw,relatime,inode64
# -> mount -o inode32  root=1 a=2 c=4 d(after rm b)=5  options: rw,relatime,inode32
# -> == overlay
# -> xino_auto=Y
# -> l in lower squashfs: st_ino=1
# -> -- mount without a xino option
# -> overlayfs: null uuid detected in lower fs '/', falling back to xino=off,index=off,nfs_export=off.
# -> options: rw,relatime,lowerdir=/mnt/t/lower,upperdir=/mnt/t/up/u1,workdir=/mnt/t/up/w1,uuid=on,xino=off,nouserxattr
# -> devices: overlay=0:141 lower=7:<loop> upper=7:<loop>
# -> root dir          st_ino=2                    st_dev=0:141 (= overlay)  (upper dir: st_ino=18)
# -> u (upper only)    st_ino=21                   st_dev=0:148 (none of them)
# -> l before copy-up  st_ino=1                    st_dev=0:151 (none of them)
# -> l after copy-up   st_ino=1                    st_dev=0:151 (none of them)  (upper copy: st_ino=22)
# -> -- mount with xino=on
# -> overlayfs: "xino" feature enabled using 2 upper inode bits.
# -> options: rw,relatime,lowerdir=/mnt/t/lower,upperdir=/mnt/t/up/u2,workdir=/mnt/t/up/w2,uuid=on,xino=on,nouserxattr
# -> devices: overlay=0:141 lower=7:<loop> upper=7:<loop>
# -> root dir          st_ino=23                   st_dev=0:141 (= overlay)  (upper dir: st_ino=23)
# -> u (upper only)    st_ino=26                   st_dev=0:141 (= overlay)
# -> l before copy-up  st_ino=9223372036854775809  st_dev=0:141 (= overlay)
# -> l after copy-up   st_ino=9223372036854775809  st_dev=0:141 (= overlay)  (upper copy: st_ino=27)
# -> == squashfs
# -> built from files created in order c b a d/e: a=1 b=2 c=3 d=4 d/e=5 .=6
# -> unsquashfs -stat: Number of inodes 6
```

</details>

Bảng đầu của output chia các filesystem thành ba nhóm theo nguồn gốc của `st_ino`:

<div align="center">

| Nhóm | Filesystem | `st_ino` lấy từ | `st_ino` qua lần mount sau | Hard link |
|:---|:---|:---|:---|:---|
| Số lưu trên đĩa | ext4 | Vị trí trong bảng inode | Giữ nguyên | Có |
| Số lưu trên đĩa | NTFS (ntfs3, ntfs-3g) | Số record trong MFT | Giữ nguyên | Có |
| Số lưu trên đĩa | squashfs | Số `mksquashfs` ghi vào image | Giữ nguyên | Chỉ đọc |
| Bộ đếm trong bộ nhớ | tmpfs | Bộ đếm riêng của mỗi mount | File mất khi umount | Có |
| Bộ đếm trong bộ nhớ | vfat, exfat | Bộ đếm chung của cả kernel | Đổi | Không, `EPERM` |
| Ánh xạ | overlay | Số của lớp chứa file | Giữ nguyên trong lab, tài liệu không hứa khi tắt `xino` | Có |

</div>

Từng filesystem:

- **NTFS.** Mỗi file là một record trong MFT, và `st_ino` là số record đó ([ntfs3 inode.c dòng 512-526](https://github.com/torvalds/linux/blob/v6.8/fs/ntfs3/inode.c#L512-L526)). Thư mục gốc là record 5 ([ntfs.h dòng 94](https://github.com/torvalds/linux/blob/v6.8/fs/ntfs3/ntfs.h#L94)). Chi tiết của MFT có ở [ntfs.md](../ntfs.md#4-mft-master-file-table). NTFS gọi định danh đầy đủ của file là file reference: 48 bit số record cộng 16 bit số sequence ([ntfs.h dòng 178-182](https://github.com/torvalds/linux/blob/v6.8/fs/ntfs3/ntfs.h#L178-L182)). Phần `== ntfs` của output ghép chúng: record 27 với sequence 1 thành `0x000100000000001b`. `st_ino` chỉ mang phần record.
- **Hai driver NTFS chọn record khác nhau.** Trên cùng một volume vừa format, file đầu tiên là record 27 với ntfs3 và record 64 với ntfs-3g. ntfs3 tìm record trống từ record 24 ([fsntfs.c dòng 701](https://github.com/torvalds/linux/blob/v6.8/fs/ntfs3/fsntfs.c#L701), [ntfs.h dòng 103](https://github.com/torvalds/linux/blob/v6.8/fs/ntfs3/ntfs.h#L103)), và `mkntfs` tạo 27 record hệ thống, tức record 0 tới 26 ([mkntfs.c dòng 4401](https://github.com/tuxera/ntfs-3g/blob/2021.8.22/ntfsprogs/mkntfs.c#L4401)), nên record trống đầu tiên từ 24 trở đi là 27. ntfs-3g không cấp record nào dưới 64 ([mft.c dòng 574-575](https://github.com/tuxera/ntfs-3g/blob/2021.8.22/libntfs-3g/mft.c#L574-L575)).
- **squashfs.** Mỗi inode trong image mang số của nó ([squashfs_fs.h dòng 269-276](https://github.com/torvalds/linux/blob/v6.8/fs/squashfs/squashfs_fs.h#L269-L276)), và kernel dùng thẳng số đó ([squashfs inode.c dòng 61](https://github.com/torvalds/linux/blob/v6.8/fs/squashfs/inode.c#L61)). `mksquashfs` đánh số theo thứ tự tên đã sắp xếp, không theo thứ tự tạo, và đánh số thư mục gốc sau cùng. Phần `== squashfs` cho thấy điều đó: file tạo theo thứ tự `c b a` vẫn nhận `a=1 b=2 c=3`, gốc nhận 6. Image chỉ đọc, nên `ln` báo `Read-only file system`.
- **tmpfs.** Không có đĩa, inode chỉ có trong bộ nhớ. Mỗi mount có bộ đếm riêng, bắt đầu từ 1 cho thư mục gốc. Mỗi inode mới lấy số kế tiếp, không dùng lại số của inode đã xoá; chỉ với `inode32`, bộ đếm quay về 1 khi vượt 32 bit ([shmem.c dòng 344-360](https://github.com/torvalds/linux/blob/v6.8/mm/shmem.c#L344-L360)). Phần `== tmpfs` xoá `b` rồi tạo `d`, và `d` nhận 5, không nhận 3. Option `inode64` cho số 64 bit, `inode32` cho số 32 bit, và trên kernel 64 bit thì cấu hình build của kernel chọn mặc định ([tmpfs.rst dòng 224-237](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/tmpfs.rst?plain=1#L224-L237)). Kernel trên máy đo chọn `inode64`: mount không ghi option nào vẫn in `options: rw,relatime,inode64`.
- **vfat và exfat.** FAT không có inode: mọi thông tin của file nằm trong entry thư mục, và vì vậy FAT không có hard link ([inodes.rst dòng 13-16](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/ext4/inodes.rst?plain=1#L13-L16)). Thư mục gốc là inode 1 ([msdos_fs.h dòng 27](https://github.com/torvalds/linux/blob/v6.8/include/uapi/linux/msdos_fs.h#L27)). File khác nhận số từ `iunique` lúc kernel tạo inode trong bộ nhớ, rồi được tìm lại theo vị trí entry thư mục trong lúc còn mount ([fat inode.c dòng 593-610](https://github.com/torvalds/linux/blob/v6.8/fs/fat/inode.c#L593-L610)). `iunique` dùng một bộ đếm chung cho cả kernel ([inode.c dòng 1339-1375](https://github.com/torvalds/linux/blob/v6.8/fs/inode.c#L1339-L1375)). Vì vậy số của vfat và exfat nối tiếp nhau trong bảng: 495 tới 497, rồi 499 tới 501. Mỗi lần mount lại, cùng một file nhận số mới: phần `== vfat, exfat` mount 5 lần, và số đổi ở cả 4 lần mount lại. Trong một lần mount, hai lần `stat` cho cùng số. exfat làm giống hệt ([exfat inode.c dòng 705](https://github.com/torvalds/linux/blob/v6.8/fs/exfat/inode.c#L705)). Không filesystem nào trong hai cái có thao tác `link`, nên `vfs_link` trả `EPERM` ([namei.c dòng 4590-4591](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L4590-L4591)).
- **overlay.** Root của live system dựng bằng overlay: lớp dưới là squashfs chỉ đọc, lớp trên là một thư mục trên ext4 ([boot.md](../../os/boot/boot.md#83-giữ-thay-đổi-trên-hệ-điều-hành-chỉ-đọc) mục 8.3). File của overlay nằm thật ở một lớp, và overlay báo `st_ino` của file ở lớp đó ([overlayfs.rst dòng 25-52](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/overlayfs.rst?plain=1#L25-L52)). Hai file ở hai lớp có thể trùng số, nên overlay phải tách chúng bằng `st_dev` hay bằng các bit cao của `st_ino`.

Phần `== overlay` của output chạy cả hai cách tách:

- **Không có xino.** Lớp dưới là squashfs, và squashfs có UUID rỗng. Kernel vì vậy tắt `xino` và báo đúng điều đó lúc mount ([overlayfs super.c dòng 948-962](https://github.com/torvalds/linux/blob/v6.8/fs/overlayfs/super.c#L948-L962)). Mỗi lớp nhận một `st_dev` giả riêng: file `u` chỉ có ở lớp trên mang `0:148`, file `l` của lớp dưới mang `0:151`. Không cái nào bằng `st_dev` của overlay hay của filesystem thật. Thư mục thì mang `st_dev` của overlay, `0:141`. Các số `0:...` này là anonymous device kernel cấp lúc mount, và đổi giữa các lần chạy.
- **Copy-up không đổi số.** Ghi vào `l` buộc overlay chép nó lên lớp trên, thành inode 22 của ext4. `stat` vẫn báo `st_ino=1` và `st_dev=0:151` như trước. Overlay nhớ file gốc ở lớp dưới, và với file không phải thư mục thì báo số của file gốc, để số không đổi qua copy-up ([overlayfs inode.c dòng 182-224](https://github.com/torvalds/linux/blob/v6.8/fs/overlayfs/inode.c#L182-L224)). Tài liệu chỉ hứa ít hơn: khi các lớp nằm trên filesystem khác nhau và tắt `xino`, `st_ino` không bền qua các lần mount ([overlayfs.rst dòng 57-77](https://github.com/torvalds/linux/blob/v6.8/Documentation/filesystems/overlayfs.rst?plain=1#L57-L77)).
- **Có xino.** Với `xino=on`, mọi file mang `st_dev` của overlay, và số của lớp được ghép vào bit cao của `st_ino`. File `l` của lớp dưới mang 9223372036854775809, tức bit 63 bật cộng số 1 của squashfs.

## 13. Ứng dụng trong MDD

### 13.1. Hard link giữa các bản hệ điều hành

**Bài toán.** USB của MDD giữ ba bản hệ điều hành trên partition p3: `factory` để khôi phục, `current` để boot, `previous` để quay lại ([boot.md](../../os/boot/boot.md#84-nâng-cấp-và-giữ-bản-cũ) mục 8.4). Mỗi bản gồm `vmlinuz`, `initrd` và `filesystem.squashfs`, cộng `initrd-small` khi máy không phải arm64 và file dtb trên máy có dtb. Chép cùng một bản vào ba thư mục thì tốn chỗ gấp ba. Lúc nâng cấp, bản đang chạy phải được đổi tên thành `previous` mà hệ thống vẫn chạy tiếp từ nó.

**Cách làm.** Cả ba việc đều dựa trên hard link và trên việc đổi tên không chạm tới inode:

- **Build.** `make_disk.sh` chép kernel, initrd và squashfs vào `factory` một lần, rồi tạo hard link vào `current` và `previous` ([`make_disk.sh` dòng 297-302](code/mdd/scripts/make_disk.sh#L297-L302), [dòng 326-329](code/mdd/scripts/make_disk.sh#L326-L329)). Khi máy không phải arm64, `initrd-small` được chép và link theo cùng cách ([dòng 304-309](code/mdd/scripts/make_disk.sh#L304-L309)). Mỗi file là một inode với 3 link.
- **Chuẩn bị nâng cấp.** Bản mới được giải nén vào `/os/stage`. `stage-upgrade-next.sh` xoá `/os/exec` cũ, rồi tạo `/os/exec` bằng hard link tới squashfs, kernel, initrd và file dtb nếu có, của `/os/current` ([dòng 69-80](code/mdd/opd/scripts/opd-scripts/stage-upgrade-next.sh#L69-L80)). Máy nạp lại kernel bằng `kload.sh --media=exec` ([`trigger-upgrade.sh` dòng 34-35](code/mdd/opd/scripts/opd-scripts/trigger-upgrade.sh#L34-L35)), và `kload.sh` đổi option đó thành tham số boot `live-media-path=exec` ([`kload.sh` dòng 41-43](code/mdd/opd/scripts/opd-scripts/kload.sh#L41-L43)). Từ đó hệ thống đọc squashfs qua tên `exec`, không qua tên `current`.
- **Xoay vòng.** `init-apply-pkg.sh` chạy `rm -r /os/previous`, `mv /os/${media} /os/previous`, `mv /os/stage /os/${media}` ([dòng 20-23](code/mdd/opd/scripts/opd-scripts/init-apply-pkg.sh#L20-L23)). Ở bước này `${media}` là `current`, như [comment ở dòng 59](code/mdd/opd/scripts/opd-scripts/init-apply-pkg.sh#L59) ghi. `mv` chỉ sửa entry thư mục, nên inode và số link của các file không đổi. Trong lúc xoay vòng, squashfs đang chạy vẫn còn tên `exec`, vì ba lệnh trên không chạm tới `/os/exec`.
- **Khôi phục xuất xưởng.** `init-factory-reset.sh` xoá file trong `current` và `previous`, rồi tạo lại hard link từ `factory` ([dòng 22-34](code/mdd/opd/scripts/opd-scripts/init-factory-reset.sh#L22-L34)).

Script dưới đây chạy lại đúng các lệnh đó trên một image ext4 512 MiB đóng vai p3. Mỗi bản là ba file thay thế 8 MiB, 16 MiB và 96 MiB, tổng 120 MiB, nội dung khác nhau giữa các bản. Sau mỗi bước, script in inode và số link của `filesystem.squashfs` trong từng thư mục, cùng số MiB đã dùng:

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Shows how the OS slots of MetaDefender Drive on its ext4 persistence
# partition share inodes through hard links. A 512 MiB ext4 image stands in
# for the partition and is mounted at /os. Steps: build (cp into factory,
# ln into current and previous), two upgrades (/os/stage written, /os/exec
# linked to current, then rm -r previous; mv current previous; mv stage
# current) and a factory reset. After each step it prints, for each slot,
# the inode number and link count of filesystem.squashfs and the version
# stored in it, then the space df reports as used.
# Run as root in a throwaway container (it uses a loop device):
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/slots.sh
set -eu
export LC_ALL=C

img=/work/slots.img
dev=
cleanup() {
    if mountpoint -q /os; then umount /os; fi
    if [ -n "$dev" ]; then losetup -d "$dev"; fi
    rm -f "$img"
}
trap cleanup EXIT

# Write the three files of one OS version, filled with its label (v1, v2...).
write_version() {  # write_version <dir> <label>
    mkdir -p "$1"
    yes "$2" | head -c 8M > "$1/vmlinuz"
    yes "$2" | head -c 16M > "$1/initrd"
    yes "$2" | head -c 96M > "$1/filesystem.squashfs"
}

# For each slot that has filesystem.squashfs: inode, link count, version.
show() {  # show <heading>
    echo "== $1"
    local s f
    for s in factory current previous stage exec; do
        f=/os/$s/filesystem.squashfs
        if [ -e "$f" ]; then
            printf '%-9s %6s %5s %4s\n' "$s" $(stat -c '%i %h' "$f") "$(head -c 2 "$f")"
        fi
    done
    sync
    df -k /os | awk 'NR == 2 { printf "used %d KiB = %.1f MiB\n", $3, $3 / 1024 }'
}

# stage-upgrade-next.sh L69-L80: rebuild /os/exec from hard links to current.
link_exec() {
    rm -rf /os/exec
    mkdir -p /os/exec
    ln /os/current/filesystem.squashfs /os/exec/filesystem.squashfs
    ln /os/current/vmlinuz /os/exec/vmlinuz
    ln /os/current/initrd /os/exec/initrd
}

truncate -s 512M "$img"
dev=$(losetup --find --show "$img")
[[ $dev =~ ^/dev/loop[0-9]+$ ]] || { echo "unexpected loop name"; exit 1; }
mkfs.ext4 -q "$dev"
mkdir -p /os
mount "$dev" /os
printf '%-9s %6s %5s %4s\n' slot inode links ver
show "empty filesystem"

# make_disk.sh L297-L309, L326-L329: one copy, then two more names.
write_version /tmp/v1 v1
mkdir /os/factory /os/current /os/previous
for f in vmlinuz initrd filesystem.squashfs; do
    cp /tmp/v1/$f /os/factory/$f
    ln /os/factory/$f /os/current/$f
    ln /os/factory/$f /os/previous/$f
done
show "build: cp into factory, ln into current and previous"

# Upgrade 1, one table after each step.
write_version /os/stage v2
show "upgrade 1: /os/stage written"
link_exec
show "upgrade 1: /os/exec linked to current"
rm -r /os/previous
show "upgrade 1: rm -r /os/previous"
mv /os/current /os/previous
show "upgrade 1: mv /os/current /os/previous"
mv /os/stage /os/current
show "upgrade 1: mv /os/stage /os/current"

# Upgrade 2, the same commands, two tables.
write_version /os/stage v3
link_exec
show "upgrade 2: /os/stage written, /os/exec relinked"
rm -r /os/previous
mv /os/current /os/previous
mv /os/stage /os/current
show "upgrade 2: rotation done"

# init-factory-reset.sh L22-L34.
rm -r /os/current/*
show "factory reset: rm -r /os/current/*"
rm -r /os/previous/*
show "factory reset: rm -r /os/previous/*"
for f in vmlinuz initrd filesystem.squashfs; do
    ln /os/factory/$f /os/current/$f
done
for f in vmlinuz initrd filesystem.squashfs; do
    ln /os/factory/$f /os/previous/$f
done
show "factory reset: ln from factory"
```

</details>

<details>
<summary>Output</summary>

```bash
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/slots.sh
# -> slot       inode links  ver
# -> == empty filesystem
# -> used 24 KiB = 0.0 MiB
# -> == build: cp into factory, ln into current and previous
# -> factory       15     3   v1
# -> current       15     3   v1
# -> previous      15     3   v1
# -> used 122916 KiB = 120.0 MiB
# -> == upgrade 1: /os/stage written
# -> factory       15     3   v1
# -> current       15     3   v1
# -> previous      15     3   v1
# -> stage         18     1   v2
# -> used 245800 KiB = 240.0 MiB
# -> == upgrade 1: /os/exec linked to current
# -> factory       15     4   v1
# -> current       15     4   v1
# -> previous      15     4   v1
# -> stage         18     1   v2
# -> exec          15     4   v1
# -> used 245804 KiB = 240.0 MiB
# -> == upgrade 1: rm -r /os/previous
# -> factory       15     3   v1
# -> current       15     3   v1
# -> stage         18     1   v2
# -> exec          15     3   v1
# -> used 245800 KiB = 240.0 MiB
# -> == upgrade 1: mv /os/current /os/previous
# -> factory       15     3   v1
# -> previous      15     3   v1
# -> stage         18     1   v2
# -> exec          15     3   v1
# -> used 245800 KiB = 240.0 MiB
# -> == upgrade 1: mv /os/stage /os/current
# -> factory       15     3   v1
# -> current       18     1   v2
# -> previous      15     3   v1
# -> exec          15     3   v1
# -> used 245800 KiB = 240.0 MiB
# -> == upgrade 2: /os/stage written, /os/exec relinked
# -> factory       15     2   v1
# -> current       18     2   v2
# -> previous      15     2   v1
# -> stage         21     1   v3
# -> exec          18     2   v2
# -> used 368684 KiB = 360.0 MiB
# -> == upgrade 2: rotation done
# -> factory       15     1   v1
# -> current       21     1   v3
# -> previous      18     2   v2
# -> exec          18     2   v2
# -> used 368680 KiB = 360.0 MiB
# -> == factory reset: rm -r /os/current/*
# -> factory       15     1   v1
# -> previous      18     2   v2
# -> exec          18     2   v2
# -> used 245800 KiB = 240.0 MiB
# -> == factory reset: rm -r /os/previous/*
# -> factory       15     1   v1
# -> exec          18     1   v2
# -> used 245800 KiB = 240.0 MiB
# -> == factory reset: ln from factory
# -> factory       15     3   v1
# -> current       15     3   v1
# -> previous      15     3   v1
# -> exec          18     1   v2
# -> used 245800 KiB = 240.0 MiB
```

</details>

Output khớp với cơ chế ở mục 8 và 10:

- **Build tốn đúng một bản.** Từ 24 KiB lên 122916 KiB: 122880 KiB = 120 MiB cho ba file của v1, cộng 12 KiB cho block của ba thư mục `factory`, `current`, `previous`. Các lệnh `ln` không tốn block dữ liệu nào. 24 KiB ban đầu là thư mục gốc, `lost+found` và block gián tiếp hai tầng của resize inode, như ở mục 11.
- **`exec` gần như không tốn chỗ.** Tạo `/os/exec` thêm đúng 4 KiB, block của thư mục `exec`. Số link của v1 lên 4.
- **`rm -r previous` không trả block dữ liệu nào khi file còn tên khác.** Số link của v1 về 3. Chỗ đã dùng chỉ giảm 4 KiB, block của thư mục `previous`.
- **`mv` không đổi inode.** Sau hai lệnh `mv`, v1 vẫn là inode 15 với 3 link, v2 vẫn là inode 18.
- **Block chỉ được trả khi tên cuối cùng mất.** Ở nâng cấp 2, `rm -r previous` đưa v1 về 1 link, nhưng `factory` vẫn giữ nó, nên chỗ đã dùng vẫn là 360 MiB cho ba bản. Ở khôi phục, `rm -r /os/current/*` xoá tên duy nhất của v3, và 120 MiB được trả.
- **Khôi phục xuất xưởng chỉ đổi tên.** `rm -r /os/previous/*` đưa inode 18 của v2 về 1 link, tên còn lại là `/os/exec`, nên chỗ đã dùng giữ 240 MiB cho v1 và v2. Các lệnh `ln` từ `factory` đưa v1 về 3 link mà không tốn thêm chỗ.

Hình dưới tóm tắt ba trạng thái sau build và sau hai lần nâng cấp:

<p align="center">
  <img src="images/os_slots.svg" alt="Hard link giữa các bản hệ điều hành trên p3. Sau build, đã dùng 120 MiB: factory, current và previous cùng trỏ tới inode 15 (v1) với 3 link. Sau nâng cấp 1, đã dùng 240 MiB: factory, previous và exec trỏ tới inode 15 với 3 link, current trỏ tới inode 18 (v2) với 1 link. Sau nâng cấp 2, đã dùng 360 MiB: factory trỏ tới inode 15 với 1 link, previous và exec trỏ tới inode 18 với 2 link, current trỏ tới inode 21 (v3) với 1 link">
</p>

### 13.2. Nhận diện file bằng st_dev và st_ino

**Bài toán.** Cách ly tại chỗ (in-place quarantine) nén file nhiễm độc trên ổ đang quét thành một zip có mật khẩu, kiểm zip, rồi xoá file gốc. Giữa lúc nén và lúc xoá, file có thể bị thay. Editor thường lưu file bằng cách ghi một file mới rồi đổi tên đè lên file cũ. Khi đó file descriptor dùng để nén vẫn trỏ tới inode cũ, còn đường dẫn trỏ tới inode mới. Xoá theo đường dẫn sẽ xoá nội dung mới, thứ chưa từng được nén.

**Cách làm.** Sau khi nén, `InPlaceQuarantine.cpp` mở lại file theo đường dẫn, rồi so `st_ino` và `st_dev` của nó với `fstat` của file descriptor đã dùng để nén, kèm SHA-256 của nội dung ([dòng 308-320](code/mdd/mdd-drive-backend/Quarantine/InPlaceQuarantine.cpp#L308-L320)). Khác thì coi là file đã đổi và nén lại. [Comment trước lần mở lại](code/mdd/mdd-drive-backend/Quarantine/InPlaceQuarantine.cpp#L308-L310) nêu đúng kịch bản editor ở trên. Hai chỗ khác của backend dùng cùng ý:

- **`settings.json` có hai process ghi.** Mỗi lần ghi tạo một file mới rồi đổi tên đè lên, nên inode, cỡ hay mtime khác với lần đọc trước nghĩa là process khác đã ghi ([`settings_v2.h` dòng 134-155](code/mdd/mdd-drive-backend/settings/settings_v2.h#L134-L155)).
- **Gộp database không gộp vào chính nó.** `fs::equivalent` so `st_dev` và `st_ino` của hai đường dẫn ([libstdc++ fs_ops.cc dòng 900-902](https://github.com/gcc-mirror/gcc/blob/releases/gcc-11.4.0/libstdc++-v3/src/c++17/fs_ops.cc#L900-L902)), nên nhận ra hai đường dẫn khác chữ mà cùng một file ([`database.cpp` dòng 4215-4224](code/mdd/mdd-drive-backend/database/database.cpp#L4215-L4224)).

Ổ được quét có thể là FAT, exFAT hay NTFS, không riêng ext4, nên cơ chế phải đúng trên các filesystem đó. Chương trình dưới đây kiểm điều đó. Phần b của nó mở một file, lưu đè file đó theo cách của editor, rồi so `fstat` của file descriptor cũ với `stat` của đường dẫn, trên sáu filesystem. Phần a chạy hàm `MoveNoReplace` của mục 13.3, nên bảng của phần a có thể để tới khi đọc mục đó:

<details>
<summary>Code</summary>

```c
// Shows two inode mechanisms that MetaDefender Drive's in-place quarantine
// relies on, on six filesystems mounted at <dir> (one name=dir pair each).
//   part a: MoveNoReplace (renameat2 RENAME_NOREPLACE, then link + unlink,
//           then lstat + rename), with the errno of every step it tried,
//           for a target that is absent and a target that is present;
//           then link() alone, the fallback step on each filesystem.
//   part b: an "editor save" (write f.tmp, rename f.tmp over f) while an fd
//           is open on f: fstat(fd) against stat(f), and the first bytes
//           read through the old fd and through the path; the extra name
//           in the directory while the fd is open and after close(fd).
// Build on the host; noreplace.sh mounts the six filesystems and runs it as
// ./noreplace ext4=<dir> vfat=<dir> ... in a privileged container:
//   gcc -static -O2 -Wall -Wextra noreplace.c -o noreplace
//   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/noreplace.sh
#define _GNU_SOURCE
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

enum { RENAMEAT2, LINK, LSTAT, RENAME, NSTEPS };
static const char *step_name[NSTEPS] = { "renameat2", "link", "lstat", "rename" };

// err[i]: -1 = not tried, 0 = success, otherwise the errno of step i.
struct trace {
    int err[NSTEPS];
    int last;
};

static int record(struct trace *t, int step, int ok)
{
    t->err[step] = ok ? 0 : errno;
    t->last = step;
    return t->err[step];
}

// The order and errno tests of MoveNoReplace, InPlaceQuarantine.cpp L120-L141.
static int move_noreplace(const char *from, const char *to, struct trace *t)
{
    for (int i = 0; i < NSTEPS; i++)
        t->err[i] = -1;
    int r = syscall(SYS_renameat2, AT_FDCWD, from, AT_FDCWD, to, RENAME_NOREPLACE);
    if (record(t, RENAMEAT2, r == 0) == 0)
        return 0;
    if (errno != EINVAL && errno != ENOSYS && errno != ENOTSUP)
        return errno;
    if (record(t, LINK, link(from, to) == 0) == 0) {
        unlink(from);
        return 0;
    }
    if (errno != EPERM && errno != ENOTSUP && errno != ENOSYS)
        return errno;
    struct stat st;
    if (lstat(to, &st) == 0) {
        record(t, LSTAT, 1);
        return EEXIST;
    }
    record(t, LSTAT, 0);
    return record(t, RENAME, rename(from, to) == 0);
}

static void write_file(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || write(fd, text, strlen(text)) < 0 || close(fd) < 0)
        perror(path);
}

// First bytes of a file (up to 8), or "-" when it cannot be opened.
static void read_head(const char *path, char *out)
{
    strcpy(out, "-");
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return;
    ssize_t n = read(fd, out, 8);
    out[n > 0 ? n : 0] = 0;
    close(fd);
}

static const char *errno_text(int e)
{
    if (e < 0)
        return "-";
    if (e == 0)
        return "ok";
    return strerrorname_np(e);
}

static void part_a_case(const char *fs, const char *dir, int present)
{
    char src[256], dst[256], s_head[16], d_head[16];
    snprintf(src, sizeof src, "%s/a_src", dir);
    snprintf(dst, sizeof dst, "%s/a_dst", dir);
    unlink(dst);
    write_file(src, "src");
    if (present)
        write_file(dst, "dst");

    struct trace t;
    int r = move_noreplace(src, dst, &t);
    read_head(src, s_head);
    read_head(dst, d_head);
    printf("%-10s %-8s %-10s %-9s %-7s %-6s %-7s %-7s src=%s dst=%s\n", fs,
           present ? "present" : "absent", step_name[t.last],
           errno_text(t.err[RENAMEAT2]), errno_text(t.err[LINK]),
           errno_text(t.err[LSTAT]), errno_text(t.err[RENAME]),
           errno_text(r), s_head, d_head);
    unlink(src);
    unlink(dst);
}

static void part_a_link(const char *fs, const char *dir)
{
    char src[256], dst[256];
    snprintf(src, sizeof src, "%s/l_src", dir);
    snprintf(dst, sizeof dst, "%s/l_dst", dir);
    write_file(src, "src");
    int r = link(src, dst);
    printf("%-10s %s\n", fs, r == 0 ? "ok" : strerrorname_np(errno));
    unlink(src);
    unlink(dst);
}

// Names in dir besides f, lost+found, . and .. (at most one here), or "-".
static void other_names(const char *dir, char *out, size_t size)
{
    snprintf(out, size, "-");
    DIR *d = opendir(dir);
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        const char *n = e->d_name;
        if (strcmp(n, ".") && strcmp(n, "..") && strcmp(n, "f") && strcmp(n, "lost+found"))
            snprintf(out, size, "%s", n);
    }
    closedir(d);
}

static void part_b(const char *fs, const char *dir)
{
    char f[256], tmp[256], via_fd[16] = "", via_path[16], other[256], closed[256];
    snprintf(f, sizeof f, "%s/f", dir);
    snprintf(tmp, sizeof tmp, "%s/f.tmp", dir);
    write_file(f, "old data");
    int fd = open(f, O_RDONLY);

    write_file(tmp, "new data");
    rename(tmp, f);

    struct stat by_fd, by_path;
    fstat(fd, &by_fd);
    stat(f, &by_path);
    ssize_t n = pread(fd, via_fd, 8, 0);
    via_fd[n > 0 ? n : 0] = 0;
    read_head(f, via_path);
    other_names(dir, other, sizeof other);
    close(fd);
    other_names(dir, closed, sizeof closed);
    printf("%-10s %-7s %-7s %6ju %6ju  %-9s %-9s %-28s %s\n", fs,
           by_fd.st_ino != by_path.st_ino ? "differ" : "same",
           by_fd.st_dev != by_path.st_dev ? "differ" : "same",
           (uintmax_t)by_fd.st_nlink, (uintmax_t)by_path.st_nlink,
           via_fd, via_path, other, closed);
    unlink(f);
}

int main(int argc, char **argv)
{
    int n = argc - 1 < 8 ? argc - 1 : 8;
    char *fs[8], *dir[8];
    for (int i = 0; i < n; i++) {
        fs[i] = argv[i + 1];
        dir[i] = strchr(fs[i], '=');
        *dir[i]++ = 0;
    }

    puts("== part a: MoveNoReplace, errno of each step (- = not tried)");
    printf("%-10s %-8s %-10s %-9s %-7s %-6s %-7s %-7s %s\n", "fs", "target",
           "answered", "renameat2", "link", "lstat", "rename", "result", "after");
    for (int i = 0; i < n; i++) {
        part_a_case(fs[i], dir[i], 0);
        part_a_case(fs[i], dir[i], 1);
    }
    puts("== part a: link() alone, target absent");
    for (int i = 0; i < n; i++)
        part_a_link(fs[i], dir[i]);
    puts("== part b: editor save while an fd is open on f");
    printf("%-10s %-7s %-7s %6s %6s  %-9s %-9s %-28s %s\n", "fs", "st_ino", "st_dev",
           "nl(fd)", "nl(f)", "via fd", "via path", "other name, fd open", "after close");
    for (int i = 0; i < n; i++)
        part_b(fs[i], dir[i]);
    return 0;
}
```

</details>

Script dưới đây dựng sáu filesystem trên loop device rồi chạy chương trình. ntfs-3g và exfat-fuse được mount bằng cách chạy thẳng daemon FUSE với log debug, để output in được phiên bản giao thức FUSE mà mỗi daemon trả lời (mục 13.3):

<details>
<summary>Code</summary>

```bash
#!/bin/bash
# Mounts six filesystems on loop devices backed by nr-<fs>.img: ext4, vfat,
# exfat and ntfs3 (kernel drivers), exfat-fuse and ntfs-3g (FUSE daemons),
# then runs ./noreplace on the six mounts. The two daemons run with debug
# output to a log, so the FUSE_INIT table printed first (the protocol version
# the kernel offers, the one the daemon answers, and the libfuse the daemon
# links) comes from the same mounts that noreplace tests.
# Build noreplace first, then run from the directory that holds both files:
#   gcc -static -O2 -Wall -Wextra noreplace.c -o noreplace
#   docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/noreplace.sh
set -euo pipefail
export LC_ALL=C
apt-get -qq update
DEBIAN_FRONTEND=noninteractive apt-get -qq install -y --no-install-recommends \
  dosfstools exfatprogs exfat-fuse ntfs-3g >/dev/null 2>&1

mnt=/mnt/nr                       # mount points, inside the container only
loops=()                          # loop devices attached by this script
dev=                              # the device of the last attach

cleanup() {
  set +e
  local m
  for m in $(awk -v p="$mnt/" 'index($2, p) == 1 {print $2}' /proc/mounts); do
    umount "$m"
  done
  wait                            # the FUSE daemons exit after umount
  for m in "${loops[@]}"; do losetup -d "$m"; done
  rm -f /work/nr-*.img
}
trap cleanup EXIT

attach() {                        # attach <fs>: a 64 MiB image on a new loop device
  truncate -s 64M /work/nr-$1.img
  dev=$(losetup --find --show /work/nr-$1.img)
  [[ $dev =~ ^/dev/loop[0-9]+$ ]] || { echo "unexpected loop name"; exit 1; }
  loops+=("$dev")
}

wait_mounted() {                  # wait_mounted <dir>: up to 5 s for a FUSE mount
  local i
  for i in $(seq 50); do
    mountpoint -q "$1" && break
    sleep 0.1
  done
  ls "$1" >/dev/null              # returns once the daemon has answered INIT
}

mount_fs() {                      # mount_fs <fs> <mkfs command>
  local d=$mnt/$1
  attach "$1"
  $2 "$dev" >/dev/null 2>&1
  mkdir -p "$d"
  case $1 in
    ntfs-3g)    ntfs-3g -o debug "$dev" "$d" >/tmp/nr-$1.log 2>&1 &
                wait_mounted "$d" ;;
    exfat-fuse) mount.exfat-fuse -d "$dev" "$d" >/tmp/nr-$1.log 2>&1 &
                wait_mounted "$d" ;;
    *)          mount -t "$1" "$dev" "$d" ;;
  esac
}

init_line() {                     # init_line <fs> <daemon>: one row of the INIT table
  local lib
  lib=$(ldd "$(command -v "$2")" | awk '/libfuse/ {print $1}')
  # the library logs "INIT: <offer>" on the kernel's request, "   INIT: <answer>" on its reply
  awk -v fs="$1" -v lib="${lib:--}" '$1 == "INIT:" {v[++n] = $2}
    END {printf "%-10s %-15s %-7s %s\n", fs, lib, v[1], v[2]}' /tmp/nr-$1.log
}

mount_fs ext4 mkfs.ext4
mount_fs vfat mkfs.vfat
mount_fs exfat mkfs.exfat
mount_fs exfat-fuse mkfs.exfat
mount_fs ntfs3 "mkntfs -Q"
mount_fs ntfs-3g "mkntfs -Q"

echo "== FUSE_INIT: protocol offered by the kernel, answered by the daemon"
printf '%-10s %-15s %-7s %s\n' fs "libfuse linked" kernel daemon
init_line ntfs-3g ntfs-3g
init_line exfat-fuse mount.exfat-fuse
echo "== packages"
dpkg-query -W -f '${Package} ${Version}\n' exfat-fuse libfuse2 ntfs-3g

cd /work
./noreplace ext4=$mnt/ext4 vfat=$mnt/vfat exfat=$mnt/exfat \
  exfat-fuse=$mnt/exfat-fuse ntfs3=$mnt/ntfs3 ntfs-3g=$mnt/ntfs-3g
```

</details>

<details>
<summary>Output</summary>

```bash
gcc -static -O2 -Wall -Wextra noreplace.c -o noreplace
docker run --rm --privileged -v /dev:/dev -v "$PWD:/work" ubuntu:22.04 bash /work/noreplace.sh
# -> == FUSE_INIT: protocol offered by the kernel, answered by the daemon
# -> fs         libfuse linked  kernel  daemon
# -> ntfs-3g    -               7.39    7.18
# -> exfat-fuse libfuse.so.2    7.39    7.19
# -> == packages
# -> exfat-fuse 1.3.0+git20220115-2
# -> libfuse2 2.9.9-5ubuntu3
# -> ntfs-3g 1:2021.8.22-3ubuntu1.4
# -> == part a: MoveNoReplace, errno of each step (- = not tried)
# -> fs         target   answered   renameat2 link    lstat  rename  result  after
# -> ext4       absent   renameat2  ok        -       -      -       ok      src=- dst=src
# -> ext4       present  renameat2  EEXIST    -       -      -       EEXIST  src=src dst=dst
# -> vfat       absent   renameat2  ok        -       -      -       ok      src=- dst=src
# -> vfat       present  renameat2  EEXIST    -       -      -       EEXIST  src=src dst=dst
# -> exfat      absent   renameat2  ok        -       -      -       ok      src=- dst=src
# -> exfat      present  renameat2  EEXIST    -       -      -       EEXIST  src=src dst=dst
# -> exfat-fuse absent   rename     EINVAL    ENOSYS  ENOENT ok      ok      src=- dst=src
# -> exfat-fuse present  renameat2  EEXIST    -       -      -       EEXIST  src=src dst=dst
# -> ntfs3      absent   renameat2  ok        -       -      -       ok      src=- dst=src
# -> ntfs3      present  renameat2  EEXIST    -       -      -       EEXIST  src=src dst=dst
# -> ntfs-3g    absent   link       EINVAL    ok      -      -       ok      src=- dst=src
# -> ntfs-3g    present  renameat2  EEXIST    -       -      -       EEXIST  src=src dst=dst
# -> == part a: link() alone, target absent
# -> ext4       ok
# -> vfat       EPERM
# -> exfat      EPERM
# -> exfat-fuse ENOSYS
# -> ntfs3      ok
# -> ntfs-3g    ok
# -> == part b: editor save while an fd is open on f
# -> fs         st_ino  st_dev  nl(fd)  nl(f)  via fd    via path  other name, fd open          after close
# -> ext4       differ  same         0      1  old data  new data  -                            -
# -> vfat       differ  same         0      1  old data  new data  -                            -
# -> exfat      differ  same         0      1  old data  new data  -                            -
# -> exfat-fuse differ  same         0      1  old data  new data  .fuse_hidden0000000600000001 -
# -> ntfs3      differ  same         0      1  old data  new data  -                            -
# -> ntfs-3g    differ  same         1      1  old data  new data  .fuse_hidden0000000800000001 -
```

</details>

Phần b cho cùng một kết quả trên cả sáu filesystem: `st_ino` khác, `st_dev` giống, file descriptor cũ đọc `old data`, đường dẫn đọc `new data`. `rename` đè lên tên cũ làm inode cũ mất tên, nhưng inode đó còn sống vì vẫn có người mở (mục 10.2). Trên ext4, vfat, exfat và ntfs3, inode cũ có 0 link. Hai driver FUSE không để inode cũ mất tên: thư viện FUSE đổi tên nó thành một tên ẩn `.fuse_hidden...` ([libfuse fuse.c dòng 3098-3099](https://github.com/libfuse/libfuse/blob/fuse-2.9.9/lib/fuse.c#L3098-L3099)). Cột `after close` cho thấy tên ẩn mất ngay khi file được đóng, vì lần đóng cuối xoá nó ([dòng 3154-3163](https://github.com/libfuse/libfuse/blob/fuse-2.9.9/lib/fuse.c#L3154-L3163), [fuse-lite fuse.c dòng 1772-1780](https://github.com/tuxera/ntfs-3g/blob/2021.8.22/libfuse-lite/fuse.c#L1772-L1780)). Số link của inode cũ do daemon trả. ntfs-3g trả số link trong MFT record, là 1. exfat-fuse dùng libfuse 2.9.9, thư viện này trừ 1 link cho file bị ẩn, nên báo 0 ([fuse.c dòng 2803-2804](https://github.com/libfuse/libfuse/blob/fuse-2.9.9/lib/fuse.c#L2803-L2804)). fuse-lite tích hợp trong ntfs-3g không có bước trừ đó ([fuse.c dòng 1375-1408](https://github.com/tuxera/ntfs-3g/blob/2021.8.22/libfuse-lite/fuse.c#L1375-L1408)). Dù vậy, so `st_ino` vẫn phát hiện được việc thay file trên cả sáu.

### 13.3. Di chuyển không ghi đè

**Bài toán.** File cách ly được chuyển vào thư mục `OPSWAT_Quarantine` trên chính ổ đang quét, và không được ghi đè file nào đã có ở đó. `rename` thường thì làm ngược lại: nó thay tên đích một cách nguyên tử nếu tên đó đã có ([rename(2), mục DESCRIPTION](https://manpages.ubuntu.com/manpages/jammy/en/man2/rename.2.html)).

**Cách làm.** `MoveNoReplace` thử ba cách, theo thứ tự ([`InPlaceQuarantine.cpp` dòng 120-141](code/mdd/mdd-drive-backend/Quarantine/InPlaceQuarantine.cpp#L120-L141)):

1. **`renameat2` với `RENAME_NOREPLACE`.** Tên đích đã có thì trả `EEXIST`. Filesystem không hỗ trợ cờ này thì trả `EINVAL` ([rename(2), mục ERRORS](https://manpages.ubuntu.com/manpages/jammy/en/man2/rename.2.html)).
2. **`link` rồi `unlink`.** `link` không bao giờ ghi đè tên đã có (mục 8.3). Inode có thêm tên mới một cách nguyên tử, rồi mới mất tên cũ. Đây là bước dựa trên inode: trong khoảnh khắc giữa hai lệnh, file có 2 link.
3. **`lstat` rồi `rename`.** Dùng khi filesystem không có hard link.

Phần a của output ở mục 13.2 chạy đúng thứ tự đó trên sáu filesystem, khi tên đích chưa có và khi đã có:

- **Bước 1 trả lời trên ext4, vfat, exfat và ntfs3.** Driver trong kernel của cả bốn nhận `RENAME_NOREPLACE` ([namei_vfat.c dòng 1161-1174](https://github.com/torvalds/linux/blob/v6.8/fs/fat/namei_vfat.c#L1161-L1174), [exfat namei.c dòng 1321-1327](https://github.com/torvalds/linux/blob/v6.8/fs/exfat/namei.c#L1321-L1327), [ntfs3 namei.c dòng 279-280](https://github.com/torvalds/linux/blob/v6.8/fs/ntfs3/namei.c#L279-L280)).
- **ntfs-3g đi xuống bước 2.** Lúc mount, kernel đề nghị giao thức FUSE 7.39, và daemon trả lời phiên bản của nó. Bảng `FUSE_INIT` đầu output cho thấy fuse-lite của ntfs-3g trả 7.18, còn libfuse 2.9.9 của exfat-fuse trả 7.19 ([fuse-lite fuse_lowlevel.c dòng 1141-1142](https://github.com/tuxera/ntfs-3g/blob/2021.8.22/libfuse-lite/fuse_lowlevel.c#L1141-L1142), [libfuse fuse_lowlevel.c dòng 1758-1759](https://github.com/libfuse/libfuse/blob/fuse-2.9.9/lib/fuse_lowlevel.c#L1758-L1759)). Kernel ghi phiên bản đó vào `fc->minor` ([inode.c dòng 1302](https://github.com/torvalds/linux/blob/v6.8/fs/fuse/inode.c#L1302)). `fc->minor` dưới 23 thì kernel trả `EINVAL` cho mọi cờ của `rename`, trước khi gửi gì cho daemon ([fuse/dir.c dòng 1078-1079](https://github.com/torvalds/linux/blob/v6.8/fs/fuse/dir.c#L1078-L1079)). `link` thì thành công, vì NTFS có hard link.
- **exfat-fuse đi xuống bước 3.** `renameat2` trả `EINVAL` như trên. `link` trả `ENOSYS`, vì daemon exfat-fuse không có thao tác link ([main.c dòng 366-390](https://github.com/relan/exfat/blob/v1.3.0/fuse/main.c#L366-L390)), và kernel chuyển nguyên lỗi đó về ([fuse/dir.c dòng 1097-1121](https://github.com/torvalds/linux/blob/v6.8/fs/fuse/dir.c#L1097-L1121)). `lstat` không thấy tên đích, `rename` thành công.
- **Tên đích đã có: `EEXIST` ở bước 1, trên cả sáu.** VFS kiểm cờ `RENAME_NOREPLACE` trước khi gọi driver ([namei.c dòng 4995-4997](https://github.com/torvalds/linux/blob/v6.8/fs/namei.c#L4995-L4997)), nên cả hai driver FUSE cũng trả lỗi này ngay.

Các dòng `link() alone` gọi `link` riêng, để thấy filesystem nào có hard link: ext4, ntfs3, ntfs-3g có. vfat và exfat trả `EPERM` (mục 12). exfat-fuse trả `ENOSYS`.

## 14. Sai lầm thường gặp

<div align="center">

| Sai lầm | Thực tế | Mục |
|:---|:---|:---|
| Xoá file là được trả chỗ ngay | File còn mở giữ nguyên block tới lần đóng cuối. `df` không giảm, `/proc/<pid>/fd` vẫn thấy file kèm ` (deleted)` | 10.2 |
| So `st_ino` là biết hai file có phải một | Phải so cả `st_dev`. Số inode còn được cấp lại ngay sau khi xoá | 2.1, 2.4 |
| mtime cho biết file bị sửa lúc nào | `touch -m` đặt được mtime tuỳ ý. `utimensat` không có tham số cho ctime, và luôn đặt ctime bằng hiện tại | 6.1 |
| Đọc file không ghi gì lên đĩa | Đọc có thể đổi atime, tức ghi inode, theo luật relatime | 6.2 |
| Còn block trống là tạo được file | Hết inode cũng trả `No space left on device`. Xem bằng `df -i` | 11 |
| Lưu đè file giữ nguyên inode | Editor ghi file mới rồi đổi tên đè lên: inode đổi, file descriptor cũ vẫn đọc nội dung cũ | 13.2 |
| Symlink giữ file đích sống | Symlink chỉ chứa tên. Đổi tên hay xoá đích làm symlink treo, còn hard link thì không | 9.2 |
| Số link của thư mục luôn là số thư mục con cộng 2 | Với `dir_nlink`, thư mục vượt 65000 link có số link 1, nghĩa là không đếm | 8.2 |
| debugfs trên filesystem đang mount thấy trạng thái hiện tại | Chỗ của inode trên đĩa chỉ có nội dung mới sau writeback hay `sync`. Trước đó, kể cả sau `fsync`, nó còn là bản cũ dù journal đã có transaction | 10.1 |
| Inode 256 byte chứa inline được 156 hay 160 byte, như inlinedata.rst ghi | Kernel 6.8 với `i_extra_isize` 32 chỉ chứa 128 byte, ít hơn khi inode có xattr khác. `stat` vẫn báo `st_blocks` khác 0 dù `i_blocks` trên đĩa là 0 | 7.6 |

</div>

## 15. Tóm tắt nhanh (cheat sheet)

<div align="center">

| Việc | Lệnh hay quy tắc |
|:---|:---|
| Xem số inode, số link, cỡ, số đơn vị 512 byte | `stat -c '%i %h %s %b' FILE` |
| Tìm inode trên đĩa | group = (n − 1) / `s_inodes_per_group`, index = (n − 1) mod `s_inodes_per_group`, byte = `bg_inode_table` × block size + index × `s_inode_size`. Kiểm bằng `debugfs -R "imap <n>" IMG` |
| Đọc mọi trường của inode | `debugfs -R "stat <n>" IMG`, hoặc chương trình ở mục 3 |
| Bố cục inode 256 byte | 128 byte gốc, 32 byte mở rộng, 96 byte cho xattr. `i_block` 60 byte ở `0x28` |
| Checksum inode | seed = crc32c(~0, uuid), hay `s_checksum_seed` khi có `metadata_csum_seed`. Rồi crc32c(crc32c(seed, ino), generation), rồi qua cả inode. Hai nửa ở `0x7C` và `0x82` |
| Cây extent | Header 12 byte, magic `0xF30A`. 4 entry trong inode, 340 trong block 4 KiB. Extent tối đa 32768 block, chưa ghi tối đa 32767 |
| Xem generation | `lsattr -v FILE` |
| Xem thời điểm tạo | `stat -c %w FILE`, in `-` khi filesystem không lưu btime |
| Giới hạn link | 65000 link mỗi inode. Thư mục vượt mức có số link 1 nhờ `dir_nlink` |
| Symlink | Đích ≤ 59 ký tự: fast, trong inode. Từ 60 ký tự: một block. Tối đa 40 symlink trên một đường dẫn |
| File xoá mà còn mở | `ls -l /proc/<pid>/fd` thấy ` (deleted)`. `cp /proc/<pid>/fd/N` chép lại được nội dung |
| Danh sách orphan | `dumpe2fs -h IMG` dòng `First orphan inode`, chuỗi đi qua `i_dtime` |
| Tổng số inode của filesystem | `df -i`. Đặt lúc `mkfs` bằng `-i` hay `-N`. Chỉ tăng khi resize thêm group |
| Tạo file nguyên tử | `open(dir, O_TMPFILE)`, ghi đủ, rồi `linkat` qua `/proc/self/fd` |
| Di chuyển không ghi đè | `renameat2(..., RENAME_NOREPLACE)`, không có thì `link` rồi `unlink` |

</div>

## 16. Nguồn tham khảo

- Linux kernel, *ext4 Data Structures and Algorithms*, tài liệu trong cây v6.8, 2024, các phần inodes, ifork, blockmap, inlinedata, attributes, special_inodes, checksums, orphan, allocators, super, group_descr. [github.com](https://github.com/torvalds/linux/tree/v6.8/Documentation/filesystems/ext4)
- Linux kernel, *Linux source tree v6.8*, 2024: `fs/ext4` (inode.c, ialloc.c, namei.c, extents.c, ext4.h, ext4_extents.h, inline.c, xattr.h, acl.h, block_validity.c, orphan.c, super.c, fsync.c, readpage.c), `fs/namei.c`, `fs/inode.c`, `fs/read_write.c`, `fs/attr.c`, `fs/utimes.c`, `fs/d_path.c`, `fs/sync.c`, `fs/libfs.c`, `fs/crypto/hooks.c`, `include/linux/fs.h`, `include/linux/namei.h`, `lib/percpu_counter.c`, `block/blk-mq.c`, `mm/shmem.c`, `mm/filemap.c`, `fs/fat`, `fs/exfat`, `fs/ntfs3`, `fs/fuse` (dir.c, inode.c), `fs/overlayfs`, `fs/squashfs`. [github.com](https://github.com/torvalds/linux/tree/v6.8)
- Linux kernel, tài liệu v6.8, 2024: *ext4 General Information* (tuỳ chọn `dioread_nolock`), *Documentation for /proc/sys/fs* (mục `protected_hardlinks`), *FIEMAP* (mục `FIEMAP_EXTENT_UNWRITTEN`), *Tmpfs* (mục `inode64`), *Overlay Filesystem* (mục Inode properties). [github.com](https://github.com/torvalds/linux/tree/v6.8/Documentation)
- T. Ts'o và cộng sự, *e2fsprogs* 1.46.5, 2021: `misc/mke2fs.c`, `misc/mke2fs.conf.in`, `misc/tune2fs.c`, `lib/ext2fs/initialize.c`, `lib/ext2fs/mkjournal.c`, `lib/ext2fs/res_gdt.c`, `lib/ext2fs/ext2_err.et.in`, `lib/e2p/pf.c`, `e2fsck/pass1.c`, `e2fsck/problem.c`, `e2fsck/super.c`, `e2fsck/unix.c`. [github.com](https://github.com/tytso/e2fsprogs/tree/v1.46.5)
- Tuxera, *ntfs-3g* 2021.8.22, 2021: `libntfs-3g/mft.c` về record tối thiểu, `ntfsprogs/mkntfs.c` về các record hệ thống, `libfuse-lite/fuse.c` và `libfuse-lite/fuse_lowlevel.c` về tên ẩn và phiên bản giao thức FUSE. [github.com](https://github.com/tuxera/ntfs-3g/tree/2021.8.22)
- M. Szeredi và cộng sự, *libfuse* 2.9.9, 2019: `lib/fuse.c` về tên ẩn và số link của file ẩn, `lib/fuse_lowlevel.c` về phiên bản giao thức FUSE. [github.com](https://github.com/libfuse/libfuse/tree/fuse-2.9.9)
- A. Nayenko, *exfat* 1.3.0, 2018: `fuse/main.c`, các thao tác của daemon exfat-fuse. [github.com](https://github.com/relan/exfat/tree/v1.3.0)
- GNU Project, *GCC* 11.4.0, 2023: `libstdc++-v3/src/c++17/fs_ops.cc`, hàm `filesystem::equivalent`. [github.com](https://github.com/gcc-mirror/gcc/tree/releases/gcc-11.4.0)
- Linux man-pages project, *Linux Programmer's Manual* (Ubuntu 22.04), 2022: `inode(7)` mục Inode number, Device where inode resides, The file type and mode và các mục timestamp; `credentials(7)` mục User and group identifiers; `link(2)` mục DESCRIPTION và ERRORS; `unlink(2)`, `rename(2)`, `open(2)` mục O_TMPFILE, `statx(2)`, `fallocate(2)`, `execve(2)` mục DESCRIPTION; `symlink(7)`, `path_resolution(7)` mục Step 2; `stat(1)` mục DESCRIPTION; `utimensat(2)` mục DESCRIPTION; `mount(8)` mục FILESYSTEM-INDEPENDENT MOUNT OPTIONS; `mke2fs(8)` mục OPTIONS; `mke2fs.conf(5)`; `debugfs(8)` mục COMMANDS; `df(1)` mục OPTIONS. [manpages.ubuntu.com](https://manpages.ubuntu.com/manpages/jammy/)
