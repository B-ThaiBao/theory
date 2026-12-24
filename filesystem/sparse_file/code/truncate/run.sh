#!/bin/bash
# gen_dd.sh starts the build image with "truncate --size=1" and then "truncate --size=57G".
# Compare that with a single "truncate --size=57G" on an image left by an earlier run.
# Works in tmpfs (4 KiB pages). Needs g++. Set MDD to a built mdd binary to cut chunks with it.
set -euo pipefail
export LC_ALL=C
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$work"' EXIT
cd "$work"
g++ -std=c++17 -O2 -o holes "$here/../holes.cpp"

# An image left by an earlier run: 1 MiB of data at 0, 1 GiB, 30 GiB and 50 GiB.
old_image() {
    truncate --size=57G "$1"
    for gib in 0 1 30 50; do
        dd if=/dev/urandom of="$1" bs=1M count=1 seek=$((gib * 1024)) conv=notrunc status=none
    done
}

chunks() {
    mkdir "$1.chunks"
    (cd "$1.chunks" && "$MDD" WriteImageWithHoles "../$1")
    echo "  mdd WriteImageWithHoles: $(ls "$1.chunks" | sort -n | while read -r c; do
        printf '%s(%s) ' "$c" "$(stat -c %s "$1.chunks/$c")"; done | sed 's/ $//')"
}

echo "== the old image"
old_image a.img
echo "  $(./holes a.img)"

echo "== truncate --size=57G"
truncate --size=57G a.img
echo "  $(./holes a.img)"
if [ -n "${MDD:-}" ]; then chunks a.img; fi

echo "== truncate --size=1, then truncate --size=57G"
old_image b.img
truncate --size=1 b.img
echo "  after --size=1:   $(./holes b.img)"
truncate --size=57G b.img
echo "  after --size=57G: $(./holes b.img)"
if [ -n "${MDD:-}" ]; then chunks b.img; fi

echo "== no image yet: truncate --size=1, then truncate --size=57G"
truncate --size=1 c.img
truncate --size=57G c.img
echo "  $(./holes c.img)"
