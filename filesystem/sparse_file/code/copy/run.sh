#!/bin/bash
# Which tools keep the holes of a file? cp, cat, tar, rsync, pigz and fallocate, on ext4 (an image
# file mounted through a loop device) as root in a privileged container. The container installs
# rsync and pigz with apt-get. Needs Docker and g++. inner.sh only touches the loop device it creates.
set -euo pipefail
export LC_ALL=C
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

g++ -std=c++17 -O2 -static -o "$work/holes" "$here/../holes.cpp"
truncate -s 1G "$work/ext4.img"
mkfs.ext4 -q -F "$work/ext4.img"

docker run --rm --privileged -v /dev:/dev -v "$here:/lab:ro" -v "$work:/work" \
    ubuntu:22.04 /lab/inner.sh
