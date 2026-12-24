#!/bin/bash
# What reads the boot flag? A 16 MiB disk with parted's own MBR boot code and two partitions.
# Each partition's first sector (its VBR) prints its name on COM1, then exits QEMU through the
# isa-debug-exit port. Boot it with SeaBIOS while the flag sits on p2, on p1, and on neither.
# Then remove the 55 aa signature. No root needed. Needs parted, sfdisk and qemu-system-x86_64.
set -euo pipefail
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
img=$work/disk.img

# parted's MBR code reads the VBR by CHS (cylinder, head, sector). On a regular file parted
# computes CHS with 4 heads and 32 sectors per track, so QEMU gets the same geometry below.
truncate -s 16M "$img"
parted --script "$img" unit s mklabel msdos \
    mkpart primary 2048s 16383s mkpart primary 16384s 32767s set 2 boot on

# vbr <n>: 16-bit code loaded at 0000:7c00. Print "VBR of partition <n>" on port 0x3f8, then
# write 0 to port 0xf4 (QEMU exits with status 1).
vbr() {
    printf '\xfa\x31\xc0\x8e\xd8\xbe\x1a\x7c\xba\xf8\x03\xac\x84\xc0\x74\x03\xee\xeb\xf8'
    printf '\xb0\x00\xe6\xf4\xf4\xeb\xfd'
    printf '\r\nVBR of partition %s\r\n\0' "$1"
}
vbr 1 | dd of="$img" bs=512 seek=2048 iflag=fullblock conv=notrunc,sync status=none
vbr 2 | dd of="$img" bs=512 seek=16384 iflag=fullblock conv=notrunc,sync status=none

echo "== sector 0 as parted wrote it"
echo "  boot code, first 75 bytes:"
od -An -tx1 -N 75 "$img" | sed 's/^ */    /'
echo "  rest of the boot code area is zero: $(cmp -s -n $((0x1b8 - 75)) -i 75:0 "$img" /dev/zero && echo yes || echo no)"
echo "  bytes 0x1fe-0x1ff:" $(od -An -tx1 -j 510 -N 2 "$img")

boot() {
    local rc=0
    timeout 10 qemu-system-x86_64 -machine accel=kvm:tcg -m 64 -nographic -no-reboot \
        -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
        -drive file="$img",format=raw,if=none,id=d0 \
        -device ide-hd,drive=d0,cyls=256,heads=4,secs=32,bios-chs-trans=none \
        </dev/null > "$work/serial.log" 2>&1 || rc=$?
    tr -d '\r' < "$work/serial.log" | grep -E 'Booting|Boot failed|VBR' | sed 's/^/  /' || true
    case "$rc" in
        1) echo "  (the VBR wrote to port 0xf4, qemu exited)" ;;
        124) echo "  (still running after 10 s, killed)" ;;
        *) echo "  (qemu exited with status $rc)" ;;
    esac
}

flags() {
    local s=""
    for i in 0 1; do
        s+=" p$((i + 1))=$(od -An -tx1 -j $((0x1be + 16 * i)) -N 1 "$img" | tr -d ' ')"
    done
    echo "  status bytes:$s"
}

echo "== boot flag on p2"
flags
boot

sfdisk --quiet --activate "$img" 1
echo "== boot flag on p1"
flags
boot

sfdisk --quiet --activate "$img" -
echo "== no boot flag"
flags
boot

sfdisk --quiet --activate "$img" 2
printf '\0\0' | dd of="$img" bs=1 seek=510 conv=notrunc status=none
echo "== boot flag on p2, bytes 0x1fe-0x1ff zeroed"
flags
boot
