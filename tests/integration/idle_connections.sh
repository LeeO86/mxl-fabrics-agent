#!/usr/bin/env bash
# 1200 connections to WEB_PORT that send nothing, with a limit of 1024 file descriptors: /livez answers all the
# time, and the agent closes the idle ones after 10 s.
set -u -o pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BIN="${BIN:-$ROOT/build/mxl-fabrics-agent}"

fail() { echo "[idle-connections] FAIL: $*" >&2; exit 1; }
[[ -x "$BIN" ]] || fail "agent binary missing: $BIN"
BASE=$(mktemp -d /dev/shm/mfa-idle.XXXXXX)
mkdir -p "$BASE/mxl"
(
  ulimit -n 1024
  exec env HOST_ID=node-a MXL_ROOT="$BASE/mxl" STATE_DIR="$BASE/state" DEFAULT_PROVIDER=tcp NMOS_ENABLE=false WEB_PORT=18197 \
    NMOS_HOST_ADDRESS=192.0.2.1 "$BIN"
) >"$BASE/a.log" 2>&1 &
AGENT=$!
trap 'kill -TERM "$AGENT" 2>/dev/null; wait' EXIT
for ((i = 0; i < 100; i++)); do curl -sf --max-time 1 http://127.0.0.1:18197/livez >/dev/null && break; sleep 0.2; done
(( i < 100 )) || { tail -n 5 "$BASE/a.log" >&2; fail "the agent did not start"; }

python3 - "$AGENT" <<'PY' || fail "see above"
import os, resource, socket, sys, time
soft, hard = resource.getrlimit(resource.RLIMIT_NOFILE)
resource.setrlimit(resource.RLIMIT_NOFILE, (min(hard, 4096), hard))

def connect():
    return socket.create_connection(("127.0.0.1", 18197), 3)

def livez(limit):
    start = time.monotonic()
    with connect() as s:
        s.sendall(b"GET /livez HTTP/1.1\r\nHost: x\r\n\r\n")
        answer = s.recv(64)
    took = time.monotonic() - start
    if b" 200 " not in answer or took > limit:
        sys.exit(f"/livez: {answer!r} after {took:.1f} s")
    return took

def descriptors():
    return len(os.listdir(f"/proc/{sys.argv[1]}/fd"))

before = descriptors()
idle, slowest = [], 0
for i in range(1200):
    idle.append(connect())
    if i % 100 == 99:
        slowest = max(slowest, livez(2))
print(f"[idle-connections] {len(idle)} idle connections: /livez answers, slowest {slowest * 1000:.0f} ms, "
      f"{descriptors() - before} descriptors more")
time.sleep(12)
if descriptors() > before + 5:
    sys.exit(f"after 12 s still {descriptors() - before} descriptors more")
livez(2)
print("[idle-connections] after 12 s: all closed by the agent")
PY
echo "[idle-connections] passed"
