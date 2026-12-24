#!/bin/bash
# Build the MBR of the MDD USB the way make_disk.sh does (x86_64 branch, with the sizes gen_dd.sh
# passes) on a 57 GiB sparse file. Decode sector 0 after parted and again after fdisk, then build
# the same table with parted alone. Needs g++, parted, fdisk and objdump. No root needed.
set -euo pipefail
export LC_ALL=C
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
g++ -std=c++17 -O2 -o mbr "$here/mbr.cpp"

changed() {
    { cmp -l "$1" "$2" || true; } | while read -r off old new; do
        printf '  byte %d: %02x -> %02x\n' $((off - 1)) $((8#$old)) $((8#$new))
    done
}

disk=disk.img
data_size=12288                 # gen_dd.sh: --data_size_mb=12288
efi_end=$((data_size + 1024))   # gen_dd.sh: --efi_size_mb=1024
os_end=100%
truncate -s 57G $disk

# make_disk.sh lines 145-151. conv=notrunc only because $disk is a regular file here.
gap_start=16MiB
dd if=/dev/zero of=$disk count=16384 bs=1024 conv=notrunc status=none
parted --script $disk \
    mklabel msdos \
    mkpart primary fat32 ${gap_start} ${data_size}MB \
    mkpart primary fat32 ${data_size}MB ${efi_end}MB \
    mkpart primary ext3 ${efi_end}MB ${os_end}
dd if=$disk of=parted.bin bs=512 count=1 status=none
echo "== sector 0 after parted"
./mbr parted.bin

# make_disk.sh lines 155-169
fdisk $disk << EOF > /dev/null
t
1
07
t
2
EF
t
3
83
a
2
w
EOF
dd if=$disk of=fdisk.bin bs=512 count=1 status=none
echo "== sector 0 after fdisk"
./mbr fdisk.bin
echo "== bytes fdisk changed"
changed parted.bin fdisk.bin

echo "== the same table from parted alone"
truncate -s 57G one.img
parted --script one.img \
    mklabel msdos \
    mkpart primary ntfs 16MiB 12288MB \
    mkpart primary fat32 12288MB 13312MB \
    mkpart primary ext3 13312MB 100% \
    set 2 esp on \
    set 2 boot on
dd if=one.img of=one.bin bs=512 count=1 status=none
./mbr one.bin
echo "  bytes that differ from the parted + fdisk table:"
changed fdisk.bin one.bin

echo "== bytes 0-439: the boot code parted wrote, $(head -c 440 parted.bin | tr -d '\0' | wc -c) non-zero bytes"
# The code copies itself from 0x7c00 to 0x600, so disassemble it at its new address.
head -c 446 parted.bin > boot.bin
objdump -D -b binary -m i8086 --adjust-vma=0x600 --start-address=0x621 --stop-address=0x64b boot.bin |
    grep -E '^ +6[0-9a-f]{2}:' | sed -E 's/^ */  /; s/\t+/  /g; s/ +$//'

echo "== boot flag: fdisk 'a' toggles it, parted 'set N boot on' moves it"
bootable() {
    sfdisk -d "$1" | awk '/bootable/ { printf " %s", $1 }'
}
printf 'a\n1\nw\n' | fdisk $disk > /dev/null
echo "  after fdisk a 1 on $disk, bootable:$(bootable $disk)"
printf 'a\n2\nw\n' | fdisk $disk > /dev/null
echo "  after fdisk a 2 on $disk, bootable:$(bootable $disk)"
parted --script one.img set 1 boot on
echo "  after parted set 1 boot on one.img, bootable:$(bootable one.img)"
