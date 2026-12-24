#!/bin/bash
# Runs as root inside the container started by run.sh.
set -euo pipefail

devs=()
cleanup() {
    for d in "${devs[@]}"; do losetup -d "$d"; done
}
trap cleanup EXIT

attach() {
    local dev
    dev=$(losetup --find --show "$@")
    case "$dev" in
        /dev/loop[0-9]*) ;;
        *) echo "unexpected device: $dev" >&2; exit 1 ;;
    esac
    devs+=("$dev")
}

attach /work/disk.img
attach --sector-size 4096 /work/disk.img

for dev in "${devs[@]}"; do
    q=/sys/block/${dev#/dev/}/queue
    echo "== O_DIRECT on $dev, logical sector $(blockdev --getss "$dev") bytes, queue/dma_alignment $(cat "$q/dma_alignment")"
    /work/align "$dev"
done
echo "== buffered (no O_DIRECT) on ${devs[1]}, logical sector 4096 bytes"
/work/align "${devs[1]}" buffered
