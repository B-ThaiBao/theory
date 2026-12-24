#!/bin/bash
# Runs as root inside the ubuntu:24.04 container started by run.sh (GRUB 2.12, as in the MDD OS).
# Builds /work/disk.img with the MDD partition layout, scaled down, and installs GRUB with the
# two grub-install commands of MDD's make_boot.sh. Only writes to loop devices it creates.
set -euo pipefail

apt-get update -qq
DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    grub2-common grub-pc-bin grub-efi-amd64-bin dosfstools e2fsprogs ntfs-3g fdisk parted \
    uuid-runtime udev >/dev/null 2>&1

# The container shares the host kernel. grub-install must never reach the host's EFI variables.
if grep -q efivarfs /proc/mounts; then
    echo "efivarfs is mounted in the container, stop" >&2
    exit 1
fi

devs=()
cleanup() {
    umount /mnt/esp 2>/dev/null || true
    umount /mnt/os 2>/dev/null || true
    for d in "${devs[@]}"; do losetup -d "$d"; done
    chown -R "$owner" /work
}
trap cleanup EXIT

# attach <file> <last partition>: sets $dev and waits for its last partition node
attach() {
    dev=$(losetup --find --show --partscan "$1")
    case "$dev" in
        /dev/loop[0-9]*) ;;
        *) echo "unexpected device: $dev" >&2; exit 1 ;;
    esac
    devs+=("$dev")
    for _ in $(seq 40); do
        [ -b "${dev}p$2" ] && return 0
        sleep 0.25
    done
    echo "${dev}p$2 did not appear" >&2
    exit 1
}

detach() {
    local keep=()
    losetup -d "$1"
    for d in "${devs[@]}"; do [ "$d" = "$1" ] || keep+=("$d"); done
    devs=("${keep[@]}")
}

# ranges <base>: turn "cmp -l" output into byte ranges, in hex
ranges() {
    awk -v w="$1" '
        { o = $1 - 1; if (o != e + 1) { if (k) printf "    0x%0" w "x-0x%0" w "x\n", s, e; s = o } e = o; k = 1 }
        END { if (k) printf "    0x%0" w "x-0x%0" w "x\n", s, e; else print "    none" }'
}

# Same partitioning commands as make_disk.sh, on a 256 MiB file: 16 MiB gap, p1 NTFS,
# p2 FAT32 type EF with the boot flag, p3 ext4 labelled "persistence".
img=/work/disk.img
truncate -s 256M "$img"
parted --script "$img" \
    mklabel msdos \
    mkpart primary fat32 16MiB 64MiB \
    mkpart primary fat32 64MiB 128MiB \
    mkpart primary ext3 128MiB 100%
fdisk "$img" >/dev/null <<EOF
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

echo "== $(grub-install --version), package grub-pc-bin $(dpkg-query -W -f='${Version}' grub-pc-bin)"
echo "== partition table"
fdisk -l "$img" | sed -n '/^Device/,$p'

attach "$img" 3
mkfs.ntfs -Ff -L "MetaDefender Drive" "${dev}p1" >/dev/null 2>&1
mkfs.vfat -F32 "${dev}p2" >/dev/null
fs_uuid=$(uuidgen --random)
mkfs.ext4 -q -U "$fs_uuid" -L persistence "${dev}p3"

mkdir -p /mnt/esp /mnt/os
mount "${dev}p2" /mnt/esp
mount "${dev}p3" /mnt/os
echo "fs_uuid=$fs_uuid" > /mnt/os/fs_uuid
echo "fs_label=persistence" > /mnt/os/fs_label
touch /mnt/os/MetaDefender_Live

dd if="$dev" of=/work/before.bin bs=512 count=1 status=none
echo "== sector 0 before grub-install: parted's boot code, first bytes" $(od -An -tx1 -N 8 /work/before.bin)

echo "== grub-install --target=i386-pc (make_boot.sh line 31)"
grub-install --target=i386-pc --boot-directory=/mnt/esp/boot --recheck -v "$dev" > /work/bios.log 2>&1
grep -o "grub-mkimage .*" /work/bios.log | sed -E "s|$dev|<loop>|g" || true
tail -n 1 /work/bios.log

echo "== grub-install --target=x86_64-efi --removable (make_boot.sh line 32)"
grub-install --target=x86_64-efi --efi-directory=/mnt/esp --boot-directory=/mnt/esp/boot \
    --removable --recheck -v > /work/efi.log 2>&1
grep -o "grub-mkimage .*" /work/efi.log || true
grep -ciE "efibootmgr|efivar" /work/efi.log | sed 's/^/  lines that mention efibootmgr or efivar: /' || true
tail -n 1 /work/efi.log

# A grub.cfg that does what MDD's grub-default.cfg does first, and prints it.
cat > /mnt/esp/boot/grub/grub.cfg <<'EOF'
if [ "$grub_platform" = "pc" ]; then
    serial --unit=0 --speed=115200
    terminal_output serial
fi
echo "grub: platform=$grub_platform"
echo "grub: prefix=$prefix root=$root"
search --no-floppy --set=root --file /MetaDefender_Live
source /fs_uuid
echo "grub: /MetaDefender_Live is on $root"
echo "grub: fs_uuid=$fs_uuid"
reboot
EOF

echo "== ESP (p2) after both runs"
(cd /mnt/esp && ls -l EFI/BOOT | awk 'NR > 1 {print "  EFI/BOOT/" $NF, $5}')
(cd /mnt/esp/boot/grub && for d in *; do
    if [ -d "$d" ]; then echo "  boot/grub/$d/ ($(ls "$d" | wc -l) files)"; else echo "  boot/grub/$d"; fi
done)
core=/mnt/esp/boot/grub/i386-pc/core.img
size=$(stat -c %s "$core")
n=$(( (size + 511) / 512 ))
echo "  boot/grub/i386-pc/core.img = $size bytes = $n sectors"
ls /mnt/esp/boot/grub/i386-pc/load.cfg 2>/dev/null || echo "  boot/grub/i386-pc/load.cfg: none"
for f in core.efi grub.efi; do
    if cmp -s /mnt/esp/EFI/BOOT/BOOTX64.EFI "/mnt/esp/boot/grub/x86_64-efi/$f"; then same="same bytes as BOOTX64.EFI"; else same="differs from BOOTX64.EFI"; fi
    echo "  boot/grub/x86_64-efi/$f = $(stat -c %s "/mnt/esp/boot/grub/x86_64-efi/$f") bytes, $same"
done
echo "  ESP filesystem UUID: $(blkid -s UUID -o value "${dev}p2")"

echo "== sector 0 (MBR) after grub-install"
dd if="$dev" of=/work/mbr.bin bs=512 count=1 status=none
boot_img=/usr/lib/grub/i386-pc/boot.img
same() {
    cmp -s -i "$1:$1" -n "$2" "$3" /work/mbr.bin && echo "yes" || echo "no"
}
echo "  0x000-0x002:" $(od -An -tx1 -N 3 /work/mbr.bin) "(jmp short to 0x065)"
echo "  0x003-0x059 kept from the old sector 0: $(same 3 $((0x5a - 3)) /work/before.bin)"
echo "  0x05a-0x1b7 taken from boot.img, bytes that differ:"
{ cmp -l -i $((0x5a)):$((0x5a)) -n $((0x1b8 - 0x5a)) "$boot_img" /work/mbr.bin || true; } \
    | awk 'function oct(v,  n, i) { n = 0; for (i = 1; i <= length(v); i++) n = n * 8 + substr(v, i, 1); return n }
        { printf "    0x%03x: boot.img %02x, disk %02x\n", $1 - 1 + 90, oct($2), oct($3) }'
echo "  0x05c-0x063 (kernel_sector):" $(od -An -tx1 -j $((0x5c)) -N 8 /work/mbr.bin)
echo "  0x1b8-0x1fd kept from the old sector 0 (disk signature, partition table): $(same $((0x1b8)) $((0x1fe - 0x1b8)) /work/before.bin)"
echo "  0x1fe-0x1ff:" $(od -An -tx1 -j 510 -N 2 /work/mbr.bin)
for i in 0 1 2; do
    o=$((0x1be + 16 * i))
    echo "  entry $((i + 1)): status" $(od -An -tx1 -j $o -N 1 /work/mbr.bin) \
        "type" $(od -An -tx1 -j $((o + 4)) -N 1 /work/mbr.bin)
done

echo "== sectors after the MBR, up to p1 at sector 32768"
dd if="$dev" bs=512 skip=1 count=2047 status=none > /work/gap.bin
od -An -v -tx1 -w512 /work/gap.bin | awk '
    BEGIN { e = -1 }
    { for (i = 1; i <= NF; i++) if ($i != "00") { if (NR != e + 1) { if (k) r = r " " s "-" e; s = NR } e = NR; k = 1; next } }
    END { print "  non-zero sectors:" r " " s "-" e }'
if dd if="$dev" bs=512 skip=2048 count=$((32768 - 2048)) status=none | cmp -s -n $(((32768 - 2048) * 512)) - /dev/zero; then
    echo "  sectors 2048-32767: all zero"
fi
echo "  sectors 1-$n, ranges that differ from boot/grub/i386-pc/core.img:"
{ cmp -l -n "$size" /work/gap.bin "$core" || true; } | ranges 4
echo "  sector 1, ranges that differ from /usr/lib/grub/i386-pc/diskboot.img:"
{ cmp -l -n 512 /work/gap.bin /usr/lib/grub/i386-pc/diskboot.img || true; } | ranges 3
echo "  blocklist in sector 1: start" $(od -An -tu8 -j $((0x1f4)) -N 8 /work/gap.bin) \
    "count" $(od -An -tu2 -j $((0x1fc)) -N 2 /work/gap.bin) "segment 0x"$(od -An -tx2 -j $((0x1fe)) -N 2 /work/gap.bin | tr -d ' ')
echo "  u32 at core.img offset 0x210:" $(od -An -tu4 -j $((0x210)) -N 4 /work/gap.bin)
rm -f /work/gap.bin /work/mbr.bin /work/before.bin

umount /mnt/esp /mnt/os
detach "$dev"

# A copy whose ESP no longer has EFI/BOOT/BOOTX64.EFI, for run.sh.
cp --sparse=always "$img" /work/noefi.img
attach /work/noefi.img 2
mount "${dev}p2" /mnt/esp
mv /mnt/esp/EFI/BOOT/BOOTX64.EFI /mnt/esp/EFI/BOOT/BOOTX64.EFI.off
umount /mnt/esp
detach "$dev"

# The gap must hold core.img: put p1 at sector 63, then at sector 34, and install again.
for start in 63 34; do
    small=/work/small.img
    rm -f "$small"
    truncate -s 64M "$small"
    parted --script --align none "$small" unit s mklabel msdos mkpart primary fat32 "${start}s" 100%
    attach "$small" 1
    mkfs.vfat -F32 "${dev}p1" >/dev/null 2>&1
    mount "${dev}p1" /mnt/esp
    echo "== p1 starts at sector $start: grub-install --target=i386-pc"
    { grub-install --target=i386-pc --boot-directory=/mnt/esp/boot "$dev" 2>&1 || true; } \
        | sed -E "s|$dev|<loop>|g; s/^/  /"
    umount /mnt/esp
    detach "$dev"
done
rm -f /work/small.img
