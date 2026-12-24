#!/bin/bash
# Runs as root inside the container started by run.sh.
set -euo pipefail
export LC_ALL=C

dev=
cleanup() {
    set +e
    if [ -n "$dev" ]; then losetup -d "$dev"; fi
    if mountpoint -q /mnt/tmpfs; then umount /mnt/tmpfs; fi
}
trap cleanup EXIT

mkdir -p /mnt/tmpfs
mount -t tmpfs tmpfs /mnt/tmpfs
img=/mnt/tmpfs/disk.img
truncate -s 64M "$img"

dev=$(losetup --find --show "$img")
case "$dev" in
    /dev/loop[0-9]*) ;;
    *) echo "unexpected device: $dev" >&2; exit 1 ;;
esac
name=${dev#/dev/}

echo "== write 8 MiB of random data at 16 MiB through the loop device"
dd if=/dev/urandom of="$dev" bs=1M seek=16 count=8 oflag=direct status=none
echo "  disk.img:  $(/work/holes "$img")"
echo "  $name:    $(/work/holes "$dev")"

echo "== blkdiscard the same 8 MiB on the loop device"
echo "  queue/discard_max_bytes = $(cat /sys/block/"$name"/queue/discard_max_bytes)"
blkdiscard -o 16M -l 8M "$dev"
echo "  disk.img:  $(/work/holes "$img")"
echo "  read back: $(dd if="$dev" bs=1M skip=16 count=8 iflag=direct status=none | tr -d '\0' | wc -c) non-zero bytes"
