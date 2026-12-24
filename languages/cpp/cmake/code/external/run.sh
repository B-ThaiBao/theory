#!/bin/bash
# ExternalProject builds a separate CMake project at build time, then trusts its stamp files.
src=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cp -r "$src/." "$work/src"
cmake -S "$work/src" -B "$work/build" > /dev/null
build() { make -C "$work/build" --no-print-directory "$@" | grep -E 'Performing|Linking|Completed'; }

echo "== make"
build
"$work/build/app"
echo "== stamp files"
ls "$work/build/mini/src/mini-stamp"
echo "== mini.cpp changed to return 2, make"
sleep 1
echo 'int mini_value() { return 2; }' > "$work/src/third_party/mini/mini.cpp"
build
"$work/build/app"
echo "== remove the build stamp, make"
rm "$work/build/mini/src/mini-stamp/mini-build"
build
"$work/build/app"
