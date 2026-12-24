#!/bin/bash

MDD_VERSION=$1

# need to set sha256 and version in yml
# Replace sha256 field in mdd-pkg.yml file
echo "Before replacing sha256"
cat ./fs/dist/mdd-pkg.yml
sha=`sha256sum ./fs/dist/mdd-pkg.tgz | awk '{ print $1}'`
echo "Sha256" $sha
sha_to_replace=`awk '/sha256/ {print $2}' ./fs/dist/mdd-pkg.yml`
sed -i "s/${sha_to_replace}/${sha}/g" ./fs/dist/mdd-pkg.yml
echo "After replacing sha256"
cat ./fs/dist/mdd-pkg.yml

# Replace version field in mdd-pkg.yml file
echo "Before replacing version"
cat ./fs/dist/mdd-pkg.yml
echo "Current version" $MDD_VERSION
version_to_replace=`awk '/version/ {print $2}' ./fs/dist/mdd-pkg.yml`
sed -i "s/${version_to_replace}/${MDD_VERSION}/g" ./fs/dist/mdd-pkg.yml
echo "After replacing version"
cat ./fs/dist/mdd-pkg.yml

# FD-7085 | Provide package metadata to CM10. Insert size (bytes of the .tgz) and
# release_date (build epoch) into the files[] item, at the same level as version.
# These fields live INSIDE the signed first document, so sign_aws.sh must sign
# enough lines to cover them -- keep its `head -n N` in sync with this layout.
size=$(stat -c %s ./fs/dist/mdd-pkg.tgz)
release_date=$(date +%s)
echo "Size(bytes) $size ReleaseDate(epoch) $release_date"
if grep -qE '^[[:space:]]*size:' ./fs/dist/mdd-pkg.yml; then
    # already present (re-run) -> refresh the values in place
    sed -i "s|^\(    size:\).*|\1 ${size}|" ./fs/dist/mdd-pkg.yml
    sed -i "s|^\(    release_date:\).*|\1 ${release_date}|" ./fs/dist/mdd-pkg.yml
else
    sed -i "s|^\(    sha256: .*\)$|\1\n    size: ${size}\n    release_date: ${release_date}|" ./fs/dist/mdd-pkg.yml
fi
echo "After inserting size + release_date"
cat ./fs/dist/mdd-pkg.yml
