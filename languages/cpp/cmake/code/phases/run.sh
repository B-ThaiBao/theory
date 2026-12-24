#!/bin/bash
# Configure, build and install a two-target project; show what each phase leaves behind.
src=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
hide() { sed -e "s#$work#<work>#g" -e "s#$src#<src>#g"; }

echo "== configure: cmake -S . -B build"
cmake -S "$src" -B "$work/build" | hide
echo "== build/ after configure"
ls "$work/build"
ls "$work/build/app" 2>&1 | hide
echo "== flags.make of app (include dir comes from util)"
grep CXX_INCLUDES "$work/build/CMakeFiles/app.dir/flags.make" | hide
echo "== build: make"
make -C "$work/build" --no-print-directory
echo "== install rule recorded in cmake_install.cmake"
grep 'file(INSTALL' "$work/build/cmake_install.cmake" | hide
echo "== install: DESTDIR=stage cmake --install build --prefix /opt/demo"
DESTDIR="$work/stage" cmake --install "$work/build" --prefix /opt/demo | hide
echo "== touch CMakeLists.txt, then make"
touch "$src/CMakeLists.txt"
make -C "$work/build" --no-print-directory | hide
