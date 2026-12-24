#!/bin/bash
# Runs as root inside the container started by run.sh.
set -uo pipefail

# Toy ometadefender-drive packages: files under /opt, no maintainer scripts, no conffiles,
# like the real one.
mkpkg() {
    local dir=/build/$1
    mkdir -p "$dir/DEBIAN" "$dir/opt/ometadefender-drive"
    echo "mdd $1" > "$dir/opt/ometadefender-drive/mdd"
    printf 'Package: ometadefender-drive\nVersion: %s\nArchitecture: amd64\nMaintainer: lab\nDescription: toy\n' "$1" \
        > "$dir/DEBIAN/control"
    dpkg-deb --root-owner-group --build "$dir" "/build/ometadefender-drive-$1-Linux.deb" > /dev/null
}
mkpkg 4.4.11.1001
mkpkg 4.4.11.1002
mkpkg 4.4.11.1003

# /os is the ext4 partition on the drive; a tmpfs here. Its rw/ is the upper layer of the root.
mkdir -p /os && mount -t tmpfs tmpfs /os
mount_rw() {
    local d
    for d in /var/lib/dpkg /opt; do
        mkdir -p "/os/rw$d" "/os/work$d"
        mount -t overlay overlay -o "lowerdir=$d,upperdir=/os/rw$d,workdir=/os/work$d" "$d"
    done
}
wipe_rw() {
    umount /var/lib/dpkg /opt
    rm -rf /os/rw /os/work
    mount_rw
}
mount_rw

# Lines 54-72 of mdd-startup, without the call to checkMddVersion.sh and with the output of
# the first dpkg -s dropped. The exit status of each dpkg -i is printed after it.
boot() {
    echo "== boot $1"
    rm -rf /os/current/pkg/fs/data/updates/ometadefender-mdd-*-Linux.deb || true
    rm -rf /os/updates/pkg/fs/data/updates/ometadefender-mdd-*-Linux.deb || true
    rm -rf /data/updates/ometadefender-mdd-*-Linux.deb || true
    dpkg -s ometadefender-drive > /dev/null 2>&1
    if [ $? -eq 0 ]; then
        prevMddVersion=$(dpkg -s ometadefender-drive | awk '$1~/Version/ {printf $2}')
    else
        prevMddVersion="0.0.0"
    fi
    if [ -z "$prevMddVersion" ]; then
        prevMddVersion="0.0.0"
    fi
    echo "previous MDD version: ${prevMddVersion}"
    dpkg -i --refuse-downgrade --skip-same-version "$(ls -v /os/current/pkg/fs/data/updates/*.deb | tail -n 1)"
    echo "   exit $?"
    dpkg -i --refuse-downgrade --skip-same-version "$(ls -v /os/updates/pkg/fs/data/updates/*.deb | tail -n 1)"
    echo "   exit $?"
    dpkg -i --refuse-downgrade --skip-same-version "$(ls -v /data/updates/*.deb | tail -n 1)"
    echo "   exit $?"
    echo "   now: $(dpkg-query -W -f='${Version}' ometadefender-drive 2>&1), $(cat /opt/ometadefender-drive/mdd)"
}

# A freshly flashed drive: only /data/updates holds a deb.
mkdir -p /data/updates
cp /build/ometadefender-drive-4.4.11.1001-Linux.deb /data/updates/
boot "1: first boot after flashing"
echo "   upper layer:"
(cd /os/rw && find . -path ./var/lib/dpkg/info -prune -o -type f -print | sort | sed 's/^/     /')
(cd /os/rw && ls var/lib/dpkg/info | sed 's/^/     var\/lib\/dpkg\/info\//')
boot "2: plain reboot"

echo "== an OS upgrade is applied: its deb is now under /os/current/pkg, /os/rw is wiped"
mkdir -p /os/current/pkg/fs/data/updates
cp /build/ometadefender-drive-4.4.11.1002-Linux.deb /os/current/pkg/fs/data/updates/
wipe_rw
echo "   $(dpkg-query -W -f='${Version}' ometadefender-drive 2>&1)"
echo "   files under /opt: $(find /opt -type f | wc -l)"
boot "3: first boot after the upgrade"

echo "== data reset: /os/rw is wiped again"
wipe_rw
boot "4: first boot after the reset"

echo "== a newer deb lands in /data/updates"
cp /build/ometadefender-drive-4.4.11.1003-Linux.deb /data/updates/
boot "5"

echo "== a file whose name says 4.4.11.9999 but whose control field says 4.4.11.1001"
cp /build/ometadefender-drive-4.4.11.1001-Linux.deb /data/updates/ometadefender-drive-4.4.11.9999-Linux.deb
echo "   ls -v picks: $(ls -v /data/updates/*.deb | tail -n 1 | xargs basename)"
echo "   its Version: $(dpkg-deb -f "$(ls -v /data/updates/*.deb | tail -n 1)" Version)"
boot "6"

# Not MDD code: the three dpkg lines of boot() without --refuse-downgrade, to show what the
# flag prevents. /data/updates is back to the factory deb only.
boot_no_refuse() {
    echo "== boot $1"
    dpkg -i --skip-same-version "$(ls -v /os/current/pkg/fs/data/updates/*.deb | tail -n 1)" 2>&1 | grep -E '^dpkg|^Unpacking'
    dpkg -i --skip-same-version "$(ls -v /os/updates/pkg/fs/data/updates/*.deb 2> /dev/null | tail -n 1)" > /dev/null 2>&1
    dpkg -i --skip-same-version "$(ls -v /data/updates/*.deb | tail -n 1)" 2>&1 | grep -E '^dpkg|^Unpacking'
    echo "   now: $(dpkg-query -W -f='${Version}' ometadefender-drive)"
}
rm /data/updates/ometadefender-drive-4.4.11.9999-Linux.deb /data/updates/ometadefender-drive-4.4.11.1003-Linux.deb
boot_no_refuse "7: the same lines without --refuse-downgrade"
boot_no_refuse "8: again"
