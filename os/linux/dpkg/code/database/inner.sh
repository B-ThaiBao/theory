#!/bin/bash
# Runs as root inside the container started by run.sh.
set -uo pipefail
. /code/mkdeb.sh
trap 'chown -R "$(stat -c %u:%g /work)" /work' EXIT

mkdeb demo 1.0 -s -c "level=1"
dpkg -i /work/pkgs/demo_1.0.deb > /dev/null

echo "== dpkg -s of a package that is not installed"
dpkg -s nosuch 2>&1 | sed 's/^/  /'
echo "  exit ${PIPESTATUS[0]}"
echo "== control members of the .deb"
dpkg-deb --ctrl-tarfile /work/pkgs/demo_1.0.deb | tar -t | sed 's/^/  /'
echo "== /var/lib/dpkg"
ls -p /var/lib/dpkg | sed 's/^/  /'
echo "== stanza of demo in /var/lib/dpkg/status"
awk '/^Package: demo$/,/^$/' /var/lib/dpkg/status | sed 's/^/  /'
echo "== /var/lib/dpkg/info/demo.*"
ls /var/lib/dpkg/info/demo.* | sed 's/^/  /'
echo "== demo.list"
sed 's/^/  /' /var/lib/dpkg/info/demo.list
echo "== demo.md5sums"
sed 's/^/  /' /var/lib/dpkg/info/demo.md5sums
echo "== demo.conffiles"
sed 's/^/  /' /var/lib/dpkg/info/demo.conffiles
echo "== dpkg -S /usr/share/demo/data"
dpkg -S /usr/share/demo/data | sed 's/^/  /'

echo "== dpkg --verify after editing a plain file and the conffile"
echo edited > /usr/share/demo/data
echo "level=2" > /etc/demo.conf
dpkg --verify demo | sed 's/^/  /'

echo "== dpkg -r demo"
dpkg -r demo > /dev/null
echo "  status: $(dpkg-query -W -f='${Status}' demo)"
echo "  /etc/demo.conf: $(cat /etc/demo.conf)"
ls /var/lib/dpkg/info/demo.* | sed 's/^/  /'
echo "  demo.list: $(tr '\n' ' ' < /var/lib/dpkg/info/demo.list)"
echo "== dpkg -s demo, in state config-files"
dpkg -s demo | sed 's/^/  /'
echo "== dpkg -P demo"
dpkg -P demo > /dev/null
echo "  status: $(dpkg-query -W -f='${Status}' demo 2>&1)"
ls /etc/demo.conf /var/lib/dpkg/info/demo.* 2>&1 | sed 's/^/  /' || true
