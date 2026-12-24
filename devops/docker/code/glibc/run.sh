#!/bin/bash
# A binary needs the glibc symbol versions it was linked against, so the build image decides
# where it can run. Build parse.c with gcc in ubuntu:22.04 and ubuntu:24.04, plain and with
# _GNU_SOURCE, and parse.cpp with g++ and -static-libstdc++ -static-libgcc (the flags MDD links
# mdd with), then run every binary in both images and in alpine. Needs Docker and objdump;
# installs gcc and g++ inside the build containers.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

for v in 22.04 24.04; do
    tag=${v%%.*}
    docker run --rm -e tag="$tag" -e owner="$(id -u):$(id -g)" \
        -v "$here:/lab:ro" -v "$work:/work" "ubuntu:$v" sh -c '
        apt-get update -qq > /dev/null && apt-get install -y -qq gcc g++ > /dev/null 2>&1
        echo "== built in $(. /etc/os-release && echo "$PRETTY_NAME"), $(gcc --version | head -n 1)"
        gcc -O2 -o "/work/b${tag}_plain" /lab/parse.c
        gcc -O2 -D_GNU_SOURCE -o "/work/b${tag}_gnu" /lab/parse.c
        g++ -O2 -static-libstdc++ -static-libgcc -o "/work/b${tag}_cpp" /lab/parse.cpp
        chown "$owner" /work/*'
done

bins="b22_plain b22_gnu b22_cpp b24_plain b24_gnu b24_cpp"
echo "== symbol versions (objdump -T)"
for b in $bins; do
    top=$(objdump -T "$work/$b" | grep -o 'GLIBC_[0-9.]*' | sort -u -V | tail -n 1)
    sym=$(objdump -T "$work/$b" | awk '/strtol$/ {print $NF "@" substr($(NF-1), 2, length($(NF-1)) - 2)}')
    printf '  %-10s needs up to %-11s strtol is bound to %s\n' "$b" "$top" "$sym"
done

echo "== symbols newer than GLIBC_2.35, the glibc of ubuntu:22.04"
for b in $bins; do
    new=$(objdump -T "$work/$b" | awk 'match($0, /\(GLIBC_[0-9.]+\)/) {
        v = substr($0, RSTART + 7, RLENGTH - 8); split(v, p, ".")
        if (p[1] > 2 || (p[1] == 2 && p[2] > 35)) print $NF "@GLIBC_" v }' | sort -u | paste -sd ' ' -)
    printf '  %-10s %s\n' "$b" "${new:-(none)}"
done

for img in ubuntu:22.04 ubuntu:24.04 alpine:3.24; do
    echo "== run in $img"
    for b in $bins; do
        rc=0
        out=$(docker run --rm -v "$work:/work:ro" "$img" "/work/$b" 7 2>&1) || rc=$?
        printf '%s\n' "$out" | sed "1s|^|  $(printf '%-10s exit %-3s ' "$b" "$rc")|; 2,\$s|^|                      |"
    done
done

echo "== the file alpine lacks: the ELF interpreter named in the binary"
interp=$(readelf -l "$work/b22_plain" | sed -n 's/.*interpreter: \(.*\)]/\1/p')
echo "  b22_plain asks for $interp"
docker run --rm alpine:3.24 sh -c "ls $interp /lib/ld-musl-* 2>&1 | sed 's/^/  /'"
