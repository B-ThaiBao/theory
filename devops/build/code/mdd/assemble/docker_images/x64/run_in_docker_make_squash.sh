#! /bin/bash
#

apt-get update
apt-get install -y debootstrap squashfs-tools
cd /opt/Metadefender/scripts
./chroot-make-squash.sh .. ../tc-build
