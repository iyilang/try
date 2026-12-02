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
  docker rm -f try-confined try-unsafe >/dev/null 2>&1 || true
}
trap cleanup EXIT

# Confined mode: /health 200 only after the boot self-test.
cname=try-confined
docker run -d --name try-confined "${run_opts[@]}" -p "$port:9292" "$image" >/dev/null
wait_for "http://127.0.0.1:$port/health" 200
health=$(curl -s "http://127.0.0.1:$port/health")
echo "confined health: $health"
test "$(echo "$health" | jq -r .confined)" = true

# Runtime mounts can override the image's permissions.
docker exec try-confined sh -c '
  for p in /scratch /tmp /var/tmp /var/log /run /dev/shm /dev/mqueue; do
    [ -d "$p" ] || continue
    actual=$(stat -c %u:%g:%a "$p")
    [ "$actual" = 0:0:755 ] || { echo "$p has $actual, wanted 0:0:755" >&2; exit 1; }
  done
' || { echo "FAIL: boot did not close runtime mounts" >&2; exit 1; }
echo "runtime mounts closed"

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

echo "runner smoke passed"
