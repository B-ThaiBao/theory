#!/usr/bin/env bash
# Which .deb does mdd-startup take from an updates folder, and what does dpkg do with it?
#   dpkg -i --refuse-downgrade --skip-same-version "$(ls -v /data/updates/*.deb | tail -n 1)"
# Empty files stand in for the packages: only the names and versions matter here.
set -euo pipefail

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"

pick() { ls -v ./*.deb | tail -n 1 | sed 's|^\./||'; }

touch ometadefender-drive-4.4.10.14460-Linux.deb ometadefender-drive-4.4.11.1002-Linux.deb
echo "== two product packages"
echo "  picked: $(pick)"
touch ometadefender-drive-4.4.9.20000-Linux.deb
echo "== plus an older release line with a larger build number"
echo "  picked: $(pick)"
touch zfs-zed_2.1.5-1ubuntu6~22.04.4_amd64.deb
echo "== plus one OS package in the same folder"
echo "  picked: $(pick)"

echo "== dpkg --compare-versions, installed vs offered"
for pair in "4.4.10.14460 4.4.11.1002" "4.4.11.1002 4.4.11.1002" "4.4.11.1002 4.4.10.14460" "4.4.10.14460 4.4.10.10001"; do
    set -- $pair
    if dpkg --compare-versions "$2" gt "$1"; then
        r="installs"
    elif dpkg --compare-versions "$2" eq "$1"; then
        r="skipped by --skip-same-version"
    else
        r="refused by --refuse-downgrade"
    fi
    printf '  %-13s -> %-13s %s\n' "$1" "$2" "$r"
done
