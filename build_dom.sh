#!/bin/sh
# ==============================================================================
# PocketFox DOM library builder
# ==============================================================================
# Builds the HTML5 document tree (pocketfox_dom.c + the vendored lexbor parser
# in third_party/lexbor) into one static library:
#
#     pocketfox-build/dom/libpocketfox_dom.a
#
# Usage:
#   ./build_dom.sh            # build the library (only recompiles what changed)
#   ./build_dom.sh test       # build it, then build and run tests/test_dom.c
#   ./build_dom.sh clean      # delete pocketfox-build/dom
#
# Environment (all optional):
#   CC          compiler, default gcc (Tiger gcc-4.0 / Leopard gcc-4.2)
#   ARCH_FLAGS  e.g. "-arch ppc -mcpu=7450"; guessed from uname when unset
#   DOM_OPT     optimisation flags, default "-O2" (use "-Os" for a smaller app)
#
# Link the browser with the .a placed BEFORE the system libraries. The linker
# only pulls in the parts of lexbor that are really used.
# ==============================================================================

set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$SCRIPT_DIR"

CC="${CC:-gcc}"
DOM_OPT="${DOM_OPT:--O2}"
OUT="pocketfox-build/dom"
LEXBOR="third_party/lexbor/source"
LIB="$OUT/libpocketfox_dom.a"

if [ "$1" = "clean" ]; then
    rm -rf "$OUT"
    echo "[dom] cleaned $OUT"
    exit 0
fi

if [ -z "${ARCH_FLAGS+set}" ]; then
    case "$(uname -m 2>/dev/null || echo unknown)" in
        Power*|ppc*) ARCH_FLAGS="-arch ppc -mcpu=7450" ;;
        *)           ARCH_FLAGS="" ;;
    esac
fi

# -std=gnu99            lexbor is C99; gcc 4.0 has no C11.
# -fno-strict-aliasing  lexbor reaches nodes through casts between struct
#                       types; do not let an old optimiser guess about that.
# -DLEXBOR_STATIC       no dllexport/visibility decoration.
DOM_CFLAGS="$DOM_OPT $ARCH_FLAGS -std=gnu99 -fno-strict-aliasing -DLEXBOR_STATIC -I. -I$LEXBOR"

mkdir -p "$OUT/obj"

# One object per source file; the path becomes part of the name because
# lexbor has many files with the same base name (e.g. several "state.c").
compiled=0
total=0
for src in pocketfox_dom.c $(find "$LEXBOR/lexbor" -name '*.c' | sort); do
    obj="$OUT/obj/$(echo "$src" | sed -e 's|^third_party/lexbor/source/||' -e 's|/|_|g' -e 's|\.c$|.o|')"
    total=$((total + 1))
    if [ ! -f "$obj" ] || [ "$src" -nt "$obj" ] || [ pocketfox_dom.h -nt "$obj" ] || [ "$0" -nt "$obj" ]; then
        $CC $DOM_CFLAGS -c "$src" -o "$obj"
        compiled=$((compiled + 1))
    fi
done

if [ "$compiled" -gt 0 ] || [ ! -f "$LIB" ]; then
    rm -f "$LIB"
    ar rc "$LIB" "$OUT"/obj/*.o
    ranlib "$LIB"
fi

echo "[dom] $LIB ready ($compiled of $total files compiled, flags: $DOM_CFLAGS)"

if [ "$1" = "test" ]; then
    # libm is part of libSystem on Mac OS X; Linux needs -lm.
    case "$(uname -s 2>/dev/null)" in
        Darwin) LIBM="" ;;
        *)      LIBM="-lm" ;;
    esac
    $CC $DOM_OPT $ARCH_FLAGS -std=gnu99 -I. -o "$OUT/test_dom" tests/test_dom.c "$LIB" $LIBM
    "$OUT/test_dom"
    "$OUT/test_dom" --bench 2
fi
