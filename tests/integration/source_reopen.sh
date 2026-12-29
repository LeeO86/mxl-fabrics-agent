#!/usr/bin/env bash
# The origin's writer starts over (a new flow file under the same id) and the destination does not notice: it is an
# older agent, or its next poll is far away and the source does not know it as a peer. The source then has to open
# the flow again by itself, for the same target.
set -u -o pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BIN="${BIN:-$ROOT/build/mxl-fabrics-agent}"
WRITER="${WRITER:-$ROOT/build/mxl-pattern-writer}"
NMOS_PY="${NMOS_PY:-$ROOT/tests/integration/fake_nmos.py}"

fail() { echo "[source-reopen] FAIL: $*" >&2; tail -n 15 "$BASE"/?.log >&2; exit 1; }
say() { echo "[source-reopen] $*"; }

BASE=$(mktemp -d /dev/shm/mfa-reopen.XXXXXX)
[[ -x "$BIN" ]] || fail "agent binary missing: $BIN"
mkdir -p "$BASE/a" "$BASE/b"
DOMAIN_ID="b4b4b4b4-b4b4-4b4b-8b4b-b4b4b4b4b4b4"
FLOW_ID="44444444-4444-4444-8444-444444444445"
PIDS=()
cleanup() {
  for pid in "${PIDS[@]:-}"; do kill -TERM "$pid" 2>/dev/null || true; done
  wait 2>/dev/null || true
}
trap cleanup EXIT

HOST_ADDR="$(hostname -I 2>/dev/null | awk '{print $1}')"
[[ -n "$HOST_ADDR" ]] || fail "need a non-loopback IPv4 for NMOS_HOST_ADDRESS"
# Only the destination uses NMOS, for the demand of the fake receiver: the source does not discover it.
python3 "$NMOS_PY" 18981 18980 >"$BASE/nmos.log" 2>&1 &
PIDS+=($!)
common=(DEFAULT_PROVIDER=tcp FABRIC_INTERFACE=127.0.0.1 MIRROR_MODE=eager TMPFS_RESERVE_MB=1 NMOS_DNS_SD=false NMOS_HOST_ADDRESS="$HOST_ADDR")
nmos=(NMOS_REGISTRY_ADDRESS=127.0.0.1 NMOS_REGISTRY_PORT=18980 NMOS_QUERY_ADDRESS=127.0.0.1 NMOS_QUERY_PORT=18981 NMOS_PORT=18262
  LOCAL_NODE_CIDRS=127.0.0.0/8 NMOS_POLL_INTERVAL_MS=400)
PEER_A='[{"host_id":"node-a","control_url":"http://127.0.0.1:18191/api/v1","local_fabric_addr":"127.0.0.1","remote_fabric_addr":"127.0.0.1","provider":"tcp"}]'
"$WRITER" video "$BASE/a/origin" "$DOMAIN_ID" "$FLOW_ID" 60 1000 15 >"$BASE/writer.log" 2>&1 &
PIDS+=($!)
START=$SECONDS
sleep 1
curl -sf --max-time 2 -X PUT http://127.0.0.1:18981/control -H 'content-type: application/json' \
  -d "{\"master_enable\":true,\"mxl_domain_id\":\"$DOMAIN_ID\",\"mxl_flow_id\":\"$FLOW_ID\"}" >/dev/null || fail "no fake receiver"
env "${common[@]}" NMOS_ENABLE=false HOST_ID=node-a MXL_ROOT="$BASE/a" STATE_DIR="$BASE/sa" WEB_PORT=18191 FABRIC_PORT_BASE=23800 "$BIN" >"$BASE/a.log" 2>&1 &
PIDS+=($!)
for ((i = 0; i < 100; i++)); do curl -sf --max-time 1 http://127.0.0.1:18191/api/v1/inventory | grep -q "$FLOW_ID" && break; sleep 0.1; done
env "${common[@]}" "${nmos[@]}" HOST_ID=node-b MXL_ROOT="$BASE/b" STATE_DIR="$BASE/sb" WEB_PORT=18192 FABRIC_PORT_BASE=23900 PEER_POLL_INTERVAL_MS=30000 PEERS="$PEER_A" \
  "$BIN" >"$BASE/b.log" 2>&1 &
PIDS+=($!)

rate=$("$WRITER" rate "$BASE/b/mirror-$DOMAIN_ID" "$FLOW_ID" 3 45) || fail "before: $rate"
say "before: $rate"
(( SECONDS - START < 14 )) || fail "too slow: the writer has already started over"
sleep $(( START + 18 - SECONDS )) # past the re-create, plus a reopen check
rate=$("$WRITER" rate "$BASE/b/mirror-$DOMAIN_ID" "$FLOW_ID" 5 45) || fail "after the writer started over: $rate"
say "after the writer started over: $rate"
n=$(grep -c '"origin_reopened"' "$BASE/a.log")
[[ "$n" == 1 ]] || fail "origin_reopened $n times, expected 1"
say "passed"
