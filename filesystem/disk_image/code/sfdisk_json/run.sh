#!/bin/bash
# partition-layout-info/sfdisk.json at full size, without root. The partition table comes from
# make_disk.sh's own parted and fdisk input (v4.4.11: p1 at 16MiB; v4.4.10: p1 at 8MB), on a
# 57 GiB sparse file as in gen_dd.sh. Then gen_dd.sh lines 50-55 turn it into sfdisk.json, and
# the numbers DDFlashLCD derives from it are printed.
set -euo pipefail
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"

make_table() {
    truncate -s 57G "$1"
    # make_disk.sh lines 147-151, with --data_size_mb=12288 --efi_size_mb=1024 from gen_dd.sh
    parted --script "$1" mklabel msdos \
        mkpart primary fat32 "$2" 12288MB \
        mkpart primary fat32 12288MB 13312MB \
        mkpart primary ext3 13312MB 100%
    # make_disk.sh lines 156-169: types 07, EF, 83, boot flag on p2
    printf 't\n1\n07\nt\n2\nEF\nt\n3\n83\na\n2\nw\n' | fdisk "$1" > /dev/null 2>&1 || true
}

make_table v4.4.11.img 16MiB
make_table v4.4.10.img 8MB

echo "== sfdisk -J (v4.4.11)"
sfdisk -J v4.4.11.img | sed "s|$work|<work>|g"

for v in v4.4.11 v4.4.10; do
    # gen_dd.sh lines 51-55
    ntfs_extend_size=134217728
    jq --arg ntfs_size "$ntfs_extend_size" \
        'del(.partitiontable.id, .partitiontable.device, .partitiontable.partitions[].node) | .ntfs_extend_to_size = $ntfs_size' \
        <(sfdisk -J $v.img) > $v.json
done
echo "== sfdisk.json (v4.4.11), as DTK reads it"
cat v4.4.11.json

echo "== --arg stores a string, --argjson a number"
jq -nc --arg n 134217728 '{ntfs_extend_to_size: $n}'
jq -nc --argjson n 134217728 '{ntfs_extend_to_size: $n}'

echo "== what DDFlashLCD derives (512-byte sectors)"
for v in v4.4.11 v4.4.10; do
    p1_start=$(jq '.partitiontable.partitions[0].start' $v.json)
    p1_size=$(jq '.partitiontable.partitions[0].size' $v.json)
    p2=$(jq '.partitiontable.partitions[1].start' $v.json)
    p3=$(jq '.partitiontable.partitions[2].start' $v.json)
    p3_size=$(jq '.partitiontable.partitions[2].size' $v.json)
    to=$(jq -r '.ntfs_extend_to_size' $v.json)
    extend=$((to - p1_size))
    end=$((p3 + extend + p3_size))
    echo "  $v: p1 $p1_start + $p1_size, extend = $to - $p1_size = $extend"
    echo "    p2 $p2 -> $((p2 + extend)), p3 $p3 -> $((p3 + extend)), p1 ends at $((p1_start + to - 1))"
    echo "    last sector used: $((end - 1)), $((end * 512)) bytes; 110 GiB = $((110 * 1024 * 1024 * 1024)) bytes"
done
