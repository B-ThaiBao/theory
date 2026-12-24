#! /bin/bash
#

set -eE
trap 'echo ERR: in $0 on line $LINENO' ERR

show_message () {
    echo "$1"
    sleep 365d
}

echo "Data reset in progress..."
/scripts/opd-scripts/rm-exclusive.sh "/os/rw/" "$OPSWAT_DATA_RESET_EXCLUDE_FILES"
#rm /data/license/* || true
#rm /data/updates/downloads/* || true
echo "Data reset done."

/scripts/opd-scripts/env-set.sh OPSWAT_RESET_PROTECTION_ON false
/scripts/opd-scripts/env-set.sh DATA_RESET_ON_BOOT false

echo "Soft-rebooting kernel..."
kexec -f -t bzImage --kexec-syscall-auto /os/current/vmlinuz --initrd=/os/current/initrd --append="$(cat /proc/cmdline)"
show_message "kernel booting..."
