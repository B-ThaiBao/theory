#!/bin/bash
# Runs as root inside the container started by run.sh. For each image: attach it to a loop
# device and repeat the partition and mkfs steps of make_disk.sh (lines 146-236), x86_64 branch.
set -euo pipefail
export LC_ALL=C

apt-get update -qq >/dev/null
apt-get install -y -qq parted udev fdisk dosfstools ntfs-3g uuid-runtime >/dev/null 2>&1

disk=
ext4_dev=
cleanup() {
    set +e
    if [ -n "$disk" ]; then losetup -d "$disk"; fi
    if mountpoint -q /mnt/ext4; then umount /mnt/ext4; fi
    if [ -n "$ext4_dev" ]; then losetup -d "$ext4_dev"; fi
}
trap cleanup EXIT

# Sets REPLY to the new loop device.
loop_attach() {
    REPLY=$(losetup --find --show "$1")
    case "$REPLY" in
        /dev/loop[0-9]*) ;;
        *) echo "unexpected device: $REPLY" >&2; exit 1 ;;
    esac
}

wait_node() {
    for _ in $(seq 60); do
        [ -b "$1" ] && return 0
        sleep 1
    done
    echo "$1 not created in time" >&2
    exit 1
}

# The third image lives on ext4: an ext4 image file, mounted through a loop device.
loop_attach /tmpdir/ext4.img
ext4_dev=$REPLY
mkdir -p /mnt/ext4
mount "$ext4_dev" /mnt/ext4
truncate --size=1 /mnt/ext4/mdd-vusb.img
truncate --size=57G /mnt/ext4/mdd-vusb.img

for img in /shm/mdd-vusb.img /tmpdir/mdd-vusb.img /mnt/ext4/mdd-vusb.img; do
    loop_attach "$img"
    disk=$REPLY
    data_size=12288
    efi_end=$((data_size + 1024))

    dd if=/dev/zero of=$disk count=16384 bs=1024 status=none
    parted --script $disk \
        mklabel msdos \
        mkpart primary fat32 16MiB ${data_size}MB \
        mkpart primary fat32 ${data_size}MB ${efi_end}MB \
        mkpart primary ext3 ${efi_end}MB 100%
    set +e
    printf 't\n1\n07\nt\n2\nEF\nt\n3\n83\na\n2\nw\n' | fdisk $disk >/dev/null 2>&1
    set -e
    partprobe $disk
    for n in 3 1 2; do wait_node ${disk}p$n; done

    mkfs.vfat -F32 ${disk}p2 >/dev/null
    dd if=/dev/zero of=${disk}p1 bs=1KB count=10 status=none
    mkfs.ntfs -Ff -L MetaDefender\ Drive ${disk}p1 >/dev/null 2>&1
    dd if=/dev/zero of=${disk}p3 bs=1KB count=10 status=none
    mkfs.ext4 -q -U "$(uuidgen --random)" -L persistence ${disk}p3

    echo "== ${img%/*}: partitions (sysfs, 512-byte sectors)"
    for p in 1 2 3; do
        s=/sys/block/${disk#/dev/}/${disk#/dev/}p$p
        echo "  p$p start=$(cat $s/start) size=$(cat $s/size)"
    done
    for s in 24000511 24000512; do
        echo "  sector $s: $(dd if=$disk bs=512 skip=$s count=1 status=none | head -c 11 | od -A n -t x1z)"
    done
    sync
    losetup -d "$disk"
    disk=
done

echo "== /mnt/ext4: du $(du -h /mnt/ext4/mdd-vusb.img | cut -f1), apparent size $(du -h --apparent-size /mnt/ext4/mdd-vusb.img | cut -f1)"
/tmpdir/holes /mnt/ext4/mdd-vusb.img | sed 's/.*data=//' > /tmpdir/ext4_islands.json
