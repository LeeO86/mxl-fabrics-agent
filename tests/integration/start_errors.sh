#!/usr/bin/env bash
# Settings the agent does not take end the start with 78 and name the setting; an empty value counts as not set.
set -u -o pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BIN="${BIN:-$ROOT/build/mxl-fabrics-agent}"

fail() { echo "[start-errors] FAIL: $*" >&2; exit 1; }
say() { echo "[start-errors] $*"; }

[[ -x "$BIN" ]] || fail "agent binary missing: $BIN"
BASE=$(mktemp -d /dev/shm/mfa-start.XXXXXX)
mkdir -p "$BASE/mxl"

run() { # setting=value...; prints the exit code, output in $BASE/out
  timeout 5 env HOST_ID=node-a MXL_ROOT="$BASE/mxl" STATE_DIR="$BASE/state" DEFAULT_PROVIDER=tcp NMOS_ENABLE=false WEB_PORT=18195 \
    NMOS_HOST_ADDRESS=192.0.2.1 "$@" "$BIN" >"$BASE/out" 2>&1
  echo $?
}

for setting in WEB_ENABLE=ja NMOS_DNS_SD=2 MXL_CLEANUP_ON_EXIT=ture LOG_LEVEL=verbose WEB_PORT=80a80; do
  code=$(run "$setting")
  [[ "$code" == 78 ]] || { cat "$BASE/out"; fail "$setting: exit $code, expected 78"; }
  grep -q "\"invalid_config\".*${setting%%=*}" "$BASE/out" || { cat "$BASE/out"; fail "$setting: the setting is not named"; }
done
say "wrong values: 78 and the name of the setting"

# timeout ends an agent that runs with SIGTERM (exit 124).
code=$(run WEB_ENABLE=On METRICS_PER_FLOW= SCAN_INTERVAL_MS= PEERS= MXL_DOMAIN_SCAN_PATH=)
[[ "$code" == 124 ]] || { cat "$BASE/out"; fail "On and empty values: exit $code, expected a running agent"; }
grep -q '"http_listen"' "$BASE/out" || { cat "$BASE/out"; fail "On and empty values: the agent did not start"; }
say "On and empty values: the agent starts"

# Two agents with one temporary directory: the first one ends its provider probe while the second starts its own.
mkdir "$BASE/tmp"
python3 -c '
import os, sys
while True:
    try:
        os.rmdir(sys.argv[1])
    except OSError:
        pass' "$BASE/tmp/mfa-probe" &
REMOVER=$!
code=$(run TMPDIR="$BASE/tmp")
kill "$REMOVER"
wait "$REMOVER" 2>/dev/null
[[ "$code" == 124 ]] || { cat "$BASE/out"; fail "probe directory of another agent removed: exit $code, expected a running agent"; }
grep -q '"http_listen"' "$BASE/out" || { cat "$BASE/out"; fail "probe directory of another agent removed: the agent did not start"; }
say "another agent removes its probe directory: the agent starts"
say "passed"
