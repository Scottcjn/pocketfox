#!/bin/sh
# Build tests/test_http.c with sanitizers and run it against the local test
# server. Usage: tests/run_http_tests.sh [port]
set -e
cd "$(dirname "$0")/.."
PORT=${1:-8765}
OUT=${TMPDIR:-/tmp}/pf_test_http.$$
CC=${CC:-cc}
$CC -std=c99 -D_DEFAULT_SOURCE -g -Wall -fsanitize=address,undefined \
    -o "$OUT" tests/test_http.c pocketfox_http.c pocketfox_cookies.c pocketfox_ssl_tiger.c -lz -lpthread
python3 tests/http_test_server.py "$PORT" & SRV=$!
trap 'kill $SRV 2>/dev/null; rm -f "$OUT"' EXIT
sleep 1
"$OUT" "$PORT"
