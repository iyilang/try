#!/usr/bin/env bash
# Runs inside the runner image as root (spec 8.2, mechanism layer, no HTTP).
# Each case is compiled and run by runner-exec tree, so the filter, the limits,
# the wall clock and the reaper are the runner's own code, not a copy of them
# in this script. Prints, per case, the answer as one line (MECH <case> <json>)
# and the runner's reaper log lines (LOG <case> <line>).
#
#   mechanism-inner.sh confined   submissions as uid 20001 under extra-deny and no-egress
#   mechanism-inner.sh unsafe     the ALLOW_UNSAFE control: root, no filter
set -uo pipefail

mode=${1:?usage: mechanism-inner.sh confined|unsafe}
fixtures=/runner/fixtures/compile

run_case() { # run_case <name> <main-file> <helper-file>
  local name=$1 main=$2 helper=$3 d
  d=/scratch/mech-$name
  rm -rf "$d"
  mkdir -p "$d"
  cp "$fixtures/$main" "$d/main.iyi"
  cp "$fixtures/$helper" "$d/$helper"
  chown 20001:20001 "$d"
  /usr/local/bin/runner-exec tree "$d" > "$d/answer.json" 2> "$d/log.txt"
  echo "MECH $name $(tr -d '\n' < "$d/answer.json")"
  grep '^runner-exec: reaped' "$d/log.txt" | sed "s/^/LOG $name /"
  rm -rf "$d"
  echo "# mode=$mode case=$name done"
}

run_case net main-net.iyi helper-net.iyi
run_case flood main-flood.iyi helper-flood.iyi
run_case fork main-fork.iyi helper-fork.iyi
