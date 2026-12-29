#!/usr/bin/env bash
# A listen port that another process still holds (the old agent during an update): the agent waits for it, up to
# 30 s, then exits 75. SIGTERM ends the wait.
set -u -o pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BIN="${BIN:-$ROOT/build/mxl-fabrics-agent}"

fail() { echo "[port-wait] FAIL: $*" >&2; tail -n 5 "$BASE"/*.log >&2; exit 1; }
say() { echo "[port-wait] $*"; }

BASE=$(mktemp -d /dev/shm/mfa-port.XXXXXX)
[[ -x "$BIN" ]] || fail "agent binary missing: $BIN"
mkdir -p "$BASE/mxl"
PIDS=()
cleanup() {
  for pid in "${PIDS[@]:-}"; do
    kill -TERM "$pid" 2>/dev/null || true
  done
  wait 2>/dev/null || true
}
trap cleanup EXIT

hold() { # <port> <seconds>
  python3 -c '
import socket, sys, time
s = socket.socket()
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("0.0.0.0", int(sys.argv[1])))
s.listen(1)
time.sleep(float(sys.argv[2]))' "$1" "$2" &
  PIDS+=($!)
  sleep 0.5
}
agent() { # <log>
  env HOST_ID=node-a MXL_ROOT="$BASE/mxl" STATE_DIR="$BASE/state" DEFAULT_PROVIDER=tcp FABRIC_INTERFACE=127.0.0.1 NMOS_DNS_SD=false \
    NMOS_HOST_ADDRESS=192.0.2.1 WEB_PORT=18196 NMOS_PORT=18296 "$BIN" >"$BASE/$1.log" 2>&1 &
  AGENT=$!
  PIDS+=($!)
}
wait_log() { # <log> <event> <seconds>
  for ((i = 0; i < $3 * 10; i++)); do
    grep -q "\"$2\"" "$BASE/$1.log" && return 0
    sleep 0.1
  done
  return 1
}

for port in 18196 18296 18297; do
  hold "$port" 6
  agent "used-$port"
  wait_log "used-$port" nmos_node_started 25 || fail "port $port free again after 6 s: the agent did not start"
  grep -q '"port_in_use"' "$BASE/used-$port.log" || fail "port $port: no port_in_use line"
  kill -TERM "$AGENT"
  wait "$AGENT"
  code=$?
  [[ "$code" == 143 ]] || fail "port $port: exit $code after SIGTERM, expected 143"
  say "port $port in use for 6 s: the agent waited, then started"
done

hold 18297 90
agent stop
wait_log stop port_in_use 20 || fail "no port_in_use line"
kill -TERM "$AGENT"
start=$SECONDS
wait "$AGENT"
code=$?
(( SECONDS - start <= 2 )) || fail "SIGTERM during the wait: the agent took $(( SECONDS - start )) s"
[[ "$code" == 143 ]] || fail "SIGTERM during the wait: exit $code, expected 143"
say "SIGTERM during the wait: 143"

agent late
wait_log late port_in_use 20 || fail "no port_in_use line"
start=$SECONDS
wait "$AGENT"
code=$?
took=$(( SECONDS - start ))
[[ "$code" == 75 ]] || fail "port in use for good: exit $code, expected 75"
(( took >= 27 && took <= 33 )) || fail "port in use for good: exit 75 after $took s, expected about 30"
say "port in use for good: 75 after $took s"
say "passed"
