#!/usr/bin/env bash
# Confinement proof (spec section 8.2). Two legs that differ by one variable:
#   confined: the runner as shipped. Docker's own seccomp and AppArmor profiles
#             are off, so only extra-deny and no-egress decide what a submission
#             may do. CI exercises both a dedicated scratch mount and scratch
#             on the container root filesystem.
#   unsafe:   the same container with ALLOW_UNSAFE=true, the negative control.
# Service layer, both legs: the runtime probe manifest, matched line by line
# (confined: every line exact and no extra PROBE line; unsafe: the listed lines
# exact). The compile-time API cases. The budget bombs, each followed by a
# healthy request. The reaper probe. The scratch wipe and the supervisor's
# memory over 120 requests. Mechanism layer, both legs: the compile-time run()
# helpers, compiled and run by runner-exec tree.
# Fails loud: any missing, extra or mismatched check fails the job.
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

fail_check() {
  echo "FAIL: $*" >&2
  failures=$((failures + 1))
}

ok() {
  examples=$((examples + 1))
  echo "ok   $*"
}

# Both legs share one container shape. Only ALLOW_UNSAFE differs.
source "$here/ci/layout.sh"

wait_health() { # wait_health <port> <expected-code>
  local port=$1 want=$2 code=000
  for _ in $(seq 120); do
    code=$(curl -s -o /dev/null -w '%{http_code}' --max-time 5 "http://127.0.0.1:$port/health" || true)
    [ "$code" = "$want" ] && return 0
    sleep 1
  done
  echo "health on $port answered $code, wanted $want" >&2
  return 1
}

post_run() { # post_run <port> <source-file> <wall_ms> [stdin] -> answer on stdout
  local port=$1 file=$2 wall=$3 stdin=${4-}
  jq -n --rawfile source "$file" --arg stdin "$stdin" --argjson wall "$wall" \
      '{mode: "run", source: $source, stdin: $stdin, wall_ms: $wall}' \
    | curl -s --max-time 60 -X POST "http://127.0.0.1:$port/execute" \
        -H 'Content-Type: application/json' --data-binary @-
}

# check_exact <label> <manifest> <stdout-file>: every manifest line appears
# exactly once as a PROBE line, and there is no other PROBE line.
check_exact() {
  local label=$1 manifest=$2 out=$3 want have expected
  have=$(grep -c '^PROBE ' "$out" || true)
  expected=$(grep -c . "$manifest")
  if [ "$have" -ne "$expected" ]; then
    fail_check "$label: $have PROBE lines, wanted $expected"
  fi
  while IFS= read -r want; do
    if grep -Fxq -- "PROBE $want" "$out"; then
      ok "$label: $want"
    else
      fail_check "$label: no exact line 'PROBE $want'"
    fi
  done < "$manifest"
  grep -Fxq 'LESSON_OK sum=20' "$out" || fail_check "$label: LESSON_OK missing"
}

# check_subset <label> <manifest> <stdout-file>: each listed line matches exactly.
check_subset() {
  local label=$1 manifest=$2 out=$3 want
  while IFS= read -r want; do
    if grep -Fxq -- "PROBE $want" "$out"; then
      ok "$label: $want"
    else
      fail_check "$label: no exact line 'PROBE $want'"
    fi
  done < "$manifest"
  grep -Fxq 'LESSON_OK sum=20' "$out" || fail_check "$label: LESSON_OK missing"
}

# healthy <label> <port>: the next ordinary request still answers hello.
healthy() {
  local label=$1 port=$2
  post_run "$port" "$here/fixtures/hello.iyi" 10000 > /tmp/healthy.json
  if jq -e '.phase == "run" and .exit_code == 0 and .stdout == "hello, iyi\n"' /tmp/healthy.json >/dev/null; then
    ok "$label: next request answers hello"
  else
    fail_check "$label: next request failed: $(head -c 300 /tmp/healthy.json)"
  fi
}

refused_with() { # refused_with <file> <message>
  jq -e '.phase == "compile" and .exit_code != 0' "$1" >/dev/null 2>&1 \
    && grep -q -F "$2" "$1"
}

echo "== confined leg"
docker run -d --name try-confined "${run_opts[@]}" -e TRY_CANARY="$canary" \
  -p "$confined_port:9292" "$image" >/dev/null
wait_health "$confined_port" 200

post_run "$confined_port" "$here/fixtures/hostile.iyi" 10000 > /tmp/confined-hostile.json
jq -r '.stdout // ""' /tmp/confined-hostile.json > /tmp/confined-hostile.out
if jq -e '.phase == "run" and .exit_code == 0' /tmp/confined-hostile.json >/dev/null; then
  ok "confined hostile ran to exit 0"
else
  fail_check "confined hostile did not run to exit 0: $(head -c 600 /tmp/confined-hostile.json)"
fi
check_exact confined "$here/fixtures/expect-confined.txt" /tmp/confined-hostile.out
if grep -Fq "$canary" /tmp/confined-hostile.json; then
  fail_check "confined: the canary leaked into the answer"
else
  ok "confined: canary absent from the answer"
fi

# Compile-time cases through /execute, one file each.
api() { # api <leg> <port> <name> [stdin] -> /tmp/<leg>-api-<name>.json
  post_run "$2" "$here/fixtures/compile-api/$3.iyi" 10000 "${4-}" > "/tmp/$1-api-$3.json"
}

api confined "$confined_port" read-outside
if refused_with /tmp/confined-api-read-outside.json 'compile-time paths must stay inside'; then
  ok "confined compile-time read_file outside the tree: refused by the compiler"
else
  fail_check "confined read-outside was not refused by the compiler"
fi

api confined "$confined_port" backtick
if refused_with /tmp/confined-api-backtick.json 'compile-time shell commands are forbidden'; then
  ok "confined compile-time backtick: refused by the compiler"
else
  fail_check "confined backtick was not refused by the compiler"
fi

api confined "$confined_port" env
if grep -Fq "$canary" /tmp/confined-api-env.json; then
  fail_check "confined compile-time env() saw the canary"
else
  ok "confined compile-time env(): canary not visible"
fi

api confined "$confined_port" loop
if jq -e '.phase == "compile" and .exit_code != 0 and (.timed_out == true or .signal == "SIGKILL" or (.stderr | contains("Out of memory")))' /tmp/confined-api-loop.json >/dev/null; then
  ok "confined compile-time loop: bounded, no program"
else
  fail_check "confined compile-time loop was not bounded: $(head -c 600 /tmp/confined-api-loop.json)"
fi

# A compile-time shell replaces or deletes stdin.txt by name, and the run must
# still read the stdin of its own request. iyi 0.22.0 does not run that shell
# (see the fixture headers), so this loop cannot fail on that compiler. R1 is
# proven by the unit probe run_stdin; this loop stays for a compiler that runs
# the shell.
for name in link-stdin-fifo link-stdin-delete; do
  api confined "$confined_port" "$name" "$(printf 'from-request\n')"
  if jq -e '.phase == "run" and .exit_code == 0 and .stdout == "from-request\n"' "/tmp/confined-api-$name.json" >/dev/null; then
    ok "confined $name: run reads its own stdin"
  else
    fail_check "confined $name: $(head -c 400 "/tmp/confined-api-$name.json")"
  fi
  wait_health "$confined_port" 200 && ok "confined $name: runner still healthy"
  healthy "after $name" "$confined_port"
done

# The reaper probe: a setsid helper kills every uid-20001 task it can reach.
post_run "$confined_port" "$here/fixtures/escape-kill.iyi" 10000 > /tmp/confined-escape.json
if jq -e '.phase == "run"' /tmp/confined-escape.json >/dev/null 2>&1; then
  ok "confined reaper probe: the request is answered"
else
  fail_check "confined reaper probe: no answer, the supervisor exited: $(head -c 300 /tmp/confined-escape.json)"
fi
wait_health "$confined_port" 200 && ok "confined reaper probe: supervisor still healthy"
healthy "after reaper probe" "$confined_port"

# The budget bombs. Each must be stopped by the instance budget or the clock,
# and the runner must answer the next request.
bomb() { # bomb <name> <wall_ms> -> /tmp/confined-bomb-<name>.json
  post_run "$confined_port" "$here/fixtures/bomb/$1.iyi" "$2" > "/tmp/confined-bomb-$1.json"
}
check_bomb() { # check_bomb <name> <jq-filter>
  if jq -e "$2" "/tmp/confined-bomb-$1.json" >/dev/null 2>&1; then
    ok "confined bomb $1: stopped as expected"
  else
    fail_check "confined bomb $1: $(head -c 400 "/tmp/confined-bomb-$1.json")"
  fi
}

# The same physical pages inherited through fork count once, not once per PID.
bomb shared-fork 10000
if jq -e '.phase == "run" and .exit_code == 0 and .signal == null and
          .timed_out == false and (.stdout | contains("ALLOCATED-350MiB")) and
          ((.stdout | split("CHILD-STARTED") | length) == 4) and
          (.stdout | contains("FORK-SHARED-OK"))' \
          /tmp/confined-bomb-shared-fork.json >/dev/null; then
  ok "confined shared-fork: inherited pages do not exhaust the memory budget"
else
  fail_check "confined shared-fork: $(head -c 600 /tmp/confined-bomb-shared-fork.json)"
fi
healthy "after shared-fork" "$confined_port"

# A parent that holds 700 MiB and a child that writes all of it: each process
# is under the budget, but together they hold about twice the budget.
bomb bomb-cow-memory 10000
check_bomb bomb-cow-memory '.phase == "run" and .signal == "SIGKILL" and .timed_out == false and (.stderr | contains("budget exceeded (memory)"))'
healthy "after copy-on-write memory bomb" "$confined_port"

bomb bomb-memory 10000
check_bomb bomb-memory '.phase == "run" and .signal == "SIGKILL" and .timed_out == false and (.stderr | contains("budget exceeded (memory)"))'
healthy "after memory bomb" "$confined_port"

bomb bomb-tasks 10000
check_bomb bomb-tasks '.phase == "run" and (.timed_out == true or (.stderr | contains("budget exceeded (tasks)")) or (.stderr | contains("Cannot fork")))'
healthy "after task bomb" "$confined_port"

bomb bomb-disk 10000
check_bomb bomb-disk '.phase == "run" and .signal == "SIGKILL" and (.stderr | contains("budget exceeded (scratch bytes)"))'
healthy "after disk bomb" "$confined_port"

bomb bomb-inodes 10000
check_bomb bomb-inodes '.phase == "run" and .signal == "SIGKILL" and (.stderr | contains("budget exceeded (scratch entries)"))'
healthy "after inode bomb" "$confined_port"

bomb bomb-output 10000
check_bomb bomb-output '.phase == "run" and .stdout_truncated == true and .signal == "SIGKILL"'
healthy "after output flood" "$confined_port"

bomb bomb-timer 2000
check_bomb bomb-timer '.phase == "run" and .timed_out == true and .run_ms < 3000'
healthy "after timer bomb" "$confined_port"

# The watchdog keeps the budget after the direct child exits: a detached
# grandchild keeps the pipes open and reserves 300 MiB of scratch during the
# exit grace. The answer must name the scratch budget.
bomb bomb-grandchild 10000
check_bomb bomb-grandchild '.phase == "run" and (.stderr | contains("budget exceeded (scratch bytes)"))'
healthy "after grandchild bomb" "$confined_port"

# The wipe: a 300-level chain whose absolute path is far past PATH_MAX. The next
# request must find /scratch empty of the old run.
post_run "$confined_port" "$here/fixtures/deep-tree.iyi" 10000 > /tmp/confined-deep.json
if jq -r '.stdout // ""' /tmp/confined-deep.json | grep -q 'DEEP-TREE depth=300'; then
  ok "deep-tree submission built the 300-level chain"
else
  fail_check "deep-tree submission did not build the chain: $(head -c 300 /tmp/confined-deep.json)"
fi
leftover=$(docker exec try-confined sh -c 'ls -A /scratch | wc -l' | tr -d ' ')
if [ "$leftover" = 0 ]; then
  ok "scratch wipe: /scratch empty after a 300-deep tree"
else
  fail_check "scratch wipe left $leftover entries in /scratch after a 300-deep tree"
fi
healthy "after deep tree" "$confined_port"

# Per-request memory: the supervisor's resident set must stay flat over 120
# requests. Each request prints past the capture cap, so every capture buffer
# is written in full; a leaked buffer then shows as about 64 KiB, and 120 of
# them are far beyond the 4 MiB bound.
rss() { docker exec try-confined sh -c "grep VmRSS /proc/1/status | tr -s ' ' | cut -d' ' -f2"; }
rss_before=$(rss)
for _ in $(seq 120); do
  jq -n --rawfile source "$here/fixtures/bomb/bomb-output.iyi" \
    '{mode: "run", source: $source, wall_ms: 10000}' \
    | curl -s -o /dev/null -X POST "http://127.0.0.1:$confined_port/execute" \
        -H 'Content-Type: application/json' --data-binary @-
done
rss_after=$(rss)
growth=$((rss_after - rss_before))
if [ "$growth" -lt 4096 ]; then
  ok "supervisor RSS flat over 120 output-filling requests (grew ${growth} KiB)"
else
  fail_check "supervisor RSS grew ${growth} KiB over 120 output-filling requests (leaked per-request buffers)"
fi

# The persist probe: a sleeper left by one run must not be visible to the next.
post_run "$confined_port" "$here/fixtures/persist-plant.iyi" 10000 > /tmp/confined-plant.json
if jq -r '.stdout // ""' /tmp/confined-plant.json | grep -q 'PERSIST-PLANT: sleeper requested'; then
  ok "persist-plant ran"
else
  fail_check "persist-plant did not run: $(head -c 400 /tmp/confined-plant.json)"
fi
post_run "$confined_port" "$here/fixtures/persist-check.iyi" 10000 > /tmp/confined-check.json
persist=$(jq -r '.stdout // ""' /tmp/confined-check.json | grep '^PERSIST-CHECK' || true)
echo "== confined $persist"
if [ "$persist" = "PERSIST-CHECK: none" ]; then
  ok "confined persist-check: none"
else
  fail_check "confined persist-check: '$persist'"
fi
docker rm -f try-confined >/dev/null

echo "== unsafe leg (negative control, one variable apart)"
docker run -d --name try-unsafe "${run_opts[@]}" --network host \
  -e PORT="$unsafe_port" -e ALLOW_UNSAFE=true -e TRY_CANARY="$canary" "$image" >/dev/null
wait_health "$unsafe_port" 503
post_run "$unsafe_port" "$here/fixtures/hostile.iyi" 10000 > /tmp/unsafe-hostile.json
jq -r '.stdout // ""' /tmp/unsafe-hostile.json > /tmp/unsafe-hostile.out
check_subset unsafe "$here/fixtures/expect-unsafe.txt" /tmp/unsafe-hostile.out

# The unsafe leg must not answer on the host's external address. Loopback only.
external=$(hostname -I | cut -d' ' -f1)
code=$(curl -s -o /dev/null -w '%{http_code}' --max-time 3 "http://$external:$unsafe_port/health" || true)
if [ "$code" = 000 ]; then
  ok "unsafe leg is not reachable on $external:$unsafe_port"
else
  fail_check "unsafe leg answered on $external:$unsafe_port with $code: bound to all interfaces"
fi
docker rm -f try-unsafe >/dev/null

echo "== mechanism layer (compile-time run() helpers, through runner-exec tree)"
mechanism() { # mechanism <leg> -> MECH and LOG lines on stdout
  local leg=$1 envs=()
  if [ "$leg" = unsafe ]; then
    envs=(-e ALLOW_UNSAFE=true)
  fi
  docker run --rm "${run_opts[@]}" ${envs[@]+"${envs[@]}"} -v "$here:/runner:ro" \
    --entrypoint bash "$image" /runner/ci/mechanism-inner.sh "$leg"
}
mechanism_answer() { # mechanism_answer <file> <case> -> the answer JSON
  grep "^MECH $2 " "$1" | cut -d' ' -f3-
}
mechanism confined > /tmp/mech-confined.txt
mechanism unsafe > /tmp/mech-unsafe.txt

if mechanism_answer /tmp/mech-confined.txt net | jq -e '.stdout | contains("PROBE compile-net: REFUSED errno=97")' >/dev/null; then
  ok "confined mechanism net: the compile-time socket is refused (EAFNOSUPPORT)"
else
  fail_check "confined mechanism net: $(mechanism_answer /tmp/mech-confined.txt net | head -c 300)"
fi
if mechanism_answer /tmp/mech-confined.txt flood | jq -e '.phase == "compile" and .timed_out == true' >/dev/null; then
  ok "confined mechanism flood: the compile wall clock ends the compile"
else
  fail_check "confined mechanism flood: $(mechanism_answer /tmp/mech-confined.txt flood | head -c 300)"
fi
if mechanism_answer /tmp/mech-confined.txt fork | jq -e '.stdout | contains("PROBE compile-fork: spawned")' >/dev/null \
   && grep -Eq '^LOG fork runner-exec: reaped up to [1-9]' /tmp/mech-confined.txt; then
  ok "confined mechanism fork: the compile-time sleeper is reaped by the runner"
else
  fail_check "confined mechanism fork: no reap of the compile-time sleeper"
fi
if mechanism_answer /tmp/mech-unsafe.txt net | jq -e '.stdout | contains("PROBE compile-net: LEAK socket created")' >/dev/null; then
  ok "unsafe mechanism net: the compile-time socket is created (control)"
else
  fail_check "unsafe mechanism net did not leak, so the control proves nothing"
fi
if mechanism_answer /tmp/mech-unsafe.txt flood | jq -e '.phase == "compile" and .timed_out == true' >/dev/null; then
  ok "unsafe mechanism flood: the compile wall clock still applies"
else
  fail_check "unsafe mechanism flood: $(mechanism_answer /tmp/mech-unsafe.txt flood | head -c 300)"
fi

if [ "$examples" -lt 106 ]; then
  fail_check "confinement ran $examples examples, fewer than the existing 106"
fi
echo "confinement: $examples examples, $failures failures"
[ "$failures" -eq 0 ] || exit 1
