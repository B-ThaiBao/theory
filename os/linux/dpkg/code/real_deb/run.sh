#!/bin/bash
# The real packages, on both sides. Build side: gen_dd.sh unpacks the MDD package with
# dpkg-deb -R in MDD's build container (opswat-ubuntu:22.04; BUILD_IMAGE=ubuntu:22.04 has the
# same dpkg 1.21.1). Drive side: the dpkg of the drive's Ubuntu 24.04 installs, skips and
# reinstalls it, and the control areas of the MDD and MetaDefender Core packages are listed.
# Usage: run.sh <ometadefender-drive new .deb> <ometadefender-drive older .deb> <ometascan .deb>
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
[ $# -eq 3 ] || { echo "usage: $0 <mdd new.deb> <mdd older.deb> <ometascan.deb>" >&2; exit 1; }

mounts=()
names=()
for f in "$@"; do
    mounts+=(-v "$(readlink -f "$f"):/debs/$(basename "$f"):ro")
    names+=("$(basename "$f")")
done
docker run --rm --network none "${mounts[@]}" -v "$here:/lab:ro" "${BUILD_IMAGE:-opswat-ubuntu:22.04}" \
    /lab/inner.sh build "${names[@]}"
docker run --rm --network none "${mounts[@]}" -v "$here:/lab:ro" "${IMAGE:-ubuntu:24.04}" \
    /lab/inner.sh drive "${names[@]}"
