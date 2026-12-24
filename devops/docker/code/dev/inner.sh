#!/bin/bash
# Runs as root in a privileged container started by run.sh, with the host /dev mounted.
#   attach     attach /work/dev_lab.img read-only to a free loop device, scan its partitions
#   detach     detach the device recorded by attach
#   remove N   delete the unbound device loopN (LOOP_CTL_REMOVE), which run.sh had created
# Devices are attached read-only, so nothing can be written to them.
set -euo pipefail

check() {
    case "$1" in
        /dev/loop[0-9]*) ;;
        *) echo "unexpected device: $1" >&2; exit 1 ;;
    esac
}

case "$1" in
attach)
    dev=$(losetup --find --show --read-only --partscan /work/dev_lab.img)
    check "$dev"
    echo "$dev" > /work/dev
    for _ in $(seq 20); do
        [ -b "${dev}p1" ] && break
        sleep 0.25
    done
    cat "/sys/class/block/${dev#/dev/}p1/dev" > /work/mm
    ;;
detach)
    dev=$(cat /work/dev)
    check "$dev"
    losetup -d "$dev"
    ;;
remove)
    check "/dev/loop$2"
    if [ "$(cat "/sys/block/loop$2/loop/backing_file" 2> /dev/null)" = /work/dev_lab.img ]; then
        losetup -d "/dev/loop$2"
    fi
    perl -e 'open(my $c, "<", "/dev/loop-control") or die "$!\n";
             defined(ioctl($c, 0x4C81, $ARGV[0] + 0)) or die "LOOP_CTL_REMOVE: $!\n"' "$2"
    ;;
esac
