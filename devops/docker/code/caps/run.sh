#!/bin/bash
# What --privileged changes for the process inside a container: its capability sets, seccomp,
# AppArmor, and what root can then do. The masks are decoded with capsh on the host.
# Needs Docker and capsh (package libcap2-bin).
set -euo pipefail

probe() {
    docker run --rm "$@" ubuntu:22.04 sh -c '
        grep -E "^(CapEff|CapBnd|Seccomp):" /proc/self/status | tr "\t" " "
        echo "AppArmor: $(cat /proc/self/attr/current)"
        if mount -t tmpfs none /mnt 2> /dev/null; then echo "mount tmpfs: ok"; else echo "mount tmpfs: Permission denied"; fi
        echo "uid: $(id -u)"'
}

for mode in default privileged; do
    if [ "$mode" = default ]; then out=$(probe); else out=$(probe --privileged); fi
    echo "== $mode"
    echo "$out" | sed 's/^/  /'
    eff=$(echo "$out" | awk '/^CapEff/ {print $2}')
    names=$(capsh --decode="$eff" | cut -d= -f2)
    echo "  CapEff holds $(echo "$names" | tr ',' '\n' | wc -l) capabilities"
    [ "$mode" = default ] && echo "$names" | tr ',' '\n' | paste -sd ' ' | fold -s -w 90 | sed 's/^/    /; s/ *$//'
done
echo "== the host kernel knows $(( $(cat /proc/sys/kernel/cap_last_cap) + 1 )) capabilities (cap_last_cap = $(cat /proc/sys/kernel/cap_last_cap))"
