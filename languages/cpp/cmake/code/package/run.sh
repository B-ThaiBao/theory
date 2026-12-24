#!/bin/bash
# Package with CPack, then list what ended up in the .deb.
# updates -> packages/mdd is a symlink, like fs/data/updates in MDD.
src=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cmake -S "$src" -B "$work/build" > /dev/null
make -C "$work/build" --no-print-directory > /dev/null
cd "$work/build"

echo "== cpack -G DEB"
cpack -G DEB | sed "s#$work#<work>#g"
echo "== staging directory"
ls _CPack_Packages/Linux/DEB/demo-1.2.3-Linux
echo "== members of the .deb"
ar t demo-1.2.3-Linux.deb
echo "== files in the .deb"
dpkg-deb -c demo-1.2.3-Linux.deb | awk '{print $1, $6, $7, $8}'
