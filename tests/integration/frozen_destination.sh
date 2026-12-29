#!/usr/bin/env bash
# One origin, two destinations over the same source address. One destination's agent is frozen (SIGSTOP): the other
# one loses no grain and no sample. After it goes on, the frozen one gets everything again. Up to 1.8.0 both shared
# one MXL initiator, which sends the next grain only when every destination has the last one.
set -u -o pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BIN="${BIN:-$ROOT/build/mxl-fabrics-agent}"
WRITER="${WRITER:-$ROOT/build/mxl-pattern-writer}"
NMOS_PY="${NMOS_PY:-$ROOT/tests/integration/fake_nmos.py}"

fail() { echo "[frozen-destination] FAIL: $*" >&2; exit 1; }
say() { echo "[frozen-destination] $*"; }

command -v curl >/dev/null || fail "curl missing"
command -v python3 >/dev/null || fail "python3 missing"
[[ -x "$BIN" ]] || fail "agent binary missing: $BIN"
[[ -x "$WRITER" ]] || fail "writer missing: $WRITER"

BASE=$(mktemp -d /dev/shm/mfa-frozen.XXXXXX)
A="$BASE/a"
B="$BASE/b"
C="$BASE/c"
mkdir -p "$A" "$B" "$C"
DOMAIN_ID="a7a7a7a7-a7a7-4a7a-8a7a-a7a7a7a7a7a7"
FLOW_ID="77777777-7777-4777-8777-777777777777"
AUDIO_ID="99999999-9999-4999-8999-999999999999"
LOGA="$BASE/a.log"
PIDS=()

cleanup() {
  for pid in "${PIDS[@]:-}"; do
    kill -TERM "$pid" 2>/dev/null || true
  done
  wait 2>/dev/null || true
}
trap cleanup EXIT

# Two fake receivers on a local node: both destination agents see the demand for them.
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

# peer <host> <web port>
peer() { echo "{\"host_id\":\"$1\",\"control_url\":\"http://127.0.0.1:$2/api/v1\",\"local_fabric_addr\":\"127.0.0.1\",\"remote_fabric_addr\":\"127.0.0.1\",\"provider\":\"tcp\"}"; }
PEERS_A="[$(peer node-b 18192),$(peer node-c 18193)]"
PEERS_B="[$(peer node-a 18191)]"
PEERS_C="$PEERS_B"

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

env "${common[@]}" HOST_ID=node-a MXL_ROOT="$A" WEB_PORT=18191 NMOS_PORT=18252 FABRIC_PORT_BASE=23800 PEERS="$PEERS_A" \
  "$BIN" >"$LOGA" 2>&1 &
PIDS+=($!)
env "${common[@]}" HOST_ID=node-b MXL_ROOT="$B" WEB_PORT=18192 NMOS_PORT=18262 FABRIC_PORT_BASE=23900 PEERS="$PEERS_B" \
  "$BIN" >"$BASE/b.log" 2>&1 &
PIDS+=($!)
env "${common[@]}" HOST_ID=node-c MXL_ROOT="$C" WEB_PORT=18193 NMOS_PORT=18272 FABRIC_PORT_BASE=24000 PEERS="$PEERS_C" \
  "$BIN" >"$BASE/c.log" 2>&1 &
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
for port in 18191 18192 18193; do
  wait_http "http://127.0.0.1:$port/livez" 150 || { tail -n 5 "$BASE"/*.log >&2; fail "agent on $port did not start"; }
done
say "agents up"
FROZEN=${PIDS[2]}

"$WRITER" video "$A/origin" "$DOMAIN_ID" "$FLOW_ID" 90 1000 >"$BASE/writer.log" 2>&1 &
PIDS+=($!)
"$WRITER" audio "$A/origin" "$DOMAIN_ID" "$AUDIO_ID" 90 1000 48 >"$BASE/writer-audio.log" 2>&1 &
PIDS+=($!)
sleep 1
receive() { # <control path> <flow>
  curl -sf --max-time 2 -X PUT "http://127.0.0.1:18981/$1" -H 'content-type: application/json' \
    -d "{\"master_enable\":true,\"mxl_domain_id\":\"$DOMAIN_ID\",\"mxl_flow_id\":\"$2\"}" >/dev/null
}
receive control "$FLOW_ID"
receive control2 "$AUDIO_ID"
show() {
  for x in a b c; do echo "--- $x ---"; grep -v '"level":"debug"' "$BASE/$x.log" | tail -n 12; done
}
MB="$B/mirror-$DOMAIN_ID"
MC="$C/mirror-$DOMAIN_ID"
for m in "$MB" "$MC"; do
  rate=$("$WRITER" rate "$m" "$FLOW_ID" 2 45) || { show; fail "before, $m: $rate"; }
  samples=$("$WRITER" samples "$m" "$AUDIO_ID" 2 45000) || { show; fail "before, $m: $samples"; }
done
say "both destinations get both flows"

metric() { curl -sf --max-time 2 http://127.0.0.1:18191/metrics | awk -v m="mxl_fabrics_agent_$1" 'index($1, m) == 1 {n += $NF} END {print n + 0}'; }
late() { curl -sf --max-time 2 http://127.0.0.1:18193/metrics | awk '/^mxl_fabrics_agent_replication_late_deliveries_total/ {n += $NF} END {print n + 0}'; }
"$WRITER" rate "$MC" "$FLOW_ID" 12 0 >"$BASE/video" 2>&1 &
V=$!
"$WRITER" samples "$MC" "$AUDIO_ID" 12 0 >"$BASE/audio" 2>&1 &
S=$!
sleep 2
kill -STOP "$FROZEN"
sleep 7
kill -CONT "$FROZEN"
wait "$V" "$S"
say "one frozen for 7 s, the other: $(cat "$BASE/video"), $(cat "$BASE/audio")"
for f in video audio; do
  grep -q ' missed 0 ' "$BASE/$f" || { show; fail "the other destination lost $f"; }
done
"$WRITER" rate "$MC" "$FLOW_ID" 1 45 >/dev/null || { show; fail "the other destination: video too slow after the freeze"; }

for ((i = 0; i < 20; i++)); do rate=$("$WRITER" rate "$MB" "$FLOW_ID" 1 45) && break; done
(( i < 20 )) || { show; fail "the frozen destination does not come back: $rate"; }
samples=$("$WRITER" samples "$MB" "$AUDIO_ID" 2 45000) || { show; fail "the frozen destination does not come back: $samples"; }
say "the frozen one goes on: $rate, $samples"
for id in "$FLOW_ID" "$AUDIO_ID"; do
  frozen=$(metric "replication_skipped_total{flow_id=\"$id\",peer=\"node-b\"")
  other=$(metric "replication_skipped_total{flow_id=\"$id\",peer=\"node-c\"")
  (( frozen > 0 && other == 0 )) || { show; fail "replication_skipped_total of $id: $frozen for the frozen one, $other for the other"; }
done
missing=$(metric input_missing_samples_total)
(( missing == 0 )) || { show; fail "the frozen destination counts as $missing samples missing at the input"; }

# Slow, not frozen: 60 ms stopped, 60 ms running. The other one's deliveries must not be late because of it.
before=$(late)
for ((i = 0; i < 40; i++)); do kill -STOP "$FROZEN"; sleep 0.06; kill -CONT "$FROZEN"; sleep 0.06; done
late=$(( $(late) - before ))
say "one slow (40 stops of 60 ms), the other: $late late deliveries"
(( late <= 10 )) || { show; fail "a slow destination delays the other one"; }

# Both destinations die: their series stay apart.
kill -KILL "${PIDS[2]}" "${PIDS[3]}"
sleep 4
curl -sf --max-time 2 http://127.0.0.1:18191/metrics | grep -v '^#' | sed 's/ [^ ]*$//' | sort >"$BASE/series"
grep -q 'replication_state{.*node-c' "$BASE/series" || { show; fail "no series of the dead destination"; }
twice=$(uniq -d "$BASE/series" | head -n 3)
[[ -z "$twice" ]] || fail "series twice in /metrics: $twice"
! grep 'peer=""' "$BASE/series" || fail "series without the name of the destination"
curl -sf --max-time 2 http://127.0.0.1:18191/api/v1/replications | grep -q '"local_fabric_addr":"127.0.0.1"' || fail "no source address in /api/v1/replications"
say "both destinations killed: no series twice"
say "passed"
