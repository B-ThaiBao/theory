#!/bin/bash
#

set -eE 
trap 'echo ERR: in $0 on line $LINENO' ERR
ls /root > /dev/null

if [ ! -z "$SUDO_USER" ]; then
    HOME=$(getent passwd $SUDO_USER | cut -d: -f6)
fi

if test "$#" -ne 3 ; then
    echo "Usage: $0 ~/opd-vusb/opd /dev/loop240 ~/opd-vusb/mnt"
    exit 1
fi

squash_mount=$1
disk=$2
disk_root=$3
mount_efi=${disk_root}/efi
mount_os=${disk_root}/os

echo "setup chroot environment"
umount ${squash_mount}/{dev,sys,proc,mnt} || true
mount --bind /dev ${squash_mount}/dev
mount --bind /sys ${squash_mount}/sys
mount --bind /proc ${squash_mount}/proc
mount --bind ${mount_efi} ${squash_mount}/mnt
echo "install grub boot loader"
chroot ${squash_mount} /bin/bash -x <<EOF
    /usr/sbin/grub-install --target=i386-pc --boot-directory=/mnt/boot --recheck ${disk}
    /usr/sbin/grub-install --target=x86_64-efi --efi-directory=/mnt --boot-directory=/mnt/boot --removable --recheck
EOF
umount ${squash_mount}/{dev,sys,proc}
while [[ $(lsof -t +D ${squash_mount}/mnt | wc -c) -ne 0 ]]; do sleep 1s; done # wait antivirus scan efi files(eg: wdavdaemo Microsoft Defender for Endpoint)
umount ${squash_mount}/mnt

echo "restore grub files to pass integrity check"
cp -rf ${squash_mount}/{boot,EFI} ${mount_efi}/

echo "special file for grub to find 3rd partition"
touch ${mount_os}/MetaDefender_Live

echo "setup grub config file"
cp ${squash_mount}/boot/grub/*.cfg ${mount_efi}/boot/grub/
cp ${mount_efi}/boot/grub/grub-default.cfg ${mount_efi}/boot/grub/grub.cfg

sync
echo "Successfully created usb boot"
