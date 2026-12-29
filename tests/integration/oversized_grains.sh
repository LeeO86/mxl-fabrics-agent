#!/usr/bin/env bash
# A faulty origin writer: its grain headers say more payload bytes than the grain files hold. When the source
# set such a flow up (after its agent restarted), 1.7.6 sent writes larger than the mirror's grains: over
# tcp the destination's agent crashed, over verbs the source's memory registration failed with "Bad address"
# and nothing said why. The source has to refuse the flow with the reason, the destination has to stay up
# and say, once, that the replication keeps failing, with the files of origin and mirror.
set -u -o pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BIN="${BIN:-$ROOT/build/mxl-fabrics-agent}"
WRITER="${WRITER:-$ROOT/build/mxl-pattern-writer}"
NMOS_PY="${NMOS_PY:-$ROOT/tests/integration/fake_nmos.py}"

fail() { echo "[oversized-grains] FAIL: $*" >&2; exit 1; }
say() { echo "[oversized-grains] $*"; }

command -v curl >/dev/null || fail "curl missing"
command -v python3 >/dev/null || fail "python3 missing"
[[ -x "$BIN" ]] || fail "agent binary missing: $BIN"
[[ -x "$WRITER" ]] || fail "writer missing: $WRITER"

BASE=$(mktemp -d /dev/shm/mfa-oversized.XXXXXX)
A="$BASE/a"
B="$BASE/b"
mkdir -p "$A" "$B"
DOMAIN_ID="e7e7e7e7-e7e7-4e7e-8e7e-e7e7e7e7e7e7"
FLOW_ID="77777777-7777-4777-8777-777777777777"
LOGA="$BASE/a.log"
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
start_a() {
  env "${common[@]}" HOST_ID=node-a MXL_ROOT="$A" WEB_PORT=18191 NMOS_PORT=18252 FABRIC_PORT_BASE=23800 PEERS="$(peer node-b 18192)" \
    "$BIN" >>"$LOGA" 2>&1 &
  PID_A=$!
  PIDS+=($PID_A)
}
start_a
env "${common[@]}" HOST_ID=node-b MXL_ROOT="$B" WEB_PORT=18192 NMOS_PORT=18262 FABRIC_PORT_BASE=23900 PEERS="$(peer node-a 18191)" \
  "$BIN" >"$LOGB" 2>&1 &
PID_B=$!
PIDS+=($PID_B)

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
  echo "--- A ---"; grep -v '"level":"debug"' "$LOGA" | tail -n 20
  echo "--- B ---"; grep -v '"level":"debug"' "$LOGB" | tail -n 30
  echo "--- reps B ---"; curl -sf http://127.0.0.1:18192/api/v1/replications || true
}

"$WRITER" video "$A/over" "$DOMAIN_ID" "$FLOW_ID" 90 1000 >"$BASE/writer.log" 2>&1 &
PID_W=$!
PIDS+=($PID_W)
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
reps_b() { curl -sf --max-time 2 http://127.0.0.1:18192/api/v1/replications; }
reps_b | grep -q '"failing":true' && { show; fail "a clean replication is marked failing"; }

# The writer dies and leaves its files; the faulty one takes the flow over. Then the source's agent restarts.
kill -KILL "$PID_W"
sleep 0.5
PATTERN_GRAIN_SIZE_DELTA=4096 "$WRITER" video "$A/over" "$DOMAIN_ID" "$FLOW_ID" 90 1000 >"$BASE/writer2.log" 2>&1 &
PIDS+=($!)
sleep 3
kill -TERM "$PID_A"
wait "$PID_A" 2>/dev/null
start_a
wait_http "http://127.0.0.1:18191/livez" 150 || fail "the source's agent did not start again"

for ((i = 0; i < 100; i++)); do
  grep -q '"replication_failing"' "$LOGB" && break
  kill -0 "$PID_B" 2>/dev/null || break
  sleep 0.2
done
kill -0 "$PID_B" 2>/dev/null || { show; fail "the destination's agent crashed"; }
grep -q '"initiator_failed".*origin grain headers do not fit their files' "$LOGA" || { show; fail "the source did not refuse the flow"; }
line=$(grep '"replication_failing"' "$LOGB" | head -n 1)
[[ -n "$line" ]] || { show; fail "no replication_failing on the destination"; }
say "destination: $line"
for want in '"role":"destination"' 'an origin grain header says ' 'payload bytes, its file holds 5529600' '"origin":"inode=' '"mirror":"inode='; do
  [[ "$line" == *"$want"* ]] || { show; fail "replication_failing lacks $want"; }
done
# The destination starts the replication anew when the source's agent is back: three failures again.
# Until it noticed the restart it still shows the state from before.
for ((i = 0; i < 75; i++)); do grep -q '"peer_restarted"' "$LOGB" && break; sleep 0.2; done
grep -q '"peer_restarted"' "$LOGB" || { show; fail "the destination did not notice the restart of the source's agent"; }
for ((i = 0; i < 75; i++)); do reps=$(reps_b); [[ "$reps" == *'"failing":true'* ]] && break; sleep 0.2; done
[[ "$reps" == *'"failing":true'* ]] || { show; fail "/api/v1/replications does not say failing"; }
for ((i = 0; i < 10; i++)); do curl -sf http://127.0.0.1:18192/metrics | grep -q '^mxl_fabrics_agent_replications_failing 1' && break; sleep 0.2; done
(( i < 10 )) || { show; fail "the gauge replications_failing is not 1"; }
[[ "$reps" == *'"layout_mismatch":"an origin grain header says'* ]] || { show; fail "/api/v1/replications has no layout_mismatch"; }
sleep 5
kill -0 "$PID_B" 2>/dev/null || { show; fail "the destination's agent crashed"; }
reps_b | grep -q '"origin_layout":"inode=[0-9]* ring=50 slice=5120 grain_size=.* slices=1080 grain_file=5537792"' ||
  { show; fail "the destination does not show the origin's files"; }
# Once, and once more after the source's agent restarted (the destination starts the replication anew).
n=$(grep -c '"replication_failing"' "$LOGB")
(( n <= 2 )) || { show; fail "replication_failing logged $n times in 10 s"; }
say "passed"
