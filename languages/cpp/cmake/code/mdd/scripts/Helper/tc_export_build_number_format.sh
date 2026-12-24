#! /bin/bash

echo Export TC Build Number Formats...

TC_MAJ_VERSION=$1
TC_MIN_VERSION=$2
TC_MAJ_PATCH=$3
TC_MIN_PATCH=$4

# Validate input
[  -z "$TC_MAJ_VERSION" ] && echo "Major version is not set!"
[  -z "$TC_MIN_VERSION" ] && echo "Minor version is not set!"
[  -z "$TC_MAJ_PATCH" ] && echo "Major patch is not set!"
[  -z "$TC_MIN_PATCH" ] && echo "Minor patch is not set!"

CMakeListPath="CMakeLists.txt"

# Major and minor version
SOURCE_MAJ_VERSION='set(CPACK_PACKAGE_VERSION_MAJOR "3")'
DEST_MAJ_VERSION="set(CPACK_PACKAGE_VERSION_MAJOR \""${TC_MAJ_VERSION}"\")"

SOURCE_MIN_VERSION='set(CPACK_PACKAGE_VERSION_MINOR "0")'
DEST_MIN_VERSION="set(CPACK_PACKAGE_VERSION_MINOR \""${TC_MIN_VERSION}"\")"

# Major and minor patch
SOURCE_MAJ_MIN_PATCH='set(CPACK_PACKAGE_VERSION_PATCH "0")'
DEST_MAJ_MIN_PATCH="set(CPACK_PACKAGE_VERSION_PATCH "${TC_MAJ_PATCH}"."${TC_MIN_PATCH}")"

sed -i -e "s/${SOURCE_MAJ_VERSION}/${DEST_MAJ_VERSION}/g" $CMakeListPath
sed -i -e "s/${SOURCE_MIN_VERSION}/${DEST_MIN_VERSION}/g" $CMakeListPath
sed -i -e "s/${SOURCE_MAJ_MIN_PATCH}/${DEST_MAJ_MIN_PATCH}/g" $CMakeListPath

if [ $? -eq 0 ]
then
  echo "Export TC Build Counter successfully!"
else
  echo "Could not export TC Build Counter!" >&2
fi

exit 0
