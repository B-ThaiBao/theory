#!/bin/bash
# Runs as root inside the container started by run.sh.
set -euo pipefail
export LC_ALL=C

dev=
cleanup() {
    set +e
    if mountpoint -q /mnt/ext4; then umount /mnt/ext4; fi
    if mountpoint -q /mnt/tmpfs; then umount /mnt/tmpfs; fi
    if [ -n "$dev" ]; then losetup -d "$dev"; fi
}
trap cleanup EXIT

dev=$(losetup --find --show /work/ext4.img)
case "$dev" in
    /dev/loop[0-9]*) ;;
    *) echo "unexpected device: $dev" >&2; exit 1 ;;
esac
mkdir -p /mnt/ext4 /mnt/tmpfs
mount "$dev" /mnt/ext4
mount -t tmpfs tmpfs /mnt/tmpfs
# /root is the container's own writable layer (overlayfs), where CI keeps ~/mdd-vusb
dirs=(/mnt/ext4 /mnt/tmpfs /work/host /root)
files=(bytes zeros prealloc random text)

for dir in "${dirs[@]}"; do
    # five 1-byte writes, at sectors 0, 16, 40, 48 and 80
    truncate -s 4M "$dir/bytes"
    for off in 0 8192 20480 24576 40960; do
        printf 'x' | dd of="$dir/bytes" bs=1 seek=$off conv=notrunc status=none
    done
    # 64 KiB of zeros written at 1 MiB
    truncate -s 4M "$dir/zeros"
    dd if=/dev/zero of="$dir/zeros" bs=64K seek=16 count=1 conv=notrunc status=none
    # 64 KiB preallocated at 2 MiB, nothing written
    truncate -s 4M "$dir/prealloc"
    fallocate -o 2M -l 64K "$dir/prealloc"
    # 64 MiB that does not compress, and 64 MiB that compresses well
    head -c 64M /dev/urandom > "$dir/random"
    head -c 64M <(yes 'MetaDefender Drive') > "$dir/text"
    for f in "${files[@]}"; do
        echo "$(stat -c %b "$dir/$f")" > "/tmp/${dir//\//_}_$f"
    done
done

# ZFS updates st_blocks when it commits a transaction group: every zfs_txg_timeout (5 s).
sync
sleep 6

for dir in "${dirs[@]}"; do
    echo "== $(stat -f -c %T "$dir"), fundamental block size $(stat -f -c %S "$dir")"
    for f in "${files[@]}"; do
        printf '  %-9s st_blocks right after writing=%-7s %s\n' "$f" "$(cat "/tmp/${dir//\//_}_$f")" \
            "$(/work/holes "$dir/$f")"
    done
done

echo "== filefrag -v on ext4 (FIEMAP): logical blocks of 4 KiB, length, flags"
for f in zeros prealloc; do
    printf '  %-9s %s\n' "$f" "$(filefrag -v "/mnt/ext4/$f" | awk '/^ *[0-9]+:/ {gsub(":", ""); print "blocks", $2 $3, "length", $6, "flags", $NF}')"
done
