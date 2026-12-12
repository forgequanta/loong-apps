#!/usr/bin/env bash
#
# Build the two halves of the libbrowserengine RPC PoC.
#
#   build/be-server                  x86_64 ELF, runs through LATX
#   build/libbrowserengine-proxy.so  loong64 shared object, loaded by koffi
#
# Requires: zig (tested 0.17.1).
#
# This is a research PoC, not the final repack.  The generated proxy only
# implements two functions; the real bridge needs all symbols from
# api-spec.jsonl.

set -euo pipefail
cd "$(dirname "$0")"

command -v zig >/dev/null 2>&1 || {
  echo "zig not found" >&2
  exit 1
}

mkdir -p build

echo "building x86_64 server ..."
zig cc -target x86_64-linux-gnu.2.28 -O2 \
  server.c -ldl -lpthread \
  -Wl,-rpath,'$ORIGIN' \
  -o build/be-server

echo "building loong64 proxy ..."
zig cc -target loongarch64-linux-gnu -O2 -shared -fPIC \
  proxy.c -lpthread \
  -o build/libbrowserengine-proxy.so

echo
file build/be-server build/libbrowserengine-proxy.so
echo
LC_ALL=C readelf -h build/libbrowserengine-proxy.so | grep -E 'Class|Machine|Flags'
echo
echo "done"
