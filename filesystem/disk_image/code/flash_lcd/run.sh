#!/bin/bash
# End to end, scaled down 1/32: build an MDD-like disk image, package it the way gen_dd.sh does,
# then flash it to a bigger disk the way DTK's DDFlashLCD does, and check the three filesystems.
#
#   real MDD (v4.4.11)               this lab
#   57 GiB image                     2 GiB image
#   p1 NTFS  32768 + 23967744        32768 + 753664
#   p2 FAT32 24000512 + 1998848      786432 + 131072
#   p3 ext4  25999360 + 93538304     917504 + 3276800
#   ntfs_extend_to_size 134217728    4194304 (2 GiB)
#   DDFlashLCD above 110 GiB         4 GiB target disk
#
# Root work (losetup, mkfs, mount, fsck) runs in one privileged ubuntu:22.04 container that stays
# up between the steps. Cutting the chunks runs on the host with the prebuilt mdd binary.
# Needs Docker. inner.sh only writes to loop devices it creates.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
mdd=${MDD:-$HOME/Projects/github/mdd-drive-root/build-vscode/Debug/mdd}
extend_to=4194304

# tmpfs keeps holes per 4 KiB page, like the ext4 that gen_dd.sh runs on in CI
work=$(mktemp -d -p /dev/shm)
box=disk_image_lab_$$
cleanup() {
    docker rm -f "$box" > /dev/null 2>&1 || true
    rm -rf "$work"
}
trap cleanup EXIT

truncate -s 2G "$work/disk.img"
truncate -s 4G "$work/target.img" "$work/target_nosplit.img"

docker run -d --name "$box" --privileged -v /dev:/dev -v "$here:/lab:ro" -v "$work:/work" \
    ubuntu:22.04 sleep infinity > /dev/null
docker exec "$box" /lab/inner.sh setup
docker exec "$box" /lab/inner.sh build

# gen_dd.sh line 47: one file per data run, named after its first sector
mkdir -p "$work/pkg/mdd-pkg.dd"
cd "$work/pkg/mdd-pkg.dd"
"$mdd" WriteImageWithHoles "$work/disk.img"
p2=786432
echo "== chunks (mdd WriteImageWithHoles): $(ls | wc -l) files, $(cat * | wc -c) bytes of 2147483648"
printf '  %-8s %10s  %s\n' name bytes "last sector"
for f in $(ls | sort -n); do
    size=$(stat -c %s "$f")
    last=$((f + size / 512 - 1))
    note=""
    if [ "$f" -lt $p2 ] && [ "$last" -ge $p2 ]; then note="  <- crosses the start of p2"; fi
    printf '  %-8s %10s  %s%s\n' "$f" "$size" "$last" "$note"
done

# gen_dd.sh lines 56-58: the chunk that starts 8 sectors before p2 holds the end of p1 and the
# start of p2 in one file; cut it at p2
cut=$((p2 - 8))
[ -f "$cut" ] || { echo "no chunk $cut" >&2; exit 1; }
cp -r "$work/pkg" "$work/nosplit"
dd if=$cut of=$p2 skip=8 status=none
dd if=$cut of=$cut.tmp count=8 status=none
mv $cut.tmp $cut
echo "== split chunk $cut at p2, like gen_dd.sh lines 56-58"
echo "  $cut $(stat -c %s $cut) bytes, $p2 $(stat -c %s $p2) bytes"

# gen_dd.sh lines 49-55
mkdir -p "$work/pkg/partition-layout-info"
sfdisk -J "$work/disk.img" > "$work/sfdisk.json"
jq --arg ntfs_size "$extend_to" \
    'del(.partitiontable.id, .partitiontable.device, .partitiontable.partitions[].node) | .ntfs_extend_to_size = $ntfs_size' \
    "$work/sfdisk.json" > "$work/pkg/partition-layout-info/sfdisk.json"
cp -r "$work/pkg/partition-layout-info" "$work/nosplit/"
echo "== partition-layout-info/sfdisk.json"
cat "$work/pkg/partition-layout-info/sfdisk.json"

docker exec "$box" /lab/inner.sh flash
