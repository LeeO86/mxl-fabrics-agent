#!/usr/bin/env bash
# An origin that commits invalid grains (a function that passes a damaged input on: 3 of 4 grains carry
# MXL_GRAIN_FLAG_INVALID), and one that commits every grain twice (half of its slices, then all). Only the
# header of an invalid grain is sent: the mirror shows it flagged invalid with 0 valid slices, the valid
# grains arrive complete, and replication_bytes counts the payload that was sent (1.7.6 counted every
# invalid grain as a whole grain). A grain committed in slices arrives once, complete.
set -u -o pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BIN="${BIN:-$ROOT/build/mxl-fabrics-agent}"
WRITER="${WRITER:-$ROOT/build/mxl-pattern-writer}"
NMOS_PY="${NMOS_PY:-$ROOT/tests/integration/fake_nmos.py}"

fail() { echo "[invalid-grains] FAIL: $*" >&2; exit 1; }
say() { echo "[invalid-grains] $*"; }

command -v curl >/dev/null || fail "curl missing"
command -v python3 >/dev/null || fail "python3 missing"
[[ -x "$BIN" ]] || fail "agent binary missing: $BIN"
[[ -x "$WRITER" ]] || fail "writer missing: $WRITER"

BASE=$(mktemp -d /dev/shm/mfa-invalid.XXXXXX)
A="$BASE/a"
B="$BASE/b"
mkdir -p "$A" "$B"
DOMAIN_ID="e5e5e5e5-e5e5-4e5e-8e5e-e5e5e5e5e5e5"
FLOW_ID="55555555-5555-4555-8555-555555555555"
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
  "$BIN" >"$BASE/b.log" 2>&1 &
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
  echo "--- A ---"; grep -v '"level":"debug"' "$BASE/a.log" | tail -n 20
  echo "--- B ---"; grep -v '"level":"debug"' "$BASE/b.log" | tail -n 20
  echo "--- reps A ---"; curl -sf http://127.0.0.1:18191/api/v1/replications || true
}
# <field> of the source's row of the flow.
source_field() {
  curl -sf --max-time 2 http://127.0.0.1:18191/api/v1/replications | python3 -c "
import json, sys
rows = [r for r in json.load(sys.stdin) if r['role'] == 'source' and r['flow_id'] == '$FLOW_ID']
print(int(rows[0]['$1']) if rows else 0)"
}
field() { sed -n "s/.*\b$2 \([0-9]*\).*/\1/p" <<<"$1"; }

# 1080p50, 3 of every 4 grains invalid, for 20 s.
PATTERN_INVALID=3/4 "$WRITER" video "$A/invalid" "$DOMAIN_ID" "$FLOW_ID" 20 1000 >"$BASE/writer.log" 2>&1 &
WRITER_PID=$!
PIDS+=($WRITER_PID)
sleep 1
curl -sf --max-time 2 -X PUT http://127.0.0.1:18981/control \
  -H 'content-type: application/json' \
  -d "{\"master_enable\":true,\"mxl_domain_id\":\"$DOMAIN_ID\",\"mxl_flow_id\":\"$FLOW_ID\"}" >/dev/null
for ((i = 0; i < 50; i++)); do [[ -d "$B/mirror-$DOMAIN_ID" ]] && break; sleep 0.2; done
sleep 3

grains0=$(source_field grains); bytes0=$(source_field bytes)
audit=$("$WRITER" audit "$B/mirror-$DOMAIN_ID" "$FLOW_ID" 6) || { show; fail "no grains in the mirror"; }
grains1=$(source_field grains); bytes1=$(source_field bytes)
say "mirror: $audit"
valid=$(field "$audit" valid); invalid=$(field "$audit" invalid); empty=$(field "$audit" invalid_no_slices)
wrong=$(field "$audit" wrong); missed=$(field "$audit" missed)
# 6 s at 50 grains/s: 75 valid, 225 invalid.
(( valid >= 65 && valid <= 85 )) || { show; fail "$valid valid grains in the mirror in 6 s, expected about 75"; }
(( invalid >= 200 && invalid <= 240 )) || { show; fail "$invalid invalid grains in the mirror in 6 s, expected about 225"; }
(( empty == invalid )) || fail "$empty of $invalid invalid grains have 0 valid slices in the mirror, expected all"
(( wrong == 0 )) || fail "$wrong grains in the mirror are flagged valid but carry another grain's payload"
(( missed <= 5 )) || { show; fail "$missed indexes missed in the mirror"; }
# Payload bytes per grain sent: a quarter of a 1080p v210 grain (5529600 bytes), not all of it.
grains=$((grains1 - grains0)); bytes=$((bytes1 - bytes0))
(( grains >= 250 )) || { show; fail "the source sent $grains grains in 6 s, expected about 300"; }
per=$((bytes / grains))
(( per >= 1100000 && per <= 1700000 )) || fail "replication bytes: $per per grain sent, expected about 1382400 (1 of 4 grains has a payload)"
say "replication bytes: $per per grain sent (a whole grain is 5529600)"
wait "$WRITER_PID" 2>/dev/null || true

# The same flow id, every grain committed twice (half of its slices, then complete).
PATTERN_PARTIAL=1 "$WRITER" video "$A/invalid" "$DOMAIN_ID" "$FLOW_ID" 20 1000 >"$BASE/writer2.log" 2>&1 &
PIDS+=($!)
sleep 4
audit=$("$WRITER" audit "$B/mirror-$DOMAIN_ID" "$FLOW_ID" 6) || { show; fail "grains in slices: no grains in the mirror"; }
say "grains in slices: $audit"
valid=$(field "$audit" valid); invalid=$(field "$audit" invalid); wrong=$(field "$audit" wrong); missed=$(field "$audit" missed)
(( valid >= 270 )) || { show; fail "grains in slices: $valid complete grains in the mirror in 6 s, expected about 300"; }
(( invalid == 0 && wrong == 0 )) || fail "grains in slices: $invalid invalid and $wrong wrong grains in the mirror"
(( missed <= 5 )) || fail "grains in slices: $missed indexes missed in the mirror"
say "passed"
