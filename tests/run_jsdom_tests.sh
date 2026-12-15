#!/bin/sh
# Build tests/test_jsdom.c + pocketfox_jsdom.c + pocketfox_js.c + QuickJS +
# pocketfox_dom.c + lexbor and run the tests.
#
#   sh tests/run_jsdom_tests.sh            # host compiler, ASan + UBSan
#   SAN= sh tests/run_jsdom_tests.sh       # no sanitizers (Tiger / Leopard)
#   CC=gcc-4.0 SAN= sh tests/run_jsdom_tests.sh
#   RUN="qemu-ppc -L /path/to/sysroot" CC=powerpc-linux-gnu-gcc SAN= \
#       sh tests/run_jsdom_tests.sh        # cross-built big-endian run
#   KEEP=dir ...                           # keep objects in dir (faster reruns)
set -e
cd "$(dirname "$0")/.."
CC=${CC:-/usr/bin/cc}
SAN=${SAN--fsanitize=address,undefined -fno-omit-frame-pointer}
OPT=${OPT:--O1 -g}
if [ -n "$KEEP" ]; then
    OUT=$KEEP
else
    OUT=${TMPDIR:-/tmp}/pf_test_jsdom.$$
    trap 'rm -rf "$OUT"' EXIT
fi
QJS=third_party/quickjs
LEXBOR=third_party/lexbor/source
mkdir -p "$OUT"

case "$(uname -s 2>/dev/null)" in
    Darwin) LIBM="" ;;
    *)      LIBM="-lm" ;;
esac

# engine (minutes on a G4: only rebuilt when missing or stale)
QJS_CFLAGS="-std=gnu99 $OPT -fwrapv -DCONFIG_NO_ATOMICS -D_GNU_SOURCE -DCONFIG_VERSION=\"$(cat $QJS/VERSION)\""
for f in quickjs cutils dtoa libregexp libunicode; do
    if [ ! -f "$OUT/qjs_$f.o" ] || [ $QJS/$f.c -nt "$OUT/qjs_$f.o" ]; then
        $CC $QJS_CFLAGS $SAN -c $QJS/$f.c -o "$OUT/qjs_$f.o"
    fi
done

# document tree: pocketfox_dom.c + lexbor, same flags as build_dom.sh
DOM_CFLAGS="$OPT -std=gnu99 -fno-strict-aliasing -DLEXBOR_STATIC -I. -I$LEXBOR"
if [ ! -f "$OUT/libdom.a" ] || [ pocketfox_dom.c -nt "$OUT/libdom.a" ]; then
    mkdir -p "$OUT/dom"
    for src in pocketfox_dom.c $(find "$LEXBOR/lexbor" -name '*.c' | sort); do
        obj="$OUT/dom/$(echo "$src" | sed -e 's|^third_party/lexbor/source/||' -e 's|/|_|g' -e 's|\.c$|.o|')"
        $CC $DOM_CFLAGS $SAN -c "$src" -o "$obj"
    done
    rm -f "$OUT/libdom.a"
    ar rc "$OUT/libdom.a" "$OUT"/dom/*.o
    ranlib "$OUT/libdom.a"
fi

# our own code is C89; engine headers come in as system headers.
# Warning flags newer than Apple gcc 4.0 (-Wvla is gcc 4.3+) only when known.
WARN="-Wall -Wextra -Wdeclaration-after-statement"
if echo 'int x;' | $CC -Wvla -x c -fsyntax-only - >/dev/null 2>&1; then WARN="$WARN -Wvla"; fi
$CC -std=c89 -pedantic $WARN $OPT $SAN -isystem $QJS -c pocketfox_js.c -o "$OUT/pocketfox_js.o"
$CC -std=c89 -pedantic $WARN $OPT $SAN -I. -isystem $QJS -c pocketfox_jsdom.c -o "$OUT/pocketfox_jsdom.o"
$CC -std=c89 -Wall $OPT $SAN -I. -c tests/test_jsdom.c -o "$OUT/test_jsdom.o"
$CC $SAN -o "$OUT/test_jsdom" "$OUT/test_jsdom.o" "$OUT/pocketfox_jsdom.o" \
    "$OUT/pocketfox_js.o" "$OUT"/qjs_*.o "$OUT/libdom.a" $LIBM
$RUN "$OUT/test_jsdom" "$@"
