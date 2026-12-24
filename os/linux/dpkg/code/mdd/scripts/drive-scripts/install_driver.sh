#! /bin/bash
set -eE
trap 'echo ERR: in $0 on line $LINENO' ERR

DIR=/opt/ometadefender-drive/dependencies
if [ -d "$DIR" ];
then
    echo "$DIR directory exists."
    dpkg -i --refuse-downgrade --skip-same-version /opt/ometadefender-drive/dependencies/*.deb
else
	echo "$DIR directory does not exist."
fi
