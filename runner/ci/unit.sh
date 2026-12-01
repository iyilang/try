#!/usr/bin/env bash
# Unit checks for the supervisor's parser, diagnostics check, sealed input and
# scratch removal. Built with AddressSanitizer and UBSan, which abort on the
# first defect. Usage: runner/ci/unit.sh
set -euo pipefail

here=$(cd "$(dirname "$0")/.." && pwd)
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
gcc -std=gnu11 -O1 -g -fno-omit-frame-pointer \
  -fsanitize=address,undefined -fno-sanitize-recover=undefined \
  -Wall -Wextra -Werror -o "$out/unit" "$here/test/unit.c"
"$out/unit"
