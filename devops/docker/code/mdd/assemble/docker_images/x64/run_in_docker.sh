#! /bin/bash
#

cd /opt/Metadefender
USER_GID=`ls -lnd . | cut -f4 -d' '`
USER_UID=`ls -lnd . | cut -f3 -d' '`


#if [ "$(id -u)" = "0" ]; then
#	chown -R ${USER_UID} /opt/Metadefender/build-x64 2> /dev/null
#	chown -R ${USER_UID} /opt/Metadefender/mdd-drive-ui/build 2> /dev/null
#	chown -R ${USER_UID} /opt/Metadefender/mdd-drive-ui/node_modules 2> /dev/null
#	chown -R ${USER_UID} /opt/Metadefender/mdd-drive-ui/ui-linux-x64 2> /dev/null
#	chgrp -R ${USER_GID} /opt/Metadefender/build-x64 2> /dev/null
#	chgrp -R ${USER_GID} /opt/Metadefender/mdd-drive-ui/build 2> /dev/null
#	chgrp -R ${USER_GID} /opt/Metadefender/mdd-drive-ui/node_modules 2> /dev/null
#	chgrp -R ${USER_GID} /opt/Metadefender/mdd-drive-ui/ui-linux-x64 2> /dev/null
#	usermod -u ${USER_UID} builder
#	groupmod -g ${USER_GID} builder
#	su builder -ls $0 $*
#	exit
#fi

qa_build=""
optel=""
for i in "$@"
do
case $i in
    --test=*)
        test="${i#*=}"
    ;;
    --qa-build)
        qa_build="--qa-build"
    ;;
    --optel)
        optel="--optel"
    ;;
    *)
        # unknown option
    ;;
esac
done
chown 1001:1001 -R /root
/opt/Metadefender/scripts/Helper/build_linux.sh --build-dir=. --build-name=build-x64 --test="${test}" ${qa_build} ${optel}
