#!/bin/bash

echo Building Metadefender squashfs with docker...


if [ $# -eq 0 ]; then
	path=$(readlink -e ../..)
    echo "No path to docker file provided. Using $path directory..."
else
	path=$(readlink -e $@)
fi

docker run --privileged -v ${path}:/opt/Metadefender  opswat-ubuntu:18.04 /opt/Metadefender/assemble/docker_images/x64/run_in_docker_make_squash.sh

if [ $? -ne 0 ]; then
    echo "Failed to build"
    exit 2
fi

echo Build Metadefender squashfs

exit 0
