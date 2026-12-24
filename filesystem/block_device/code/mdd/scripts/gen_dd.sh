#! /bin/bash
# Associate loop device with development disk image file, and
# setup up VBox create corresponding VBox vmdk file

set -eE
trap 'echo ERR: in $0 on line $LINENO' ERR

if [ ! -z "$SUDO_USER" ]; then
    HOME=$(getent passwd $SUDO_USER | cut -d: -f6)
fi

if test "$#" -ne 4; then
    echo "Usage: $0 57G /dev/loop240 ~/git/mdd-drive-root mdd-pkg.dd"
    exit 1
fi

pushd .

mkdir ~/mdd-vusb || true
mdd_dir=~/mdd-vusb
mdd_img=$mdd_dir/mdd-vusb.img
mddsrc=`readlink -f $3`

umount $2* || true 2> /dev/null
losetup -d $2 || true 2> /dev/null
truncate --size=1 $mdd_img
truncate --size=$1 $mdd_img

losetup $2 $mdd_img
chown ${SUDO_USER}:${SUDO_GID} . ${mdd_img}
chown ${SUDO_USER}:${SUDO_GID} ${mdd_img}.vmdk > /dev/null || true

cd $mddsrc/scripts
bash make_disk.sh $2 --data_size_mb=12288 --efi_size_mb=1024

cd $mddsrc/scripts
deb_mdd=`readlink -f ../fs/data/updates/ometadefender-drive-*-Linux.deb`
mkdir ~/mdd-vusb/scratch
cd ~/mdd-vusb/scratch
rm -r deb-mdd > /dev/null || true
dpkg-deb -R ${deb_mdd} deb-mdd

rm -r $mddsrc/fs/dist/mdd-pkg.dd || true
rm $mddsrc/fs/dist/mdd-pkg.dd.gz || true
mkdir -p $mddsrc/fs/dist/$4
cd $mddsrc/fs/dist/$4
~/mdd-vusb/scratch/deb-mdd/opt/ometadefender-drive/mdd WriteImageWithHoles $mdd_img
# FD-6207
mkdir -p $mddsrc/fs/dist/partition-layout-info
sfdisk -J /dev/loop240 > $mddsrc/fs/dist/partition-layout-info/sfdisk.json
ntfs_extend_size=134217728
jq --arg ntfs_size "$ntfs_extend_size" \
  'del(.partitiontable.id, .partitiontable.device, .partitiontable.partitions[].node) | .ntfs_extend_to_size = $ntfs_size' \
  $mddsrc/fs/dist/partition-layout-info/sfdisk.json > $mddsrc/fs/dist/partition-layout-info/sfdisk.json.tmp && \
  mv $mddsrc/fs/dist/partition-layout-info/sfdisk.json.tmp $mddsrc/fs/dist/partition-layout-info/sfdisk.json
dd if=24000504 of=24000512 skip=8
dd if=24000504 of=24000504.tmp count=8
mv 24000504.tmp 24000504

cd ..
pigz -1 -p 8 < $mdd_img > $4.gz

chown -R ${SUDO_USER}:${SUDO_GID} $mddsrc/fs/dist

popd

echo "Successfully dd"
