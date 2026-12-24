#!/bin/bash
# Runs as root inside the container started by run.sh.
set -uo pipefail
. /code/mkdeb.sh
trap 'chown -R "$(stat -c %u:%g /work)" /work' EXIT

mkdeb demo 1.0 -c "level=1"
mkdeb demo 1.1 -c "level=1"
mkdeb demo 1.2 -c "level=9"
cd /work/pkgs

fresh() {
    dpkg -P demo > /dev/null 2>&1
    rm -f /etc/demo.conf.dpkg-*
    dpkg -i demo_1.0.deb > /dev/null
}
show() {
    echo "   exit $1, status: $(dpkg-query -W -f='${Status} ${Version}' demo)"
    echo "   /etc/demo.conf: $(cat /etc/demo.conf)"
    echo "   /usr/share/demo/data: $(cat /usr/share/demo/data)"
    ls /etc/demo.conf.* 2>/dev/null | sed 's/^/   left next to it: /'
}
upgrade() {
    echo "== dpkg -i $* < /dev/null"
    dpkg -i "$@" < /dev/null 2>&1 | grep -v -E '^\(Reading|^Preparing|^Unpacking|^Setting'
    show "${PIPESTATUS[0]}"
}

echo "== case 1: nobody edited the conffile, the new version changes it"
fresh
upgrade demo_1.2.deb

echo "== case 2: the admin edited it, the new version ships the same conffile"
fresh
echo "level=5" > /etc/demo.conf
echo "edited" > /usr/share/demo/data
upgrade demo_1.1.deb

echo "== case 3: the admin edited it, the new version changes it"
fresh
echo "level=5" > /etc/demo.conf
upgrade demo_1.2.deb
dpkg --configure -a < /dev/null > /dev/null 2>&1

echo "== case 4: as case 3, with --force-confold"
fresh
echo "level=5" > /etc/demo.conf
upgrade --force-confold demo_1.2.deb

echo "== case 5: as case 3, with --force-confnew"
fresh
echo "level=5" > /etc/demo.conf
upgrade --force-confnew demo_1.2.deb
