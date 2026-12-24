#!/bin/bash
set -eE
trap 'echo ERR: in $0 on line $LINENO' ERR
cwd="$(dirname "$0")"
source "$cwd/common.sh"
if [[ $EUID -ne 0 ]]; then
    error_echo "$0 must be run as root or with sudo."
    exit $ErrorCode_PermissionDenied
fi

# Single OTG start entry point: bind <gadget> to the (single) UDC.  Usage: otg-start.sh <gadget>
# Used by smc_otg_start.sh (MDD / SS) and otg-watchdog.sh rebind paths.
CONFIG_USB_GADGET=/sys/kernel/config/usb_gadget
GADGET_NAME="$1"
GADGET="$CONFIG_USB_GADGET/$GADGET_NAME"

die()
{
    error_echo "$@"
    exit 1
}

if [ -z "$GADGET_NAME" ]; then
    die "otg-start.sh: missing gadget name. Usage: otg-start.sh <gadget>"
fi

# FD-7009: pin the USB data role to device before binding: while pinned, the
# port ignores the PD controller's spurious ~16s status update that otherwise
# re-enumerates the gadget mid-session (host sees unplug/replug).
# Best-effort: an unpinned port still binds, it just lacks the immunity.
# Flow-driven (FD-7441): pinned is the baseline on EVERY surface — navigation,
# Settings included, never unpins (MDD may be booted from the OTG image). The
# backend records the intent in $OTG_PIN_DESIRED_FILE; default to pinned when
# the flag is absent. The flag is 0 only while a user-confirmed host-mode flow
# (SPP generation) is active, so an OTG (re)start there leaves the port
# dual-role and the USB stick can still enumerate in host mode.
# Interlock: while a USB host flow holds LOCKFILE209_USB_HOST, do NOT pin —
# pinning would flip the port to device mode and yank an in-use stick away
# mid-write. Skipping keeps the pre-fix behavior instead: no UDC in host mode,
# so we exit 19 below and the caller retries later, exactly like "cable not
# connected yet".
exec 209>"$LOCKFILE209_USB_HOST"
if flock -n 209; then
    flock -u 209
    pin_desired=1
    [[ -r "$OTG_PIN_DESIRED_FILE" ]] && pin_desired="$(cat "$OTG_PIN_DESIRED_FILE" 2>/dev/null)"
    if [[ "$pin_desired" == "1" ]]; then
        if smc_set_usb_device_role_pin 1; then
            # If the port was in host mode, pinning re-creates the UDC; give it a moment.
            for _ in $(seq 1 20); do
                compgen -G "/sys/class/udc/*" > /dev/null && break
                sleep 0.1
            done
        fi
    else
        error_echo "UI surface not gadget (pin-desired=$pin_desired), leaving port dual-role"
    fi
else
    error_echo "USB host flow in progress, skipping device-role pin"
fi
exec 209>&-

# Idempotent: already bound -> nothing to do.
if [ -e "$GADGET/UDC" ] && [ -n "$(cat "$GADGET/UDC" 2>/dev/null)" ]; then
    info_echo "OTG already bound for $GADGET_NAME (UDC=$(cat "$GADGET/UDC"))"
    exit "$ErrorCode_Success"
fi

# Find the single UDC controller.
shopt -s nullglob
CONTROLLERS=(/sys/class/udc/*)
shopt -u nullglob
if [ "${#CONTROLLERS[@]}" -eq 0 ]; then
    # No UDC available (cable not connected / controller absent). SetupOtgStorage relies on
    # ENODEV(19) here to treat "not yet connected" as success (OTG will work once the cable is in).
    error_echo "No USB device controller available (cable not connected?)"
    exit 19 # ENODEV
fi
if [ "${#CONTROLLERS[@]}" -ne 1 ]; then
    die "Found ${#CONTROLLERS[@]} USB device controllers, expected only 1: ${CONTROLLERS[*]}"
fi
udc_device="$(basename "${CONTROLLERS[0]}")"

# Bind the gadget to the UDC.
info_echo "Binding UDC $udc_device to $GADGET_NAME..."
if ! echo "$udc_device" > "$GADGET/UDC" 2>/dev/null; then
    die "UDC $udc_device found but gadget $GADGET_NAME still busy. Execute again."
fi
info_echo "Successfully bound UDC for $GADGET_NAME."

# Runtime PM for the UDC. Best-effort. The power sysfs path differs per board
# (Librem 5 soc@0 vs RK3588 usbdrd3_0), so derive it from the UDC device link
# instead of hardcoding.
udc_pm="/sys/class/udc/${udc_device}/device/power"
if [ -d "$udc_pm" ]; then
    if is_rock5b || is_a80r; then
        # FD-8198: leave runtime PM on for RK3588. The USB-C orientation only
        # reaches the combo PHY's lane mux from udphy_setup(), which runs on
        # phy_init; dwc3 gets there by suspending while the cable is out and
        # re-initialising the PHY on replug. Forbidding runtime PM froze the mux
        # at whatever boot programmed, so USB3 worked in one cable orientation
        # only and the other fell back to high speed.
        # A live session is not at risk: dwc3_runtime_checks() refuses to
        # suspend while dwc->connected, so this only ever fires when unplugged.
        # Set the delay before enabling, so auto never inherits the -1 that
        # would disable autosuspend outright.
        echo 100 > "$udc_pm/autosuspend_delay_ms" 2>/dev/null || true
        echo auto > "$udc_pm/control" 2>/dev/null || true
    else
        # Keep the UDC awake so the host stays connected.
        echo on > "$udc_pm/control" 2>/dev/null || true
        echo -1 > "$udc_pm/autosuspend_delay_ms" 2>/dev/null || true
    fi
fi
exit "$ErrorCode_Success"
