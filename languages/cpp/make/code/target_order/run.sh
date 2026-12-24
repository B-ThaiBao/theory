#!/bin/bash
# Build two CMake targets with -j8, without and with add_dependencies(second first).
# slow.sh makes every compile take 1 s and logs when it starts.
src=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
export LC_ALL=C

for order in OFF ON; do
    cmake -S "$src" -B "$work/build_$order" -DORDER=$order > /dev/null
    export LOG=$work/log_$order.txt
    : > "$LOG"
    start=$(date +%s.%N)
    make -C "$work/build_$order" -j8 --no-print-directory > /dev/null
    end=$(date +%s.%N)
    printf "ORDER=%s: total %.2f s\n" "$order" "$(echo "$end - $start" | bc)"
    t0=$(sort -k3 -n "$LOG" | head -1 | cut -d' ' -f3)
    sort -k3 -n "$LOG" | awk -v t0="$t0" '{printf "  %-18s starts at %.2f s\n", $2, $3 - t0}'
done
