#! /bin/bash
#
# wait for download to apply and then shutdown

set -eE 
trap 'echo ERR: in $0 on line $LINENO' ERR

source /scripts/opd-scripts/utils.sh # for function get_value, has_key

# should create a script invoke-init-exec.sh to do the job in future
# so invoke-init-exec.sh make kload restore current live state
function make_kload_restore() {
    # find out current live media
    local arg_media=--media=$(get_value "$(cat /proc/cmdline)" live-media-path)
    # find out current persistence available or not
    if $(has_key "$(cat /proc/cmdline)" persistence); then
        local arg_persistence=--set-arg=persistence
    fi
    # use base64 -w 0 to skip quote the argument list
    echo --del-arg=opd-exec --del-arg=init --del-arg=opd-kload-restore ${arg_media} ${arg_persistence} | base64 -w 0 
    # remove arg opd-exec, init, opd-kload-restore, restore current current live media, persistence to let kload back current live state
}

opd_exec="/scripts/opd-scripts/init-apply-pkg.sh"
init="/scripts/opd-scripts/init-exec.sh"
if [[ -d /os/mdd-scripts ]]; then
    opd_exec="/lib/live/mount/medium/exec/mdd-scripts/init-apply-pkg.sh"
    init="/lib/live/mount/medium/exec/mdd-scripts/init-exec.sh"
fi

# build kload argument for init-exec to kload back to current cmdline
opd_kload_restore=$(make_kload_restore)

/scripts/opd-scripts/kload.sh --del-arg=persistence --media=exec --set-arg=opd-kload-restore=${opd_kload_restore} \
--set-arg=opd-exec=${opd_exec} --set-arg=init=${init} "kload to apply upgrade package"
