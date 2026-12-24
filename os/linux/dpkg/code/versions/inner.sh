#!/bin/bash
# Runs inside the container started by run.sh.
set -uo pipefail
export LC_ALL=C

by_dpkg() {
    if dpkg --compare-versions "$1" lt "$2"; then echo '<'
    elif dpkg --compare-versions "$1" eq "$2"; then echo '='
    else echo '>'; fi
}

# $3 holds the sort options; -u keeps one line when sort finds the two equal
by_sort() {
    local n first
    n=$(printf '%s\n%s\n' "$1" "$2" | sort $3 -u | wc -l)
    first=$(printf '%s\n%s\n' "$1" "$2" | sort $3 | head -n 1)
    if [ "$n" = 1 ]; then echo '='
    elif [ "$first" = "$1" ]; then echo '<'
    else echo '>'; fi
}

echo "dpkg $(dpkg-query -W -f='${Version}' dpkg), $(sort --version | head -n 1)"
printf '%-28s %-28s %-5s %-8s %s\n' a b dpkg 'sort -V' sort
while read -r a b; do
    printf '%-28s %-28s %-5s %-8s %s\n' "$a" "$b" "$(by_dpkg "$a" "$b")" \
        "$(by_sort "$a" "$b" -V)" "$(by_sort "$a" "$b" '')"
done <<'EOF'
4.4.9 4.4.11
4.4.11.999 4.4.11.1002
007 7
1.0~rc1 1.0
1.0 1.0+b1
1.0 1.0-1
1.0 1.0-0
1.0a 1.0.1
1:0.9 1.0
2:1.0 10.0
1.0+b1 1.0-1
2.1.5-1ubuntu6~22.04.4 2.1.5-1ubuntu6
1.1.2-8ubuntu1~24.04.2 1.1.2-8ubuntu1~24.04.2+mdd1
1.1.2-8ubuntu1~24.04.2+mdd1 1.1.2-8ubuntu1~24.04.3
EOF

echo "== exit status of dpkg --compare-versions"
dpkg --compare-versions 4.4.9 lt 4.4.11; echo "  4.4.9 lt 4.4.11 -> $?"
dpkg --compare-versions 4.4.11 lt 4.4.9; echo "  4.4.11 lt 4.4.9 -> $?"
dpkg --compare-versions '' lt 1.0; echo "  '' lt 1.0 -> $?"
dpkg --compare-versions '' lt-nl 1.0; echo "  '' lt-nl 1.0 -> $?"
dpkg --compare-versions abc lt 1.0; echo "  abc lt 1.0 -> $?"

dir=$(mktemp -d)
cd "$dir"
echo "== the last name of ls -v and of ls, among three MDD packages"
touch ometadefender-drive-4.4.9.10102-Linux.deb ometadefender-drive-4.4.11.999-Linux.deb \
    ometadefender-drive-4.4.11.1002-Linux.deb
echo "  ls -v | tail -n 1: $(ls -v *.deb | tail -n 1)"
echo "  ls    | tail -n 1: $(ls *.deb | tail -n 1)"

echo "== the same, with the OS debs of fs/packages/mdd in the directory"
touch gdb_15.1-1ubuntu1~24.04.1_amd64.deb iio-sensor-proxy_3.3-0ubuntu6_amd64.deb \
    libbabeltrace1_1.5.11-3build3_amd64.deb libdebuginfod-common_0.190-1.1ubuntu0.1_all.deb \
    libdebuginfod1t64_0.190-1.1ubuntu0.1_amd64.deb libipt2_2.0.6-1build1_amd64.deb \
    libnetplan1_1.1.2-8ubuntu1~24.04.2+mdd1_amd64.deb libnvpair3linux_2.1.5-1ubuntu6~22.04.4_amd64.deb \
    libsource-highlight-common_3.1.9-4.3build1_all.deb libsource-highlight4t64_3.1.9-4.3build1_amd64.deb \
    libuutil3linux_2.1.5-1ubuntu6~22.04.4_amd64.deb libzfs4linux_2.1.5-1ubuntu6~22.04.4_amd64.deb \
    libzpool5linux_2.1.5-1ubuntu6~22.04.4_amd64.deb netplan-generator_1.1.2-8ubuntu1~24.04.2+mdd1_amd64.deb \
    netplan.io_1.1.2-8ubuntu1~24.04.2+mdd1_amd64.deb python3-netplan_1.1.2-8ubuntu1~24.04.2+mdd1_amd64.deb \
    systemd-zram-generator_0.3.2-1_amd64.deb xinput_1.6.3-1build2_amd64.deb \
    zfs-zed_2.1.5-1ubuntu6~22.04.4_amd64.deb zfsutils-linux_2.1.5-1ubuntu6~22.04.4_amd64.deb
ls -v *.deb | tail -n 3 | sed 's/^/  /'
