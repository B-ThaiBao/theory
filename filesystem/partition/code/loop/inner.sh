#!/bin/bash
# Runs as root inside the container started by run.sh.
set -euo pipefail
export LC_ALL=C DEBIAN_FRONTEND=noninteractive
apt-get update -qq > /dev/null
apt-get install -y -qq parted fdisk jq udev > /dev/null 2>&1
echo "== $(parted --version | sed -n 1p), $(fdisk --version)"

# No --partscan, like "losetup $2 $mdd_img" in gen_dd.sh.
disk=$(losetup --find --show /work/disk.img)
case "$disk" in
    /dev/loop[0-9]*) ;;
    *) echo "unexpected device: $disk" >&2; exit 1 ;;
esac
mnt=/mnt/p2
trap 'umount "$mnt" 2> /dev/null || true; losetup -d "$disk"' EXIT
name=${disk#/dev/}

parts() {
    local found=0
    for p in /sys/block/"$name"/"$name"p*; do
        [ -e "$p" ] || continue
        found=1
        printf '  %-10s start=%-10s size=%s\n' "${p##*/}" "$(cat "$p/start")" "$(cat "$p/size")"
    done
    [ "$found" = 1 ] || echo "  (no partitions)"
}

# make_disk.sh lines 145-151, with the sizes gen_dd.sh passes.
data_size=12288
efi_end=$((data_size + 1024))
os_end=100%
gap_start=16MiB
dd if=/dev/zero of=$disk count=16384 bs=1024 status=none
parted --script $disk \
    mklabel msdos \
    mkpart primary fat32 ${gap_start} ${data_size}MB \
    mkpart primary fat32 ${data_size}MB ${efi_end}MB \
    mkpart primary ext3 ${efi_end}MB ${os_end}
echo "== partitions the kernel knows after parted"
parts

# make_disk.sh lines 153-169 and 186.
set +e
fdisk $disk << EOF > /work/fdisk.log 2>&1
t
1
07
t
2
EF
t
3
83
a
2
w
EOF
rc=$?
set -e
echo "== fdisk on $disk: exit status $rc, last lines of its output"
grep -v '^$' /work/fdisk.log | tail -n 4 | sed 's/^Command (m for help): //; s/^/  /'

echo "== partitions the kernel knows after partprobe (make_disk.sh line 189)"
partprobe $disk
parts

echo "== sector 0, written through the loop device"
/work/mbr $disk
echo "  entry 2 as raw bytes (462-477):$(od -An -tx1 -j 462 -N 16 $disk)"

echo "== gen_dd.sh lines 50-55"
sfdisk -J $disk > /work/sfdisk.json
echo "  removed by the filter: $(jq -c '{id: .partitiontable.id, device: .partitiontable.device, node: [.partitiontable.partitions[].node]}' /work/sfdisk.json)"
ntfs_extend_size=134217728
jq --arg ntfs_size "$ntfs_extend_size" \
    'del(.partitiontable.id, .partitiontable.device, .partitiontable.partitions[].node) | .ntfs_extend_to_size = $ntfs_size' \
    /work/sfdisk.json

echo "== how libblkid names partition 1"
blkid -p -o export ${disk}p1 | grep -E '^PART_ENTRY_(SCHEME|UUID|TYPE|NUMBER|OFFSET)' | sed 's/^/  /'

echo "== the type byte is a label: ext4 inside p2, whose type is ef"
mkfs.ext4 -q -F ${disk}p2
blkid -p -o export ${disk}p2 | grep -E '^(TYPE|PART_ENTRY_TYPE)=' | sed 's/^/  /'
mkdir -p "$mnt"
mount ${disk}p2 "$mnt"
findmnt -n -o SOURCE,FSTYPE "$mnt" | sed 's/^/  mounted: /'
umount "$mnt"
