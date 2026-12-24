#!/bin/bash
# Which maintainer scripts dpkg runs, with which arguments, for install, reinstall, upgrade,
# downgrade, remove and purge. Each script of the toy package prints its own call, so the
# output shows it between dpkg's own lines. Runs as root in a plain container; no host access.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

docker run --rm -v "$here/..:/code:ro" -v "$work:/work" "${IMAGE:-ubuntu:24.04}" /code/scripts/inner.sh
