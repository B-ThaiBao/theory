#!/bin/bash
# An image is a stack of read-only layers plus a config. Show the layers of ubuntu:22.04,
# build a small image on top of it from the Dockerfile next to this script, then change files
# in a container and list its writable layer with docker diff. Needs Docker.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
img=docker_lab_layers:1
name=layers_lab_$$
cleanup() {
    docker rm -f "$name" > /dev/null 2>&1 || true
    docker rmi "$img" > /dev/null 2>&1 || true
}
trap cleanup EXIT

show() {
    echo "  layers (RootFS.Layers):"
    docker image inspect -f '{{range .RootFS.Layers}}{{println .}}{{end}}' "$1" | grep . |
        cut -c1-19 | sed 's/^/    /'
    echo "  instructions, newest first (docker history):"
    docker history --no-trunc --format '{{.CreatedBy}}' "$1" |
        sed 's|^/bin/sh -c #(nop) *||; s|^/bin/sh -c |RUN |; s|^RUN /bin/sh -c |RUN |; s| # buildkit$||' |
        cut -c1-64 | sed 's/^/    /'
    env=$(docker image inspect -f '{{range .Config.Env}}{{println .}}{{end}}' "$1" |
        { grep -v -e '^PATH=' -e '^$' || true; } | paste -sd ' ' -)
    echo "  config, Env besides PATH: ${env:-(none)}"
}

echo "== ubuntu:22.04"
show ubuntu:22.04

echo "== $img, built from Dockerfile"
docker build -q -t "$img" "$here" > /dev/null
show "$img"

echo "== a container changes files; docker diff lists its writable layer"
docker run --name "$name" "$img" sh -c 'echo note > /root/note; rm /opt/stamp'
docker diff "$name" | sed 's/^/  /'
echo "  a new container from the same image still reads /opt/stamp: $(docker run --rm "$img" cat /opt/stamp)"

if docker image inspect opswat-ubuntu:22.04 > /dev/null 2>&1; then
    echo "== opswat-ubuntu:22.04 (the MDD build image), if present"
    show opswat-ubuntu:22.04
fi
