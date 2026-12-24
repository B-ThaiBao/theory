# Sourced by the labs. mkdeb <name> <version> [options] builds /work/pkgs/<name>_<version>.deb
#   -s         add preinst, postinst, prerm, postrm; each prints its own call
#   -q         with -s: each script also prints the package status dpkg has recorded
#   -f <code>  postinst exits with <code>
#   -c <text>  ship /etc/<name>.conf with <text> and list it in DEBIAN/conffiles
#   -d <text>  content of /usr/share/<name>/data (default: "data <version>")
mkdeb() {
    local name=$1 ver=$2 scripts=0 query=0 fail=0 conf="" data="data $2" opt
    shift 2
    OPTIND=1
    while getopts "sqf:c:d:" opt; do
        case $opt in
            s) scripts=1 ;;
            q) query=1 ;;
            f) fail=$OPTARG ;;
            c) conf=$OPTARG ;;
            d) data=$OPTARG ;;
        esac
    done
    local dir=/work/build/${name}_$ver
    mkdir -p "$dir/DEBIAN" "$dir/usr/share/$name" /work/pkgs
    echo "$data" > "$dir/usr/share/$name/data"
    cat > "$dir/DEBIAN/control" <<EOF
Package: $name
Version: $ver
Architecture: all
Maintainer: lab <lab@example.com>
Description: toy package for the dpkg note
EOF
    if [ -n "$conf" ]; then
        mkdir -p "$dir/etc"
        echo "$conf" > "$dir/etc/$name.conf"
        echo "/etc/$name.conf" > "$dir/DEBIAN/conffiles"
    fi
    if [ "$scripts" = 1 ]; then
        local s
        for s in preinst postinst prerm postrm; do
            cat > "$dir/DEBIAN/$s" <<EOF
#!/bin/sh
printf '  >> [$ver] %s' "\$0"
for a in "\$@"; do printf " '%s'" "\$a"; done
[ $query = 0 ] || printf '   (%s)' "\$(dpkg-query -W -f='\${db:Status-Status}' $name)"
echo
EOF
            chmod 755 "$dir/DEBIAN/$s"
        done
        [ "$fail" = 0 ] || echo "exit $fail" >> "$dir/DEBIAN/postinst"
    fi
    dpkg-deb --root-owner-group --build "$dir" "/work/pkgs/${name}_$ver.deb" > /dev/null
}
