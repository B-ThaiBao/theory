#!/bin/bash
# One sparse disk image, packed six ways: raw, gzip (gen_dd.sh line 61), MDD chunks, bmap,
# Android sparse, qcow2 and VHD. The host runs mdd, pigz and qemu-img while an ubuntu:22.04
# container installs bmaptool and img2simg (universe), then the container packs and unpacks.
# No root, no loop device.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
mdd=${MDD:-$HOME/Projects/github/mdd-drive-root/build-vscode/Debug/mdd}
work=$(mktemp -d -p /dev/shm)
box=disk_image_formats_$$
cleanup() {
    docker rm -f "$box" > /dev/null 2>&1 || true
    rm -rf "$work"
}
trap cleanup EXIT

docker run -d --name "$box" -v "$here:/lab:ro" -v "$work:/work" ubuntu:22.04 bash -c '
    export DEBIAN_FRONTEND=noninteractive
    apt-get update -qq > /dev/null
    apt-get install -y -qq --no-install-recommends bmap-tools android-sdk-libsparse-utils > /dev/null 2>&1
    touch /ready
    sleep infinity' > /dev/null

cd "$work"
# a 2 GiB ext4 image with a 16 MiB file of random bytes, plus 8 MiB of zeros written with dd
# into free space, as make_disk.sh does with the first 16 MiB: allocated, but all zero
mkdir files
head -c 16M /dev/urandom > files/random.bin
mkfs.ext4 -q -F -d files disk.img 2G > /dev/null
rm -r files
dd if=/dev/zero of=disk.img bs=1M seek=1536 count=8 conv=notrunc status=none

mkdir chunks
(cd chunks && "$mdd" WriteImageWithHoles "$work/disk.img")
pigz -1 -p 8 < disk.img > disk.img.gz
tar -czf chunks.tgz chunks
qemu-img convert -O qcow2 disk.img disk.qcow2
qemu-img convert -O vpc -o subformat=dynamic,force_size=on disk.img disk.vhd

docker exec "$box" bash -c 'while [ ! -f /ready ]; do sleep 1; done'
docker exec "$box" /lab/inner.sh

row() { printf '  %-30s %12s %12s\n' "$1" "$2" "$3"; }
echo "== the same image, six ways (bytes)"
row format "file size" "on disk"
row "raw image" "$(stat -c %s disk.img)" "$(du -B1 disk.img | cut -f1)"
row "raw, pigz -1 (gen_dd.sh)" "$(stat -c %s disk.img.gz)" "$(du -B1 disk.img.gz | cut -f1)"
row "MDD chunks ($(ls chunks | wc -l) files)" "$(cat chunks/* | wc -c)" "$(du -B1 -s chunks | cut -f1)"
row "MDD chunks, tar -czf" "$(stat -c %s chunks.tgz)" "$(du -B1 chunks.tgz | cut -f1)"
row "bmap (XML, beside the image)" "$(stat -c %s disk.bmap)" "$(du -B1 disk.bmap | cut -f1)"
row "Android sparse (img2simg)" "$(stat -c %s disk.simg)" "$(du -B1 disk.simg | cut -f1)"
row "qcow2" "$(stat -c %s disk.qcow2)" "$(du -B1 disk.qcow2 | cut -f1)"
row "VHD dynamic" "$(stat -c %s disk.vhd)" "$(du -B1 disk.vhd | cut -f1)"
echo "== back to raw"
echo "  qcow2: $(qemu-img compare disk.img disk.qcow2)"
echo "  VHD: $(qemu-img compare -f raw -F vpc disk.img disk.vhd)"
