#! /bin/bash
#

set -eE 
trap 'echo ERR: in $0 on line $LINENO' ERR

echo "Factory reset in progress."
echo "Please do not turn off the machine."
echo "The machine will be automatically turned off once upgrade is completed."
echo 
echo "Mounting..."

/scripts/opd-scripts/init-mount.sh
/scripts/opd-scripts/init-opswat-product.sh

export OPSWAT_UPGRADE_YAML="${OPSWAT_PRODUCT}-pkg.yml"
export OPSWAT_UPGRADE_PACKAGE="${OPSWAT_PRODUCT}-pkg.tgz"

rm -rf /os/rw/*
rm -rf /os/work/*

rm -r /os/current/* || true
rm -r /os/previous/* || true

rm /data/updates/upgrades/${OPSWAT_UPGRADE_YAML} || true
rm /data/updates/upgrades/${OPSWAT_UPGRADE_PACKAGE} || true

ln /os/factory/vmlinuz /os/current/vmlinuz
ln /os/factory/initrd /os/current/initrd
ln /os/factory/filesystem.squashfs /os/current/filesystem.squashfs

ln /os/factory/vmlinuz /os/previous/vmlinuz
ln /os/factory/initrd /os/previous/initrd
ln /os/factory/filesystem.squashfs /os/previous/filesystem.squashfs

cp -r /os/factory/prod-scripts /os/current
cp -r /os/factory/prod-scripts /os/previous

sync

echo "Reset to factory compete"

umount /boot || true
umount /efi || true
umount /data || true
umount /os || true

echo "Turn off the machine...."

echo 1 > /proc/sys/kernel/sysrq
echo s > /proc/sysrq-trigger

#kexec -f -t bzImage /os/current/vmlinuz --initrd=/os/current/initrd --append="boot=live persistence quiet silent splash live-media-path=current loglevel=3 rd.systemd.show_status=auto rd.udev.log_priority=3"

echo o > /proc/sysrq-trigger
sleep 5

# should never reach reboot
echo b > /proc/sysrq-trigger
sleep 1000
