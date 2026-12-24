#!/bin/bash
# The image package and its manifest, without root.
# Build side: chunks from mdd WriteImageWithHoles, mdd-dd.tgz, and mdd-dd.yml from MDD's own
# gen-manifest-mdd-pkg.dd.sh. CI signs the manifest with scripts/Helper/sign-aws-mdd-pkg.dd.sh
# and a key kept in AWS; here a throwaway RSA key signs it with the same commands.
# DTK side, in shell: the three checks of Upgrade.cpp, then three kinds of damage.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
gen=$here/../mdd/scripts/prod-scripts/gen-manifest-mdd-pkg.dd.sh
mdd=${MDD:-$HOME/Projects/github/mdd-drive-root/build-vscode/Debug/mdd}
work=$(mktemp -d -p /dev/shm)
trap 'rm -rf "$work"' EXIT
cd "$work"

# a 256 MiB ext4 image holding 3 files: mkfs.ext4 -d fills it from a folder
mkdir files
head -c 3M /dev/urandom > files/a.bin
head -c 1M /dev/urandom > files/b.bin
echo hello > files/c.txt
mkfs.ext4 -q -F -d files disk.img 256M > /dev/null

mkdir -p pkg/mdd-pkg.dd pkg/partition-layout-info
(cd pkg/mdd-pkg.dd && "$mdd" WriteImageWithHoles "$work/disk.img")
echo '{"partitiontable": {}}' > pkg/partition-layout-info/sfdisk.json
tar -C pkg -czf mdd-dd.tgz partition-layout-info mdd-pkg.dd
echo "== mdd-pkg.dd: $(ls pkg/mdd-pkg.dd | wc -l) chunks, mdd-dd.tgz: $(stat -c %s mdd-dd.tgz) bytes"

bash "$gen" pkg/mdd-pkg.dd "" "" 4.4.11.0 mdd-dd.tgz > mdd-dd.yml
openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:4096 -out key.pem 2> /dev/null
openssl pkey -in key.pem -pubout -out pub.pem
# sign-aws-mdd-pkg.dd.sh lines 38-41
signature=$(openssl dgst -sha256 -hex -sign key.pem mdd-dd.yml | cut -d ' ' -f 2)
echo "---" >> mdd-dd.yml
echo "signature: $signature" >> mdd-dd.yml
echo "..." >> mdd-dd.yml
echo "== mdd-dd.yml"
sed -E 's/^(signature: .{16}).*/\1... (1024 hex digits)/' mdd-dd.yml

# Upgrade::VerifyDrivePackage, tar, Upgrade::VerifyDriveImage. VerifyGenericYamlFile (SignYaml.h)
# checks the signature over every byte before the second document.
check() {
    local cut
    cut=$(grep -b -x -- '---' mdd-dd.yml | sed -n 2p | cut -d: -f1)
    head -c "$cut" mdd-dd.yml > signed.bin
    sed -n 's/^signature: //p' mdd-dd.yml | xxd -r -p > sig_in.bin
    echo "  signature over the first $cut bytes: $(openssl dgst -sha256 -verify pub.pem -signature sig_in.bin signed.bin 2>&1 | tail -n 1)"
    local size sha
    size=$(sed -n 's/^    size: *//p' mdd-dd.yml)
    sha=$(sed -n 's/^    sha256: *//p' mdd-dd.yml)
    if [ "$(stat -c %s mdd-dd.tgz)" = "$size" ] && [ "$(sha256sum < mdd-dd.tgz | cut -c1-64)" = "$sha" ]; then
        echo "  mdd-dd.tgz size and sha256: match"
    else
        echo "  mdd-dd.tgz size and sha256: mismatch"
    fi
    rm -rf upgrade
    mkdir upgrade
    tar -xzf mdd-dd.tgz -C upgrade
    [ -n "${1:-}" ] && "$@"
    awk '/^  - path:/ {p = $3} /^    sha1:/ {print p, $2}' mdd-dd.yml | sort > want.txt
    (cd upgrade/mdd-pkg.dd && for f in *; do echo "$f $(sha1sum < "$f" | cut -c1-40)"; done) | sort > got.txt
    if cmp -s want.txt got.txt; then
        echo "  sha1 of $(wc -l < got.txt) extracted files: match"
    else
        echo "  sha1 of extracted files: mismatch: $(comm -3 want.txt got.txt | awk '{print $1}' | sort -u | xargs)"
    fi
}

echo "== DTK checks"
check
first=$(ls pkg/mdd-pkg.dd | sort -n | sed -n 2p)
flip() { printf 'X' | dd of="upgrade/mdd-pkg.dd/$first" bs=1 seek=100 conv=notrunc status=none; }
extra() { echo junk > upgrade/mdd-pkg.dd/99999; }
echo "== one byte changed in chunk $first after extraction"
check flip
echo "== one extra file in mdd-pkg.dd"
check extra
echo "== the sha1 of chunk $first in mdd-dd.yml edited by hand"
old=$(awk -v p="$first" '$0 == "  - path: " p {f = 1} f && /sha1:/ {print $2; exit}' mdd-dd.yml)
sed -i "s/$old/$(echo "$old" | tr '0-9a-f' '1-9a-f0')/" mdd-dd.yml
check
