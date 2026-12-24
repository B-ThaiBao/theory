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
# Propagate the container's exit code. Without this the script announced success and
# exited 0 whatever happened inside, so TeamCity stayed green through a failed mknod,
# a failed losetup and a refused make_disk.sh - shipping a 6 GB image of zeros.
#
# $? is captured on its own line, NOT as `if ! docker run ...; then rc=$?`. In that form
# $? is the status of the negated command list, which is 0 exactly when the branch is
# taken -- so a failed build printed "Build Creators FAILED (exit 0)" and then ran
# `exit 0`, and TeamCity reported "Process exited with code 0" and stayed green.
docker run -v ${path}:/opt/Metadefender -v /dev:/dev --privileged opswat-ubuntu:22.04 /opt/Metadefender/assemble/docker_images/make-creators/build-smc2.sh /opt/Metadefender
rc=$?
if [ ${rc} -ne 0 ]; then
    echo "Build Creators FAILED (exit ${rc})"
    exit ${rc}
fi

echo Build Creators successfully!

exit 0
