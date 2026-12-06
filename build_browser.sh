#!/bin/sh
# ==============================================================================
# PocketFox Browser Builder
# ==============================================================================
# Builds the PocketFox GUI browser for PowerPC Tiger / Leopard.
#
# Prerequisites:
#   - mbedTLS 4.1 built with ./build_mbedtls_tiger.sh
#   - gcc with Cocoa framework support
#
# Usage:
#   ./build_browser.sh                # Build (auto-detect mbedTLS location)
#   ./build_browser.sh /path/to/mbedtls  # Build with explicit mbedTLS path
#
# This produces: PocketFox (Mach-O PPC binary, about 2 MB with JavaScript)
# ==============================================================================

set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$SCRIPT_DIR"

# Compiler — Tiger's gcc-4.0 or Leopard's gcc-4.2
CC="${CC:-gcc}"

# Try to find mbedTLS
MBEDTLS=""
if [ -n "$1" ]; then
    MBEDTLS="$1"
elif [ -d "./pocketfox-build/mbedtls-install" ]; then
    MBEDTLS="./pocketfox-build/mbedtls-install"
fi

if [ -z "$MBEDTLS" ]; then
    echo "[PocketFox] ERROR: Cannot find mbedTLS. Build it first with:"
    echo "  ./build_mbedtls_tiger.sh"
    echo "Or pass the path: ./build_browser.sh /path/to/mbedtls"
    exit 1
fi

# Determine include and lib paths
if [ -d "$MBEDTLS/include/mbedtls" ]; then
    MBEDTLS_INC="$MBEDTLS/include"
elif [ -d "$MBEDTLS/library" ] && [ -d "$MBEDTLS/include" ]; then
    MBEDTLS_INC="$MBEDTLS/include"
else
    echo "[PocketFox] ERROR: Cannot find mbedTLS headers at $MBEDTLS"
    exit 1
fi

if [ -f "$MBEDTLS/lib/libtfpsacrypto.a" ]; then
    MBEDTLS_LIB="$MBEDTLS/lib"
elif [ -f "$MBEDTLS/lib/libmbedcrypto.a" ] || [ -f "$MBEDTLS/library/libmbedcrypto.a" ]; then
    echo "[PocketFox] ERROR: $MBEDTLS is mbedTLS 2.x/3.x; PocketFox 3 needs mbedTLS 4.1."
    echo "  Build it with ./build_mbedtls_tiger.sh"
    exit 1
else
    echo "[PocketFox] ERROR: Cannot find libtfpsacrypto.a in $MBEDTLS/lib"
    exit 1
fi

echo "=== PocketFox Browser Build ==="
echo "Compiler:  $CC"
echo "mbedTLS:   $MBEDTLS"
echo "  Include: $MBEDTLS_INC"
echo "  Lib:     $MBEDTLS_LIB"
echo ""

# Detect architecture
ARCH_FLAGS=""
MACHINE=$(uname -m 2>/dev/null || echo "unknown")
case "$MACHINE" in
    Power*|ppc*)
        ARCH_FLAGS="-arch ppc -mcpu=7450"
        echo "Target: PowerPC"
        ;;
    x86_64|i386)
        echo "Target: x86 (cross-compile or testing)"
        ;;
    *)
        echo "Target: $MACHINE"
        ;;
esac

# Build for Tiger (10.4) whenever its SDK is installed, so one binary runs
# on 10.4 and 10.5. PF_TIGER_SDK=0 builds against the running system.
SDK_FLAGS=""
TIGER_SDK=/Developer/SDKs/MacOSX10.4u.sdk
if [ "${PF_TIGER_SDK:-1}" != 0 ] && [ -d "$TIGER_SDK" ]; then
    SDK_FLAGS="-isysroot $TIGER_SDK -mmacosx-version-min=10.4"
    echo "SDK:       Mac OS X 10.4u (runs on Tiger and Leopard)"
fi

# C files: our ported GCC 10 when present (about 27% faster JavaScript on a
# G5, modern C), else the same compiler as the Cocoa files. It has no
# Objective-C, so .m files always use $CC. PF_CC_C=$CC forces one compiler.
# -mcpu=7400 only: -mcpu=970 code from this GCC 10 port crashes (bus error).
GCC10=/usr/local/gcc-10/bin/gcc
if [ -z "$PF_CC_C" ] && [ -x "$GCC10" ] && [ -n "$ARCH_FLAGS" ]; then
    PF_CC_C=$GCC10
fi
CC_C=${PF_CC_C:-$CC}
if [ "$CC_C" = "$CC" ]; then
    C_ARCH="$ARCH_FLAGS"
    C_RUNTIME=""
else
    C_ARCH="-mcpu=7400"
    # its helper routines, linked in (Tiger has no matching libgcc_s), plus
    # libef_ppc.a: the out-of-line register save/restore routines (restGPRx
    # and friends) that GCC's own driver adds but Apple's does not.
    C_RUNTIME="$($CC_C $C_ARCH -print-libgcc-file-name) $($CC_C $C_ARCH -print-file-name=libef_ppc.a)"
fi
echo "C files:   $CC_C"

CFLAGS="-O2 $ARCH_FLAGS $SDK_FLAGS -DHAVE_MBEDTLS -I$MBEDTLS_INC"
C_CFLAGS="-O2 $C_ARCH $SDK_FLAGS -DHAVE_MBEDTLS -I$MBEDTLS_INC"
LDFLAGS="-L$MBEDTLS_LIB -lmbedtls -lmbedx509 -ltfpsacrypto -lz -lpthread -framework Cocoa -framework ApplicationServices"

echo "Compiling pocketfox_ssl_tiger.c..."
$CC_C $C_CFLAGS -std=c99 -c pocketfox_ssl_tiger.c -o pocketfox_ssl_tiger.o

echo "Compiling pocketfox_http.c..."
$CC_C $C_CFLAGS -std=c99 -c pocketfox_http.c -o pocketfox_http.o

echo "Compiling pocketfox_cookies.c..."
$CC_C $C_CFLAGS -std=c99 -c pocketfox_cookies.c -o pocketfox_cookies.o

echo "Compiling pocketfox_history.c..."
$CC_C $C_CFLAGS -std=c99 -c pocketfox_history.c -o pocketfox_history.o

echo "Compiling pocketfox_cache.c..."
$CC_C $C_CFLAGS -std=c99 -c pocketfox_cache.c -o pocketfox_cache.o

echo "Compiling pocketfox_render.c..."
$CC_C $C_CFLAGS -std=c99 -c pocketfox_render.c -o pocketfox_render.o

# --- JavaScript: QuickJS engine, document tree (lexbor), bindings ---
# quickjs.c is 61,000 lines and lexbor several hundred files: minutes on a
# G4, so objects are kept and rebuilt only when stale or when the C
# compiler or its flags changed.
QJS=third_party/quickjs
JS_FLAGS="-O2 $C_ARCH $SDK_FLAGS"
STAMP=pocketfox-build/js-compiler.txt
mkdir -p pocketfox-build
if [ "$(cat $STAMP 2>/dev/null)" != "$CC_C $JS_FLAGS" ]; then
    echo "C compiler or flags changed: rebuilding the engine and document tree"
    rm -f qjs_*.o
    ./build_dom.sh clean
    echo "$CC_C $JS_FLAGS" > $STAMP
fi
QJS_CFLAGS="$JS_FLAGS -std=gnu99 -fwrapv -DCONFIG_NO_ATOMICS -D_GNU_SOURCE -DCONFIG_VERSION=\"$(cat $QJS/VERSION)\""
JS_OBJS=""
for f in quickjs cutils dtoa libregexp libunicode; do
    if [ ! -f qjs_$f.o ] || [ $QJS/$f.c -nt qjs_$f.o ]; then
        echo "Compiling $QJS/$f.c..."
        $CC_C $QJS_CFLAGS -c $QJS/$f.c -o qjs_$f.o
    fi
    JS_OBJS="$JS_OBJS qjs_$f.o"
done
echo "Compiling pocketfox_js.c, pocketfox_jsdom.c..."
$CC_C $JS_FLAGS -std=c89 -isystem $QJS -c pocketfox_js.c -o pocketfox_js.o
$CC_C $JS_FLAGS -std=c89 -I. -isystem $QJS -c pocketfox_jsdom.c -o pocketfox_jsdom.o
JS_OBJS="$JS_OBJS pocketfox_js.o pocketfox_jsdom.o"
echo "Building the document tree (lexbor)..."
CC="$CC_C" ARCH_FLAGS="$C_ARCH" DOM_OPT="-O2 $SDK_FLAGS" ./build_dom.sh
JS_OBJS="$JS_OBJS pocketfox-build/dom/libpocketfox_dom.a"

echo "Compiling pocketfox_skin.m..."
$CC $CFLAGS -c pocketfox_skin.m -o pocketfox_skin.o

echo "Compiling pocketfox_detect.c..."
$CC_C $C_CFLAGS -c pocketfox_detect.c -o pocketfox_detect.o

echo "Compiling pocketfox_layout.m..."
$CC $CFLAGS -c pocketfox_layout.m -o pocketfox_layout.o

echo "Compiling pocketfox_downloads.m..."
$CC $CFLAGS -c pocketfox_downloads.m -o pocketfox_downloads.o

echo "Compiling pocketfox_tiger_gui.m..."
$CC $CFLAGS -c pocketfox_tiger_gui.m -o pocketfox_tiger_gui.o

echo "Linking PocketFox..."
$CC $ARCH_FLAGS $SDK_FLAGS -o PocketFox \
    pocketfox_tiger_gui.o pocketfox_skin.o pocketfox_downloads.o pocketfox_layout.o pocketfox_detect.o pocketfox_http.o pocketfox_cookies.o pocketfox_history.o pocketfox_cache.o pocketfox_render.o pocketfox_ssl_tiger.o \
    $JS_OBJS $C_RUNTIME $LDFLAGS

echo ""
SIZE=$(wc -c < PocketFox | tr -d ' ')
echo "Built: PocketFox ($SIZE bytes)"
file PocketFox 2>/dev/null || true

echo ""
echo "Run with: ./PocketFox"
echo "Done."
