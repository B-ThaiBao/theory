#!/bin/bash
# sfdisk reads and writes a partition table as text. Write the MDD table from a dump onto a
# 57 GiB sparse file, print it as text and as JSON (with the jq filter of gen_dd.sh), find the
# label-id in sector 0, then change only the disk signature. Needs g++, sfdisk, jq, xxd and
# blkid. No root needed.
set -euo pipefail
export LC_ALL=C
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
g++ -std=c++17 -O2 -o mbr "$here/../mbr/mbr.cpp"

changed() {
    { cmp -l "$1" "$2" || true; } | while read -r off old new; do
        printf '  byte %d: %02x -> %02x\n' $((off - 1)) $((8#$old)) $((8#$new))
    done
}

truncate -s 57G disk.img
sfdisk --quiet disk.img < "$here/../layout.sfdisk"
echo "== sfdisk -d"
sfdisk -d disk.img

echo "== bytes 440-443, and the same number in blkid"
xxd -s 440 -l 4 disk.img
blkid -p -o export disk.img | grep '^PT'

echo "== sfdisk -J"
sfdisk -J disk.img > sfdisk.json
cat sfdisk.json
echo "== after the jq filter of gen_dd.sh, lines 51-55"
ntfs_extend_size=134217728
jq --arg ntfs_size "$ntfs_extend_size" \
    'del(.partitiontable.id, .partitiontable.device, .partitiontable.partitions[].node) | .ntfs_extend_to_size = $ntfs_size' \
    sfdisk.json

echo "== a new random disk signature, like DTK SetDiskSignature"
dd if=disk.img of=before.bin bs=512 count=1 status=none
sfdisk --disk-id disk.img "0x$(od -An -N4 -tx4 /dev/urandom | tr -d ' ')" | grep 'Disk identifier'
dd if=disk.img of=after.bin bs=512 count=1 status=none
changed before.bin after.bin

echo "== sector 0 that sfdisk wrote"
./mbr disk.img
echo "  non-zero bytes in 0-439: $(head -c 440 disk.img | tr -d '\0' | wc -c)"

echo "== type byte and boot flag, one field at a time"
sfdisk --part-type disk.img 1 c > /dev/null
sfdisk --activate disk.img 1 | grep 'bootable flag' | sed 's/^/  /'
sfdisk -d disk.img | grep 'start=' | sed 's/^/  /'
