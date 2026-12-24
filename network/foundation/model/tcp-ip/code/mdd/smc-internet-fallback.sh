#!/bin/bash
# FD-7780: use the SMC as an automatic fallback internet gateway over the NCM link.
#
# Runs from the NM dispatcher (connectivity-change) and from a poll loop in mdd-xstartup, so it
# takes a lock and is safe to run concurrently.
#
# Deliberately binary (on/off): the SMC default route exists only while it is the route we want
# used. A "present but demoted" route buys nothing -- whenever the SMC path would help, NM
# connectivity is not full and we promote anyway -- while a route to a gateway that cannot forward
# is a black hole that turns immediate ENETUNREACH failures into two-minute TCP timeouts.
set -uo pipefail

SMC_ADDR="${SMC_ADDR:-169.254.100.1}"
GUEST_IP="${GUEST_IP:-169.254.100.2}"
# Must beat NetworkManager's own default-route metrics (100 Ethernet, 600 Wi-Fi) -- we only ever
# install it once the host's own path is known to have no internet.
readonly ROUTE_METRIC=50
# Routed to the SMC by the dedicated /32 in setup-guest-network.sh, so this only ever tests the SMC
# path. A blocked probe is a safe failure: the fallback stays off and behaviour is as it is today.
PROBE_IP="${PROBE_IP:-1.1.1.1}"
PROBE_URL="${PROBE_URL:-http://$PROBE_IP/}"
readonly PROBE_TIMEOUT_SECONDS=3
# Promote faster than we demote: a brief uplink blip on the host should not bounce the Drive back
# and forth, and the SMC path working is the cheaper error to make.
readonly PROMOTE_STREAK=2
readonly DEMOTE_STREAK=3

readonly STATE_DIR=/run/smc-gateway
# The cross-process contract with mdd-drive-backend (NetworkManager.h::GetNetworkConnections):
# while this exists the link IS the internet path, so the link counts as a connected device and
# the setup wizard stops asking for a connection (FD-7687). Path fixed by the backend half.
readonly ACTIVE_FLAG=/run/smc-internet-fallback
readonly STREAK_FILE="$STATE_DIR/streak"
readonly LOCK_FILE="$STATE_DIR/lock"
readonly LOG_FILE=/var/log/setup-guest-network-monitor.log
readonly DNS_TAG="# smc-fallback"   # marks the resolv.conf line we own, on images without resolved

log() {
    echo "$(date -u +"%Y-%m-%dT%H:%M:%SZ") smc-internet-fallback: $*" >> "$LOG_FILE"
}

# The interface holding the guest end of the /30 -- derived from the address rather than the name,
# which udev derives from the SMC's gadget MAC and could change.
resolve_interface() {
    ip -o -4 addr show to "$GUEST_IP/32" 2>/dev/null | awk '{print $2; exit}'
}

# Probe out of the host's own default-route interface, ignoring the routing table entirely
# (SO_BINDTODEVICE), so the answer cannot be produced by our own SMC route.
host_path_works() {
    local link="$1" dev
    dev=$(ip route show default 2>/dev/null | awk -v skip="$link" '$5 != skip {print $5; exit}')
    [ -n "$dev" ] || return 1
    curl --max-time "$PROBE_TIMEOUT_SECONDS" --silent --output /dev/null \
         --interface "$dev" "$PROBE_URL" 2>/dev/null
}

# True when some NIC other than the link has internet of its own. Per-device connectivity is the
# right question: NM's global verdict follows whichever default route wins, so once ours is
# installed it would report the SMC's internet as the host's and we would demote, lose the route,
# see "no internet" again and re-promote, for ever. Old NM has no per-device field; there, fall
# back to probing out of the host's own interface, which cannot be answered by our route either.
host_has_internet() {
    local link="$1" out
    out="$(nmcli -t -f GENERAL.DEVICE,GENERAL.IP4-CONNECTIVITY device show 2>/dev/null)"
    if grep -q "GENERAL.IP4-CONNECTIVITY" <<<"$out"; then
        awk -F: -v skip="$link" '
            $1 == "GENERAL.DEVICE" { dev = $2 }
            $1 == "GENERAL.IP4-CONNECTIVITY" && dev != skip && dev != "lo" && $2 ~ /full/ { found = 1 }
            END { exit !found }' <<<"$out"
        return $?
    fi
    host_path_works "$link"
}

# The probe needs a route to $PROBE_IP through the SMC, but a permanent one would send every
# packet for that address over the link -- and $PROBE_IP is a public resolver a customer may well
# have configured. So own it only for the duration of the probe. desired_state() short-circuits
# before calling this whenever the host has its own internet, so a Drive on a working LAN never
# sees this route at all.
smc_path_works() {
    local link="$1" rc
    ip route replace "$PROBE_IP/32" via "$SMC_ADDR" dev "$link" 2>/dev/null || return 1
    curl --max-time "$PROBE_TIMEOUT_SECONDS" --silent --output /dev/null "$PROBE_URL" 2>/dev/null
    rc=$?
    ip route del "$PROBE_IP/32" via "$SMC_ADDR" dev "$link" 2>/dev/null
    return $rc
}

desired_state() {
    local link="$1"
    if host_has_internet "$link"; then
        echo off
        return
    fi
    if smc_path_works "$link"; then
        echo on
    else
        echo off
    fi
}

# Consecutive agreeing verdicts, so a single blip never flips the route.
streak_for() {
    local want="$1" previous count
    previous="$(cut -d: -f1 "$STREAK_FILE" 2>/dev/null)"
    count="$(cut -d: -f2 "$STREAK_FILE" 2>/dev/null)"
    [[ "$previous" == "$want" && "$count" =~ ^[0-9]+$ ]] || count=0
    count=$((count + 1))
    echo "$want:$count" > "$STREAK_FILE"
    echo "$count"
}

# The image this ships in uses systemd-resolved (/etc/resolv.conf is a symlink to its stub, so it
# must never be written directly) -- but the tagged resolv.conf line keeps this working on an image
# that does not. '~.' makes the link the default route for every query while the fallback is up.
dns_to_smc() {
    local iface="$1"
    if command -v resolvectl &>/dev/null && resolvectl status "$iface" &>/dev/null; then
        resolvectl dns "$iface" "$SMC_ADDR" 2>/dev/null
        resolvectl domain "$iface" '~.' 2>/dev/null
        resolvectl default-route "$iface" yes 2>/dev/null
        echo "via $SMC_ADDR (resolved)"
        return 0
    fi
    if ! grep -q "$DNS_TAG" /etc/resolv.conf 2>/dev/null; then
        sed -i --follow-symlinks "1i nameserver $SMC_ADDR $DNS_TAG" /etc/resolv.conf 2>/dev/null ||
            printf 'nameserver %s %s\n' "$SMC_ADDR" "$DNS_TAG" >> /etc/resolv.conf
    fi
    echo "via $SMC_ADDR (resolv.conf)"
}

dns_restore() {
    local iface="$1"
    command -v resolvectl &>/dev/null && resolvectl revert "$iface" 2>/dev/null
    if grep -q "$DNS_TAG" /etc/resolv.conf 2>/dev/null; then
        sed -i --follow-symlinks "/$DNS_TAG\$/d" /etc/resolv.conf 2>/dev/null || true
    fi
}

turn_on() {
    local iface="$1"
    ip route replace default via "$SMC_ADDR" dev "$iface" metric "$ROUTE_METRIC" || {
        log "failed to install the SMC default route on $iface"
        return 1
    }
    local dns
    dns="$(dns_to_smc "$iface")"
    touch "$ACTIVE_FLAG"
    log "ON: routing through the SMC ($SMC_ADDR) at metric $ROUTE_METRIC, DNS $dns"
}

turn_off() {
    local iface="$1"
    ip route del default via "$SMC_ADDR" dev "$iface" metric "$ROUTE_METRIC" 2>/dev/null
    dns_restore "$iface"
    rm -f "$ACTIVE_FLAG"
    log "OFF: SMC route and DNS removed"
}

# No link means no SMC to fall back to -- leave before creating any state. This is a better guard
# than "did we boot from an SMC": it answers the question that actually matters here.
iface="$(resolve_interface)"
if [ -z "$iface" ]; then
    # The kernel already dropped the routes with the interface, but the marker the backend reads
    # would otherwise keep claiming we are online with no link at all.
    if [ -f "$ACTIVE_FLAG" ]; then
        rm -f "$ACTIVE_FLAG"
        log "OFF: the SMC link is gone"
    fi
    exit 0
fi

mkdir -p "$STATE_DIR"

# One writer at a time: the dispatcher and the poll loop both call this.
exec 9>"$LOCK_FILE"
flock -n 9 || exit 0

want="$(desired_state "$iface")"
streak="$(streak_for "$want")"
active=off
[[ -f "$ACTIVE_FLAG" ]] && active=on

if [[ "$want" == "$active" ]]; then
    exit 0
fi

if [[ "$want" == "on" && "$streak" -ge "$PROMOTE_STREAK" ]]; then
    turn_on "$iface"
elif [[ "$want" == "off" && "$streak" -ge "$DEMOTE_STREAK" ]]; then
    turn_off "$iface"
fi
exit 0
