#!/bin/bash
# Where do the outputs and CPackConfig.cmake go when CMakeLists.txt moves CMAKE_BINARY_DIR?
src=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

for move in OFF ON; do
    cmake -S "$src" -B "$work/b_$move" -DMOVE=$move > /dev/null
    make -C "$work/b_$move" --no-print-directory > /dev/null
    cd "$work/b_$move"
    echo "== MOVE=$move"
    echo "  app:               $(find . -name app -type f)"
    echo "  CPackConfig.cmake: $(find . -name CPackConfig.cmake)"
    echo "  package rule in ./Makefile: $(grep -c '^package:' Makefile)"
done
