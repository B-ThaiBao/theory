#! /bin/sh

# FD-7111: resolve the reporter before the first `cd`, $0 may be relative.
BOOT_STATUS=/os/prod-scripts/boot-status.sh

"$BOOT_STATUS" "Loading storage controller drivers"

#install RAID driver for Hight Point and MegaRaid SAS
cd /sys/bus/pci/drivers/nvme
if lsmod | grep -L "hptnvme"; then
    #If you want to load hptnvme driver, before that you have to unbind the nvme disk attached to adapter from the nvme driver.
    lspci | grep memory | grep -i nvme | while read -r line
    do
        id=`echo $line | awk '{print $1}'`
        if ls -la | grep -q $id; then
            echo -n "$id" > unbind
        fi
    done
    insmod /os/prod-scripts/raid-drivers/hptnvme.ko
fi
cd -

if dpkg -l | grep -L -i megaraid; then
    apt update
    apt install dkms
    dpkg -i --force-confold /os/prod-scripts/raid-drivers/megaraid_sas-07.723.02.00-1dkms.noarch.deb
fi

# stopping ometascan if running after install because we manually start it
ln -s /dev/null /etc/systemd/system/ometascan-node.service
ln -s /dev/null /etc/systemd/system/ometascan.service

# copying over ometascan.ini ignition file
mkdir -p -- /etc/opswat
cp /os/prod-scripts/ometascan.ini /etc/opswat/ometascan.conf

# install core
"$BOOT_STATUS" "Installing scan service"
ls /os/current/pkg/fs/data/mdcore/*.deb
ls /os/updates/pkg/fs/data/mdcore/*.deb
ls /data/mdcore/*.deb
#dpkg -i --force-confold --skip-same-version /os/current/pkg/fs/data/mdcore/*.deb
#dpkg -i --force-confold --refuse-downgrade --skip-same-version /os/updates/pkg/fs/data/mdcore/*.deb
if [ -f /os/current/pkg/fs/data/mdcore/*.deb ]
then
echo "copy core deb from /os/current/pkg/fs/data/mdcore/*.deb to /data/mdcore/*.deb"
rm -rf /data/mdcore/*.deb || true
cp /os/current/pkg/fs/data/mdcore/*.deb /data/mdcore/
fi
dpkg -i --refuse-downgrade --skip-same-version --force-confold "$(ls -v /data/mdcore/ometascan_*.deb | tail -n 1)"

# reconfigure service to start on demand
systemctl unmask ometascan-node
systemctl unmask ometascan
systemctl disable ometascan-node
systemctl disable ometascan

# Upload-cache recovery waits for the complete systemd restart job. Keep both
# phases explicitly bounded; recovery verifies the effective values before use.
sed -i -r -e '/^Timeout(Start|Stop)Sec=/d' /usr/lib/systemd/system/ometascan.service
sed -i -r -e 's|\[Service\]|[Service]\nTimeoutStartSec=90s\nTimeoutStopSec=90s|' /usr/lib/systemd/system/ometascan.service

# set cgroup params/limits
"$BOOT_STATUS" "Configuring scan service"
total_memory_in_kb=$(cat /proc/meminfo | awk 'NR==1{print $2}')
ometascan_memory=$((total_memory_in_kb * 70 / 100))
#node_memory=$((total_memory * 75 / 100))
if [ "$total_memory_in_kb" -le $((12 * 1024 * 1024)) ]; then
# FD-8169: keep MD Core up when the kernel kills one engine. Without this line systemd's
# default OOMPolicy=stop tears down the whole service for ~2 min (stop-sigterm timeout +
# RestartSec) and every file mdproxy sends meanwhile is reported "Critical service not
# available to process scan" -- 82k skipped files in one scan on an 8 GB device. With
# continue, ometascan restarts just the dead engine (it already does so within a second)
# and only the files inside that engine get a crashed verdict from it. The caps below are
# unrelated to this and stay as they were; OOMScoreAdjust=400 further down already steers
# the kernel at the engines, which only makes sense if the service survives the kill.
sed -i -r -e "/^OOMPolicy=/d" /usr/lib/systemd/system/ometascan.service
sed -i -r -e "s|\[Service\]|[Service]\nOOMPolicy=continue|" \
    /usr/lib/systemd/system/ometascan.service
sed -i -r -e "/MemoryHigh/d" /usr/lib/systemd/system/ometascan.service
sed -i -r -e "s|\[Service\]|[Service]\nMemoryHigh=${ometascan_memory}K|" /usr/lib/systemd/system/ometascan.service

sed -i -r -e "/MemoryMax/d" /usr/lib/systemd/system/ometascan.service
sed -i -r -e "s|\[Service\]|[Service]\nMemoryMax=infinity|" /usr/lib/systemd/system/ometascan.service

sed -i -r -e "/MemorySwapMax/d" /usr/lib/systemd/system/ometascan.service
sed -i -r -e "s|\[Service\]|[Service]\nMemorySwapMax=infinity|" /usr/lib/systemd/system/ometascan.service
fi

if [ "$total_memory_in_kb" -gt $((12 * 1024 * 1024)) ]; then
ometascan_memory_max_new=$((total_memory_in_kb * 80 / 100))K
ometascan_swap_max_new=$((12 * 1024 * 1024))K # 8 GiB, that is all swap we know
sed -i -r -e "/^MemoryHigh=/d" /usr/lib/systemd/system/ometascan.service
sed -i -r -e "/^MemoryMax=/d" /usr/lib/systemd/system/ometascan.service
sed -i -r -e "s|\[Service\]|[Service]\nMemoryMax=${ometascan_memory_max_new}|" \
    /usr/lib/systemd/system/ometascan.service

sed -i -r -e "/^MemorySwapMax=/d" /usr/lib/systemd/system/ometascan.service
sed -i -r -e "s|\[Service\]|[Service]\nMemorySwapMax=${ometascan_swap_max_new}|" \
    /usr/lib/systemd/system/ometascan.service

sed -i -r -e "/^OOMPolicy=/d" /usr/lib/systemd/system/ometascan.service
sed -i -r -e "s|\[Service\]|[Service]\nOOMPolicy=continue|" \
    /usr/lib/systemd/system/ometascan.service
fi

# when oom let core engine process be killed first.
# electron set child process oom_score_adj to 200 & 300, so we have to set engines > 300
# choose 400, because 500 will put all engines over 1000, which make ometascan and engien the same value 1000
# because the value is range -1000 to 1000
sed -i -r -e "/^OOMScoreAdjust=/d" /usr/lib/systemd/system/ometascan.service
sed -i -r -e "s|\[Service\]|[Service]\nOOMScoreAdjust=400|" \
    /usr/lib/systemd/system/ometascan.service

# FD-6181: lower Core scheduling priority vs MDD (systemd + renice after start)
sed -i -r -e "/^Nice=/d" /usr/lib/systemd/system/ometascan.service
sed -i -r -e "s|\[Service\]|[Service]\nNice=-3|" /usr/lib/systemd/system/ometascan.service
# always set swappiness to 30, and set engineprocess to nice +5 (5-3=2, so engineprocess will be 2 steps higher than ometascan)
sysctl -w vm.swappiness=30
if [ "$(head -c 4 /usr/lib/ometascan/engineprocess)" = "$(printf '\177ELF')" ]; then
    mv -f /usr/lib/ometascan/engineprocess /usr/lib/ometascan/engineprocess.original
fi
cat << 'EOF' > /usr/lib/ometascan/engineprocess
#!/bin/sh
LAUNCHER=/opt/ometadefender-drive/mdd-engine-launch
if [ "${LD_LIBRARY_PATH+set}" = set ]; then
    MDD_STASH_LD_LIBRARY_PATH=$LD_LIBRARY_PATH
    export MDD_STASH_LD_LIBRARY_PATH
fi
if [ "${TMPDIR+set}" = set ]; then
    MDD_STASH_TMPDIR=$TMPDIR
    export MDD_STASH_TMPDIR
fi
if [ -x "$LAUNCHER" ]; then
    exec "$LAUNCHER" "$@"
fi
unset MDD_STASH_LD_LIBRARY_PATH MDD_STASH_TMPDIR
exec nice -n +5 /usr/lib/ometascan/engineprocess.original "$@"
EOF
chmod 0755 /usr/lib/ometascan/engineprocess

LAUNCHER=/opt/ometadefender-drive/mdd-engine-launch
if [ -f "$LAUNCHER" ]; then
    chown root:metascan "$LAUNCHER"
    chmod 0750 "$LAUNCHER"
    setcap cap_dac_read_search=p "$LAUNCHER"
fi
ometascan_caps=$(getcap /usr/sbin/ometascan | awk '{print $2}')
case "$ometascan_caps" in
    *cap_dac_read_search*) ;;
    *=ep) setcap "${ometascan_caps%=ep},cap_dac_read_search=ep" /usr/sbin/ometascan ;;
    *) echo "unexpected file capabilities on /usr/sbin/ometascan: $ometascan_caps, not granting cap_dac_read_search" ;;
esac

# use non-persistent-core feature
cp /os/prod-scripts/ometascan.conf /etc/ometascan/ometascan.conf

CONFIG_JSON="/data/configuration/configuration.json"
CONF_FILE="/etc/ometascan/ometascan.conf"
LOG_LEVEL_ERROR="1"
LOG_LEVEL_DEBUG="2"

if [ -f "$CONFIG_JSON" ]; then
    LOG_LEVEL=$(jq -r '.general_settings.log_level // empty' "$CONFIG_JSON")
    if [ "$LOG_LEVEL" = "$LOG_LEVEL_ERROR" ]; then
        sed -i -r 's|^loglevel=.*$|loglevel=error|' "$CONF_FILE"
    elif [ "$LOG_LEVEL" = "$LOG_LEVEL_DEBUG" ]; then
        sed -i -r 's|^loglevel=.*$|loglevel=debug|' "$CONF_FILE"
    fi
fi

# Apply the host policy before Core (and any engine initialization) starts.
if ! /opt/ometadefender-drive/configure-core-concurrency.sh "$CONF_FILE" "${2:-}"; then
    echo "Core concurrency configuration failed; scan service was not started" >&2
    exit 1
fi

systemctl daemon-reload

"$BOOT_STATUS" "Preparing scan engine storage"
if ! /opt/ometadefender-drive/configure-engine-workspace.sh "${1:-}"; then
    echo "Engine workspace preparation failed; scan service was not started" >&2
    exit 1
fi

"$BOOT_STATUS" "Starting scan service"
systemctl start ometascan
#systemctl start ometascan-node

# FD-6181: ensure Core PIDs are below default priority (belt-and-suspenders vs unit Nice=)
for pid in $(pidof ometascan 2>/dev/null); do
	renice -n -3 -p "$pid" 2>/dev/null || true
done

# check existing settings.json, then copy to mdd folder (commented out as settings.json will be at /data/settings/ only)
#SETTINGS_FILE=/data/settings/settings.json
#if [ -f "$SETTINGS_FILE" ]; then
#	mv $SETTINGS_FILE /opt/ometadefender-drive/
#fi

#disable right click
xmodmap -e "pointer = 1 2 99"

# Last long-running step before mdd brings up its own UI: hand the screen over.
"$BOOT_STATUS" --done "Starting MetaDefender Drive"
