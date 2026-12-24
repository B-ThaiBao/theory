#!/bin/bash
set -eE
# FD-7740: sourcing re-installs this trap in every script, so it is THE trap that fires. Report on
# stderr: several scripts' stdout is parsed by the daemon (execCommand) or by `$(...)` in a parent.
trap 'echo "ERR: in $0 on line $LINENO" >&2' ERR

safe_source_profile() {
    # Save current shell options
    local old_opts
    old_opts=$(set +o)

    # profile scripts are not nounset-safe
    set +u
    shopt -s nullglob
    for _smc_f in /etc/profile.d/smc*; do source "$_smc_f"; done
    shopt -u nullglob

    # Restore previous shell options exactly
    eval "$old_opts"
}

console_echo () {
    echo "$@" >&3
}

# Internal logger
_log_internal() {
    local caller_line
    local caller_file
    # Start from index 1 to skip this function itself
    local i=1
    while [[ $i -lt ${#BASH_SOURCE[@]} ]]; do
        caller_file="${BASH_SOURCE[$i]}"
        caller_line="${BASH_LINENO[$((i - 1))]}"
        # Stop at the first script that is not common.sh
        if [[ "$caller_file" != *"/common.sh" ]]; then
            break
        fi
        ((i++))
    done

    # Fallback if all frames are common.sh
    [[ -z "$caller_file" ]] && caller_file="${BASH_SOURCE[1]}"
    [[ -z "$caller_line" ]] && caller_line="${BASH_LINENO[0]}"

    caller_file="$(readlink -f "$caller_file" 2>/dev/null || echo "$caller_file")"
    local datetime
    datetime="$(date '+%Y-%m-%d %H:%M:%S')"

    # FD-7753: a failed log write must never abort the calling script. Every script
    # runs under `set -eE` with stdout AND stderr redirected into smc.log; when the
    # root fs is full the printf fails, the old fallback `echo >&2` failed too (same
    # file) and — being unconditional — errexit killed the script at its first log
    # line (smc_setup_disk.sh → exit 1 → "SIM Tray Detached"). Fallback goes to the
    # kernel log instead (survives a full disk), and every branch is non-fatal.
    if ! printf "%s [PID %s] %s[%s]: %s\n" "$datetime" "$$" $(basename "$caller_file") "$caller_line" "$@" >&1 2>/dev/null; then
        { printf "smc %s[%s]: %s (log write failed)\n" "$(basename "$caller_file")" "$caller_line" "$*" > /dev/kmsg; } 2>/dev/null || true
    fi
    return 0
}

# Logging (in log file) - only if an engineer set SMC_LOG_LEVEL=debug (FD-8423: no longer the update channel, which
# goes back to main on its own). In the environment or in /etc/profile.d/smc_m.sh, as smc-be reads it.
info_echo() {
    safe_source_profile
    local level="${SMC_LOG_LEVEL:-}" # nounset callers
    [[ "${level,,}" != "debug" ]] && return 0
    _log_internal "$@"
}

# Always logs errors
error_echo() {
    _log_internal "$@"
}

anchor_echo() {
    _log_internal "$@"
}

anchor_echo_rotation() {
    exec {OLD_FD}>&1
    exec >> "${LOG_FILE}_rotation" 2>&1

    _log_internal "$@"
    lines=$(wc -l < "${LOG_FILE}_rotation" 2>/dev/null || echo 0)
    if (( lines > 1000000 )); then
        # delete only the first line in-place (sed -i needs a temp file: never fatal on a full disk)
        sed -i '1d' "${LOG_FILE}_rotation" 2>/dev/null || true
    fi

    # Restore old stdout
    exec 1>&${OLD_FD} 2>&1
    exec {OLD_FD}>&-
}

console_echo_run() {
    "$@" >&3
}

anchor_echo_run() {
    safe_source_profile

    anchor_echo "[RUN] $*"

    # Capture both stdout and stderr
    local tmpfile
    tmpfile=$(mktemp)

    if "$@" >"$tmpfile" 2>&1; then
        exit_code=0
    else
        exit_code=$?
    fi

    output=$(<"$tmpfile")
    rm -f "$tmpfile"

    # Log command output and result
    [[ -n "$output" ]] && anchor_echo "$output"
    if [[ $exit_code -ne 0 ]]; then
        error_echo "Command failed (exit $exit_code): $*"
    else
        info_echo "Command succeeded: $*"
    fi

    return $exit_code
}

umount_helper() {
    local dev="$1"
    local caller_line=${BASH_LINENO[0]}
    local caller_file="${BASH_SOURCE[1]}"
    caller_file="$(readlink -f "$caller_file" 2>/dev/null || echo "$caller_file")"

    # Validate block device
    if [[ ! -b "$dev" ]]; then
        anchor_echo "$caller_file[$caller_line]: $dev is not a block device"
        return $ErrorCode_MountFailure
    fi

    # Find all mountpoints for this block device
    local mps
    mps=$(findmnt -nr -o TARGET --source "$dev")

    if [[ -z "$mps" ]]; then
        return $ErrorCode_Success
    fi

    # Only sync when something is actually mounted — avoids flushing the entire
    # USB gadget image file's dirty pages on every no-op umount_helper call.
    sync
    sleep 0.1

    for mp in $mps; do
        local tries=0
        while true; do
            if umount "$mp"; then
                break
            fi

            ((tries++)) || true
            if [[ $tries -ge 30 ]]; then
                # FD-8274: no lazy unmount. It only hides the mount point: the filesystem stays live while anything
                # uses it, so a caller told "unmounted" would hand the image over (to the host, a flash) with a writer
                # still on it.
                error_echo "$caller_file[$caller_line]: umount $mp failed after $tries retries"
                return $ErrorCode_MountFailure
            fi

            info_echo "$caller_file[$caller_line]: Failed to unmount $mp, retrying... ($tries/30)"
            anchor_echo_run lsblk
            anchor_echo_run lsof "$mp" || true
            anchor_echo_run fuser -vm "$mp" || true
            sleep 0.2
        done
    done

    return $ErrorCode_Success
}

mount_helper() {
    local mode="$1"
    local device="$2"
    local mount_point="$3"
    local caller_line=${BASH_LINENO[0]}
    local caller_file="${BASH_SOURCE[1]}"
    caller_file="$(readlink -f "$caller_file" 2>/dev/null || error_echo "$caller_file")"

    # Check if device exists
    if [[ ! -b "$device" ]]; then
        error_echo "$caller_file[$caller_line]: Device $device not present!"
        anchor_echo_run lsblk
        return $ErrorCode_FileNotFound
    fi

    # Check if already mounted at mount_point
    if mountpoint -q "$mount_point"; then
        local existing
        existing=$(findmnt -rn -o SOURCE -M "$mount_point")

        if [[ "$existing" == "$device" ]]; then
            info_echo "$caller_file[$caller_line]: $device already mounted on $mount_point"
            return $ErrorCode_Success
        else
            error_echo "$caller_file[$caller_line]: $mount_point already used by $existing"
            return $ErrorCode_MountFailure
        fi
    fi

    # Retry logic
    local i
    for i in {1..3}; do
        # 3>&-: close the saved console fd (common.sh does `exec 3>&1`). NTFS mounts fork a
        # long-lived ntfs-3g FUSE daemon that inherits our fds; fd 3 is the execCommand popen
        # pipe, so if the daemon keeps it open the C++ reader blocks forever waiting for EOF even
        # after this script exits. </dev/null >/dev/null 2>&1 detaches std fds; 3>&- drops the pipe.
        if mount -o "$mode" "$device" "$mount_point" </dev/null >/dev/null 2>&1 3>&-; then
            return $ErrorCode_Success
        fi
        if [[ "$mode" == "rw" ]] && blkid -o value -s TYPE "$device" 2>/dev/null | grep -qx ntfs; then
            info_echo "NTFS detected, running ntfsfix on $device"
            ntfsfix "$device" 2>/dev/null || true  # clear dirty flag AND log; ignore failure so retry loop continues
        else
            sleep 0.2
        fi
    done

    error_echo "$caller_file[$caller_line]: Failed to mount $device on $mount_point with $mode."
    anchor_echo_run lsblk
    return $ErrorCode_MountFailure
}

mount_helper_rw() {
    DEV="$1"
    local extra_opts="${3:-}" # optional: e.g. uid=,gid= so a non-root owner can access the mount
    if [[ -e /sys/class/block/$(basename "$DEV")/loop ]]; then
        if [[ -e /sys/block/$LOOP_NAME/ro && "$(</sys/block/$LOOP_NAME/ro)" == "1" ]]; then
            return $ErrorCode_MountFailure
        fi
    fi
    local mode="rw"
    [[ -n "$extra_opts" ]] && mode="rw,$extra_opts"
    mount_helper "$mode" "$1" "$2" || return $?
    return $ErrorCode_Success
}

mount_helper_ro() {
    DEV="$1"
    MNT="$2"
    local extra_opts="${3:-}" # optional: e.g. uid=,gid= so a non-root owner can access the mount

    FS_TYPE=$(blkid -o value -s TYPE "$DEV" 2>/dev/null)
    OPTS="ro"
    case "$FS_TYPE" in
        ntfs|ext4|ext3)
            OPTS="ro,noload"
            ;;
        *)
            OPTS="ro"
            ;;
    esac
    [[ -n "$extra_opts" ]] && OPTS="$OPTS,$extra_opts"

    if [[ -e /sys/class/block/$(basename "$DEV")/loop ]]; then
        if [[ -e /sys/block/$LOOP_NAME/ro && "$(</sys/block/$LOOP_NAME/ro)" == "0" ]]; then
            return $ErrorCode_MountFailure
        fi
    fi
    mount_helper "$OPTS" "$DEV" "$MNT" || return $?
    return $ErrorCode_Success
}

#unmount uefi
umount_uefi_part() {
    if mount | grep -q "${LOOP_DEV}p2"; then
        umount_helper "${LOOP_DEV}p2" # this should release FD 200
    fi
}
#unmount ntfs
umount_data_part() {
    if mount | grep -q "${LOOP_DEV}p1"; then
        umount_helper "${LOOP_DEV}p1" # this should release FD 200
    fi
}

# Unmount all partitions of the loop device safely
umount_loop_dev_helper() {
    for part in /dev/"${LOOP_DEV##*/}"p*; do
        [[ -b "$part" ]] || continue

        umount_helper "$part" || return $ErrorCode_MountFailure
    done
}

# Pids of the processes running `mount`, a mount helper or ntfs-3g on a partition of $LOOP_DEV, matched by executable
# name (comm) and the partition among their arguments, not by command-line text any process could merely mention.
loop_dev_mount_procs() {
    local pid
    for pid in $(pgrep -f -- "${LOOP_DEV}p[0-9]"); do
        proc_is_loop_dev_mount "$pid" && echo "$pid"
    done
}

proc_is_loop_dev_mount() {
    case "$(proc_comm "$1")" in
        mount | mount.* | ntfs-3g) [[ -n "$(proc_loop_dev_partition "$1")" ]] ;;
        *) return 1 ;;
    esac
}

proc_comm() { cat "/proc/$1/comm" 2>/dev/null; }

proc_loop_dev_partition() { tr '\0' '\n' 2>/dev/null < "/proc/$1/cmdline" | grep -m1 -x -- "${LOOP_DEV}p[0-9]*"; }

# The state letter of /proc/<pid>/stat (R, S, D, T, ...), after the comm in parentheses, which may hold spaces.
proc_state() {
    local stat
    stat=$(cat "/proc/$1/stat" 2>/dev/null) || return 1
    stat=${stat##*) }
    echo "${stat%% *}"
}

# FD-8274: stop what a killed mount script left still mounting on $LOOP_DEV: its `mount`, and the mount helper or ntfs-3g
# that one starts. They drop the popen pipe (mount_helper), so nothing waited for them, and a stalled one could still
# mount a later attach of the same loop device. Call only while no MDD session is open, so that every such process is
# left from a killed run (MddImageAccess calls this while Opening; one at a time).
#
# A mount that is still in flight is killed. The server of a mount that landed (ntfs-3g) is never killed: that would
# lose its unflushed writes. It is left for umount_helper, which unmounts it cleanly or fails. Telling the two apart
# needs a mount state that cannot change under the check, so:
#   1. Every candidate is stopped first, until no new one appears: a stopped process cannot fork (ntfs-3g daemonizes
#      by forking), so this ends.
#   2. A signal stops a process only on its way back to user space: one inside mount(2) finishes it first. So the
#      mounts are final only once every candidate is really stopped (T); one that is not within 3s fails the whole
#      step, and every candidate is resumed.
#   3. Each candidate is checked again (a pid can be reused), then classified: `mount` itself is never a server and is
#      killed; a helper whose partition is mounted serves it and is resumed; any other is in flight and is killed.
# Interrupted (INT, TERM, or an exit through an error), it resumes every candidate it stopped before it goes. A SIGKILL
# cannot be trapped: candidates it left stopped are found again by the next run (a mount, or `smc-linux terminate`
# through mdd_image_umount.sh --stop-orphans), which resumes or kills them.
stop_orphan_mounts() {
    local saved rc
    saved="$(trap -p INT TERM EXIT)"
    ORPHAN_FROZEN=()
    trap 'orphan_resume_frozen; exit 130' INT
    trap 'orphan_resume_frozen; exit 143' TERM
    trap 'orphan_resume_frozen' EXIT
    stop_orphan_mounts_frozen
    rc=$?
    trap - INT TERM EXIT
    eval "$saved"
    ORPHAN_FROZEN=()
    return $rc
}

# Resumes what stop_orphan_mounts stopped: killed ones are gone already, the rest must not stay stopped.
orphan_resume_frozen() {
    [[ ${#ORPHAN_FROZEN[@]} -gt 0 ]] && kill -CONT "${ORPHAN_FROZEN[@]}" 2>/dev/null
    return 0
}

stop_orphan_mounts_frozen() {
    local -a servers=() doomed=() waiting=()
    local pid rounds=0 found waits=0
    # Stop every candidate, wait until each one really is stopped, then look again: one that was inside fork(2) when
    # stopped has its child by then, and the next scan finds it. Done when a scan made with every candidate stopped
    # finds none new. Bounded: 50 rounds, and 3s of waiting in all.
    while :; do
        found=0
        for pid in $(loop_dev_mount_procs); do
            [[ " ${ORPHAN_FROZEN[*]} " == *" $pid "* ]] && continue
            kill -STOP "$pid" 2>/dev/null || continue
            ORPHAN_FROZEN+=("$pid")
            found=1
        done
        ((found)) || break
        if ((++rounds > 50)); then
            kill -CONT "${ORPHAN_FROZEN[@]}" 2>/dev/null || true
            error_echo "mounts of $LOOP_DEV left by a killed script keep appearing: left as they are"
            return $ErrorCode_MountFailure
        fi
        anchor_echo_run ps -o pid,ppid,stat,args -p "$(IFS=,; echo "${ORPHAN_FROZEN[*]}")" || true
        while :; do
            waiting=()
            for pid in "${ORPHAN_FROZEN[@]}"; do
                [[ -d "/proc/$pid" ]] || continue
                case "$(proc_state "$pid")" in
                    T | t | Z | "") ;;
                    *) waiting+=("$pid") ;;
                esac
            done
            [[ ${#waiting[@]} -eq 0 ]] && break
            if ((waits >= 30)); then
                kill -CONT "${ORPHAN_FROZEN[@]}" 2>/dev/null || true
                error_echo "a mount of $LOOP_DEV left by a killed script does not stop (in the kernel?): left as it is"
                anchor_echo_run ps -o pid,stat,wchan,args -p "$(IFS=,; echo "${waiting[*]}")" || true
                return $ErrorCode_MountFailure
            fi
            sleep 0.1
            ((waits++)) || true
        done
    done
    [[ ${#ORPHAN_FROZEN[@]} -gt 0 ]] || return $ErrorCode_Success
    for pid in "${ORPHAN_FROZEN[@]}"; do
        [[ -d "/proc/$pid" ]] || continue
        if ! proc_is_loop_dev_mount "$pid"; then
            kill -CONT "$pid" 2>/dev/null || true # the pid was reused: not ours
        elif [[ "$(proc_comm "$pid")" != mount ]] &&
            findmnt -rn --source "$(proc_loop_dev_partition "$pid")" >/dev/null 2>&1; then
            servers+=("$pid")
        else
            doomed+=("$pid")
        fi
    done
    [[ ${#servers[@]} -gt 0 ]] && { kill -CONT "${servers[@]}" 2>/dev/null || true; }
    [[ ${#doomed[@]} -gt 0 ]] || return $ErrorCode_Success
    kill -KILL "${doomed[@]}" 2>/dev/null || true # ends a stopped process too
    waits=0
    while :; do
        waiting=()
        for pid in "${doomed[@]}"; do
            [[ -d "/proc/$pid" && "$(proc_state "$pid")" != Z ]] && waiting+=("$pid")
        done
        [[ ${#waiting[@]} -eq 0 ]] && break
        if ((waits >= 30)); then
            error_echo "a mount of $LOOP_DEV left by a killed script does not stop"
            anchor_echo_run ps -o pid,stat,wchan,args -p "$(IFS=,; echo "${waiting[*]}")" || true
            return $ErrorCode_MountFailure
        fi
        sleep 0.1
        ((waits++)) || true
    done
    info_echo "stopped a mount of $LOOP_DEV left by a killed script"
    return $ErrorCode_Success
}

loop_dev_detach() {
    # Unmount all partitions of the loop device safely
    umount_loop_dev_helper || {
        error_echo "Failed to unmount partitions of $LOOP_DEV"
        anchor_echo_run lsblk
        return $ErrorCode_MountFailure
    }
    partprobe "$LOOP_DEV" 2>/dev/null || true
    # Bounded: a bare settle drains the whole udev queue, so OTG gadget / cable events stall it up to 120s.
    udevadm settle --timeout=1 || true
    # Check if device is actually attached
    if losetup "$LOOP_DEV" &>/dev/null; then
        if ! losetup -d "$LOOP_DEV"; then
            error_echo "Cannot detach $LOOP_DEV"
            anchor_echo_run lsblk
            anchor_echo_run lsof | grep "$LOOP_DEV" || true
            return $ErrorCode_MountFailure
        fi
        # FD-8274: on a loop device something still holds (a mount on its way, udev probing), losetup -d only marks it
        # to detach on last close and returns 0. Wait up to 3s for the real detach (ntfs-3g and udev let go of a
        # partition shortly after its umount); one that does not come is a failure.
        local backing_file="/sys/block/$LOOP_NAME/loop/backing_file" waits=0
        while [[ -e "$backing_file" && $waits -lt 30 ]]; do
            sleep 0.1
            ((waits++)) || true
        done
        if [[ -e "$backing_file" ]]; then
            error_echo "$LOOP_DEV is still in use: its detach is only deferred"
            anchor_echo_run lsof | grep "$LOOP_DEV" || true
            return $ErrorCode_MountFailure
        fi
    else
        info_echo "$LOOP_DEV already detached"
    fi

    return $ErrorCode_Success
}

loop_dev_attach() {
    local IMG_PATH="$1"
    local mode="$2"
    local flag=""

    [[ -z "$IMG_PATH" || ! -f "$IMG_PATH" ]] && return $ErrorCode_MountFailure
    [[ -z "$LOOP_DEV" ]] && { error_echo "LOOP_DEV not set"; return $ErrorCode_MountFailure; }

    [[ "$mode" == "ro" ]] && flag="-rP" || flag="-P"

    if ! losetup "$flag" "$LOOP_DEV" "$IMG_PATH"; then
        error_echo "Cannot attach $LOOP_DEV to $IMG_PATH"
        anchor_echo_run lsblk
        return $ErrorCode_MountFailure
    fi
    # Wait only for this device's partitions, not the whole udev queue (a bare settle stalls up to 120s
    # behind OTG gadget / cable events). losetup -P adds every partition in one rescan, so p1 means all.
    udevadm settle --timeout=1 --exit-if-exists="${LOOP_DEV}p1" || true

    return $ErrorCode_Success
}

# Retry wrapper
retry_command() {
    local retries=$1
    shift
    local count=0

    while (( count < retries )); do
        if "$@"; then
            return $ErrorCode_Success
        fi
        ((count++))
        error_echo "Retry $count/$retries failed for: $*"
        sleep 1
    done

    return $ErrorCode_MountFailure
}

# Rewritten helpers using retry wrapper
loop_dev_attach_rw() {
    local img="$1"
    retry_command 3 loop_dev_attach "$img" rw
}

loop_dev_attach_ro() {
    local img="$1"
    retry_command 3 loop_dev_attach "$img" ro
}

kill_all_child_processes() {
    kill -- -$$ 2>/dev/null || true
}
release_lock_on_FD201() {
    if [[ -e /proc/$$/fd/201 ]]; then
        flock -u 201 2>/dev/null || true
        exec 201>&-
    fi
}
# FD-8090: stage on the SD-card scratch when it has room the sparse MDD image will never claim
# (keeps multi-GB members off the OS disk); else on /var/tmp, which is never RAM-backed.
spp_staging_root() {
    local free_blocks block_size img_size=0 img_blocks=0 img_unit=0 budget_mb=0
    if mountpoint -q "$SD_MOUNTPOINT" 2>/dev/null; then
        read -r free_blocks block_size < <(stat -f -c '%f %S' "$SD_MOUNTPOINT")
        [[ -f "$OTG_IMG_PATH" ]] && read -r img_size img_blocks img_unit < <(stat -c '%s %b %B' "$OTG_IMG_PATH")
        budget_mb=$(( (free_blocks * block_size - (img_size - img_blocks * img_unit)) / 1024 / 1024 ))
    fi
    if (( budget_mb >= SPP_MIN_SCRATCH_MB )); then
        echo "$SPP_SCRATCH_DIR"
    else
        echo "$SPP_FALLBACK_DIR"
    fi
}
# FD-8090: undo what an SPP run left (mounts, loop, staging, .part, stick mount) when no unit runs.
# Every step is best effort, so one failure never skips the rest.
spp_cleanup() {
    local root part
    for root in "$SPP_SCRATCH_DIR" "$SPP_FALLBACK_DIR"; do
        [[ -d "$root" ]] || continue
        for part in os data; do
            if mountpoint -q "$root/mnt/$part" 2>/dev/null; then
                umount -l "$root/mnt/$part" 2>/dev/null || true
            fi
        done
        rm -rf --one-file-system "$root" 2>/dev/null || true
    done
    if [[ "$(losetup -nO BACK-FILE "$SPP_LOOP_DEV" 2>/dev/null || true)" == "$OTG_IMG_PATH" ]]; then
        losetup -d "$SPP_LOOP_DEV" 2>/dev/null || true
    fi
    # findmnt, not mountpoint: a dead FUSE mount fails stat but still has to go.
    if findmnt -n "$SPP_DRIVE" >/dev/null 2>&1; then
        rm -f "$SPP_DRIVE"/smclog/*.part 2>/dev/null || true
        umount -l "$SPP_DRIVE" 2>/dev/null || true
    fi
    return 0
}
# FD-8090: mount the stick in its own scope, so stopping the SPP unit can't kill a FUSE driver
# (ntfs-3g) mid-write; the mount outlives the stop and cleanup can still delete the .part.
spp_mount_stick() {
    local self
    self="$(readlink -f "${BASH_SOURCE[0]}")"
    # 201/209 closed: ntfs-3g must not keep genspp's locks once genspp is gone.
    systemd-run --scope --quiet --collect -- /bin/bash -c \
        'source "$1" && mount_helper_rw "$2" "$3"' _ "$self" "$1" "$SPP_DRIVE" 201>&- 209>&-
}
# FD-7009: control the tps6598x fixed-device-role pin (SMC1 kernel >= 6.6.143-fd7009.3).
# 1 = pin: port locked to USB device (gadget) mode, immune to the PD controller's
#     spurious ~16s re-enumeration that made the host remount the MDD drive.
# 0 = unpin: normal dual role, so a USB stick inserted into the SMC can enumerate
#     in host mode (the single USB-C port can't do both at once).
# Returns 0 if a knob was written, 1 otherwise (SMC2 / pre-fix kernels have none).
smc_set_usb_device_role_pin() {
    local val="$1" pin_ctrl found=1 prev
    for pin_ctrl in /sys/bus/i2c/drivers/tps6598x/*/pin_device_role; do
        [[ -e "$pin_ctrl" ]] || continue
        prev="$(cat "$pin_ctrl" 2>/dev/null)"
        if echo "$val" > "$pin_ctrl" 2>/dev/null; then
            found=0
            error_echo "device-role pin $prev -> $val by ${0##*/}"
        else
            error_echo "failed to write $val to $pin_ctrl (was $prev) by ${0##*/}"
        fi
    done
    # SMC1 without the knob = FD-7009 kernel not running (install raced/rebooted
    # away, or reboot still pending). A silent no-op here looks exactly like a
    # broken fix in the field, so say it loudly.
    if [[ $found -ne 0 ]] && is_librem5; then
        error_echo "pin_device_role knob not found - running kernel ($(uname -r)) lacks the FD-7009 patch; pin request ($val) was a no-op"
    fi
    return $found
}
release_lock_on_FD202() {
    if [[ -e /proc/$$/fd/202 ]]; then
        flock -u 202 2>/dev/null || true
        exec 202>&-
    fi
}

copy_mdd2smc() {
    local dst="${@: -1}"
    local dst_dir
    dst_dir="$(dirname "$dst")"
    mkdir -p "$dst_dir" || return $?
    local DIR_OWNER
    DIR_OWNER=$(stat -c "%u" "$dst_dir")
    local DIR_GROUP
    DIR_GROUP=$(stat -c "%g" "$dst_dir")
    if [[ "$DIR_OWNER" != "$REAL_UID" || "$DIR_GROUP" != "$REAL_GID" ]]; then
        chown "$REAL_UID:$REAL_GID" "$dst_dir" || return $?
    fi
    # Write to a temp file in the same directory, then rename atomically.
    # This ensures inotify watchers receive a single IN_MOVED_TO event only
    # after the file is fully written, not partial events during the write.
    local tmp
    tmp=$(mktemp "$dst_dir/.copy_mdd2smc.XXXXXX") || return $?
    if ! cp "${@:1:$#-1}" "$tmp"; then
        rm -f "$tmp"
        return 1
    fi
    chown "$REAL_UID:$REAL_GID" "$tmp" || true
    mv -f "$tmp" "$dst" || { rm -f "$tmp"; return 1; }
}

# SMC's own diagnostics (log, recent /var/log, /sys/class, coredumps) staged into $1.
# Shared by genspp.sh and the DTK support-package handoff (FD-6787.1).
stage_smc_diagnostics() {
    local stage="$1"
    local lastdays="$2"
    mkdir -p "$stage/sys"

    # FD-7712: explicit `|| return` on every copy so a failure (typically ENOSPC on
    # the staging fs) surfaces to callers that invoke us with errexit suppressed
    # (`stage_smc_diagnostics … || rc=$?`) instead of silently continuing.
    if ls "$LOG_FILE"* >/dev/null 2>&1; then
        cp "$LOG_FILE"* "$stage/" || return $?
    fi

    local MTIME_ARG=()
    [[ -n "$lastdays" ]] && MTIME_ARG=(-mtime -"$lastdays")
    find /var/log -type f "${MTIME_ARG[@]}" -exec cp --parents --target-directory="$stage" {} + || return $?

    cp -a /sys/class "$stage/sys/" 2>/dev/null || true

    local dest
    dest="$stage/$(basename "$COREDUMP_DIR")"
    [[ -d "$dest" ]] || mkdir -p "$dest"
    find "$COREDUMP_DIR" -type f -name 'coredump.*' -mtime -"$lastdays" -exec cp -t "$dest" {} + || return $?

    # A core carries addresses, not symbols, so it is unreadable without the exact binary (FD-7854).
    if find "$COREDUMP_DIR" -type f -name 'coredump.*' -mtime -"$lastdays" | grep -q .; then
        cp /usr/lib/smc-linux/be/smc-be "$dest" || return $?
    fi
    return 0
}

cwd="$(dirname "$0")"
[[ -z "${REAL_USER:-}" ]] && REAL_USER="${REAL_USER:-${SUDO_USER:-$(id -un)}}"
# FD-7425: a root context with no SUDO_USER (OPD exp-xstartup auto-installing
# /data/updates/*.deb at session start) must not template units/paths — or chpasswd —
# onto root. Fall back to the first regular user (uid 1000: purism/radxa/opd).
if [[ "$REAL_USER" == "root" ]]; then
    _uid1000_user=$(awk -F: '$3==1000{print $1; exit}' /etc/passwd)
    [[ -n "$_uid1000_user" ]] && REAL_USER="$_uid1000_user"
fi
REAL_UID=$(id -u "$REAL_USER")
REAL_GID=$(id -g "$REAL_USER")
export SMC_DIR="/home/$REAL_USER/smc"
export MDDVERSIONFILE="$SMC_DIR/.mddversion"
export IMEI_BACKUP_FILE="$SMC_DIR/.imei"
export OTG_STOP=/usr/lib/smc-linux/scripts/otg-stop.sh
export OTG_START=/usr/lib/smc-linux/scripts/otg-start.sh
export OTG_CONFIG=/usr/lib/smc-linux/scripts/otg-config.sh
export OTG_GADGET_MDD=ops-mdd
export OTG_GADGET_MDD_NCM=ops-mdd-ncm

# OTG gadget NCM settings (for ops-mdd-ncm)
export OTG_NCM_SMC_ADDR=169.254.100.1
# The booted MDD's end of the /30 (mirrored by MddListener::MDD_ADDRESS).
export OTG_NCM_MDD_ADDR=169.254.100.2
# SMC-side usb-net iface the kernel exposes while ops-mdd-ncm is bound (mirrored by
# OtgUtils::NCM_IFACE, which probes its carrier for image-OS liveness).
export OTG_NCM_IFACE=usb0
export OTG_NCM_CIDR=30
export OTG_NCM_HOST_MAC=02:00:00:00:00:02
export OTG_NCM_DEV_MAC=02:00:00:00:00:01

export OTG_GADGET_SS_DIRTY=ops-ss-dirty
export OTG_GADGET_SS_CLEAN=ops-ss-clean
export OTG_GADGET_BUSY=ops-busy
export OTG_GADGET_SS_CONFIG=ops-ss-config
export SS_DIRTY_DEV=/dev/loop1000
export SS_CLEAN_DEV=/dev/loop1000p2
export SS_CONFIG_DEV=/dev/loop3000
# Userland symlink to the selected gadget configfs dir (not inside configfs itself).
export OPS_UMS="/run/ops-ums"

export SD_MOUNTPOINT=/image_drive
# FD-8274 (HW-1): create a mount point directory at load time, without touching one that is mounted already. A stat of a
# FUSE mount's root (ntfs-3g on /mdd_data, an NTFS stick on /spp_drive) waits on its server; one that is stopped (a
# stop_orphan_mounts killed while it held it frozen) would hang every script that sources this file, the cleanup that
# resumes it included. The mount table is read from SMC_MOUNTINFO, without a stat.
SMC_MOUNTINFO="${SMC_MOUNTINFO:-/proc/self/mountinfo}"
is_mount_point_listed() {
    awk -v d="$1" '$5 == d { found = 1 } END { exit !found }' "$SMC_MOUNTINFO" 2>/dev/null
}
ensure_dir_unless_mounted() {
    is_mount_point_listed "$1" && return 0
    [[ -d "$1" ]] || mkdir -p "$1"
}
ensure_dir_unless_mounted "$SD_MOUNTPOINT"
SD_MOUNTPOINT_NAME_ONLY="${SD_MOUNTPOINT#"/"}"
SD_MOUNTPOINT_NAME_ONLY="${SD_MOUNTPOINT_NAME_ONLY%%/*}"
export SMC_SERVICE=smc-linux.service
export SMC_SERVICE_PATH=/etc/systemd/system/$SMC_SERVICE
export SMC_POLL_SDCARD_SERVICE=poll_until_sd_card_remove.service
export SMC_POLL_SDCARD_SERVICE_PATH=/etc/systemd/system/$SMC_POLL_SDCARD_SERVICE
export OTG_IMG_PATH="${SD_MOUNTPOINT}/smc/smc_image.img"
[[ ! -d $SMC_DIR ]] && mkdir -p $SMC_DIR
LOG_PATH="$SMC_DIR/log"
export LOG_FILE="$LOG_PATH/smc.log"
[[ ! -d $LOG_PATH ]] && mkdir -p $LOG_PATH
export COREDUMP_DIR="$SD_MOUNTPOINT/coredump"
[[ ! -d $COREDUMP_DIR ]] && mkdir -p $COREDUMP_DIR
touch "$LOG_FILE"
chmod 644 "$LOG_FILE"
# Validate log file is writable
if ! touch "$LOG_FILE" 2>/dev/null; then
    echo "Cannot write to log file $LOG_FILE" >&2
    LOG_FILE="/dev/null"
fi

export SPP_DRIVE="/spp_drive"
ensure_dir_unless_mounted "$SPP_DRIVE"
# FD-8090: SPP runs as this transient systemd unit; its work dirs sit at fixed paths so
# cancel, unit stop and boot can always find and wipe them.
export SPP_UNIT="smc-spp"
export SPP_SCRATCH_DIR="$SD_MOUNTPOINT/spp_staging" # SD-card scratch reserve (smc_setup_disk.sh)
export SPP_FALLBACK_DIR="/var/tmp/smc-spp"
export SPP_MIN_SCRATCH_MB=2048
export SPP_LOOP_DEV=/dev/loop241 # SPP's own view of the MDD image; LOOP_DEV (loop240) is OTG's
export OFFLINE_UPGRADE_MARKER=/run/offline_upgrade

# FD-7751: $SMC_DIR/seek is gone. The flash streams mdd-dd.tgz straight onto the image
# (dd_seek_img.sh) instead of unpacking 3.9 GiB of chunks onto the root fs first.

export LOCKFILE201="$SMC_DIR/.smc.lock201"
export LOCKFILE202="$SMC_DIR/.smc.lock202"
# FD-7009: held (flock, fd 209) by USB host-mode flows (genspp.sh) for their
# whole lifetime. otg-start.sh checks it and skips pinning the device role
# while held, so a background OTG start can't yank the port away from an
# in-progress USB stick operation. flock releases on process death, so a
# killed flow can never leave the interlock stuck.
export LOCKFILE209_USB_HOST="$SMC_DIR/.smc.lock209-usb-host"
# FD-7009: UI-driven device-role pin. FD-7441: "1" (pin to gadget/device mode)
# is the baseline on every surface — Settings included, since MDD may be booted
# from the OTG-exposed image and unpinning drops the port under it. The backend
# writes "0" (leave dual-role, so a USB stick can enumerate in host mode) only
# while a user-confirmed host-mode flow (SPP generation) is active.
# otg-start.sh reads this to decide whether to (re-)pin, so an OTG (re)start
# during such a flow can't steal the port back to device mode. Lives on tmpfs;
# absent == default pinned.
export OTG_PIN_DESIRED_FILE="/run/smc-otg-pin-desired"

export SDCARD_REMOVED="/var/run/sd_card_removed"
# Persistent udev ID_PATH of the SD-card USB reader disk. Single source of truth
# for get_sd_card_dev_node_and_size.sh and the backend's SdCardMonitor (FD-7465).
export SD_CARD_ID_PATH="platform-xhci-hcd.4.auto-usb-0:1.1:1.0-scsi-0:0:0:0"
# Runtime UI debug switch: inherit from the caller's environment (e.g. systemd environment=); if unset or empty, default to false.
export SMC_UI_DEBUG="${SMC_UI_DEBUG:-false}"

export UDC_BACKUP_FILE="/run/smc.env"

#Errorcode definitions

ErrorCode_MDD_UPDATE_IGNORE=0
ErrorCode_MDD_UPDATE_NO_DOWNLOAD=1
ErrorCode_MDD_UPDATE_DOWNLOAD=2

ErrorCode_TRUE=0
ErrorCode_FALSE=1

ErrorCode_PC_ON=1
ErrorCode_PC_OFF=0

ErrorCode_GREEN=0
ErrorCode_RED=1

ErrorCode_Success=0
ErrorCode_FileNotFound=1
ErrorCode_InvalidFormat=2
ErrorCode_ParseError=3
ErrorCode_DownloadError=4
ErrorCode_NotEnoughSpace=5
ErrorCode_PermissionDenied=6
ErrorCode_VerNotAvailable=7
ErrorCode_Downgrade=8
ErrorCode_Internet=9
ErrorCode_MountFailure=10
ErrorCode_NoRemovable=11
ErrorCode_Format=12
ErrorCode_DcryptFail=13
ErrorCode_NetworkManager=14
ErrorCode_SystemBusy=15
ErrorCode_Cancel=16
ErrorCode_MddOutDated=17
ErrorCode_RestartOtg=18

ErrorCode_Others=99

# for mount mdd image
export LOOP_NAME="loop240"
export LOOP_DEV=/dev/$LOOP_NAME
export DATA_PARTITION="/mdd_data"
export UEFI_PARTITION="/mdd_uefi"
export OS_PARTITION="/mdd_os" # p3 (ext4)

# OMDD .opswat_status on NTFS partition 1 (root of /data when mounted).
export MDD_NTFS_PART_NUM=1
export OPSWAT_STATUS_FILE=".opswat_status"
export OPSWAT_STATUS_SIZE=4096
# deployment_mode at offset 0x0004 (DeploymentMode::Boot == 1 triggers NCM switch).
export OPSWAT_STATUS_DEPLOYMENT_BOOT=1

# Byte offset of partition MDD_NTFS_PART_NUM inside OTG_IMG_PATH (stdout).
mdd_ntfs_part_offset() {
    local img="${1:-$OTG_IMG_PATH}"
    mmls "$img" 2>/dev/null | awk -v want="$MDD_NTFS_PART_NUM" '
        /^[0-9]+:/ {
            slot = $1
            sub(/:$/, "", slot)
            if (slot + 0 >= 2) {
                p = slot + 0 - 1
                if (p == want) {
                    print $3 + 0
                    exit
                }
            }
        }'
}

opswat_status_verify() {
    local path="$1"
    [[ -f "$path" ]] || return 1
    [[ "$(stat -c%s "$path")" -eq "$OPSWAT_STATUS_SIZE" ]] || return 1
    local magic
    magic=$(dd if="$path" bs=1 skip=8 count=4 status=none 2>/dev/null)
    [[ "$magic" == "OMDD" ]] || return 1
    return 0
}

# Print deployment_mode (uint32) from a local .opswat_status path.
opswat_status_read_deployment_mode() {
    local path="$1"
    opswat_status_verify "$path" || return 1
    dd if="$path" bs=1 skip=4 count=4 status=none 2>/dev/null | od -An -tu4 | tr -d ' \n'
}

# Update deployment_mode in-place (never create/delete); recomputes sha256. Args: path mode.
opswat_status_write_deployment_mode() {
    local path="$1"
    local mode="$2"
    opswat_status_verify "$path" || return 1
    python3 - "$path" "$mode" <<'PY'
import hashlib, struct, sys

path = sys.argv[1]
mode = int(sys.argv[2])
with open(path, "r+b") as f:
    data = bytearray(f.read())
if len(data) != 4096 or data[8:12] != b"OMDD":
    sys.exit(1)
struct.pack_into("<I", data, 4, mode)
seq = struct.unpack_from("<Q", data, 16)[0] + 1
struct.pack_into("<Q", data, 16, seq)
data[24:56] = b"\0" * 32
digest = hashlib.sha256(data).digest()
struct.pack_into("32s", data, 24, digest)
f.seek(0)
f.write(data)
f.flush()
PY
}

export DB_FILENAME="scans.json"
MDD_NTFS_SCAN_DB_PATH="$DATA_PARTITION/$DB_FILENAME"
export MDD_UEFI_SCAN_DB_PATH="$UEFI_PARTITION/$DB_FILENAME"
export SMC_SCAN_DB_PATH="$SMC_DIR/$DB_FILENAME"
ensure_dir_unless_mounted "$DATA_PARTITION"
ensure_dir_unless_mounted "$UEFI_PARTITION"
ensure_dir_unless_mounted "$OS_PARTITION"

# The smallest storage disk SMC accepts, in GiB (both setup scripts multiply by 1024^3). a80r lowers
# it below (FD-8480).
export CUSTOM_SDSIZE=900
safe_source_profile
# FD-8423: the update channel is SMC's, held in its memory. It passes SMC_UPDATE_CHANNEL to the scripts it
# runs; anything else (a script run by hand, a value that is not a channel) is main. Expanded with a default
# for nounset callers (setup-offline-upgrade.sh, FD-7425).
case "${SMC_UPDATE_CHANNEL:-}" in
    beta | daily) export MODE="$SMC_UPDATE_CHANNEL" ;;
    *) export MODE="main" ;;
esac
# FD-7637: both products keep their downloads here, and UpdateManager::downloadDir reads
# SMC_UPDATES_DIR — let the two drift and the Downloaded state never appears.
export SMC_UPDATES_DIR="$SMC_DIR/updates"
[[ -d $SMC_UPDATES_DIR ]] || mkdir -p "$SMC_UPDATES_DIR"
export MDD_PKG="$SMC_UPDATES_DIR/mdd-dd.tgz"
export MDD_YML_FILE="$SMC_UPDATES_DIR/mdd-dd.yml"

if [[ $MODE == "beta" || $MODE == "main" ]]; then
    export MDD_YML_LNK="https://installer-cdn.opswat.com/MD_Drive/3.0/update_infra/$MODE/mdd-dd.yml"
    export MDD_TGZ_LNK="https://installer-cdn.opswat.com/MD_Drive/3.0/update_infra/$MODE/mdd-dd.tgz"
else
    export MDD_YML_LNK="https://installer-cdn.opswat.com/MD_Drive/3.0/update_infra/linux/$MODE/smc/mdd-dd.yml"
    export MDD_TGZ_LNK="https://installer-cdn.opswat.com/MD_Drive/3.0/update_infra/linux/$MODE/smc/mdd-dd.tgz"
fi

# FD-7246: the OS-upgrade bundle is never downloaded. It ships inside smc-linux.deb
# (build.sh --os-upgrade, /opt/smc-linux/smc-os-upgrade/repo); see os_upgrade.sh.

export DEB_YML_FILE="$SMC_UPDATES_DIR/smc-linux.yml"
export NEW_DEB="$SMC_UPDATES_DIR/smc-linux.deb"
export DEB_YML_LINK="https://installer-cdn.opswat.com/MD_Drive/3.0/update_infra/linux/$MODE/smc/smc-linux.yml"
export MDD_DEB_LNK="https://installer-cdn.opswat.com/MD_Drive/3.0/update_infra/linux/$MODE/smc/smc-linux.deb"
export META_DESC_LINK="https://update.dl.opswat.com/metadescriptor"

export SMC_MDD_DATA_PARTITION="$SMC_DIR/mdd_data_partition"
[[ -d $SMC_MDD_DATA_PARTITION ]] || mkdir -p "$SMC_MDD_DATA_PARTITION"

export SMC_MDD_ENGINES_DIR="$SMC_DIR/engines/"

# vpack build tree for CM enrollment: copied from the ext4 partition when present,
# otherwise extracted from the ometadefender-drive .deb. CMEnrollService reads this
# path (env override) and uploads it to Central Management.
export SMC_MDD_VPACK_DIR="$SMC_MDD_DATA_PARTITION/vpack"

export IPC_DIR="$SMC_DIR/ipc"
if [[ ! -d "$IPC_DIR" ]]; then
    mkdir -p "$IPC_DIR"
    chown "$REAL_UID:$REAL_GID" "$IPC_DIR"
    chmod 700 "$IPC_DIR"
else
    # Fix wrong owner if needed
    CURRENT_OWNER=$(stat -c "%u" "$IPC_DIR")
    CURRENT_GROUP=$(stat -c "%g" "$IPC_DIR")
    if [[ "$CURRENT_OWNER" != "$REAL_UID" || "$CURRENT_GROUP" != "$REAL_GID" ]]; then
        chown "$REAL_UID:$REAL_GID" "$IPC_DIR"
    fi
    # Fix incorrect permissions
    PERM=$(stat -c "%a" "$IPC_DIR")
    if [[ "$PERM" != "700" ]]; then
        chmod 700 "$IPC_DIR"
    fi
fi
# The marker-file IPC protocol for the old shell sync mechanism
# (CHECK_NEW_ENGINES_*, SYNC_ENROLL_INFO_*, COPY_REPORTS_*, REPORTS_SYNCED_TO_SMC,
# SYNC_ENGINES_*, MDD_SHUTDOWN_REQ, INSTALL_LICENSE_*, SYNC_OTPDB_TO_MDD_*,
# MDD_LICENSE_ABSENT_SINCE) was removed. MddWriter/MddReader inside smc-be replace it.
export META_DESC_FILE="$SMC_MDD_ENGINES_DIR/metadescriptor"

export SMC_ALIVE="$IPC_DIR/smc_alive"

export SMC_MDD_LICENSE_DIR="$SMC_DIR/license"
[[ -d $SMC_MDD_LICENSE_DIR ]] || mkdir -p "$SMC_MDD_LICENSE_DIR"
export MDD_LICENSE_FILE="$DATA_PARTITION/license/license.yml"
export SMC_LICENSE_FILE_TMP="$SMC_MDD_LICENSE_DIR/license_tmp.yml"
export SMC_MDD_LICENSE_FILE="$SMC_MDD_LICENSE_DIR/license.yml"

export MDD_MIN_VER="4.4.3.9779"
# Empty = "not captured yet"; real values live in $UDC_BACKUP_FILE, written by
# smc_backup_udc.sh (FD-7058: self-named placeholders broke the FD-6998 UDC force-reset).
export UDC_DEV_NAME=""
export UDC_DRIVER_NAME=""
export UDC_RESET=""

export DRIVE_OTP_DB_NAME="drive.db3"
export SMC_MDD_DRIVE_OTP_DB="$SMC_MDD_DATA_PARTITION/$DRIVE_OTP_DB_NAME"
export MDD_DRIVE_OTP_DB="$DATA_PARTITION/settings/$DRIVE_OTP_DB_NAME"

# Central Management enrollment from Smart Touch: push settings.json +
# configuration.json (carrying central_mgmt url/registration_code) into the MDD image.
export MDD_SETTINGS_FILE="$DATA_PARTITION/settings/settings.json"
export SMC_MDD_SETTINGS_FILE="$SMC_MDD_DATA_PARTITION/settings/settings.json"
export MDD_CONFIGURATION_FILE="$DATA_PARTITION/configuration/configuration.json"
export SMC_MDD_CONFIGURATION_FILE="$SMC_MDD_DATA_PARTITION/configuration/configuration.json"

# DTK support-package handoff (FD-6787.1): DTK has no live channel to SMC, so
# rather than DTK requesting a package on demand, SMC pushes one automatically
# on two triggers — a user generating an SPP via the existing USB-export flow
# (genspp.sh), and the PC disconnecting (gen_smc_spp_for_dtk.sh, called from
# MddReader's peripheral-session teardown). Single fixed filename, overwritten
# each time, so DTK always finds the latest diagnostics at a stable path.
# Placed directly at the Data partition root (no subfolder) so DTK's own
# NTFS include-list/cleanup-allowlist entries stay a single flat name,
# same as deployment_id.txt. Both shell scripts only stage the tar at
# $SMC_MDD_DTK_SPP_FILE; the push onto the image (at $MDD_DTK_SPP_FILE) is
# done by smc-be via MddSync::MddWriter::writeFile — no marker-file IPC
# here (see FD-7292 above).
export DTK_SPP_FILENAME="smc_diagnostics.tar.gz"
export MDD_DTK_SPP_FILE="$DATA_PARTITION/$DTK_SPP_FILENAME"
export SMC_MDD_DTK_SPP_FILE="$SMC_MDD_DATA_PARTITION/$DTK_SPP_FILENAME"

# Platform detection — must come before logging redirect
_common_dir="$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")"
if [[ -f "$_common_dir/get_platform.sh" ]]; then
    source "$_common_dir/get_platform.sh"
else
    export SMC_PLATFORM="${SMC_PLATFORM:-unknown}"
fi
unset _common_dir

# Fail-safe: an unrecognized platform must never silently skip kiosk hardening.
# Default to librem5 (the legacy platform) and log loudly so the misdetect is visible.
if [[ "$SMC_PLATFORM" != "librem5" && "$SMC_PLATFORM" != "rock5b" && "$SMC_PLATFORM" != "a80r" ]]; then
    echo "$(date '+%F %T') [common.sh] WARNING: unrecognized platform, defaulting SMC_PLATFORM=librem5" >> "$LOG_FILE" 2>/dev/null || true
    export SMC_PLATFORM="librem5"
fi

# Platform predicates — use these instead of repeating "$SMC_PLATFORM" comparisons.
is_librem5() { [[ "$SMC_PLATFORM" == "librem5" ]]; }
is_rock5b()  { [[ "$SMC_PLATFORM" == "rock5b" ]]; }
# A80R: RK3588 tablet. SoC-level behaviour (USB gadget vendor id, SuperSpeed) follows
# rock5b, and so does storage (an NVMe, no removable card). The session follows neither:
# a80r boots the OPD image, so it is Xorg + LXDE, not librem5's Phosh/Wayland and not
# rock5b's KDE. Little keys the session off this predicate - smc-linux keys it off
# /os/prod-scripts. smc-be has one a80r arm (FD-8129): the screen auto-off timeout,
# which with no desktop environment present has to be driven straight at X.
is_a80r()    { [[ "$SMC_PLATFORM" == "a80r" ]]; }

# FD-8480: a80r's smc-linux is published in an a80r folder of each channel's feed
# (linux/<channel>/smc/a80r/), and a80r ships with a 512 GB NVMe. Every other platform keeps the
# channel's feed and the floor set above. Here, not there: SMC_PLATFORM is only known from the
# detection just above.
if is_a80r; then
    export DEB_YML_LINK="https://installer-cdn.opswat.com/MD_Drive/3.0/update_infra/linux/$MODE/smc/a80r/smc-linux.yml"
    export MDD_DEB_LNK="https://installer-cdn.opswat.com/MD_Drive/3.0/update_infra/linux/$MODE/smc/a80r/smc-linux.deb"

    # The smallest storage disk SMC accepts, in GiB (both setup scripts multiply by 1024^3). FD-8480: a
    # Smart Touch 2 ships with a 512 GB NVMe, about 477 GiB, so the floor has to sit below that.
    export CUSTOM_SDSIZE=300
fi

# FD-7246: OS release codename (librem5: byzantium/crimson; rock5b: bookworm).
# Drives the per-OS bundled-package dir (packages/$SMC_PLATFORM/$OS_CODENAME)
# and the os_upgrade.sh target check against smc-os-upgrade/OS_TARGET.
export OS_CODENAME="$(. /etc/os-release 2>/dev/null; echo "${VERSION_CODENAME:-unknown}")"

# --- OTG gadget helpers (ops-mdd, ops-mdd-ncm, ops-ss-*, ops-busy; one UDC bind at a time) -
OTG_SS_GADGETS=("$OTG_GADGET_SS_DIRTY" "$OTG_GADGET_SS_CLEAN" "$OTG_GADGET_SS_CONFIG")
# ops-busy is shared by MDD and SS, so it belongs to neither group.
OTG_ALL_GADGETS=("$OTG_GADGET_MDD" "$OTG_GADGET_MDD_NCM" "${OTG_SS_GADGETS[@]}" "$OTG_GADGET_BUSY")
OTG_MDD_GADGETS=("$OTG_GADGET_MDD" "$OTG_GADGET_MDD_NCM")

otg_is_ss_gadget() {
    local gadget="$1" ss
    for ss in "${OTG_SS_GADGETS[@]}"; do
        [[ "$gadget" == "$ss" ]] && return 0
    done
    return 1
}

otg_gadget_root() {
    echo "/sys/kernel/config/usb_gadget/$1"
}

otg_set_selected_gadget() {
    local gadget="$1" root
    case "$gadget" in
        "$OTG_GADGET_MDD"|"$OTG_GADGET_MDD_NCM"|"$OTG_GADGET_BUSY") ;;
        *)
            otg_is_ss_gadget "$gadget" || return 1
            ;;
    esac
    root="$(otg_gadget_root "$gadget")"
    [[ -d "$root" ]] || return 1
    ln -sfn "$root" "$OPS_UMS"
}

otg_clear_selected_gadget() {
    sudo rm -f "$OPS_UMS"
}

otg_mdd_lun_file() {
    echo "$(otg_gadget_root "$1")/functions/mass_storage.0/lun.0/file"
}

# Backing device a security-storage gadget must expose, or empty for anything else (the MDD gadgets
# take the image path, ops-busy takes nothing).
otg_ss_backing_dev() {
    case "$1" in
        "$OTG_GADGET_SS_DIRTY")  echo "$SS_DIRTY_DEV" ;;
        "$OTG_GADGET_SS_CLEAN")  echo "$SS_CLEAN_DEV" ;;
        "$OTG_GADGET_SS_CONFIG") echo "$SS_CONFIG_DEV" ;;
        *) echo "" ;;
    esac
}

# FD-8274: held by SecurityStorage/mount.sh while it mounts, and by smc_otg_start.sh while it checks and binds a
# security-storage gadget, so no mount slips in between that check and that bind. Only that: a mount after a bind is not
# refused (the Wi-Fi CA import mounts the config device it has bound), and security_storage_init.sh / fix-partitions.sh
# do not take it. mount.sh has the same path as its default.
export SS_STORAGE_LOCK=/run/lock/smc-ss-storage.lock
SMC_SYSFS_BLOCK="${SMC_SYSFS_BLOCK:-/sys/class/block}"

is_block_dev() { [[ -b "$1" ]]; }

# Takes SS_STORAGE_LOCK on fd 207 for the rest of the calling script, waiting up to $1 seconds (default 30).
otg_lock_ss_storage() {
    exec 207>"$SS_STORAGE_LOCK" && flock -w "${1:-30}" 207
}

# "maj:min" of a block device, by its sysfs entry.
block_devnum() {
    local name
    name="$(basename "$(readlink -f "$1" 2>/dev/null || echo "$1")")"
    cat "$SMC_SYSFS_BLOCK/$name/dev" 2>/dev/null
}

# FD-8274: "maj:min" of $1 and of every block device that shares its storage: its partitions, and for a partition its
# whole disk. A whole-disk gadget (ops-ss-dirty, /dev/loop1000) exposes what SMC mounts as its partitions
# (/dev/loop1000p1). Fails when the topology cannot be read.
storage_devnums() {
    local name sys part disk
    name="$(basename "$(readlink -f "$1" 2>/dev/null || echo "$1")")"
    sys="$(readlink -f "$SMC_SYSFS_BLOCK/$name" 2>/dev/null)" || return 1
    [[ -r "$sys/dev" ]] || return 1
    cat "$sys/dev" || return 1
    if [[ -e "$sys/partition" ]]; then
        disk="$(dirname "$sys")"
        [[ -r "$disk/dev" ]] || return 1
        cat "$disk/dev" || return 1
    else
        # A partition there (its `partition` marker) whose number cannot be read is no partition left out: its mount
        # could not be matched (Copilot r4449475671). Only a subdirectory with no marker is not a partition.
        for part in "$sys"/*/; do
            [[ -e "$part/partition" ]] || continue
            [[ -r "$part/dev" ]] || return 1
            cat "$part/dev" || return 1
        done
    fi
    return 0
}

# The device paths to unmount for $1: itself and its partitions. Fails when the topology cannot be read.
storage_members() {
    local name sys part
    name="$(basename "$(readlink -f "$1" 2>/dev/null || echo "$1")")"
    sys="$(readlink -f "$SMC_SYSFS_BLOCK/$name" 2>/dev/null)" || return 1
    [[ -r "$sys/dev" ]] || return 1
    echo "$1"
    for part in "$sys"/*/; do
        [[ -e "$part/partition" ]] && echo "/dev/$(basename "$part")"
    done
    return 0
}

# FD-8274: true when $1 and $2 share storage (the same device, or a disk and one of its partitions). True as well
# when that cannot be told: a caller then keeps the device off the host.
storage_overlaps() {
    local a b
    a="$(storage_devnums "$1")" || return 0
    b="$(block_devnum "$2")" || return 0
    [[ -n "$b" ]] || return 0
    grep -qxF -- "$b" <<< "$a" && return 0
    b="$(storage_devnums "$2")" || return 0
    a="$(block_devnum "$1")" || return 0
    grep -qxF -- "$a" <<< "$b"
}

# FD-8274: true when $1, or any device that shares its storage, is mounted read-write here. No gadget may show it to
# the host then: both would write it. True as well when the topology or the mount table cannot be read (fail closed).
# A mount is matched by its device number, and by its source path (a FUSE mount such as ntfs-3g names its device
# there).
otg_dev_mounted_rw() {
    local nums mounts num src opts srcnum
    nums="$(storage_devnums "$1")" || { error_echo "cannot read the block topology of $1"; return 0; }
    mounts="$(findmnt -rn -o MAJ:MIN,SOURCE,OPTIONS 2>/dev/null)" || { error_echo "cannot read the mount table"; return 0; }
    while read -r num src opts; do
        [[ ",$opts," == *,rw,* ]] || continue
        grep -qxF -- "$num" <<< "$nums" && return 0
        if [[ "$src" == /dev/* ]]; then
            srcnum="$(block_devnum "$src")"
            [[ -n "$srcnum" ]] && grep -qxF -- "$srcnum" <<< "$nums" && return 0
        fi
    done <<< "$mounts"
    return 1
}

# FD-8274 (HW-2): true when any part of the MDD image is mounted read-write here, so no MDD gadget may show it. The
# image is only ever attached on two fixed loop devices: $LOOP_DEV (loop240: sessions, flashes) and $SPP_LOOP_DEV
# (loop241: the support package's view). Each, its partitions included, is matched by device number or mount source
# (otg_dev_mounted_rw), which fails closed when the topology or the mount table cannot be read. A loop device that is
# not there at all (never attached since boot) has nothing mounted.
otg_image_mounted_rw() {
    local dev
    for dev in "$LOOP_DEV" "$SPP_LOOP_DEV"; do
        [[ -n "$dev" ]] || continue
        is_block_dev "$dev" || [[ -e "$SMC_SYSFS_BLOCK/${dev##*/}" ]] || continue
        otg_dev_mounted_rw "$dev" && return 0
    done
    return 1
}

# FD-8274: take $1 off the host: every security-storage gadget whose LUN shares its storage (the whole disk of a
# partition included) is unbound and its LUN cleared. One whose overlap cannot be told is taken off too (fail closed).
otg_take_off_ss_storage() {
    local dev="$1" gadget lun udc current
    for gadget in "$OTG_GADGET_SS_DIRTY" "$OTG_GADGET_SS_CLEAN" "$OTG_GADGET_SS_CONFIG"; do
        lun="$(otg_mdd_lun_file "$gadget")"
        [[ -f "$lun" ]] || continue
        # A LUN that cannot be read is not taken for an empty one: it matches no topology, so it counts as overlapping
        # and comes off too. Nor does its failed read end a caller running under `set -e` before the rest come off.
        current="$(cat "$lun" 2>/dev/null)" || current="?"
        [[ -n "$current" ]] || continue
        storage_overlaps "$current" "$dev" || continue
        udc="$(otg_gadget_root "$gadget")/UDC"
        if [[ -n "$(tr -d '[:space:]' < "$udc" 2>/dev/null)" ]]; then
            echo "" > "$udc" || error_echo "cannot unbind $gadget from the host"
        fi
        echo "" > "$lun" || error_echo "cannot clear the LUN of $gadget"
    done
}

# FD-8274: unmount a security-storage device before the gadgets are set up. One that stays mounted (a crash left it
# busy) is not shown to the host (otg_take_off_ss_storage). Returns the failure.
otg_release_ss_storage() {
    umount_helper "$1" && return $ErrorCode_Success
    otg_take_off_ss_storage "$1"
    error_echo "$1 stays mounted here: not shown to the host"
    return $ErrorCode_MountFailure
}

# Point a security-storage gadget at its device right before binding. Necessary because SMC mounts
# those loop devices itself to sync files, and a mounted device cannot stay in lun.0/file — so the LUN
# set at setup time is gone by the time the gadget is bound again.
otg_prepare_ss_lun() {
    local gadget="$1" dev lun
    dev="$(otg_ss_backing_dev "$gadget")"
    [[ -n "$dev" ]] || return 0
    lun="$(otg_mdd_lun_file "$gadget")"
    [[ -f "$lun" ]] || return 1
    if ! is_block_dev "$dev"; then
        error_echo "otg_prepare_ss_lun: $dev is not a block device"
        return 1
    fi
    if otg_dev_mounted_rw "$dev"; then
        error_echo "otg_prepare_ss_lun: $dev is mounted read-write here; not shown to the host"
        return 1
    fi
    echo "$dev" > "$lun"
}

# The security-storage disk and its partitions keep separate page caches: the Drive view writes through
# the disk, SMC and the Clean view through a partition. Write each back and drop it, disk first (FD-8137).
flush_ss_storage_caches() {
    local dev is_failed=0
    if ! command -v blockdev &>/dev/null; then
        error_echo "flush_ss_storage_caches: blockdev not found"
        return 1
    fi
    for dev in "$SS_DIRTY_DEV" "${SS_DIRTY_DEV}p1" "${SS_DIRTY_DEV}p2"; do
        [[ -b "$dev" ]] || continue
        if ! blockdev --flushbufs "$dev"; then
            error_echo "flush_ss_storage_caches: cannot flush $dev"
            is_failed=1
        fi
    done
    return $is_failed
}

# Clear lun.0/file on both MDD gadgets so the kernel releases OTG_IMG_PATH.
otg_release_mdd_lun() {
    local g lun
    for g in "${OTG_MDD_GADGETS[@]}"; do
        lun="$(otg_mdd_lun_file "$g")"
        if [[ -f "$lun" && -n "$(<"$lun" 2>/dev/null || true)" ]]; then
            echo > "$lun"
        fi
    done
}

# Point exactly one MDD gadget at the image; clear the other MDD gadget LUN.
otg_prepare_mdd_lun() {
    local target="$1" image="$2" g lun
    case "$target" in
        "$OTG_GADGET_MDD"|"$OTG_GADGET_MDD_NCM") ;;
        *) return 1 ;;
    esac
    [[ -f "$image" ]] || return 1
    image="$(realpath "$image")"
    for g in "${OTG_MDD_GADGETS[@]}"; do
        lun="$(otg_mdd_lun_file "$g")"
        [[ -f "$lun" ]] || continue
        echo > "$lun"
        if [[ "$g" == "$target" ]]; then
            echo "$image" > "$lun"
        fi
    done
}

# First gadget (in OTG_ALL_GADGETS order) with a non-empty mass-storage LUN.
otg_find_gadget_with_backing() {
    local g root lun img
    for g in "${OTG_ALL_GADGETS[@]}"; do
        root="$(otg_gadget_root "$g")"
        lun="$root/functions/mass_storage.0/lun.0/file"
        if [[ -f "$lun" ]]; then
            img=$(<"$lun")
            if [[ -n "$img" ]]; then
                echo "$root"
                return 0
            fi
        fi
    done
    return 1
}

# $OPS_UMS → configfs gadget directory path.
otg_gadget_path() {
    local target
    if [[ -L "$OPS_UMS" ]]; then
        target=$(readlink -f "$OPS_UMS" 2>/dev/null || readlink "$OPS_UMS")
        [[ -n "$target" && -d "$target" ]] && { echo "$target"; return 0; }
    fi
    otg_find_gadget_with_backing
}

# $OPS_UMS → gadget folder name (ops-mdd, ops-mdd-ncm, ops-ss-dirty, …).
otg_gadget_from_link() {
    local path name
    path=$(otg_gadget_path) || return 1
    name=$(basename "$path")
    case "$name" in
        "$OTG_GADGET_MDD"|"$OTG_GADGET_MDD_NCM"|"$OTG_GADGET_BUSY")
            echo "$name"
            return 0
            ;;
        *)
            if otg_is_ss_gadget "$name"; then
                echo "$name"
                return 0
            fi
            ;;
    esac
    return 1
}

# Gadget configfs tree exists with mass_storage LUN (setup complete, may or may not be UDC-bound).
otg_gadget_configured() {
    local gadget="$1" root
    root="$(otg_gadget_root "$gadget")"
    [[ -d "$root/functions/mass_storage.0/lun.0" ]]
}

otg_all_gadgets_configured() {
    local g
    for g in "${OTG_ALL_GADGETS[@]}"; do
        otg_gadget_configured "$g" || return 1
    done
    return 0
}

# Setup logging overrides
if [[ -n "${SET_LOG_FILE:-}" ]]; then
    LOG_FILE="$SET_LOG_FILE"
fi

# When smc_setup_disk.sh exec()s into a platform script, that script re-sources
# common.sh. Without a guard, exec 3>&1 would overwrite fd 3 (which correctly
# points to the $() capture pipe) with LOG_FILE (fd 1 at that point).
# SMC_PLATFORM_FD3_SAVED is exported by smc_setup_disk.sh just before exec'ing.
if [[ -z "${SMC_PLATFORM_FD3_SAVED:-}" ]]; then
    exec 3>&1
fi
exec >> "$LOG_FILE" 2>&1
# Console output (visible to user)
