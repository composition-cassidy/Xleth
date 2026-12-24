#!/usr/bin/env bash
# Builds and runs XLETH on Linux.
#
#   ./build.sh                everything the app needs: npm packages, engine, helpers, UI
#   ./build.sh engine         only the native part (engine addon, plugin scanner, editor host)
#   ./build.sh ui             only the interface
#   ./build.sh tests          build the engine tests (build/)
#   ./build.sh test           build and run every test: engine, bridge, interface
#   ./build.sh run [args]     start XLETH (builds it first if needed)
#   ./build.sh clean          delete the build folders
#
#   -j N                      parallel compile jobs (default: by cores and memory)
#
# On NixOS (or with nix installed) everything comes from shell.nix. Elsewhere install
# the packages listed in docs/BUILDING_LINUX.md first.
set -euo pipefail
cd "$(dirname "$(readlink -f "${BASH_SOURCE[0]}")")"
ROOT=$PWD

say() { printf '\033[1m==> %s\033[0m\n' "$*"; }
die() { printf '\033[31merror:\033[0m %s\n' "$*" >&2; exit 1; }

if [ -z "${XLETH_NIX_SHELL:-}" ] && command -v nix-shell >/dev/null 2>&1; then
    printf -v args '%q ' "$@"
    exec nix-shell "$ROOT/shell.nix" --run "$ROOT/build.sh $args"
fi

# JUCE and the engine need up to ~2 GB per compiler.
mem_gb=$(awk '/MemTotal/ { print int($2 / 1048576) }' /proc/meminfo)
JOBS=$(nproc)
[ $((mem_gb / 2)) -lt "$JOBS" ] && JOBS=$((mem_gb / 2))
[ "$JOBS" -lt 1 ] && JOBS=1

command=all
case "${1:-}" in ''|-j) ;; -h|--help) sed -n '2,17p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;; *) command=$1; shift ;; esac
if [ "${1:-}" = -j ]; then JOBS=${2:?-j needs a number}; shift 2; fi

read -ra CMAKE_COMMON <<< "${XLETH_CMAKE_SOURCES:-}"
CMAKE_COMMON+=(-G Ninja -DCMAKE_BUILD_TYPE=Release)
[ -n "${XLETH_RPATH:-}" ] && CMAKE_COMMON+=("-DCMAKE_BUILD_RPATH=${XLETH_RPATH//:/;}")
command -v ccache >/dev/null 2>&1 && CMAKE_COMMON+=(-DCMAKE_C_COMPILER_LAUNCHER=ccache -DCMAKE_CXX_COMPILER_LAUNCHER=ccache)

node_include() {
    [ -n "${XLETH_NODE_INCLUDE:-}" ] && { echo "$XLETH_NODE_INCLUDE"; return; }
    node -p 'require("path").resolve(process.execPath, "../../include/node")'
}

# npm ci only when the lock file changed; install scripts never run (they only fetch
# prebuilt binaries: Electron and Node come from the system).
npm_packages() {
    local dir=$1; shift
    if [ ! -d "$dir/node_modules" ] || [ "$dir/package-lock.json" -nt "$dir/node_modules/.package-lock.json" ]; then
        say "npm packages: $dir"
        (cd "$dir" && npm ci --ignore-scripts --no-audit --no-fund "$@")
        touch "$dir/node_modules/.package-lock.json"
    fi
}

build_engine() {
    npm_packages bridge
    npm_packages shm_helper
    local inc; inc=$(node_include)
    [ -e "$inc/node_api.h" ] || die "Node.js headers not found in $inc (set XLETH_NODE_INCLUDE)"
    say "Frame reader (shm_helper)"
    cmake -S shm_helper -B shm_helper/build "${CMAKE_COMMON[@]}" "-DCMAKE_JS_INC=$inc" -Wno-dev
    cmake --build shm_helper/build
    say "Engine ($JOBS jobs)"
    cmake -S bridge -B bridge/build "${CMAKE_COMMON[@]}" "-DCMAKE_JS_INC=$inc" -Wno-dev
    cmake --build bridge/build -j "$JOBS"
}

build_ui() {
    npm_packages ui
    say "Interface"
    (cd ui && npm run build)
}

build_tests() {
    say "Engine tests ($JOBS jobs)"
    cmake -S . -B build "${CMAKE_COMMON[@]}" -DXLETH_BUILD_TEST_PLUGINS=ON -Wno-dev
    cmake --build build -j "$JOBS"
}

find_electron() {
    if [ -n "${XLETH_ELECTRON:-}" ]; then echo "$XLETH_ELECTRON"
    elif command -v electron >/dev/null 2>&1; then command -v electron
    else die "electron not found: install it or set XLETH_ELECTRON"; fi
}

case "$command" in
    all)    build_engine; build_ui; say "Done. Start XLETH with ./build.sh run" ;;
    engine) build_engine ;;
    ui)     build_ui ;;
    tests)  build_tests ;;
    test)
        build_engine; npm_packages ui; build_tests
        failed=0
        say "Engine tests";    ctest --test-dir build --output-on-failure -j "$((JOBS / 2 + 1))" || failed=1
        say "Bridge tests";    (cd bridge && node run_contract_tests.js) || failed=1
        say "Interface tests"; (cd ui && npm test) || failed=1
        exit $failed ;;
    run)
        [ -e bridge/build/Release/xleth_native.node ] && [ -e shm_helper/build/Release/shm_helper.node ] || build_engine
        [ -e ui/dist/index.html ] || build_ui
        electron=$(find_electron)
        # X11 (XWayland on a Wayland desktop): plugin windows are X11 windows, and only
        # an X11 main window can own them. XLETH_OZONE=wayland gives a native window.
        exec "$electron" "--ozone-platform=${XLETH_OZONE:-x11}" "$ROOT/ui" --xleth-use-dist "$@" ;;
    clean)  rm -rf build bridge/build shm_helper/build ui/dist ;;
    *)      die "unknown command: $command (see ./build.sh --help)" ;;
esac
