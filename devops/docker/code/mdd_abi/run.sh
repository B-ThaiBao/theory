#!/bin/bash
# The glibc that the MDD binaries need, and the glibc of the drive's OS. Reads the product .deb
# built in opswat-ubuntu:22.04 and the drive's squashfs at two fs commits: the one umbrella
# commit 676c9979 pins (OPD 3.4) and an older one (OPD 3.3). Read-only, builds nothing.
# Usage: run.sh <mdd-drive-root checkout> [product .deb]
# Needs the squashfs objects in the local git-lfs cache, dpkg-deb, objdump and unsquashfs.
set -euo pipefail
root=$(cd "$1" && pwd)
deb=${2:-$(ls -v "$root"/build-x64/Release/ometadefender-drive-*-Linux.deb | tail -n 1)}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
dir=opt/ometadefender-drive
bins="mdd mdproxy wsclient mdklicense mdd-engine-launch"

echo "== $(basename "$deb")"
dpkg-deb --fsys-tarfile "$deb" | tar -x -C "$work" $(for b in $bins; do echo "./$dir/$b"; done)
for b in $bins; do
    top=$(objdump -T "$work/$dir/$b" 2> /dev/null | grep -o 'GLIBC_[0-9.]*' | sort -u -V | tail -n 1 || true)
    printf '  %-18s needs up to %s\n' "$b" "${top:-nothing, linked statically}"
done
mdd=$work/$dir/mdd
echo "  mdd symbols at GLIBC_2.34: $(objdump -T "$mdd" | awk '/\(GLIBC_2\.34\)/ {print $NF}' | sort -u | paste -sd ' ' -)"
needed=$(objdump -p "$mdd" | awk '$1 == "NEEDED" {print $2}')
echo "  mdd NEEDED: $(echo $needed)"

pinned=$(git -C "$root" ls-tree 676c9979 fs | awk '{print substr($3, 1, 8)}')
lfs=$(git -C "$root/fs" rev-parse --path-format=absolute --git-path lfs/objects)
for c in 9c714a68 "$pinned"; do
    name=$(git -C "$root/fs" ls-tree --name-only "$c" os/live/ | grep -E 'filesystem(-x86_64)?\.squashfs$')
    oid=$(git -C "$root/fs" cat-file blob "$c:$name" | awk '/^oid/ {sub("sha256:", "", $2); print $2}')
    sq=$lfs/${oid:0:2}/${oid:2:2}/$oid
    echo "== drive OS in fs $c ($name)"
    if [ ! -f "$sq" ]; then
        echo "  not in the local LFS cache"
        continue
    fi
    echo "  $(unsquashfs -cat "$sq" etc/os-release | sed -n 's/^PRETTY_NAME="\(.*\)"/\1/p'), OPD $(unsquashfs -cat "$sq" etc/opd_version | awk '{print $1}')"
    unsquashfs -cat "$sq" var/lib/dpkg/status |
        awk '/^Package: / {p = $2} /^Version: / && (p == "libc6" || p == "libstdc++6") {print "  " p " " $2}'
    missing=""
    for so in $needed; do
        unsquashfs -l "$sq" "usr/lib/x86_64-linux-gnu/$so" 2> /dev/null | grep -q -F "$so" || missing="$missing $so"
    done
    echo "  libraries mdd needs that this OS lacks:${missing:- none}"
done
