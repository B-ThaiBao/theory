#!/bin/sh
# compiler launcher: log the start of each compile and make it take 1 s
obj=$(echo "$@" | sed 's/.* -o \([^ ]*\).*/\1/')
echo "start $(basename "$obj") $(date +%s.%N)" >> "$LOG"
sleep 1
exec "$@"
