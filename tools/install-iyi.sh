#!/usr/bin/env bash
# Installs the pinned iyi 0.22.0 release for CI and retries a flaky download.
# The installer verifies SHA256SUMS and refuses to unpack an unverified tarball,
# so a retry never installs unchecked bytes. Prefix: IYI_PREFIX, default $HOME/.iyi.
set -euo pipefail
prefix="${IYI_PREFIX:-$HOME/.iyi}"
for attempt in 1 2 3 4; do
  if curl -fsSL https://raw.githubusercontent.com/iyilang/iyi/v0.22.0/install.sh | IYI_VERSION=0.22.0 IYI_PREFIX="$prefix" sh; then
    test -x "$prefix/bin/iyi"
    echo "$prefix/bin" >> "${GITHUB_PATH:-/dev/null}"
    exit 0
  fi
  echo "iyi install attempt $attempt failed; retrying" >&2
  sleep 20
done
exit 1
