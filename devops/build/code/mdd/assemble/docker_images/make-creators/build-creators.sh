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
	dosfstools ntfs-3g squashfs-tools grub2-common \
	grub-pc-bin pigz grub-efi-amd64 grub-efi libssl-dev curl libhivex-bin

cd $1/fs/data/updates
version=$(ls $1/fs/data/updates | grep ometadefender-drive | awk '{print $1}' | cut -d'-' -f3)
ln -s ometadefender-drive-${version}-Linux.deb ometadefender-mdd-${version}-Linux.deb
# FD-8173: this script has no `set -e`. make_dist.sh refuses to pack Git LFS pointers, and a
# refusal must stop the build here, not fall through to gen_dd.sh and an image built anyway.
if ! $1/scripts/make_dist.sh $1; then
    echo "ERR: make_dist.sh failed"
    rm -f ometadefender-mdd-${version}-Linux.deb
    exit 1
fi
pwd
rm ometadefender-mdd-${version}-Linux.deb

echo Remove old mdd-vusb folder
rm -rf ~/mdd-vusb

echo Setup virtual usb
echo ./make_vusb.sh 57G /dev/loop240
#/opt/Metadefender/scripts/make_vusb.sh 57G /dev/loop240

echo Build .dd and .tgz file
echo $1/script/gen_dd.sh 57G /dev/loop240 /mdd-drive-root mdd-pkg.dd
if ! $1/scripts/gen_dd.sh 57G /dev/loop240 $1 mdd-pkg.dd; then
    echo "ERR: gen_dd.sh failed"
    exit 1
fi
#$1/scripts/make_dist.sh $1
