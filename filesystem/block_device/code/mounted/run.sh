#!/bin/bash
# Write under a mounted filesystem: build excl.cpp, then, as root in a privileged container,
# mount an ext4 image through a loop device and overwrite one file's data block through the
# device. Needs Docker and g++. inner.sh only touches the loop device it creates.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

g++ -std=c++17 -O2 -static -o "$work/excl" "$here/excl.cpp"
truncate -s 64M "$work/fs.img"

docker run --rm --privileged -v /dev:/dev -v "$here:/lab:ro" -v "$work:/work" \
    ubuntu:22.04 /lab/inner.sh
