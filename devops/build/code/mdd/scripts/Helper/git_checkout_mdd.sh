#!/bin/bash

set -eE

clean_up () {
ARG=$?
echo exit code $ARG
echo restoring git config
cp ~/.gitconfig.backup ~/.gitconfig
exit $ARG
}
trap clean_up EXIT

# make backup for exit trap
cp ~/.gitconfig ~/.gitconfig.backup

git config --global filter.lfs.process "git-lfs filter-process --skip"
git config --global filter.lfs.smudge "git-lfs smudge --skip %f"
git config --global lfs.concurrenttransfers "6"

git submodule update --init --recursive mdd-hwid
git submodule update --init mdd-drive-backend fs mdd-drive-ui mdd-windows xplat mdd-drive-lcd mdd-drive-smc
# FD-6708 | OPTEL telemetry: the umbrella add_subdirectory()s the optel SDK only when
# building --optel (MDD_ENABLE_OPTEL=ON). --recursive pulls mdd-drive-optel-cpp and its
# nested optel-collector-cpp (no LFS, no deeper submodules). Best-effort: a non-optel
# build never references this source, so a fetch failure here must NOT abort checkout
# (script runs under 'set -eE'). --optel builds surface a clear error later if missing.
git submodule update --init --recursive mdd-drive-optel-cpp \
    || echo "WARNING: optel submodule checkout failed; only needed for --optel builds, continuing"
git -C mdd-drive-smc submodule update --init --recursive
cd xplat
git submodule update --init 3rdparty
cd 3rdparty
git submodule update --init json11 rapidjson SQLiteCpp Simple-WebSocket-Server yaml-cpp Simple-Web-Server zlib CxxUrl

cd ../../fs
# FD-8173 | The fs paths whose LFS content the build packs, as git tracks them. setup-build-env.sh later
# links data/updates to packages/mdd, but an LFS include never follows that link: "data" alone left the
# File Type and Archive engines and every OS dependency deb as pointers, and the drive installed no engine.
bash ../scripts/Helper/git_lfs_materialize.sh oesis data os docker packages
cd ..

echo done
