#!/bin/bash
# What happens to a conffile, and to a plain file, when the admin edited it and a new version of
# the package arrives. stdin is not a terminal, like a boot script. Root in a plain container.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

docker run --rm -v "$here/..:/code:ro" -v "$work:/work" "${IMAGE:-ubuntu:24.04}" /code/conffile/inner.sh
