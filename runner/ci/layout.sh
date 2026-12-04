#!/usr/bin/env bash
# Shared Docker options for the runner proofs. Cloud Run can overlay writable
# runtime mounts and need not provide a separate /scratch filesystem.
run_opts=(
  --security-opt seccomp=unconfined
  --security-opt apparmor=unconfined
  --memory=2g
  --memory-swap=2g
  --tmpfs "/tmp:rw,exec,nosuid,size=512m,mode=1777"
  --tmpfs "/var/tmp:rw,exec,nosuid,size=64m,mode=1777"
  --tmpfs "/var/log:rw,exec,nosuid,size=64m,mode=1777"
  --tmpfs "/run:rw,exec,nosuid,size=64m,mode=1777"
)
case "${RUNNER_LAYOUT:-dedicated}" in
  dedicated)
    run_opts+=(--tmpfs "/scratch:rw,exec,nosuid,size=512m,nr_inodes=65536,mode=1777")
    ;;
  shared)
    # /scratch stays on the writable container root, with no dedicated mount.
    ;;
  *)
    echo "Unknown runner layout: $RUNNER_LAYOUT" >&2
    exit 1
    ;;
esac
