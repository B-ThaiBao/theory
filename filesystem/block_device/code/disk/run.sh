#!/bin/bash
# Look at a disk as a block device: attach a 57 GiB sparse image that carries the MDD partition
# layout to a loop device, as root in a privileged container. These are the flags MDD's
# docker_make_creator.sh uses: --privileged for losetup, -v /dev:/dev so that the partition
# nodes the kernel creates (loopNp1...) appear inside the container.
# Needs Docker. inner.sh only writes to the loop devices it creates.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

truncate -s 57G "$work/disk.img"
sfdisk --quiet "$work/disk.img" < "$here/../layout.sfdisk"

docker run --rm --privileged -v /dev:/dev -v "$here:/lab:ro" -v "$work:/work" \
    ubuntu:22.04 /lab/inner.sh
