#!/bin/bash
#

set -eE
trap 'echo ERR: in $0 on line $LINENO' ERR
ls /root > /dev/null

if [ ! -z "$SUDO_USER" ]; then
    HOME=$(getent passwd $SUDO_USER | cut -d: -f6)
fi

if test "$#" -eq 0; then
    echo "Usage: $0 /dev/loop240 [ --data_size_mb=256 --efi_size_mb=512 --os_size_mb=3096 ]"
	exit 1
fi

disk=$1
if [ ! -b $disk ]; then
    echo "'$disk' does not exist or a block-special file"
    exit 1
fi

for ((i=2; i<=$#; i++)); do
    arg="${!i}"
    case $arg in
        --data_size_mb=*)
            data_size_mb="${arg#*=}"
            ;;
        --efi_size_mb=*)
            efi_size_mb="${arg#*=}"
            ;;
        --os_size_mb=*)
            os_size_mb="${arg#*=}"
            ;;
    esac
done

echo "checking OPSWAT_PRODUCT"

if [ ! -f ../fs/os/prod_id ]; then
	echo "file prod_id not exit"
	exit 1
fi

echo "reading OPSWAT_PRODUCT value"

export OPSWAT_PRODUCT=$(head -1 ../fs/os/prod_id)
if [[ -z ${OPSWAT_PRODUCT} ]]; then
    echo "OPSWAT_PRODUCT is invalid"
    exit 1
fi

squash_file=../fs/os/current/filesystem.squashfs
if [[ ! -f "$squash_file" ]]; then
    squash_file=../fs/os/live/filesystem.squashfs
fi

if [[ ! -f "$squash_file" ]]; then
    echo "file filesystem.squash not found."
    echo "please choose one between secure and fast make a link"
    exit 1
fi

export squash_file=`readlink -f $squash_file`

wait_block_dev() {
  local file="$1"; shift
  local wait_seconds="${1:-10}"; shift # 10 seconds as default timeout

  until test $((wait_seconds--)) -eq 0 -o -b "$file" ; do sleep 1; done

  ((++wait_seconds))

  ls -l $file > /dev/null	# keep for final test since partprobe check with -b seems to not work
}

opdroot=~/opd-vusb
mnt=$opdroot/mnt
squash_mount=$opdroot/squash-mount

echo "mount squashfs"
mkdir -p ${squash_mount}
umount ${squash_mount}/{dev,sys,proc,mnt} || true
umount ${squash_mount} || true

if ! mount "$squash_file" ${squash_mount}; then
    existing_mount="$(findmnt -o TARGET -n "$(losetup -n -O NAME -j "$squash_file")")"
    mount --bind  "$existing_mount" ${squash_mount}
fi

echo "read opd version get arch"
arch=$(cat ${squash_mount}/etc/opd_version | awk '{print $2}')
if [ -z $arch ]; then
    echo "opd archtecture not found"
    exit 1
fi
if [ "$arch" = "arm64" ]; then
    source ${squash_mount}/etc/opd_kernels
fi

if [ "$arch" == "arm64" ]; then
    if [ ! -f ../fs/os/opd_board ]; then
        echo "opd_board not found"
        exit 1
    fi
    export opd_board=$(head -1 ../fs/os/opd_board)
    if [[ ${opd_board} == "" ]]; then
        echo "opd_board not defined"
        exit 1
    fi
fi

umount ${disk}* 2> /dev/null || true
umount ${mnt}/* 2> /dev/null || true

mkdir -p $mnt 2> /dev/null
rm -r $mnt
mkdir -p $mnt

disk_size=`blockdev --getsize64 ${disk}`

data_size=`expr $disk_size / 2 / 1024 / 1024`
if [[ -n "${data_size_mb}" && "${data_size_mb}" =~ ^[0-9]+$ ]]; then
    data_size=${data_size_mb}
fi

efi_end=`expr $data_size + 2 \* 1024`
if [ "$arch" = "arm64" ]; then
    efi_end=`expr $data_size + 200` # use 200MB for efi partition on arm64
fi
if [[ -n "${efi_size_mb}" && "${efi_size_mb}" =~ ^[0-9]+$ ]]; then
    efi_end=`expr $data_size + ${efi_size_mb}`
fi

os_end="100%"
if [[ -n "${os_size_mb}" && "${os_size_mb}" =~ ^[0-9]+$ ]]; then
    os_end=`expr $efi_end + ${os_size_mb}`
    if [ $os_end -gt `expr $disk_size / 1024 / 1024` ]; then
        echo "out of disk size"
        exit 1
    fi
    os_end=${os_end}MB
fi

gap_start=16MiB # 16MiB is the minimum gap size for rock-5b-plus
dd if=/dev/zero of=$disk count=16384 bs=1024 # clean first 16MiB gap
parted --script $disk \
    mklabel msdos \
    mkpart primary fat32 ${gap_start} ${data_size}MB \
    mkpart primary fat32 ${data_size}MB ${efi_end}MB \
    mkpart primary ext3 ${efi_end}MB ${os_end}

set +e  # fdisk returns one, fdisk error is unlikely

if [ "$arch" = "x86_64" ]; then
fdisk $disk << EOF
t
1
07
t
2
EF
t
3
83
a
2
w
EOF
elif [ "$arch" = "arm64" ]; then
fdisk $disk << EOF
t
1
c
t
2
EF
t
3
83
a
1
w
EOF
fi
set -e

echo "partprobe $disk"
partprobe $disk

# typical devnodes have partition names that look like: sdb1, sdb2 ... where 1 and 2 represent the partition number
# loop devices look a little different: loop2p1 loop2p2 ... where p1 and p2 represent the partition number
# we detect the prefix letter for partition so we can target partitions correctly
prepend_char=`if [[ ${disk: -1} == [0-9] ]]; then echo p; fi`
echo prepend_char=${prepend_char}

sleep 1 # needed because partprobe is nonblocking when creating devnodes, evenmore, the devnode seems to go away and comeback

wait_block_dev ${disk}${prepend_char}3 60 || {
	echo "${disk}${prepend_char}3 not created in time"
	exit 1
}

sleep 1 # needed because partprobe is nonblocking when creating devnodes, evenmore, the devnode seems to go away and comeback

wait_block_dev ${disk}${prepend_char}1 60 || {
	echo "${disk}${prepend_char}1 not created in time"
	exit 1
}

sleep 1 # needed because partprobe is nonblocking when creating devnodes, evenmore, the devnode seems to go away and comeback

wait_block_dev ${disk}${prepend_char}2 60 || {
	echo "${disk}${prepend_char}2 not created in time"
	exit 1
}

echo "checking devnode creatation"

ls ${disk}${prepend_char}2		# keep to protect the dd from overwriting the devnode creatation
echo "${disk}${prepend_char}2 created"
file -s ${disk}${prepend_char}1

fs_uuid=$(uuidgen --random)
#label=$(echo $fs_uuid | sed -r 's/[-]//g' | cut -c -16)
label=persistence

mkfs.vfat -F32 ${disk}${prepend_char}2
dd if=/dev/zero of=${disk}${prepend_char}1 bs=1KB count=10 > /dev/null 	# mkfs.ntfs seems to freak if not wiped out
if [ "$arch" = "x86_64" ]; then
    mkfs.ntfs -Ff -L MetaDefender\ Drive ${disk}${prepend_char}1
elif [ "$arch" = "arm64" ]; then
    mkfs.vfat -F32 -n data ${disk}${prepend_char}1
fi
dd if=/dev/zero of=${disk}${prepend_char}3 bs=1KB count=10 > /dev/null  # mkfs seems to freak if not wiped out
mkfs.ext4 -U "$fs_uuid" -L $label ${disk}${prepend_char}3

mkdir -p $mnt/{efi,os,data}

mount ${disk}${prepend_char}2 $mnt/efi
mount ${disk}${prepend_char}1 $mnt/data
mount ${disk}${prepend_char}3 $mnt/os

echo fs_uuid=${fs_uuid} > $mnt/os/fs_uuid
echo fs_label=${label} > $mnt/os/fs_label
echo ${OPSWAT_PRODUCT} > $mnt/os/prod_id
echo ${opd_board} > $mnt/os/opd_board

mkdir -p $mnt/efi/{boot,boot/grub}

echo "/ union" >> $mnt/os/persistence.conf

#echo "copying over data"

if [[ -d ../fs/data ]]; then
# -L: the arm64 data partition is vfat (x86_64 gets ntfs, see mkfs above) and vfat
# cannot hold a symlink, so a plain `cp -r` dies with "cannot create symbolic link
# .../updates: Operation not permitted". setup-build-env.sh makes fs/data/updates a
# link to ../packages/<prod>; dereferencing copies the packages themselves, which is
# what the device needs anyway - the link target is outside the partition and would
# dangle there. No-op for a tree whose fs/data holds no links.
cp -Lr ../fs/data/. $mnt/data
fi

mkdir -p $mnt/data/updates/upgrades

mkdir $mnt/os/{factory,current,previous}
cp -Lr ./prod-scripts $mnt/os/current/

chmod a+x $mnt/os/current/prod-scripts/*.sh
chmod a+x $mnt/os/current/prod-scripts/*-startup
chmod a+x $mnt/os/current/prod-scripts/*-xstartup
cp -r $mnt/os/current/prod-scripts $mnt/os/previous/
cp -r $mnt/os/current/prod-scripts $mnt/os/factory/
ln -s current/prod-scripts $mnt/os/prod-scripts

echo "prepare make_disk folder"

mkdir -p $mnt/os/make_disk/{scripts,fs}
ln -s /scripts/make_{boot,disk}.sh $mnt/os/make_disk/scripts
ln -s ../../../data $mnt/os/make_disk/fs/data
ln -s ../../../os $mnt/os/make_disk/fs/os
ln -s ../../../os/prod-scripts  $mnt/os/make_disk/scripts/prod-scripts

if [ "$arch" = "arm64" ]; then
    ln -s /firmware $mnt/os/make_disk/fs/firmware
fi

echo "setup kernel & initrd"

vmlinuz="boot/vmlinuz*"
initrd="boot/initrd.img-*"
if [ "$arch" = "arm64" ]; then
    vmlinuz="boot/vmlinuz-${kernel[$opd_board]}"
    initrd="boot/initrd.img-${kernel[$opd_board]}"
fi
cp ${squash_mount}/${vmlinuz} $mnt/os/factory/vmlinuz
cp ${squash_mount}/${initrd} $mnt/os/factory/initrd
ln $mnt/os/factory/vmlinuz $mnt/os/current/vmlinuz
ln $mnt/os/factory/initrd $mnt/os/current/initrd
ln $mnt/os/factory/vmlinuz $mnt/os/previous/vmlinuz
ln $mnt/os/factory/initrd $mnt/os/previous/initrd

initrd_small="boot/initrd-small.img-*"
if [ "$arch" != "arm64" ]; then
    cp ${squash_mount}/${initrd_small} $mnt/os/factory/initrd-small
    ln $mnt/os/factory/initrd-small $mnt/os/current/initrd-small
    ln $mnt/os/factory/initrd-small $mnt/os/previous/initrd-small
fi

echo "setup boot loader"

if [ "$arch" = "x86_64" ]; then
    boot_script=./make_boot.sh
else
    unsquashfs -d ../fs/ -f $squash_file firmware
    boot_script=../fs/firmware/${opd_board}/make_boot.sh
fi

bash $boot_script ${squash_mount} $disk $mnt

if [ "$arch" = "arm64" ]; then
    cp -r ../fs/firmware/${opd_board}/files/mnts/* $mnt
fi

echo "copying over squashfs"
cp $squash_file $mnt/os/factory/filesystem.squashfs
ln $mnt/os/factory/filesystem.squashfs $mnt/os/current/filesystem.squashfs
ln $mnt/os/factory/filesystem.squashfs $mnt/os/previous/filesystem.squashfs

echo "writing filesystem"

sync --file-system
sync

umount ${disk}${prepend_char}2
umount ${disk}${prepend_char}1
umount ${disk}${prepend_char}3
umount ${squash_mount}

mount ${disk}${prepend_char}3 $mnt/os

echo "verifying filesystem"
diff $squash_file $mnt/os/factory/filesystem.squashfs

umount ${disk}${prepend_char}3

echo "Successfully created usb"
