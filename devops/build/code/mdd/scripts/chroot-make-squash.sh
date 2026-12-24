#! /bin/bash
#

set -eE
trap 'echo ERR: in $0 on line $LINENO' ERR
ls /root > /dev/null

if test "$#" -ne 2; then
  echo "Usage: $0 ~/git/mdd-drive-root ~/mdd-vusb"
  exit 1
fi

mddsrc=`readlink -f $1`
squashdst=$2

./chroot-clean-squash.sh $squashdst
./chroot-create-squash.sh $mddsrc $squashdst/squashfs-root
./chroot-squash.sh $mddsrc $squashdst
