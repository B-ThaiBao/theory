#!/bin/bash
#

set -eE
trap 'echo ERR: in $0 on line $LINENO' ERR
ls /root > /dev/null

if test "$#" -ne 2; then
    echo "Usage: $0 ~/git/mdd-drive-root ~/mdd-vusb"
    exit 1
fi

mddsrc=`readlink -f $1`
mddvusb=$2

squashsrc=${mddsrc}/fs/os/live/filesystem.squashfs
squashdst=${mddvusb}/squashfs-root

./chroot-umount-squash.sh $squashdst
touch ${squashsrc}
rm ${squashsrc}
mksquashfs $squashdst ${squashsrc} -b 64K -comp lzo -Xcompression-level 4 || exit 1
chown $SUDO_UID:$SUDO_GID ${squashsrc}
