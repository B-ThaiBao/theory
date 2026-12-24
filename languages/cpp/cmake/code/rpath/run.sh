#!/bin/bash
# RUNPATH of the same binary: in the build tree, after install(TARGETS), after install(PROGRAMS).
src=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cp -r "$src/." "$work/src"
cd "$work/src"
# a prebuilt vendor library, linked by full path like libwaapi.so in MDD
g++ -shared -fPIC -Wl,-soname,libext.so.1 vendor/ext.cpp -o vendor/libext.so.1
ln -s libext.so.1 vendor/libext.so

cmake -S . -B "$work/build" > /dev/null
make -C "$work/build" --no-print-directory > /dev/null
DESTDIR="$work/stage" cmake --install "$work/build" --prefix /opt/demo > /dev/null

for f in build/app stage/opt/demo/by_targets/app stage/opt/demo/by_programs/app; do
    printf "%-30s %s\n" "$f" "$(readelf -d "$work/$f" | grep RUNPATH | awk '{print $5}' | sed "s#$work#<work>#g")"
done
echo "== run the installed copy with libext.so.1 next to it"
cp vendor/libext.so.1 "$work/stage/opt/demo/by_targets/"
"$work/stage/opt/demo/by_targets/app"
