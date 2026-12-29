#!/usr/bin/env bash
# A sender switched off at the origin (NMOS master_enable false): its function releases the writer, MXL deletes
# the flow, and "on" creates it again under the same id. With the default intervals:
# - soon after "off" the mirror says that its origin is gone (idle, origin_missing);
# - soon after "on" the mirror gets grains again, whether the flow was away for a moment, one second or longer,
#   and a reader that kept the mirror open goes on;
# - another flow of the same domain does not notice.
# Up to 1.8.0 "on" took up to about 4 s (the scan of the origin, then the peer poll).
set -u -o pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BIN="${BIN:-$ROOT/build/mxl-fabrics-agent}"
WRITER="${WRITER:-$ROOT/build/mxl-pattern-writer}"
NMOS_PY="${NMOS_PY:-$ROOT/tests/integration/fake_nmos.py}"

fail() { echo "[sender-off-on] FAIL: $*" >&2; exit 1; }
say() { echo "[sender-off-on] $*"; }

command -v curl >/dev/null || fail "curl missing"
command -v python3 >/dev/null || fail "python3 missing"
[[ -x "$BIN" ]] || fail "agent binary missing: $BIN"
[[ -x "$WRITER" ]] || fail "writer missing: $WRITER"

BASE=$(mktemp -d /dev/shm/mfa-offon.XXXXXX)
A="$BASE/a"
B="$BASE/b"
mkdir -p "$A" "$B"
DOMAIN_ID="c8c8c8c8-c8c8-4c8c-8c8c-c8c8c8c8c8c8"
# Longest time from the first grain after "on" to the first one in the mirror, and from "off" to origin_missing.
MAX_ON_MS="${MAX_ON_MS:-1500}"
MAX_OFF_MS="${MAX_OFF_MS:-1500}"
FLOW_ID="88888888-8888-4888-8888-888888888888"
OTHER_ID="99999999-9999-4999-8999-999999999999"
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

ORIGIN="$A/sender/$FLOW_ID.mxl-flow"
MIRROR="$B/mirror-$DOMAIN_ID"
now_ms() { echo $(( $(date +%s%N) / 1000000 )); }
# The mirror flow's health: "<state> <reason>".
health() {
  curl -sf --max-time 2 http://127.0.0.1:18192/api/v1/mirrors | python3 -c '
import json, sys
for domain in json.load(sys.stdin):
    for flow in domain["flows"]:
        if flow["flow_id"] == sys.argv[1]:
            print(flow["health"]["state"], flow["health"]["reason"])' "$1"
}
wait_health() { # <flow> <pattern> <milliseconds>
  local until=$(( $(now_ms) + $3 ))
  while (( $(now_ms) < until )); do
    [[ "$(health "$1")" == $2 ]] && return 0
    sleep 0.05
  done
  return 1
}

# The other flow of the domain runs all the time.
"$WRITER" audio "$A/sender" "$DOMAIN_ID" "$OTHER_ID" 120 1000 48 >"$BASE/writer-other.log" 2>&1 &
PIDS+=($!)
"$WRITER" video "$A/sender" "$DOMAIN_ID" "$FLOW_ID" 12 1000 >"$BASE/writer.log" 2>&1 &
SENDER=$!
PIDS+=($!)
sleep 1
receive() { # <control path> <flow>
  curl -sf --max-time 2 -X PUT "http://127.0.0.1:18981/$1" -H 'content-type: application/json' \
    -d "{\"master_enable\":true,\"mxl_domain_id\":\"$DOMAIN_ID\",\"mxl_flow_id\":\"$2\"}" >/dev/null
}
receive control "$FLOW_ID"
receive control2 "$OTHER_ID"
for ((i = 0; i < 50; i++)); do [[ -f "$MIRROR/$FLOW_ID.mxl-flow/data" ]] && break; sleep 0.2; done
if ! rate=$("$WRITER" rate "$MIRROR" "$FLOW_ID" 3 45); then
  echo "$rate"; show; fail "before: fewer than 45 of 50 grains/s in the mirror"
fi
say "before: $rate"
"$WRITER" samples "$MIRROR" "$OTHER_ID" 45 0 >"$BASE/other" 2>&1 &
OTHER=$!
PIDS+=($!)
inode=$(stat -c %i "$MIRROR/$FLOW_ID.mxl-flow/data")

failed=0
for away in ${AWAY:-0 1 5}; do
  wait "$SENDER"
  off=$(now_ms)
  [[ -d "$ORIGIN" ]] && fail "the origin flow is still there after its writer has gone"
  if (( away >= 5 )); then
    if wait_health "$FLOW_ID" "idle origin_missing" $(( away * 1000 )); then
      took=$(( $(now_ms) - off ))
      say "off: the mirror says 'idle origin_missing' after $took ms"
      (( took <= MAX_OFF_MS )) || { say "too late, at most $MAX_OFF_MS ms expected"; failed=1; }
    else
      show; fail "off for $away s: the mirror says '$(health "$FLOW_ID")', expected 'idle origin_missing'"
    fi
  fi
  rest=$(( off + away * 1000 - $(now_ms) ))
  (( rest > 0 )) && sleep "$(( rest / 1000 )).$(printf %03d $(( rest % 1000 )))"
  "$ROOT/tests/integration/head_watch.py" "$ORIGIN" "$MIRROR/$FLOW_ID.mxl-flow" 20 >"$BASE/watch" &
  WATCH=$!
  "$WRITER" video "$A/sender" "$DOMAIN_ID" "$FLOW_ID" 10 1000 >>"$BASE/writer.log" 2>&1 &
  SENDER=$!
  PIDS+=($!)
  wait "$WATCH" || { show; fail "off for $away s, then on: $(cat "$BASE/watch")"; }
  took=$(cat "$BASE/watch")
  say "off for $away s, then on: first grain in the mirror after $took ms"
  (( took <= MAX_ON_MS )) || { say "too late, at most $MAX_ON_MS ms expected"; failed=1; }
  if ! rate=$("$WRITER" rate "$MIRROR" "$FLOW_ID" 3 45); then
    echo "$rate"; show; fail "after on: fewer than 45 of 50 grains/s in the mirror"
  fi
  [[ "$(stat -c %i "$MIRROR/$FLOW_ID.mxl-flow/data")" == "$inode" ]] || { show; fail "the mirror's file changed: readers would have to open it again"; }
done
wait "$OTHER"
say "the other flow over all this: $(cat "$BASE/other")"
grep -q ' missed 0 ' "$BASE/other" || { show; fail "the other flow of the domain lost samples"; }
(( failed == 0 )) || { show; fail "too slow"; }
say "passed"
