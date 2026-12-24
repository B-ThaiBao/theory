#!/bin/bash
# Runs as root inside the container started by run.sh.
set -euo pipefail

devs=()
cleanup() {
    for d in "${devs[@]}"; do losetup -d "$d"; done
}
trap cleanup EXIT

attach() {
    local dev
    dev=$(losetup --find --show --partscan "$@")
    case "$dev" in
        /dev/loop[0-9]*) ;;
        *) echo "unexpected device: $dev" >&2; exit 1 ;;
    esac
    devs+=("$dev")
}

# BLKRRPART fails with EBUSY while any partition of the disk is open. Right after partitions
# appear, udev on the host may still hold them open to probe them, so retry for a few seconds.
rescan() {
    for _ in $(seq 20); do
        blockdev --rereadpt "$1" 2>/dev/null && return 0
        sleep 0.25
    done
    blockdev --rereadpt "$1"
}

parts() {
    local name=${1#/dev/} found=0
    for p in /sys/block/"$name"/"$name"p*; do
        [ -e "$p" ] || continue
        found=1
        printf '  %-10s start=%-10s size=%s\n' "${p##*/}" "$(cat "$p/start")" "$(cat "$p/size")"
    done
    [ "$found" = 1 ] || echo "  (no partitions)"
}

attach /work/disk.img
dev=${devs[0]}
name=${dev#/dev/}

echo "== device file"
ls -l "$dev" | awk '{print "  " $1, $3, $4, $5, $6, $NF}'

echo "== sizes"
echo "  queue/logical_block_size  = $(cat /sys/block/"$name"/queue/logical_block_size)"
echo "  queue/physical_block_size = $(cat /sys/block/"$name"/queue/physical_block_size)"
echo "  size (sysfs)              = $(cat /sys/block/"$name"/size)"
echo "  blockdev --getss --getpbsz --getsz --getsize64 =" $(blockdev --getss --getpbsz --getsz --getsize64 "$dev")

echo "== partitions, as the kernel sees them (sysfs, 512-byte units)"
parts "$dev"

echo "== write 512 bytes at offset 0 of ${name}p2, then read sector 24000512 of $name"
printf 'written through %sp2' "$name" | dd of="${dev}p2" bs=512 conv=sync oflag=direct status=none
echo "  $(dd if="$dev" bs=512 skip=24000512 count=1 iflag=direct status=none | tr -d '\0')"

echo "== zero sector 0 (the MBR) with a raw write"
dd if="$dev" of=/work/mbr.bin bs=512 count=1 status=none
dd if=/dev/zero of="$dev" bs=512 count=1 oflag=direct status=none
echo "  sysfs right after the write:"
parts "$dev"
rescan "$dev"
echo "  after blockdev --rereadpt:"
parts "$dev"
dd if=/work/mbr.bin of="$dev" bs=512 count=1 oflag=direct status=none
rescan "$dev"
echo "  MBR written back, after blockdev --rereadpt:"
parts "$dev"

echo "== blockdev --rereadpt while ${name}p2 is open"
exec 3<"${dev}p2"
sleep 2
blockdev --rereadpt "$dev" 2>&1 | sed 's/^/  /' || true
exec 3<&-
rescan "$dev" && echo "  ${name}p2 closed: blockdev --rereadpt succeeds"

echo "== the same image on a loop device with 4096-byte logical sectors"
attach --sector-size 4096 /work/disk.img
dev4k=${devs[1]}
name4k=${dev4k#/dev/}
echo "  queue/logical_block_size  = $(cat /sys/block/"$name4k"/queue/logical_block_size)"
echo "  queue/physical_block_size = $(cat /sys/block/"$name4k"/queue/physical_block_size)"
echo "  size (sysfs)              = $(cat /sys/block/"$name4k"/size)"
echo "  blockdev --getss --getpbsz --getsz --getsize64 =" $(blockdev --getss --getpbsz --getsz --getsize64 "$dev4k")
echo "  partitions found by --partscan:"
parts "$dev4k"
# That scan still read the LBAs as 512-byte sectors: losetup set the sector size after it.
# Rescan now that the device reports 4096-byte sectors.
rescan "$dev4k"
echo "  partitions after blockdev --rereadpt:"
parts "$dev4k"
echo "  kernel log:"
dmesg | grep -E "$name4k: p[0-9]" | tail -n 4 | sed -E 's/^\[[ 0-9.]+\] */  /'

echo "== a loop device attached without --partscan, like /dev/loop240 in gen_dd.sh"
dev_np=$(losetup --find --show /work/disk.img)
case "$dev_np" in
    /dev/loop[0-9]*) devs+=("$dev_np") ;;
    *) echo "unexpected device: $dev_np" >&2; exit 1 ;;
esac
parts "$dev_np"
blockdev --rereadpt "$dev_np" 2>&1 | sed 's/^/  /' || true
partx --add "$dev_np"
echo "  after partx --add (ioctl BLKPG, one partition at a time):"
parts "$dev_np"
