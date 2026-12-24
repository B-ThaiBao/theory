#! /bin/bash
#
# wait for download to apply and then shutdown

set -eE 
trap 'echo ERR: in $0 on line $LINENO' ERR

media="${1}"

if [ -z ${media} ]; then
  echo "Usage: $0 current"
  exit 1
fi

if [ ! -d /os/${media} ]; then
  echo "/os/${media} not a validate folder"
  exit 1
fi

rm -r /os/previous
mv /os/${media} /os/previous

mv /os/stage /os/${media}		# includes kernel and initrd

cd /os
rm -r prod-scripts
ln -s ${media}/prod-scripts prod-scripts

source /scripts/opd-scripts/utils.sh # for function get_value

fs_uuid=$(get_value "$(cat /os/fs_uuid)" fs_uuid)
fs_label=$(get_value "$(cat /os/fs_label)" fs_label)
export fs_uuid
export fs_label

opd_board=$(head -1 /os/opd_board)
arch=$(awk '{print $2}' /etc/opd_version)
if [ "${arch}" = "arm64" ]; then
  # The first parameter is not used for anything and can be ignored.
  #
  # The disk is resolved, not hardcoded. /dev/mmcblk2 only exists where the OS sits on
  # the eMMC; the a80r installs to NVMe, and there make_boot.sh stops at "Cannot find
  # where partition 1 of /dev/mmcblk2 starts; not touching the gap" - which aborts this
  # script after the stage->current swap and before rm-exclusive.sh, leaving a
  # half-applied system. Same resolution the x86 branch below uses.
  disk=/dev/$(/scripts/opd-scripts/find_root_drive.sh)
  /os/${media}/pkg/squashfs-root/firmware/${opd_board}/make_boot.sh foobar ${disk} /
else
  # mount squash file
  squash_mount=/tmp/squash-mount
  mkdir ${squash_mount}
  mount /os/${media}/filesystem.squashfs ${squash_mount}
  # find the disk need to upgrade boot loader
  disk=/dev/$(/scripts/opd-scripts/find_root_drive.sh)
  # upgrade boot loader for both lagecy and uefi mode
  /scripts/make_boot.sh ${squash_mount} ${disk} /
fi

# this is to preseve a snapshot of sda2 with the media which is always 'current' at this point
# when the next upgrade happens the snapshot will get moved into 'previous' so we can track any make_boot upgrade failures
cp -r /efi /os/${media}

source /scripts/opd-scripts/init-opswat-product.sh

###############################################################
# this is ponit of injection that need to replaced with get-env
source /os/prod-scripts/${OPSWAT_PRODUCT}-env

/scripts/opd-scripts/rm-exclusive.sh "/os/rw/" "$OPSWAT_UPGRADE_EXCLUDE_FILES"
rm -rf /os/work/*

sync
