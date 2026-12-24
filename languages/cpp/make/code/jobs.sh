#!/bin/bash
# Part 1: time 16 compiles at -j1 .. -j16.
# Part 2: a sub-make started with $(MAKE) shares the job slots, a plain "make" does not.
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cp -r "$(dirname "$0")/jobs/." "$work"
cd "$work"
export LC_ALL=C

for i in $(seq 1 16); do
    printf '#include <regex>\n#include <string>\nbool f%d(const std::string& s) { return std::regex_match(s, std::regex("[a-z]+%d")); }\n' "$i" "$i" > "u$i.cpp"
done

seconds() { echo "$2 - $1" | bc; }

for j in 1 2 4 8 16; do
    make clean > /dev/null
    start=$(date +%s.%N)
    make -j"$j" > /dev/null
    end=$(date +%s.%N)
    printf -- "-j%-2s %5.2f s\n" "$j" "$(seconds "$start" "$end")"
done

for rule in good bad; do
    start=$(date +%s.%N)
    make -j8 --no-print-directory -f Makefile.top "$rule"
    end=$(date +%s.%N)
    printf "%s: %.2f s\n" "$rule" "$(seconds "$start" "$end")"
done
