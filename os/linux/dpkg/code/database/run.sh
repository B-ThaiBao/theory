#!/bin/bash
# What dpkg records about an installed package: the status stanza in /var/lib/dpkg/status and
# the files in /var/lib/dpkg/info/. Runs as root in a plain container; no host access.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

docker run --rm -v "$here/..:/code:ro" -v "$work:/work" "${IMAGE:-ubuntu:24.04}" /code/database/inner.sh
