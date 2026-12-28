#!/usr/bin/env bash
# Grain headers in the mirror that say less payload than the grain files hold. MXL Fabrics copies the origin's
# grain header into the mirror with every grain and registers each grain of a new target with the size in
# that header. A writer whose headers say less (here the test writer with PATTERN_GRAIN_SIZE_DELTA=-4096)
# replicates fine and leaves the small value in the mirror. With 1.7.6 the next target was then too short for
# a whole grain: over verbs the destination's NIC refused every grain of a new, correct origin flow, for
# ever (0.3 grains/s after 80 s in the lab); over tcp the first grains were cut. The agent has to put the
# headers right before it sets a target up.
# PROVIDER=verbs FABRIC_ADDR=<address of an RDMA interface> runs it over RDMA (host network, ports as below).
set -u -o pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BIN="${BIN:-$ROOT/build/mxl-fabrics-agent}"
WRITER="${WRITER:-$ROOT/build/mxl-pattern-writer}"
NMOS_PY="${NMOS_PY:-$ROOT/tests/integration/fake_nmos.py}"

fail() { echo "[short-headers] FAIL: $*" >&2; exit 1; }
say() { echo "[short-headers] $*"; }

command -v curl >/dev/null || fail "curl missing"
command -v python3 >/dev/null || fail "python3 missing"
[[ -x "$BIN" ]] || fail "agent binary missing: $BIN"
[[ -x "$WRITER" ]] || fail "writer missing: $WRITER"

BASE=$(mktemp -d /dev/shm/mfa-short.XXXXXX)
A="$BASE/a"
B="$BASE/b"
mkdir -p "$A" "$B"
DOMAIN_ID="e8e8e8e8-e8e8-4e8e-8e8e-e8e8e8e8e8e8"
FLOW_ID="88888888-8888-4888-8888-888888888888"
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

PROVIDER="${PROVIDER:-tcp}"
FABRIC_ADDR="${FABRIC_ADDR:-127.0.0.1}"
peer() { echo "[{\"host_id\":\"$1\",\"control_url\":\"http://127.0.0.1:$2/api/v1\",\"local_fabric_addr\":\"$FABRIC_ADDR\",\"remote_fabric_addr\":\"$FABRIC_ADDR\",\"provider\":\"$PROVIDER\"}]"; }
common=(
  DEFAULT_PROVIDER="$PROVIDER"
  FABRIC_INTERFACE="$FABRIC_ADDR"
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

start_writer() { "$@" "$WRITER" video "$A/short" "$DOMAIN_ID" "$FLOW_ID" 90 1000 >>"$BASE/writer.log" 2>&1 & PID_W=$!; PIDS+=($PID_W); }
stop_writer() { kill -TERM "$PID_W"; wait "$PID_W" 2>/dev/null; }
MIRROR="$B/mirror-$DOMAIN_ID"
FLOW="$MIRROR/$FLOW_ID.mxl-flow"
# the smallest payload size in the mirror's grain headers
smallest() { for f in "$FLOW"/grains/data.*; do od -A n -t u4 -j 20 -N 4 "$f"; done | sort -n | head -n 1 | tr -d ' '; }
reps_b() { curl -sf --max-time 2 http://127.0.0.1:18192/api/v1/replications; }

start_writer env
sleep 1
curl -sf --max-time 2 -X PUT http://127.0.0.1:18981/control \
  -H 'content-type: application/json' \
  -d "{\"master_enable\":true,\"mxl_domain_id\":\"$DOMAIN_ID\",\"mxl_flow_id\":\"$FLOW_ID\"}" >/dev/null
for ((i = 0; i < 50; i++)); do [[ -d "$MIRROR" ]] && break; sleep 0.2; done
if ! rate=$("$WRITER" rate "$MIRROR" "$FLOW_ID" 3 45); then
  echo "$rate"; show; fail "before: fewer than 45 of 50 grains/s in the mirror"
fi
say "before: $rate, smallest grain size in the mirror's headers $(smallest)"

# The writer whose headers say less (4096 bytes with every round of the ring) takes the flow over: its grains fit, the mirror's headers follow.
stop_writer
start_writer env PATTERN_GRAIN_SIZE_DELTA=-4096
sleep 5
(( $(smallest) < 5529600 )) || { show; fail "the mirror's headers did not take the small size: $(smallest)"; }
reps_b | grep -q '"layout_mismatch":"an origin grain header says [0-9]* payload bytes, its file holds 5529600"' ||
  { show; fail "/api/v1/replications does not name the origin's short headers"; }
say "short headers in the mirror: $(smallest)"

# A new origin flow from a correct writer (the old files go, should the writer have left them): the
# destination sets a new target up.
stop_writer
mkdir "$BASE/gone"
[[ -d "$A/short/$FLOW_ID.mxl-flow" ]] && mv "$A/short/$FLOW_ID.mxl-flow" "$BASE/gone/"
sleep 0.5
start_writer env
for ((i = 0; i < 50; i++)); do grep -q '"mirror_grain_headers_repaired"' "$LOGB" && break; sleep 0.2; done
grep -q '"mirror_grain_headers_repaired"' "$LOGB" || { show; fail "the mirror's grain headers were not repaired before the new target"; }
sleep 4
if ! rate=$("$WRITER" rate "$MIRROR" "$FLOW_ID" 4 45); then
  echo "$rate"; show; fail "new origin flow: fewer than 45 of 50 grains/s in the mirror"
fi
say "new origin flow: $rate, $(grep -c '"mirror_grain_headers_repaired"' "$LOGB") repair(s)"
reps_b | grep -q '"failing":true' && { show; fail "the replication is marked failing"; }
say "passed"
