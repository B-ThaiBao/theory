#!/bin/bash
# add_custom_command(OUTPUT) reruns only when its input changes; add_custom_target runs every
# time, and only targets marked ALL are part of a plain "make".
src=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cp -r "$src/." "$work/src"
cmake -S "$work/src" -B "$work/build" > /dev/null
build() { make -C "$work/build" --no-print-directory "$@"; }

echo "== make"
build
echo "== make again"
build
echo "== make docs"
build docs
echo "== answer.txt changed to 7"
sleep 1
echo 7 > "$work/src/answer.txt"
build
"$work/build/app"
