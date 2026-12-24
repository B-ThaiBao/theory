#!/bin/bash
# The MDD layout as GPT instead of MBR, on a 57 GiB sparse file: the protective MBR at LBA 0, the
# primary header at LBA 1, the backup header at the last LBA. Then turn the disk back into an
# msdos disk in three ways and see which GPT headers are left. Needs g++, parted and sfdisk.
# No root needed.
set -euo pipefail
export LC_ALL=C
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
g++ -std=c++17 -O2 -o mbr "$here/../mbr/mbr.cpp"
g++ -std=c++17 -O2 -o gpt "$here/gpt.cpp"

truncate -s 57G gpt.img
parted --script gpt.img \
    mklabel gpt \
    mkpart primary fat32 16MiB 12288MB \
    mkpart primary fat32 12288MB 13312MB \
    mkpart primary ext3 13312MB 100% \
    set 2 esp on
echo "== LBA 0, the protective MBR"
./mbr gpt.img
echo "== LBA 1 and the last LBA"
./gpt gpt.img
echo "== sfdisk -d"
sfdisk -d gpt.img

last=$(($(stat -c %s gpt.img) / 512 - 1))
header_at() {
    if [ "$(dd if="$1" bs=512 skip="$2" count=1 status=none | head -c 8 | tr -d '\0')" = "EFI PART" ]; then
        echo "EFI PART"
    else
        echo "(none)"
    fi
}
cp --sparse=always gpt.img wipe.img
dd if=/dev/zero of=wipe.img count=16384 bs=1024 conv=notrunc status=none
cp --sparse=always gpt.img parted.img
parted --script parted.img mklabel msdos
cp --sparse=always gpt.img sfdisk.img
echo 'label: dos' | sfdisk --quiet sfdisk.img
echo "== back to msdos: GPT headers left at LBA 1 and at the last LBA ($last)"
for f in wipe parted sfdisk; do
    printf '  %-7s LBA 1: %-9s last LBA: %-9s blkid PTTYPE: %s\n' "$f" "$(header_at $f.img 1)" \
        "$(header_at $f.img $last)" "$(blkid -p -o value -s PTTYPE $f.img || echo '(none)')"
done
