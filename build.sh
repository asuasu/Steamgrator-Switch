#!/usr/bin/env bash
# ./build.sh [deps|app|proxy|package|all], see BUILDING.md
# Options: SG_PROXY=ip:port SG_VERSION=1.0 SG_UPDATE_URL=https://...
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")"
ROOT=$PWD OUT=$PWD/out

fetch() {
  local d=app/third_party/$1
  [ "$(cat "$d/.commit" 2>/dev/null)" = "$3" ] && return
  echo "deps: $1 ${3:0:12}"
  rm -rf "$d" && mkdir -p "$d"
  git -C "$d" init -q
  git -C "$d" -c core.autocrlf=false fetch -q --depth 1 "$2" "$3"
  git -C "$d" -c core.autocrlf=false checkout -q FETCH_HEAD
  echo "$3" > "$d/.commit"
}

deps() {
  while read -r name url commit; do
    case $name in ''|'#'*) ;; *) fetch "$name" "$url" "$commit" ;; esac
  done < app/third_party.txt
}

app() {
  : "${DEVKITPRO:?the Switch 2 devkit is not here: run this inside the container (see BUILDING.md)}"
  sha256sum -c --quiet steamgrator/SHA256SUMS
  source "$DEVKITPRO/switch2vars.sh"
  aarch64-none-elf-cmake -S app -B "$OUT/app" -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DSG_PROXY="${SG_PROXY:-}" -DSG_VERSION="${SG_VERSION:-1.0}" -DSG_UPDATE_URL="${SG_UPDATE_URL:-}"
  cmake --build "$OUT/app"
}

proxy() { sh proxy/build.sh "$OUT"; }

package() {
  local sd=$OUT/sd
  rm -rf "$sd" "$OUT/licenses"
  mkdir -p "$sd/switch/steamgrator" "$sd/steamgrator/wine/steam"
  cp "$OUT/app/steamgrator.nro" "$sd/switch/steamgrator/"
  cp steamgrator/steamclient/*.dll app/romfs/cacert.pem "$sd/steamgrator/wine/steam/"
  cp -r licenses "$OUT/licenses"
  cp LICENSE LICENSES.md "$OUT/licenses/"
  (cd "$OUT" && find sd -type f | sort)
}

case ${1:-all} in
  deps|app|proxy|package) "$1" ;;
  all) deps; app; proxy; package ;;
  *) sed -n '2,3s/^# \{0,1\}//p' "$ROOT/build.sh"; exit 2 ;;
esac
