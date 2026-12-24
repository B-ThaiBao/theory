#!/bin/bash
# A 2 GiB swap file three ways on ext4: truncate (sparse), fallocate (what MDD's create_swap.sh
# does) and dd of zeros. Counts the sectors each one writes to the disk underneath, and runs
# mkswap. It never runs swapon: swap is global, so it would land on the host.
# Root comes from a privileged container. Needs Docker and g++. inner.sh only touches the loop
# device it creates.
set -euo pipefail
export LC_ALL=C
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

g++ -std=c++17 -O2 -static -o "$work/holes" "$here/../holes.cpp"
truncate -s 5G "$work/ext4.img"
mkfs.ext4 -q -F "$work/ext4.img"

docker run --rm --privileged -v /dev:/dev -v "$here:/lab:ro" -v "$work:/work" \
    ubuntu:22.04 /lab/inner.sh
