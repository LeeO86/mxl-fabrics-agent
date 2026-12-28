#!/usr/bin/env bash
# Somebody removes a mirror flow, then the whole mirror domain, while the agent replicates into it (a
# clean-up script, a wiped /dev/shm directory). 1.7.6 kept its writer and went on writing into the deleted
# files: readers that had the flow open went on, nobody else could open it until the agent restarted. The
# agent has to create the flow again, and a reader that opens it then gets the full grain rate.
set -u -o pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BIN="${BIN:-$ROOT/build/mxl-fabrics-agent}"
WRITER="${WRITER:-$ROOT/build/mxl-pattern-writer}"
NMOS_PY="${NMOS_PY:-$ROOT/tests/integration/fake_nmos.py}"

fail() { echo "[mirror-vanished] FAIL: $*" >&2; exit 1; }
say() { echo "[mirror-vanished] $*"; }

command -v curl >/dev/null || fail "curl missing"
command -v python3 >/dev/null || fail "python3 missing"
[[ -x "$BIN" ]] || fail "agent binary missing: $BIN"
[[ -x "$WRITER" ]] || fail "writer missing: $WRITER"

BASE=$(mktemp -d /dev/shm/mfa-vanished.XXXXXX)
A="$BASE/a"
B="$BASE/b"
mkdir -p "$A" "$B" "$BASE/gone"
DOMAIN_ID="e6e6e6e6-e6e6-4e6e-8e6e-e6e6e6e6e6e6"
FLOW_ID="66666666-6666-4666-8666-666666666666"
LOGB="$BASE/b.log"
PIDS=()

cleanup() {
  for pid in "${PIDS[@]:-}"; do
    kill -TERM "$pid" 2>/dev/null || true
  done
  wait 2>/dev/null || true
}
trap cleanup EXIT

python3 "$NMOS_PY" 18981 18980 >"$BASE/nmos.log" 2>&1 &
PIDS+=($!)
sleep 0.3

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

peer() { echo "[{\"host_id\":\"$1\",\"control_url\":\"http://127.0.0.1:$2/api/v1\",\"local_fabric_addr\":\"127.0.0.1\",\"remote_fabric_addr\":\"127.0.0.1\",\"provider\":\"tcp\"}]"; }
common=(
  DEFAULT_PROVIDER=tcp
  FABRIC_INTERFACE=127.0.0.1
  NMOS_ENABLE=true
  NMOS_DNS_SD=false
  NMOS_HOST_ADDRESS="$HOST_ADDR"
  NMOS_REGISTRY_ADDRESS=127.0.0.1
  NMOS_REGISTRY_PORT=18980
  NMOS_QUERY_ADDRESS=127.0.0.1
  NMOS_QUERY_PORT=18981
  LOCAL_NODE_CIDRS=127.0.0.0/8
  MIRROR_MODE=eager
  RELEASE_GRACE_MS=800
  MIRROR_GRACE_S=3
  SCAN_INTERVAL_MS=400
  PEER_POLL_INTERVAL_MS=400
  NMOS_POLL_INTERVAL_MS=400
  TMPFS_RESERVE_MB=1
  LOG_LEVEL=info
)
env "${common[@]}" HOST_ID=node-a MXL_ROOT="$A" WEB_PORT=18191 NMOS_PORT=18252 FABRIC_PORT_BASE=23800 PEERS="$(peer node-b 18192)" \
  "$BIN" >"$BASE/a.log" 2>&1 &
PIDS+=($!)
env "${common[@]}" HOST_ID=node-b MXL_ROOT="$B" WEB_PORT=18192 NMOS_PORT=18262 FABRIC_PORT_BASE=23900 PEERS="$(peer node-a 18191)" \
  "$BIN" >"$LOGB" 2>&1 &
PIDS+=($!)

wait_http() {
  local url="$1" tries="${2:-50}"
  for ((i = 0; i < tries; i++)); do
    if curl -sf --max-time 1 "$url" >/dev/null; then
      return 0
    fi
    sleep 0.2
  done
  return 1
}
for port in 18191 18192; do
  wait_http "http://127.0.0.1:$port/livez" 150 || { tail -n 5 "$BASE"/*.log >&2; fail "agent on $port did not start"; }
done
say "agents up"

show() {
  echo "--- B ---"; grep -v '"level":"debug"' "$LOGB" | tail -n 30
  echo "--- reps B ---"; curl -sf http://127.0.0.1:18192/api/v1/replications || true
}

"$WRITER" video "$A/vanish" "$DOMAIN_ID" "$FLOW_ID" 90 1000 >"$BASE/writer.log" 2>&1 &
PIDS+=($!)
sleep 1
curl -sf --max-time 2 -X PUT http://127.0.0.1:18981/control \
  -H 'content-type: application/json' \
  -d "{\"master_enable\":true,\"mxl_domain_id\":\"$DOMAIN_ID\",\"mxl_flow_id\":\"$FLOW_ID\"}" >/dev/null
MIRROR="$B/mirror-$DOMAIN_ID"
for ((i = 0; i < 50; i++)); do [[ -d "$MIRROR" ]] && break; sleep 0.2; done
if ! rate=$("$WRITER" rate "$MIRROR" "$FLOW_ID" 3 45); then
  echo "$rate"; show; fail "before: fewer than 45 of 50 grains/s in the mirror"
fi
say "before: $rate"

# A reader that opens the mirror flow 6 s after it was removed.
new_reader() {
  sleep 6
  if ! rate=$("$WRITER" rate "$MIRROR" "$FLOW_ID" 4 45); then
    echo "$rate"; show; fail "$1: a reader that opens the mirror gets fewer than 45 of 50 grains/s"
  fi
  say "$1: a new reader gets $rate"
}

mv "$MIRROR/$FLOW_ID.mxl-flow" "$BASE/gone/flow"
new_reader "mirror flow removed"
(( $(grep -c '"mirror_flow_vanished"' "$LOGB") == 1 )) || { show; fail "expected one mirror_flow_vanished"; }

mv "$MIRROR" "$BASE/gone/domain"
new_reader "mirror domain removed"
(( $(grep -c '"mirror_flow_vanished"' "$LOGB") == 2 )) || { show; fail "expected a second mirror_flow_vanished"; }
# Only the files go, the flow's directory stays (a clean-up by age, an interrupted removal).
mkdir "$BASE/gone/files"
mv "$MIRROR/$FLOW_ID.mxl-flow/data" "$MIRROR/$FLOW_ID.mxl-flow/grains" "$BASE/gone/files/"
new_reader "mirror files removed"
(( $(grep -c '"mirror_flow_vanished"' "$LOGB") == 3 )) || { show; fail "expected a third mirror_flow_vanished"; }
curl -sf --max-time 2 http://127.0.0.1:18192/api/v1/mirrors | grep -q '"last_rebuild_reason":"vanished"' || fail "the mirror's last_rebuild_reason is not 'vanished'"
say "passed"
