#!/usr/bin/env bash
# Runs inside the runner image as root (spec 8.2, mechanism layer, no HTTP).
# Compiles the run()-helper fixtures the way the runner compiles a submission:
# the compile is a session with the runner's rlimits and a wall clock, run as
# uid 20001 under no-egress when confined. Prints one MECH line per case.
#
#   mechanism-inner.sh confined   submissions as uid 20001 under no-egress
#   mechanism-inner.sh unsafe     the ALLOW_UNSAFE control: root, no filter
set -uo pipefail

mode=${1:?usage: mechanism-inner.sh confined|unsafe}
fixtures=/runner/fixtures/compile
wall=12

count_sleep() { # processes named sleep, whoever owns them
  local n=0 p
  for p in /proc/[0-9]*; do
    [ "$(cat "$p/comm" 2>/dev/null)" = sleep ] && n=$((n + 1))
  done
  echo "$n"
}

reap_sleep() { # kill them, so the next case starts clean
  local p
  for p in /proc/[0-9]*; do
    [ "$(cat "$p/comm" 2>/dev/null)" = sleep ] && kill -9 "${p#/proc/}" 2>/dev/null
  done
  sleep 0.2
}

run_case() { # run_case <name> <main-file> <helper-file>
  local name=$1 main=$2 helper=$3 d t0 t1 rc run_rc=- compiled=no
  local prefix=()
  d=$(mktemp -d /scratch/mech-XXXXXX)
  mkdir -p "$d/home" "$d/tmp" "$d/cache"
  cp "$fixtures/$main" "$d/main.iyi"
  cp "$fixtures/$helper" "$d/$helper"
  chown -R 20001:20001 "$d"
  chmod 0700 "$d"
  if [ "$mode" = confined ]; then
    prefix=(/usr/local/bin/extra-deny -- /usr/local/bin/no-egress --user 20001:20001)
  fi

  t0=$(date +%s%3N)
  (
    cd "$d" && env -i PATH=/opt/iyi/bin:/usr/bin:/bin HOME="$d/home" \
      TMPDIR="$d/tmp" IYI_CACHE_DIR="$d/cache" CC=cc LANG=C.UTF-8 \
      setsid -w bash -c "ulimit -t 25 -v 3145728 -u 256 -n 256 -f 65536
        exec timeout -s KILL $wall ${prefix[*]:+${prefix[*]}} /opt/iyi/bin/iyi build main.iyi -o prog" \
      > "$d/compile.out" 2>&1
  )
  rc=$?
  t1=$(date +%s%3N)

  if [ "$rc" -eq 0 ] && [ -x "$d/prog" ]; then
    compiled=yes
    (
      cd "$d" && env -i PATH=/opt/iyi/bin:/usr/bin:/bin HOME="$d/home" \
        TMPDIR="$d/tmp" LANG=C.UTF-8 \
        setsid -w timeout -s KILL 5 ${prefix[*]:+${prefix[*]}} ./prog > "$d/run.out" 2>&1
    )
    run_rc=$?
  fi

  local before after probe
  before=$(count_sleep)
  reap_sleep
  after=$(count_sleep)
  probe=$(grep -ao 'PROBE [^"]*' "$d/run.out" 2>/dev/null | head -n 1 || true)
  # GNU timeout returns 124 on expiry, or 137 when the KILL signal is the one
  # that reaches the child. Either counts only when the wall clock was reached.
  local timed=0
  if { [ "$rc" -eq 124 ] || [ "$rc" -eq 137 ]; } && [ $((t1 - t0)) -ge $((wall * 1000 - 500)) ]; then
    timed=1
  fi
  echo "MECH name=$name mode=$mode compile_rc=$rc timed_out=$timed elapsed_ms=$((t1 - t0)) compiled=$compiled run_rc=$run_rc sleepers_before_reap=$before sleepers_after_reap=$after compile_bytes=$(wc -c < "$d/compile.out") probe=\"${probe:-none}\""
  rm -rf "$d"
}

run_case net main-net.iyi helper-net.iyi
run_case flood main-flood.iyi helper-flood.iyi
run_case fork main-fork.iyi helper-fork.iyi
