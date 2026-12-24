#!/bin/bash
# Runs as root inside the container started by run.sh.
set -uo pipefail
. /code/mkdeb.sh
trap 'chown -R "$(stat -c %u:%g /work)" /work' EXIT

mkdeb demo 1.0 -s
mkdeb demo 1.1 -s
mkdeb demo 1.2 -s -f 1
mkdeb slow 1.0 -s
sed -i '2i [ -e /work/slow.flag ] && sleep 30' /work/build/slow_1.0/DEBIAN/preinst
dpkg-deb --root-owner-group --build /work/build/slow_1.0 /work/pkgs/slow_1.0.deb > /dev/null
cd /work/pkgs

run() {
    echo "== $*"
    "$@" 2>&1
    echo "   exit $?"
}
state() {
    echo "   status: $(dpkg-query -W -f='${Status} ${Version}' "$1" 2>&1)"
}

echo "dpkg $(dpkg-query -W -f='${Version}' dpkg)"
run dpkg -i demo_1.0.deb
state demo
run dpkg -i demo_1.0.deb
run dpkg -i --skip-same-version demo_1.0.deb
run dpkg -i demo_1.1.deb
state demo
run dpkg -i --refuse-downgrade demo_1.0.deb
state demo
run dpkg -i demo_1.0.deb
state demo
dpkg -i demo_1.1.deb > /dev/null
run dpkg -r demo
state demo
run dpkg -P demo
state demo

echo "== two phases: --unpack, then --configure"
run dpkg --unpack demo_1.0.deb
state demo
run dpkg --configure demo
state demo
dpkg -P demo > /dev/null

echo "== a package whose postinst fails"
dpkg -i demo_1.1.deb > /dev/null
run dpkg -i demo_1.2.deb
state demo
run dpkg -i --skip-same-version demo_1.2.deb
state demo
run dpkg --configure -a
state demo
dpkg -P demo > /dev/null 2>&1

echo "== dpkg killed while the preinst of a first install runs (power loss)"
touch /work/slow.flag
(dpkg -i slow_1.0.deb; true) > /dev/null 2>&1 &
pid=$!
sleep 3
pkill -KILL -x dpkg
pkill -KILL -f preinst || true
wait $pid
rm /work/slow.flag
state slow
run dpkg -i --skip-same-version slow_1.0.deb
state slow

echo "== the status dpkg has recorded when each script runs"
mkdeb st 1.0 -s -q
mkdeb st 1.1 -s -q
cd /work/pkgs
for step in "-i st_1.0.deb" "-i st_1.1.deb" "-r st" "-P st"; do
    echo "== dpkg $step"
    dpkg $step 2>&1 | grep -E '^  >>|^(Unpacking|Setting|Removing|Purging)'
    echo "   then: $(dpkg-query -W -f='${db:Status-Status}' st 2>&1)"
done
