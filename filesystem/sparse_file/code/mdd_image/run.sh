#!/bin/bash
# The MDD build image at full size (57 GiB, sparse), made the way gen_dd.sh and make_disk.sh make
# it, on three filesystems: tmpfs (4 KiB pages), ext4 (4 KiB blocks, an image file mounted in the
# container) and mktemp's directory (ZFS with 128 KiB records on the measurement machine).
# The tmpfs and ZFS images are cut with the real mdd binary (gen_dd.sh line 47) and split with
# gen_dd.sh lines 56-58; the ext4 one is mapped with ../holes.cpp inside the container.
# Needs Docker and g++, and MDD set to a built mdd binary. inner.sh only touches the loop devices
# it creates.
set -euo pipefail
export LC_ALL=C
: "${MDD:?set MDD to a built mdd binary}"
here=$(cd "$(dirname "$0")" && pwd)
gen_dd=$here/../mdd/scripts/gen_dd.sh
shm=$(mktemp -d -p /dev/shm)
tmp=$(mktemp -d)
trap 'rm -rf "$shm" "$tmp"' EXIT

g++ -std=c++17 -O2 -static -o "$tmp/holes" "$here/../holes.cpp"
truncate -s 2G "$tmp/ext4.img"
mkfs.ext4 -q -F "$tmp/ext4.img"
for d in "$shm" "$tmp"; do
    truncate --size=1 "$d/mdd-vusb.img"
    truncate --size=57G "$d/mdd-vusb.img"
    mkdir "$d/mdd-pkg.dd"
done

docker run --rm --privileged -v /dev:/dev -v "$here:/lab:ro" -v "$shm:/shm" -v "$tmp:/tmpdir" \
    ubuntu:22.04 /lab/inner.sh
# ZFS updates st_blocks when it commits a transaction group: every zfs_txg_timeout (5 s).
sync
sleep 6

# The island (first and last sector) that holds a given sector, from mdd's JSON output.
island_of() {
    local found
    found=$(tr -d '[] ' < "$1" | tr ',' '\n' | paste -d' ' - - | awk -v s="$2" '$1 <= s && s <= $2 {print "[" $1 ", " $2 "]"}')
    echo "${found:-(hole)}"
}
islands() {
    local pairs
    pairs=$(tr -d '[] ' < "$1" | tr ',' '\n' | paste -d' ' - -)
    echo "  $(echo "$pairs" | wc -l) islands, $(echo "$pairs" | awk '{s += $2 - $1 + 1} END {print s}') sectors of data"
    echo "  island with sector 0:        $(island_of "$1" 0)"
    echo "  island with sector 24000511: $(island_of "$1" 24000511)"
    echo "  island with sector 72398848: $(island_of "$1" 72398848)"
    echo "  island with sector 72398856: $(island_of "$1" 72398856)"
    echo "  largest islands: $(echo "$pairs" | awk '{print $2 - $1 + 1, $1, $2}' | sort -rn | head -3 |
        awk '{printf "[%s, %s] ", $2, $3}' | sed 's/ $//')"
}

echo "== ext4 (mapped in the container)"
islands "$tmp/ext4_islands.json"

for d in "$shm" "$tmp"; do
    img=$d/mdd-vusb.img
    echo "== $(stat -f -c %T "$d"), fundamental block size $(stat -f -c %S "$d")"
    echo "  du: $(du -h "$img" | cut -f1), apparent size: $(du -h --apparent-size "$img" | cut -f1)"
    "$MDD" FindDataWithHoles "$img" > "$d/islands.json"
    islands "$d/islands.json"

    cd "$d/mdd-pkg.dd"
    "$MDD" WriteImageWithHoles "$img"
    echo "  mdd WriteImageWithHoles: $(ls | wc -l) chunks, $(find . -type f -printf '%s\n' | awk '{s += $1} END {print s}') bytes"
    echo "  largest chunks (name: bytes, non-zero bytes, first 4 bytes):"
    for c in $(ls -S | head -3); do
        echo "    $c: $(stat -c %s "$c"), $(tr -d '\0' < "$c" | wc -c), $(head -c 4 "$c" | od -A n -t x1 | tr -s ' ')"
    done
    # gen_dd.sh lines 56-58 at their own line numbers, under its lines 5-6 (set -eE, ERR trap)
    { sed -n '1,6p' "$gen_dd"; printf '\n%.0s' $(seq 7 55); sed -n '56,58p' "$gen_dd"; } > "$d/gen_dd.sh"
    echo "  gen_dd.sh lines 56-58:"
    status=0
    (cd "$d/mdd-pkg.dd" && bash ../gen_dd.sh) > "$d/split.log" 2>&1 || status=$?
    grep -v ' copied, ' "$d/split.log" | sed 's/^/    /'
    echo "    exit status $status"
    echo "  chunks near the p1/p2 boundary:"
    for c in $(ls | sort -n | awk '$1 > 23000000 && $1 < 25000000'); do
        echo "    $c: $(stat -c %s "$c") bytes, sectors $c-$(( c + $(stat -c %s "$c") / 512 - 1 ))"
    done
    cd - >/dev/null
done

echo "== gen_dd.sh line 61: pigz -1 -p 8 < the tmpfs image"
start=$(date +%s)
bytes=$(pigz -1 -p 8 < "$shm/mdd-vusb.img" | wc -c)
echo "  $bytes bytes of gzip, $(( $(date +%s) - start )) s"
