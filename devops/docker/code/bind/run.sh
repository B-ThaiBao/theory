#!/bin/bash
# A bind mount puts a host directory inside the container: the same files, the same inodes,
# the same numeric owners. Root in the container therefore leaves root-owned files on the host.
# Shows the ownership, what the host user can then no longer do, --user, and the chown back to
# ${SUDO_USER}:${SUDO_GID} that MDD's gen_dd.sh does. Needs Docker.
set -euo pipefail
work=$(mktemp -d)
me="$(id -u):$(id -g)"

box() { docker run --rm -v "$work:/work" "$@"; }
cleanup() {
    # root-owned files can only be removed by root, so clean up from a container
    box ubuntu:22.04 sh -c 'rm -rf /work/*' > /dev/null 2>&1 || true
    rm -rf "$work"
}
trap cleanup EXIT
hide() { sed "s|$work|<work>|g"; }
try() {
    local err
    if err=$("$@" 2>&1 > /dev/null); then echo "ok"; else echo "$err" | hide; fi
}

echo "== one file, two paths"
echo hi > "$work/host.txt"
echo "  host      <work>/host.txt  inode $(stat -c %i "$work/host.txt")"
echo "  container /work/host.txt   inode $(box ubuntu:22.04 stat -c %i /work/host.txt)"

echo "== files the container creates, seen from the host (numeric owner)"
box ubuntu:22.04 sh -c 'mkdir /work/out && echo data > /work/out/a.txt'
stat -c '  %u:%g %A %n' "$work/out" "$work/out/a.txt" | hide

echo "== what the host user can do with them"
echo "  read      : $(try cat "$work/out/a.txt")"
echo "  append    : $(try sh -c "echo more >> '$work/out/a.txt'")"
echo "  delete    : $(try rm -f "$work/out/a.txt")"
echo "  hardlink  : $(try cp -l "$work/out/a.txt" "$work/copy")"
echo "  (fs.protected_hardlinks = $(cat /proc/sys/fs/protected_hardlinks))"

echo "== --user $(id -u):$(id -g) (the host user's numbers)"
box --user "$me" ubuntu:22.04 sh -c '
    echo x > /work/user.txt
    echo "  inside: uid $(id -u), passwd entry: $(getent passwd "$(id -u)" || echo none), HOME=$HOME"'
stat -c '  host  : %u:%g %n' "$work/user.txt" | hide

echo "== chown back to \${SUDO_USER}:\${SUDO_GID}, as gen_dd.sh does"
box ubuntu:22.04 sh -c '
    echo x > /work/dd.txt
    chown "${SUDO_USER:-}:${SUDO_GID:-}" /work/dd.txt
    echo "  in the container, SUDO_USER unset : chown exit $?, owner $(stat -c %u:%g /work/dd.txt)"'
box -e SUDO_USER="$(id -u)" -e SUDO_GID="$(id -g)" ubuntu:22.04 sh -c '
    chown "$SUDO_USER:$SUDO_GID" /work/dd.txt
    echo "  SUDO_USER set to the host uid     : chown exit $?, owner $(stat -c %u:%g /work/dd.txt)"'

if docker image inspect opswat-ubuntu:22.04 > /dev/null 2>&1; then
    echo "== the user the MDD build image defines"
    echo "  $(docker run --rm opswat-ubuntu:22.04 id builder)"
fi
