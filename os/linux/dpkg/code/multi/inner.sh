#!/bin/bash
# Runs as root inside the container started by run.sh.
set -uo pipefail
. /code/mkdeb.sh
trap 'chown -R "$(stat -c %u:%g /work)" /work' EXIT

mkdeb lib 1.0
mkdeb app 1.0
sed -i '/^Description/i Depends: lib (>= 1.0)' /work/build/app_1.0/DEBIAN/control
dpkg-deb --root-owner-group --build /work/build/app_1.0 /work/pkgs/app_1.0.deb > /dev/null
cd /work/pkgs

run() {
    echo "== $*"
    "$@" 2>&1 | grep -v '^(Reading'
    echo "   exit ${PIPESTATUS[0]}, app: $(dpkg-query -W -f='${db:Status-Status}' app 2>&1), lib: $(dpkg-query -W -f='${db:Status-Status}' lib 2>&1)"
}

run dpkg -i app_1.0.deb
run dpkg -i lib_1.0.deb
run dpkg --configure -a
dpkg -P app lib > /dev/null
run dpkg -i --refuse-downgrade --skip-same-version app_1.0.deb lib_1.0.deb
run dpkg -i --refuse-downgrade --skip-same-version app_1.0.deb lib_1.0.deb
