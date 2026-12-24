#!/bin/bash
# Which reads does a block device accept? Build align.cpp, then run it as root in a privileged
# container against two loop devices on the same file: 512-byte and 4096-byte logical sectors.
# Needs Docker and g++. inner.sh only touches the loop devices it creates.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

g++ -std=c++17 -O2 -static -o "$work/align" "$here/align.cpp"
truncate -s 64M "$work/disk.img"

docker run --rm --privileged -v /dev:/dev -v "$here:/lab:ro" -v "$work:/work" \
    ubuntu:22.04 /lab/inner.sh
