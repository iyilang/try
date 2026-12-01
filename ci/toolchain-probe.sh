#!/usr/bin/env bash
# Measures the iyi 0.22.0 toolchain on the CI runner: install, hello, std/http,
# and the same programs after share/iyi/crystal and bin/iyi-daemon are removed.
# Prints one line per measurement so the PR can quote them.
set -euo pipefail

IYI_VERSION=0.22.0
PREFIX="${IYI_PREFIX:-$HOME/.iyi}"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

measure() {
  # measure <label> <command...>: prints wall ms and max RSS in KiB (GNU time).
  local label=$1; shift
  /usr/bin/time -f "MEASURE $label wall_ms=%e max_rss_kib=%M exit=%x" "$@"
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
    for cache in fresh warm; do
      if [ "$cache" = fresh ]; then
        export IYI_CACHE_DIR="$(mktemp -d)"
      fi
      measure "$pass $f $cache run" iyi run "$f.iyi"
    done
  done
  measure "$pass hello build" iyi build hello.iyi -o hello-bin
  measure "$pass hello build-run" ./hello-bin
done
