#!/usr/bin/env bash
# /livez: 200 while a peer and the registry are missing; 503 with the name of the flow and of the task when a
# lane's thread has not moved for 10 s (an accept that does not return); 200 again when it moves; the agent
# still stops with 143. Then a source agent that stood still for longer than the audio ring: the samples it could no
# longer read are counted in input_missing_samples_total.
set -u -o pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BIN="${BIN:-$ROOT/build/mxl-fabrics-agent}"
WRITER="${WRITER:-$ROOT/build/mxl-pattern-writer}"
FAULT="${FAULT:-$ROOT/build/libmfa-accept-fault.so}"
NMOS_PY="${NMOS_PY:-$ROOT/tests/integration/fake_nmos.py}"

fail() { echo "[liveness] FAIL: $*" >&2; exit 1; }
say() { echo "[liveness] $*"; }

command -v curl >/dev/null || fail "curl missing"
command -v python3 >/dev/null || fail "python3 missing"
[[ -x "$BIN" ]] || fail "agent binary missing: $BIN"
[[ -f "$FAULT" ]] || fail "fault library missing: $FAULT"
[[ -x "$WRITER" ]] || fail "writer missing: $WRITER"

BASE=$(mktemp -d /dev/shm/mfa-live.XXXXXX)
A="$BASE/a"
B="$BASE/b"
mkdir -p "$A" "$B"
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
livez() { curl -s --max-time 2 -o "$BASE/body" -w '%{http_code}' "http://127.0.0.1:$1/livez"; echo " $(cat "$BASE/body" 2>/dev/null)"; }
wait_livez() { # <port> <pattern> <seconds>
  local until=$(( SECONDS + $3 ))
  while (( SECONDS < until )); do
    [[ "$(livez "$1")" == $2 ]] && return 0
    sleep 0.2
  done
  return 1
}
show() { echo "--- A ---"; grep '"event"' "$BASE/a.log" | tail -n 15; echo "--- B ---"; grep '"event"' "$LOGB" | tail -n 30; }

HANG="$BASE/hang"
env "${common[@]}" HOST_ID=node-b MXL_ROOT="$B" WEB_PORT=18192 NMOS_PORT=18262 FABRIC_PORT_BASE=23900 PEERS="$(peer node-a 18191)" \
  LD_PRELOAD="$FAULT" MFA_FAULT_HANG_FILE="$HANG" MFA_FAULT_HANG_PORTS=23900-23999 "$BIN" >"$LOGB" 2>&1 &
BPID=$!
PIDS+=($BPID)
wait_livez 18192 '200 *' 30 || { tail -n 5 "$LOGB"; fail "agent B did not start"; }
until=$(( SECONDS + 13 ))
while (( SECONDS < until )); do
  [[ "$(livez 18192)" == 200* ]] || { show; fail "without a peer and a registry: $(livez 18192)"; }
  sleep 0.5
done
say "no peer, no registry for 13 s: $(livez 18192)"

python3 "$NMOS_PY" 18981 18980 >"$BASE/nmos.log" 2>&1 &
PIDS+=($!)
env "${common[@]}" HOST_ID=node-a MXL_ROOT="$A" WEB_PORT=18191 NMOS_PORT=18252 FABRIC_PORT_BASE=23800 PEERS="$(peer node-b 18192)" \
  "$BIN" >"$BASE/a.log" 2>&1 &
APID=$!
PIDS+=($APID)
wait_livez 18191 '200 *' 30 || { tail -n 5 "$BASE/a.log"; fail "agent A did not start"; }

# 200 ms of history.
"$WRITER" audio "$A/live" "$DOMAIN_ID" "$FLOW_ID" 120 200 48 >"$BASE/writer.log" 2>&1 &
PIDS+=($!)
touch "$HANG"
sleep 1
curl -sf --max-time 2 -X PUT http://127.0.0.1:18981/control \
  -H 'content-type: application/json' \
  -d "{\"master_enable\":true,\"mxl_domain_id\":\"$DOMAIN_ID\",\"mxl_flow_id\":\"$FLOW_ID\"}" >/dev/null
wait_livez 18192 "503 *\"reason\":*flow $FLOW_ID (*" 40 || { show; fail "a lane's thread hangs: $(livez 18192)"; }
say "thread hangs: $(livez 18192)"
grep -q "\"lane_stalled\".*$FLOW_ID" "$LOGB" || { show; fail "lane_stalled was not logged"; }
[[ "$(livez 18191)" == 200* ]] || { show; fail "the peer of the agent that hangs: $(livez 18191)"; }
rm "$HANG"
wait_livez 18192 '200 *' 10 || { show; fail "the thread moves again: $(livez 18192)"; }
say "thread moves again: $(livez 18192)"

MIRROR="$B/mirror-$DOMAIN_ID"
"$WRITER" samples "$MIRROR" "$FLOW_ID" 3 40000 >"$BASE/samples" || { cat "$BASE/samples"; show; fail "no audio in the mirror"; }
missing() { curl -s --max-time 2 http://127.0.0.1:18191/metrics | sed -n "s/^mxl_fabrics_agent_input_missing_samples_total{input=\"$FLOW_ID\"} //p"; }
before=$(missing)
[[ -n "$before" ]] || fail "no input_missing_samples_total for the flow"
kill -STOP "$APID"
sleep 1.5
kill -CONT "$APID"
for ((i = 0; i < 50; i++)); do (( $(missing) > before )) && break; sleep 0.2; done
after=$(missing)
(( after - before > 24000 )) || { show; fail "the source stood still for 1.5 s with 200 ms of history: missing samples $before -> $after"; }
say "source stood still for 1.5 s: missing samples $before -> $after"

kill -TERM "$BPID"
wait "$BPID"
code=$?
(( code == 143 )) || { show; fail "B ended with $code, expected 143"; }
say "passed"
