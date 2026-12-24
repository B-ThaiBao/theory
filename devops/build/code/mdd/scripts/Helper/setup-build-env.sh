#! /bin/bash
set -eE
trap 'echo ERR: in $0 on line $LINENO' ERR

if test "$#" -lt 2; then
    echo "Usage: $0 ~/git/opd [mdd|smc]"
    exit 1
fi

root_dir=`readlink -f $1`
prod=$2

if [[ "$prod" != "mdd" && "$prod" != "smc" ]]; then
    echo "Error: second argument must be 'mdd' or 'smc'."
    exit 1
fi

# The symlinks below use targets RELATIVE to the link's own directory, never
# ${root_dir}. They are created on the build agent but resolved inside the build
# container, which bind-mounts the tree at /opt/Metadefender and has no
# /BuildAgent/work/<hash> path -- an absolute link is dangling there. The symptom is
# remote from the cause: build-smc2.sh's `cd $1/fs/data/updates` fails, and because it
# has no `set -e` the run continues and reports "smc-linux.deb: No such file" and
# "product package file ometadefender-smc*.deb not exists" instead.
#
# filesystem.squashfs is a HARD link, not a symlink: TeamCity's artifact zip stores a
# symlink as a symlink, so publishing fs/os/live/filesystem.squashfs shipped a 26-byte
# link and none of the squashfs it points to. A hard link is a regular file to every
# tool and costs no copy (same directory, same filesystem).

# Setup scripts directory for SMC build
scripts_dir=${root_dir}/scripts
prod_dir=${scripts_dir}/prod-scripts
smc_dir=${scripts_dir}/smc-scripts
mdd_dir=${scripts_dir}/drive-scripts

if [ "$prod" = "mdd" ]; then
    # setup prod-scripts
    echo "copy mdd scripts into prod-scripts"
    cp -a ${mdd_dir}/* ${prod_dir}/
    # setup prod_id
    echo "mdd" > ${root_dir}/fs/os/prod_id
    # setup squashfs file
    rm -f ${root_dir}/fs/os/live/filesystem.squashfs
    ln ${root_dir}/fs/os/live/filesystem-x86_64.squashfs ${root_dir}/fs/os/live/filesystem.squashfs
    # setup depends package
    rm -f ${root_dir}/fs/data/updates
    ln -s ../packages/mdd ${root_dir}/fs/data/updates
elif [ "$prod" = "smc" ]; then
    echo "copy smc scripts into prod-scripts"
    cp -a ${smc_dir}/* ${prod_dir}/
    # setup prod_id and opd_board file
    echo "smc" > ${root_dir}/fs/os/prod_id
    echo "a80r" > ${root_dir}/fs/os/opd_board
    # setup squashfs file
    rm -f ${root_dir}/fs/os/live/filesystem.squashfs
    ln ${root_dir}/fs/os/live/filesystem-arm64.squashfs ${root_dir}/fs/os/live/filesystem.squashfs
    # setup depends package
    #
    # FD-8079: whatever lands in fs/packages/smc MUST be the LEAN smc-linux.deb, never
    # one built with --opd-upgrade. make_dist.sh tars this directory into smc-pkg.tgz,
    # and smc-startup installs it from /os/current/pkg/fs/data/updates on the first boot
    # after an upgrade. A deb carrying its own OPD payload would find that payload in
    # /opt/smc-linux/opd-upgrade, trigger another upgrade from its postinst, and the
    # device would loop. The artifact dependency points at the first-pass build; keep it
    # that way.
    rm -f ${root_dir}/fs/data/updates
    ln -s ../packages/smc ${root_dir}/fs/data/updates
else
    echo "Error: second argument must be 'mdd' or 'smc'."
    exit 1
fi
