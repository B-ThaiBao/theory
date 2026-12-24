#!/bin/bash
# Boot the MDD boot chain in QEMU: MDD's make_boot.sh and grub.cfg, MDD's kernel and initrd,
# live-boot with persistence on p3. inner.sh builds the disk in a privileged ubuntu:24.04
# container; a tiny test root filesystem stands in for the real squashfs. Then the disk boots
# three times: SeaBIOS, OVMF, and OVMF with Secure Boot on and Microsoft's keys enrolled.
# Usage: run.sh <mdd-drive-root>   (fs/ checked out with its Git LFS files)
# Needs Docker, qemu-system-x86_64 and OVMF (/usr/share/OVMF).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
mdd=$(cd "$here/../mdd" && pwd)
squash=$(cd "$1" && pwd)/fs/os/live/filesystem-x86_64.squashfs
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

echo "== squashfs sha256 $(sha256sum < "$squash" | cut -c1-16)..."
docker run --rm --privileged -v /dev:/dev -v "$here:/lab:ro" -v "$mdd:/mdd:ro" \
    -v "$squash:/squash.img:ro" -v "$work:/work" -e owner="$(id -u):$(id -g)" \
    ubuntu:24.04 /lab/inner.sh | sed "s|$work|<work>|g"

# boot <bios|uefi|uefi_sb> [image]: print what the firmware, GRUB and the test init write to the
# serial port
boot() {
    local fw=() rc=0
    case "$1" in
        uefi)
            cp /usr/share/OVMF/OVMF_VARS_4M.fd "$work/vars.fd"
            fw=(-machine accel=kvm:tcg
                -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd
                -drive if=pflash,format=raw,file="$work/vars.fd") ;;
        uefi_sb)
            cp /usr/share/OVMF/OVMF_VARS_4M.ms.fd "$work/vars.fd"
            fw=(-machine q35,smm=on,accel=kvm:tcg -global driver=cfi.pflash01,property=secure,value=on
                -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.secboot.fd
                -drive if=pflash,format=raw,file="$work/vars.fd") ;;
        *)
            fw=(-machine accel=kvm:tcg) ;;
    esac
    timeout 180 qemu-system-x86_64 "${fw[@]}" -m 2048 -nographic -no-reboot \
        -drive file="$work/${2:-disk.img}",format=raw </dev/null > "$work/serial.log" 2> "$work/qemu.err" || rc=$?
    tr -d '\r' < "$work/serial.log" \
        | sed -E 's/\x1b\[[0-9;?=]*[A-Za-z]//g; s/\x1b[()][A-Z0-9]//g; s/\x1bc//g; s/^ +//' \
        | grep -E 'Booting|BdsDxe|init:|Boot failed|error|grub>' | sed 's/^/  /' || true
    if [ "$rc" = 124 ]; then
        echo "  (still running after 180 s, killed)"
    else
        echo "  (guest powered off, qemu exited)"
    fi
}

echo "== BIOS boot (SeaBIOS)"
boot bios
echo "== UEFI boot (OVMF, empty NVRAM)"
boot uefi
echo "== UEFI boot, Secure Boot on (OVMF secboot, Microsoft keys)"
boot uefi_sb
echo "== UEFI boot, EFI/BOOT/grub.cfg removed"
boot uefi nocfg.img
