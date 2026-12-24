#!/bin/bash

echo Building docker images...

if [ $# -eq 0 ]; then
    echo "No path to docker image files provided. Using current directory..."
fi

if [ -z "$@" ]; then
	path="."
else
	path="$@"
fi

if [ ! -f $path'/x64/Dockerfile' ]; then
	echo "Docker x64 image file does not exist!"
	exit 1
fi

docker build -t "opswat-ubuntu:22.04" $path'/x64'
if [ $? -ne 0 ]; then
    echo "Failed to build docker image for Ubuntu 22.04 x64"
    exit 2
fi

echo "Exporting Docker Ubuntu 22.04 x64"
docker save "opswat-ubuntu:22.04" | gzip -c > $path'/../../fs/docker/x64-opswat-ubuntu.tar.gz'
if [ $? -ne 0 ]; then
    echo "Failed to save docker image to tarball for Ubuntu 22.04 x64"
    exit 2
fi

echo "Done creating docker"

exit 0
