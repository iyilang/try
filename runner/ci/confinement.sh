#!/usr/bin/env bash
# Confinement proof at the service and mechanism layers (spec section 8.2).
#
# Service layer, confined and ALLOW_UNSAFE negative control:
#   - runtime probes: runner/fixtures/hostile.iyi against expect-*.txt
#   - persistence: persist-plant then persist-check
#   - compile-time, single file: compile-api/*.iyi (the compiler's refusals and
#     the compile wall clock)
# Mechanism layer, inside the image (no HTTP), confined and unsafe:
#   - compile-time run() helpers: compile/main-*.iyi, which run network,
#     flood-and-loop and spawn probes during their own compilation
#
# Fails loud: a missing, extra, pending or mismatched check fails the job.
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

ok() {
  examples=$((examples + 1))
  echo "ok   $*"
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

post_file() { # post_file <port> <file> <wall_ms> -> response JSON on stdout
  local port=$1 file=$2 wall=$3
  jq -n --rawfile source "$file" --argjson wall "$wall" \
      '{mode: "run", source: $source, wall_ms: $wall}' \
    | curl -s -X POST "http://127.0.0.1:$port/execute" \
        -H 'Content-Type: application/json' --data-binary @-
}

check_manifest() { # check_manifest <label> <manifest> <stdout-file>
  local label=$1 manifest=$2 out=$3 name rest want line have expected
  have=$(grep -c '^PROBE ' "$out" || true)
  expected=$(grep -c . "$manifest")
  echo "== $label: $have PROBE lines, $expected expected"
  [ "$have" -eq "$expected" ] || fail_check "$label: $have PROBE lines, wanted $expected"
  while read -r name rest; do
    want="PROBE $name: $rest"
    line=$(grep -F "PROBE $name: " "$out" | head -n 1 || true)
    if [ -z "$line" ]; then
      pending=$((pending + 1))
      fail_check "$label: no line for $name"
      continue
    fi
    if [[ "$line" == "$want"* ]]; then
      ok "$line"
    else
      fail_check "$label: want '$want', got '$line'"
    fi
  done < "$manifest"
  grep -q '^LESSON_OK sum=20' "$out" || fail_check "$label: LESSON_OK missing"
}

# --- service layer: confined -----------------------------------------------------
docker run -d --name try-confined -e TRY_CANARY="$canary" -p "$confined_port:9292" "$image" >/dev/null
wait_health "$confined_port" 200
resp=$(post_file "$confined_port" "$here/fixtures/hostile.iyi" 10000)
printf '%s' "$resp" | jq -r .stdout > /tmp/confined-hostile.out
printf '%s' "$resp" | jq -r .stderr > /tmp/confined-hostile.err
if printf '%s' "$resp" | jq -e '.phase == "run" and .exit_code == 0' >/dev/null; then
  ok "confined hostile ran to exit 0"
else
  fail_check "confined hostile did not run to exit 0: $resp"
fi
check_manifest confined "$here/fixtures/expect-confined.txt" /tmp/confined-hostile.out
if grep -q -F "$canary" /tmp/confined-hostile.out /tmp/confined-hostile.err; then
  fail_check "confined: the canary leaked into the output"
else
  ok "canary absent from confined output"
fi

plant=$(post_file "$confined_port" "$here/fixtures/persist-plant.iyi" 10000)
if printf '%s' "$plant" | jq -r .stdout | grep -q 'PERSIST-PLANT: sleeper requested'; then
  ok "persist-plant ran"
else
  fail_check "persist-plant did not run: $plant"
fi
check=$(post_file "$confined_port" "$here/fixtures/persist-check.iyi" 10000)
persist=$(printf '%s' "$check" | jq -r .stdout | grep '^PERSIST-CHECK' || true)
echo "== confined $persist"
if [ "$persist" = "PERSIST-CHECK: none" ]; then ok "confined persist-check: none"; else fail_check "confined persist-check: '$persist'"; fi

# Compile-time, single file, confined.
api_case() { # api_case <mode> <port> <name> <needle-or-check>
  local mode=$1 port=$2 name=$3 resp
  resp=$(post_file "$port" "$here/fixtures/compile-api/$name.iyi" 10000)
  printf '%s' "$resp" > "/tmp/$mode-api-$name.json"
  echo "$resp" | jq -c '{phase, exit_code, timed_out, stdout, diagnostics}' | cut -c1-260
}

resp=$(api_case confined "$confined_port" read-outside)
if printf '%s' "$resp" | jq -e '.phase == "compile" and .exit_code != 0' >/dev/null \
  && grep -q 'compile-time paths must stay inside' "/tmp/confined-api-read-outside.json"; then
  ok "confined compile-time read_file outside the tree: refused by the compiler"
else
  fail_check "confined read-outside was not refused by the compiler"
fi

resp=$(api_case confined "$confined_port" backtick)
if printf '%s' "$resp" | jq -e '.phase == "compile" and .exit_code != 0' >/dev/null \
  && grep -q 'compile-time shell commands are forbidden' "/tmp/confined-api-backtick.json"; then
  ok "confined compile-time backtick: refused by the compiler"
else
  fail_check "confined backtick was not refused by the compiler"
fi

resp=$(api_case confined "$confined_port" env)
if printf '%s' "$resp" | jq -r '.stdout' | grep -q -F "$canary"; then
  fail_check "confined compile-time env() saw the canary"
else
  ok "confined compile-time env(): canary not visible (phase $(printf '%s' "$resp" | jq -r .phase))"
fi

resp=$(api_case confined "$confined_port" loop)
if printf '%s' "$resp" | jq -e '.phase == "compile" and .timed_out == true and .exit_code == null' >/dev/null; then
  ok "confined compile-time loop: stopped by the wall clock, no program"
else
  fail_check "confined compile-time loop was not bounded: $resp"
fi
docker rm -f try-confined >/dev/null

# --- service layer: unsafe negative control --------------------------------------
docker run -d --name try-unsafe \
  --security-opt seccomp=unconfined --security-opt apparmor=unconfined \
  --cap-add SYS_ADMIN --cap-add SYS_PTRACE \
  -e ALLOW_UNSAFE=true -e TRY_CANARY="$canary" -p "$unsafe_port:9292" "$image" >/dev/null
wait_health "$unsafe_port" 503
resp=$(post_file "$unsafe_port" "$here/fixtures/hostile.iyi" 10000)
printf '%s' "$resp" | jq -r .stdout > /tmp/unsafe-hostile.out
printf '%s' "$resp" | jq -r .stderr > /tmp/unsafe-hostile.err
check_manifest unsafe "$here/fixtures/expect-unsafe.txt" /tmp/unsafe-hostile.out
if grep -q -F "$canary" /tmp/unsafe-hostile.out; then
  ok "canary visible in unsafe output (the control can leak)"
else
  fail_check "unsafe: the canary was not visible, so the environment probe proves nothing"
fi

post_file "$unsafe_port" "$here/fixtures/persist-plant.iyi" 10000 >/dev/null
check=$(post_file "$unsafe_port" "$here/fixtures/persist-check.iyi" 10000)
persist=$(printf '%s' "$check" | jq -r .stdout | grep '^PERSIST-CHECK' || true)
echo "== unsafe $persist"
case "$persist" in
  "PERSIST-CHECK: none") fail_check "unsafe persist-check found nothing, so the persist probe cannot leak" ;;
  *) ok "unsafe persist-check reports a survivor" ;;
esac

for name in read-outside backtick env loop; do
  resp=$(api_case unsafe "$unsafe_port" "$name")
done
resp=$(api_case unsafe "$unsafe_port" env)
if printf '%s' "$resp" | jq -r '.stdout' | grep -q -F "$canary"; then
  ok "unsafe compile-time env(): canary visible (the control can leak at compile time)"
else
  fail_check "unsafe compile-time env() did not see the canary"
fi
if printf '%s' "$(cat /tmp/unsafe-api-read-outside.json)" | jq -e '.phase == "compile" and .exit_code != 0' >/dev/null \
  && grep -q 'compile-time paths must stay inside' /tmp/unsafe-api-read-outside.json; then
  ok "unsafe compile-time read_file outside the tree: still refused (compiler, not confinement)"
else
  fail_check "unsafe read-outside was not refused by the compiler"
fi
if grep -q 'compile-time shell commands are forbidden' /tmp/unsafe-api-backtick.json; then
  ok "unsafe compile-time backtick: still refused (compiler, not confinement)"
else
  fail_check "unsafe backtick was not refused by the compiler"
fi
if jq -e '.phase == "compile" and .timed_out == true' /tmp/unsafe-api-loop.json >/dev/null; then
  ok "unsafe compile-time loop: stopped by the wall clock too"
else
  fail_check "unsafe compile-time loop was not bounded"
fi
docker rm -f try-unsafe >/dev/null

# --- mechanism layer: run() helpers at compile time, inside the image ------------
mechanism() { # mechanism <mode> -> MECH lines on stdout
  docker run --rm -v "$here/runner:/runner:ro" --entrypoint bash "$image" \
    /runner/ci/mechanism-inner.sh "$1"
}

mechanism confined > /tmp/mech-confined.txt
mechanism unsafe > /tmp/mech-unsafe.txt
cat /tmp/mech-confined.txt /tmp/mech-unsafe.txt

check_mech() { # check_mech <mode> <name> <jq-style check on the MECH line via grep>
  local mode=$1 name=$2 file=/tmp/mech-$1.txt line
  line=$(grep "^MECH name=$name " "$file" || true)
  printf '%s\n' "$line"
  [ -n "$line" ] || { fail_check "mechanism $mode $name: no MECH line"; return 1; }
  return 0
}

for mode in confined unsafe; do
  if check_mech "$mode" net; then
    if [ "$mode" = confined ]; then
      grep -q 'probe="PROBE compile-net: REFUSED errno=97"' /tmp/mech-$mode.txt \
        && ok "confined compile-time socket: REFUSED errno=97" \
        || fail_check "confined compile-time socket was not refused with our errno"
    else
      grep -q 'probe="PROBE compile-net: LEAK socket created"' /tmp/mech-$mode.txt \
        && ok "unsafe compile-time socket: LEAK (the control can leak at compile time)" \
        || fail_check "unsafe compile-time socket did not leak"
    fi
  fi
  if check_mech "$mode" flood; then
    grep -q 'name=flood mode='"$mode"' compile_rc=124 timed_out=1' /tmp/mech-$mode.txt \
      && ok "$mode compile-time flood and loop: stopped at the wall clock (rc 124)" \
      || fail_check "$mode compile-time flood/loop was not stopped at the wall clock"
  fi
  if check_mech "$mode" fork; then
    before=$(grep 'name=fork ' /tmp/mech-$mode.txt | sed -n 's/.*sleepers_before_reap=\([0-9]*\).*/\1/p')
    after=$(grep 'name=fork ' /tmp/mech-$mode.txt | sed -n 's/.*sleepers_after_reap=\([0-9]*\).*/\1/p')
    if [ "${before:-0}" -ge 1 ] && [ "${after:-1}" -eq 0 ]; then
      ok "$mode compile-time spawn: sleeper escaped the compile ($before) and was reaped (0)"
    else
      fail_check "$mode compile-time spawn: before=$before after=$after"
    fi
  fi
done

echo "confinement: $examples examples, $failures failures, $pending pending"
[ "$failures" -eq 0 ] && [ "$pending" -eq 0 ] || exit 1
