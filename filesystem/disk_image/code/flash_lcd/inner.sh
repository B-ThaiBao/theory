#!/bin/bash
# Runs as root inside the container that run.sh keeps up. One step per call:
#   setup   install the filesystem tools
#   build   format the partitions of /work/disk.img like make_disk.sh, put a marker file in each
#   flash   write the chunks to a bigger disk like DDFlashLCD, then check the filesystems
set -euo pipefail

devs=()
cleanup() {
    for m in /mnt/p1 /mnt/p2 /mnt/p3; do
        if mountpoint -q "$m"; then umount "$m"; fi
    done
    sync
    for d in "${devs[@]}"; do losetup -d "$d"; done
}
trap cleanup EXIT

attach() {
    local dev
    dev=$(losetup --find --show --partscan "$1")
    case "$dev" in
        /dev/loop[0-9]*) ;;
        *) echo "unexpected device: $dev" >&2; exit 1 ;;
    esac
    devs+=("$dev")
}

# BLKRRPART fails with EBUSY while udev on the host still probes the partitions: retry
rescan() {
    for _ in $(seq 20); do
        blockdev --rereadpt "$1" 2> /dev/null && return 0
        sleep 0.25
    done
    blockdev --rereadpt "$1"
}

wait_node() {
    for _ in $(seq 40); do
        [ -b "$1" ] && return 0
        sleep 0.25
    done
    echo "no $1" >&2
    exit 1
}

fstype() {
    local t
    t=$(blkid -p -o value -s TYPE "$@" || true)
    echo "${t:-none}"
}

table() {
    sfdisk -d "$1" | grep '^/dev' | sed 's/^/  /'
}

u32() { od -A n -t u4 -j "$2" -N 4 "$1" | tr -d ' '; }
u64() { od -A n -t u8 -j "$2" -N 8 "$1" | tr -d ' '; }

# print a command's output indented, then its exit code
run() {
    local rc=0
    "$@" > /tmp/out 2>&1 || rc=$?
    sed 's/^/    /' /tmp/out
    echo "    exit $rc"
}

setup() {
    export DEBIAN_FRONTEND=noninteractive
    # every package needed is in main: skip the large universe index
    sed -i -E '/^deb /{/ (universe|multiverse)\b/d}' /etc/apt/sources.list
    apt-get update -qq > /dev/null
    apt-get install -y -qq --no-install-recommends ntfs-3g dosfstools fdisk jq > /dev/null 2>&1
}

build() {
    attach /work/disk.img
    local dev=${devs[0]}
    # make_disk.sh line 146 zeroes the first 16 MiB, then writes the table
    dd if=/dev/zero of="$dev" count=16384 bs=1024 status=none
    sfdisk -q "$dev" <<'EOF'
label: dos
unit: sectors
sector-size: 512

start=32768, size=753664, type=7
start=786432, size=131072, type=ef, bootable
start=917504, type=83
EOF
    rescan "$dev"
    wait_node "${dev}p3"
    # make_disk.sh lines 228-236
    mkfs.vfat -F32 "${dev}p2" > /dev/null
    # mkntfs cannot read the start of a loop partition: it warns and stores 0 as hidden sectors
    mkfs.ntfs -Ff -q -L "MetaDefender Drive" "${dev}p1" 2> /dev/null
    mkfs.ext4 -q -L persistence "${dev}p3"
    mkdir -p /mnt/p1 /mnt/p2 /mnt/p3
    ntfs-3g "${dev}p1" /mnt/p1
    mount "${dev}p2" /mnt/p2
    # noinit_itable: no background zeroing of inode tables, so the chunk list is the same each run
    mount -o noinit_itable "${dev}p3" /mnt/p3
    echo "p1 ntfs" > /mnt/p1/marker.txt
    echo "p2 fat32" > /mnt/p2/marker.txt
    echo "p3 ext4" > /mnt/p3/marker.txt
    umount /mnt/p1 /mnt/p2 /mnt/p3
    sync

    echo "== image: 2 GiB, the MDD layout scaled 1/32 (sfdisk -d)"
    table "$dev"
    local ntfs_sectors
    ntfs_sectors=$(u64 "${dev}p1" 40)
    echo "  p1 NTFS: $ntfs_sectors sectors in the volume, p1 has $(blockdev --getsz "${dev}p1")"
    echo "  sector 786431 (last of p1) starts with: $(dd if="$dev" bs=1 skip=$((786431 * 512 + 3)) count=8 status=none) (backup boot sector)"
    echo "  hidden sectors (boot sector offset 28): p1 NTFS $(u32 "${dev}p1" 28), p2 FAT32 $(u32 "${dev}p2" 28)"
}

flash() {
    local img=$1 out=$2
    local json=$img/../partition-layout-info/sfdisk.json
    local p1_size extend_to p2 p3 extend
    # DDFlashLCD::GetNtfsSize, GetNtfsExtendToSize, AdjustPartitionLayout read these
    p1_size=$(jq '.partitiontable.partitions[0].size' "$json")
    extend_to=$(jq -r '.ntfs_extend_to_size' "$json")
    p2=$(jq '.partitiontable.partitions[1].start' "$json")
    p3=$(jq '.partitiontable.partitions[2].start' "$json")
    extend=$((extend_to - p1_size))
    # DDFlash.cpp line 971 hardcodes 24000512, the start of p2
    local first_moved=786432

    attach "$out"
    local dev=${devs[-1]}
    dd if=/dev/zero of="$dev" bs=512K count=1 status=none
    local kept=0 moved=0 f name seek
    for f in "$img"/*; do
        name=${f##*/}
        [ "$name" = 0 ] && continue
        seek=$name
        if [ "$seek" -ge "$first_moved" ]; then
            seek=$((seek + extend))
            moved=$((moved + 1))
        else
            kept=$((kept + 1))
        fi
        dd if="$f" of="$dev" bs=512 seek="$seek" status=none
    done
    blockdev --flushbufs "$dev"
    dd if="$img/0" of="$dev" bs=512 status=none
    blockdev --flushbufs "$dev"
    rescan "$dev"
    wait_node "${dev}p3"
    echo "  extend = $extend_to - $p1_size = $extend sectors"
    echo "  $kept chunks at name*512, $moved chunks at (name + $extend)*512, chunk 0 last"
    echo "  table from chunk 0:"
    table "$dev"
    echo "  filesystem found in p2: $(fstype "${dev}p2"), in p3: $(fstype "${dev}p3")"

    # AdjustPartitionLayout: new starts for entries 2 and 3, entry 1 untouched
    echo "start=$((p2 + extend))" | sfdisk -q --no-reread --no-tell-kernel -N 2 "$dev"
    echo "start=$((p3 + extend))" | sfdisk -q --no-reread --no-tell-kernel -N 3 "$dev"
    # ResizeFirstPartition: Resize-Partition grows the entry and the NTFS inside it
    echo "size=$extend_to" | sfdisk -q --no-reread --no-tell-kernel -N 1 "$dev"
    rescan "$dev"
    wait_node "${dev}p3"
    echo "  ntfsresize p1:"
    ntfsresize -f -P "${dev}p1" | grep -E 'Current|New volume|chkdsk|Successfully' | sed 's/^/    /'
    echo "  table after the move and the resize:"
    table "$dev"
}

check() {
    local dev=$1
    echo "  ntfsfix -n p1:"
    run ntfsfix -n "${dev}p1"
    echo "  fsck.vfat -n p2:"
    run fsck.vfat -n "${dev}p2"
    echo "  e2fsck -fn p3:"
    run e2fsck -fn "${dev}p3"
    mkdir -p /mnt/p1 /mnt/p2 /mnt/p3
    ntfs-3g -o ro "${dev}p1" /mnt/p1
    mount -o ro "${dev}p2" /mnt/p2
    mount -o ro,noload "${dev}p3" /mnt/p3
    echo "  markers: $(cat /mnt/p1/marker.txt) | $(cat /mnt/p2/marker.txt) | $(cat /mnt/p3/marker.txt)"
    umount /mnt/p1 /mnt/p2 /mnt/p3
}

case "$1" in
    setup) setup ;;
    build) build ;;
    flash)
        echo "== flash to a 4 GiB disk like DDFlashLCD"
        flash /work/pkg/mdd-pkg.dd /work/target.img
        dev=${devs[-1]}
        echo "  p1 NTFS: $(u64 "${dev}p1" 40) sectors in the volume, p1 has $(blockdev --getsz "${dev}p1")"
        echo "  p2 FAT32: hidden sectors = $(u32 "${dev}p2" 28), p2 starts at $(cat /sys/block/"${dev#/dev/}"/"${dev#/dev/}"p2/start)"
        echo "== checks"
        check "$dev"
        echo "== control: the same flash without the split"
        flash /work/nosplit/mdd-pkg.dd /work/target_nosplit.img > /dev/null
        dev=${devs[-1]}
        echo "  fsck.vfat -n p2:"
        run fsck.vfat -n "${dev}p2"
        echo "  filesystem found at sector 786432 (old p2, now inside p1): $(fstype -O $((786432 * 512)) "$dev")"
        ;;
esac
