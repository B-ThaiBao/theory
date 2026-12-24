#!/bin/bash
# dd is open + lseek + read/write. Trace it on a 57 GiB sparse image that carries the MDD
# partition layout: the same calls, with the same offsets, work on /dev/sdX. No root needed.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"

truncate -s 57G disk.img
sfdisk --quiet disk.img < "$here/../layout.sfdisk"
printf 'chunk 24000512' | dd of=chunk bs=512 conv=sync status=none

trace() {
    strace -o trace.txt -e trace=openat,dup2,lseek,read,write "$@"
    grep -E '"(disk.img|chunk|/dev/null)"|dup2|lseek|read\(0|write\(1' trace.txt
}

echo "== write the 512-byte chunk at sector 24000512"
trace dd if=chunk of=disk.img bs=512 seek=24000512 conv=notrunc status=none
echo
echo "== read sector 24000512 back"
trace dd if=disk.img of=/dev/null bs=512 skip=24000512 count=1 status=none
