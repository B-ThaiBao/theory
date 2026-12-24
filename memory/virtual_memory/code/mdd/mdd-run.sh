#!/bin/sh
# FD-8356 -- starts the backend: the C++ mdd alone, or the Rust gateway mdd-rs in
# front of it. Installed as /opt/ometadefender-drive/mdd-run; lxde-startup runs
# it in place of ./mdd and, like ./mdd before, it returns when mdd exits.
#
# The gateway runs only when mdd-rs is installed AND mdd-rs.json says
# "gateway": true. Otherwise -- or if mdd-rs cannot read its config -- this is
# exactly the old `./mdd`: the C++ binds 0.0.0.0:8081 itself.
#
# mdd-rs writes its own log, Log/mddrs_<GMT time>, one per start, as the C++
# writes Log/mdd_<GMT time>.
#
# Terminating this launcher (TERM, INT, HUP) stops mdd and the gateway with it,
# as terminating ./mdd did before. sh runs a trap only once the foreground
# command returns, so everything that can take long runs in the background
# and is waited for.

cd "$(dirname "$0")" || exit 1

if [ ! -x ./mdd-rs ] || ! bind=$(./mdd-rs --cpp-bind --config ./mdd-rs.json 2>/dev/null); then
    exec ./mdd "$@"
fi

# Keep the gateway up for as long as mdd runs; it reconnects to mdd by itself.
# A gateway that keeps failing is restarted less and less often (up to once a
# minute), so it cannot fill Log/ with one file per second. Stopped with TERM,
# it stops the gateway it started -- by pid, never by name.
supervise() {
    gateway=
    pause=
    trap 'kill "$gateway" "$pause" 2>/dev/null; exit 0' TERM
    delay=1
    while :; do
        started=$(date +%s)
        ./mdd-rs --config ./mdd-rs.json &
        gateway=$!
        wait "$gateway"
        rc=$?
        gateway=
        if [ $(($(date +%s) - started)) -ge 60 ]; then
            delay=1
        fi
        echo "mdd-run: mdd-rs exited with $rc, restarting in ${delay}s" >&2
        sleep "$delay" &
        pause=$!
        wait "$pause"
        pause=
        delay=$((delay * 2))
        if [ "$delay" -gt 60 ]; then
            delay=60
        fi
    done
}
supervise &
supervisor=$!

# mdd keeps this script's stdin, as when it ran in the foreground. A background
# command gets /dev/null instead, and dash does so even for `<&0`, so stdin
# goes through fd 3.
exec 3<&0
MDD_WS_BIND="$bind" ./mdd "$@" <&3 3<&- &
mdd=$!
exec 3<&-
trap 'kill -TERM "$mdd" 2>/dev/null' TERM INT HUP

# A trapped signal interrupts wait; keep waiting until mdd has really exited.
while :; do
    wait "$mdd"
    rc=$?
    kill -0 "$mdd" 2>/dev/null || break
done

kill "$supervisor" 2>/dev/null
wait "$supervisor" 2>/dev/null
exit "$rc"
