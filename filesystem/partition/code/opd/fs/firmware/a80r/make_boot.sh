#!/bin/bash
#
# Make an OPD disk bootable on the Cenava A80R (Rockchip RK3588).
# Called by scripts/make_disk.sh as: make_boot.sh <squash_mount> <disk> <mnt>
#
# The whole boot chain lives on the disk, as on the Rock 5B+: an SD card boots the
# tablet on its own and the eMMC is untouched. The loader must be OPD's own U-Boot
# (make_uboot.sh -> files/idblock.bin, files/uboot.img), never a copy of the tablet's:
# the stock one powers the SD card off under itself when it probes vcc_3v3_sd_s0 and
# then cannot read the card (uboot-patches/0002). With a loader on the card the BootROM
# never falls back to Maskrom -- pull the card out to recover.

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

idblock=${DIR}/files/idblock.bin
uboot=${DIR}/files/uboot.img
vmlinuz=${mnt}/os/current/vmlinuz
initrd=${mnt}/os/current/initrd
UBOOT_LBA=$((0x4000))

# files/mnts/os/current/a80r.dtb is deliberately not touched, as in
# rock-5b-plus/make_boot.sh: make_disk.sh and stage-upgrade-next.sh both copy
# files/mnts/* onto the disk, and boot.cmd loads the dtb at U-Boot runtime. Requiring it
# here broke every upgrade, because stage-upgrade-next.sh renames mnts/os/current to
# mnts/os/stage before init-apply-pkg.sh runs us out of that same tree.
for f in "${idblock}" "${uboot}" "${vmlinuz}" "${initrd}"; do
    [ -f "$f" ] || { echo "Missing $f (make_uboot.sh builds the loader, make_disk.sh the kernel)"; exit 1; }
done
for t in mkimage sfdisk; do
    command -v $t > /dev/null || { echo "$t not found (apt-get install u-boot-tools fdisk)"; exit 1; }
done

# The loader goes in the MBR gap; SPL would look for a `uboot` partition on GPT.
if sfdisk -d "${disk}" 2> /dev/null | grep -q '^label: gpt'; then
    echo "${disk} is GPT; make_boot.sh needs make_disk.sh's MBR layout"
    exit 1
fi

# This U-Boot has no `unzip`: a gzipped vmlinuz loads cleanly and then hangs with no output.
if [ "$(od -An -tx1 -N4 -j56 "${vmlinuz}" | tr -d ' \n')" != "41524d64" ]; then   # "ARMd"
    echo "${vmlinuz} is not an uncompressed arm64 Image (no ARM64 magic at offset 56);"
    echo "make_kernel.sh must install arch/arm64/boot/Image as vmlinuz, not Image.gz."
    exit 1
fi

# boot.scr, for distro boot.
#
# U-Boot's bootcmd is "boot_android; boot_fit; bootrkp; run distro_bootcmd". On an MBR
# disk the first two find no misc/boot partition and bootrkp is not built in, so distro
# boot runs this script from p2, efi (DISTRO_BOOT_PART=2, uboot-patches/0004) -- never
# p1, data, which make_disk.sh marks bootable and the user writes to. The OS partition is
# p3, and fs_uuid/fs_label/kload.cfg.once are read from it at boot, so the script is not
# tied to one disk. Not "run rkimg_bootdev": it could switch to the eMMC.
#
# Load addresses: the kernel goes to 0x02000000, not kernel_addr_r (0x00400000), where a
# 36 MiB Image would overwrite this script at scriptaddr (0x00500000). Small files load
# at pxefile_addr_r (0x00600000) -- never 0x08400000 and up, which is OP-TEE's secure
# memory, where a non-secure write SErrors.
#
# A80R_BOOT_VERBOSE=1 trades the Plymouth splash for scrolling kernel messages.
if [ "${A80R_BOOT_VERBOSE:-0}" = "1" ]; then
    verbosity="loglevel=7"
else
    verbosity="quiet splash loglevel=3 rd.systemd.show_status=auto rd.udev.log_priority=3"
fi

cat << BOOTCMD > "${mnt}/efi/boot.cmd"
echo "OPD A80R: boot.scr from \${devtype} \${devnum}"
setenv loadaddr \${pxefile_addr_r}
setenv a80r_kernel_addr 0x02000000
setenv live_media_path
setenv bootargs
ext4load \${devtype} \${devnum}:3 \${loadaddr} /fs_uuid && env import -t \${loadaddr} \${filesize}
ext4load \${devtype} \${devnum}:3 \${loadaddr} /fs_label && env import -t \${loadaddr} \${filesize}
if ext4load \${devtype} \${devnum}:3 \${loadaddr} /current/kload.cfg.once; then
  env import -t \${loadaddr} \${filesize}
fi
if test -z "\${live_media_path}"; then
  setenv live_media_path current
fi
if test -z "\${bootargs}"; then
  setenv bootargs "boot=live persistence persistence-label=\${fs_label} forcefsck live-media=UUID=\${fs_uuid} live-media-path=\${live_media_path} ${verbosity} video=DSI-1:panel_orientation=right_side_up earlycon=uart8250,mmio32,0xfeb50000 console=ttyFIQ0 console=tty1 consoleblank=0 irqchip.gicv3_pseudo_nmi=0 rcupdate.rcu_expedited=1 rcu_nocbs=all net.ifnames=0 plymouth.ignore-serial-consoles fbcon=nodefer usbcore.autosuspend=-1"
fi
ext4load \${devtype} \${devnum}:3 \${fdt_addr_r} /\${live_media_path}/a80r.dtb
fdt addr \${fdt_addr_r}
fdt resize
ext4load \${devtype} \${devnum}:3 \${a80r_kernel_addr} /\${live_media_path}/vmlinuz
ext4load \${devtype} \${devnum}:3 \${ramdisk_addr_r} /\${live_media_path}/initrd
booti \${a80r_kernel_addr} \${ramdisk_addr_r}:\${filesize} \${fdt_addr_r}
BOOTCMD
mkimage -A arm64 -T script -C none -n "OPD Cenava A80R boot" \
    -d "${mnt}/efi/boot.cmd" "${mnt}/efi/boot.scr" > /dev/null
rm -f "${mnt}/efi/boot.cmd"
echo "wrote ${mnt}/efi/boot.scr"

# The loader, into make_disk.sh's 16 MiB gap: idblock.bin at LBA 64 and uboot.img (the
# FIT that SPL loads) at LBA 0x4000, because SPL reads GPT only, finds no `uboot`
# partition and falls back to that sector (SYS_MMCSD_RAW_MODE_U_BOOT_SECTOR). The gap is
# cleared first so no loader from an earlier build survives; the MBR at LBA 0 is left
# alone, and both blobs are read back before they are trusted.
p1_start=$(sfdisk -d "${disk}" 2>/dev/null | awk -F'start= *' '/start=/{split($2,a,","); print a[1]; exit}')
if [ -z "${p1_start}" ] || [ "${p1_start}" -le 64 ]; then
    echo "Cannot find where partition 1 of ${disk} starts; not touching the gap"
    exit 1
fi
uboot_sectors=$(( ($(stat -c%s "${uboot}") + 511) / 512 ))
if [ $((UBOOT_LBA + uboot_sectors)) -gt "${p1_start}" ] ||
   [ $((64 + $(stat -c%s "${idblock}") / 512)) -gt ${UBOOT_LBA} ]; then
    echo "The boot chain does not fit before partition 1 (LBA ${p1_start})"
    exit 1
fi
dd if=/dev/zero of="${disk}" bs=512 seek=64 count=$((p1_start - 64)) conv=notrunc,fsync status=none
dd if="${idblock}" of="${disk}" bs=512 seek=64 conv=notrunc,fsync status=none
dd if="${uboot}" of="${disk}" bs=512 seek=${UBOOT_LBA} conv=notrunc,fsync status=none
for f in "${idblock}:64" "${uboot}:${UBOOT_LBA}"; do
    img=${f%:*}; lba=${f#*:}
    if ! cmp -n "$(stat -c%s "${img}")" "${img}" \
            <(dd if="${disk}" bs=512 skip=${lba} count=$(( ($(stat -c%s "${img}") + 511) / 512 )) status=none); then
        echo "$(basename "${img}") read back from ${disk} LBA ${lba} differs"
        exit 1
    fi
done

# The same loader on the eMMC when the disk is NVMe: the BootROM cannot read NVMe and
# this board has no SPI flash, so an NVMe install boots through the eMMC the way the
# Rock 5B+ boots through its SPI. Nothing else on the eMMC is touched -- its partitions
# stay bootable as the fallback (OPD's U-Boot tries distro boot on SD, NVMe then eMMC
# before the Rockchip methods, uboot-patches/0006), and the gap around the loader holds
# the vendor storage (serial, MACs; LBA 7104..10239).
if [[ ${disk} == /dev/nvme* ]] && grep -q "A88 Board" /proc/device-tree/model 2> /dev/null; then
    emmc=/dev/mmcblk0
    dd if="${idblock}" of=${emmc} bs=512 seek=64 conv=notrunc,fsync status=none
    dd if="${uboot}" of=${emmc} bs=512 seek=${UBOOT_LBA} conv=notrunc,fsync status=none
    echo "wrote the loader to ${emmc} too (the boot ROM cannot read NVMe)"
fi

sync
echo "Successfully created a80r boot config"
