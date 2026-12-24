#!/bin/bash

echo Add user inside docker....
#useradd mddDocker
#passwd -d mddDocker
#usermod -aG  sudo mddDocker
#su - mddDocker

#chown mddDocker /opt/Metadefender
ls -alh $1


echo Setup environment...
apt-get update
apt-get install -y parted udev file uuid-runtime \
 	dosfstools ntfs-3g squashfs-tools libssl-dev curl libhivex-bin u-boot-tools

cd $1/fs/data/updates
version=$(dpkg-deb -f smc-linux.deb Version)

# Name the TeamCity build after the smc-linux.deb this image is built from, so the
# image build and the deb inside it carry the same version. The deb comes from another
# TC project as an artifact dependency, so this is the only place the image build
# learns its version -- it is already read here for the .deb symlink and smc.img.yml.
#
# Emitted from inside the container on purpose: docker run streams this script's stdout
# straight into the build log, so TeamCity sees the service message. A Debian Version
# may only contain alphanumerics and . + - : ~ , none of which TeamCity requires
# escaping for, so the value needs no quoting beyond the single quotes.
#
# Guarded because this script has no `set -e`: a failed dpkg-deb would otherwise leave
# $version empty and set the build number to the empty string.
if [ -z "$version" ]; then
    echo "ERR: no Version field in $1/fs/data/updates/smc-linux.deb"
    exit 1
fi
echo "##teamcity[buildNumber '${version}']"

ln -s smc-linux.deb ometadefender-smc-flash-${version}-Linux.deb
$1/scripts/make_dist.sh $1
rm ometadefender-smc-flash-${version}-Linux.deb

# FD-8079: embed the OPD upgrade payload in the deb, so an a80r can upgrade its whole
# image from the deb alone. smc-linux.deb's postinst stages and applies whatever it finds
# in /opt/smc-linux/opd-upgrade; the backend is not involved.
#
# Done here rather than in mdd-drive-smc's build.sh because this is the only place where
# both halves exist: make_dist.sh builds smc-pkg.tgz FROM the deb, so the payload cannot
# exist when the deb is built, and the mdd-drive-smc job has no copy of it either -- the
# deb arrives here as an artifact dependency.
#
#   in   $1/fs/data/updates/smc-linux.deb   the deb, from the other TC project
#        $1/fs/dist/smc-pkg.{tgz,yml}       written by make_dist.sh just above
#   out  $1/fs/dist/smc-linux.deb           the same deb, carrying the payload
#        $1/fs/dist/smc-linux.yml           its manifest
#
# A repack keeps the control data byte for byte, so Package:, Version: and the maintainer
# scripts are the ones that were built and tested. --root-owner-group is not optional:
# dpkg-deb -R extracts as the invoking user and --build would record THAT ownership, so a
# repack by a non-root user silently turns every root/root entry into <user>/<user>.
# -z0 stores: the payload is an already-gzipped 2 GB tarball, and xz has nothing to win.
#
# The embedded smc-pkg.yml does NOT need to be signed. VerifyYmlFile only guards the
# backend's download path; here the yml is read for its version (postinst's
# already-applied check) and copied into the staged tree by stage-upgrade.sh.
echo "Embed the OPD upgrade package in smc-linux.deb"
embed_dir=$(mktemp -d)
if ! dpkg-deb -R $1/fs/data/updates/smc-linux.deb $embed_dir; then
    echo "ERR: cannot unpack $1/fs/data/updates/smc-linux.deb"
    rm -rf $embed_dir
    exit 1
fi
mkdir -p $embed_dir/opt/smc-linux/opd-upgrade
cp $1/fs/dist/smc-pkg.tgz $1/fs/dist/smc-pkg.yml $embed_dir/opt/smc-linux/opd-upgrade/
if ! dpkg-deb --root-owner-group -Zxz -z0 --build $embed_dir $1/fs/dist/smc-linux.deb; then
    echo "ERR: cannot build $1/fs/dist/smc-linux.deb"
    rm -rf $embed_dir
    exit 1
fi
rm -rf $embed_dir

# Its manifest, same shape generate_yml.sh produces for the plain deb.
deb_sha=$(sha256sum $1/fs/dist/smc-linux.deb | awk -F ' ' '{print $1}')
deb_size=$(stat -c %s $1/fs/dist/smc-linux.deb)
cat > $1/fs/dist/smc-linux.yml << EOF
files:
  - path: smc-linux.deb
    version: ${version}
    sha256: ${deb_sha}
    release_date: $(date +%s)
    size: ${deb_size}
EOF
echo "  smc-linux.deb  ${deb_size} bytes  (payload $(stat -c %s $1/fs/dist/smc-pkg.tgz) bytes)"

echo Remove old mdd-vusb folder
rm -rf ~/mdd-vusb
mkdir -p ~/mdd-vusb

smc_img=~/mdd-vusb/smc.img
echo Setup virtual usb

# Same loop device scripts/gen_dd.sh has used for the MDD image for years. make_disk.sh
# creates the partition nodes itself (there is no udev in a container), so nothing has
# to be set up here beyond the backing file and the binding.
loop_dev=/dev/loop240
umount ${loop_dev}* 2>/dev/null || true
losetup -d $loop_dev 2>/dev/null || true
truncate -s 6G "$smc_img"
if ! losetup $loop_dev "$smc_img"; then
    echo "ERR: could not set up $loop_dev for $smc_img"
    exit 1
fi
echo "Using $loop_dev"

loop_dev=/dev/loop240
losetup $loop_dev $smc_img

echo make disk on vusb
# prod_id drives both outputs and they need different values, so order matters:
# make_dist.sh ran above with prod_id=smc and produced the smc-pkg upgrade package;
# the disk written here is the flasher, so it carries smc-flash.
echo smc-flash > $1/fs/os/prod_id

# cd first: make_disk.sh resolves everything relative to itself -- ../fs/os/prod_id,
# ../fs/os/opd_board, ../fs/os/live/filesystem.squashfs, ../fs/data, ./prod-scripts,
# ./make_boot.sh -- so an absolute path gets past "No such file" and then fails on
# ../fs/os/prod_id instead. gen_dd.sh does the same cd before its own call.
cd $1/scripts
# Checked: this script has no `set -e`, so a refused make_disk.sh otherwise reached
# "Build Creators successfully!" and exit 0, shipping 6 GB of zeros as a good artifact.
if ! bash make_disk.sh $loop_dev; then
    echo "ERR: make_disk.sh failed on $loop_dev"
    losetup -d "$loop_dev" || true
    exit 1
fi

# Release the loop before reading the image back so a build cannot leak a device.
losetup -d "$loop_dev" || true

echo Build .tgz file
pigz -1 -p 12 < $smc_img > /opt/Metadefender/fs/dist/smc.img.gz
sha=$(sha256sum /opt/Metadefender/fs/dist/smc.img.gz | awk -F ' ' '{print $1}')
size=$(stat -c %s /opt/Metadefender/fs/dist/smc.img.gz)

cat > /opt/Metadefender/fs/dist/smc.img.yml << EOF
---
files:
  - path: smc.img.gz
    version: ${version}
    sha256: ${sha}
    size: ${size}
...
EOF

# Six artifacts leave this build and all are consumed downstream, so check them here
# rather than let a half-built dist reach the artifact tab:
#   smc-pkg.tgz   / smc-pkg.yml    the product upgrade package (written by make_dist.sh)
#   smc.img.gz    / smc.img.yml    the SD flasher image
#   smc-linux.deb / smc-linux.yml  the deb with that package embedded
for f in smc-pkg.tgz smc-pkg.yml smc.img.gz smc.img.yml smc-linux.deb smc-linux.yml; do
    artifact=$1/fs/dist/$f
    if [ ! -s "$artifact" ]; then
        echo "ERR: missing or empty artifact: $artifact"
        exit 1
    fi
    echo "  $f  $(stat -c %s "$artifact") bytes"
done

echo "Build artifacts complete (version ${version})"
