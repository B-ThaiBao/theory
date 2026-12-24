#! /bin/bash
# Associate loop device with development disk image file, and
# setup up VBox create corresponding VBox vmdk file

set -eE
trap 'echo ERR: in $0 on line $LINENO' ERR

# FD-7728.1: bash's default (non-dotglob) glob semantics silently drop
# dot-prefixed entries (fs/data/.OPSWAT) from any `fs/data/*`-style
# expansion in this script -- both the packaging tar below and the
# per-directory touch loop that normalizes timestamps before packaging.
# Enabled globally, not just around the tar line, so dotfiles/dot-dirs
# under fs/data get the same timestamp normalization as everything else,
# not just inclusion in the archive.
shopt -s dotglob

if [ ! -z "$SUDO_USER" ]; then
    HOME=$(getent passwd $SUDO_USER | cut -d: -f6)
fi

if test "$#" -ne 1; then
    echo "Usage: $0 ~/git/opd"
    exit 1
fi

pushd .

opdsrc=`readlink -f $1`

OPSWAT_PRODUCT=$(head -1 $opdsrc/fs/os/prod_id)
if [[ ${OPSWAT_PRODUCT} == "" ]]; then
	echo "OPSWAT_PRODUCT is empty" >&2
    exit 1
fi

if ! compgen -G "$opdsrc/fs/data/updates/ometadefender-${OPSWAT_PRODUCT}*.deb" > /dev/null; then
    echo "product package file ometadefender-${OPSWAT_PRODUCT}*.deb not exists" >&2
    exit 1
fi

cd $opdsrc/scripts
chmod a+rx prod-scripts/*.sh prod-scripts/*startup prod-scripts/*xstartup prod-scripts/lxde-startup

for dir_in_data in $opdsrc/fs/data/*/; do
    cd "$dir_in_data"
    find . -exec touch '{}' \;
done

cd $opdsrc/scripts/prod-scripts
find . -exec touch '{}' \;
touch $opdsrc/fs/os/live/filesystem.squashfs

cd $opdsrc
# compatible with old distro
if [[ -d scripts/mdd-scripts ]]; then
    mdd_scripts=scripts/mdd-scripts
fi
# help for older distro to upgrade
unsquashfs -d . -f fs/os/live/filesystem.squashfs scripts/opd-scripts/stage-upgrade-next.sh
unsquashfs -d . -f fs/os/live/filesystem.squashfs scripts/opd-scripts/trigger-upgrade-helper.sh
unsquashfs -d . -f fs/os/live/filesystem.squashfs scripts/opd-scripts/migrate-staging-*.sh

mkdir -p $opdsrc/fs/dist/

# FD-8173: refuse to pack a Git LFS pointer in place of a real file. These are the tar inputs
# below; the check follows symlinks as tar -h does (fs/data/updates links to packages/<prod>).
bash $opdsrc/scripts/Helper/check_lfs_materialized.sh fs/data fs/os/live/filesystem.squashfs \
    scripts/prod-scripts $mdd_scripts scripts/opd-scripts scripts/make_disk.sh scripts/make_boot.sh

tar -cvhf - fs/data/* \
fs/os/live/filesystem.squashfs scripts/prod-scripts $mdd_scripts scripts/opd-scripts \
scripts/make_disk.sh scripts/make_boot.sh | pigz -1 -p 8 > $opdsrc/fs/dist/${OPSWAT_PRODUCT}-pkg.tgz

deb_prod=`readlink -f $opdsrc/fs/data/updates/ometadefender-${OPSWAT_PRODUCT}*.deb`
version=$(dpkg-deb -I ${deb_prod} | grep Version |  awk -F ' ' '{print $2}')
sha=$(sha256sum fs/dist/${OPSWAT_PRODUCT}-pkg.tgz | awk -F ' ' '{print $1}')
size=$(stat -c %s fs/dist/${OPSWAT_PRODUCT}-pkg.tgz)

# FD-8131: never overwrite a signed template. mdd's fs/dist/mdd-pkg.yml is checked in
# with min_cm_ver and a `signature:` placeholder that TeamCity's tc_modify_yml.sh and
# sign_aws.sh edit in place; replacing it with the generated yml below left nothing for
# sign_aws.sh to replace, so 4.4.11 shipped an unsigned mdd-pkg.yml. Products without a
# signed template (smc) get the generated yml, refreshed on every run.
pkg_yml=$opdsrc/fs/dist/${OPSWAT_PRODUCT}-pkg.yml
if grep -q '^signature:' "$pkg_yml" 2>/dev/null; then
    echo "keeping signed template $pkg_yml"
else
cat > $pkg_yml << EOF
---
files:
  - path: ${OPSWAT_PRODUCT}-pkg.tgz
    version: ${version}
    sha256: ${sha}
    size: ${size}
...
EOF
fi

popd

echo "Successfully"
