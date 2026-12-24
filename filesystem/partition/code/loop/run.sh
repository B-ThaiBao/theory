#!/bin/bash
# The partition step of the MDD build on a loop device: attach a 57 GiB sparse file without
# --partscan (as gen_dd.sh attaches /dev/loop240), run the parted and fdisk commands of
# make_disk.sh, partprobe, then sfdisk -J and the jq filter of gen_dd.sh. Last, put ext4 in p2
# to show that the type byte is only a label. Runs as root in a privileged container, with the
# flags MDD CI uses. Needs Docker, g++ and network access for apt-get inside the container.
# inner.sh only writes to the loop device it creates.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

g++ -std=c++17 -O2 -static -o "$work/mbr" "$here/../mbr/mbr.cpp"
truncate -s 57G "$work/disk.img"

docker run --rm --privileged -v /dev:/dev -v "$here:/lab:ro" -v "$work:/work" \
    ubuntu:22.04 /lab/inner.sh
