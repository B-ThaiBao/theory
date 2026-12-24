#! /bin/bash
#

set -eE
trap 'echo ERR: in $0 on line $LINENO' ERR

if test "$#" -lt 3; then
    echo "Usage: $0 directory file_pattern root_path version mdd-dd.tgz_path"
    echo "  mdd-dd.tgz_path (optional): its sha256 + size are added to dd_file"
    echo "  (FD-7085 - package metadata for CM10). Defaults to <dir-of-arg1>/mdd-dd.tgz."
    exit 1
fi

if [[ ! -d $1 ]]; then
    echo "$1 is not a available"
    exit 1
fi

directory=`readlink -f $1`
file_pattern=$2
root_path=$3
version=$4
tgz_path=$5   # FD-7085 | optional path to mdd-dd.tgz for whole-file sha256 + size
# FD-7085 | When not passed explicitly, fall back to the conventional sibling of the
# image dir (<dir-of-$1>/mdd-dd.tgz). Lets every builder emit sha256+size without a
# per-build TeamCity change. The -f guard below still skips it if the tgz isn't ready.
if [[ -z "$tgz_path" ]]; then
    tgz_path="$(dirname "$directory")/mdd-dd.tgz"
fi

hash_file_new() {
    hash_method=sha1sum
    local directory="$1"      # directory
    local file="$2"           # file
    local file_pattern=$3     # regex pattern to filter file name
    local root_path=$4        # assume the root path use to append

    # if not match the pattern then continue next file
    if [[ ! -z $file_pattern ]]; then
        if [[ ! $file =~ $file_pattern ]]; then
            return
        fi
    fi

    local file_size=$(stat -c  %s "${directory}${file}")

    # if not match the pattern then continue next file
    local diskplay_path=${file:1}
    if [[ ! -z $root_path ]]; then
        diskplay_path=$root_path/${file:1}
    fi

    local hash
    hash=$($hash_method ${directory}${file} | awk '{print $1}')

    echo "  - path: "${diskplay_path}
    echo "    file_size: "${file_size}
    echo "    sha1: " ${hash}
}

export -f hash_file_new

# FD-7085 | release_date is the build epoch; sha256/size cover the whole
# mdd-dd.tgz (emitted when the tgz exists, via $5 or the derived sibling path).
# mdd-dd.yml is signed as a whole file (sign-aws-mdd-pkg.dd.sh), so these fields
# are covered automatically.
release_date=$(date +%s)
echo "---"
echo "dd_file:"
echo "  - name: " "mdd-dd.tgz"
echo "    version: " ${version}
echo "    release_date: " ${release_date}
if [[ -n "$tgz_path" && -f "$tgz_path" ]]; then
    tgz_sha256=$(sha256sum "$tgz_path" | awk '{print $1}')
    tgz_size=$(stat -c %s "$tgz_path")
    echo "    sha256: " ${tgz_sha256}
    echo "    size: " ${tgz_size}
fi

# files
echo "files:"
find $directory -type f -exec bash -c "file={}; hash_file_new \"$directory\" \"\${file:${#directory}}\" \"$file_pattern\" \"$root_path\"" \;
echo "..."
