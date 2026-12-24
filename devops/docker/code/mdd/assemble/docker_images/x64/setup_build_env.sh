#! /bin/sh
#

apt-get update
apt-get install -y --no-install-recommends apt-utils
apt-get install -y --no-install-recommends curl apt-transport-https ca-certificates gpg wget software-properties-common gnupg

if [ ! -f /.dockerenv ]; then # in dev env
	for pkg in docker.io docker-doc docker-compose docker-compose-v2 podman-docker containerd runc; do
		apt-get remove $pkg;
	done

	# Add Docker's official GPG key:
	sudo apt-get update
	sudo apt-get install ca-certificates curl
	sudo install -m 0755 -d /etc/apt/keyrings
	sudo curl -fsSL https://download.docker.com/linux/ubuntu/gpg -o /etc/apt/keyrings/docker.asc
	sudo chmod a+r /etc/apt/keyrings/docker.asc

	# Add the repository to Apt sources:
	echo \
	"deb [arch=$(dpkg --print-architecture) signed-by=/etc/apt/keyrings/docker.asc] https://download.docker.com/linux/ubuntu \
	$(. /etc/os-release && echo "$VERSION_CODENAME") stable" | \
	sudo tee /etc/apt/sources.list.d/docker.list > /dev/null
	sudo apt-get update

	sudo apt-get install -y docker-ce docker-ce-cli containerd.io docker-buildx-plugin docker-compose-plugin

    apt-get install -y git git-lfs code
    git lfs install

    usermod -aG docker $USER

    mv ${HOME}/.gdbinit ${HOME}/.gdbinit.old &> /dev/null || true
    cat << EOF > ${HOME}/.gdbinit
python
from os.path import expanduser
home = expanduser("~")
import sys
sys.path.insert(0, f'{home}/.gdb-printers/python')
from libstdcxx.v6.printers import register_libstdcxx_printers
register_libstdcxx_printers(None)
end
EOF
    chown $SUDO_UID ${HOME}/.gdbinit
fi

test -f /usr/share/doc/kitware-archive-keyring/copyright ||
wget -O - https://apt.kitware.com/keys/kitware-archive-latest.asc 2>/dev/null | gpg --dearmor - | sudo tee /usr/share/keyrings/kitware-archive-keyring.gpg >/dev/null
# For Ubuntu Jammy Jellyfish (22.04):
echo 'deb [signed-by=/usr/share/keyrings/kitware-archive-keyring.gpg] https://apt.kitware.com/ubuntu/ jammy main' | sudo tee /etc/apt/sources.list.d/kitware.list >/dev/null
sudo apt-get update

test -f /usr/share/doc/kitware-archive-keyring/copyright ||
sudo rm /usr/share/keyrings/kitware-archive-keyring.gpg

sudo apt-get install kitware-archive-keyring

# For Ubuntu Jammy Jellyfish (22.04):

echo 'deb [signed-by=/usr/share/keyrings/kitware-archive-keyring.gpg] https://apt.kitware.com/ubuntu/ jammy-rc main' | sudo tee -a /etc/apt/sources.list.d/kitware.list >/dev/null
sudo apt-get update

curl -sL https://deb.nodesource.com/setup_22.x | bash -
apt-get update  # node setup does an update but just in case

apt-get install -y --no-install-recommends sysstat screen tmux jq awscli pigz fdisk lsof vim make python-is-python3 dpkg file \
libsqlite3-dev rpm cmake gcc g++ libz-dev libcurl4-openssl-dev libssl-dev libasio-dev libboost-all-dev \
nodejs uuid-dev libhpdf-dev grub-efi-amd64 grub-efi-amd64-signed shim shim-signed \
mokutil cppcheck valgrind libgtest-dev build-essential libc6-dev \
libssl-dev zlib1g-dev libcurl4-openssl-dev libsqlite3-dev uuid-dev \
libhpdf-dev libboost-all-dev libasio-dev

git zip unzip tar pkg-config ninja-build autoconf automake autoconf-archive libtool bison flex # FD-6708 | vcpkg/opentelemetry-cpp build prereqs

# Install required dependencies for ometascan.deb
sudo apt-get install -y libsasl2-2 python2.7 python2.7-dev libtinfo5 lib32stdc++6 libgdiplus
sudo curl -O http://http.us.debian.org/debian/pool/main/o/openldap/libldap-2.4-2_2.4.47+dfsg-3+deb10u7_amd64.deb

sudo apt install -y ttf-mscorefonts-installer

wget http://archive.ubuntu.com/ubuntu/pool/main/o/openssl/libssl1.1_1.1.0g-2ubuntu4_amd64.deb
sudo dpkg -i libssl1.1_1.1.0g-2ubuntu4_amd64.deb

sudo dpkg -i ./libldap-2.4-2_2.4.47+dfsg-3+deb10u7_amd64.deb
sudo rm libldap-2.4-2_2.4.47+dfsg-3+deb10u7_amd64.deb

if [ -f /.dockerenv ]; then # docker env
    apt-get upgrade -y
    rm -rf /var/lib/apt/lists/*

    # Compile gtest
    cd /usr/src/gtest
    cmake .
    make
    cp *.a /usr/lib
    mkdir -p /usr/local/lib/gtest
    ln -s /usr/lib/libgtest.a /usr/local/lib/gtest/libgtest.a
    ln -s /usr/lib/libgtest_main.a /usr/local/lib/gtest/libgtest_main.a

    # FD-6708 | Bootstrap vcpkg for OPTEL (OpenTelemetry) builds.
    # VCPKG_ROOT is exported in the Dockerfile (defaults to /opt/vcpkg here).
    VCPKG_ROOT="${VCPKG_ROOT:-/opt/vcpkg}"
    if [ ! -x "$VCPKG_ROOT/vcpkg" ]; then
        git clone --depth 1 https://github.com/microsoft/vcpkg "$VCPKG_ROOT"
        "$VCPKG_ROOT/bootstrap-vcpkg.sh" -disableMetrics
    fi

    # FD-6708 | Release-only build. vcpkg builds BOTH x64-linux-dbg and
    # x64-linux-rel by default, which ~doubles build time and image size. There is
    # no env var for this, so provide an overlay triplet that mirrors the built-in
    # x64-linux and adds VCPKG_BUILD_TYPE release. Keeping the triplet NAME x64-linux
    # leaves the install path as installed/x64-linux, so build_linux.sh's --optel
    # fast-path check (.../installed/x64-linux/share/opentelemetry-cpp) is unchanged.
    overlay_triplets="$VCPKG_ROOT/opswat-triplets"
    mkdir -p "$overlay_triplets"
    cat > "$overlay_triplets/x64-linux.cmake" <<'TRIPLET'
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)
set(VCPKG_CMAKE_SYSTEM_NAME Linux)
set(VCPKG_BUILD_TYPE release)
TRIPLET

    # FD-6708 | Pre-build opentelemetry-cpp into the image so per-build mdd --optel
    # runs find_package against this prebuilt tree and SKIPS the slow grpc/otel
    # compile. The heavy build happens ONCE here at image-build time; TeamCity
    # builds then only compile the small optel wrapper + mdd itself.
    # Features must match mdd-drive-optel-cpp/optel-collector-cpp/vcpkg.json.
    # --clean-after-build drops buildtrees/downloads to keep the image small.
    "$VCPKG_ROOT/vcpkg" install "opentelemetry-cpp[otlp-http,otlp-grpc]" \
        --triplet=x64-linux --overlay-triplets="$overlay_triplets" --clean-after-build
fi
