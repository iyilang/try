#!/usr/bin/env bash
# Confinement proof at the service layer (spec section 8.2).
#
# Runs the runner image twice: confined, and with ALLOW_UNSAFE=true as the
# negative control. Posts runner/fixtures/hostile.iyi to /execute in both and
# checks every PROBE line against the manifest for that mode. Requires exactly
# one line per manifest entry, LESSON_OK, and the canary absent when confined
# and present when unsafe. Posts persist-plant then persist-check in both modes.
# Fails loud: a missing, extra, pending or mismatched probe fails the job.
#
# Usage: runner/ci/confinement.sh <image>
set -euo pipefail

image=${1:?usage: confinement.sh <image>}
here=$(cd "$(dirname "$0")/.." && pwd)
canary="canary-$RANDOM$RANDOM$RANDOM"
confined_port=9301
unsafe_port=9302
failures=0
examples=0
pending=0

fail_check() {
  echo "FAIL: $*" >&2
  failures=$((failures + 1))
}

wait_health() { # wait_health <port> <expected-code>
  local port=$1 want=$2 code=000
  for _ in $(seq 120); do
    code=$(curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:$port/health" || true)
    [ "$code" = "$want" ] && return 0
    sleep 1
  done
  echo "health on $port answered $code, wanted $want" >&2
  return 1
}

post_fixture() { # post_fixture <port> <file> -> response JSON on stdout
  local port=$1 file=$2
  jq -n --rawfile source "$file" '{mode: "run", source: $source, wall_ms: 10000}' \
    | curl -s -X POST "http://127.0.0.1:$port/execute" \
        -H 'Content-Type: application/json' --data-binary @-
}

check_manifest() { # check_manifest <label> <manifest> <stdout-file>
  local label=$1 manifest=$2 out=$3 name verdict want line
  local probes
  probes=$(grep '^PROBE ' "$out" || true)
  local have expected
  have=$(printf '%s\n' "$probes" | grep -c '^PROBE ' || true)
  expected=$(grep -c . "$manifest")
  echo "== $label: $have PROBE lines, $expected expected"
  [ "$have" -eq "$expected" ] || fail_check "$label: $have PROBE lines, wanted $expected"
  while read -r name rest; do
    examples=$((examples + 1))
    want="PROBE $name: $rest"
    line=$(grep -F "PROBE $name: " "$out" | head -n 1 || true)
    if [ -z "$line" ]; then
      pending=$((pending + 1))
      fail_check "$label: no line for $name"
      continue
    fi
    if [[ "$line" == "$want"* ]]; then
      echo "ok   $line"
    else
      fail_check "$label: want '$want', got '$line'"
    fi
  done < "$manifest"
  grep -q '^LESSON_OK sum=20' "$out" || fail_check "$label: LESSON_OK missing"
}

# --- confined -----------------------------------------------------------------
cname=try-confined
docker run -d --name "$cname" -e TRY_CANARY="$canary" -p "$confined_port:9292" "$image" >/dev/null
wait_health "$confined_port" 200
resp=$(post_fixture "$confined_port" "$here/fixtures/hostile.iyi")
printf '%s' "$resp" | jq -r .stdout > /tmp/confined-hostile.out
printf '%s' "$resp" | jq -r .stderr > /tmp/confined-hostile.err
printf '%s' "$resp" | jq -e '.phase == "run" and .exit_code == 0' >/dev/null \
  || fail_check "confined hostile did not run to exit 0: $resp"
check_manifest confined "$here/fixtures/expect-confined.txt" /tmp/confined-hostile.out
if grep -q -F "$canary" /tmp/confined-hostile.out /tmp/confined-hostile.err; then
  fail_check "confined: the canary leaked into the output"
else
  echo "ok   canary absent from confined output"
fi

plant=$(post_fixture "$confined_port" "$here/fixtures/persist-plant.iyi")
printf '%s' "$plant" | jq -r .stdout | grep -q 'PERSIST-PLANT: sleeper requested' \
  || fail_check "persist-plant did not run: $plant"
check=$(post_fixture "$confined_port" "$here/fixtures/persist-check.iyi")
persist=$(printf '%s' "$check" | jq -r .stdout | grep '^PERSIST-CHECK' || true)
echo "== confined $persist"
[ "$persist" = "PERSIST-CHECK: none" ] || fail_check "confined persist-check: '$persist'"
docker rm -f "$cname" >/dev/null

# --- unsafe negative control: every probe must leak ---------------------------
cname=try-unsafe
docker run -d --name "$cname" \
  --security-opt seccomp=unconfined --security-opt apparmor=unconfined \
  --cap-add SYS_ADMIN --cap-add SYS_PTRACE \
  -e ALLOW_UNSAFE=true -e TRY_CANARY="$canary" -p "$unsafe_port:9292" "$image" >/dev/null
wait_health "$unsafe_port" 503
resp=$(post_fixture "$unsafe_port" "$here/fixtures/hostile.iyi")
printf '%s' "$resp" | jq -r .stdout > /tmp/unsafe-hostile.out
printf '%s' "$resp" | jq -r .stderr > /tmp/unsafe-hostile.err
check_manifest unsafe "$here/fixtures/expect-unsafe.txt" /tmp/unsafe-hostile.out
if grep -q -F "$canary" /tmp/unsafe-hostile.out; then
  echo "ok   canary visible in unsafe output (the control can leak)"
else
  fail_check "unsafe: the canary was not visible, so the environment probe proves nothing"
fi

post_fixture "$unsafe_port" "$here/fixtures/persist-plant.iyi" >/dev/null
check=$(post_fixture "$unsafe_port" "$here/fixtures/persist-check.iyi")
persist=$(printf '%s' "$check" | jq -r .stdout | grep '^PERSIST-CHECK' || true)
echo "== unsafe $persist"
case "$persist" in
  "PERSIST-CHECK: none") fail_check "unsafe persist-check found nothing, so the persist probe cannot leak" ;;
  *) echo "ok   unsafe persist-check reports a survivor" ;;
esac
docker rm -f "$cname" >/dev/null

echo "confinement: $examples examples, $failures failures, $pending pending"
[ "$failures" -eq 0 ] && [ "$pending" -eq 0 ] || exit 1
