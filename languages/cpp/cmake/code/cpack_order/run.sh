#!/bin/bash
# include(CPack) writes CPackConfig.cmake at configure time; later CPACK_* changes are lost.
src=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cmake -S "$src" -B "$work/build" | grep 'after include'
grep 'CPACK_PACKAGE_VERSION "' "$work/build/CPackConfig.cmake"
