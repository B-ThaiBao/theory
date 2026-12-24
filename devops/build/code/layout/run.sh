#!/usr/bin/env bash
# Rebuild partition-layout-info/sfdisk.json the way gen_dd.sh does, on a 57 GiB
# sparse file (no root needed), then compute where DTK's DDFlashLCD puts p2 and p3
# on a drive larger than 110 GiB. Needs parted, fdisk, sfdisk, jq.
set -euo pipefail

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"

# gen_dd.sh: truncate --size=57G, then make_disk.sh --data_size_mb=12288 --efi_size_mb=1024
truncate -s 57G disk.img
parted --script disk.img mklabel msdos \
    mkpart primary fat32 16MiB 12288MB \
    mkpart primary fat32 12288MB 13312MB \
    mkpart primary ext3 13312MB 100%

# make_disk.sh: types 07 (NTFS), EF (EFI), 83 (Linux), boot flag on p2
fdisk disk.img > /dev/null 2>&1 <<EOF || true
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

# gen_dd.sh: sfdisk -J, drop id/device/node, add ntfs_extend_to_size (sectors)
sfdisk -J disk.img | jq --arg ntfs_size 134217728 \
    'del(.partitiontable.id, .partitiontable.device, .partitiontable.partitions[].node) | .ntfs_extend_to_size = $ntfs_size' \
    > sfdisk.json
echo "== sfdisk.json"
jq -c '.partitiontable | {"label": .label, "unit": .unit, "sectorsize": .sectorsize}' sfdisk.json
jq -c '.partitiontable.partitions[]' sfdisk.json
jq -c '{ntfs_extend_to_size}' sfdisk.json

# DDFlashLCD: extend = ntfs_extend_to_size - p1.size; chunks and partitions
# at or after sector 24000512 move by extend sectors
python3 - sfdisk.json <<'EOF'
import json, sys
j = json.load(open(sys.argv[1]))
p = j["partitiontable"]["partitions"]
to = int(j["ntfs_extend_to_size"])
ext = to - p[0]["size"]
gib = lambda s: s * 512 / 2**30
print("== DDFlashLCD layout (drive above 110 GiB)")
print(f"  p1 size     {p[0]['size']:>10} -> {to:>10} sectors ({gib(p[0]['size']):.2f} -> {gib(to):.2f} GiB)")
print(f"  extend by   {ext:>10} sectors ({gib(ext):.2f} GiB)")
for i in (1, 2):
    print(f"  p{i+1} start    {p[i]['start']:>10} -> {p[i]['start'] + ext:>10}")
end = p[2]["start"] + ext + p[2]["size"]
print(f"  p3 end      {p[2]['start'] + p[2]['size']:>10} -> {end:>10} sectors ({gib(p[2]['start'] + p[2]['size']):.2f} -> {gib(end):.2f} GiB)")
print(f"  110 GiB     {110 * 2**30 // 512:>10} sectors (DTK threshold)")
EOF
