#!/bin/sh
# Build tests/test_js.c + pocketfox_js.c + QuickJS and run the tests.
#
#   sh tests/run_js_tests.sh             # host compiler, ASan + UBSan
#   SAN= sh tests/run_js_tests.sh        # no sanitizers (Tiger / Leopard)
#   CC=gcc-4.0 SAN= sh tests/run_js_tests.sh
#   RUN="qemu-ppc -L /path/to/sysroot" CC=powerpc-linux-gnu-gcc SAN= \
#       sh tests/run_js_tests.sh         # cross-built big-endian run
set -e
cd "$(dirname "$0")/.."
CC=${CC:-/usr/bin/cc}
SAN=${SAN--fsanitize=address,undefined -fno-omit-frame-pointer}
OPT=${OPT:--O1 -g}
OUT=${TMPDIR:-/tmp}/pf_test_js.$$
QJS=third_party/quickjs
mkdir -p "$OUT"
trap 'rm -rf "$OUT"' EXIT

QJS_CFLAGS="-std=gnu99 $OPT -fwrapv -DCONFIG_NO_ATOMICS -D_GNU_SOURCE -DCONFIG_VERSION=\"$(cat $QJS/VERSION)\""
for f in quickjs cutils dtoa libregexp libunicode; do
    $CC $QJS_CFLAGS $SAN -c $QJS/$f.c -o "$OUT/$f.o"
done
# the wrapper and the test are C89; engine headers come in as system headers.
# Warning flags newer than Apple gcc 4.0 (-Wvla is gcc 4.3+) only when known.
WARN="-Wall -Wextra -Wdeclaration-after-statement"
if echo 'int x;' | $CC -Wvla -x c -fsyntax-only - >/dev/null 2>&1; then WARN="$WARN -Wvla"; fi
$CC -std=c89 -pedantic $WARN \
    $OPT $SAN -isystem $QJS -c pocketfox_js.c -o "$OUT/pocketfox_js.o"
$CC -std=c89 -Wall $OPT $SAN -I. -c tests/test_js.c -o "$OUT/test_js.o"
$CC $SAN -o "$OUT/test_js" "$OUT"/*.o -lm
$RUN "$OUT/test_js"
