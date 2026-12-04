#!/usr/bin/env bash
# Verify that each memory safety guard is detected when removed independently.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/test" "$tmp/exec"
cp "$here/test/unit.c" "$tmp/test/unit.c"

for mutant in control directory filesystem accounting hybrid pressure ceiling drain; do
  python3 - "$here/exec/runner-exec.c" "$tmp/exec/runner-exec.c" "$mutant" <<'PY'
import hashlib
import pathlib
import sys

source = pathlib.Path(sys.argv[1]).read_text()
mutations = {
    "control": (
        "static int cgroup_control_locked(int dirfd, const char *name, int required,\n                                 uid_t owner) {",
        "static int cgroup_control_locked(int dirfd, const char *name, int required,\n                                 uid_t owner) {\n  return 0;",
    ),
    "directory": (
        "static int cgroup_directory_locked(int dirfd, int version, uid_t owner) {",
        "static int cgroup_directory_locked(int dirfd, int version, uid_t owner) {\n  return 0;",
    ),
    "filesystem": ("if ((unsigned long)fs.f_type !=", "if (0 && (unsigned long)fs.f_type !="),
    "accounting": (
        "static int memory_accounting_proof(const char *dir) {",
        "static int memory_accounting_proof(const char *dir) {\n  return 0;",
    ),
    "hybrid": ("if (is_v1 || !v1)", "if (1)"),
    "pressure": ("if (bytes <= BUDGET_MEMORY_BYTES)", "if (1 || bytes <= BUDGET_MEMORY_BYTES)"),
    "ceiling": ("if (now - memory_pressure_since >= MEMORY_PRESSURE_MAX_MS)",
                "if (0 && now - memory_pressure_since >= MEMORY_PRESSURE_MAX_MS)"),
    "drain": ("static void drain_busy_body(int fd, size_t remaining) {",
              "static void drain_busy_body(int fd, size_t remaining) {\n  return;"),
}
needle, replacement = mutations[sys.argv[3]]
if source.count(needle) != 1:
    raise SystemExit(f"{sys.argv[3]}: expected exactly one mutation site")
mutated = source.replace(needle, replacement, 1)
if mutated == source:
    raise SystemExit(f"{sys.argv[3]}: mutation did not change the source")
pathlib.Path(sys.argv[2]).write_text(mutated)
print(f"{sys.argv[3]}: matched once, source sha256 {hashlib.sha256(mutated.encode()).hexdigest()}")
PY
  gcc -std=gnu11 -O1 -g -fno-omit-frame-pointer \
    -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -Wall -Wextra -Werror -o "$tmp/unit" "$tmp/test/unit.c"
  case "$mutant" in
    control) expected='a group or world writable control file is refused' ;;
    directory) expected='a writable cgroup directory is refused' ;;
    filesystem) expected='a non-cgroup filesystem is refused for both versions' ;;
    accounting) expected='boot refuses a counter that never charges allocations' ;;
    hybrid) expected='v1 memory takes precedence when a v2 entry follows' ;;
    pressure) expected='above budget returns 503 with Retry-After and keeps the instance' ;;
    ceiling) expected='continuous memory pressure replaces the instance at the ceiling' ;;
    drain) expected='a large busy response finishes without TCP reset' ;;
  esac
  if RUNNER_MEMORY_UNIT_ONLY=1 "$tmp/unit" >"$tmp/output" 2>&1; then
    echo "FAIL: $mutant mutation passed" >&2
    exit 1
  fi
  if ! grep -Fxq "FAIL: $expected" "$tmp/output"; then
    echo "FAIL: $mutant failed for the wrong reason" >&2
    cat "$tmp/output" >&2
    exit 1
  fi
  echo "detected $mutant: FAIL: $expected"
done
