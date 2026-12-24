#!/bin/bash
# main.o needs gen.h but does not list it: fine with -j1, broken with -j4.
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cp -r "$(dirname "$0")/race/." "$work"
cd "$work"

echo "== make -j1"
make -j1 && ./app
make clean > /dev/null
echo "== make -j4"
make -j4
echo "exit status $?"
