#!/bin/bash
# Runs as root inside the container started by run.sh.
set -euo pipefail

dev=$(losetup --find --show /work/fs.img)
case "$dev" in
    /dev/loop[0-9]*) ;;
    *) echo "unexpected device: $dev" >&2; exit 1 ;;
esac
mnt=/mnt/demo
cleanup() {
    umount "$mnt" 2>/dev/null || true
    losetup -d "$dev"
}
trap cleanup EXIT

mkfs.ext4 -q -b 4096 "$dev"
mkdir -p "$mnt"
mount "$dev" "$mnt"
head -c 4096 /dev/zero | tr '\0' 'A' > "$mnt/file"
sync
block=$(filefrag -v "$mnt/file" | awk '$1 == "0:" { sub(/\.\./, "", $4); print $4 }')
echo "== $mnt/file holds 4096 x 'A', in filesystem block $block (byte $((block * 4096)) of $dev)"

echo "== open $dev while it is mounted"
/work/excl "$dev"

echo "== overwrite that block with 'B' through $dev (O_DIRECT, bypasses the page cache)"
head -c 4096 /dev/zero | tr '\0' 'B' | dd of="$dev" bs=4096 seek="$block" oflag=direct conv=notrunc status=none
echo "  read through the mounted filesystem: $(head -c 8 "$mnt/file")"
umount "$mnt"
mount "$dev" "$mnt"
echo "  after umount and mount again:        $(head -c 8 "$mnt/file")"
