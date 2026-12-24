#!/bin/bash
# How dpkg orders versions, next to sort -V (the order ls -v uses) and a plain byte sort.
# No root needed; runs in a container only to pin the dpkg and coreutils versions.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)

docker run --rm -v "$here:/lab:ro" "${IMAGE:-ubuntu:24.04}" /lab/inner.sh
