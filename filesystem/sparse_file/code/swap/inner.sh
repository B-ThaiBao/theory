#!/bin/bash
# Runs as root inside the container started by run.sh.
set -euo pipefail
export LC_ALL=C

dev=
cleanup() {
    set +e
    cd /
    if mountpoint -q /mnt/ext4; then umount /mnt/ext4; fi
    if [ -n "$dev" ]; then losetup -d "$dev"; fi
}
trap cleanup EXIT

dev=$(losetup --find --show /work/ext4.img)
case "$dev" in
    /dev/loop[0-9]*) ;;
    *) echo "unexpected device: $dev" >&2; exit 1 ;;
esac
mkdir -p /mnt/ext4
mount "$dev" /mnt/ext4
cd /mnt/ext4

# Sectors written to the loop device so far (field 7 of the block device's stat file).
written() {
    sync
    awk '{print $7}' /sys/block/"${dev#/dev/}"/stat
}

make_swap() {
    local name=$1
    shift
    local before after
    before=$(written)
    "$@"
    after=$(written)
    echo "== $name: $*"
    echo "  sectors written to ${dev#/dev/}: $((after - before))"
    echo "  $(/work/holes "$name")"
    chmod 600 "$name"
    echo "  mkswap: $(mkswap "$name" 2>&1 | grep -v UUID | tr '\n' ' ' | tr -s ' ')"
}

make_swap swap_sparse truncate -s 2G swap_sparse
make_swap swap_fallocate fallocate -l 2G swap_fallocate
make_swap swap_dd dd if=/dev/zero of=swap_dd bs=1M count=2048 status=none
