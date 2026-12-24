#!/bin/bash

echo Make Creators inside docker!

for i in "$@"
do
case $i in
    --build-dir=*)
        docker_dir="${i#*=}"
    ;;

    --test=*)
        test="${i#*=}"
    ;;
    --unittest) # TODO: remove this case, just keep for compitable with step 5 on tccloud if forgot to change it
        test="unittest"
    ;;
    *)
        # unknown option
    ;;
esac
done

if [ "${docker_dir}" == "" ]; then
    path=$(readlink -e ../..)
    echo "No path to docker file provided. Using $path directory..."
else
    path=$(readlink -e "${docker_dir}")
fi

echo "Current path in docker_make_creator.sh is" ${path}
# FD-8173: propagate the container's exit code (as docker_make_smc2.sh does), so a build that
# refused to pack Git LFS pointers fails the TeamCity step instead of reporting success.
docker run -v ${path}:/opt/Metadefender -v /dev:/dev --privileged opswat-ubuntu:22.04 /opt/Metadefender/assemble/docker_images/make-creators/build-creators.sh /opt/Metadefender
rc=$?
if [ ${rc} -ne 0 ]; then
    echo "Build Creators FAILED (exit ${rc})"
    exit ${rc}
fi

echo Build Creators successfully!

exit 0
