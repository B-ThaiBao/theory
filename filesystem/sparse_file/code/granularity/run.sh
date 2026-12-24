#!/bin/bash
# The same writes on four filesystems: ext4 (an image file mounted through a loop device), tmpfs,
# the filesystem that holds mktemp's directory (ZFS, 128 KiB records, lz4, on the measurement
# machine), and the container's own overlayfs root. Root comes from a privileged container, as in
# ../../../block_device/code/disk/.
# Needs Docker and g++. inner.sh only touches the loop device it creates.
set -euo pipefail
export LC_ALL=C
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

g++ -std=c++17 -O2 -static -o "$work/holes" "$here/../holes.cpp"
truncate -s 256M "$work/ext4.img"
mkfs.ext4 -q -F "$work/ext4.img"
mkdir "$work/host"

docker run --rm --privileged -v /dev:/dev -v "$here:/lab:ro" -v "$work:/work" \
    ubuntu:22.04 /lab/inner.sh
