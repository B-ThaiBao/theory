#!/bin/bash
# Which recipes does make run after a change? Runs basic/ in a temp copy.
# The last step is expected to fail: a renamed header without -MP stops make.
set -e
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cp -r "$(dirname "$0")/basic/." "$work"
cd "$work"

echo "== Makefile: first build"
make
echo "== Makefile: build again"
make
echo "== Makefile: touch util.cpp"
touch util.cpp
make
echo "== Makefile: set version = 2 in util.h"
sed -i 's/version = 1/version = 2/' util.h
make
./app

echo "== Makefile.mmd (-MMD -MP): first build"
sed -i 's/version = 2/version = 1/' util.h
make clean > /dev/null
make -f Makefile.mmd
cat main.d
echo "== Makefile.mmd: set version = 2 in util.h"
sed -i 's/version = 1/version = 2/' util.h
make -f Makefile.mmd
./app

echo "== Makefile.mmd: rename util.h to util2.h"
sed -i 's/util\.h/util2.h/' main.cpp util.cpp
mv util.h util2.h
make -f Makefile.mmd
echo "== same rename, built with -MMD but without -MP"
sed -i 's/util2\.h/util.h/' main.cpp util.cpp
mv util2.h util.h
make -f Makefile.mmd clean > /dev/null
make -f Makefile.mmd CXXFLAGS='-O2 -MMD' > /dev/null
sed -i 's/util\.h/util2.h/' main.cpp util.cpp
mv util.h util2.h
make -f Makefile.mmd CXXFLAGS='-O2 -MMD'
