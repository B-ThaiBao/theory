#! /bin/bash
#
# this scripts only available after OPD build 3.2.0.910

set -eE 
trap 'echo ERR: in $0 on line $LINENO' ERR

exec_dest=/os/exec
stage_dest=/os/stage

# give product a chance to make change before staging
if [[ -f ${stage_dest}/pkg/scripts/prod-scripts/${OPSWAT_PRODUCT}-trigger-upgrade-helper.sh ]]; then
    echo "running product helper script"
    /bin/bash ${stage_dest}/pkg/scripts/prod-scripts/${OPSWAT_PRODUCT}-trigger-upgrade-helper.sh
fi

echo running stage-upgrade

unsquashfs -f ./fs/os/live/filesystem.squashfs etc/opd_version > /dev/null
arch=$(cat ./squashfs-root/etc/opd_version | awk '{print $2}')

vmlinuz="boot/vmlinuz-*"
initrd="boot/initrd.img-*"
initrd_small="boot/initrd-small.img-*"
if [ "${arch}" = "arm64" ]; then
    # extract kernel and initrd
    unsquashfs -f ./fs/os/live/filesystem.squashfs etc/opd_kernels > /dev/null
    source ./squashfs-root/etc/opd_kernels
    vmlinuz="boot/vmlinuz-${kernel[$opd_board]}"
    initrd="boot/initrd.img-${kernel[$opd_board]}"
    # extract firmware related devicetree file, etc
    unsquashfs -f ./fs/os/live/filesystem.squashfs firmware/${opd_board} > /dev/null
    dtb=$(readlink -e ./squashfs-root/firmware/${opd_board}/files/mnts/os/current/* | head -n 1)
    if [ ! -f "${dtb}" ]; then
        echo "Error: device tree does not exist"
        exit 1
    fi
    dtb_name=$(basename $dtb)
    if [ ! -f /os/current/${dtb_name} ]; then
        echo "Error: device tree does not exist in current folder"
        exit 1
    fi
    # rename mnts/os/current to mnts/os/stage
    if [ -d ./squashfs-root/firmware/${opd_board}/files/mnts/os/current ]; then
        mv ./squashfs-root/firmware/${opd_board}/files/mnts/os/current ./squashfs-root/firmware/${opd_board}/files/mnts/os/stage
    fi
    cp -rf ./squashfs-root/firmware/${opd_board}/files/mnts/* /
fi
unsquashfs -f ./fs/os/live/filesystem.squashfs ${initrd} > /dev/null
unsquashfs -f ./fs/os/live/filesystem.squashfs ${vmlinuz} > /dev/null
mv ./squashfs-root/${vmlinuz} ../vmlinuz
mv ./squashfs-root/${initrd} ../initrd
if [ "${arch}" != "arm64" ]; then
    unsquashfs -f ./fs/os/live/filesystem.squashfs ${initrd_small} > /dev/null
    mv ./squashfs-root/${initrd_small} ../initrd-small
    chmod a+rx ${stage_dest}/initrd-small
fi
chmod a+rx ${stage_dest}/vmlinuz ${stage_dest}/initrd 
mv ${stage_dest}/pkg/fs/os/live/filesystem.squashfs ${stage_dest}
cat /proc/cmdline > ${stage_dest}/cmdline

prod_scripts=${stage_dest}/pkg/scripts/prod-scripts
if [[ ! -d ${prod_scripts} ]]; then
    prod_scripts=${stage_dest}/pkg/scripts/mdd-scripts
fi
chmod a+rx ${prod_scripts}/*
cp -ra ${prod_scripts} ${stage_dest}/

# setup exec_dest
rm -rf ${exec_dest}
mkdir -p ${exec_dest}
ln /os/current/filesystem.squashfs ${exec_dest}/filesystem.squashfs
ln /os/current/vmlinuz ${exec_dest}/vmlinuz
ln /os/current/initrd ${exec_dest}/initrd
cp -ra ${prod_scripts} ${exec_dest}/
cat /proc/cmdline > ${exec_dest}/cmdline

if [ ! -z ${dtb_name} ]; then
    ln /os/current/${dtb_name} ${exec_dest}/${dtb_name}
fi

# run custom scripts
if [[ -f /os/prod-scripts/${OPSWAT_PRODUCT}-after-stage-upgrade.sh ]]; then
    echo running custom script after stage upgrade
    /bin/bash /os/prod-scripts/${OPSWAT_PRODUCT}-after-stage-upgrade.sh
fi

echo "Writing setup files. Please do not turn off the machine."

# call migrate scripts
${stage_dest}/pkg/scripts/opd-scripts/migrate-staging-helper.sh

sync