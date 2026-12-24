#!/bin/bash
# The root filesystem the drive boots, read out of the squashfs the image is built from: its
# Ubuntu and dpkg, the absence of any MDD package, the OPD scripts that start the product, stage
# an upgrade and wipe /os/rw, and how the OS debs that ship inside the MDD package compare with
# the versions already in the image. Read-only; builds nothing.
# Usage: run.sh <mdd-drive-root>   (fs/ checked out with its Git LFS files)
set -euo pipefail
root=$(cd "$1" && pwd)
sq=$root/fs/os/live/filesystem-x86_64.squashfs
status=$(mktemp)
trap 'rm -f "$status"' EXIT
unsquashfs -cat "$sq" var/lib/dpkg/status > "$status"

version_of() {
    awk -v p="$1" '$0 == "Package: " p {f = 1} f && /^Version:/ {print $2; exit} /^$/ {f = 0}' "$status"
}
show() {
    local file=$1 first=$2 last=$3
    unsquashfs -cat "$sq" "$file" | awk -v n="${file##*/}" -v a="$first" -v b="$last" \
        'NR >= a && NR <= b {printf "  %-22s %3d  %s\n", n, NR, $0}' | expand -t 4
}

echo "== image"
echo "  os          $(unsquashfs -cat "$sq" usr/lib/os-release | sed -n 's/^PRETTY_NAME="\(.*\)"/\1/p')"
echo "  dpkg        $(version_of dpkg)"
echo "  live-boot   $(version_of live-boot)"
echo "  packages    $(grep -c '^Package: ' "$status") in var/lib/dpkg/status"
echo "  MDD, Core   $(grep -c -E '^Package: (ometadefender|ometascan)' "$status") entries"
echo "  /opt        $(unsquashfs -l "$sq" opt | grep -c '^squashfs-root/opt/') entries"

echo "== OPD runs the product's startup script"
show scripts/opd-scripts/startup 229 239
echo "== staging an upgrade package"
show scripts/opd-scripts/stage-upgrade.sh 10 12
show scripts/opd-scripts/stage-upgrade.sh 16 23
echo "== applying it at the next boot"
show scripts/opd-scripts/init-apply-pkg.sh 20 23
show scripts/opd-scripts/init-apply-pkg.sh 60 63
echo "== data reset and factory reset"
show scripts/opd-scripts/reset-data.sh 23 25
show scripts/opd-scripts/reset-data.sh 34 39
show scripts/opd-scripts/init-factory-reset.sh 19 20
echo "== live-boot puts the overlay's writable layer in <persistence>/rw"
show usr/lib/live/boot/9990-misc-helpers.sh 1386 1388

echo "== OS debs in fs/packages/mdd (shipped in the MDD package) against the image"
for f in "$root"/fs/packages/mdd/*.deb; do
    name=$(dpkg-deb -f "$f" Package)
    case $name in ometadefender-*) continue ;; esac
    echo "$name $(dpkg-deb -f "$f" Version) $(version_of "$name")"
done | docker run --rm -i --network none "${IMAGE:-ubuntu:24.04}" sh -c '
    while read -r name shipped image; do
        if [ -z "$image" ]; then verdict="absent: would be installed"
        elif dpkg --compare-versions "$shipped" gt "$image"; then verdict="newer: would be installed"
        elif dpkg --compare-versions "$shipped" eq "$image"; then verdict="same: would be skipped"
        else verdict="older: would be refused"; fi
        printf "  %-26s %-28s %-24s %s\n" "$name" "$shipped" "${image:--}" "$verdict"
    done'
