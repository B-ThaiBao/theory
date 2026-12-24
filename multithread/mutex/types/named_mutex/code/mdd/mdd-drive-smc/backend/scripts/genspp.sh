#!/bin/bash
# Export one SPP to a USB stick; run it via `spp_run.sh run <minAvailMB>` (FD-8090).
# stdout for SupportPackageExporter: USB_READY, then RESULT <file> <size> or ENOSPC usb|smc <freeMB>.
set -eE
cwd="$(dirname "$0")"
source "$cwd/common.sh"
# FD-8090: exit on cancel; the unit's ExecStopPost does the cleanup, even after a SIGKILL.
trap 'exit 143' INT TERM

if [[ $EUID -ne 0 ]]; then
    error_echo "$0 must be run as root or with sudo."
    exit "$ErrorCode_PermissionDenied"
fi

minAvailMB=$1
readonly SMCLOG_DIR="smclog"
readonly LOG_DAYS=1
readonly LOCK_WAIT_SEC=30
# Free-space floor (MB) below which a failure is classified as "disk full" (FD-7712).
readonly ENOSPC_FLOOR_MB=100
readonly ERR_SNIPPET_LEN=300 # chars of a command's stderr kept in the log

# pigz uses all cores (~3x gzip at the same ratio); level 1 favours speed, like the
# Drive's own gen-support-package. Exported for mdd-gen-support-package.sh.
SPP_GZIP_LEVEL="${SPP_GZIP_LEVEL:-1}"
if command -v pigz >/dev/null 2>&1; then
    SPP_COMPRESS="pigz -${SPP_GZIP_LEVEL}"
else
    SPP_COMPRESS="gzip -${SPP_GZIP_LEVEL}"
fi
export SPP_COMPRESS

# If any path in $@ is under the floor, report which side ran dry (FD-7712.1) and exit.
exit_if_disk_full() {
    local path avail_mb side
    for path in "$@"; do
        # FD-7712.3: on a 100 % full fs even mkdir fails — measure the nearest existing ancestor.
        while [[ ! -e "$path" && "$path" != "/" ]]; do path=$(dirname "$path"); done
        avail_mb=$(df --output=avail -BM "$path" 2>/dev/null | tail -1 | tr -dc '0-9')
        if [[ -n "$avail_mb" ]] && (( avail_mb < ENOSPC_FLOOR_MB )); then
            [[ "$path" == "$SPP_DRIVE"* ]] && side="usb" || side="smc"
            error_echo "$path has ${avail_mb} MB free — treating the failure as disk full"
            console_echo "ENOSPC $side $avail_mb"
            exit "$ErrorCode_NotEnoughSpace"
        fi
    done
}
# Exit with $1, or with NotEnoughSpace when one of the paths in $2.. ran dry.
fail() {
    local rc="$1"
    shift
    exit_if_disk_full "$@"
    exit "$rc"
}

# MDD support package from the flashed image, mounted read-only via $SPP_LOOP_DEV.
# Best effort: any failure other than disk full ships the SMC diagnostics alone.
stage_mdd_package() {
    local pkg="$1" mnt="$2" rc=0 err=""
    # A read-write loop lets an ro mount replay a dirty ext4 journal; noload left checksum-failing dirs.
    if [[ ! -f "$OTG_IMG_PATH" ]] || ! losetup -P "$SPP_LOOP_DEV" "$OTG_IMG_PATH" 2>/dev/null; then
        error_echo "MDD SPP: cannot attach $OTG_IMG_PATH, skipping the MDD package"
        return 0
    fi
    udevadm settle || true
    mkdir -p "$mnt/os" "$mnt/data"
    mount -o ro "${SPP_LOOP_DEV}p3" "$mnt/os" 2>/dev/null || info_echo "MDD SPP: cannot mount os (p3)"
    mount -o ro "${SPP_LOOP_DEV}p1" "$mnt/data" 2>/dev/null || info_echo "MDD SPP: cannot mount data (p1)"
    if mountpoint -q "$mnt/os" || mountpoint -q "$mnt/data"; then
        export MDD_ROOT="$mnt"
        source "$cwd/smc-mdd-env.sh" 2>/dev/null || true
        anchor_echo "Compressing MDD support package ($SPP_COMPRESS)..."
        err=$(bash "$cwd/mdd-gen-support-package.sh" "$pkg/mdd_support_package.tar.gz" 2>&1 >/dev/null) || rc=$?
    fi
    umount "$mnt/data" 2>/dev/null || true
    umount "$mnt/os" 2>/dev/null || true
    losetup -d "$SPP_LOOP_DEV" 2>/dev/null || true
    if (( rc != 0 )); then
        error_echo "MDD SPP: mdd-gen-support-package.sh rc=$rc: ${err:0:ERR_SNIPPET_LEN}"
        rm -f "$pkg/mdd_support_package.tar.gz"
        return 1
    fi
}

info_echo "Gen SPP at $(date)"

# FD-7009: unpin so the stick can enumerate, and never re-pin on exit (it can wedge the TPS
# controller); otg-start.sh re-pins later, and lock 209 keeps it from doing so mid-run.
exec 209>"$LOCKFILE209_USB_HOST"
if ! flock -w "$LOCK_WAIT_SEC" 209; then
    error_echo "USB host interlock still held after ${LOCK_WAIT_SEC}s"
    exit "$ErrorCode_SystemBusy"
fi
spp_cleanup   # leftovers of a run cut by a power loss before boot cleanup could see them
echo 0 > "$OTG_PIN_DESIRED_FILE" 2>/dev/null || true
if smc_set_usb_device_role_pin 0; then
    error_echo "unpinned device role for USB stick detection"
    sleep 3   # dwc3/xhci role switch, then the stick enumerates
fi

usb_found=$("$cwd/getexternalstoragedev.sh" "USB" "--reload-typeCDriver") || true
if [[ -z "$usb_found" ]]; then
    error_echo "No USB found or cannot mount USB"
    exit "$ErrorCode_NoRemovable"
fi
# 0 MB: its df on the bare /dev node reads devtmpfs; capacity is checked once the stick is mounted.
usb_dev=$("$cwd/get-good-partition.sh" "$usb_found" 0) || true
if [[ -z "$usb_dev" ]]; then
    error_echo "No usable partition on $usb_found"
    exit "$ErrorCode_NoRemovable"
fi

exec 201>"$LOCKFILE201"
if ! flock -w "$LOCK_WAIT_SEC" 201; then
    error_echo "$LOCKFILE201 still held after ${LOCK_WAIT_SEC}s"
    exit "$ErrorCode_SystemBusy"
fi
if findmnt -n -S "$usb_dev" >/dev/null; then
    info_echo "Umount $usb_dev from $(findmnt -n -o TARGET -S "$usb_dev" | head -1) before mounting it to $SPP_DRIVE..."
    umount_helper "$usb_dev" || true
fi
info_echo "Mounting $usb_dev to $SPP_DRIVE..."
if ! spp_mount_stick "$usb_dev"; then
    error_echo "Cannot mount $usb_dev at $SPP_DRIVE"
    exit "$ErrorCode_MountFailure"
fi
rm -f "$SPP_DRIVE/$SMCLOG_DIR"/*.part   # left by a run interrupted on this stick
# FD-8090: measure before the first write, so a full stick reports "USB full", not "USB invalid".
free_mb=$(df --output=avail -BM "$SPP_DRIVE" | tail -1 | tr -dc '0-9')
if [[ -n "$free_mb" ]] && (( free_mb < minAvailMB )); then
    error_echo "USB stick has ${free_mb} MB free, below the ${minAvailMB} MB minimum"
    console_echo "ENOSPC usb $free_mb"
    exit "$ErrorCode_NotEnoughSpace"
fi
mkdir -p "$SPP_DRIVE/$SMCLOG_DIR" || fail "$ErrorCode_MountFailure"
console_echo "USB_READY"

# FD-7712: stage smc_diagnostics.tar.gz + mdd_support_package.tar.gz, then write a plain tar of
# them straight to the stick.
root=$(spp_staging_root)
pkg="$root/pkg"
info_echo "SPP staging under $root"
mkdir -p "$root/smc" "$pkg" 2>/dev/null || fail "$ErrorCode_Others" "$root"
# stderr is kept in memory: the staging fs may be the one that is full.
err=$(stage_smc_diagnostics "$root/smc" "$LOG_DAYS" 2>&1 >/dev/null) || { error_echo "staging SMC diagnostics failed: ${err:0:ERR_SNIPPET_LEN}"; fail "$ErrorCode_Others" "$root"; }
anchor_echo "Compressing SMC diagnostics ($SPP_COMPRESS)..."
err=$(tar -I "$SPP_COMPRESS" -cf "$pkg/$DTK_SPP_FILENAME" -C "$root/smc" . 2>&1) || { error_echo "tar failed: ${err:0:ERR_SNIPPET_LEN}"; fail "$ErrorCode_Others" "$root"; }
rm -rf "$root/smc"   # raw copies (incl. coredumps) no longer needed — lowers the peak
stage_mdd_package "$pkg" "$root/mnt" || exit_if_disk_full "$root"   # only disk full is fatal

# FD-8090: written as .part and renamed once on the stick, so it never holds a cut-short
# archive under the final name. No retry: a write error here is a full or pulled stick.
final="$SPP_DRIVE/$SMCLOG_DIR/$("$cwd/get_phone_serial.sh")_$(date +%Y%m%d_%H%M%S).tar"
anchor_echo "Writing $final ($(du -sh "$pkg" 2>/dev/null | cut -f1) of members)..."
if ! err=$(tar -cf "$final.part" -C "$pkg" . 2>&1) || ! sync "$final.part" || ! mv "$final.part" "$final"; then
    error_echo "writing $final failed: ${err:0:ERR_SNIPPET_LEN}"
    trap 'rm -f "$final.part"' EXIT   # on exit: the disk-full check must still see the partial file
    fail "$ErrorCode_FileNotFound" "$SPP_DRIVE"
fi
size_bytes=$(stat -c %s "$final")
if (( size_bytes == 0 )); then   # FD-7712: never report an empty archive as success
    rm -f "$final"
    fail "$ErrorCode_FileNotFound"
fi
# DTK handoff (FD-6787.1): SMC-only member; SupportPackageExporter pushes it onto the image after we exit 0.
if ! cp -f "$pkg/$DTK_SPP_FILENAME" "$SMC_MDD_DTK_SPP_FILE" 2>/dev/null; then
    error_echo "failed to stage the SPP copy for DTK, skipping"
    rm -f "$SMC_MDD_DTK_SPP_FILE"
fi
sync
umount "$SPP_DRIVE" || umount -l "$SPP_DRIVE" || true
info_echo "SPP generated and saved to USB at $(date)"
console_echo "RESULT $(basename "$final") $(numfmt --to=iec --round=nearest --suffix=B --format=%.2f "$size_bytes")"
exit "$ErrorCode_Success"
