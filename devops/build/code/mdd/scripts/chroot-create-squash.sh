#! /bin/bash
#

set -eE
trap 'echo ERR: in $0 on line $LINENO' ERR
ls /root > /dev/null

if [ ! -z "$SUDO_USER" ]; then
    HOME=$(getent passwd $SUDO_USER | cut -d: -f6)
fi

if test "$#" -ne 2; then
  echo "Usage: $0 ~/git/mdd-drive-root ~/mdd-vusb/squashfs-root"
  exit 1
fi

mddsrc=`readlink -f $1`
squashdst=$2
release=focal
mirror=http://us.archive.ubuntu.com/ubuntu/
target_arch=amd64

./chroot-umount-squash.sh $squashdst
mkdir -p $squashdst

run_debootstrap=1
if [ -f $squashdst/var/log/bootstrap.log ]; then
	# did not add or remove then no need to run again
	if grep "0 added, 0 removed; done." $squashdst/var/log/bootstrap.log > /dev/null; then
		echo Skipping debootstrap because already exists
		run_debootstrap=0
	fi
fi

if [ $run_debootstrap -eq 1 ]; then
	# do not mount /proc /dev etc before debootstrap; it makes a mess
	debootstrap --arch $target_arch $release $squashdst $mirror
fi

#rm $mdd_squash/etc/localtime
#ln -s /usr/share/zoneinfo/US/Pacific $mdd_squash/etc/localtime

cp -r $mddsrc/fs/os/live/inside-filesystem.squashfs/* $squashdst
mkdir -p $squashdst/{dev,proc,run,sys}

./chroot-mount-squash.sh $squashdst

cat chroot-inside-squash.sh | chroot $squashdst /bin/bash

#enable crash dumps
sed -i 's/#DefaultLimitCORE=/DefaultLimitCORE=infinity/g' $squashdst/etc/systemd/system.conf
sed -i 's/#DumpCore=yes/DumpCore=yes/g' $squashdst/etc/systemd/system.conf

./chroot-umount-squash.sh $squashdst
