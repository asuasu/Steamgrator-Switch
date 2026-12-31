#!/bin/sh
# Usage: proxy/build.sh [output folder]
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$here/../out}
mkdir -p "$out"
out=$(cd "$out" && pwd)
for c in x86_64-w64-mingw32-clang++ x86_64-w64-mingw32-g++; do
  command -v $c >/dev/null 2>&1 && { CXX=${CXX:-$c}; break; }
done
[ -n "${CXX:-}" ] || { echo "proxy/build.sh: x86_64-w64-mingw32-clang++ or -g++ not found" >&2; exit 1; }
cd "$here"
x86_64-w64-mingw32-windres proxy.rc -O coff -o "$out/proxy.res.o"
"$CXX" -x c -O2 -w -c -o "$out/zstd.o" zstd/zstd.c
"$CXX" -std=c++17 -O2 -Wall -Wextra -static -s -o "$out/steamgrator-proxy.exe" proxy.cpp library.cpp "$out/zstd.o" "$out/proxy.res.o" -lws2_32 -liphlpapi -lshell32 -ladvapi32
rm -f "$out/proxy.res.o" "$out/zstd.o"
echo "$out/steamgrator-proxy.exe"
