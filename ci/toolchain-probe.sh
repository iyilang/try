#!/usr/bin/env bash
# Measures the iyi 0.22.0 toolchain on the CI runner: install, hello and std/http,
# then the same programs after share/iyi/crystal and bin/iyi-daemon are removed.
# Prints one MEASURE line per run (GNU time: elapsed seconds, max RSS in KiB).
set -euo pipefail

IYI_VERSION=0.22.0
PREFIX="${IYI_PREFIX:-$HOME/.iyi}"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

measure() {
  local label=$1; shift
  /usr/bin/time -f "MEASURE $label wall_s=%e max_rss_kib=%M exit=%x" "$@"
}

curl -fsSL "https://raw.githubusercontent.com/iyilang/iyi/v${IYI_VERSION}/install.sh" \
  | IYI_VERSION=$IYI_VERSION IYI_PREFIX="$PREFIX" sh
export PATH="$PREFIX/bin:$PATH"

iyi version
du -sh "$PREFIX/share/iyi/crystal" "$PREFIX/bin/iyi-daemon" "$PREFIX/bin" "$PREFIX/lib" 2>/dev/null || true
ldd "$PREFIX/bin/iyi" 2>/dev/null | sed 's/^/LDD /' || true

cd "$work"
printf 'puts "hello, iyi"\n' > hello.iyi
printf 'import std/http::{HTTP}\nputs "std/http ok"\n' > http.iyi

for pass in with-stdlib without-stdlib; do
  if [ "$pass" = without-stdlib ]; then
    rm -rf "$PREFIX/share/iyi/crystal" "$PREFIX/bin/iyi-daemon"
  fi
  for f in hello http; do
    export IYI_CACHE_DIR="$(mktemp -d)"
    measure "$pass $f fresh-run" iyi run "$f.iyi"
    measure "$pass $f warm-run" iyi run "$f.iyi"
  done
  measure "$pass hello build" iyi build hello.iyi -o hello-bin
  measure "$pass hello built-binary" ./hello-bin
done
