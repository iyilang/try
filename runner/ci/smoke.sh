#!/usr/bin/env bash
# Image facts, then the runner started confined and once with ALLOW_UNSAFE=true,
# and what each mode answers. Usage: runner/ci/smoke.sh <image>
set -euo pipefail

image=${1:?usage: smoke.sh <image>}
here=$(cd "$(dirname "$0")/.." && pwd)
port=9292
unsafe_port=9293
source "$here/ci/layout.sh"

# Image facts (spec 8.2): the stdlib and daemon are gone, uid 20001 exists,
# /tmp and /var/tmp are root-owned 0755, no setuid or setgid file remains, and
# no build secret mount is declared.
docker run --rm --entrypoint sh "$image" -c \
  'test ! -e /opt/iyi/share/iyi/crystal && test ! -e /opt/iyi/bin/iyi-daemon &&
   test "$(id -u submit)" = 20001 &&
   test "$(stat -c %a /tmp)" = 755 && test "$(stat -c %u /tmp)" = 0 &&
   test "$(stat -c %a /var/tmp)" = 755 && test "$(stat -c %u /var/tmp)" = 0 &&
   test -z "$(find / -xdev -perm /6000 -type f 2>/dev/null)"' \
  || { echo "FAIL: image facts do not hold" >&2; exit 1; }
[ -f "$here/Dockerfile" ] || { echo "FAIL: $here/Dockerfile missing" >&2; exit 1; }
if grep -q -- '--mount=type=secret' "$here/Dockerfile"; then
  echo "FAIL: runner/Dockerfile declares a build secret mount" >&2
  exit 1
fi
echo "image facts hold"

cname=""
wait_for() { # wait_for <url> <expected-code>
  local url=$1 want=$2 code=000
  for _ in $(seq 90); do
    code=$(curl -s -o /dev/null -w '%{http_code}' "$url" || true)
    [ "$code" = "$want" ] && return 0
    sleep 1
  done
  echo "FAIL: $url answered $code, wanted $want" >&2
  docker logs "$cname" >&2 || true
  return 1
}

cleanup() {
  docker rm -f try-confined try-unsafe try-walk-probe \
    try-boot-writable try-boot-owned try-boot-stale \
    try-pidfd_open-38 try-pidfd_open-1 \
    try-pidfd_send_signal-38 try-pidfd_send_signal-1 >/dev/null 2>&1 || true
  [ -z "${pidfd_profile:-}" ] || rm -f "$pidfd_profile"
}
trap cleanup EXIT

# Confined mode: /health 200 only after the boot self-test.
cname=try-confined
docker run -d --name try-confined "${run_opts[@]}" -p "$port:9292" "$image" >/dev/null
wait_for "http://127.0.0.1:$port/health" 200
health=$(curl -s "http://127.0.0.1:$port/health")
echo "confined health: $health"
test "$(echo "$health" | jq -r .confined)" = true
docker logs try-confined 2>&1 | grep -Fq 'selftest: pidfd reaper probe passed' ||
  { echo "FAIL: boot did not prove pidfd signalling" >&2; exit 1; }
echo "boot proved pidfd signalling"

# Runtime mounts can override the image's permissions.
docker exec try-confined sh -c '
  for p in /scratch /tmp /var/tmp /var/log /run /dev/shm /dev/mqueue; do
    [ -d "$p" ] || continue
    actual=$(stat -c %u:%g:%a "$p")
    [ "$actual" = 0:0:755 ] || { echo "$p has $actual, wanted 0:0:755" >&2; exit 1; }
  done
' || { echo "FAIL: boot did not close runtime mounts" >&2; exit 1; }
echo "runtime mounts closed"
actual_layout=$(docker exec try-confined sh -c \
  'if [ "$(stat -c %d /)" = "$(stat -c %d /scratch)" ]; then echo shared; else echo dedicated; fi')
if [ "$actual_layout" != "${RUNNER_LAYOUT:-dedicated}" ]; then
  echo "FAIL: expected ${RUNNER_LAYOUT:-dedicated} scratch, got $actual_layout" >&2
  exit 1
fi
echo "scratch layout: $actual_layout"

hello=$(curl -s -X POST "http://127.0.0.1:$port/execute" \
  -H 'Content-Type: application/json' \
  -d '{"mode":"run","source":"puts \"hello, iyi\"\n","wall_ms":10000}')
echo "confined hello: $hello"
echo "$hello" | jq -e '.phase == "run" and .exit_code == 0 and .stdout == "hello, iyi\n" and .timed_out == false' >/dev/null

bad=$(curl -s -X POST "http://127.0.0.1:$port/execute" \
  -H 'Content-Type: application/json' \
  -d '{"mode":"check","source":"x : Int32 = \"nope\"\n"}')
echo "confined check: $bad"
echo "$bad" | jq -e '.phase == "compile" and .exit_code != 0 and (.diagnostics | type == "array")' >/dev/null

docker rm -f try-confined >/dev/null

# Unsafe mode: /health is 503 and never answers ok. It listens on loopback only,
# so the container shares the host network namespace for this leg.
cname=try-unsafe
docker run -d --name try-unsafe "${run_opts[@]}" --network host \
  -e PORT="$unsafe_port" -e ALLOW_UNSAFE=true "$image" >/dev/null
wait_for "http://127.0.0.1:$unsafe_port/health" 503
unsafe=$(curl -s "http://127.0.0.1:$unsafe_port/health")
echo "unsafe health: $unsafe"
test "$(echo "$unsafe" | jq -r .confined)" = false

# Traversal error: a directory the submission uid can search but not read makes
# the boot walk incomplete. The boot gate must refuse to serve.
pname=try-walk-probe
docker create --name "$pname" "${run_opts[@]}" --entrypoint sh "$image" \
  -c 'mkdir -p /unreadable && chmod 0111 /unreadable && exec /usr/local/bin/runner-exec' >/dev/null
docker start "$pname" >/dev/null
pcode=$(timeout 120 docker wait "$pname" 2>/dev/null || echo running)
plog=$(docker logs "$pname" 2>&1 || true)
docker rm -f "$pname" >/dev/null 2>&1 || true
if [ "$pcode" != running ] && [ "$pcode" != 0 ] &&
   printf '%s\n' "$plog" | awk '/traversal error/{found=1} END{exit !found}'; then
  echo "traversal error refuses the boot (exit $pcode)"
else
  echo "FAIL: a traversal error did not refuse the boot (exit $pcode)" >&2
  printf '%s\n' "$plog" | tail -n 5 >&2
  exit 1
fi

# A writable or submission-owned path outside the run, and stale scratch from
# an earlier process, must prevent readiness even on a writable root filesystem.
expect_boot_refusal() {
  local name=$1 setup=$2 needle=$3 code log
  docker create --name "try-boot-$name" "${run_opts[@]}" --entrypoint sh "$image" \
    -c "$setup; exec /usr/local/bin/runner-exec" >/dev/null
  docker start "try-boot-$name" >/dev/null
  code=$(timeout 120 docker wait "try-boot-$name" 2>/dev/null || echo running)
  log=$(docker logs "try-boot-$name" 2>&1 || true)
  docker rm -f "try-boot-$name" >/dev/null 2>&1 || true
  if [ "$code" = running ] || [ "$code" = 0 ] ||
     ! printf '%s\n' "$log" | grep -Fq -- "$needle"; then
    echo "FAIL: boot accepted $name or lacked '$needle' (exit $code)" >&2
    printf '%s\n' "$log" >&2
    return 1
  fi
  echo "boot refuses $name (exit $code)"
}
expect_boot_refusal writable \
  'mkdir /unexpected-writable && chmod 0777 /unexpected-writable' \
  'WRITABLE /unexpected-writable'
expect_boot_refusal owned \
  'mkdir /unexpected-owned && chown 20001:20001 /unexpected-owned && chmod 0555 /unexpected-owned' \
  'OWNED /unexpected-owned'
expect_boot_refusal stale \
  'mkdir /scratch/run-stale' \
  'scratch or runtime mounts are not safe'

# The kernel or sandbox can refuse either pidfd syscall. The boot gate must
# then exit without listening or reporting healthy, rather than use kill(PID).
pidfd_profile=$(mktemp)
for operation in pidfd_open pidfd_send_signal; do
  for err in 38 1; do
    jq -n --arg operation "$operation" --argjson err "$err" \
      '{defaultAction:"SCMP_ACT_ALLOW",
        syscalls:[{names:[$operation],action:"SCMP_ACT_ERRNO",errnoRet:$err}]}' \
      > "$pidfd_profile"
    pname="try-$operation-$err"
    docker create --name "$pname" --security-opt "seccomp=$pidfd_profile" \
      "${run_opts[@]:2}" "$image" >/dev/null
    docker start "$pname" >/dev/null
    pcode=$(timeout 60 docker wait "$pname" 2>/dev/null || echo running)
    plog=$(docker logs "$pname" 2>&1 || true)
    docker rm -f "$pname" >/dev/null 2>&1 || true
    if [ "$pcode" = running ] || [ "$pcode" = 0 ] ||
       ! printf '%s\n' "$plog" | grep -Fq 'selftest: pidfd reaper probe failed' ||
       printf '%s\n' "$plog" | grep -Fq 'runner-exec: listening'; then
      echo "FAIL: $operation errno $err did not refuse readiness (exit $pcode)" >&2
      printf '%s\n' "$plog" >&2
      exit 1
    fi
    echo "boot refuses $operation errno $err (exit $pcode)"
  done
done
rm -f "$pidfd_profile"
pidfd_profile=""

echo "runner smoke passed"
