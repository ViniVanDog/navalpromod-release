#!/usr/bin/env bash
# Record every descriptor the game opens and closes under Proton, then check
# the closes at thread exit:
#   proton_fd_trace.sh <patched copy> <new recording file> [seconds]
# PROTON, PROMOD_PREFIX and PROTON_NO_FSYNC pass through to run_proton.sh.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
copy="$(cd "${1:?patched game folder}" && pwd)"; out="${2:?recording file}"
timeout "${3:-60}" strace -f -ttt --seccomp-bpf -e signal=none \
  -e trace=close,openat,open,socket,socketpair,pipe,pipe2,dup,dup2,dup3,fcntl,accept4,eventfd2,recvmsg,memfd_create,epoll_create1,clone,clone3,exit \
  -o "$out" bash "$here/run_proton.sh" "$copy" -screen-fullscreen 0 -screen-width 1600 -screen-height 900 || true
python3 "$here/proton_fd_check.py" "$out"
