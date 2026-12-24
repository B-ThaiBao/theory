#!/bin/bash
# Runs as root inside the ubuntu:24.04 container started by run.sh.
# Lays out a small disk the way make_disk.sh does, then runs MDD's own make_boot.sh (the copy in
# ../mdd/scripts/) on it: grub-install runs inside a chroot of the MDD squashfs (/squash.img).
# p3 gets MDD's kernel and initrd, and a tiny test root filesystem instead of the real squashfs.
# Only writes to loop devices it creates; the squashfs is attached read-only.
set -euo pipefail

apt-get update -qq
DEBIAN_FRONTEND=noninteractive apt-get install -y -qq --no-install-recommends \
    dosfstools e2fsprogs ntfs-3g fdisk parted uuid-runtime squashfs-tools busybox-static \
    lsof udev sbsigntool >/dev/null 2>&1

# The container shares the host kernel. grub-install must never reach the host's EFI variables.
if grep -q efivarfs /proc/mounts; then
    echo "efivarfs is mounted in the container, stop" >&2
    exit 1
fi

mnt=/opd-vusb/mnt
squash_mount=/opd-vusb/squash-mount
devs=()
cleanup() {
    for m in dev sys proc mnt; do umount "$squash_mount/$m" 2>/dev/null || true; done
    for m in "$squash_mount" "$mnt/efi" "$mnt/os"; do umount "$m" 2>/dev/null || true; done
    for d in "${devs[@]}"; do losetup -d "$d"; done
    chown -R "$owner" /work
}
trap cleanup EXIT

# loop <losetup options...>: sets $dev to a new loop device
loop() {
    dev=$(losetup --find --show "$@")
    case "$dev" in
        /dev/loop[0-9]*) ;;
        *) echo "unexpected device: $dev" >&2; exit 1 ;;
    esac
    devs+=("$dev")
}

# The MDD layout, scaled down: 16 MiB gap, p1 NTFS, p2 FAT32 type EF with the boot flag (the ESP
# gets a copy of the squashfs /boot, about 330 MB), p3 ext4 "persistence". Same commands as
# make_disk.sh lines 146-185.
img=/work/disk.img
truncate -s 1088M "$img"
parted --script "$img" \
    mklabel msdos \
    mkpart primary fat32 16MiB 48MiB \
    mkpart primary fat32 48MiB 560MiB \
    mkpart primary ext3 560MiB 100%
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

loop --partscan "$img"
disk=$dev
for _ in $(seq 40); do [ -b "${disk}p3" ] && break; sleep 0.25; done

# make_disk.sh lines 224-251
fs_uuid=$(uuidgen --random)
mkfs.vfat -F32 "${disk}p2" >/dev/null
mkfs.ntfs -Ff -L "MetaDefender Drive" "${disk}p1" >/dev/null 2>&1
mkfs.ext4 -q -U "$fs_uuid" -L persistence "${disk}p3"
mkdir -p "$mnt"/{efi,os,data}
mount "${disk}p2" "$mnt/efi"
mount "${disk}p3" "$mnt/os"
echo "fs_uuid=${fs_uuid}" > "$mnt/os/fs_uuid"
echo "fs_label=persistence" > "$mnt/os/fs_label"
echo mdd > "$mnt/os/prod_id"
echo > "$mnt/os/opd_board"
mkdir -p "$mnt"/efi/{boot,boot/grub}
echo "/ union" >> "$mnt/os/persistence.conf"
mkdir "$mnt"/os/{factory,current,previous}

# make_disk.sh line 86: the squashfs, read-only
loop --read-only /squash.img
mkdir -p "$squash_mount"
mount -t squashfs -o ro "$dev" "$squash_mount"
echo "== squashfs: $(cat "$squash_mount/etc/opd_version"), $(ls "$squash_mount"/boot/vmlinuz-*)"

# make_disk.sh lines 291-309: kernel and initrds, hard-linked into current and previous
cp "$squash_mount"/boot/vmlinuz* "$mnt/os/factory/vmlinuz"
cp "$squash_mount"/boot/initrd.img-* "$mnt/os/factory/initrd"
cp "$squash_mount"/boot/initrd-small.img-* "$mnt/os/factory/initrd-small"
for f in vmlinuz initrd initrd-small; do
    ln "$mnt/os/factory/$f" "$mnt/os/current/$f"
    ln "$mnt/os/factory/$f" "$mnt/os/previous/$f"
done

# make_disk.sh line 320: MDD's make_boot.sh, unchanged
echo "== make_boot.sh $squash_mount <loop> $mnt"
bash /mdd/scripts/make_boot.sh "$squash_mount" "$disk" "$mnt" > /work/make_boot.log 2>&1
sed -E "s|$disk|<loop>|g" /work/make_boot.log \
    | grep -E "^\+ /usr/sbin/grub-install|^Installing for|^Installation finished|^[a-z].*(grub|partition|usb boot)" \
    | sed 's/^/  /'

# A test root filesystem stands in for the 2 GB MDD squashfs (make_disk.sh lines 327-329).
# Its /sbin/init reports how it was booted, keeps a note across boots, then powers off.
root=/work/root
mkdir -p "$root"/{bin,sbin,dev,proc,sys,run,tmp,etc,var/lib}
cp /usr/bin/busybox "$root/bin/busybox"
for a in sh mount cat grep sed tr ls sync poweroff dmesg uname; do ln -s busybox "$root/bin/$a"; done
cat > "$root/sbin/init" <<'EOF'
#!/bin/sh
exec > /dev/ttyS0 2>&1
if [ -d /sys/firmware/efi ]; then fw=UEFI; else fw=BIOS; fi
echo "init: booted through $fw, kernel $(uname -r)"
dmesg | grep -E 'secureboot:|Freeing initrd memory' | sed 's/^\[[ 0-9.]*\] /init: dmesg: /'
echo "init: /proc/cmdline = $(cat /proc/cmdline)"
echo "init: fs_uuid from the environment = $fs_uuid"
grep -E ' / | /run/live/' /proc/mounts | while read -r src dir type opts rest; do
    echo "init: $dir  $type  $src"
    echo "$opts" | tr ',' '\n' | grep -E '^(lowerdir|upperdir|workdir)=' | sed 's/^/init:     /'
done
echo "init: loop0 backing file = $(cat /sys/block/loop0/loop/backing_file)"
echo "init: note from the previous boot = $(cat /var/lib/boot-note 2>/dev/null || echo none)"
echo "written during the $fw boot" > /var/lib/boot-note
sync
echo "init: the note is now at $(ls /run/live/persistence/*/rw/var/lib/boot-note)"
poweroff -f
EOF
chmod +x "$root/sbin/init"
mksquashfs "$root" "$mnt/os/factory/filesystem.squashfs" -quiet -noappend -all-root >/dev/null
ln "$mnt/os/factory/filesystem.squashfs" "$mnt/os/current/filesystem.squashfs"
ln "$mnt/os/factory/filesystem.squashfs" "$mnt/os/previous/filesystem.squashfs"
rm -rf "$root"

echo "== ESP (p2): EFI/BOOT"
for f in "$mnt"/efi/EFI/BOOT/*; do
    from=""
    for p in /usr/lib/shim/shimx64.efi.signed.latest /usr/lib/shim/mmx64.efi /usr/lib/shim/BOOTX64.CSV \
             /usr/lib/grub/x86_64-efi-signed/gcdx64.efi.signed /usr/lib/grub/x86_64-efi-signed/grubx64.efi.signed; do
        cmp -s "$f" "$squash_mount$p" && from="= $p in the squashfs"
    done
    echo "  ${f#$mnt/efi/} $(stat -c %s "$f") $from"
done
if [ -f "$mnt/efi/EFI/BOOT/grub.cfg" ]; then
    echo "  EFI/BOOT/grub.cfg:"
    sed 's/^/    /' "$mnt/efi/EFI/BOOT/grub.cfg"
fi
echo "  ESP filesystem UUID: $(blkid -s UUID -o value "${disk}p2")"
echo "== ESP (p2): boot/"
ls -p "$mnt/efi/boot" | sed 's/^/  /'
echo "  boot/grub/grub.cfg is grub-default.cfg: $(cmp -s "$mnt/efi/boot/grub/grub.cfg" "$squash_mount/boot/grub/grub-default.cfg" && echo yes || echo no)"
echo "  boot/grub/i386-pc/core.img = $(stat -c %s "$mnt/efi/boot/grub/i386-pc/core.img") bytes"

echo "== p3 (persistence)"
(cd "$mnt/os" && ls -p | sed 's/^/  /')
echo "  links and inode of each file in factory/, current/, previous/:"
(cd "$mnt/os" && for f in factory/* current/* previous/*; do
    [ -f "$f" ] && echo "    $(stat -c '%h %i %s' "$f") $f"
done)
echo "  du -sh factory current previous: $(cd "$mnt/os" && du -shc factory current previous | tail -n 1)"
echo "  persistence.conf: $(cat "$mnt/os/persistence.conf")"

echo "== who signed each stage (sbverify --list)"
for f in "$mnt/efi/EFI/BOOT/BOOTX64.EFI" "$mnt/efi/EFI/BOOT/grubx64.efi" "$mnt/os/current/vmlinuz"; do
    echo "  ${f#$mnt/}: $(sbverify --list "$f" 2>/dev/null | sed -n 's/.*subject: .*CN=//p' | head -n 1)"
done

echo "== sector 0 and the gap after MDD's grub-install"
echo "  0x05c-0x063 (kernel_sector):" $(od -An -tx1 -j $((0x5c)) -N 8 "$disk")
echo "  status bytes: p1" $(od -An -tx1 -j $((0x1be)) -N 1 "$disk") "p2" $(od -An -tx1 -j $((0x1ce)) -N 1 "$disk") \
    "p3" $(od -An -tx1 -j $((0x1de)) -N 1 "$disk")
dd if="$disk" bs=512 skip=1 count=2047 status=none | od -An -v -tx1 -w512 | awk '
    BEGIN { e = -1 }
    { for (i = 1; i <= NF; i++) if ($i != "00") { if (NR != e + 1) { if (k) r = r " " s "-" e; s = NR } e = NR; k = 1; next } }
    END { print "  non-zero sectors before LBA 2048:" r " " s "-" e }'

umount "$squash_mount"
umount "$mnt/efi" "$mnt/os"

# A copy without EFI/BOOT/grub.cfg, to see which grub.cfg the signed GRUB reads (run.sh boots it).
cp --sparse=always "$img" /work/nocfg.img
loop --partscan /work/nocfg.img
for _ in $(seq 40); do [ -b "${dev}p2" ] && break; sleep 0.25; done
mount "${dev}p2" "$mnt/efi"
rm "$mnt/efi/EFI/BOOT/grub.cfg"
umount "$mnt/efi"
