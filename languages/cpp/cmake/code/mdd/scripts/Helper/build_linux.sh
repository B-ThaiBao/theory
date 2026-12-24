#!/bin/bash
# install bitlocker driver
function install_dislocker() {
    bld_dir=$1
    pwd=`pwd`
    if [ -f /usr/local/bin/dislocker ] || [ -f /usr/bin/dislocker ]; then
        echo "dislocker installed already"
        return -1
    fi
    apt-get install -y libfuse-dev libmbedtls-dev ruby-dev
    echo installing bitlocker driver ...
    #cd /opt/Metadefender/mdd-drive-testing/dislocker
    #cd ../mdd-drive-testing/dislocker
    cd $bld_dir/mdd-drive-testing/dislocker
    cmake .
    echo make clean
    make clean
    make
    make install
    cd $pwd
}

# install paragon driver
function install_ufsd() {
    bld_dir=$1
    pwd=`pwd`
    if [ ! -f /usr/bin/fsutil ]; then
        # prepare fsutil in /usr/bin for mdd to call. This tool was provided by paragon
        cp $bld_dir/fs/os/live/inside-filesystem.squashfs/usr/bin/fsutil /usr/bin/
    fi
    #check if ufsd installed
    lsmod | grep ufsd > /dev/null
    if [ $? -eq 0 ]; then
        echo "ufsd driver installed already"
        return -1
    fi
    echo installing paragon driver ...
    #cd /opt/Metadefender/mdd-drive-testing/ufsd_driver
    cd $bld_dir/mdd-drive-testing/ufsd_driver
    # on tccloud I have to specify the kernel dir and LOCAL_BUILD
    #./configure --with-kb-dir=/usr/src/kernels/`uname -r` LOCAL_BUILD=""
    ./configure
    echo make clean
    make clean
    echo make driver
    make driver
    echo install driver
    make driver_install
    cd $pwd
}

# mount virtual disks
function mount_vmdks() {
    bld_dir=$1
    pwd=`pwd`
    #declare -a   nbd=( "/dev/nbd1"  "/dev/nbd3"    "/dev/nbd2"  )
    #declare -a  vmdk=( "Kanguru"    "bitlocker"    "filevault" )
    #declare -a   nbd=(                                          "/dev/nbd4")
    #declare -a  vmdk=(                                          "non_encrypted")
    declare -a   nbd=(  "/dev/nbd1"      "/dev/nbd3"         "/dev/nbd2"       "/dev/nbd4")
    declare -a  vmdk=(  "Kanguru.vmdk"   "bitlocker.vmdk"   "filevault.vmdk"  "non_encrypted.vmdk")

    echo "loading nbd driver ..."
    modprobe nbd

    # go to working dir
    #cd /opt/Metadefender/
    if [ ! -f /usr/local/bin/qemu-nbd ] || [ ! -f /usr/bin/qemu-nbd ]; then
        apt-get install -y qemu-utils
    fi
    for (( i=0; i<${#nbd[@]}; i++ ));
    do
        echo "disconecting ${nbd[$i]} ..."
        qemu-nbd -d "${nbd[$i]}"
        echo "connecting ${nbd[$i]} ..."
        echo qemu-nbd -c "${nbd[$i]}" $bld_dir/mdd-drive-testing/${vmdk[$i]} -f vmdk
        qemu-nbd -c "${nbd[$i]}" $bld_dir/mdd-drive-testing/${vmdk[$i]} -f vmdk
        echo "refresh partition table, might take long time"
        partprobe -s "${nbd[$i]}"
    done

    # NOTE: do not set TESTMOUNT=y because I removed some virtual disks, they will not be available for mounting
    TESTMOUNT=n
    if [ "${TESTMOUNT}" == "y" ]; then
        MOUNTTO=/media

        # quickly verify the bitlocker mounting
        mkdir $MOUNTTO/bitlocker_${vmdk[0]}
        mkdir $MOUNTTO/${vmdk[0]}
        echo dislocker -r -V ${nbd[0]}p2 -uNOthing0? -- -o nonempty $MOUNTTO/bitlocker_${vmdk[0]}
        dislocker -r -V ${nbd[0]}p2 -uNOthing0? -- -o nonempty $MOUNTTO/bitlocker_${vmdk[0]}
        echo mount -r -o loop $MOUNTTO/bitlocker_${vmdk[0]}/dislocker-file $MOUNTTO/${vmdk[0]}
        mount -r -o loop $MOUNTTO/bitlocker_${vmdk[0]}/dislocker-file $MOUNTTO/${vmdk[0]}
        ls $MOUNTTO/${vmdk[0]}

        # quickly verify the filevault mounting
        mkdir $MOUNTTO/${vmdk[1]}
        echo "list filevault"
        $bld_dir/fs/os/live/inside-filesystem.squashfs/usr/bin/fsutil fsinfo apfsinfo ${nbd[1]}p2
        echo mount filevault
        mount -t ufsd -o subvolumes,pass1=NOthing0? ${nbd[1]}p2 $MOUNTTO/${vmdk[1]}
        echo "ls $MOUNTTO/${vmdk[1]}"
        ls $MOUNTTO/${vmdk[1]}

        #unmount all
        echo "lsblk | grep $MOUNTTO"
        lsblk | grep $MOUNTTO
        echo "umount $MOUNTTO/*"
        umount $MOUNTTO/*
        echo "lsblk | grep $MOUNTTO"
        lsblk | grep $MOUNTTO
    cd $pwd
    fi
}

echo Building Metadefender for Linux...

if [ $# -eq 0 ]; then
    echo "No path to Metadefender source files provided. Using current directory..."
fi

unittest="unittest"
uitest="uitest"

qa_build=""
enable_optel=""
for i in "$@"
do
case $i in
    --build-dir=*)
        build_dir="${i#*=}"
    ;;

    --build-name=*)
        build_name="${i#*=}"
    ;;
    --test=*)
        test="${i#*=}"
    ;;
    --qa-build)
        qa_build="-DQA_BUILD:BOOL=ON"
    ;;
    --optel)
        enable_optel="1"
    ;;
    --unittest) # TODO: remove this case, just keep for compitable with step 5 on tccloud if forgot to change it
        test=$unittest
    ;;
    *)
        # unknown option
    ;;
esac
done

if [ "$build_dir" == "" ]; then
        path="."
else
        path="$build_dir"
fi

if [ "$build_name" == "" ]; then
        build="$path/build"
else
        build="$path/$build_name"
fi

arch=$(uname -m)
if [ "$arch" == "x86_64" ]; then
    arch="x64"
elif [ "$arch" == "i*86" ]; then
    arch="x86"
fi

# OPTEL (OpenTelemetry) build: enable MDD_ENABLE_OPTEL and wire the vcpkg toolchain
# so opentelemetry-cpp is auto-installed from the SDK's vcpkg manifest. Opt-in via
# --optel; default builds are unaffected. Requires VCPKG_ROOT (defaults to ~/vcpkg).
optel_flags=""
if [ "$enable_optel" == "1" ]; then
    VCPKG_ROOT="${VCPKG_ROOT:-$HOME/vcpkg}"
    vcpkg_toolchain="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake"
    if [ ! -f "$vcpkg_toolchain" ]; then
        echo "ERROR: --optel needs vcpkg, but no toolchain at $vcpkg_toolchain"
        echo "       Set VCPKG_ROOT to a vcpkg checkout (opentelemetry-cpp is pulled via the SDK manifest)."
        exit 2
    fi
    # Fast path (CI image): opentelemetry-cpp is already installed in the vcpkg tree
    # (baked in by setup_build_env.sh), so build in classic mode and let find_package
    # consume it directly -- no per-build grpc/otel compile. Dev fallback: manifest
    # mode auto-installs it from the SDK manifest on first build.
    if [ -d "$VCPKG_ROOT/installed/x64-linux/share/opentelemetry-cpp" ]; then
        optel_flags="-DMDD_ENABLE_OPTEL:BOOL=ON -DCMAKE_TOOLCHAIN_FILE=$vcpkg_toolchain -DVCPKG_MANIFEST_MODE=OFF"
        echo "OPTEL enabled: using prebuilt opentelemetry-cpp at $VCPKG_ROOT/installed/x64-linux"
    else
        sdk_manifest_dir="$(cd "$path" && pwd)/mdd-drive-optel-cpp/optel-collector-cpp"
        optel_flags="-DMDD_ENABLE_OPTEL:BOOL=ON -DCMAKE_TOOLCHAIN_FILE=$vcpkg_toolchain -DVCPKG_MANIFEST_DIR=$sdk_manifest_dir -DVCPKG_MANIFEST_MODE=ON"
        echo "OPTEL enabled (manifest mode, will auto-install): manifest=$sdk_manifest_dir"
    fi
fi

mkdir -p "$build"
cd "$build"
if [ "${test}" == $unittest ]; then
    cmake -DARCH="$arch" -DMDD_TEST:BOOL=ON -DCPPCHECK_EXE:BOOL=ON $qa_build $optel_flags ..
else
    cmake -DARCH="$arch" $qa_build $optel_flags ..
fi
if [ $? -ne 0 ]; then
    echo "CMake failed to create Makefile"
    exit 2
fi

# ssh connection might cause hanging (waiting for confirmation yes/no) for first connection to some host
if [ "${test}" == $uitest ]; then
    sed -i '/StrictHostKeyChecking/d' /etc/ssh/ssh_config
    echo "    StrictHostKeyChecking no" >> /etc/ssh/ssh_config
fi
make -j 8
if [ $? -ne 0 ]; then
    echo "Failed to build Metadefender"
    exit 3
fi

echo Build Metadefender success

# execute test
echo "execute tests for mdd"
test_failed=0
case "${test}" in
    "${unittest}")
        # always remove backup files during building unittest, but not exit if backup file not existing
        make remove_backup
        make mdd_ut
        if [ $? -ne 0 ]; then
            echo "Failed to execute ${unittest}"
            test_failed=1
        fi
        make mdd_cppcheck
        if [ $? -ne 0 ]; then
            echo "Failed to execute mdd_cppcheck"
            test_failed=1
        fi
        #make mdd_valgrind
        #if [ $? -ne 0 ]; then
        #    echo "Failed to execute mdd_valgrind"
        #    test_failed=1
        #fi
        if [ "${test_failed}" -eq 1 ]; then
            echo "Failed to execute test. Stopped"
            exit 3
        fi
        exit 0
    ;;

    "${uitest}")
        make -j 8 npm
        if [ $? -ne 0 ]; then
            echo "Failed to build npm"
            exit 3
        fi
        BUILD_DIR=$path
        install_ufsd $BUILD_DIR
        install_dislocker $BUILD_DIR
        apt-get install cryptsetup enscript -y

        # install dependencies for mdcore
        apt-get install lib32gcc1 -y
        apt-get install -f -y
        apt-get install lib32stdc++6
        # umount mounted usbs
        umount /media/Disk*
        # mount testdata virtual disks
        mount_vmdks $BUILD_DIR
        # prepare things for mdd to install mdcore and call mdd-init.sh, find_root_drive.sh
        mkdir -p /os/prod-scripts/
        mkdir -p /data/mdcore/
        mkdir -p /etc/ometascan/
        mkdir -p /etc/opswat/
        mkdir -p /data/license # to have mdd to create the license.yml under this location
        cp $BUILD_DIR/scripts/prod-scripts/ometascan.ini /os/prod-scripts
        cp $BUILD_DIR/scripts/prod-scripts/ometascan.conf /os/prod-scripts
        cp $BUILD_DIR/scripts/prod-scripts/mdd-init.sh /os/prod-scripts/
        cp $BUILD_DIR/scripts/prod-scripts/find_root_drive.sh  /os/prod-scripts/
        chmod +x /os/prod-scripts/mdd-init.sh
        mkdir -p /data/mdcore/
        cp $BUILD_DIR/fs/data/mdcore/*.deb /data/mdcore/
        cd Release
        ./mdd&
        sleep 10s
        cd ..
        cd $BUILD_DIR/mdd-drive-ui
        rm -rf node_modules
        npm install
        npm install --save-dev spectron
        npm install mocha chai chai-as-promised
        npm test
        echo done
        # clean for next run
        killall mdd
        rm -rf /os/prod-scripts/
        rm -rf /data/mdcore/
        rm -rf /etc/ometascan/
        rm -rf /etc/opswat/
        rm -rf /data/license
        rm -f /etc/opswat/ometascan.ini
        exit 0
        ;;
    *)
        # unknown option
    ;;
esac

make -j 8 localization
if [ $? -ne 0 ]; then
    echo "Failed to build Metadefender"
    exit 3
fi

make -j 8 npm
if [ $? -ne 0 ]; then
    echo "Failed to build Metadefender"
    exit 3
fi

make -j 8 vpack
if [ $? -ne 0 ]; then
    echo "Failed to build Metadefender"
    exit 3
fi

echo Build Metadefender UI success

echo Creating DEB/RPM packages...

cd Release

cpack -G DEB .
if [ $? -ne 0 ]; then
    echo "Failed to create DEB/RPM packges"
    exit 4
fi

echo DEB/RPM packages created sucessfully
