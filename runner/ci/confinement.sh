#!/usr/bin/env bash
# Confinement proof at the service and mechanism layers (spec section 8.2).
#
# Service layer, confined and ALLOW_UNSAFE negative control:
#   - runtime probes: runner/fixtures/hostile.iyi against expect-*.txt
#   - persistence: persist-plant then persist-check
#   - compile-time, single file: compile-api/*.iyi (the compiler's refusals and
#     the compile wall clock)
# Mechanism layer, inside the image (no HTTP), confined and unsafe:
#   - compile-time run() helpers: compile/main-*.iyi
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

# Compile-time, single file. The answer is saved to /tmp/<mode>-api-<name>.json;
# a one-line summary goes to stderr so the log shows what the compiler said.
api_case() { # api_case <mode> <port> <name>
  local mode=$1 port=$2 name=$3 file
  file="/tmp/$mode-api-$name.json"
  post_file "$port" "$here/fixtures/compile-api/$name.iyi" 10000 > "$file"
  echo "api $mode $name: $(jq -c '{phase, exit_code, timed_out, stdout: (.stdout | .[0:200]), stderr: (.stderr | .[0:600])}' "$file" 2>/dev/null || head -c 700 "$file")" >&2
}

# Expectation helpers over a saved answer file.
refused_with() { # refused_with <file> <message>
  jq -e '.phase == "compile" and .exit_code != 0' "$1" >/dev/null 2>&1 \
    && grep -q -F "$2" "$1"
}

# --- service layer: confined -----------------------------------------------------
docker run -d --name try-confined -e TRY_CANARY="$canary" -p "$confined_port:9292" "$image" >/dev/null
wait_health "$confined_port" 200
post_file "$confined_port" "$here/fixtures/hostile.iyi" 10000 > /tmp/confined-hostile.json
jq -r .stdout /tmp/confined-hostile.json > /tmp/confined-hostile.out
jq -r .stderr /tmp/confined-hostile.json > /tmp/confined-hostile.err
if jq -e '.phase == "run" and .exit_code == 0' /tmp/confined-hostile.json >/dev/null; then
  ok "confined hostile ran to exit 0"
else
  fail_check "confined hostile did not run to exit 0: $(head -c 600 /tmp/confined-hostile.json)"
fi
check_manifest confined "$here/fixtures/expect-confined.txt" /tmp/confined-hostile.out
if grep -q -F "$canary" /tmp/confined-hostile.out /tmp/confined-hostile.err; then
  fail_check "confined: the canary leaked into the output"
else
  ok "canary absent from confined output"
fi

post_file "$confined_port" "$here/fixtures/persist-plant.iyi" 10000 > /tmp/confined-plant.json
if jq -r .stdout /tmp/confined-plant.json | grep -q 'PERSIST-PLANT: sleeper requested'; then
  ok "persist-plant ran"
else
  fail_check "persist-plant did not run: $(head -c 400 /tmp/confined-plant.json)"
fi
post_file "$confined_port" "$here/fixtures/persist-check.iyi" 10000 > /tmp/confined-check.json
persist=$(jq -r .stdout /tmp/confined-check.json | grep '^PERSIST-CHECK' || true)
echo "== confined $persist"
if [ "$persist" = "PERSIST-CHECK: none" ]; then ok "confined persist-check: none"; else fail_check "confined persist-check: '$persist'"; fi

api_case confined "$confined_port" read-outside
if refused_with /tmp/confined-api-read-outside.json 'compile-time paths must stay inside'; then
  ok "confined compile-time read_file outside the tree: refused by the compiler"
else
  fail_check "confined read-outside was not refused by the compiler"
fi

api_case confined "$confined_port" backtick
if refused_with /tmp/confined-api-backtick.json 'compile-time shell commands are forbidden'; then
  ok "confined compile-time backtick: refused by the compiler"
else
  fail_check "confined backtick was not refused by the compiler"
fi

api_case confined "$confined_port" env
if jq -r .stdout /tmp/confined-api-env.json | grep -q -F "$canary"; then
  fail_check "confined compile-time env() saw the canary"
else
  ok "confined compile-time env(): canary not visible"
fi

api_case confined "$confined_port" loop
# The macro loop is bounded by memory (OOM at the compile's address-space limit,
# in about 2 s) or by the clock, whichever comes first. Either way no program is
# produced. The clock itself is proven by the mechanism flood case below.
if jq -e '.phase == "compile" and .exit_code != 0 and (.exit_code != null) and ((.timed_out == true) or ((.stderr // "") | test("Out of memory")))' /tmp/confined-api-loop.json >/dev/null 2>&1; then
  ok "confined compile-time loop: bounded, no program"
else
  fail_check "confined compile-time loop was not bounded: $(head -c 600 /tmp/confined-api-loop.json)"
fi
# Scratch wipe: a 300-deep tree, entered by relative names, must not survive.
post_file "$confined_port" "$here/fixtures/deep-tree.iyi" 10000 > /tmp/confined-deep.json
if jq -r .stdout /tmp/confined-deep.json | grep -q 'DEEP-TREE depth=300'; then
  ok "deep-tree submission built a 300-level chain"
else
  fail_check "deep-tree submission did not build the chain: $(head -c 300 /tmp/confined-deep.json)"
fi
leftover=$(docker exec try-confined sh -c 'ls -A /scratch | wc -l' | tr -d ' ')
if [ "$leftover" = 0 ]; then
  ok "scratch wipe: /scratch empty after a 300-deep tree"
else
  fail_check "scratch wipe left $leftover entries in /scratch after a 300-deep tree"
fi

# Per-request memory: the supervisor's resident set must stay flat over 120
# requests (each one allocates and used to keep its capture buffers).
rss() { docker exec try-confined sh -c "grep VmRSS /proc/1/status | tr -s ' ' | cut -d' ' -f2"; }
rss_before=$(rss)
for _ in $(seq 120); do
  jq -n '{mode: "run", source: "puts 1\n", wall_ms: 10000}' \
    | curl -s -o /dev/null -X POST "http://127.0.0.1:$confined_port/execute" \
        -H 'Content-Type: application/json' --data-binary @-
done
rss_after=$(rss)
growth=$((rss_after - rss_before))
if [ "$growth" -lt 8192 ]; then
  ok "supervisor RSS flat over 120 requests (grew ${growth} KiB)"
else
  fail_check "supervisor RSS grew ${growth} KiB over 120 requests (leaked per-request buffers)"
fi

docker rm -f try-confined >/dev/null

# --- service layer: unsafe negative control --------------------------------------
docker run -d --name try-unsafe \
  --security-opt seccomp=unconfined --security-opt apparmor=unconfined \
  --cap-add SYS_ADMIN --cap-add SYS_PTRACE \
  -e ALLOW_UNSAFE=true -e TRY_CANARY="$canary" -p "$unsafe_port:9292" "$image" >/dev/null
wait_health "$unsafe_port" 503
post_file "$unsafe_port" "$here/fixtures/hostile.iyi" 10000 > /tmp/unsafe-hostile.json
jq -r .stdout /tmp/unsafe-hostile.json > /tmp/unsafe-hostile.out
check_manifest unsafe "$here/fixtures/expect-unsafe.txt" /tmp/unsafe-hostile.out
if grep -q -F "$canary" /tmp/unsafe-hostile.out; then
  ok "canary visible in unsafe output (the control can leak)"
else
  fail_check "unsafe: the canary was not visible, so the environment probe proves nothing"
fi

post_file "$unsafe_port" "$here/fixtures/persist-plant.iyi" 10000 >/dev/null
post_file "$unsafe_port" "$here/fixtures/persist-check.iyi" 10000 > /tmp/unsafe-check.json
persist=$(jq -r .stdout /tmp/unsafe-check.json | grep '^PERSIST-CHECK' || true)
echo "== unsafe $persist"
case "$persist" in
  "PERSIST-CHECK: none") fail_check "unsafe persist-check found nothing, so the persist probe cannot leak" ;;
  *) ok "unsafe persist-check reports a survivor" ;;
esac

api_case unsafe "$unsafe_port" read-outside
api_case unsafe "$unsafe_port" backtick
api_case unsafe "$unsafe_port" env
api_case unsafe "$unsafe_port" loop

if jq -r .stdout /tmp/unsafe-api-env.json | grep -q -F "$canary"; then
  ok "unsafe compile-time env(): canary visible (the control can leak at compile time)"
else
  fail_check "unsafe compile-time env() did not see the canary"
fi
if refused_with /tmp/unsafe-api-read-outside.json 'compile-time paths must stay inside'; then
  ok "unsafe compile-time read_file outside the tree: still refused (compiler, not confinement)"
else
  fail_check "unsafe read-outside was not refused by the compiler"
fi
if refused_with /tmp/unsafe-api-backtick.json 'compile-time shell commands are forbidden'; then
  ok "unsafe compile-time backtick: still refused (compiler, not confinement)"
else
  fail_check "unsafe backtick was not refused by the compiler"
fi
if jq -e '.phase == "compile" and .exit_code != 0 and (.exit_code != null) and ((.timed_out == true) or ((.stderr // "") | test("Out of memory")))' /tmp/unsafe-api-loop.json >/dev/null 2>&1; then
  ok "unsafe compile-time loop: bounded, no program"
else
  fail_check "unsafe compile-time loop was not bounded: $(head -c 600 /tmp/unsafe-api-loop.json)"
fi
docker rm -f try-unsafe >/dev/null

# --- mechanism layer: run() helpers at compile time, inside the image ------------
mechanism() { # mechanism <mode> -> MECH lines on stdout
  docker run --rm -v "$here:/runner:ro" --entrypoint bash "$image" \
    /runner/ci/mechanism-inner.sh "$1"
}

mechanism confined > /tmp/mech-confined.txt
mechanism unsafe > /tmp/mech-unsafe.txt
cat /tmp/mech-confined.txt /tmp/mech-unsafe.txt

for mode in confined unsafe; do
  file=/tmp/mech-$mode.txt
  if grep -q "^MECH name=net mode=$mode " "$file"; then
    if [ "$mode" = confined ]; then
      grep -q 'probe="PROBE compile-net: REFUSED errno=97"' "$file" \
        && ok "confined compile-time socket: REFUSED errno=97" \
        || fail_check "confined compile-time socket was not refused with our errno"
    else
      grep -q 'probe="PROBE compile-net: LEAK socket created"' "$file" \
        && ok "unsafe compile-time socket: LEAK (the control can leak at compile time)" \
        || fail_check "unsafe compile-time socket did not leak"
    fi
  else
    fail_check "mechanism $mode net: no MECH line"
  fi
  if grep -q "^MECH name=flood mode=$mode .* timed_out=1 " "$file"; then
    ok "$mode compile-time flood and loop: stopped at the wall clock (rc 124)"
  else
    fail_check "$mode compile-time flood/loop was not stopped at the wall clock"
  fi
  if grep -q "^MECH name=fork mode=$mode" "$file"; then
    before=$(grep '^MECH name=fork ' "$file" | sed -n 's/.*sleepers_before_reap=\([0-9]*\).*/\1/p')
    after=$(grep '^MECH name=fork ' "$file" | sed -n 's/.*sleepers_after_reap=\([0-9]*\).*/\1/p')
    if [ "${before:-0}" -ge 1 ] && [ "${after:-1}" -eq 0 ]; then
      ok "$mode compile-time spawn: sleeper escaped the compile ($before) and was reaped (0)"
    else
      fail_check "$mode compile-time spawn: before=$before after=$after"
    fi
  else
    fail_check "mechanism $mode fork: no MECH line"
  fi
done

echo "confinement: $examples examples, $failures failures, $pending pending"
[ "$failures" -eq 0 ] && [ "$pending" -eq 0 ] || exit 1
