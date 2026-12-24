#!/bin/bash

echo Building Metadefender with docker...

qa_build=""
optel=""
for i in "$@"
do
case $i in
    --build-dir=*)
        docker_dir="${i#*=}"
    ;;

    --test=*)
        test="${i#*=}"
    ;;
    --qa-build)
        qa_build="--qa-build"
    ;;
    --optel)
        optel="--optel"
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

docker run -v ${path}:/opt/Metadefender  opswat-ubuntu:22.04 /opt/Metadefender/assemble/docker_images/x64/run_in_docker.sh --test="${test}" ${qa_build} ${optel}

if [ $? -ne 0 ]; then
    echo "Failed to build"
    exit 2
fi

echo Build Metadefender x64 success

exit 0
