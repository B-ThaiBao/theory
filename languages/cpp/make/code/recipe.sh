#!/bin/bash
# Each recipe line runs in its own shell; a file named "clean" hides a non-phony target.
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cp "$(dirname "$0")/recipe/Makefile" "$work"
cd "$work"

echo "== make where"
make --no-print-directory where | sed "s#$work#<work>#"
echo "== a file named clean exists"
touch clean
make clean
echo "== after adding .PHONY: clean"
echo '.PHONY: clean' >> Makefile
make clean
