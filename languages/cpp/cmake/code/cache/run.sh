#!/bin/bash
# A -D value stays in CMakeCache.txt for later configures, unless the project unsets it.
src=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

for args in "-DQA_BUILD=ON -DRUN_TESTS=ON" "" "-DQA_BUILD=OFF"; do
    echo "== cmake -S . -B build $args"
    cmake -S "$src" -B "$work/build" $args | grep ' = '
done
