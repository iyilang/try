#!/usr/bin/env bash
# Measures every program through the confined runner and prints a markdown
# table: compile ms, run ms, peak RSS of compile and run, exit, phase.
# Programs: hello, std/http, and every sample the compiler ships
# (share/iyi/samples, the gallery source named in spec section 6).
# Timings come from the runner's own operational log lines, one per request,
# read back in request order. Fresh cache every run; no seeded cache yet.
#
# Usage: runner/ci/measure.sh <image> [out.md]
set -euo pipefail

image=${1:?usage: measure.sh <image> [out.md]}
out=${2:-/dev/stdout}
work=$(mktemp -d)
source "$(dirname "$0")/layout.sh"
trap 'rm -rf "$work"; docker rm -f try-measure >/dev/null 2>&1 || true' EXIT
port=9303

# Extract the compiler's samples from the image.
cid=$(docker create "$image")
docker cp "$cid:/opt/iyi/share/iyi/samples" "$work/samples" >/dev/null
docker rm "$cid" >/dev/null

printf 'puts "hello, iyi"\n' > "$work/hello.iyi"
printf 'import std/http::{HTTP}\nputs "std/http ok"\n' > "$work/std-http.iyi"

programs=("$work/hello.iyi" "$work/std-http.iyi")
for f in "$work"/samples/*.iyi; do programs+=("$f"); done
if [ ! -f "$work/samples/cores.iyi" ]; then
  echo "FAIL: the high-memory compiler sample cores.iyi is missing" >&2
  exit 1
fi
# The shared-root accounting failure occurred during cores compilation.
# Exercise that exact path several times while retaining the same success gate.
if [ "${RUNNER_LAYOUT:-dedicated}" = shared ]; then
  programs+=("$work/samples/cores.iyi" "$work/samples/cores.iyi" "$work/samples/cores.iyi")
fi

docker run -d --name try-measure "${run_opts[@]}" \
  -e RUNNER_MEMORY_DIAGNOSTICS=true -p "$port:9292" "$image" >/dev/null
for _ in $(seq 120); do
  [ "$(curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$port/health")" = 200 ] && break
  sleep 1
done

names=()
for f in "${programs[@]}"; do
  name=$(basename "$f" .iyi)
  names+=("$name")
  jq -n --rawfile source "$f" '{mode: "run", source: $source, wall_ms: 10000}' \
    | curl -s -X POST "http://127.0.0.1:$port/execute" \
        -H 'Content-Type: application/json' --data-binary @- \
    | tee "$work/current-answer.json" \
    | jq -c --arg name "$name" '{name: $name, phase, exit_code, timed_out, stdout_bytes: (.stdout | length), stderr_bytes: (.stderr | length)}' \
    >> "$work/answers.jsonl"
  if [ "$name" = std-http ]; then
    if ! jq -e '.phase == "run" and .exit_code == 0 and
      .timed_out == false and .signal == null and .stdout == "std/http ok\n"' \
      "$work/current-answer.json" >/dev/null; then
      echo "FAIL: representative std/http program did not compile and run" >&2
      cat "$work/current-answer.json" >&2
      docker logs try-measure >&2 2>&1 || true
      exit 1
    fi
    echo "measure: representative std/http program compiled and ran"
  elif [ "$name" = cores ]; then
    if ! jq -e '.phase == "run"' "$work/current-answer.json" >/dev/null; then
      echo "FAIL: the high-memory cores sample did not compile" >&2
      cat "$work/current-answer.json" >&2
      docker logs try-measure >&2 2>&1 || true
      exit 1
    fi
    echo "measure: high-memory cores sample compiled"
  fi
done

docker logs try-measure 2> "$work/log.txt" >/dev/null || true
grep '^runner-exec: mode=' "$work/log.txt" > "$work/timings.txt" || true

{
  echo "| program | phase | exit | compile ms | run ms | compile RSS KiB | run RSS KiB |"
  echo "|---|---|---|---|---|---|---|"
  i=0
  while IFS= read -r line; do
    name=${names[$i]}
    ans=$(sed -n "$((i + 1))p" "$work/answers.jsonl")
    phase=$(printf '%s' "$ans" | jq -r .phase)
    exit_code=$(printf '%s' "$ans" | jq -r '.exit_code // "null"')
    compile_ms=$(printf '%s' "$line" | sed -n 's/.*compile_ms=\([0-9]*\).*/\1/p')
    run_ms=$(printf '%s' "$line" | sed -n 's/.* run_ms=\([0-9]*\).*/\1/p')
    crss=$(printf '%s' "$line" | sed -n 's/.*compile_rss_kib=\([0-9]*\).*/\1/p')
    rrss=$(printf '%s' "$line" | sed -n 's/.*run_rss_kib=\([0-9]*\).*/\1/p')
    echo "| $name | $phase | $exit_code | $compile_ms | $run_ms | $crss | $rrss |"
    i=$((i + 1))
  done < "$work/timings.txt"
} > "$out"

if [ "$(wc -l < "$work/timings.txt")" -ne "${#programs[@]}" ]; then
  echo "measure: ${#programs[@]} programs but $(wc -l < "$work/timings.txt") timing lines" >&2
  exit 1
fi
