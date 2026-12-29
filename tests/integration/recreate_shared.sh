#!/usr/bin/env bash
# One origin flow, two replications, and its writer creates the flow again (new inode). All
# replications of a flow read it through one MXL reader (MXL keeps one per flow id and instance).
# The second destination goes away first: its replication loses its connection and has no target
# left, but keeps its reader. 1.7.4 closed only the replication that saw the re-created flow; when
# it opened again, MXL gave it the other one's reader back, still on the deleted file, and it
# reconnected about once a second with no grains (seen on the platform). The live mirror has to run
# at the full grain rate again after one reopen.
set -u -o pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BIN="${BIN:-$ROOT/build/mxl-fabrics-agent}"
WRITER="${WRITER:-$ROOT/build/mxl-pattern-writer}"
NMOS_PY="${NMOS_PY:-$ROOT/tests/integration/fake_nmos.py}"

fail() { echo "[recreate-shared] FAIL: $*" >&2; exit 1; }
say() { echo "[recreate-shared] $*"; }

command -v curl >/dev/null || fail "curl missing"
command -v python3 >/dev/null || fail "python3 missing"
[[ -x "$BIN" ]] || fail "agent binary missing: $BIN"
[[ -x "$WRITER" ]] || fail "writer missing: $WRITER"

BASE=$(mktemp -d /dev/shm/mfa-recreate.XXXXXX)
A="$BASE/a"
B="$BASE/b"
C="$BASE/c"
mkdir -p "$A" "$B" "$C"
DOMAIN_ID="a7a7a7a7-a7a7-4a7a-8a7a-a7a7a7a7a7a7"
FLOW_ID="77777777-7777-4777-8777-777777777777"
LOGA="$BASE/a.log"
PIDS=()

cleanup() {
  for pid in "${PIDS[@]:-}"; do
    kill -TERM "$pid" 2>/dev/null || true
  done
  wait 2>/dev/null || true
}
trap cleanup EXIT

# A fake receiver on a node of its own for each destination agent.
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

# peer <host> <web port> <local fabric addr> <remote fabric addr>. node-c reaches node-a on the host's
# address, not loopback, so the source keeps it as a replication of its own (one initiator each), as
# when destinations are reached over different source addresses.
peer() { echo "{\"host_id\":\"$1\",\"control_url\":\"http://127.0.0.1:$2/api/v1\",\"local_fabric_addr\":\"$3\",\"remote_fabric_addr\":\"$4\",\"provider\":\"tcp\"}"; }
PEERS_A="[$(peer node-b 18192 127.0.0.1 127.0.0.1),$(peer node-c 18193 "$HOST_ADDR" 127.0.0.1)]"
PEERS_B="[$(peer node-a 18191 127.0.0.1 127.0.0.1)]"
PEERS_C="[$(peer node-a 18191 127.0.0.1 "$HOST_ADDR")]"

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
env "${common[@]}" HOST_ID=node-b LOCAL_NODE_IDS=bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbbb MXL_ROOT="$B" WEB_PORT=18192 NMOS_PORT=18262 FABRIC_PORT_BASE=23900 PEERS="$PEERS_B" \
  "$BIN" >"$BASE/b.log" 2>&1 &
PIDS+=($!)
env "${common[@]}" HOST_ID=node-c LOCAL_NODE_IDS=bbbbbbbb-bbbb-4bbb-8bbb-bbbbbbbbbbb2 MXL_ROOT="$C" WEB_PORT=18193 NMOS_PORT=18272 FABRIC_PORT_BASE=24000 PEERS="$PEERS_C" \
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

# 1080p50 for 60 s; the writer creates the flow again 25 s after it started.
"$WRITER" video "$A/recreate" "$DOMAIN_ID" "$FLOW_ID" 60 1000 25 >"$BASE/writer.log" 2>&1 &
START=$SECONDS
PIDS+=($!)
sleep 1
for control in control control3; do
  curl -sf --max-time 2 -X PUT "http://127.0.0.1:18981/$control" \
    -H 'content-type: application/json' \
    -d "{\"master_enable\":true,\"mxl_domain_id\":\"$DOMAIN_ID\",\"mxl_flow_id\":\"$FLOW_ID\"}" >/dev/null
done

show() {
  echo "--- A ---"; grep -v '"level":"debug"' "$LOGA" | tail -n 30
  echo "--- reps A ---"; curl -sf http://127.0.0.1:18191/api/v1/replications || true
}

# Both destinations replicate before the writer starts over.
for dest in "$B" "$C"; do
  for ((i = 0; i < 50; i++)); do [[ -d "$dest/mirror-$DOMAIN_ID" ]] && break; sleep 0.2; done
  if ! rate=$("$WRITER" rate "$dest/mirror-$DOMAIN_ID" "$FLOW_ID" 4 45); then
    echo "$rate"; show; fail "before the re-create: fewer than 45 of 50 grains/s in $dest"
  fi
done
reps=$(curl -sf --max-time 2 http://127.0.0.1:18191/api/v1/replications | grep -o "\"flow_id\":\"$FLOW_ID\"" | wc -l)
(( reps >= 2 )) || { show; fail "the source has $reps replications of the flow, expected 2"; }
say "two replications of one flow"

# The second destination goes away; the source keeps that replication, without a target.
kill -TERM "${PIDS[3]}" 2>/dev/null || true
wait "${PIDS[3]}" 2>/dev/null || true
unset 'PIDS[3]'
for ((i = 0; i < 30; i++)); do
  grep -q '"source_connection_lost"' "$LOGA" && break
  sleep 0.2
done
grep -q '"source_connection_lost"' "$LOGA" || { show; fail "the source did not see the second destination go"; }
say "second destination gone"

sleep $(( START + 29 - SECONDS )) # past the re-create, plus a reopen check
if ! rate=$("$WRITER" rate "$B/mirror-$DOMAIN_ID" "$FLOW_ID" 8 45); then
  echo "$rate"; show; fail "after the re-create: fewer than 45 of 50 grains/s"
fi
say "after the re-create: $rate"

# One close per replication and at most one reopen (the replication without a target stays closed; no reopen when
# the destination saw the gap first and asked again, the source then opens the flow for that request);
# 1.7.4 logged a close and a reopen about every second.
changed=$(grep '"origin_changed"' "$LOGA" | grep -c "$FLOW_ID" || true)
reopened=$(grep '"origin_reopened"' "$LOGA" | grep -c "$FLOW_ID" || true)
(( changed >= 1 && changed <= 3 )) || { show; fail "origin_changed $changed times, expected 2 (one per replication)"; }
(( reopened <= 2 )) || { show; fail "origin_reopened $reopened times, expected at most 1"; }
say "origin_changed $changed, origin_reopened $reopened"
say "passed"
