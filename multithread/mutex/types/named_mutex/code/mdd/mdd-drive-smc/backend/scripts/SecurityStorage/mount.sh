#! /bin/bash

option=$1
devNode=$2
mountPoint=$3

# FD-8274: under the lock smc_otg_start.sh holds while it checks and binds a security-storage gadget (SS_STORAGE_LOCK
# in common.sh), so this mount never lands between such a check and its bind. It does not refuse a mount of a device
# already bound.
# flock(1) holds the lock in a process of its own until mount returns, so a kill of this script mid-mount does not let
# a bind in before the mount lands (a killed bash leaves its child running). -o closes the lock's fd for mount, so the
# ntfs-3g daemon it leaves does not keep the lock for as long as the partition is mounted. Not exec'd: flock must outlive
# this script, not be it. 32 (mount's "failure") when the lock is not free within 30s.
flock -w 30 -o -E 32 "${SS_STORAGE_LOCK:-/run/lock/smc-ss-storage.lock}" mount ${option} ${devNode} ${mountPoint}
