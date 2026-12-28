# Contract conformance

This table compares mxl-fabrics-agent with the media function contract (draft of 2026-12-27), one row per requirement id, in the order of the contract.
Date: 2026-12-27. Agent version: 1.7.6 plus the unreleased changes in `CHANGELOG.md`.
Status: `met` = evidence in this repository was looked at; `gap` = not met, or no evidence ("not tested" means only a test could show it and none is in the repository); `partly` = split, the missing part is named; `not applicable` = cannot apply to this agent, with the reason.
The agent is a replication agent: one per host, it reads origin flows and writes mirror flows. It has one NMOS node, no device, no senders, no receivers, no previews, no tally, no GPU use.
Paths are relative to the repository root. "Not tested" never means a test failed.

## 1.5 Conformance

| id | status | evidence |
| --- | --- | --- |
| MF-CON-1 | gap | Every applicable MUST met: no, see "Gaps" at the end |
| MF-CON-2 | met | Not applicable rows carry a reason: this table |
| MF-CON-3 | partly | SHOULD deviations are named in this table. Missing: a reason is not written down for each (e.g. MF-NET-7 sub-path, MF-API-2 WebSocket) |
| MF-CON-4 | met | Conformance table in the repository: this file |

## 2. Configuration

| id | status | evidence |
| --- | --- | --- |
| MF-CFG-1 | met | Every setting by environment: `environmentValues()` and `configKeys()` in `src/config/config.cpp`; one JSON file (`AGENT_CONFIG_FILE`), `src/main.cpp`; README "Configuration" |
| MF-CFG-2 | met | Environment, file, default: `loadLayered()` in `src/config/config.cpp`; `tests/unit/test_config.cpp` "config defaults and precedence" |
| MF-CFG-3 | met | Unknown variables ignored: `environmentValues()` keeps known keys only |
| MF-CFG-4 | met | Invalid value exits 78: `ConfigError` handler in `src/main.cpp`, messages name the key (`parseInt()`, `parseBool()` in `src/config/config.cpp`); the errors have unit tests, the exit code itself has no test |
| MF-CFG-5 | partly | README "Configuration" has one table with name, default, meaning. Missing: the restart column (only `restart_required` in `GET /api/v1/config`, list in `isRuntimeKey()`) |
| MF-CFG-6 | met | Standard names used where the setting exists (`configKeys()`); older names `MXL_ROOT`, `CLEANUP_MIRRORS_ON_EXIT` stay as aliases (`alignAlias()`) |
| MF-CFG-7 | not applicable | No secret settings exist (README "Configuration") |
| MF-CFG-8 | partly | No internet needed to start (`src/main.cpp`); the agent's own HTTP client reads no proxy variables (`src/util/httpclient.cpp`). Missing: the proxy behaviour of the NMOS library was not checked and is not documented |
| MF-CFG-9 | met | Environment wins over the saved file: `loadLayered()`; `ConfigStore::updateFile()` refuses and `importDocument()` skips keys set by the environment (`src/config/store.cpp`); `tests/unit/test_config.cpp` |

## 3. MXL domains and flows

### 3.1 Domains

| id | status | evidence |
| --- | --- | --- |
| MF-MXL-1 | met | Scan path, late domains, ids not unique: `scanOnce()` and `DomainScanner::loop()` in `src/inventory/scanner.cpp` (rescan plus inotify, id read from `domain_def.json`, one record per directory); `tests/unit/test_inventory.cpp` |
| MF-MXL-2 | not applicable | No single output domain: the agent writes `mirror-<domain id>` directories below the scan path, with the id of the origin (see MF-CLS-6) |
| MF-MXL-3 | met | Other id in `domain_def.json`: error `mirror_domain_id_mismatch`, nothing written (`Controller::tick()` in `src/reconcile/controller.cpp`); no test |
| MF-MXL-4 | met | Writes only mirror directories with its own marker and owner id (`Controller::tick()`, `cleanupMirrors()`; README "Mirror cleanup"); the peer test uses a scratch domain in the temporary directory, not in the MXL root |
| MF-MXL-5 | met | `domain_def.json` and `options.json` written only when missing (`Controller::tick()`) |
| MF-MXL-6 | met | No shared IPC namespace: MXL files only; `deploy/mxl-fabrics-agent.yaml` does not set `hostIPC` |
| MF-MXL-18 | met | No MXL garbage collection call in `src/`; removal only of own marked mirrors (`cleanupMirrors()`, `cleanupMirrorFlows()`; `tests/unit/test_mirror_cleanup.cpp`, `tests/integration/flow_cleanup.sh`) |

### 3.2 Flows

| id | status | evidence |
| --- | --- | --- |
| MF-MXL-7 | met | A mirror keeps the origin's flow definition and media type; `tests/integration/tcp_mesh.sh` replicates `video/v210` and `audio/float32` flows |
| MF-MXL-8 | met | A mirror never changes format in place: an origin that returns with another definition is removed and created again (`flowDefinitionChanged()` in `src/mirror/lifecycle.cpp`, README "Rebuild rules", `tests/integration/rebuild.sh`); no agent setting changes a format |
| MF-MXL-9 | not applicable | No history setting of its own: a mirror copies the origin domain's `options.json` (README "tmpfs size") |
| MF-MXL-10 | met | Number, format, history of written flows: README "tmpfs size" (table and formula per mirrored flow) |
| MF-MXL-11 | gap | Audio commit size hint: `mxlCreateFlowWriter` is called without writer options in `src/fabric/domain.cpp`, the hint is not set |
| MF-MXL-12 | met | Source stops, disappears, is recreated: inode check and `MXL_ERR_FLOW_INVALID` lead to a reopen (`src/fabric/domain.cpp`); `tests/integration/tcp_mesh.sh` (re-created flow), `rebuild.sh`, `recreate_shared.sh`, `mirror_vanished.sh`. Writer pause, stop, replace, kill and a removed domain have lab results in the pull request, not a repository test |
| MF-MXL-13 | met | Late or missing grains tolerated and counted: `MXL_ERR_OUT_OF_RANGE_TOO_LATE` handling in `src/fabric/domain.cpp`, `replication_origin_gaps_total`; `tests/integration/tcp_mesh.sh` (flow with gaps), `invalid_grains.sh` |
| MF-MXL-14 | not applicable | No read delay: the source sends each grain when it is committed. Readers of a mirror choose their own delay (README "What a media function needs", point 5) |

### 3.3 MXL version

| id | status | evidence |
| --- | --- | --- |
| MF-MXL-15 | met | Pinned commit: `MXL_REF` in `docker/Dockerfile`, the same commit in `.github/workflows/ci.yaml` and `src/version.hpp` |
| MF-MXL-16 | not applicable | Same commit for all functions is a property of an installation; the agent shows its pin in `/api/v1/info`, the `startup` log line and the image label |
| MF-MXL-17 | met | Pin change announced separately: the pin has not changed since the first release (history of `docker/Dockerfile`); the first entry of `CHANGELOG.md` names the commit |

## 4. Time

| id | status | evidence |
| --- | --- | --- |
| MF-TIM-1 | met | TAI only: indexes come from the origin flow and `mxlGetCurrentIndex` (`src/fabric/domain.cpp`); `tests/integration/tcp_mesh.sh` "grain indices match" |
| MF-TIM-2 | met | No clock of its own: a mirror gets the origin's indexes; the lane interval only decides when to look (`src/fabric/domain.cpp`, README "Audio timing") |
| MF-TIM-3 | partly | The TAI offset is read at start, shown in `/statusz`, `/api/v1/info` and the gauge `tai_offset_seconds`, and the agent starts anyway (`src/main.cpp`, `taiOffsetSeconds()` in `src/util/net.cpp`). Missing: only an offset of 0 is reported, as a warning, not a comparison with the current TAI-UTC offset; no "untrusted" field in `/readyz`; no trusted metric |
| MF-TIM-4 | not applicable | No outputs that start together: each mirror flow carries the indexes of its origin |
| MF-TIM-5 | met | Delay documented and as metrics: README "Audio timing"; `replication_lag_ms`, `replication_sample_age_seconds` (SPECIFICATION.md §12.3) |

## 5. NMOS

### 5.1 Specifications

| id | status | evidence |
| --- | --- | --- |
| MF-NMOS-1 | not applicable | No senders or receivers; the agent registers one IS-04 node (`src/nmos/node.cpp`) |
| MF-NMOS-2 | not applicable | No senders or receivers |

### 5.2 Identity

| id | status | evidence |
| --- | --- | --- |
| MF-NMOS-3 | met | Node id is UUIDv5 of `NMOS_SEED` (`nmosNodeId()` in `src/util/uuid.hpp`); it is the only id. Unset seed uses `HOST_ID` (README "Configuration"); `tests/unit/test_config.cpp` |
| MF-NMOS-4 | not applicable | No senders or receivers |
| MF-NMOS-5 | met | Different seeds give different ids: UUIDv5 of the seed (`nmosNodeId()`); no test compares two seeds |
| MF-NMOS-6 | met | `NMOS_LABEL` sets the node label: `src/nmos/node.cpp` (`label`), `src/config/config.cpp` |
| MF-NMOS-7 | met | `NMOS_TAGS` added to the node: `parseTags()` in `src/config/config.cpp`, tag loop in `src/nmos/node.cpp`; the agent has no device |
| MF-NMOS-8 | not applicable | No senders or receivers |

### 5.3 Labels

| id | status | evidence |
| --- | --- | --- |
| MF-NMOS-9 | not applicable | No senders or receivers |
| MF-NMOS-10 | not applicable | No senders or receivers |
| MF-NMOS-11 | not applicable | No label can be changed by a user: the node label comes from `NMOS_LABEL` only |
| MF-NMOS-12 | not applicable | No ports |

### 5.4 Registry

| id | status | evidence |
| --- | --- | --- |
| MF-NMOS-13 | met | Registry and query settings with the defaults: `src/config/config.cpp` (`NMOS_QUERY_PORT` = registry port + 1), query address fallback in `src/config/config.hpp`; `tests/unit/test_config.cpp` |
| MF-NMOS-14 | met | `NMOS_DNS_SD` defaults to false; then `pri` and `highest_pri` switch off browse and mDNS (`src/nmos/node.cpp`); `tests/unit/test_config.cpp`. That no Avahi or D-Bus is needed is stated in SPECIFICATION.md §13, not tested here |
| MF-NMOS-15 | met | Registry away: replication goes on, the node registers again without a restart: `tests/integration/readyz.sh` (registry stopped, then a new one started) |

### 5.5 Announced addresses

| id | status | evidence |
| --- | --- | --- |
| MF-NMOS-16 | met | `NMOS_HOST_ADDRESS` or the first non-loopback IPv4 (`src/config/config.cpp`, `firstNonLoopbackIPv4()` in `src/util/net.cpp`) is used for href, `api.endpoints[].host` and the service href (`src/nmos/node.cpp`) |
| MF-NMOS-17 | met | Host name, `0.0.0.0` and loopback are refused: `announceableAddress()` in `src/util/net.cpp`; `tests/unit/test_config.cpp` |
| MF-NMOS-18 | not applicable | No public browser URL is announced |

### 5.6 Connections (IS-05)

| id | status | evidence |
| --- | --- | --- |
| MF-NMOS-19 | not applicable | No senders (section 5.6 does not apply to a replication agent, MF-CLS-6) |
| MF-NMOS-20 | not applicable | No device, no receivers |
| MF-NMOS-21 | not applicable | No receivers |
| MF-NMOS-22 | not applicable | No senders or receivers |
| MF-NMOS-23 | not applicable | No receivers |
| MF-NMOS-24 | not applicable | No receivers, no connections of its own |
| MF-NMOS-25 | met | Does not change connections of other nodes: it only reads IS-05 `/active` (`src/nmos/observer.cpp`); the only registry write is the DELETE of its own node (`src/nmos/node.cpp`) |
| MF-NMOS-26 | not applicable | No Connection API |
| MF-NMOS-27 | not applicable | No Connection API |

## 6. Network and ports

| id | status | evidence |
| --- | --- | --- |
| MF-NET-1 | met | `WEB_PORT`, `NMOS_PORT` (WebSocket on `NMOS_PORT` + 1), `FABRIC_PORT_BASE` and `FABRIC_PORT_COUNT`: `src/config/config.cpp`, README "Ports" |
| MF-NET-2 | met | Two agents on one machine with different ports: `tests/integration/tcp_mesh.sh` |
| MF-NET-3 | met | Port not bound exits 75: `http_bind_failed` in `src/main.cpp`; NMOS start failure sets `fatal_ = 75` in `Controller::start()`; SPECIFICATION.md §12.6. No test |
| MF-NET-4 | partly | Host networking is needed for RDMA and the reason is documented (README "Running on the platform"). Missing: a run on an isolated container network with the `tcp` provider is not tested; every example uses host networking |
| MF-NET-5 | not applicable | No optional listeners; the rebuild test hook is off by default (`MIRROR_ADMIN_REBUILD`). Note: `/api/v1` has no authentication (README "Test hook") |
| MF-NET-6 | not applicable | No listener that is used only inside the container |
| MF-NET-7 | partly | The UI is one embedded page that loads nothing from other hosts or ports and uses no WebSocket (`web/src/App.vue`, `web/vite.config.js`). Missing: its requests use paths from the root (`/api/v1/...`), so it does not work under a sub-path; not tested behind an HTTPS proxy |
| MF-NET-8 | not applicable | No uploads |

## 7. Health and exit codes

| id | status | evidence |
| --- | --- | --- |
| MF-HLT-1 | partly | `/livez` is 200 and depends on nothing external (`Controller::handle()` in `src/reconcile/controller.cpp`). Missing: it does not look at the replication engine, it only shows that the process answers |
| MF-HLT-2 | met | 200 once the node was registered at least once since the start (latch in memory), 503 with `reason` before; a lost registry shows as `nmos_registered` in the body and the gauge `mxl_fabrics_agent_nmos_registered` (`/readyz` in `src/reconcile/controller.cpp`); `tests/integration/readyz.sh` |
| MF-HLT-3 | met | Readiness does not look at peers, flows or replications (`/readyz` in `src/reconcile/controller.cpp`; SPECIFICATION.md §12.1) |
| MF-HLT-4 | gap | Each request has its own thread and nothing limits them (`src/ops/httpserver.cpp`). Run by hand on 2026-12-28: with a limit of 1024 file descriptors and 1200 open connections that send nothing, `/livez` does not answer until they close. Answer time under replication load: not tested |
| MF-HLT-5 | partly | After the listener is up, `/livez` is 200 and `/readyz` is 503 `starting` (`src/reconcile/controller.cpp`). Missing: the fabric provider probe with its retries (up to about 8 s) runs before the listener starts (`src/main.cpp`), so nothing answers during it |
| MF-HLT-6 | met | Exit codes 0, 75, 78, 143: SPECIFICATION.md §12.6, README "Exit codes", `src/main.cpp`; 143 in `tests/integration/shutdown.sh` |

## 8. Shutdown

| id | status | evidence |
| --- | --- | --- |
| MF-SHD-1 | partly | Order and timeout: `Controller::stop()` (release fabric and MXL handles, DELETE the node, remove own mirrors) and the `SHUTDOWN_TIMEOUT_S` alarm in `src/main.cpp`; `tests/integration/shutdown.sh` (exit 143, node deleted, own mirrors removed with `MXL_CLEANUP_ON_EXIT`). Different on purpose: with `MXL_CLEANUP_ON_EXIT=false` the mirror writers are not released, so the mirror flows stay for readers (README "Exit codes") |
| MF-SHD-2 | met | Removes only mirror directories with its own marker and owner id (`Controller::stop()`); `tests/integration/shutdown.sh` checks that another mirror stays |
| MF-SHD-3 | met | No child processes; the alarm ends the process at the timeout (`onAlarm()` in `src/main.cpp`) |
| MF-SHD-4 | met | Registry DELETE has a 1.5 s timeout and the wait before it at most 2 s (`src/nmos/node.cpp`); the alarm covers the rest. No test with an unreachable registry |
| MF-SHD-5 | gap | Recovery after an unclean end: not tested (no test kills the agent with SIGKILL). By design the next start adopts mirrors with its marker and registers the same node id |
| MF-SHD-6 | met | Stop before the replacement starts is supported: nothing is handed over between instances; ids come from the seed and mirrors on disk are opened again at the next start (README "Exit codes", "Rebuild rules") |

## 9. State, library and runtime data

| id | status | evidence |
| --- | --- | --- |
| MF-STA-1 | met | One state directory `STATE_DIR` (default `/config`) with `agent.json`: `src/main.cpp`, README "Configuration" |
| MF-STA-2 | met | State is the one configuration file; the agent has no library and no runtime data. Mirror domains are MXL data below the scan path (README "Configuration") |
| MF-STA-3 | met | State file documented by name: `$STATE_DIR/agent.json` (README "Configuration") |
| MF-STA-4 | met | State read completely at start: `loadConfigFile()` in `src/main.cpp` |
| MF-STA-5 | met | Written to a temporary file, checked, fsync, rename: `ConfigStore::persistUnlocked()` in `src/config/store.cpp`; `tests/unit/test_config.cpp`. No SQLite |
| MF-STA-6 | partly | The environment wins over the file (`loadLayered()`). Missing: the file can hold the peer map with fabric addresses and `LOCAL_NODE_CIDRS`, which belong to one host; this is not documented as a deviation |
| MF-STA-7 | gap | Reading the state of older versions: not tested. The file is a flat key map and unknown keys are ignored (`parseConfig()`) |
| MF-STA-8 | not applicable | No library |
| MF-STA-9 | not applicable | No library |
| MF-STA-10 | not applicable | No uploads |
| MF-STA-11 | met | Full volume: a failed write keeps the old config file (`src/config/store.cpp`, `tests/unit/test_config.cpp`); a mirror that would cross `TMPFS_RESERVE_MB` is not created (`insufficient_space`, README "tmpfs size") |
| MF-STA-12 | not applicable | No playback or on-air action; replication follows the configured mode and the receivers' demand |
| MF-STA-13 | not applicable | No secrets stored |

## 10. Configuration export and import

| id | status | evidence |
| --- | --- | --- |
| MF-EXP-1 | met | `GET /api/v1/config/export` returns the whole configuration as one JSON document (`src/reconcile/controller.cpp`, `configToJson()`); there is no other state |
| MF-EXP-2 | met | `POST /api/v1/config/import` restores it: `ConfigStore::importDocument()`; `tests/unit/test_config.cpp` |
| MF-EXP-3 | partly | Import replaces the file layer: documented in SPECIFICATION.md §12.1. Missing: it is not written whether an import is refused while replications run (it is not refused). No media files |
| MF-EXP-4 | met | No secrets exist, so none are exported (README "Configuration") |
| MF-EXP-5 | not applicable | No media files |

## 11. API and user interface

| id | status | evidence |
| --- | --- | --- |
| MF-API-1 | met | The UI uses only `/api/v1/...` and `/statusz` (`web/src/App.vue`); routes documented in README "HTTP API" and SPECIFICATION.md §8.3. No OpenAPI document |
| MF-API-2 | partly | A slow client cannot block others: one thread per connection, events are queued (`src/ops/httpserver.cpp`, `Controller::stream()`). Missing: live state is sent by server-sent events (`/api/v1/events`) and the UI polls every second, there is no WebSocket; no test with a stalled client |
| MF-API-3 | met | State comes from the server: the UI keeps none and reads the API every second (`web/src/App.vue`) |
| MF-API-4 | not applicable | No API token is supported |
| MF-API-5 | met | Version in `GET /api/v1/info` and in the metric `mxl_fabrics_agent_info` (`src/reconcile/controller.cpp`) |

## 12. Observability

| id | status | evidence |
| --- | --- | --- |
| MF-OBS-1 | met | `GET /metrics` on the web port, Prometheus text: `src/reconcile/controller.cpp`, `Metrics::render()` in `src/ops/metrics.cpp` |
| MF-OBS-2 | met | Prefix `mxl_fabrics_agent_` on every metric: `src/ops/metrics.cpp` |
| MF-OBS-3 | met | Names and labels are listed in SPECIFICATION.md §12.3 and README; changes are in `CHANGELOG.md`. The history of all names was not audited |
| MF-OBS-4 | met | Labels are ids, peers, states, reasons; no flow content, file name or client address. `METRICS_PER_FLOW=false` drops the per-flow labels (SPECIFICATION.md §12.3) |
| MF-OBS-5 | met | Version metric: gauge `info` with `version` and `mxl_version` (`Controller::renderMetrics()`) |
| MF-OBS-6 | partly | `tai_offset_seconds` shows the kernel TAI offset. Missing: a metric that says whether the timing is trusted (see MF-TIM-3) |
| MF-OBS-7 | gap | Real-time scheduling active (0 or 1): no such metric; a failure is only logged (`rt_priority_failed` in `src/util/threading.cpp`) |
| MF-OBS-8 | partly | Counted: `replication_origin_gaps_total`, `replication_late_deliveries_total`, transfer stalls, `replication_errors_total` per flow and peer. Missing: errors per cause (SPECIFICATION.md §12.3: errors are counted, not classified) |
| MF-OBS-11 | met | `# TYPE` line per metric, `+Inf` bucket, values written in full: `src/ops/metrics.cpp`, `tests/unit/test_metrics.cpp` |
| MF-OBS-9 | met | A scrape does not touch the lanes: they count themselves and the reconcile pass copies the counts every 200 ms (`src/ops/lanemetrics.cpp`, README "Audio timing") |
| MF-OBS-10 | met | JSON lines on stdout with `level` (`src/util/logging.cpp`); repeating events are limited, e.g. `fabric_thread_stall`, `replication_failing` (README "Audio timing", "A replication that keeps failing") |

## 13. Previews and monitoring

| id | status | evidence |
| --- | --- | --- |
| MF-PRV-1 | not applicable | No video or audio in the browser |
| MF-PRV-2 | not applicable | No previews |
| MF-PRV-3 | not applicable | No previews |
| MF-PRV-4 | not applicable | No previews |
| MF-PRV-5 | not applicable | No previews |
| MF-PRV-6 | not applicable | No previews |
| MF-PRV-7 | not applicable | No previews |
| MF-PRV-8 | not applicable | No previews |

## 14. Widgets for operator screens

| id | status | evidence |
| --- | --- | --- |
| MF-WID-1 | not applicable | The agent offers no widgets: no `/widgets` route in `src/` (the section applies only to functions that offer them) |
| MF-WID-2 | not applicable | No widgets |
| MF-WID-3 | not applicable | No widgets |
| MF-WID-4 | not applicable | No widgets |
| MF-WID-5 | not applicable | No widgets |
| MF-WID-6 | not applicable | No widgets |
| MF-WID-7 | not applicable | No widgets |
| MF-WID-8 | not applicable | No widgets |
| MF-WID-9 | not applicable | No widgets |
| MF-WID-10 | not applicable | No widgets |
| MF-WID-11 | not applicable | No widgets |
| MF-WID-12 | not applicable | No widgets |

## 15. Tally

| id | status | evidence |
| --- | --- | --- |
| MF-TAL-1 | not applicable | Takes no part in tally |
| MF-TAL-2 | not applicable | Not a vision mixer |
| MF-TAL-3 | not applicable | Not a vision mixer |
| MF-TAL-4 | not applicable | Not a vision mixer |
| MF-TAL-5 | not applicable | Not a vision mixer |
| MF-TAL-6 | not applicable | Not a tally receiver |
| MF-TAL-7 | not applicable | No receivers or senders; a mirror flow keeps the flow id of its origin, so tally follows the origin's sender |

## 16. Resources, real time and security

### 16.1 Container

| id | status | evidence |
| --- | --- | --- |
| MF-SEC-1 | met | Non-root: `USER 1000:1000` in `docker/Dockerfile`, `runAsUser: 1000` in `deploy/mxl-fabrics-agent.yaml`. Another uid or gid is not tested |
| MF-SEC-2 | partly | Run by hand on 2026-12-27 with all capabilities dropped and no privilege escalation (`--cap-drop ALL --security-opt no-new-privileges`), `tcp` provider: the image starts, replicates a 1080p50 flow at full rate and stops with 143. Not available that way, each documented with its reason in the README and `deploy/mxl-fabrics-agent.yaml`: `RT_PRIORITY` (`SYS_NICE`), RDMA memory registration over `verbs` (`IPC_LOCK`; not tested without it), the mirror reader check (`SYS_PTRACE`, `hostPID` and an unconfined AppArmor profile: it reads `/proc/<pid>/maps` of other processes to see who still maps a mirror) |
| MF-SEC-3 | partly | Run by hand on 2026-12-27 with a read-only root file system and a 16 MB tmpfs at `/tmp` (`tcp` provider): works; without a writable `/tmp` the agent exits at start. README "Running on the platform" names the writable paths and the size. Not set in the deploy example and not a repository test |
| MF-SEC-4 | not applicable | The agent writes mirrors into the MXL root |
| MF-SEC-5 | not applicable | No file uploads or archives. Note: the body of a config import has no size limit (`src/ops/httpserver.cpp`) |

### 16.2 CPU and memory

| id | status | evidence |
| --- | --- | --- |
| MF-RES-1 | gap | Measured CPU and memory on a named CPU type: not in the documentation (README has shared memory sizes only; SPECIFICATION.md §15.4 lists the sizing as open) |
| MF-RES-2 | met | No CPU numbers in the code: threads keep the inherited mask; `CPU_AFFINITY` is an optional list set by the deployment (`applyThreadScheduling()` in `src/util/threading.cpp`) |
| MF-RES-3 | not applicable | No memory checks; the space check is on the MXL file system (`TMPFS_RESERVE_MB`) |
| MF-RES-4 | not applicable | No own code that needs CPU features beyond the baseline (no SIMD code in `src/`) |
| MF-RES-5 | gap | Media threads on exclusive CPUs: not tested. Lanes use the inherited mask or `CPU_AFFINITY` (README "Audio timing") |
| MF-RES-6 | met | Memory of written flows with their history: README "tmpfs size" |

### 16.3 Real-time scheduling

| id | status | evidence |
| --- | --- | --- |
| MF-RT-1 | met | Optional and off by default: `RT_PRIORITY` default 0 (`src/config/config.cpp`) |
| MF-RT-2 | gap | Priority at most 49: `RT_PRIORITY` accepts 0 to 99 (`src/config/config.cpp`); README only advises to stay below 50 |
| MF-RT-3 | met | File capability `cap_sys_nice` on the binary: `setcap` in `docker/Dockerfile`, raised at start by `raisePermittedCapabilities()` in `src/util/threading.cpp` |
| MF-RT-4 | partly | Without the permission the thread goes on with normal scheduling and logs the warning `rt_priority_failed` (`src/util/threading.cpp`). Missing: the report as a metric (MF-OBS-7) |
| MF-RT-5 | gap | No allocation, file access or lock waits on the real-time thread: not shown. The lane threads call MXL and libfabric, use standard containers and write log lines (`src/fabric/domain.cpp`) |

### 16.4 GPU

| id | status | evidence |
| --- | --- | --- |
| MF-GPU-1 | gap | The documentation does not say that no GPU is used (it is not used) |
| MF-GPU-2 | not applicable | No GPU use |
| MF-GPU-3 | not applicable | No GPU use |

### 16.5 Requirements per class

| id | status | evidence |
| --- | --- | --- |
| MF-CLS-1 | met | Host networking, `/dev/infiniband`, `IPC_LOCK`, `SYS_PTRACE`, `hostPID` and the AppArmor profile are documented with reasons (README "Running on the platform", "Mirror cleanup"; SPECIFICATION.md §13); all ports come from `WEB_PORT`, `NMOS_PORT` and the `FABRIC_PORT_BASE` block |
| MF-CLS-2 | met | Ids and mirrors kept at a restart: node id from the seed (`nmosNodeId()`), mirror flows stay with `MXL_CLEANUP_ON_EXIT=false` (README "Exit codes", "Rebuild rules"). No test restarts the agent and compares ids |
| MF-CLS-3 | not applicable | Not a gateway |
| MF-CLS-4 | not applicable | Not a gateway |
| MF-CLS-5 | not applicable | Not a gateway |
| MF-CLS-6 | met | Writes only its own mirror domains (marker), keeps flow ids and indexes (`tests/integration/tcp_mesh.sh` "grain indices match"), registers one node and no senders or receivers (`src/nmos/node.cpp`) |

## 17. Image, repository and release

| id | status | evidence |
| --- | --- | --- |
| MF-REL-1 | partly | The release workflow refuses to push a version tag that exists (`.github/workflows/container.yaml`, "Release tag checks"; not run yet, it only runs on a tag). Missing: the short tags `X.Y` and `X` are pushed again with each release, so they move |
| MF-REL-2 | partly | Versions are `X.Y.Z` (`CHANGELOG.md`, tag check in the workflow). Missing: a setting was removed inside major 1 (`TRANSFER_PACING`, added in 1.1.0, removed in 1.2.0; `src/main.cpp` logs it) |
| MF-REL-3 | met | Labels `source`, `licenses`, `io.dmf.mxl.revision` in `docker/Dockerfile`; `revision` and `version` are added by the metadata step of `.github/workflows/container.yaml`. Not read back from a published image |
| MF-REL-4 | partly | CI builds the image from the tag, and the build runs the unit and lane tests (`docker/Dockerfile`). Missing: the integration tests (`.github/workflows/ci.yaml`) run on pull requests and the main branch, the release job does not wait for them |
| MF-REL-5 | partly | Start, ready, SIGTERM, node deleted, own mirror removed: `tests/integration/shutdown.sh`, `readyz.sh`. Missing: a test for the same ids after a restart |
| MF-REL-6 | partly | README (settings, ports, exit codes, API, metrics), `CHANGELOG.md`, `LICENSE`, example deployment in `deploy/`. Missing: a list of the licences of bundled third-party software (only the vendored headers in `third_party/` carry theirs); the example needs more rights than the contract's default (see MF-SEC-2) |
| MF-REL-7 | partly | No secrets found. Missing: `deploy/mxl-fabrics-agent.yaml` uses private addresses, not documentation addresses; README and `CHANGELOG.md` contain measurements from a real installation |
| MF-REL-8 | partly | The release job builds the notes from the `CHANGELOG.md` section and adds the image digest (`.github/workflows/container.yaml`; not run yet). Missing: commit and MXL commit in the notes, and fixed parts for platform changes, update and rollback, and what was tested on hardware |
| MF-REL-9 | gap | Announcing platform work before a release is a process; nothing in the repository shows it |

## 18. What the platform provides

These are duties of the platform, not of the agent.

| id | status | evidence |
| --- | --- | --- |
| MF-PLT-1 | not applicable | Platform duty. The agent documents its path and sizes (README "Configuration", "tmpfs size") |
| MF-PLT-2 | not applicable | Platform duty (README "Clocks and NICs" says what the agent needs) |
| MF-PLT-3 | not applicable | Platform duty |
| MF-PLT-4 | not applicable | Platform duty |
| MF-PLT-5 | not applicable | Platform duty |
| MF-PLT-6 | not applicable | Platform duty |
| MF-PLT-7 | not applicable | Platform duty |
| MF-PLT-8 | not applicable | Platform duty |
| MF-PLT-9 | not applicable | Platform duty |
| MF-PLT-10 | not applicable | Platform duty |
| MF-PLT-11 | not applicable | Platform duty; for the replication agent see MF-CLS-1 |

## Gaps

Every `gap` and `partly` row, one line each.

- MF-CON-1 (gap): open MUST items below.
- MF-CON-3 (partly): not every SHOULD deviation has a written reason.
- MF-CFG-5 (partly): the settings table has no "needs restart" column.
- MF-CFG-8 (partly): proxy behaviour of the NMOS library not checked or documented.
- MF-MXL-11 (gap): audio writers do not set the commit size hint.
- MF-TIM-3 (partly): TAI offset only checked for 0, no "untrusted" in `/readyz`, no trusted metric.
- MF-NET-4 (partly): no test on an isolated container network.
- MF-NET-7 (partly): UI paths start at the root, no sub-path; not tested behind an HTTPS proxy.
- MF-HLT-1 (partly): `/livez` does not look at the replication engine.
- MF-HLT-4 (gap): idle connections can use up the file descriptors, then health does not answer; answer time under load not tested.
- MF-HLT-5 (partly): the fabric provider probe runs before the HTTP listener.
- MF-SHD-1 (partly): with `MXL_CLEANUP_ON_EXIT=false` mirror writers are not released, on purpose.
- MF-SHD-5 (gap): recovery after SIGKILL not tested.
- MF-STA-6 (partly): the state file can hold host-specific peer addresses.
- MF-STA-7 (gap): reading older state files not tested.
- MF-EXP-3 (partly): not documented whether an import is refused while replications run.
- MF-API-2 (partly): server-sent events and polling, no WebSocket; no stalled-client test.
- MF-OBS-6 (partly): no "timing trusted" metric.
- MF-OBS-7 (gap): no metric for active real-time scheduling.
- MF-OBS-8 (partly): errors are not counted per cause.
- MF-SEC-2 (partly): works with all capabilities dropped over `tcp`; `RT_PRIORITY`, `verbs` memory registration and the mirror reader check need `SYS_NICE`, `IPC_LOCK`, and `SYS_PTRACE` with `hostPID` and an unconfined AppArmor profile.
- MF-SEC-3 (partly): works with a read-only root file system and a 16 MB `/tmp` when run by hand; not in the deploy example, no repository test.
- MF-RES-1 (gap): no measured CPU and memory figures.
- MF-RES-5 (gap): exclusive CPUs not tested.
- MF-RT-2 (gap): `RT_PRIORITY` accepts values above 49.
- MF-RT-4 (partly): missing permission is logged, not reported as a metric.
- MF-RT-5 (gap): real-time safety of the lane threads not shown.
- MF-GPU-1 (gap): the documentation does not state "no GPU".
- MF-REL-1 (partly): short tags `X.Y` and `X` move; the tag check has not run yet.
- MF-REL-2 (partly): a setting was removed inside major 1.
- MF-REL-4 (partly): the release does not wait for the integration tests.
- MF-REL-5 (partly): no test for the same ids after a restart.
- MF-REL-6 (partly): no list of third-party licences.
- MF-REL-7 (partly): private addresses in the deploy example; measurements from a real installation in the documents.
- MF-REL-8 (partly): release notes lack commit, MXL commit and the fixed parts.
- MF-REL-9 (gap): no evidence of announcing platform work before a release.
