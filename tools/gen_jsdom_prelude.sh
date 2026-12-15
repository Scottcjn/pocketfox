#!/bin/sh
# Regenerate pocketfox_jsdom_prelude.h from pocketfox_jsdom_prelude.js.
#
# The prelude is the JavaScript half of the DOM bindings. It is compiled
# into the browser as a byte array (not a string literal: C89 compilers only
# promise 509 characters per literal). The generated header is checked in,
# so a normal build does not need this script; run it after editing the .js.
# Uses only sh, od and awk (present on Mac OS X 10.4).
set -e
cd "$(dirname "$0")/.."
IN=pocketfox_jsdom_prelude.js
OUT=pocketfox_jsdom_prelude.h
{
    echo "/* Generated from $IN by tools/gen_jsdom_prelude.sh - do not edit. */"
    echo "#ifndef POCKETFOX_JSDOM_PRELUDE_H"
    echo "#define POCKETFOX_JSDOM_PRELUDE_H"
    echo "static const unsigned char pf_jsdom_prelude[] = {"
    od -An -v -tu1 "$IN" | awk '{ for (i = 1; i <= NF; i++) printf "%s,", $i; printf "\n" }'
    echo "0 };"
    echo "#endif"
} > "$OUT.tmp"
mv "$OUT.tmp" "$OUT"
echo "wrote $OUT ($(wc -c < "$IN" | tr -d ' ') bytes of script)"
