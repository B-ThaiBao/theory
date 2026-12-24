#!/bin/bash
# A 57 GiB sparse file, the size of the MDD build image. Works in tmpfs (/dev/shm), which hands
# out 4 KiB pages: the same granularity as ext4 with 4 KiB blocks (see ../granularity/).
# Needs g++ and strace. Set MDD to a built mdd binary to also run mdd FindDataWithHoles.
set -euo pipefail
export LC_ALL=C
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$work"' EXIT
cd "$work"
g++ -std=c++17 -O2 -o holes "$here/../holes.cpp"

sizes() {
    echo "  ls -lsh (allocated, size): $(ls -lsh disk.img | awk '{print $1, $6}')"
    echo "  du -h: $(du -h disk.img | cut -f1)   du -h --apparent-size: $(du -h --apparent-size disk.img | cut -f1)"
    echo "  stat: $(stat -c 'size=%s blocks=%b block_unit=%B' disk.img)"
    echo "  holes: $(./holes disk.img)"
}

echo "== truncate -s 57G disk.img"
truncate -s 57G disk.img
sizes

echo "== read the first GiB (all of it is a hole)"
head -c 1G disk.img | od -A d -t x1 | sed 's/^/  /'

echo "== write one byte at offset 1 GiB"
printf 'x' | dd of=disk.img bs=1 seek=1073741824 conv=notrunc status=none
sizes

if [ -n "${MDD:-}" ]; then
    echo "== mdd FindDataWithHoles disk.img"
    strace -o trace.txt -e trace=lseek "$MDD" FindDataWithHoles disk.img | sed 's/^/  /'
    grep -E 'SEEK_(END|DATA|HOLE)' trace.txt | sed 's/^/  /'
fi

if [ -n "${MDD:-}" ]; then
    echo "== the pattern of ../granularity/ (writes at sectors 0, 16, 40, 48, 80), cut into chunks"
    truncate -s 4M pattern.img
    for off in 0 8192 20480 24576 40960; do
        printf 'x' | dd of=pattern.img bs=1 seek=$off conv=notrunc status=none
    done
    echo "  mdd FindDataWithHoles: $("$MDD" FindDataWithHoles pattern.img)"
    mkdir chunks
    (cd chunks && "$MDD" WriteImageWithHoles ../pattern.img)
    echo "  mdd WriteImageWithHoles: $(ls chunks | sort -n | while read -r c; do
        printf '%s(%s) ' "$c" "$(stat -c %s "chunks/$c")"; done | sed 's/ $//')"
fi
