#!/usr/bin/env bash
# Two agents, tcp over loopback, one writer, one fake NMOS receiver.
set -u -o pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BIN="${BIN:-$ROOT/build/mxl-fabrics-agent}"
WRITER="${WRITER:-$ROOT/build/mxl-pattern-writer}"
if [[ ! -x "$BIN" && -x /tmp/mfa-agent/mxl-fabrics-agent ]]; then
  BIN=/tmp/mfa-agent/mxl-fabrics-agent
  WRITER=/tmp/mfa-agent/mxl-pattern-writer
fi

fail() { echo "[tcp-mesh] FAIL: $*" >&2; exit 1; }
say() { echo "[tcp-mesh] $*"; }

command -v curl >/dev/null || fail "curl missing"
command -v python3 >/dev/null || fail "python3 missing"
[[ -x "$BIN" ]] || fail "agent binary missing: $BIN"
[[ -x "$WRITER" ]] || fail "writer missing: $WRITER"

BASE=$(mktemp -d /dev/shm/mfa-mesh.XXXXXX)
A="$BASE/a"
B="$BASE/b"
mkdir -p "$A/src" "$B"
DOMAIN_ID="aaaaaaaa-aaaa-4aaa-8aaa-aaaaaaaaaaaa"
FLOW_ID="11111111-1111-4111-8111-111111111111"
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

python3 "$ROOT/tests/integration/fake_nmos.py" 18971 18970 >"$BASE/nmos.log" 2>&1 &
PIDS+=($!)
sleep 0.3

PEERS_A='[{"host_id":"node-b","control_url":"http://127.0.0.1:18096/api/v1","local_fabric_addr":"127.0.0.1","remote_fabric_addr":"127.0.0.1","provider":"tcp"}]'
PEERS_B='[{"host_id":"node-a","control_url":"http://127.0.0.1:18095/api/v1","local_fabric_addr":"127.0.0.1","remote_fabric_addr":"127.0.0.1","provider":"tcp"}]'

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

common=(
  DEFAULT_PROVIDER=tcp
  FABRIC_INTERFACE=127.0.0.1
  NMOS_ENABLE=true
  NMOS_DNS_SD=false
  NMOS_HOST_ADDRESS="$HOST_ADDR"
  NMOS_REGISTRY_ADDRESS=127.0.0.1
  NMOS_REGISTRY_PORT=18970
  NMOS_QUERY_ADDRESS=127.0.0.1
  NMOS_QUERY_PORT=18971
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

env "${common[@]}" HOST_ID=node-a MXL_ROOT="$A" WEB_PORT=18095 NMOS_PORT=18232 FABRIC_PORT_BASE=23600 PEERS="$PEERS_A" \
  "$BIN" >"$LOGA" 2>&1 &
PIDS+=($!)
env "${common[@]}" HOST_ID=node-b MXL_ROOT="$B" WEB_PORT=18096 NMOS_PORT=18242 FABRIC_PORT_BASE=23700 PEERS="$PEERS_B" \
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

# A busy CI runner can need more than 10 s to start both agents (seen once, 2026-10-04).
wait_http http://127.0.0.1:18095/livez 150 || { tail -n 5 "$BASE"/*.log >&2; fail "agent A did not start"; }
wait_http http://127.0.0.1:18096/livez 150 || { tail -n 5 "$BASE"/*.log >&2; fail "agent B did not start"; }
say "agents up"

"$WRITER" "$A/src" "$FLOW_ID" 2000 >"$BASE/writer.log" 2>&1 &
PIDS+=($!)

mirror_ready=0
for ((i = 0; i < 40; i++)); do
  if curl -sf --max-time 1 http://127.0.0.1:18096/api/v1/mirrors | grep -q "$FLOW_ID"; then
    mirror_ready=1
    break
  fi
  sleep 0.25
done
[[ "$mirror_ready" == 1 ]] || { tail -n 40 "$LOGB"; fail "eager mirror was not created before activation"; }
say "eager mirror exists before IS-05 activation"

curl -sf --max-time 2 -X PUT http://127.0.0.1:18971/control \
  -H 'content-type: application/json' \
  -d "{\"master_enable\":true,\"mxl_domain_id\":\"$DOMAIN_ID\",\"mxl_flow_id\":\"$FLOW_ID\"}" >/dev/null

if ! "$WRITER" read "$B/mirror-$DOMAIN_ID" "$FLOW_ID" 25; then
  echo "--- A ---"; tail -n 30 "$LOGA"
  echo "--- B ---"; tail -n 40 "$LOGB"
  echo "--- mirrors ---"; curl -sf http://127.0.0.1:18096/api/v1/mirrors || true
  echo "--- reps ---"; curl -sf http://127.0.0.1:18096/api/v1/replications || true
  echo "--- demand ---"; curl -sf http://127.0.0.1:18096/api/v1/demand || true
  fail "replicated grain index did not match"
fi
say "grain indices match"

curl -sf --max-time 2 -X PUT http://127.0.0.1:18971/control \
  -H 'content-type: application/json' \
  -d '{"master_enable":false,"mxl_domain_id":null,"mxl_flow_id":null}' >/dev/null
released=0
for ((i = 0; i < 30; i++)); do
  body=$(curl -sf --max-time 1 http://127.0.0.1:18095/api/v1/replications || echo '[]')
  if ! grep -q "$FLOW_ID" <<<"$body"; then
    released=1
    break
  fi
  sleep 0.3
done
[[ "$released" == 1 ]] || fail "source did not release the target after grace"
say "target released"

# Peer down: stop A, B should report the peer down, then A returns and replication can resume.
kill -TERM "${PIDS[1]}" 2>/dev/null || true
wait "${PIDS[1]}" 2>/dev/null || true
unset 'PIDS[1]'
down=0
for ((i = 0; i < 25; i++)); do
  if curl -sf --max-time 1 http://127.0.0.1:18096/api/v1/peers | grep -q '"up":false'; then
    down=1
    break
  fi
  sleep 0.3
done
[[ "$down" == 1 ]] || fail "peer_down was not reported"
say "peer down reported"

env "${common[@]}" HOST_ID=node-a MXL_ROOT="$A" WEB_PORT=18095 NMOS_PORT=18232 FABRIC_PORT_BASE=23600 PEERS="$PEERS_A" \
  "$BIN" >"$LOGA" 2>&1 &
PIDS+=($!)
curl -sf --max-time 2 -X PUT http://127.0.0.1:18971/control \
  -H 'content-type: application/json' \
  -d "{\"master_enable\":true,\"mxl_domain_id\":\"$DOMAIN_ID\",\"mxl_flow_id\":\"$FLOW_ID\"}" >/dev/null
"$WRITER" "$A/src" "$FLOW_ID" 800 >"$BASE/writer2.log" 2>&1 &
PIDS+=($!)
if ! "$WRITER" read "$B/mirror-$DOMAIN_ID" "$FLOW_ID" 25; then
  fail "replication did not resume"
fi
say "replication resumed"

curl -sf --max-time 2 -X PUT http://127.0.0.1:18971/control \
  -H 'content-type: application/json' \
  -d "{\"master_enable\":true,\"mxl_domain_id\":\"$DOMAIN_ID\",\"mxl_flow_id\":\"99999999-9999-4999-8999-999999999999\"}" >/dev/null
stale=0
for ((i = 0; i < 20; i++)); do
  if curl -sf --max-time 1 http://127.0.0.1:18096/api/v1/demand | grep -q stale_reference; then
    stale=1
    break
  fi
  sleep 0.3
done
[[ "$stale" == 1 ]] || fail "stale_reference was not reported"
say "stale reference reported"

# A 1080p50 v210 flow with a 200 ms ring (10 grains; MXL's default history): every
# grain has to arrive, not every other one (lab run 2026-10-03).
SMALL_DOMAIN="eeeeeeee-eeee-4eee-8eee-eeeeeeeeeeee"
SMALL_FLOW="22222222-2222-4222-8222-222222222222"
"$WRITER" video "$A/small" "$SMALL_DOMAIN" "$SMALL_FLOW" 60 200 >"$BASE/writer3.log" 2>&1 &
PIDS+=($!)
sleep 1
curl -sf --max-time 2 -X PUT http://127.0.0.1:18971/control \
  -H 'content-type: application/json' \
  -d "{\"master_enable\":true,\"mxl_domain_id\":\"$SMALL_DOMAIN\",\"mxl_flow_id\":\"$SMALL_FLOW\"}" >/dev/null
if ! rate=$("$WRITER" rate "$B/mirror-$SMALL_DOMAIN" "$SMALL_FLOW" 10 45); then
  echo "$rate"
  echo "--- A ---"; grep -v '"level":"debug"' "$LOGA" | tail -n 20
  echo "--- B ---"; grep -v '"level":"debug"' "$LOGB" | tail -n 20
  echo "--- reps A ---"; curl -sf http://127.0.0.1:18095/api/v1/replications || true
  fail "200 ms ring flow: fewer than 45 of 50 grains/s"
fi
say "200 ms ring flow: $rate"

# A 2-channel 48 kHz flow written in 1 ms batches with sync hint 48 (as the ST 2110 gateway
# writes): every sample has to arrive. 1.2.2 sent one batch per 2 ms pass, half of them.
AUDIO_DOMAIN="ffffffff-ffff-4fff-8fff-ffffffffffff"
AUDIO_FLOW="33333333-3333-4333-8333-333333333333"
"$WRITER" audio "$A/audio" "$AUDIO_DOMAIN" "$AUDIO_FLOW" 60 200 48 >"$BASE/writer4.log" 2>&1 &
PIDS+=($!)
sleep 1
curl -sf --max-time 2 -X PUT http://127.0.0.1:18971/control \
  -H 'content-type: application/json' \
  -d "{\"master_enable\":true,\"mxl_domain_id\":\"$AUDIO_DOMAIN\",\"mxl_flow_id\":\"$AUDIO_FLOW\"}" >/dev/null
if ! rate=$("$WRITER" samples "$B/mirror-$AUDIO_DOMAIN" "$AUDIO_FLOW" 10 45000); then
  echo "$rate"
  echo "--- A ---"; grep -v '"level":"debug"' "$LOGA" | tail -n 20
  echo "--- B ---"; grep -v '"level":"debug"' "$LOGB" | tail -n 20
  echo "--- reps A ---"; curl -sf http://127.0.0.1:18095/api/v1/replications || true
  fail "audio flow: fewer than 45000 of 48000 samples/s"
fi
say "audio flow: $rate"

# lag_ms is the destination's lag in time at the flow's rate (lag_grains counts batches for audio).
lag_ms=$(curl -sf --max-time 2 http://127.0.0.1:18096/api/v1/replications | python3 -c '
import json, sys
rows = [r for r in json.load(sys.stdin) if r.get("flow_id") == sys.argv[1] and r.get("role") == "destination"]
print(rows[0]["lag_ms"] if rows and "lag_ms" in rows[0] else "missing")' "$AUDIO_FLOW")
python3 -c 'import sys; v = float(sys.argv[1]); sys.exit(0 if 0 <= v < 200 else 1)' "$lag_ms" 2>/dev/null \
  || fail "audio flow: lag_ms is $lag_ms, expected 0 to 200"
curl -sf --max-time 2 http://127.0.0.1:18096/metrics | grep -q "^mxl_fabrics_agent_replication_lag_ms{flow_id=\"$AUDIO_FLOW\"" \
  || fail "audio flow: no replication_lag_ms metric"
say "audio flow: lag_ms $lag_ms"

# A writer that restarts: MXL deletes the flow with its last writer, the next writer creates it again
# (new inode). The source has to open the new flow; 1.2.3 stayed on the deleted one for good.
RE_DOMAIN="abababab-abab-4bab-8bab-abababababab"
RE_FLOW="44444444-4444-4444-8444-444444444444"
"$WRITER" video "$A/recreate" "$RE_DOMAIN" "$RE_FLOW" 120 1000 8 >"$BASE/writer5.log" 2>&1 &
PIDS+=($!)
sleep 1
curl -sf --max-time 2 -X PUT http://127.0.0.1:18971/control \
  -H 'content-type: application/json' \
  -d "{\"master_enable\":true,\"mxl_domain_id\":\"$RE_DOMAIN\",\"mxl_flow_id\":\"$RE_FLOW\"}" >/dev/null
sleep 11 # the writer creates the flow again 8 s after it started
if ! rate=$("$WRITER" rate "$B/mirror-$RE_DOMAIN" "$RE_FLOW" 10 45); then
  echo "$rate"
  echo "--- A ---"; grep -v '"level":"debug"' "$LOGA" | tail -n 20
  echo "--- reps A ---"; curl -sf http://127.0.0.1:18095/api/v1/replications || true
  fail "re-created flow: fewer than 45 of 50 grains/s"
fi
grep -q '"origin_changed"' "$LOGA" || fail "the source did not see the re-created flow"
say "re-created flow: $rate"

# The destination goes away: its connections close and MXL drops the targets at the source. The source
# forgets them; 1.2.3 called MakeProgress without targets on every pass (about 500 "No more targets"
# lines a second until the destination was back).
before=$(grep -c 'No more targets' "$LOGA" || true)
kill -TERM "${PIDS[2]}" 2>/dev/null || true
wait "${PIDS[2]}" 2>/dev/null || true
unset 'PIDS[2]'
sleep 3
after=$(grep -c 'No more targets' "$LOGA" || true)
(( after - before <= 20 )) || fail "the source logged 'No more targets' $((after - before)) times in 3 s"
say "destination gone: 'No more targets' $((after - before)) times in 3 s"
env "${common[@]}" HOST_ID=node-b MXL_ROOT="$B" WEB_PORT=18096 NMOS_PORT=18242 FABRIC_PORT_BASE=23700 PEERS="$PEERS_B" \
  "$BIN" >>"$LOGB" 2>&1 &
PIDS+=($!)
if ! rate=$("$WRITER" rate "$B/mirror-$RE_DOMAIN" "$RE_FLOW" 10 45); then
  echo "$rate"
  echo "--- B ---"; grep -v '"level":"debug"' "$LOGB" | tail -n 20
  fail "replication did not resume after the destination restarted"
fi
say "destination back: $rate"

# A writer that leaves indexes unwritten (late, then on at the current grain: mxl-replay, FlowXer). The
# source passes over them (1.3.0 sent each as an empty grain): every written grain arrives (10 of 13
# indexes, 38.5 grains/s) and the gaps are counted.
GAP_DOMAIN="cdcdcdcd-cdcd-4dcd-8dcd-cdcdcdcdcdcd"
GAP_FLOW="55555555-5555-4555-8555-555555555555"
"$WRITER" video "$A/gaps" "$GAP_DOMAIN" "$GAP_FLOW" 60 200 0 10 3 >"$BASE/writer6.log" 2>&1 &
PIDS+=($!)
sleep 1
curl -sf --max-time 2 -X PUT http://127.0.0.1:18971/control \
  -H 'content-type: application/json' \
  -d "{\"master_enable\":true,\"mxl_domain_id\":\"$GAP_DOMAIN\",\"mxl_flow_id\":\"$GAP_FLOW\"}" >/dev/null
if ! rate=$("$WRITER" rate "$B/mirror-$GAP_DOMAIN" "$GAP_FLOW" 10 35); then
  echo "$rate"
  echo "--- A ---"; grep -v '"level":"debug"' "$LOGA" | tail -n 20
  echo "--- reps A ---"; curl -sf http://127.0.0.1:18095/api/v1/replications || true
  fail "flow with gaps: fewer than 35 of 38.5 grains/s"
fi
curl -sf --max-time 2 http://127.0.0.1:18095/api/v1/replications | grep -q '"origin_gaps":[1-9]' || fail "the source counted no origin gaps"
say "flow with gaps: $rate"
say "passed"
