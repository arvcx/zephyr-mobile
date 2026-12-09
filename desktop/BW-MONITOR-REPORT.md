# Global Banwave Monitor — build & test report (2026-11-28)

Spec: `BW PRD.md`. Two deliverables in one repo pair; no new service, port,
database or dependency was created.

## 1. Backend (`luminous-license-server/go-server`)

Reuses the existing `httpapi.Server`, JSON store, config and deploy unit.

| Piece | File |
| --- | --- |
| Model, aggregation, state machine, loop | `internal/monitor/{model,aggregate,monitor,webhook}.go` |
| Persistence + telemetry auth | `internal/store/monitor.go` (`Monitor`, `SaveMonitor`, `AuthorizeTelemetry`) |
| Additive licence fields | `internal/license/model.go` (`Monitoring`) |
| Routes + handlers | `internal/httpapi/monitor.go`, `internal/httpapi/server.go` |
| Config + env | `internal/config/config.go` (`monitor`, `ZEPHYR_BANWAVE_WEBHOOK_URL`, `clampMonitor`) |
| Wiring | `cmd/server/main.go` |
| Tests | `internal/monitor/{aggregate,webhook}_test.go`, `internal/httpapi/monitor_test.go` |

- `POST /v1/telemetry` — auth = licence `code` + `machine_id`; no licence row
  written; 240/min per IP; 256 KiB body cap.
- `GET /v1/monitor/status` — public, 20/min, no auth; 503
  `monitor_unavailable` when disabled.
- Aggregation: median of per-client medians, never a sum; invalid/stale/outlier
  filtered; drop only vs a previous **valid** value; outage never fabricates a
  `+100 %`.
- Discord posts are server-side only, env-configured, significant-change
  filtered, deduplicated, cooled down, 429-aware; failures never touch the
  license API.

Evidence:

```
go vet ./...            -> clean
go test ./...           -> all packages ok (config, monitor, httpapi, store, ...)
go build -o bin/zephyr-license.exe ./cmd/server   -> EXIT 0
```

## 2. Client (`Zephyr`)

| Piece | File |
| --- | --- |
| Process-wide telemetry collector | `src/Bot/TelemetryCollector.{hpp,cpp}` |
| Protective connection policy | `src/Bot/BanwaveConnectionManager.{hpp,cpp}` |
| Producers | `src/Bot/Bot.cpp` (online count, global suspension) |
| Driver + members | `src/Core/Application.{hpp,cpp}` (`updateBanwaveMonitor`) |
| Settings section | `src/UI/UIManager.cpp` (`drawSettings`) |
| Config section | `src/Core/Config.cpp` (`monitor` defaults) |
| Tests | `tests/GameTests.cpp` (`Monitor.*`) |

The client never sends a password, login token, proxy credential, device
fingerprint or raw packet. `client_id` is random 32-hex, not device-derived.

Settings live in a section of the existing Settings page: Enable, Auto
Disconnect, Auto Reconnect, Min/Max threshold (0.00–100.00, step 0.01,
`%.2f%%`), Recovery Cooldown, Current Monitoring Status, Online Clients, Last
Ban Rate, Current Player Drop %, and a manual Resume button. Both thresholds are
percentages: `100.00` is a total player drop, never `1.0`.

Connection policy guarantees: only touches bots it stopped; never trips on an
unavailable endpoint and never treats one as recovery; never reconnects a
suspended account; a user-restarted bot is opted out for the rest of the trip;
trip state is `SUSPECTED_BANWAVE`/`ELEVATED_ACTIVITY` only.

## 3. Tests

```
Release solution build              -> build-vs\x64\Release\Zephyr.exe (~16.06 MB)
UITests        66 passed, 0 failed
GameTests     336 passed, 0 failed
ProtocolTests  39 passed, 0 failed
SmokeTests     66 passed, 0 failed
CoreTests      50 passed, 0 failed
LicenseTests   26 passed, 0 failed
```

**583 passed, 0 failed.**

Backend on 2026-11-28: `gofmt` clean, `go vet ./...` clean, `go test ./...` all
packages ok, `go build ./cmd/server` EXIT 0.

New monitor tests (all pass):

- `Monitor.parsesTheGlobalOnlineCountFromTheVerifiedServerLines`
- `Monitor.thresholdsAreFractionsAndSurviveARestart`
- `Monitor.anUnavailableBackendNeverTripsNorCountsAsARecovery`
- `Monitor.aTickWithNoFleetAndNoBackendIsInert`
- `Monitor.aTripStopsTheFleetAndLeavesAUserRestartAlone`
- `Monitor.aSuspendedAccountIsNeitherHeldNorResumed`
- `Monitor.parsesTheOfficialSiteReferenceFromTheStatusReply`

### Official-site cross-check (§ "if no client is on, compare with real Growtopia")

Asked as: *"if no bot is online we can compare with real Growtopia — how many
are online on its website, and whether the server is up or maintenance; here's
the link, just scrape https://growtopiagame.com/"*. Implemented server-side in
`internal/monitor/official.go` (`OfficialSource`):

- Scrapes `https://growtopiagame.com/detail`, whose own JS treats
  **`online_user <= 0` as "Server is down for maintenance!"**, every 60 s
  (`monitor.official_url`, `official_interval_seconds`, `official_fallback_url`;
  empty URL disables it).
- **The production VPS is `403 Forbidden` by growtopiagame.com for every user
  agent** (verified for the site host, `www`, `http`, and against
  `server_data.php`; no IPv6). So when the direct scrape fails, the backend
  falls back to **NorthGems** `https://northgems.net/api/online`, the
  already-integrated public API that republishes the official count
  (`detail.src = "growtopia-official"`). NorthGems' Cloudflare needs UA
  `Zephyr-License-Bot/1.0` (otherwise a JS challenge page, not JSON). Its own
  `stale: true`, `ok: false`, or a non-official source are refused.
  `official_source` reports `growtopiagame.com` vs `northgems.net`.
- **Reference only.** `official_status`/`official_players`/`official_fresh`/
  `official_checked_at` are added to `GET /v1/monitor/status`; they never feed
  `player_drop_percent`, which stays a **median of fresh client telemetry**. A
  stale/failed reading keeps the last known value but is marked not fresh and is
  never read as maintenance. With no sensors at all, a fresh `maintenance`
  reading yields `SERVER_UNAVAILABLE`; a fresh `up` reading keeps
  `MONITORING_UNAVAILABLE` but adds the real number. A client reporting
  connection state but no player sample is `INSUFFICIENT_DATA`, not an outage;
  only a fresh sample of zero is `SERVER_UNAVAILABLE`.
- Discord `monitorEmbed` adds **Official Site** (`N online` / `maintenance` /
  `unavailable`, `(stale)`, `(mirror)`); webhook `[Server] Unavailable` and
  `[Monitor] Insufficient telemetry` append `(official site: ...)`.
- Zephyr Settings adds **Players Online (Zephyr)** and
  **Official Site (growtopiagame.com)**; `TelemetryCollector::parseMonitorStatus`
  parses the `official_*` fields.
- Backend tests: `official_test.go`, `TestOfficialSiteReferenceNeverFeedsTheDrop`,
  `TestOfficialSiteReferenceOnNoTelemetry`, `TestOfficialSiteMaintenanceWithNoTelemetry`,
  `TestOfficialSiteStaleReadingNotTrusted`, `TestClientWithoutSamplesIsInsufficientDataNotServerUnavailable`,
  `TestClientWithFreshZeroSampleIsServerUnavailable`. Client test:
  `Monitor.parsesTheOfficialSiteReferenceFromTheStatusReply`.

### The former collect-range failures are resolved

The working tree had lowered `BotConfig::kMaxCollectRangeTiles` from the
committed `25` to `5` without updating the committed tests. The owner chose the
revert, so `kMaxCollectRangeTiles` is `25` again and
`BotAPI.cpp` now formats its refusal from that constant instead of the
hardcoded `"1..5"`. All three old failures pass.

## 4. Deployment (section 16) - DONE on the existing VPS

Deployed 2026-11-28 05:08 UTC to the existing host (`admin@13.55.183.221`), reusing
the running service. No new service, port, database or credential was added.

- Service: `zephyr-license.service` (unit already existed), `WorkingDirectory=/opt/sylphie-license`,
  `ExecStart=/opt/zephyr-license/zephyr-license -config /opt/zephyr-license/config.json`,
  data at `/opt/sylphie-license/data/licenses.json`, env file `/etc/sylphie-license.env` (0600 root).
- Binary: Linux/amd64 cross-build `go build -trimpath -ldflags="-s -w"`,
  installed 0755 root at `/opt/zephyr-license/zephyr-license`,
  sha256 `f9e7cc6740a67af500f48ec0b44e2b00f9e71b652354185e264351d0a92c3c0e`.
- Backups before the change (`/opt/zephyr-license/backups/`, stamp `20261128-050743`):
  previous binary, `config.json`, `licenses.json` (491,584 bytes) and the unit file.
- `ZEPHYR_BANWAVE_WEBHOOK_URL` was appended once to `/etc/sylphie-license.env`
  (not in either repo, not in a config file); the running process has it
  (`/proc/<pid>/environ`, 1 match).
- `config.json` has no `monitor` block; the compiled defaults apply
  (10 s evaluation, 60 s persist, 0.10 % banwave / 0.05 % elevated, 90 s sample
  freshness, 300 s client staleness, 24 h retention).

Verification after restart:

```
systemctl is-active zephyr-license   -> active
GET /v1/health                       -> {"ok":true,"service":"zephyr-license"}
GET /v1/monitor/status               -> ok, state MONITORING_UNAVAILABLE,
                                        online_clients 0, last_ban_rate 0,
                                        drop_available false
POST /v1/telemetry (bogus)           -> {"ok":false,"reason":"machine"}
POST <webhook>                       -> HTTP 204
data/licenses.json                   -> parses, 31 licenses, monitoring block present
journal                              -> no error lines after restart
```

Rollback (binary + data), if ever needed:

```bash
sudo cp -a /opt/zephyr-license/backups/zephyr-license.20261128-050743 /opt/zephyr-license/zephyr-license
sudo cp -a /opt/zephyr-license/backups/licenses.json.20261128-050743 /opt/sylphie-license/data/licenses.json
sudo systemctl restart zephyr-license
```

No live game session was run. A real banwave alert was not forced: injecting
synthetic telemetry into the production aggregate would fabricate global
statistics, so the monitor's alert path is covered by its Go tests and the
webhook's live reachability by the HTTP 204 above.

**Re-deployed 2026-11-28 ~06:15 UTC for the official-site cross-check.** New
Linux/amd64 binary (8,552,632 bytes, sha256 `7af17d589a85d985362abea56e886ab4b693d2752c0a38370a488335c1b8242c`)
at `/opt/zephyr-license/zephyr-license`, previous binary saved as
`/opt/zephyr-license/backups/zephyr-license.20261128-061528`, service
restarted. `config.json` has no `monitor` block, so the new keys take their
compiled defaults (`official_url=https://growtopiagame.com/detail`,
`official_fallback_url=https://northgems.net/api/online`, `official_interval_seconds=60`).
Verified live after restart: `GET /v1/health` ok, `GET /v1/monitor/status`
reports `official_status=up`, `official_players` (~57-64k, matches
`growtopiagame.com/detail` read from this machine within minutes), `official_fresh=true`,
`official_source=northgems.net`, `drop_available=false`, no drop; journal has
`official site reference ... source=northgems.net` and no errors; `licenses.json`
intact. The direct scrape from the VPS gets `403`, which is why the mirror
answers; `official_fresh=true` and `official_source` say so.
