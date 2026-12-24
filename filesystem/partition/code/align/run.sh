#!/bin/bash
# Where parted puts the start of a partition. With SI units (MB) it may move the start by up to
# half a unit to reach a 1 MiB boundary; IEC units (MiB) and sectors (s) are taken as given.
# Then align-check, the default start of sfdisk, and p1 of make_disk.sh before and after the
# 16 MiB gap. Needs parted and sfdisk. No root needed.
set -euo pipefail
export LC_ALL=C
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"

start_of() {
    sfdisk -d "$1" | awk -F'start= *' '/start=/ { split($2, a, ","); print a[1]; exit }'
}

echo "== parted mkpart primary <start> 20GiB, on an empty 57 GiB msdos disk"
printf '  %-8s %-9s %-12s %s\n' start sector bytes MiB
for v in 1MB 1MiB 8MB 16MB 16MiB 12288MB 12GiB 63s; do
    truncate -s 57G t.img
    msg=$(parted --script t.img mklabel msdos mkpart primary "$v" 20GiB 2>&1 || true)
    s=$(start_of t.img)
    printf '  %-8s %-9s %-12s %s\n' "$v" "$s" $((s * 512)) "$(awk -v s="$s" 'BEGIN { printf "%.2f", s * 512 / 1048576 }')"
    if [ -n "$msg" ]; then echo "    $msg"; fi
    rm t.img
done

echo "== parted align-check optimal (no output in script mode, only the exit status)"
truncate -s 57G a.img
parted --script a.img mklabel msdos mkpart primary 63s 1GiB mkpart primary 1GiB 2GiB 2> /dev/null
for n in 1 2; do
    if parted --script a.img align-check optimal $n; then r=aligned; else r="not aligned"; fi
    echo "  partition $n, start $(sfdisk -d a.img | awk -v n=$n -F'start= *' '/start=/ && ++i == n { split($2, a, ","); print a[1] }'): $r"
done

echo "== sfdisk with no start given"
truncate -s 57G s.img
echo ',1GiB' | sfdisk --quiet s.img
echo "  start $(start_of s.img)"

echo "== p1 of make_disk.sh: before the gap (8MB) and now (16MiB)"
for v in 8MB 16MiB; do
    truncate -s 57G m.img
    parted --script m.img \
        mklabel msdos \
        mkpart primary fat32 $v 12288MB \
        mkpart primary fat32 12288MB 13312MB \
        mkpart primary ext3 13312MB 100%
    echo "  $v: p1 starts at sector $(start_of m.img)"
    rm m.img
done
