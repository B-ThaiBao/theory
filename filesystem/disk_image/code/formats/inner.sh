#!/bin/bash
# Runs inside the container started by run.sh: bmap and Android sparse, packed and unpacked.
set -euo pipefail
cd /work

bmaptool create -o disk.bmap disk.img 2> /dev/null
echo "== disk.bmap (bmaptool create)"
grep -E '^ *<(ImageSize|BlockSize|BlocksCount|MappedBlocksCount|ChecksumType)>' disk.bmap | sed 's/^ */  /'
grep '<Range' disk.bmap | head -n 3 | sed -E 's/chksum="(.{12}).{52}"/chksum="\1..."/; s/^ */  /'
echo "  ... $(grep -c '<Range' disk.bmap) ranges"

img2simg disk.img disk.simg
echo "== disk.simg (img2simg), chunk types"
simg_dump -v disk.simg | awk '$1 ~ /^[0-9]+$/ && NF >= 6 {print $6}' | sort | uniq -c | sed 's/^ */  /'

echo "== back to raw"
bmaptool copy --bmap disk.bmap disk.img from_bmap.img 2> /dev/null
echo "  bmap: $(cmp disk.img from_bmap.img && echo identical)"
simg2img disk.simg from_simg.img
echo "  Android sparse: $(cmp disk.img from_simg.img && echo identical)"
rm -f from_bmap.img from_simg.img
