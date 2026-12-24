#!/bin/bash
# FD-8523: moves the files of one sync pass, so the pass starts one root process and not a `sudo bash move.sh` per file
# (sudo alone takes about 50 ms on the A80R: 40 s of a pass that moves 676 files). smc-be's FileMover writes each move
# on stdin as two NUL-terminated paths, from and to, and reads one line per move on stdout: mv's exit status, 0 when
# the file was moved. Before any move it says "ready". As move.sh does, the folder of `to` is made first. Ends when stdin
# closes.
#
# $1: the uclamp minimum (0-1024) for this process and every mv it starts, or empty for none: the device profile's
# SMC_SFS_UCLAMP_MIN. A move between the storage's partitions copies the file through two ntfs-3g daemons, which take
# turns with mv; schedutil sees each half idle and keeps them on slow cores at low clocks. mount.sh clamps the daemons
# the same way. When the clamp cannot be set, the moves run as they would without it.

uclamp_min="${1:-}"
if [[ -n "$uclamp_min" ]] && command -v uclampset >/dev/null 2>&1; then
    uclampset -m "$uclamp_min" -p $$ >/dev/null 2>&1 || true
fi

# FileMover hands over moves only once it reads this: a sudo that refused, or a script that could not run, then means
# every file moves with move.sh, not a first move reported as failed.
echo ready

while IFS= read -r -d '' from && IFS= read -r -d '' to; do
    status=0
    dir="${to%/*}"
    if [[ -n "$dir" && ! -d "$dir" ]]; then
        mkdir -p -- "$dir" >/dev/null 2>&1 </dev/null || status=$?
    fi
    if (( status == 0 )); then
        # </dev/null: mv never reads the moves still to come. 9<&0: mv keeps the socket open while it runs, so should this
        # shell be killed, FileMover sees the end only once mv is done, never while it still copies (a later pass could
        # take the half-made copy for a file, and move it back over the original).
        mv -- "$from" "$to" 9<&0 >/dev/null 2>&1 </dev/null || status=$?
    fi
    echo "$status"
done
