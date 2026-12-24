#!/bin/bash
#

set -eE
trap 'echo ERR: in $0 on line $LINENO' ERR
ls /root > /dev/null

if [ ! -z "$SUDO_USER" ]; then
    HOME=$(getent passwd $SUDO_USER | cut -d: -f6)
fi

if test "$#" -lt 3; then
    echo "Usage: $0 ~/opd-vusb/opd /dev/loop240 ~/opd-vusb/mnt"
    exit 1
fi

disk=$2
mnt=$3
DIR="$( cd "$( dirname "${BASH_SOURCE[0]}" )" >/dev/null 2>&1 && pwd )"

# boot.cmd reads fs_uuid/fs_label at U-Boot runtime from the OS partition (p3)
# instead of baking them in at build time. make_disk.sh writes /fs_uuid
# ("fs_uuid=<uuid>") and /fs_label ("fs_label=<label>") there, which are
# env-import compatible. This keeps boot.scr generic across UUIDs.
# kload.cfg.once: U-Boot loads/imports only; init-mount.sh renames (one-shot).
cat << 'EOF' > "${mnt}/efi/boot.cmd"
run rkimg_bootdev
setenv loadaddr 0x09000000
setenv live_media_path
setenv bootargs
ext4load ${devtype} ${devnum}:3 ${loadaddr} /fs_uuid && env import -t ${loadaddr} ${filesize}
ext4load ${devtype} ${devnum}:3 ${loadaddr} /fs_label && env import -t ${loadaddr} ${filesize}
if ext4load ${devtype} ${devnum}:3 ${loadaddr} /current/kload.cfg.once; then
  env import -t ${loadaddr} ${filesize}
fi
if test -z "${live_media_path}"; then
  setenv live_media_path current
fi
if test -z "${bootargs}"; then
  setenv bootargs "boot=live persistence persistence-label=${fs_label} console=ttyFIQ0,1500000n8 console=tty1 earlycon consoleblank=0 forcefsck quiet splash live-media=UUID=${fs_uuid} live-media-path=${live_media_path} loglevel=3 rd.systemd.show_status=auto rd.udev.log_priority=3 net.ifnames=0 plymouth.ignore-serial-consoles"
fi
ext4load ${devtype} ${devnum}:3 ${fdt_addr_r} ${live_media_path}/rk3588-rock-5b-plus.dtb
fdt addr ${fdt_addr_r}
fdt resize
ext4load ${devtype} ${devnum}:3 ${kernel_addr_c} /${live_media_path}/vmlinuz
unzip ${kernel_addr_c} ${kernel_addr_r}
ext4load ${devtype} ${devnum}:3 ${ramdisk_addr_r} /${live_media_path}/initrd
booti ${kernel_addr_r} ${ramdisk_addr_r}:${filesize} ${fdt_addr_r}
EOF

mkimage -A arm64 -T script -C none -n "OPD Rock 5B+ boot" \
    -d "${mnt}/efi/boot.cmd" "${mnt}/efi/boot.scr"
rm -f "${mnt}/efi/boot.cmd"
echo "wrote ${mnt}/efi/boot.scr"

# Flash SPI NOR (/dev/mtdblock0) on a running Rock 5B+ so NVMe/SD-less boot uses OPD U-Boot.
# ROM/SPL loads from SPI when no SD is present; make_disk also writes the same blobs to ${disk}.
# Skip loop devices so image builds on a dev laptop do not touch local SPI (usually absent anyway).
if [[ -b /dev/mtdblock0 && ! ${disk} =~ ^/dev/loop ]]; then
    idbloader=${DIR}/files/idbloader.img
    uboot_itb=${DIR}/files/u-boot.itb

    idbloader_blocks=$(( ($(stat -c%s "${idbloader}") + 511) / 512 ))
    itb_blocks=$(( ($(stat -c%s "${uboot_itb}") + 511) / 512 ))

    spi_idbloader_sha256=$(dd if=/dev/mtdblock0 bs=512 skip=64 count=${idbloader_blocks} status=none | sha256sum | awk '{print $1}')
    spi_itb_sha256=$(dd if=/dev/mtdblock0 bs=512 skip=16384 count=${itb_blocks} status=none | sha256sum | awk '{print $1}')
    files_idbloader_sha256=$(sha256sum "${idbloader}" | awk '{print $1}')
    files_itb_sha256=$(sha256sum "${uboot_itb}" | awk '{print $1}')

    if [[ "${spi_idbloader_sha256}" != "${files_idbloader_sha256}" || "${spi_itb_sha256}" != "${files_itb_sha256}" ]]; then
        echo "Updating Rock 5B+ SPI bootloader on /dev/mtdblock0"
        dd if=${idbloader} of=/dev/mtdblock0 bs=512 seek=64 conv=notrunc,fsync
        dd if=${uboot_itb} of=/dev/mtdblock0 bs=512 seek=16384 conv=notrunc,fsync
    else
        echo "Rock 5B+ SPI bootloader already up to date"
    fi
fi

dd if=${DIR}/files/idbloader.img of=${disk} bs=512 seek=64 conv=notrunc,fsync
dd if=${DIR}/files/u-boot.itb of=${disk} bs=512 seek=16384 conv=notrunc,fsync

sync
echo "Successfully created rock-5b-plus boot config"
