#!/bin/bash
# FD-7780: boot-time owner of the SMC<->MDD link on the Drive side. Two jobs, in order:
#   1. configure the link once the SMC binds the NCM gadget (which can arrive minutes into boot)
#   2. then keep deciding whether this host's internet should go through the SMC
#
# mdd-xstartup starts this in the background; it runs for the life of the session.
set -u

# The SMC sets this USB product string on both of its gadgets (otg-config.sh in mdd-drive-smc), and
# it is the device the image OS booted from -- so it is present from the very first moment, long
# before the NCM interface appears. Anything else is a Drive booted from ordinary media: no peer to
# configure and no gateway to fall back to, so there is nothing for this script to do.
readonly SMC_USB_PRODUCT="Smart Touch"
grep -qs "$SMC_USB_PRODUCT" /sys/bus/usb/devices/*/product || exit 0

readonly SETUP=/os/prod-scripts/setup-guest-network.sh
readonly FALLBACK=/os/prod-scripts/smc-internet-fallback.sh
readonly LOCK_FILE=/run/smc-gateway-poll.lock
readonly LINK_RETRIES=60
readonly LINK_RETRY_SECONDS=5
readonly POLL_SECONDS=30

# FD-7777: an unmanaged device raises no NM events, so the dispatcher cannot be this link's
# trigger; and the SMC binds the NCM gadget only after it sees the image OS booted. Retry until the
# interface turns up.
link_up=0
for ((i = 0; i < LINK_RETRIES; i++)); do
    # IFACE_WAIT_DECISECONDS=0: probe once and return, since this loop already paces the retry.
    IFACE_WAIT_DECISECONDS=0 "$SETUP" && { link_up=1; break; }
    sleep "$LINK_RETRY_SECONDS"
done
[ "$link_up" -eq 1 ] || exit 0

# The SMC's own uplink can come back with nothing happening on this host, so the NM dispatcher
# cannot be the only trigger for the fallback -- poll as well. The lock keeps one poller per boot
# if the X session restarts, and the kernel releases it if that poller dies.
exec 8>"$LOCK_FILE"
flock -n 8 || exit 0
while true; do
    "$FALLBACK"
    sleep "$POLL_SECONDS"
done
