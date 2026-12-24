#!/bin/bash
# Build a small disk laid out like the MDD USB and install GRUB for BIOS and for UEFI (inner.sh,
# in a privileged ubuntu:24.04 container, the flags MDD's CI uses). Then boot it with QEMU:
# SeaBIOS for the BIOS path, OVMF for the UEFI path. Boot again with the boot flag cleared,
# with p2 retyped from ef to 0c, with BOOTX64.EFI renamed, and with Secure Boot on.
# Needs Docker, qemu-system-x86_64 and OVMF (/usr/share/OVMF).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

docker run --rm --privileged -v /dev:/dev -v "$here:/lab:ro" -v "$work:/work" \
    -e owner="$(id -u):$(id -g)" ubuntu:24.04 /lab/inner.sh | sed "s|$work|<work>|g"

# boot <bios|uefi|uefi_sb> <image>: print what the firmware and GRUB write to the serial port.
# uefi_sb is the OVMF build with Secure Boot on and Microsoft's keys enrolled (needs q35 + SMM).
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
    timeout 20 qemu-system-x86_64 "${fw[@]}" -m 512 -nographic -no-reboot \
        -drive file="$2",format=raw </dev/null > "$work/serial.log" 2> "$work/qemu.err" || rc=$?
    tr -d '\r' < "$work/serial.log" \
        | sed -E 's/\x1b\[[0-9;?=]*[A-Za-z]//g; s/\x1b[()][A-Z0-9]//g; s/\x1bc//g; s/^ +//' \
        | grep -E 'Booting|BdsDxe|grub:|Boot failed|error|Start PXE' | sed 's/^>>//; s/^/  /' || true
    if [ "$rc" = 124 ]; then
        echo "  (still running after 20 s, killed)"
    else
        echo "  (guest rebooted, qemu exited)"
    fi
}

entry() {
    fdisk -l "$1" | grep "^$1" | sed "s|$work|<work>|g; s/^/  /"
}

img=$work/disk.img
cp --sparse=always "$img" "$work/sb.img"
echo "== BIOS boot (SeaBIOS)"
boot bios "$img"
echo "== UEFI boot (OVMF, empty NVRAM)"
boot uefi "$img"

sfdisk --quiet --activate "$img" -
echo "== boot flag cleared on every partition"
entry "$img"
echo "== BIOS boot, no boot flag"
boot bios "$img"
echo "== UEFI boot, no boot flag"
boot uefi "$img"

sfdisk --quiet --part-type "$img" 2 c
echo "== p2 retyped from ef to 0c"
entry "$img"
echo "== BIOS boot, p2 type 0c"
boot bios "$img"
echo "== UEFI boot, p2 type 0c"
boot uefi "$img"

echo "== UEFI boot, EFI/BOOT/BOOTX64.EFI renamed"
boot uefi "$work/noefi.img"

echo "== UEFI boot, Secure Boot on (OVMF secboot, Microsoft keys)"
boot uefi_sb "$work/sb.img"
