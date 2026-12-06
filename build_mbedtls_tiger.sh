#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# ==============================================================================
# Build mbedTLS 4.1 LTS (TLS 1.2 + 1.3) for PocketFox on PowerPC Mac OS X.
# ==============================================================================
# mbedTLS 4.x only ships a CMake build. Its release tarball already contains
# every generated source file, so this script compiles the library directly
# with the system gcc: no CMake, no Python, works with Tiger's gcc 4.0.
#
# Output (same layout as a CMake install):
#   $PREFIX/include/{mbedtls,psa}/...
#   $PREFIX/lib/libmbedtls.a libmbedx509.a libtfpsacrypto.a
#
# Usage:
#   ./build_mbedtls_tiger.sh [path/to/mbedtls-4.1.2.tar.bz2]
#
# Download on another computer (Tiger/Leopard cannot fetch modern HTTPS):
#   https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-4.1.2/mbedtls-4.1.2.tar.bz2
#
# Environment:
#   PREFIX     install dir      (default ./pocketfox-build/mbedtls-install)
#   SDK_FLAGS  SDK selection    (default: 10.4u SDK if present, so the
#                                result runs on Tiger and Leopard)
#   CPU_FLAGS  CPU tuning       (default -mcpu=7450: runs on G4 and G5;
#                                use -mcpu=750 for G3)
#   RUN_TESTS  1 = run mbedTLS's self-test after building (default 1)
# ==============================================================================
set -e

V=4.1.2
SHA256=392215e5e4846df04e2f4c4516079303bd73edde837d8f3e68fb4d4d7ddf0126

HERE=$(cd "$(dirname "$0")" && pwd)
TARBALL=${1:-$HERE/mbedtls-$V.tar.bz2}
PREFIX=${PREFIX:-$HERE/pocketfox-build/mbedtls-install}
WORK=${WORK:-$HERE/pocketfox-build/mbedtls-$V}
CC=${CC:-/usr/bin/gcc}
CPU_FLAGS=${CPU_FLAGS:--mcpu=7450}
RUN_TESTS=${RUN_TESTS:-1}
if [ -z "$SDK_FLAGS" ] && [ -d /Developer/SDKs/MacOSX10.4u.sdk ]; then
    SDK_FLAGS="-isysroot /Developer/SDKs/MacOSX10.4u.sdk -mmacosx-version-min=10.4"
fi

die() { echo "ERROR: $*" >&2; exit 1; }

sha256_of() {
    # Tiger has neither shasum nor a SHA-256-capable openssl; Leopard's
    # openssl 0.9.7 lacks it too. Try what exists.
    if command -v shasum >/dev/null 2>&1; then
        shasum -a 256 "$1" | cut -d' ' -f1
    elif openssl dgst -sha256 "$1" >/dev/null 2>&1; then
        openssl dgst -sha256 "$1" | sed 's/.*= *//'
    elif python -c 'import hashlib' >/dev/null 2>&1; then
        python -c 'import hashlib,sys; print(hashlib.sha256(open(sys.argv[1],"rb").read()).hexdigest())' "$1"
    else
        echo ""
    fi
}

[ -f "$TARBALL" ] || die "missing $TARBALL (see the download link at the top of this script)"
GOT=$(sha256_of "$TARBALL")
if [ -z "$GOT" ]; then
    [ "$SKIP_SHA_CHECK" = 1 ] || die "no SHA-256 tool on this Mac. Check the file on another computer
  (expected $SHA256), then rerun with SKIP_SHA_CHECK=1"
    echo "warning: SHA-256 not checked (SKIP_SHA_CHECK=1)"
elif [ "$GOT" != "$SHA256" ]; then
    die "$TARBALL sha256 mismatch: got $GOT, expected $SHA256"
else
    echo "ok   sha256 $TARBALL"
fi

rm -rf "$WORK" && mkdir -p "$WORK"
(cd "$WORK" && bzip2 -dc "$TARBALL" | tar xf - 2>/dev/null) || die "could not unpack $TARBALL"
SRC=$WORK/mbedtls-$V
T=$SRC/tf-psa-crypto

# Thread safety: PocketFox runs a download and a page load on two threads,
# each with its own TLS connection, sharing mbedTLS's random generator and
# key store. Turn on mbedTLS's pthread locking in the config header itself
# (not with -D), so the library and every program built against the
# installed headers agree on the structure layouts.
CFG=$T/include/psa/crypto_config.h
sed -e 's|^//#define MBEDTLS_THREADING_C$|#define MBEDTLS_THREADING_C|' \
    -e 's|^//#define MBEDTLS_THREADING_PTHREAD$|#define MBEDTLS_THREADING_PTHREAD|' \
    "$CFG" > "$CFG.new" && mv "$CFG.new" "$CFG"
grep -q '^#define MBEDTLS_THREADING_C$' "$CFG" && grep -q '^#define MBEDTLS_THREADING_PTHREAD$' "$CFG" \
    || die "could not enable MBEDTLS_THREADING_C/PTHREAD in $CFG"

# gnu99, not c99: strict C99 makes Tiger's headers hide POSIX declarations.
# The two *_ALT options take mbedtls_ms_time() and mbedtls_platform_gmtime_r()
# from mbedtls_tiger_compat.c: the built-in versions need clock_gettime()
# (macOS 10.12+) and a gmtime_r() declaration that Tiger's <time.h> hides
# when _POSIX_C_SOURCE is set.
CFLAGS="-arch ppc $CPU_FLAGS -O2 -std=gnu99 $SDK_FLAGS -DMBEDTLS_PLATFORM_MS_TIME_ALT -DMBEDTLS_PLATFORM_GMTIME_R_ALT"
INC="-I$SRC/include -I$T/include -I$T/drivers/builtin/include -I$T/drivers/everest/include -I$T/core -I$T/drivers/builtin/src -I$T/dispatch -I$T/utilities -I$T/platform -I$T/extras -I$SRC/library"

compile() {  # archive-name source-files...
    lib=$1; shift
    mkdir -p "$WORK/obj/$lib"
    for f in "$@"; do
        o="$WORK/obj/$lib/$(basename "$f" .c).o"
        $CC $CFLAGS $INC -c "$f" -o "$o" 2>>"$WORK/build.log" || die "compiling $f failed (see $WORK/build.log)"
    done
    rm -f "$WORK/lib$lib.a"
    ar rc "$WORK/lib$lib.a" "$WORK"/obj/$lib/*.o
    ranlib "$WORK/lib$lib.a" 2>/dev/null   # "has no symbols" notes are for disabled features
}

echo "==   compiling (about 5 minutes on a G5, longer on a G4)"
# Same split as the CMake build. Everest: CMake compiles only x25519.c and
# Hacl_Curve25519_joined.c, which #includes the other Hacl files.
compile tfpsacrypto $(find "$T/core" "$T/drivers" "$T/extras" "$T/platform" "$T/utilities" -name '*.c' \
        | grep -v -E '/(tests|programs)/' \
        | grep -v -E 'everest/library/(Hacl_Curve25519\.c|kremlib/|legacy/)') \
        "$HERE/mbedtls_tiger_compat.c"
compile mbedx509 $(ls "$SRC"/library/x509*.c "$SRC"/library/pkcs7.c)
compile mbedtls $(ls "$SRC"/library/*.c | grep -v -E '/(x509[^/]*|pkcs7)\.c$')

if grep -q "implicit declaration" "$WORK/build.log" 2>/dev/null; then
    grep "implicit declaration" "$WORK/build.log" | sort -u
    die "implicit function declarations (see above); refusing to install a library built that way"
fi

rm -rf "$PREFIX" && mkdir -p "$PREFIX/include" "$PREFIX/lib"
cp -R "$SRC/include/mbedtls" "$PREFIX/include/"
cp -R "$T/include/"* "$PREFIX/include/"
cp -R "$T/drivers/builtin/include/"* "$PREFIX/include/"
cp -R "$T/drivers/everest/include/"* "$PREFIX/include/"
rm -f "$PREFIX/include/CMakeLists.txt" "$PREFIX/include/.gitignore"
cp "$WORK/libmbedtls.a" "$WORK/libmbedx509.a" "$WORK/libtfpsacrypto.a" "$PREFIX/lib/"
ranlib "$PREFIX"/lib/*.a 2>/dev/null
cp "$SRC/LICENSE" "$PREFIX/LICENSE-mbedtls"

if [ "$RUN_TESTS" = 1 ]; then
    echo "==   self-test"
    $CC $CFLAGS -I"$PREFIX/include" -o "$WORK/selftest" "$SRC/programs/test/selftest.c" \
        -L"$PREFIX/lib" -lmbedtls -lmbedx509 -ltfpsacrypto -lpthread 2>>"$WORK/build.log"
    "$WORK/selftest" > "$WORK/selftest.log" 2>&1 || { tail -20 "$WORK/selftest.log"; die "mbedTLS self-test failed"; }
    tail -3 "$WORK/selftest.log"
fi

echo "done: mbedTLS $V installed in $PREFIX"
echo "next: ./build_browser.sh"
