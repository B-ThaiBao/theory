#!/bin/bash
# The 2 TiB limit of MBR: an entry stores the start and the size as 32-bit sector counts. Try
# msdos partitions on a 3 TiB sparse file with parted and sfdisk, then GPT on the same file.
# Needs parted, fdisk and sfdisk. No root needed.
set -euo pipefail
export LC_ALL=C
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"

table() {
    sfdisk -d "$1" 2> /dev/null | grep 'start=' | sed 's/^/  /'
}

truncate -s 3T big.img
echo "== 3 TiB = $(($(stat -c %s big.img) / 512)) sectors; 2^32 - 1 = $(((1 << 32) - 1))"

echo "== parted msdos: one partition over the whole disk"
parted --script big.img mklabel msdos mkpart primary 1MiB 100% 2>&1 | sed 's/^/  /' || true

echo "== parted msdos: p1 from 1MiB to 2TiB, then p2 from 2TiB to the end"
parted --script big.img mkpart primary 1MiB 2TiB
parted --script big.img mkpart primary 2TiB 100% 2>&1 | sed 's/^/  /' || true
table big.img

echo "== parted msdos: p1 from 1MiB to 1TiB, p2 from 1TiB to 3TiB minus 1MiB"
parted --script big.img mklabel msdos mkpart primary 1MiB 1TiB mkpart primary 1TiB 3145727MiB
table big.img
read -r s n < <(sfdisk -d big.img 2> /dev/null | awk -F'[=,]' '/img2/ { print $2, $4 }')
echo "  p2 ends at sector $((s + n - 1)), past 2^32 - 1"

echo "== fdisk on the same disk"
printf 'q\n' | fdisk big.img 2>&1 | grep 'DOS partition' | fold -s -w 96 | sed 's/^/  /'

echo "== sfdisk: a new msdos table, one partition with the default start and size"
truncate -s 3T new.img
echo ',' | sfdisk --quiet new.img 2>&1 | fold -s -w 96 | sed 's/^/  /' || true
table new.img

echo "== parted gpt: one partition over the whole disk"
parted --script big.img mklabel gpt mkpart primary 1MiB 100%
table big.img
