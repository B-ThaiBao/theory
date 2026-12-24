#! /bin/bash
#

set -eE 
trap 'echo ERR: in $0 on line $LINENO' ERR

echo "mount filesystem"

root=$(/scripts/opd-scripts/find_root_drive.sh)
if [ -z "$root" ]
then
	echo "Not in usb drive"
	exit 1	
fi

# typical devnodes have partition names that look like: sdb1, sdb2 ... where 1 and 2 represent the partition number
# loop devices look a little different: loop2p1 loop2p2 ... where p1 and p2 represent the partition number
# we detect the prefix letter for partition so we can target partitions correctly 
prepend_char=`if [[ ${root: -1} == [0-9] ]]; then echo p; fi`

# get mountpoint of 3rd partition 
mountpoint=$(lsblk -n -o MOUNTPOINT /dev/${root}${prepend_char}3)

echo $root, $prepend_char, $mountpoint
mkdir -p /{efi,os,data}

mount -o rw,remount ${mountpoint}
mount --bind ${mountpoint} /os
mount /dev/${root}${prepend_char}2 /efi
mount --bind /efi/boot /boot
if [[ $(lsblk -o fstype,path -n | grep /dev/${root}${prepend_char}1 | awk '{print $1}') == "ntfs" ]]; then
	echo "ntfs filesystem detected, fixing"
	echo "ntfs $(ntfsinfo -f -m /dev/${root}${prepend_char}1 2>/dev/null | grep 'Volume Flags')"
	# -d: reset the journal without setting the dirty flag; plain ntfsfix marks the
	# volume dirty on every boot, so Windows asks to "Scan and fix" every booted drive
	ntfsfix -d /dev/${root}${prepend_char}1
fi
mount /dev/${root}${prepend_char}1 /data

# Rock 5B+ / A80R kload one-shot: U-Boot read kload.cfg.once; rename here only.
if [ -f /os/current/kload.cfg.once ]; then
    mv -f /os/current/kload.cfg.once /os/current/kload.cfg.done
fi
