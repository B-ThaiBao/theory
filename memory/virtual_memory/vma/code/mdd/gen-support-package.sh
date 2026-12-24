#! /bin/bash
#

set -eE
trap 'echo ERR: in $0 on line $LINENO' ERR

USE_PV=false
while [[ "$#" -gt 1 ]]; do
    case "$1" in
        --use-pv) USE_PV=true; shift ;;
        *) echo "Usage: $0 [--use-pv] support_package_name"; exit 1 ;;
    esac
done

if test "$#" -ne 1; then
    echo "Usage: $0 [--use-pv] support_package_name"
    exit 1
fi

packagename=$1

mdd_pids() {
    local proc comm
    for proc in /proc/[0-9]*; do
        read -r comm 2>/dev/null < "${proc}/comm" || continue
        if [ "${comm}" = "mdd" ]; then
            echo "${proc#/proc/}"
        fi
    done
}

#generate mdd dump
gcore -o /opt/ometadefender-drive/core $(mdd_pids)

bash /os/prod-scripts/gen-mdcore-spp.sh

source /scripts/opd-scripts/utils.sh

# Build exclude/include tar command
tar_include="/etc/opd*"
if [ ! -z ${SUPPORT_PACKAGE_INCLUDE_LIST} ]; then
    split_colon_string "${SUPPORT_PACKAGE_INCLUDE_LIST}" parsed_include_list
    for i in "${!parsed_include_list[@]}"; do
        if [ -e "${parsed_include_list[$i]}" ]; then
            tar_include+=" ${parsed_include_list[$i]}"
        fi
    done
fi

tar_exclude="--exclude=/os/*/*.squashfs"
if [ ! -z ${SUPPORT_PACKAGE_EXCLUDE_LIST} ]; then
    split_colon_string "${SUPPORT_PACKAGE_EXCLUDE_LIST}" parsed_exclude_list
    for i in "${!parsed_exclude_list[@]}"; do
        # No -e test here, unlike the include loop above: tar errors out on an
        # include path that does not exist, but an --exclude that matches nothing
        # is a no-op. Testing would also silently drop wildcard entries such as
        # /data/settings/hashes.db3*, which never satisfy -e.
        tar_exclude+=" --exclude=${parsed_exclude_list[$i]}"
    done
fi

if [[ -f /os/prod-scripts/${OPSWAT_PRODUCT}-prepare-support-package.sh ]]; then
    /os/prod-scripts/${OPSWAT_PRODUCT}-prepare-support-package.sh
fi

SMC_HOST_ADDR="169.254.100.1"                      # SMC end of the FD-6538 /30
SMC_LOG_URL="http://${SMC_HOST_ADDR}:47816/logs"   # link-agent GET /logs
SMC_LOG_STAGE="/var/log/smc-host-logs"

collect_smc_host_logs() {
    local rc_curl rc_tar staged

    rm -rf "$SMC_LOG_STAGE"
    mkdir -p "$SMC_LOG_STAGE" || return 0

    # Stream straight into tar. The agent builds the archive per request and it
    # carries /image_drive/coredump, so it can be hundreds of MB -- never land it
    # in a temp file first: mktemp is /tmp (tmpfs, i.e. RAM) and we would hold the
    # tarball and its extracted copy at the same time.
    #
    # No short --max-time: the SMC gzips the coredump dir on every request, so the
    # transfer legitimately takes tens of seconds and scales with coredump size
    # (one 225MB coredump alone measured ~34s). Bail on a *stalled* link instead
    # (<1KB/s for 30s), with a wide absolute backstop.
    curl -fsS --connect-timeout 5 \
         --speed-limit 1024 --speed-time 30 \
         --max-time 900 \
         "$SMC_LOG_URL" \
        | tar -xz -C "$SMC_LOG_STAGE" 2>/dev/null
    rc_curl=${PIPESTATUS[0]}
    rc_tar=${PIPESTATUS[1]}

    if [[ $rc_curl -ne 0 ]]; then
        echo "FD-6788: SMC logs skipped (curl exit $rc_curl: unreachable/stalled/none served): $SMC_LOG_URL"
        rm -rf "$SMC_LOG_STAGE"
        return 0
    fi
    if [[ $rc_tar -ne 0 ]]; then
        # A truncated stream fails gzip's CRC and lands here, so a partial
        # transfer is never staged into the support package.
        echo "FD-6788: SMC log archive could not be extracted (tar exit $rc_tar); skipping"
        rm -rf "$SMC_LOG_STAGE"
        return 0
    fi
    if [[ -z "$(ls -A "$SMC_LOG_STAGE" 2>/dev/null)" ]]; then
        echo "FD-6788: SMC log archive was empty; skipping"
        rm -rf "$SMC_LOG_STAGE"
        return 0
    fi

    staged="$(du -sh "$SMC_LOG_STAGE" 2>/dev/null | cut -f1)"
    tar_include+=" $SMC_LOG_STAGE"
    echo "FD-6788: SMC host logs staged for support package at $SMC_LOG_STAGE (${staged:-size unknown})"
}

collect_smc_host_logs || true

ls -Rla /data | pigz -1 > /var/log/data.ls.gz
ls -Rla /efi | pigz -1 > /var/log/efi.ls.gz
ls -Rla /os | pigz -1 > /var/log/os.ls.gz


package_msg="#! /bin/sh \necho OPSWAT Support Package\n"
cat <(echo -e $package_msg) /dev/zero | dd bs=1 count=4093 > "$packagename"
echo -n bz1 >> "$packagename"
cat /dev/zero | dd bs=1k count=11 >> "$packagename"
cat <( echo "BZh81AY&SY" ) /dev/urandom | dd bs=1 count=512 >> "$packagename"
cat <( echo "BZh81AY&SY" ) /dev/urandom | dd bs=1 count=512 >> "$packagename"

num_processes=$(( ($(nproc) + 1) / 2 ))
if [ "$USE_PV" = true ]; then
    total_size=$(du -sb --total ${tar_include} ${tar_exclude} | awk '/total/ {print $1}')
    tar cf - --one-file-system $tar_exclude $tar_include | pv -f -n -s ${total_size} | pbzip2 -p$num_processes --fast >> "$packagename"
else
    tar cf - --one-file-system $tar_exclude $tar_include | pbzip2 -p$num_processes --fast >> "$packagename"
fi

sha256sum "$packagename" > "$packagename.sha256"

sync
