#!/bin/bash
# A sparse file behind a loop device: the file has holes, the block device has none, and a
# discard sent to the loop device punches holes in the file. Root comes from a privileged
# container. Needs Docker and g++. inner.sh only touches the loop device it creates.
set -euo pipefail
export LC_ALL=C
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

g++ -std=c++17 -O2 -static -o "$work/holes" "$here/../holes.cpp"

docker run --rm --privileged -v /dev:/dev -v "$here:/lab:ro" -v "$work:/work" \
    ubuntu:22.04 /lab/inner.sh
