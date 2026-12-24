#!/bin/bash
set -eE
trap 'echo ERR: in $0 on line $LINENO' ERR
# Create swapfile according to this link: https://linuxize.com/post/how-to-add-swap-space-on-ubuntu-18-04/
swap_size=$1
swap_file=$2

if [ "$#" -ne 2 ]; then
    echo "Usage: $0 2G /os/swapfile"
    exit 1
fi

if ! swapon "$swap_file" ; then
    fallocate -l "$swap_size" "$swap_file"
    chmod 600 "$swap_file"
    mkswap "$swap_file"
    swapon "$swap_file"
fi
