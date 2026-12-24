#!/bin/bash
# One kernel for every container: print the kernel release, the distro and the C library of
# three images, then look at a container's process from the host. Needs Docker.
set -euo pipefail

echo "== host"
echo "  uname -r : $(uname -r)"
echo "  distro   : $(. /etc/os-release && echo "$PRETTY_NAME")"

for img in ubuntu:22.04 ubuntu:24.04 alpine:3.24; do
    echo "== $img"
    docker run --rm "$img" sh -c '
        echo "  uname -r : $(uname -r)"
        echo "  distro   : $(. /etc/os-release && echo "$PRETTY_NAME")"
        echo "  libc     : $(ldd --version 2>&1 | head -n 2 | grep -v Copyright | tr "\n" " " | sed "s/ *$//")"
        echo "  kernel files in the image: /boot $(ls -A /boot 2>/dev/null | wc -l), /lib/modules $(ls -A /lib/modules 2>/dev/null | wc -l)"
    '
done

echo "== the same process, seen from inside and from the host"
name=kernel_lab_$$
trap 'docker rm -f "$name" > /dev/null 2>&1 || true' EXIT
docker run -d --rm --name "$name" ubuntu:22.04 sleep 60 > /dev/null
pid=$(docker inspect -f '{{.State.Pid}}' "$name")
echo "  inside the container: pid 1, $(docker exec "$name" sh -c 'echo "uid $(id -u), $(tr "\0" " " < /proc/1/cmdline | sed "s/ *$//")"')"
echo "  host ps            : pid $([ "$pid" -ne 1 ] && echo "other than 1"), uid $(ps -o uid= -p "$pid" | tr -d ' '), $(ps -o args= -p "$pid")"

echo "== namespaces of a container process compared with the host (/proc/self/ns)"
for ns in mnt uts ipc pid net cgroup time user; do
    inside=$(docker exec "$name" readlink "/proc/self/ns/$ns")
    if [ "$inside" = "$(readlink "/proc/self/ns/$ns")" ]; then s="same as the host"; else s="its own"; fi
    printf '  %-7s %s\n' "$ns" "$s"
done
