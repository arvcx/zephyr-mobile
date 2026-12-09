# Configuration

The settings live in **`config.json` beside the executable**. That file is
always there: the app writes it on the first start, and it is where every
change is saved. The folder this app ships in is self-contained --

```
Zephyr.exe
config.json        the settings
items.dat          the item catalogue
scripts/           the Lua scripts
```

-- so a VPS is a folder and a file to copy, and there is nothing to look for
in `%LOCALAPPDATA%`.

There is **no command line**: the flags the early builds had (`--root`,
`--config`, `--set`, `--exec`, `--headless`) are gone, and every invocation
without a flag exits with the usage text. The settings change in two ways:

- **By hand** — edit `config.json` and start the app. The file is read at
  start and written back when something changes, so a value you edit survives
  the next run.
- **From the interface** — the **Settings** page and the switches on the
  panels write to the same file and save it.

Keys are addressed as `section.key`. An unknown key is not an error: it is
stored and preserved, so a configuration written by a newer build survives a
downgrade.

**What is in the file:** the settings, all of them, with their current values.
The file is meant to be read and edited, so a setting that is not in it is a
setting nobody can find.

**What is not in the file:** the app version, the presence identity, the
protocol constants and the licence server. Those are compiled into the binary
or kept in the secret store, so editing the file cannot talk the app into a
different build or a different licence server. The licence server is not a
setting at all: it is compiled in (obfuscated, so it does not appear in
`strings`) and a build that has to talk to another host keeps the override in
`SecureStorage`.

Every key in the tables below is read by the code. A key that nothing reads is
a setting that cannot do anything, and `Config.everySchemaKeyIsReadByTheCode`
in `CoreTests` fails when one appears.

The state *beside* the settings -- the bots, the proxy pool, the logs, the
licence envelope -- lives under `ZEPHYR_HOME`, or the platform user-data
directory when that variable is absent.

## general

The section is empty. There is no language switch (the interface is English)
and no window behaviour to configure. The theme is chosen in Settings, not
here: see `appearance.theme_preset`.

## appearance

| Key | Type | Default | Meaning |
| --- | --- | --- | --- |
| `ui_scale` | number | `1.0` | Widget scale multiplier |
| `font_scale` | number | `1.0` | Font scale multiplier |
| `rounding` | number | `4.0` | Corner rounding in pixels |
| `compact_rows` | bool | `true` | Tighter row height |
| `hide_jammer_bot_names` | bool | `false` | Display `HIDDEN` for bot names in worlds with an active Signal Jammer |
| `theme_preset` | int | `0` | Which of the six themes: 0 Dark, 1 Light, 2 Blue, 3 Red, 4 Purple, 5 Green |
| `animate` | bool | `true` | Interface animations |

`theme_preset` is the whole theme mechanism: the app reads it at startup and
opens in that theme, and Settings writes it when a theme is picked. An
unknown value falls back to Dark rather than to "no theme", because the six
presets are fixed and a value naming a seventh is a stale file, not a
request.

There is deliberately **no** accent colour key. The presets own their
colours and the user picks one of them; a key that overrode the accent would
have overridden it for every preset, and the themes would have differed only
in their background.

## assets

| Key | Type | Default | Meaning |
| --- | --- | --- | --- |
| `game_asset_root` | string | *(empty)* | The game's own install directory. Empty means "detect it" |
| `auto_detect` | bool | `true` | Look for the install when the root is empty |
| `atlas_load_budget` | int | `2` | Sprite atlases loaded per frame |
| `atlas_cache_size` | int | `512` | Composites kept in the sprite cache |

The tile atlases are compiled into the executable, so a machine with no install
still draws real sprites; nothing is downloaded at run time.

## network

| Key | Type | Default | Meaning |
| --- | --- | --- | --- |
| `connect_timeout_ms` | int | `10000` | How long a bot waits for the game socket to connect |

There is no host or port key: the address comes from the `server_data`
handshake, and a value offered here would be a guess that quietly sends a bot
to the wrong machine.

## proxy

| Key | Type | Default | Meaning |
| --- | --- | --- | --- |
| `force_direct` | bool | `false` | The Google sign-in fetches its entry URL directly, ignoring the proxies |

The proxy pool itself is not configuration: it lives in
`config/proxy_pool.json`, with the passwords in `SecureStorage`.

## ui

The view preferences of the panels. They change what a page shows and never
what the app does.

| Key | Type | Default | Meaning |
| --- | --- | --- | --- |
| `fleet_online_only` | bool | `false` | The fleet page hides the bots that are offline |
| `players_local_only` | bool | `false` | The player list shows the bot's own player only |
| `growscan_auto` | bool | `true` | The GrowScan page rescans when the world changes |
| `growscan_only_gems` | bool | `false` | The GrowScan page shows the gem drops only |

## bots

| Key | Type | Default | Meaning |
| --- | --- | --- | --- |
| `tick_rate_ms` | int | `50` | The bot manager's tick interval |
| `max_bots` | int | `16` | The user's own guard rail on concurrent bots |
| `auto_start` | bool | `false` | Start the saved bots on launch |
| `reconnect_max_delay_ms` | int | `60000` | The ceiling for the backoff between two automatic login attempts |
| `remember_credentials` | bool | `true` | Offer to store a new bot's password in `SecureStorage` |
| `pathfinding_max_nodes` | int | `20000` | The pathfinder's safety valve on a huge world |

The per-bot settings live in the bot's own profile (`bots/bots.json`), not
here: whether a bot reconnects, how long it waits, whether it leaves the world
for a moderator, its maximum ping (`max_ping_ms`), pacing and proxy are all per
bot. A global switch over them would silently undo what the user chose for one
bot.

## scripts

| Key | Type | Default | Meaning |
| --- | --- | --- | --- |
| `instruction_budget` | int | `2000000` | Lua instructions per resume slice; `0` disables the hook |
| `allow_file_io` | bool | `true` | Let a script read and write files under `script_root` |
| `allow_http` | bool | `true` | Let a script reach the network |
| `script_root` | string | `scripts` | The directory scanned for scripts |

Turning a permission off makes the call refuse with a message, rather than
removing the module: a script that asks for something it may not have gets an
answer it can report, not a silent nil.

Memory is capped in code (`LuaRuntime.hpp`), not by a configuration key.

## logging

| Key | Type | Default | Meaning |
| --- | --- | --- | --- |
| `level` | string | `info` | `trace`, `debug`, `info`, `warn`, `error` |
| `file_logging` | bool | `true` | Write `logs/zephyr.log` |
| `file_name` | string | `zephyr.log` | Log file name |
| `max_file_bytes` | int | `4194304` | Rotate at this size |
| `max_files` | int | `5` | Rotated files to keep |
| `console_sink` | bool | `true` | Mirror records to the terminal |
| `ui_capacity` | int | `5000` | Records kept in the Console page ring buffer (floored at 100) |
| `ui_autoscroll` | bool | `true` | The Console page follows the newest record |

A release build floors the level at `info`, whatever the file says: the debug
stream carries licence and handshake internals.

## discord

| Key | Type | Default | Meaning |
| --- | --- | --- | --- |
| `show_party` | bool | `true` | Show the party size in the presence |

The presence's own identity (application id, large image) is compiled in
(`src/Core/DiscordConstants.hpp`) and is not configuration.

## storage

The section is empty. The state root is `ZEPHYR_HOME` or the platform
directory, and the log files rotate by count (`logging.max_files`), not by age.

## advanced

The section is empty. The packet log, the verbosity and the error handling are
per bot (the packet gates in the bot's own profile) or compiled in.

## updates

| Key | Type | Default | Meaning |
| --- | --- | --- | --- |
| `manifest_url` | string | *(empty)* | Release manifest; empty disables the checker |
| `check_on_startup` | bool | `false` | Check once during startup |
| `minimum_interval_hours` | int | `6` | Floor between two checks |

With an empty `manifest_url` the application makes no outbound update request,
and `update check` returns `UPDATE_DISABLED`. See
[updates.md](updates.md).

## license

The licence server is **not** a setting. It is compiled into the binary
(`src/Core/LicenseEndpoint.hpp`, obfuscated so it does not appear in
`strings`), and a build that has to talk to another host keeps the override
in `SecureStorage` under `license.server` -- the `license server <url>`
command writes it there.

It is not in `config.json` on purpose: that file belongs to the user, and the
licence server does not.

The licence itself is not a config key either. A code is exchanged with the
server once, and the signed envelope that comes back is written to
`SecureStorage` under `license.envelope`, which on Linux is a `0600` file in
the config directory and on Windows is DPAPI. Nothing readable ends up in
`config.json`.

The flow on first launch is: the window shows a login gate, you paste the code
from your Discord DM, the app posts it to `<activation_url>/v1/activate`, the
server binds the code to this machine on first use and returns an envelope, the
app verifies the signature with the public key compiled into
`src/Core/LicenseKeys.hpp` and stores it. Every later launch verifies the stored
envelope **offline**, with no network request, so a machine that cannot reach
the server still starts.

`Settings ▸ License` shows the same state, redeems a code and clears this PC.
Clearing removes the stored envelope, not just the in-memory license.

### What the license controls

| Field | Effect |
| --- | --- |
| `max_bots` | Hard cap on running bots. `0`, or a payload with no such field, means unlimited |
| `machine_id` | Present means one PC only; a mismatch is refused as `LICENSE_MACHINE_MISMATCH` |
| `expires_at` | `0` is perpetual |

`bots.max_bots` in the config is a *separate*, lower guard rail. The stricter of
the two applies, and a cap the license imposes is reported as
`LICENSE_BOT_LIMIT_EXCEEDED` — raising the number in the config file does not
raise what was paid for.

A `max_bots` that is not an integer is rejected outright rather than being read
as `0`. Reading it as `0` would turn a typo in the minting tool into an
unlimited license, which is the one direction a mistake must not go.
# Farm and automatic reconnect

On the Farm automation card, **Punch / Break only** punches eligible blocks on
the selected tiles without placing a new block. A running place-and-break task
waits when its chosen block runs out and resumes when it returns to inventory;
Stop still cancels it. These settings are saved per bot.

In the Auto Reconnect settings, the optional destination accepts `WORLD|DOOR`.
Only automatic reconnect attempts use this destination. Leave it blank to remain
at the world selection menu. A manual Start or Reconnect does not auto-join it.

### Proxy pool and direct connections

Proxies added in the Proxy page are assigned automatically on the bot's next
Start or Reconnect. Adding an entry does not replace an already connected
session. A custom per-bot proxy takes precedence over automatic assignment.
The `bots.ignore_hosts_for_direct` (Direct without hosts) option only affects
connections when no proxy pool or custom proxy is configured; it does not
bypass the proxy pool. When the pool has no usable capacity, startup returns an
error instead of silently choosing a direct connection.

### Startup verification

Saved automatic assignments with an empty/missing pool refuse login until the
pool is restored or the route is explicitly changed. Startup checks run on
Start/Reconnect; they are not a periodic background game-session probe. Normal
Check proxies / Test performs quick SOCKS5 authentication and UDP association;
Maintenance > Full game test (all) retains the complete diagnostic. See
[automatic startup checks](PROXY_STARTUP.md) for caching and failover details.

### Temporarily disabled built-in activities (December 2, 2026)

Auto Crime, Auto Surgery and Ghost Hunt are held out of the public client.
Their saved configuration remains readable but does not enable execution.
The UI and task manager share a fixed availability policy, with no user/Lua
setting to override it. See [public release readiness](PUBLIC_RELEASE_READINESS.md).
