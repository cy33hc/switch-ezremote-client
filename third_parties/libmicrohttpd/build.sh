#!/usr/bin/env bash
# Build libmicrohttpd for the Nintendo Switch (libnx) and install it into
# a devkitPro portlibs prefix - default $DEVKITPRO/portlibs/switch, like
# the other third-party libs the builder image installs - so the ezremote
# client can link -lmicrohttpd from there.
#
# libmicrohttpd has no devkitPro package, so it is cross-compiled here
# with devkitA64.  Two Horizon-specific wrinkles are handled (the same
# ones worked out in the switch/ port of the libmicrohttpd source tree):
#
#  * ITC: MHD wakes its polling thread - and every connection's
#    resume_itc - through a socketpair.  Horizon has no AF_UNIX sockets,
#    no pipe() and no eventfd, and libnx's socketpair() is a stub that
#    fails with ENOTSUP.  So the build uses --enable-itc=socketpair with
#    -Dsocketpair=nx_socketpair, routing every socketpair() call inside
#    the library (and in configure's link test) to nx_socketpair.c next
#    to this script: a connected TCP pair over the console's network
#    stack (127.0.0.1 first, for emulators; then the console's own IP via
#    gethostid(), which needs the network to be up).  No upstream MHD
#    source is modified.
#  * Horizon has no epoll and no sendfile: both are disabled and the
#    poll backend is used.
#
# Threads need no shim: the toolchain's libsysbase.a carries a full
# POSIX pthreads implementation that the linker pulls in automatically.
#
# Usage:
#   third_parties/libmicrohttpd/build.sh [--force] [PREFIX]
#
# Runs inside the ezremote-client-builder image (the dockerfile builds
# it in) or on any host with devkitPro + switch-dev installed.
set -euo pipefail

MHD_VER=1.0.11
MHD_SHA256=f227a044b75688e449b58ddedf0582255cc562899ff69f173a8ef76439744b4e

here="$(cd "$(dirname "$0")" && pwd)"

force=
prefix=
for arg in "$@"; do
    case "$arg" in
        --force) force=1 ;;
        *) prefix="$arg" ;;
    esac
done

: "${DEVKITPRO:?set DEVKITPRO, e.g. export DEVKITPRO=/opt/devkitpro}"
: "${prefix:=$DEVKITPRO/portlibs/switch}"

if [ -z "$force" ] && [ -f "$prefix/lib/libmicrohttpd.a" ]; then
    echo "$prefix/lib/libmicrohttpd.a already exists; use --force to rebuild"
    exit 0
fi

# switchvars.sh sets CC / CFLAGS / CPPFLAGS / LDFLAGS / LIBS / AR for the
# aarch64-none-elf cross toolchain (it sources devkita64.sh).
. "$DEVKITPRO/switchvars.sh"

# libnx's specs file supplies the linker script; without it configure's
# "can the compiler create executables" test cannot link against -lnx.
LDFLAGS="-specs=$DEVKITPRO/libnx/switch.specs $LDFLAGS"

work="${TMPDIR:-/tmp}/libmicrohttpd-switch-build"
mkdir -p "$work/src" "$work/build" "$prefix/lib/pkgconfig" "$prefix/include"

if [ ! -f "$work/src/libmicrohttpd-$MHD_VER.tar.gz" ]; then
    curl -fsSL -o "$work/src/libmicrohttpd-$MHD_VER.tar.gz" \
        "https://ftp.gnu.org/gnu/libmicrohttpd/libmicrohttpd-$MHD_VER.tar.gz"
fi
echo "$MHD_SHA256  $work/src/libmicrohttpd-$MHD_VER.tar.gz" | sha256sum -c - >/dev/null

rm -rf "$work/build/libmicrohttpd-$MHD_VER"
tar -xzf "$work/src/libmicrohttpd-$MHD_VER.tar.gz" -C "$work/build"

# 1. The socketpair shim, as a small archive.  configure link-tests
#    socketpair() - and with -Dsocketpair=nx_socketpair below that test
#    needs the symbol to resolve from somewhere - so the shim has to be
#    a real archive before configure runs.
echo "== building the socketpair shim"
$CC $CFLAGS $CPPFLAGS -c "$here/nx_socketpair.c" -o "$work/nx_socketpair.o"
rm -f "$prefix/lib/libnx-compat.a"
"${AR:-aarch64-none-elf-gcc-ar}" rcs "$prefix/lib/libnx-compat.a" \
    "$work/nx_socketpair.o"

# 2. Configure (out-of-tree).  The flags:
#    --host=aarch64-none-elf          devkitA64 toolchain triple.
#    --enable-itc=socketpair          the only ITC Horizon can do; the
#                                     -Dsocketpair=nx_socketpair below
#                                     routes it to the shim.
#    --disable-epoll                  Horizon has no epoll.
#    --disable-sendfile               Horizon has no sendfile().
#    --disable-https --without-gnutls
#                                     MHD's TLS backend is GnuTLS-only;
#                                     there is none for the console.
#    --disable-curl                   cURL is only used by the unit tests.
#    --disable-nls                    no libintl on the toolchain.
#    --disable-dependency-tracking    automake's depfile bootstrap does
#                                     not survive the cross setup.
#    --disable-doc --disable-examples
#    --disable-tools                  a library drop-in is all that is
#                                     needed.
echo "== configuring"
cd "$work/build/libmicrohttpd-$MHD_VER"
CFLAGS="$CFLAGS -Dsocketpair=nx_socketpair" \
CPPFLAGS="$CPPFLAGS -I$prefix/include" \
LDFLAGS="$LDFLAGS -L$prefix/lib" \
LIBS="-lnx-compat -lnx" \
./configure \
    --host=aarch64-none-elf \
    --prefix="$prefix" \
    --disable-shared --enable-static \
    --disable-dependency-tracking \
    --disable-https --without-gnutls --disable-curl \
    --disable-nls \
    --disable-doc --disable-examples --disable-tools \
    --disable-epoll --disable-sendfile \
    --enable-itc=socketpair

# 3. Build just the library (skips po/, the unit tests, etc.).
echo "== building"
make -C "$work/build/libmicrohttpd-$MHD_VER/src/microhttpd" \
    -j"$(nproc)" libmicrohttpd.la

# 4. Install.  The shim object is folded into the archive so the library
#    is self-contained: apps only need -lmicrohttpd -lnx.
echo "== installing"
cp "$work/build/libmicrohttpd-$MHD_VER/src/microhttpd/.libs/libmicrohttpd.a" \
    "$prefix/lib/"
cp "$work/build/libmicrohttpd-$MHD_VER/src/include/microhttpd.h" \
    "$prefix/include/"
cp "$work/build/libmicrohttpd-$MHD_VER/libmicrohttpd.pc" \
    "$prefix/lib/pkgconfig/"
"${AR:-aarch64-none-elf-gcc-ar}" r "$prefix/lib/libmicrohttpd.a" \
    "$work/nx_socketpair.o"

echo "libmicrohttpd $MHD_VER built for the Switch in $prefix"