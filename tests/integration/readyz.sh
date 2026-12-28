#!/usr/bin/env bash
# /readyz and the registry: 503 with the reason until the node was registered once, 200 from then on, also
# while the registry is away; the body and the nmos_registered gauge show that it is away.
set -u -o pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BIN="${BIN:-$ROOT/build/mxl-fabrics-agent}"
if [[ ! -x "$BIN" && -x /tmp/mfa-agent/mxl-fabrics-agent ]]; then
  BIN=/tmp/mfa-agent/mxl-fabrics-agent
fi

fail() { echo "[readyz] FAIL: $*" >&2; exit 1; }
say() { echo "[readyz] $*"; }

command -v curl >/dev/null || fail "curl missing"
command -v python3 >/dev/null || fail "python3 missing"
[[ -x "$BIN" ]] || fail "agent binary missing: $BIN"

HOST_ADDR="$(hostname -I 2>/dev/null | awk '{print $1}')"
if [[ -z "$HOST_ADDR" || "$HOST_ADDR" == 127.* ]]; then
  HOST_ADDR="$(python3 - <<'PY'
import socket
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.connect(("192.0.2.1", 9))
print(s.getsockname()[0])
PY
)"
fi
[[ -n "$HOST_ADDR" && "$HOST_ADDR" != 127.* ]] || fail "need a non-loopback IPv4 for NMOS_HOST_ADDRESS"

BASE=$(mktemp -d /dev/shm/mfa-readyz.XXXXXX)
mkdir -p "$BASE/mxl"

PIDS=()
cleanup() {
  for pid in "${PIDS[@]:-}"; do
    kill -TERM "$pid" 2>/dev/null || true
  done
  wait 2>/dev/null || true
}
trap cleanup EXIT

env \
  HOST_ID=node-a \
  MXL_ROOT="$BASE/mxl" \
  DEFAULT_PROVIDER=tcp \
  FABRIC_INTERFACE=127.0.0.1 \
  NMOS_ENABLE=true \
  NMOS_DNS_SD=false \
  NMOS_HOST_ADDRESS="$HOST_ADDR" \
  NMOS_REGISTRY_ADDRESS=127.0.0.1 \
  NMOS_REGISTRY_PORT=18980 \
  NMOS_QUERY_ADDRESS=127.0.0.1 \
  NMOS_QUERY_PORT=18981 \
  NMOS_POLL_INTERVAL_MS=400 \
  WEB_PORT=18195 \
  NMOS_PORT=18332 \
  FABRIC_PORT_BASE=23900 \
  SCAN_INTERVAL_MS=400 \
  LOG_LEVEL=info \
  STATE_DIR="$BASE/state" \
  "$BIN" >"$BASE/agent.log" 2>&1 &
PIDS+=($!)

# code and body of /readyz, e.g. "503 {...}"
readyz() { curl -s --max-time 2 -o "$BASE/body" -w '%{http_code}' http://127.0.0.1:18195/readyz; echo " $(cat "$BASE/body" 2>/dev/null)"; }
gauge() { curl -s --max-time 2 http://127.0.0.1:18195/metrics | awk '$1 == "mxl_fabrics_agent_nmos_registered" {print $2}'; }
# wait_for <seconds> <pattern>: until /readyz matches
wait_for() {
  for ((i = 0; i < $1 * 5; i++)); do
    [[ "$(readyz)" == $2 ]] && return 0
    sleep 0.2
  done
  return 1
}
show() { echo "--- agent ---"; grep -v '"level":"debug"' "$BASE/agent.log" | tail -n 30; }

# No registry yet: the API is served, /livez is 200, /readyz 503 with the reason.
for ((i = 0; i < 50; i++)); do curl -sf --max-time 1 http://127.0.0.1:18195/livez >/dev/null && break; sleep 0.2; done
wait_for 10 '503 *"reason":"the node is not registered with the registry yet"*' || { show; fail "without a registry: $(readyz)"; }
[[ "$(readyz)" == *'"nmos_registered":false'* ]] || fail "without a registry the body lacks nmos_registered false: $(readyz)"
say "no registry: $(readyz)"

python3 "$ROOT/tests/integration/fake_nmos.py" 18981 18980 >"$BASE/nmos.log" 2>&1 &
NMOS=$!
PIDS+=($NMOS)
wait_for 30 '200 *"nmos_registered":true*' || { show; fail "with the registry: $(readyz)"; }
for ((i = 0; i < 25; i++)); do [[ "$(gauge)" == 1 ]] && break; sleep 0.2; done
[[ "$(gauge)" == 1 ]] || fail "nmos_registered gauge is '$(gauge)', expected 1"
say "registered: $(readyz)"

# The registry goes away: still 200, and the body and the gauge say so.
kill -TERM "$NMOS"
wait "$NMOS" 2>/dev/null
wait_for 30 '200 *"nmos_registered":false*' || { show; fail "registry lost: $(readyz)"; }
for ((i = 0; i < 25; i++)); do [[ "$(gauge)" == 0 ]] && break; sleep 0.2; done
[[ "$(gauge)" == 0 ]] || fail "nmos_registered gauge is '$(gauge)' after the registry was lost"
say "registry lost: $(readyz)"
for ((i = 0; i < 10; i++)); do
  [[ "$(readyz)" == 200* ]] || fail "registry lost: /readyz changed to $(readyz)"
  sleep 0.5
done

python3 "$ROOT/tests/integration/fake_nmos.py" 18981 18980 >>"$BASE/nmos.log" 2>&1 &
PIDS+=($!)
wait_for 40 '200 *"nmos_registered":true*' || { show; fail "registry back: $(readyz)"; }
say "registry back: $(readyz)"
say "passed"
