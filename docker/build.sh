#!/bin/sh
# Builds ezremote-client.nro in the builder image without devkitPro installed
# on the host.
#
# Usage:
#   docker/build.sh [--clean] [--update-submodules] [--send]
#
#   --clean              remove the build directory and the ccache, forcing a
#                        full recompile of every source file
#
# Note: Keep this folder named something like tools/nro-builder rather than
# tools/builder so .gitignore's build*/ patterns don't swallow it.
set -e

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
build_dir="$root/build"

clean=
update_submodules=
send=

for arg in "$@"; do
    case "$arg" in
        --clean) clean=1 ;;
        --update-submodules) update_submodules=1 ;;
        --send) send=1 ;;
        *)
            echo "Unknown option: $arg" >&2
            echo "Usage: $0 [--clean] [--update-submodules] [--send]" >&2
            exit 1
            ;;
    esac
done

image=ezremote-client-builder
cache=${XDG_CACHE_HOME:-$HOME/.cache}/ezremote-client-ccache
mkdir -p "$cache"

# A no-op from Docker's layer cache unless the Dockerfile or the
# third_parties/ inputs changed.  The repo root is the build context (the
# dockerfile COPYies third_parties/libmicrohttpd in); .dockerignore keeps
# build/ and .git/ out of it.
docker build -q -f "$here/dockerfile" -t "$image" "$root" > /dev/null

in_image() {
    docker run --rm \
        --user "$(id -u):$(id -g)" \
        -v "$root":/src -v "$cache":/ccache -w /src \
        "$image" sh -c "$1"
}

if [ -n "$clean" ]; then
    rm -rf "$build_dir"
    # Wipe the mounted ccache too so the next build recompiles from scratch.
    # Recreate it (user-owned) so the -v "$cache":/ccache bind mount still works.
    rm -rf "$cache"
    mkdir -p "$cache"
fi

# Mirror the CI workflow's submodule setup on first run or when explicitly requested.
if [ -n "$update_submodules" ]; then
    in_image "git config --global --add safe.directory '*' && git submodule update --init --remote --recursive"
elif [ -f "$root/.gitmodules" ]; then
    in_image "git config --global --add safe.directory '*' && git submodule update --init --recursive"
fi

# Configure once with Ninja; subsequent runs will automatically re-run CMake
# only if CMakeLists.txt changes.
if [ ! -f "$build_dir/build.ninja" ]; then
    in_image "cmake -B build -S . > /dev/null"
fi

in_image "cmake --build build --parallel $(nproc)"

nro="$build_dir/ezremote-client.nro"
echo "built $nro"

if [ -n "$send" ]; then
    # Line-buffered so redirected logs don't hold back crash/exit output.
    stdbuf -oL nxlink -s "$nro"
fi
