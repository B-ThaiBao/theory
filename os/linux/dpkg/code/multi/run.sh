#!/bin/bash
# Several .deb files in one dpkg -i call, as install_driver.sh does with the OS debs that ship
# inside the MDD package: app depends on lib. Runs as root in a plain container.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

docker run --rm -v "$here/..:/code:ro" -v "$work:/work" "${IMAGE:-ubuntu:24.04}" /code/multi/inner.sh
