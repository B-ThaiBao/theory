#!/bin/bash
# Runs as root inside the container started by run.sh.
set -euo pipefail
export LC_ALL=C

apt-get update -qq >/dev/null
apt-get install -y -qq rsync pigz >/dev/null 2>&1

dev=
cleanup() {
    set +e
    cd /
    if mountpoint -q /mnt/tmpfs; then umount /mnt/tmpfs; fi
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

show() {
    printf '  %-24s %s\n' "$1" "$(/work/holes "$2")"
}

echo "== versions: $(cp --version | head -1), $(tar --version | head -1), $(rsync --version | head -1 | cut -d' ' -f1-4), $(pigz --version 2>&1)"

# 64 MiB: random data at 0, 16 MiB of hole, 1 MiB of written zeros, hole, random data at 32 MiB
truncate -s 64M src.img
dd if=/dev/urandom of=src.img bs=1M count=1 conv=notrunc status=none
dd if=/dev/zero of=src.img bs=1M seek=16 count=1 conv=notrunc status=none
dd if=/dev/urandom of=src.img bs=1M seek=32 count=1 conv=notrunc status=none
echo "== source"
show "src.img" src.img

echo "== cp and cat"
cp src.img auto.img
cp --sparse=always src.img always.img
cp --sparse=never src.img never.img
cat src.img > cat.img
show "cp" auto.img
show "cp --sparse=always" always.img
show "cp --sparse=never" never.img
show "cat src.img > cat.img" cat.img

echo "== tar"
tar -cf plain.tar src.img
tar -cSf sparse.tar src.img
echo "  archive sizes: tar -c $(stat -c %s plain.tar), tar -cS $(stat -c %s sparse.tar)"
mkdir x y
tar -xf plain.tar -C x
tar -xf sparse.tar -C y
show "extract tar -c" x/src.img
show "extract tar -cS" y/src.img

echo "== rsync"
rsync src.img rsync.img
rsync --sparse src.img rsync_sparse.img
show "rsync" rsync.img
show "rsync --sparse" rsync_sparse.img

echo "== pigz"
pigz -1 -c src.img > src.img.gz
echo "  src.img.gz: $(stat -c %s src.img.gz) bytes"
echo "  1 GiB of zeros through pigz -1: $(head -c 1G /dev/zero | pigz -1 | wc -c) bytes"
pigz -dc src.img.gz > unzip.img
pigz -dc src.img.gz | dd of=unzip_sparse.img bs=4K iflag=fullblock conv=sparse status=none
show "pigz -dc > file" unzip.img
show "pigz -dc | dd conv=sparse" unzip_sparse.img

echo "== fallocate"
fallocate --dig-holes never.img
show "--dig-holes (cp never)" never.img
fallocate --punch-hole --offset 32M --length 1M auto.img
show "--punch-hole 32M+1M (cp)" auto.img

echo "== cp on tmpfs, which has no FIEMAP: cp looks for zero blocks instead"
mkdir -p /mnt/tmpfs
mount -t tmpfs tmpfs /mnt/tmpfs
cp src.img /mnt/tmpfs/src.img
cp /mnt/tmpfs/src.img /mnt/tmpfs/auto.img
show "src.img on tmpfs" /mnt/tmpfs/src.img
show "cp on tmpfs" /mnt/tmpfs/auto.img
