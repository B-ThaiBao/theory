#!/bin/bash
# Runs as root inside the containers started by run.sh. $1: build or drive; $2, $3, $4: file
# names under /debs (new MDD package, older MDD package, MetaDefender Core package).
set -uo pipefail
side=$1 new=$2 old=$3 core=$4
TIMEFORMAT='   %R s'
. /etc/os-release
echo "== $side side: $PRETTY_NAME, dpkg $(dpkg-query -W -f='${Version}' dpkg)"

if [ "$side" = build ]; then
    echo "== dpkg-deb -R $new deb-mdd   (gen_dd.sh, line 41)"
    cd /tmp
    time dpkg-deb -R "/debs/$new" deb-mdd
    ls deb-mdd deb-mdd/DEBIAN | sed 's/^/  /'
    ls -l deb-mdd/opt/ometadefender-drive/mdd | awk '{print "  " $1, $5, $NF}'
    echo "  database: $(dpkg-query -W -f='${Version}' ometadefender-drive 2>&1)"
    exit 0
fi

cd /debs
for f in "$new" "$core"; do
    echo "== control members of $f"
    dpkg-deb --ctrl-tarfile "$f" | tar -t | sed 's/^/  /'
done
echo "== $core: the argument checks in its scripts"
dpkg-deb --ctrl-tarfile "$core" | tar -xO ./postinst | sed -n '80,82p;85,89p' | sed 's/^/  postinst: /'
dpkg-deb --ctrl-tarfile "$core" | tar -xO ./prerm | sed -n '1,4p' | sed 's/^/  prerm:    /'
dpkg-deb --ctrl-tarfile "$core" | tar -xO ./postrm | sed -n '1p;32p' | sed 's/^/  postrm:   /'

echo "== dpkg -i --refuse-downgrade --skip-same-version $new   (not installed yet)"
time dpkg -i --refuse-downgrade --skip-same-version "$new" > /dev/null
echo "  files in ometadefender-drive.list: $(wc -l < /var/lib/dpkg/info/ometadefender-drive.list)"
echo "  lines in ometadefender-drive.md5sums: $(wc -l < /var/lib/dpkg/info/ometadefender-drive.md5sums)"
echo "  du --apparent-size: $(du -s --apparent-size --block-size=1K /opt/ometadefender-drive | cut -f1) KiB"
echo "== the same command again"
time dpkg -i --refuse-downgrade --skip-same-version "$new"
echo "== the same file without --skip-same-version"
time dpkg -i --refuse-downgrade "$new" > /dev/null
echo "== the older package"
time dpkg -i --refuse-downgrade --skip-same-version "$old"
echo "== the ometadefender-drive stanza in /var/lib/dpkg/status"
awk '/^Package: ometadefender-drive$/,/^$/' /var/lib/dpkg/status | sed 's/^/  /'
