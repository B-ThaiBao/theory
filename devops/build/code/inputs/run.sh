#!/usr/bin/env bash
# The two inputs every MDD build starts from: the build container and the root
# filesystem the drive boots. Read-only: runs one container that prints versions,
# and reads files out of the squashfs. Builds nothing.
# Usage: run.sh <mdd-drive-root>   (fs/ checked out with its Git LFS files)
set -euo pipefail

root=$(cd "$1" && pwd)
image=opswat-ubuntu:22.04
sq=fs/os/live/filesystem-x86_64.squashfs
cd "$root"

echo "== build container $image"
printf '  %-8s %s\n' size "$(docker image inspect -f '{{.Size}}' "$image") bytes"
printf '  %-8s %s\n' tarball "fs/docker/x64-opswat-ubuntu.tar.gz $(stat -c %s fs/docker/x64-opswat-ubuntu.tar.gz) bytes"
docker run --rm --network none "$image" sh -c '
    . /etc/os-release
    printf "  %-8s %s\n" os "$PRETTY_NAME"
    printf "  %-8s %s\n" glibc "$(ldd --version | head -1 | awk "{print \$NF}")"
    printf "  %-8s %s\n" gcc "$(gcc -dumpfullversion)"
    printf "  %-8s %s\n" cmake "$(cmake --version | head -1 | awk "{print \$3}")"
    printf "  %-8s %s\n" make "$(make --version | head -1 | awk "{print \$3}")"
    printf "  %-8s %s\n" node "$(node --version)"
    printf "  %-8s %s\n" parted "$(command -v parted || echo "not installed")"'

echo "== drive root filesystem $sq"
printf '  %-8s %s\n' size "$(stat -c %s "$sq") bytes"
unsquashfs -s "$sq" | awk '/^Compression/ {c = $2} /^Block size/ {b = $3} END {printf "  %-8s %s, block %s\n", "squashfs", c, b}'
printf '  %-8s %s\n' os "$(unsquashfs -cat "$sq" etc/os-release | sed -n 's/^PRETTY_NAME="\(.*\)"/\1/p')"
printf '  %-8s %s\n' opd "$(unsquashfs -cat "$sq" etc/opd_version)"
printf '  %-8s %s\n' kernel "$(unsquashfs -l "$sq" boot | sed -n 's|.*/boot/vmlinuz-||p')"
unsquashfs -cat "$sq" var/lib/dpkg/status | awk '
    /^Package: / {p = $2}
    /^Version: / && (p == "libc6" || p == "dpkg" || p == "live-boot" || p == "grub-pc-bin") {printf "  %-8s %s %s\n", "deb", p, $2}'

printf '  %-8s %s\n' mdd "$(unsquashfs -cat "$sq" var/lib/dpkg/status | grep -c '^Package: ometadefender') ometadefender packages in var/lib/dpkg/status"

echo "== boot chain inside the squashfs"
unsquashfs -cat "$sq" boot/grub/grub-default.cfg | awk 'NR == 15 || (NR >= 169 && NR <= 172) {printf "  grub-default.cfg   %3d  %s\n", NR, $0}'
unsquashfs -cat "$sq" scripts/opd-scripts/opd-start-mount.sh | awk 'NR == 86 {printf "  opd-start-mount.sh %3d  %s\n", NR, $0}'
unsquashfs -cat "$sq" scripts/opd-scripts/startup | awk 'NR == 237 {printf "  startup            %3d  %s\n", NR, $0}' | expand -t 8

echo "== scripts/opd-scripts inside the squashfs (run on the drive during an update)"
unsquashfs -cat "$sq" scripts/opd-scripts/stage-upgrade.sh | awk 'NR == 10 || NR == 11 || NR == 12 || NR == 22 {printf "  stage-upgrade.sh   %3d  %s\n", NR, $0}'
unsquashfs -cat "$sq" scripts/opd-scripts/init-apply-pkg.sh | awk 'NR == 21 || NR == 23 || NR == 49 || NR == 62 {printf "  init-apply-pkg.sh  %3d  %s\n", NR, $0}' | expand -t 8

echo "== local build output (names and sizes)"
for f in build-x64/Release/ometadefender-drive-*-Linux.deb; do
    [ -f "$f" ] && printf '  %-80s %11s bytes\n' "$f" "$(stat -c %s "$f")"
done
if [ -d build-dist/mdd-drive ]; then
    for f in build-dist/mdd-drive/fs/data/updates/*.deb build-dist/mdd-drive/fs/os/live/filesystem.squashfs; do
        printf '  %-80s %11s bytes\n' "$f" "$(stat -c %s "$f")"
    done
    printf '  %-80s %11s files\n' "build-dist/mdd-drive/scripts/prod-scripts/" "$(find build-dist/mdd-drive/scripts/prod-scripts -type f | wc -l)"
fi
