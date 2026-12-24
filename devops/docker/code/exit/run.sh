#!/bin/bash
# docker run returns the exit status of the container's main process, which is how a CI step
# learns that the build inside failed. Shows that status, the codes docker uses for its own
# errors, how stdout and stderr pass through, the `if !` form that loses the status, and the
# stopped container left behind without --rm. Needs Docker.
set -uo pipefail
name=exit_lab_$$
trap 'docker rm -f "$name" > /dev/null 2>&1 || true' EXIT

run() { docker run --rm ubuntu:22.04 "$@"; }

echo "== status of the main process"
run sh -c 'exit 3'
echo "  sh -c 'exit 3'      -> $?"
run true
echo "  true                -> $?"

echo "== errors before the main process runs"
docker run --rm --no-such-flag ubuntu:22.04 true 2> /dev/null
echo "  unknown flag        -> $?"
run /no/such/file 2> /dev/null
echo "  no such command     -> $?"
run /etc/hostname 2> /dev/null
echo "  not executable      -> $?"

echo "== stdout and stderr reach the caller as two streams"
out=$(run sh -c 'echo to stdout; echo to stderr >&2' 2> /dev/null)
echo "  \$(docker run ...) with 2>/dev/null captured: $out"

echo "== keeping the status"
if ! run sh -c 'exit 3'; then
    echo "  if ! docker run ...; then rc=\$?   -> rc=$?"
fi
run sh -c 'exit 3'
rc=$?
echo "  docker run ...; rc=\$?             -> rc=$rc"

echo "== without --rm the stopped container stays"
docker run --name "$name" ubuntu:22.04 sh -c 'exit 3'
echo "  docker ps -a: state $(docker inspect -f '{{.State.Status}}' "$name"), exit code $(docker inspect -f '{{.State.ExitCode}}' "$name")"
docker rm "$name" > /dev/null
echo "  after docker rm: $(docker ps -a --filter name="$name" --format x | wc -l) such containers"
