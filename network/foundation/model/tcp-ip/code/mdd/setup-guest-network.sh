#!/bin/bash
# Configure the MDD end of the SMC<->MDD USB-Ethernet (NCM) link (SMC 169.254.100.1 <-> MDD .2/30).
# Re-runnable: exits 3 while the interface is absent, so mdd-xstartup's loop knows to retry.

set -uo pipefail

readonly EXIT_NO_IFACE=3
readonly EXIT_NO_ADDR=4
readonly EXIT_NO_SMC=5

if [[ $EUID -ne 0 ]]; then
    echo "Error: This script must be run as root (use sudo)"
    exit 1
fi

HOST_IP="${1:-169.254.100.1}"
GUEST_IP="${2:-169.254.100.2}"
CIDR="30"

# The SMC gadget's host-side MAC (OTG_NCM_HOST_MAC in the SMC's common.sh); udev names the device
# enx<mac> after it. Match the MAC so a naming change cannot silently break the link.
readonly LINK_MAC="02:00:00:00:00:02"
# Callers that retry in their own loop pass 0 so they do not wait twice per attempt.
IFACE_WAIT_DECISECONDS="${IFACE_WAIT_DECISECONDS:-50}"
readonly IFACE_WAIT_DECISECONDS

# Same product string smc-link-boot.sh checks: the NM dispatcher calls this script directly, so it
# cannot rely on that one having gated the call.
readonly SMC_USB_PRODUCT="Smart Touch"

resolve_interface() {
    local candidate
    for candidate in /sys/class/net/*; do
        [[ -r "$candidate/address" ]] || continue
        if [[ "$(cat "$candidate/address" 2>/dev/null)" == "$LINK_MAC" ]]; then
            basename "$candidate"
            return 0
        fi
    done
    return 1
}

if ! grep -qs "$SMC_USB_PRODUCT" /sys/bus/usb/devices/*/product; then
    echo "no SMC attached (no USB product matching \"$SMC_USB_PRODUCT\"); no link to configure"
    exit $EXIT_NO_SMC
fi

# The SMC binds the NCM gadget only once it sees the image OS booted, so the interface can show up
# a little after this script first runs. Always probe once, then wait only if asked to.
USB_INTERFACE=""
for ((i = 0; ; i++)); do
    USB_INTERFACE="$(resolve_interface)" && break
    (( i >= IFACE_WAIT_DECISECONDS )) && break
    sleep 0.1
done

if [[ -z "$USB_INTERFACE" ]]; then
    echo "NCM interface (mac $LINK_MAC) absent; SMC<->MDD link not configured yet"
    exit $EXIT_NO_IFACE
fi

# Belt and braces for the conf.d drop-in mdd-xstartup installs: while NM still manages the device it
# runs DHCP that the SMC never answers, and tears this address back down on every 45s timeout.
if command -v nmcli &>/dev/null; then
    nmcli device set "$USB_INTERFACE" managed no &>/dev/null || true
fi

if ip addr show "$USB_INTERFACE" | grep -q "$GUEST_IP"; then
    echo "Guest IP $GUEST_IP already configured"
else
    ip addr flush dev "$USB_INTERFACE" 2>/dev/null || true
    if ! ip addr add "$GUEST_IP/$CIDR" dev "$USB_INTERFACE"; then
        echo "failed to assign $GUEST_IP/$CIDR to $USB_INTERFACE"
        exit $EXIT_NO_ADDR
    fi
    echo "Guest IP $GUEST_IP configured"
fi
ip link set "$USB_INTERFACE" up
ip addr show "$USB_INTERFACE" | grep -E "(inet |state )" || true

ip route replace "$HOST_IP" dev "$USB_INTERFACE" 2>/dev/null || true

# Host <-> guest traffic, plus (FD-7780) the guest reaching the internet through the SMC.
# INPUT stays closed to new inbound connections: the SMC is the only peer allowed to start one.
iptables -N GUEST_NET 2>/dev/null || true
iptables -F GUEST_NET
# NATed replies arrive with the remote server's source address, so only conntrack can recognise
# them -- matching on $HOST_IP here would drop every reply to the guest's own connections.
iptables -A GUEST_NET -m conntrack --ctstate ESTABLISHED,RELATED -j ACCEPT
iptables -A GUEST_NET -s "$HOST_IP" -d "$GUEST_IP" -j ACCEPT
iptables -A GUEST_NET -o "$USB_INTERFACE" -s "$GUEST_IP" -j ACCEPT
iptables -A GUEST_NET -j DROP

iptables -C INPUT -i "$USB_INTERFACE" -j GUEST_NET 2>/dev/null || \
    iptables -I INPUT -i "$USB_INTERFACE" -j GUEST_NET
iptables -C OUTPUT -o "$USB_INTERFACE" -j GUEST_NET 2>/dev/null || \
    iptables -I OUTPUT -o "$USB_INTERFACE" -j GUEST_NET
