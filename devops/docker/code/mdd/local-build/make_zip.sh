#!/bin/bash
#
# Build MetaDefender Drive locally and package mdd-drive.zip -- the artifact make_disk.sh consumes.
#
# Mirrors the TeamCity "MDDriveBuild For QA - Lite" config:
#   1. stamp the package version into CMakeLists.txt (tc_export_build_number_format.sh)
#   2. build the product .deb in opswat-ubuntu:22.04 (docker_build_linux.sh --qa-build)
#   3. regenerate scripts/prod-scripts/mdd.manifest and SIGN it -- without a valid
#      signature the drive halts at boot, see scripts/opd-scripts/opd-start-mount.sh
#      inside the squashfs: verify-manifest ... || halt_and_show_message
#   4. lay the result out as a ready-to-flash tree (--zip also packs the TeamCity artifact)
#
# Flash the result:
#   cd build-dist/mdd-drive/scripts && sudo ./make_disk.sh /dev/sdX
#
# Run as a normal user; docker is escalated with sudo only if the socket is unreachable.

set -eEuo pipefail
trap 'echo "ERR: in $0 on line $LINENO" >&2' ERR

readonly SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
readonly ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
readonly DOCKER_IMAGE="opswat-ubuntu:22.04"
readonly DOCKER_IMAGE_TARBALL="${ROOT_DIR}/fs/docker/x64-opswat-ubuntu.tar.gz"
readonly CMAKELISTS="${ROOT_DIR}/CMakeLists.txt"
readonly SQUASHFS="${ROOT_DIR}/fs/os/live/filesystem.squashfs"
readonly PRODUCT_DEB_GLOB="ometadefender-drive-*-Linux.deb"
readonly AWS_MANIFEST_SECRET="<redacted>"
readonly UI_DIR="${ROOT_DIR}/mdd-drive-ui"
# 'make localization' runs mdd-translate-generator/generate_all.sh, which regenerates every
# file below from language.json. The committed output is stale (FD-7218 added SELECT_ALL to
# language.json without committing the regenerated files), so each build dirties 23 files in
# the UI submodule. TeamCity never notices -- it uses cleanCheckout. We snapshot and roll back.
readonly L10N_PATHS=(mdd-translate-generator/languages src/react-translations)
readonly OUT_DIR="${ROOT_DIR}/build-dist"   # build*/ is gitignored, so nothing dirties a submodule
readonly DEFAULT_OUTPUT="${OUT_DIR}/mdd-drive.zip"
# Remembers the version prefix and the last build number handed out. Lives under build-dist/
# so .gitignore already covers it -- this is per-machine state, not something to share.
readonly STATE_FILE="${OUT_DIR}/build-number"
readonly TREE_DIR="${OUT_DIR}/mdd-drive"   # unpacked payload tree: run make_disk.sh from TREE_DIR/scripts

# fs/data subtrees the TeamCity artifactRules ship. Note what is NOT here: the OS
# dependency .deb files and fs/data/updates/filetype_7z -- both are already packaged
# inside the product .deb (see the install(DIRECTORY ...) rules in CMakeLists.txt).
# Shipping them would also break mdd-startup, which installs
# "$(ls -v /data/updates/*.deb | tail -n 1)" -- with the OS debs present that resolves
# to zfs-zed, not to MDD.
readonly FS_DATA_REQUIRED=(mdcore tools configuration settings opswat-support)
readonly FS_DATA_OPTIONAL=(license)   # present on the CI agent, usually absent locally

build_mode="docker"
build_name=""
qa_build="--qa-build"
optel=""
sign_mode="none"
version=""
output="${DEFAULT_OUTPUT}"
want_zip=0
skip_build=0
prod_scripts_from=""

docker_cli=()
product_deb=""
manifest_verified=1   # 0 once the staged tree is known not to pass the boot check
repo_backups=()   # "backup|original" pairs, rolled back by restore_repo_files on exit
l10n_snapshot=""

log() {
    echo "==> $*"
}

warn() {
    echo "WARNING: $*" >&2
}

die() {
    echo "ERROR: $*" >&2
    exit 1
}

usage() {
    cat <<EOF
Usage: $0 [options]

Build options:
  --docker              Build the .deb in ${DOCKER_IMAGE} (default, same as CI).
  --native              Build on this host instead. Only correct on Ubuntu 22.04.
  --skip-build          Reuse the .deb already staged in fs/data/updates/, build nothing.
  (no flag)             The version comes from build-dist/build-number:

                            prefix=4.4.9
                            build=10001

                        Each build reads prefix, uses build + 1, and writes it back. The
                        first run has no file, so it asks for both values once (it suggests a
                        prefix from the branch or the origin/v* line, and a build number from
                        the newest package on disk) and creates the file.
  --version=A.B.C.D     Override for one run. Does not touch build-dist/build-number.

                        Why it matters: mdd-startup installs with
                        'dpkg -i --refuse-downgrade', so a version that does not go up is
                        silently skipped and you end up testing old code.
  --no-qa               Drop -DQA_BUILD=ON (plain release image).
  --optel               Add --optel. QA Lite does NOT use it; the non-Lite QA config does.

-DQA_BUILD=ON is the whole QA configuration: the package it builds carries the QA-only
behaviour (right mouse button, OpenSSH, UI DevTools, Ctrl+Alt+T terminal). Nothing here patches
prod-scripts or the UI.

Signing (the manifest MUST verify or the drive halts at boot with "verify product files
failed" -- see opd-start-mount.sh inside the squashfs):
  --sign=none           Default. Ship whatever manifest the staged prod-scripts carries --
                        the one committed in git, which is unsigned. The tree then fails the
                        verify step, so the staged make_disk.sh installs the boot bypass and
                        the drive boots anyway. No credentials needed.
  --sign=aws            Regenerate the manifest and sign it with the release key, exactly
                        like TeamCity step 9. Needs AWS creds with access to secret
                        '${AWS_MANIFEST_SECRET}' plus AWS_DEFAULT_REGION. The only way to get
                        an image that passes the boot check for real.

  --sign=dev is gone: verify-manifest checks mdd.yml against an obfuscated public key
  compiled into the binary (GetOPDSignPublicKey), and the 2022 key pair in
  scripts/Helper/mdd-dev-keys.tar.gz is no longer accepted by it.

  --prod-scripts-from=PATH
                        Take scripts/prod-scripts -- including its already-signed
                        mdd.manifest -- from PATH (an unpacked official mdd-drive.zip, or
                        /os/current/prod-scripts off a drive that boots). Implies
                        --sign=none, since that manifest is genuinely signed.

  The manifest only covers os/prod-scripts/* -- swapping in your own .deb never invalidates
  it, which is what makes the borrowed-signature modes usable for backend/UI iteration.

Other:
  --zip                 Also produce mdd-drive.zip, the shape TeamCity publishes. Only
                        needed for handing the build to someone else -- make_disk.sh runs
                        straight out of the tree.
  --output=PATH         Zip destination, implies --zip. Default: ${DEFAULT_OUTPUT}
  -h, --help            Show this help.
EOF
}

parse_args() {
    local arg
    for arg in "$@"; do
        case "$arg" in
            --docker)      build_mode="docker" ;;
            --native)      build_mode="native" ;;
            --skip-build)  skip_build=1 ;;
            --no-qa)       qa_build="" ;;
            --optel)       optel="--optel" ;;
            --sign=*)      sign_mode="${arg#*=}" ;;
            --prod-scripts-from=*) prod_scripts_from="$(expand_tilde "${arg#*=}")" ;;
            --version=*)   version="${arg#*=}" ;;
            --zip)         want_zip=1 ;;
            --output=*)    output="$(expand_tilde "${arg#*=}")"; want_zip=1 ;;
            -h|--help)     usage; exit 0 ;;
            *)             die "unknown option: $arg (try --help)" ;;
        esac
    done

    case "$sign_mode" in
        aws|none) ;;
        dev) die "--sign=dev no longer works: verify-manifest rejects the 2022 dev mdd.yml
  against its built-in signing key. Use --sign=aws, or --prod-scripts-from=PATH." ;;
        *) die "--sign must be aws or none (got '$sign_mode')" ;;
    esac

    if [[ -n "$prod_scripts_from" ]]; then
        sign_mode="none"
    fi

    if [[ -z "$build_name" ]]; then
        # run_in_docker.sh hardcodes --build-name=build-x64; keep a host build separate.
        [[ "$build_mode" == "docker" ]] && build_name="build-x64" || build_name="build"
    fi
}

# Bash tilde-expands only at the start of a word, so "--prod-scripts-from=~/x" arrives with a
# literal "~". Expand it here rather than making every caller remember to write $HOME.
expand_tilde() {
    case "$1" in
        "~")   echo "$HOME" ;;
        "~/"*) echo "${HOME}/${1#\~/}" ;;
        *)     echo "$1" ;;
    esac
}

require_tool() {
    command -v "$1" > /dev/null 2>&1 || die "'$1' not found in PATH"
}

preflight() {
    require_tool unsquashfs
    [[ $want_zip -eq 0 ]] || require_tool zip

    [[ -f "${ROOT_DIR}/fs/os/prod_id" ]] || die "fs/os/prod_id missing -- is the fs submodule checked out?"
    [[ -s "$SQUASHFS" ]] || die "fs/os/live/filesystem.squashfs missing or empty.
  It is a Git LFS file: run 'git lfs pull' in fs/, or rebuild it via
  scripts/build.sh -> 'Build squash on Docker'."
    unsquashfs -s "$SQUASHFS" > /dev/null 2>&1 \
        || die "fs/os/live/filesystem.squashfs is not a valid squashfs (LFS pointer?). Run 'git lfs pull' in fs/."

    local sub
    for sub in "${FS_DATA_REQUIRED[@]}"; do
        [[ -e "${ROOT_DIR}/fs/data/${sub}" ]] || die "fs/data/${sub} missing"
    done

    if [[ -n "$prod_scripts_from" ]]; then
        [[ -d "$prod_scripts_from" ]] \
            || die "--prod-scripts-from must be a directory (unzip the artifact first): $prod_scripts_from"
        [[ -f "${prod_scripts_from}/mdd-startup" ]] \
            || die "$prod_scripts_from does not look like a prod-scripts directory (no mdd-startup)"
    fi
    if [[ "$sign_mode" == "aws" ]]; then
        require_tool aws
        require_tool jq
        require_tool openssl   # sign_manifest_aws.sh shells out to it
        [[ -n "${AWS_DEFAULT_REGION:-}" ]] || die "--sign=aws needs AWS_DEFAULT_REGION (e.g. us-west-2)"
    fi
}

detect_docker() {
    require_tool docker
    if docker info > /dev/null 2>&1; then
        docker_cli=(docker)
    elif sudo docker info > /dev/null 2>&1; then
        log "docker socket not reachable directly, using 'sudo docker'"
        docker_cli=(sudo docker)
    else
        die "cannot reach the docker daemon (try: sudo usermod -aG docker \$USER, then re-login)"
    fi
}

ensure_docker_image() {
    "${docker_cli[@]}" image inspect "$DOCKER_IMAGE" > /dev/null 2>&1 && return
    [[ -f "$DOCKER_IMAGE_TARBALL" ]] || die "$DOCKER_IMAGE absent and $DOCKER_IMAGE_TARBALL not found.
  Build it with: scripts/Helper/docker_create_images.sh assemble/docker_images"
    log "loading $DOCKER_IMAGE from $DOCKER_IMAGE_TARBALL (a few minutes)"
    "${docker_cli[@]}" load < "$DOCKER_IMAGE_TARBALL"
}

# Some steps have to patch tracked files in place (CMakeLists.txt for the version stamp,
# electron.js for the UI dev flag). Register them here so the EXIT trap always puts them back.
backup_repo_file() {
    local original="$1" backup="${1}.make_zip.bak"
    cp -p "$original" "$backup"
    repo_backups+=("${backup}|${original}")
}

snapshot_generated_l10n() {
    local path present=()
    for path in "${L10N_PATHS[@]}"; do
        [[ -d "${UI_DIR}/${path}" ]] && present+=("$path")
    done
    [[ ${#present[@]} -gt 0 ]] || return 0

    mkdir -p "$OUT_DIR"
    l10n_snapshot="${OUT_DIR}/l10n-snapshot.tar"
    tar -cf "$l10n_snapshot" -C "$UI_DIR" "${present[@]}"
}

restore_generated_l10n() {
    [[ -n "$l10n_snapshot" && -f "$l10n_snapshot" ]] || return 0

    local rewritten
    rewritten="$(git -C "$UI_DIR" status --porcelain -- "${L10N_PATHS[@]}" 2> /dev/null | wc -l)"
    tar -xf "$l10n_snapshot" -C "$UI_DIR"
    rm -f "$l10n_snapshot"
    l10n_snapshot=""

    if [[ "$rewritten" -gt 0 ]]; then
        log "reverted ${rewritten} translation file(s) that 'make localization' rewrote in mdd-drive-ui"
        warn "the generated l10n output in mdd-drive-ui is out of date with mdd-translate-generator/language.json.
         Every build regenerates it. Fix properly by running mdd-translate-generator/generate_all.sh
         and committing the result -- worth its own ticket."
    fi
}

restore_repo_files() {
    local entry backup original
    restore_generated_l10n
    for entry in ${repo_backups[@]+"${repo_backups[@]}"}; do
        backup="${entry%%|*}"
        original="${entry#*|}"
        if [[ -f "$backup" ]]; then
            mv -f "$backup" "$original"
            log "restored ${original#${ROOT_DIR}/}"
        fi
    done
    repo_backups=()
}

# Highest N seen in ometadefender-drive-<prefix>.<N>-Linux.deb wherever packages land. Used as
# a floor for the counter, so deleting build-dist/ cannot hand out a number lower than one
# already flashed -- which mdd-startup's --refuse-downgrade would then silently skip.
highest_known_build() {
    local prefix="$1" best=0 file base number
    for file in "${ROOT_DIR}/${build_name}/Release"/ometadefender-drive-"${prefix}".*-Linux.deb \
                "${ROOT_DIR}/fs/data/updates"/ometadefender-drive-"${prefix}".*-Linux.deb; do
        [[ -f "$file" ]] || continue
        base="$(basename "$file")"
        number="${base#ometadefender-drive-${prefix}.}"
        number="${number%-Linux.deb}"
        [[ "$number" =~ ^[0-9]+$ ]] || continue
        (( number > best )) && best="$number"
    done
    echo "$best"
}

read_state() {
    [[ -f "$STATE_FILE" ]] || return 1
    sed -n "s/^$1=//p" "$STATE_FILE" | head -1
}

write_state() {
    mkdir -p "$OUT_DIR"
    printf 'prefix=%s\nbuild=%s\n' "$1" "$2" > "$STATE_FILE"
}

# read -p writes the prompt to stderr, so the answer is safe to capture via $( ).
ask() {
    local label="$1" default="$2" pattern="$3" answer
    while true; do
        if [[ -n "$default" ]]; then
            read -r -p "  ${label} [${default}]: " answer
            [[ -n "$answer" ]] || answer="$default"
        else
            read -r -p "  ${label}: " answer
        fi
        [[ "$answer" =~ $pattern ]] && { echo "$answer"; return 0; }
        echo "  expected ${pattern}, try again" >&2
    done
}

# First run has nothing to count from, so ask instead of guessing. Starting at 1 would produce
# a package older than whatever is already on the drive, and mdd-startup's
# 'dpkg -i --refuse-downgrade' would skip it without a word.
seed_state_file() {
    local prefix build

    [[ -t 0 ]] || die "${STATE_FILE#${ROOT_DIR}/} does not exist and stdin is not a terminal.
  Create it first, e.g.:
      mkdir -p ${OUT_DIR#${ROOT_DIR}/} \\
        && printf 'prefix=4.4.9\\nbuild=10001\\n' > ${STATE_FILE#${ROOT_DIR}/}"

    echo "${STATE_FILE#${ROOT_DIR}/} not found -- seeding it once." >&2
    echo "  'build' is the last number used; every build from now on is that + 1." >&2

    prefix="$(ask "version prefix (A.B.C)" "$(derive_version_prefix || true)" '^[0-9]+\.[0-9]+\.[0-9]+$')"
    build="$(ask "last build number" "$(highest_known_build "$prefix")" '^[0-9]+$')"

    write_state "$prefix" "$build"
    log "wrote ${STATE_FILE#${ROOT_DIR}/} (prefix=${prefix} build=${build})"
}

# A.B.C for the version, worked out without asking: the branch name if it names a release, the
# prefix remembered from a previous run, then the newest origin/v* this HEAD sits on top of.
derive_version_prefix() {
    local branch remembered candidate best=""

    branch="$(git -C "$ROOT_DIR" branch --show-current 2> /dev/null || true)"
    if [[ "$branch" =~ ^v?([0-9]+\.[0-9]+\.[0-9]+)$ ]]; then
        echo "${BASH_REMATCH[1]}"
        return 0
    fi

    remembered="$(read_state prefix || true)"
    if [[ "$remembered" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
        echo "$remembered"
        return 0
    fi

    # Pick the release branch we most likely came off: the one whose merge-base with HEAD is
    # the newest commit. Deliberately not "is-ancestor" -- the moment someone pushes to
    # origin/v4.4.9 our HEAD stops being a descendant of its tip, and that test then silently
    # falls through to v4.4.8, which would hand out a version from the wrong line.
    local base base_time newest=0 version_part
    while read -r candidate; do
        [[ -n "$candidate" ]] || continue
        version_part="${candidate#origin/v}"
        [[ "$version_part" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || continue
        base="$(git -C "$ROOT_DIR" merge-base "$candidate" HEAD 2> /dev/null)" || continue
        base_time="$(git -C "$ROOT_DIR" show -s --format=%ct "$base" 2> /dev/null)" || continue
        [[ "$base_time" =~ ^[0-9]+$ ]] || continue
        # newer merge-base wins; equal merge-base means the higher version line
        if (( base_time > newest )); then
            newest="$base_time"
            best="$version_part"
        fi
    done < <(git -C "$ROOT_DIR" for-each-ref --format='%(refname:short)' --sort=version:refname \
                 'refs/remotes/origin/v*' 2> /dev/null)

    [[ -n "$best" ]] || return 1
    echo "$best"
}

# The counter file is the source of truth: read prefix, use build + 1, write it back.
# --version overrides it for one run and leaves the file alone. Nothing to number when we are
# not building, since resolve_product_deb then picks an existing package by version order.
resolve_version() {
    [[ $skip_build -eq 0 ]] || return 0

    if [[ -n "$version" ]]; then
        [[ "$version" =~ ^[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+$ ]] \
            || die "--version must be A.B.C.D, got '$version'"
        log "version ${version} (given explicitly; ${STATE_FILE#${ROOT_DIR}/} left untouched)"
        return 0
    fi

    [[ -f "$STATE_FILE" ]] || seed_state_file

    local prefix build
    prefix="$(read_state prefix || true)"
    build="$(read_state build || true)"
    [[ "$prefix" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] \
        || die "${STATE_FILE#${ROOT_DIR}/}: 'prefix' is missing or not A.B.C (got '${prefix}')"
    [[ "$build" =~ ^[0-9]+$ ]] \
        || die "${STATE_FILE#${ROOT_DIR}/}: 'build' is missing or not a number (got '${build}')"

    build=$(( build + 1 ))
    version="${prefix}.${build}"
    write_state "$prefix" "$build"
    log "version ${version} (${STATE_FILE#${ROOT_DIR}/}: build ${build})"
}

# TeamCity sed-patches the CPACK_PACKAGE_VERSION_* literals (Helper/tc_export_build_number_format.sh)
# because a plain set() in CMakeLists.txt overrides any -D cache value. Same trick, then undo it.
stamp_version() {
    # resolve_version has already produced and validated a full A.B.C.D by this point.
    local major minor patch build
    IFS='.' read -r major minor patch build <<< "$version"

    backup_repo_file "$CMAKELISTS"
    sed -i \
        -e "s/set(CPACK_PACKAGE_VERSION_MAJOR \"3\")/set(CPACK_PACKAGE_VERSION_MAJOR \"${major}\")/" \
        -e "s/set(CPACK_PACKAGE_VERSION_MINOR \"0\")/set(CPACK_PACKAGE_VERSION_MINOR \"${minor}\")/" \
        -e "s/set(CPACK_PACKAGE_VERSION_PATCH \"0\")/set(CPACK_PACKAGE_VERSION_PATCH \"${patch}.${build}\")/" \
        "$CMAKELISTS"
    log "stamped package version ${version}"
}

run_build() {
    if [[ "$build_mode" == "docker" ]]; then
        detect_docker
        ensure_docker_image
        log "building in $DOCKER_IMAGE -> ${build_name}/"
        "${docker_cli[@]}" run --rm -v "${ROOT_DIR}:/opt/Metadefender" "$DOCKER_IMAGE" \
            /opt/Metadefender/assemble/docker_images/x64/run_in_docker.sh ${qa_build} ${optel}
    else
        [[ "$(lsb_release -rs 2> /dev/null || echo unknown)" == "22.04" ]] \
            || warn "host is not Ubuntu 22.04 -- the .deb will link against the wrong glibc/libstdc++"
        log "building on this host -> ${build_name}/"
        "${ROOT_DIR}/scripts/Helper/build_linux.sh" \
            --build-dir="$ROOT_DIR" --build-name="$build_name" ${qa_build} ${optel}
    fi
}

# Prefer the freshly built package; fall back to whatever the fs submodule ships, so
# --skip-build works both right after a build and on a clean checkout.
resolve_product_deb() {
    local dir candidates=()

    # A build we just ran produced exactly ometadefender-drive-<version>-Linux.deb. Match it
    # by name: version-sorting the directory would pick 4.4.9.12345 left over from an earlier
    # run over the 4.4.9.12006 we were asked for.
    if [[ $skip_build -eq 0 && -n "$version" ]]; then
        local exact="${ROOT_DIR}/${build_name}/Release/ometadefender-drive-${version}-Linux.deb"
        if [[ -f "$exact" ]]; then
            product_deb="$exact"
            log "product package: $(basename "$product_deb")"
            return 0
        fi
        die "expected ${exact#${ROOT_DIR}/} after the build but it is not there"
    fi

    for dir in "${ROOT_DIR}/${build_name}/Release" "${ROOT_DIR}/fs/data/updates"; do
        mapfile -t candidates < <(ls -1v "${dir}"/${PRODUCT_DEB_GLOB} 2> /dev/null || true)
        [[ ${#candidates[@]} -gt 0 ]] && break
    done
    [[ ${#candidates[@]} -gt 0 ]] \
        || die "no ${PRODUCT_DEB_GLOB} in ${build_name}/Release nor fs/data/updates"
    product_deb="${candidates[-1]}"
    [[ -r "$product_deb" ]] || die "cannot read $product_deb (root-owned by the docker build? chown it)"

    if command -v dpkg-deb > /dev/null 2>&1; then
        log "product package: $(basename "$product_deb") (version $(dpkg-deb -f "$product_deb" Version))"
    else
        log "product package: $(basename "$product_deb")"
    fi
}

# Hardlink when allowed, copy otherwise. The docker build runs as root, so the product .deb
# ends up root-owned; with fs.protected_hardlinks=1 a non-root user cannot hardlink a file it
# does not own, and cp -l fails. Falling back to a real copy keeps the fast path for
# user-owned files (the 2 GB squashfs, fs/data) without breaking on the .deb.
link_or_copy() {
    local source="$1" dest="$2"
    cp -l "$source" "$dest" 2> /dev/null || cp "$source" "$dest"
}

link_or_copy_tree() {
    local source="$1" dest="$2"
    cp -al "$source" "$dest" 2> /dev/null || cp -a "$source" "$dest"
}

# Build the exact tree the zip should contain. Big files come in as hardlinks so the
# 2 GB squashfs and ~900 MB of fs/data cost no extra disk and no copy time.
# One run under sudo leaves the tree root-owned, and every later normal run then dead-ends on
# rm. This directory's lifecycle is entirely ours, so escalate instead of failing.
remove_tree_dir() {
    [[ -e "$TREE_DIR" ]] || return 0
    rm -rf "$TREE_DIR" 2> /dev/null && return 0
    log "previous tree is root-owned (left by a sudo run) -- removing it with sudo"
    sudo rm -rf "$TREE_DIR"
}

stage_payload() {
    log "staging payload tree"
    remove_tree_dir
    mkdir -p "$TREE_DIR"/{fs/os/live,fs/data/updates,scripts}

    link_or_copy "$SQUASHFS" "${TREE_DIR}/fs/os/live/"
    cp "${ROOT_DIR}/fs/os/prod_id" "${TREE_DIR}/fs/os/"

    local sub
    for sub in "${FS_DATA_REQUIRED[@]}"; do
        link_or_copy_tree "${ROOT_DIR}/fs/data/${sub}" "${TREE_DIR}/fs/data/${sub}"
    done
    for sub in "${FS_DATA_OPTIONAL[@]}"; do
        if [[ -e "${ROOT_DIR}/fs/data/${sub}" ]]; then
            link_or_copy_tree "${ROOT_DIR}/fs/data/${sub}" "${TREE_DIR}/fs/data/${sub}"
        else
            log "skipping optional fs/data/${sub} (not present locally)"
        fi
    done

    # Offline engine definitions; the CI agent has them, a dev checkout usually does not.
    if [[ -d "${ROOT_DIR}/fs/data/updates/defs" ]]; then
        link_or_copy_tree "${ROOT_DIR}/fs/data/updates/defs" "${TREE_DIR}/fs/data/updates/defs"
    else
        log "skipping optional fs/data/updates/defs (not present locally)"
    fi

    # Built by the DTK TeamCity config, not by this repo.
    if [[ -f "${ROOT_DIR}/fs/data/MetaDefender Drive In-Session Scan.exe" ]]; then
        link_or_copy "${ROOT_DIR}/fs/data/MetaDefender Drive In-Session Scan.exe" "${TREE_DIR}/fs/data/"
    else
        log "skipping optional 'MetaDefender Drive In-Session Scan.exe' (DTK artifact, not built here)"
    fi

    link_or_copy "$product_deb" "${TREE_DIR}/fs/data/updates/"

    if [[ -n "$prod_scripts_from" ]]; then
        log "taking prod-scripts (with its signed manifest) from ${prod_scripts_from}"
        cp -a "$prod_scripts_from" "${TREE_DIR}/scripts/prod-scripts"
    else
        cp -a "${ROOT_DIR}/scripts/prod-scripts" "${TREE_DIR}/scripts/prod-scripts"
    fi
    cp "${ROOT_DIR}/scripts/make_disk.sh" "${ROOT_DIR}/scripts/make_boot.sh" "${TREE_DIR}/scripts/"

    if [[ -d "${ROOT_DIR}/scripts/grub.deb" ]]; then
        link_or_copy_tree "${ROOT_DIR}/scripts/grub.deb" "${TREE_DIR}/scripts/grub.deb"
    else
        log "skipping optional scripts/grub.deb (not present locally)"
    fi

    # FD-8173: make_disk.sh writes this tree to the drive as is; none of it may be a Git LFS pointer.
    bash "${ROOT_DIR}/scripts/Helper/check_lfs_materialized.sh" "$TREE_DIR" \
        || die "the staged payload holds Git LFS pointers (listed above)"
}

# Regenerate the integrity manifest over the staged prod-scripts. Runs against the staging
# tree, so the repo copy of mdd.manifest is never touched.
regenerate_manifest() {
    if [[ "$sign_mode" != "aws" ]]; then
        log "--sign=${sign_mode}: not regenerating the manifest"
        return 0
    fi

    local prod_id stage_scripts="${TREE_DIR}/scripts"
    prod_id="$(head -1 "${ROOT_DIR}/fs/os/prod_id")"

    mkdir -p "${stage_scripts}/opd-scripts"
    if [[ -f "${ROOT_DIR}/scripts/opd-scripts/gen-manifest.sh" ]]; then
        cp "${ROOT_DIR}/scripts/opd-scripts/gen-manifest.sh" "${stage_scripts}/opd-scripts/"
    else
        unsquashfs -q -no-progress -force -d "${TREE_DIR}" "$SQUASHFS" scripts/opd-scripts/gen-manifest.sh > /dev/null
    fi

    # FD-3780: ometascan.conf is rewritten on the device, so it must stay out of the manifest.
    local held="${TREE_DIR}/ometascan.conf.held"
    [[ -f "${stage_scripts}/prod-scripts/ometascan.conf" ]] \
        && mv "${stage_scripts}/prod-scripts/ometascan.conf" "$held"
    rm -f "${stage_scripts}/prod-scripts/${prod_id}.manifest"

    log "regenerating ${prod_id}.manifest over the staged prod-scripts"
    (
        cd "$stage_scripts"
        ./opd-scripts/gen-manifest.sh prod-scripts 2048 4 \
            ".*startup$|.*\.sh$|.*\.png$|.*\.ini$|.*\.conf$" "os/prod-scripts" \
            > "prod-scripts/${prod_id}.manifest"
    )

    [[ -f "$held" ]] && mv "$held" "${stage_scripts}/prod-scripts/ometascan.conf"
    rm -rf "${stage_scripts}/opd-scripts"   # not part of the mdd-drive.zip artifactRules

    log "manifest covers $(grep -c '^  - path:' "${stage_scripts}/prod-scripts/${prod_id}.manifest") files"
}

# /os/prod-scripts/<prod>.manifest is checked at boot by opd-start-mount.sh:
#   verify-manifest /os/prod-scripts/<prod>.manifest / /os/prod-scripts/<prod>.yml
# The third argument supplies the RSA public key, so the manifest and the .yml must
# come from the same keypair or the boot halts on "verify product files failed".
sign_manifest() {
    local prod_id manifest yml
    prod_id="$(head -1 "${ROOT_DIR}/fs/os/prod_id")"
    manifest="${TREE_DIR}/scripts/prod-scripts/${prod_id}.manifest"
    yml="${TREE_DIR}/scripts/prod-scripts/${prod_id}.yml"

    case "$sign_mode" in
        aws)
            log "signing ${prod_id}.manifest via AWS secret ${AWS_MANIFEST_SECRET} (keeping the release ${prod_id}.yml)"
            "${ROOT_DIR}/scripts/Helper/sign_manifest_aws.sh" "$manifest" "$AWS_MANIFEST_SECRET"
            grep -q '^signature: ' "$manifest" || die "signing produced no signature line in $manifest"
            ;;
        none)
            [[ -f "$manifest" ]] || die "no ${prod_id}.manifest in the staged prod-scripts"
            [[ -f "$yml" ]] || die "no ${prod_id}.yml in the staged prod-scripts"
            grep -q '^signature: ' "$manifest" \
                || warn "the staged ${prod_id}.manifest carries no signature -- the drive will halt on boot"
            ;;
    esac
}

# Report whether the staged tree would pass the boot-time integrity check. Advisory only: editing
# scripts/prod-scripts always breaks it and only the release key can re-sign, so blocking here
# would stop the normal local workflow. The binary targets Ubuntu 22.04 (glibc 2.34, OpenSSL 3,
# libyaml-cpp 0.7), so it is pulled out of the squashfs and run inside the build image.
verify_staged_manifest() {
    local prod_id verifier_dir="${OUT_DIR}/verifier"
    prod_id="$(head -1 "${ROOT_DIR}/fs/os/prod_id")"

    # detect_docker dies when docker is missing or the daemon is unreachable, and a die
    # inside an if-condition still exits the script -- probe non-fatally first.
    if [[ ${#docker_cli[@]} -eq 0 ]]; then
        if command -v docker > /dev/null 2>&1 && { docker info > /dev/null 2>&1 || sudo docker info > /dev/null 2>&1; }; then
            detect_docker
        else
            warn "docker unavailable -- skipping the offline manifest check"
            return 0
        fi
    fi

    if [[ ! -x "${verifier_dir}/usr/local/bin/verify-manifest" ]]; then
        log "extracting verify-manifest + its runtime libs from the squashfs"
        rm -rf "$verifier_dir"
        unsquashfs -q -no-progress -no-xattrs -d "$verifier_dir" "$SQUASHFS" \
            usr/local/bin/verify-manifest \
            usr/lib/x86_64-linux-gnu/libyaml-cpp.so.0.7 \
            usr/lib/x86_64-linux-gnu/libyaml-cpp.so.0.7.0 \
            usr/lib/x86_64-linux-gnu/libcrypto.so.3 \
            usr/lib/x86_64-linux-gnu/libssl.so.3 > /dev/null
    fi

    # Mirror the device layout: opd-start-mount.sh calls
    #   verify-manifest /os/prod-scripts/<prod>.manifest / /os/prod-scripts/<prod>.yml
    log "checking the manifest with the drive's own verify-manifest (advisory)"
    if "${docker_cli[@]}" run --rm \
            -v "${verifier_dir}:/vm:ro" \
            -v "${TREE_DIR}/scripts/prod-scripts:/os/prod-scripts:ro" \
            -v "${TREE_DIR}/fs/os/prod_id:/os/prod_id:ro" \
            "$DOCKER_IMAGE" \
            env LD_LIBRARY_PATH=/vm/usr/lib/x86_64-linux-gnu \
            /vm/usr/local/bin/verify-manifest \
            "/os/prod-scripts/${prod_id}.manifest" / "/os/prod-scripts/${prod_id}.yml"; then
        log "manifest OK -- this tree will pass the boot-time integrity check"
    else
        manifest_verified=0
        warn "the staged manifest does NOT verify (first mismatch printed above).
         A stock drive halts on this with 'verify product files failed'. It boots anyway on a
         The staged make_disk.sh disables that check on the drive it flashes, which is the
         intended workflow while scripts/prod-scripts is being edited -- only --sign=aws can
         sign those edits. Continuing."
    fi
}

# make_disk.sh formats the OS partition, so a bypass installed on a previous drive never
# survives a flash. Patch the copy staged in the tree instead: it creates the overlay stub while
# the partition is still mounted, so the flash itself produces a drive that boots. Only the
# staged copy is touched -- scripts/make_disk.sh in the repo is left alone.
bake_boot_verify_bypass() {
    local staged="${TREE_DIR}/scripts/make_disk.sh"

    python3 - "$staged" <<'PYEOF'
import sys
path = sys.argv[1]
text = open(path).read()
anchor = 'echo "/ union" >> $mnt/os/persistence.conf\n'
if text.count(anchor) != 1:
    sys.exit("make_disk.sh: expected exactly one persistence.conf anchor, found %d" % text.count(anchor))

addition = anchor + """
# BOOT INTEGRITY CHECK DISABLED -- added by local-build/make_zip.sh for a local test image.
# rw/ is the live-boot persistence overlay upper layer, so this shadows the squashfs copy of
# verify-manifest. Its only two callers are in opd-scripts/opd-start-mount.sh.
mkdir -p $mnt/os/rw/usr/local/bin
cat > $mnt/os/rw/usr/local/bin/verify-manifest <<'VERIFY_STUB'
#!/bin/sh
echo "BOOT INTEGRITY CHECK DISABLED: verify-manifest stubbed, skipping $1" >&2
exit 0
VERIFY_STUB
chmod 755 $mnt/os/rw/usr/local/bin/verify-manifest
"""
open(path, "w").write(text.replace(anchor, addition))
PYEOF

    grep -q "BOOT INTEGRITY CHECK DISABLED" "$staged" || die "failed to patch the staged make_disk.sh"
    warn "staged make_disk.sh will disable the boot integrity check on the drive it flashes.
         Test images only. To undo on a drive without reflashing, delete
         <os-partition>/rw/usr/local/bin/verify-manifest"
}

make_zip() {
    mkdir -p "$(dirname "$output")"
    rm -f "$output"
    cd "$TREE_DIR"

    # The squashfs is already lzo-compressed, so store it (-0) rather than spend minutes
    # re-deflating 2 GB. fs/data is mostly .deb, hence -1 for the rest.
    log "adding fs/os/live/filesystem.squashfs (stored, no recompression)"
    zip -0 -q "$output" fs/os/live/filesystem.squashfs

    log "adding fs/os/prod_id, fs/data and scripts"
    zip -1 -q -r "$output" fs/os/prod_id fs/data scripts

    log "done: ${output} ($(du -h "$output" | cut -f1))"
}

main() {
    parse_args "$@"
    preflight
    trap 'restore_repo_files' EXIT INT TERM HUP PIPE

    resolve_version

    if [[ $skip_build -eq 1 ]]; then
        log "--skip-build: reusing an existing .deb, building nothing"
    else
        stamp_version
        snapshot_generated_l10n
        run_build
    fi

    resolve_product_deb
    stage_payload
    regenerate_manifest
    sign_manifest
    verify_staged_manifest
    [[ $manifest_verified -eq 1 ]] || bake_boot_verify_bypass
    if [[ $want_zip -eq 1 ]]; then
        make_zip
    else
        log "tree only -- pass --zip to also build the archive"
    fi
    restore_repo_files

    echo
    echo "Payload tree: ${TREE_DIR}"
    [[ $want_zip -eq 1 ]] && echo "Zip:          ${output}"
    cat <<EOF

Check the target device first -- make_disk.sh repartitions and wipes it:
  lsblk -o NAME,SIZE,MODEL,MOUNTPOINT

Flash straight from the tree:
  cd "${TREE_DIR}/scripts" && sudo ./make_disk.sh /dev/sdX
EOF

    if [[ $manifest_verified -eq 0 ]]; then
        cat <<EOF

This tree does not pass the boot check, so the staged make_disk.sh installs the bypass as part
of flashing -- nothing to run afterwards.
EOF
    fi
}

main "$@"
