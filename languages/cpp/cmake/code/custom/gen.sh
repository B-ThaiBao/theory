#!/bin/sh
# usage: gen.sh <answer.txt> <answer.h>
printf "constexpr int answer = %s;\n" "$(cat "$1")" > "$2"
