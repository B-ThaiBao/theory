#!/bin/bash

echo Loading docker images...

if [ $# -eq 0 ]; then
    echo "No path to docker image files provided. Using current directory..."
fi

if [ -z "$@" ]; then
	path="."
else
	path="$@"
fi

if [ ! -f $path'/x64-opswat-ubuntu.tar.gz' ]; then
	echo "Docker x64 tarball file does not exist!"
	exit 1
fi

docker load < $path'/x64-opswat-ubuntu.tar.gz'
if [ $? -ne 0 ]; then
    echo "Failed to load docker image to tarball for Ubuntu 18.04 x64"
    exit 2
fi


exit 0
