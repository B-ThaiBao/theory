#!/bin/bash
# The install lines of MDD's mdd-startup, run at each "boot" of a container whose /var/lib/dpkg
# and /opt are overlays with a writable upper layer, like /os/rw on the drive. Wiping that layer
# plays a data reset or an OS upgrade. --privileged is only for mount; nothing on the host is
# touched (the overlay layers live on a tmpfs inside the container).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)

docker run --rm --privileged -v "$here/..:/code:ro" "${IMAGE:-ubuntu:24.04}" /code/mdd_startup/inner.sh
