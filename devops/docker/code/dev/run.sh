#!/bin/bash
# Which device nodes a container sees: default, --privileged, and --privileged -v /dev:/dev
# (the flags of MDD's docker_make_creator.sh). Start the three containers, attach a loop
# device with one partition from a fourth container, and look for its nodes in each. Then
# try a fixed loop number that does not exist yet, as gen_dd.sh does with /dev/loop240.
# Needs Docker and sfdisk. Loop devices are attached read-only to a 64 MiB file in <work>.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
tag=dev_lab_$$
modes=(default privileged privileged_dev)
num=""

priv() {
    docker run --rm --privileged -v /dev:/dev -v "$here:/lab:ro" -v "$work:/work" ubuntu:22.04 "$@"
}
cleanup() {
    for m in "${modes[@]}"; do docker rm -f "${tag}_$m" > /dev/null 2>&1 || true; done
    if [ -s "$work/dev" ]; then priv /lab/inner.sh detach || true; fi
    if [ -n "$num" ] && [ -e "/dev/loop$num" ]; then priv /lab/inner.sh remove "$num" || true; fi
    rm -rf "$work"
}
trap cleanup EXIT

truncate -s 64M "$work/dev_lab.img"
echo 'start=2048, type=83' | sfdisk --quiet "$work/dev_lab.img"

docker run -d --name "${tag}_default" -v "$work:/work" ubuntu:22.04 sleep 600 > /dev/null
docker run -d --name "${tag}_privileged" --privileged -v "$work:/work" ubuntu:22.04 sleep 600 > /dev/null
docker run -d --name "${tag}_privileged_dev" --privileged -v /dev:/dev -v "$work:/work" \
    ubuntu:22.04 sleep 600 > /dev/null

echo "== /dev in each container"
printf '  %-15s %4s entries\n' host "$(ls -A /dev | wc -l)"
for m in "${modes[@]}"; do
    printf '  %-15s %4s entries, mounted from: %s\n' "$m" \
        "$(docker exec "${tag}_$m" sh -c 'ls -A /dev | wc -l')" \
        "$(docker exec "${tag}_$m" awk '$2 == "/dev" {print $1, $3}' /proc/self/mounts)"
done

before=$(ls /dev)
priv /lab/inner.sh attach
dev=$(cat "$work/dev")
name=${dev#/dev/}
echo "== a fourth container attached $dev (partition ${name}p1, $(cat "$work/mm")) after the three started"
echo "  node $name existed on the host before: $(echo "$before" | grep -qx "$name" && echo yes || echo no)"
for m in "${modes[@]}"; do
    printf '  %-15s %s\n' "$m" "$(docker exec -e dev="$dev" "${tag}_$m" sh -c '
        a=no; b=no
        [ -b "$dev" ] && a=yes
        [ -b "${dev}p1" ] && b=yes
        echo "${dev#/dev/}: $a, ${dev#/dev/}p1: $b"')"
done

echo "== mknod the partition node by hand, then open it read-only"
for m in default privileged; do
    printf '  %-15s %s\n' "$m" "$(docker exec -e mm="$(cat "$work/mm")" "${tag}_$m" sh -c '
        if mknod /tmp/p1 b "${mm%:*}" "${mm#*:}" 2> /tmp/err; then r="mknod ok"; else r="mknod: $(cat /tmp/err)"; fi
        if blockdev --getsize64 /tmp/p1 > /tmp/out 2>&1; then r="$r, size $(cat /tmp/out)"; else r="$r, $(cat /tmp/out)"; fi
        echo "$r"')"
done

for i in $(seq 200 239); do
    [ -e "/dev/loop$i" ] || { num=$i; break; }
done
echo "== losetup /dev/loop$num, a number with no node yet (gen_dd.sh uses /dev/loop240)"
for m in privileged privileged_dev; do
    printf '  %-15s %s\n' "$m" "$(docker exec -e dev="/dev/loop$num" "${tag}_$m" sh -c '
        if out=$(losetup --read-only "$dev" /work/dev_lab.img 2>&1); then
            echo "ok: $(losetup --list --noheadings --output NAME,BACK-FILE "$dev")"
            losetup -d "$dev"
        else
            echo "$out"
        fi')"
done
