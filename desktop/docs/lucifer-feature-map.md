# Lucifer feature map for Zephyr

Source: [Lucifer-Docs, Lua API v2.86](https://github.com/Seoul-Hub/Lucifer-Docs/blob/main/LUCIFER_LUA_V2_86.md), plus its older [automation](https://github.com/Seoul-Hub/Lucifer-Docs/blob/main/automations.md) and [rotation](https://github.com/Seoul-Hub/Lucifer-Docs/blob/main/rotation.md) pages. These describe script-facing behavior, not proof that every module has a visible button in Lucifer v2.86. The screenshots supplied in this chat show the Bots, Proxy, Switch, Database, and Settings tabs in a different Lucifer build. Do not infer packet shapes from this list.

Lucifer v2.88 was visible on 2026-11-09. The Bots/Main page showed the seven top-level tabs (Bots, List, Executor, Proxy, Switch, Database, Settings), bot sub-tabs (Main, World, Inventory, Console, Automation, Rotation, Logs), a bot list, status, movement, Preferences, and Intervals. Its selected bot reported `Google Logon Fail` / `Bad Connection`; no successful session was observed. Windows denied input to the process (`PostMessage` error 5), so the other pages were not inspected live. The earlier v2.86 executable was blocked by Windows. The feature table below still relies on the cited docs and Zephyr source for behavior beyond that one visible page.

## Feature inventory

| Area | Documented Lucifer behavior | Zephyr today | Next useful work |
| --- | --- | --- | --- |
| Bots and account control | Add, connect, disconnect, switch; per-bot settings | Bots, Overview, and Switch UI; `BotManager`; Lua bot actions | Compare the live account flow when a safe test account is available. |
| SOCKS5 proxies | Pool, distribution, cooldown, health, switch on ban/block/shadow | Proxy pool, mode, checks, failover, SOCKS5 connection; `ProxyPanel`, `ProxyPool`, `BotConnection` | Verify one end-to-end proxied login on a working account; use a capture before changing protocol behavior. |
| World and inventory | Warp, move, inspect tiles/players/drops, item actions | World, GrowScan, Database, Inventory, player panels; Lua actions | Keep typed actions as Zephyr's primary API. |
| Auto farm / place and break / collect | Place, break, retrieve and storage options | Native PnB, AutoFarm, AutoCollect, per-bot pacing; `PlaceBreakTask`, `Presets` | Live-check the place-break loop and storage behavior before expanding it. |
| Farm rotation | Farm and storage worlds, selected worlds, many optional behaviors | Native `FarmRotationTask` and a subset of `getWorldManager()` compatibility | Add one option only after its exact state transition is verified. |
| Auto spam | Lines, interval, optional random interval, emote and color options | Native `ChatSpamTask` with lines and optional +0–50% interval variation | Emote needs protocol evidence. The Zephyr interval range is its own documented choice, not a claim about Lucifer's range. |
| Auto fish | Bait, rod, target tile, storage and reward handling | Native `AutoFishTask` supports bait and target tile | Storage and equipment flow needs live evidence. |
| Auto plant / harvest | Multiworld loops and storage | Native `ReplantTask` and farm/rotation components; no equivalent multiworld module | Define world and storage state before adding UI. |
| Auto buy and vending | Automatic purchases and transfer | Native Auto Buy WL task only | Avoid assuming other vending dialogs match the WL dialog. |
| Auto tutorial | Automated tutorial and profile options | Native tutorial task and per-bot toggle | Compare optional profile settings separately. |
| Auto message | UID/list/single message modes and persistence | No equivalent native module identified | Requires message protocol and rate-limit capture. |
| Auto geiger, crime, cook, carnival, parkour | Dedicated game activity modules | No equivalent native modules identified | Each needs game-specific state and packet evidence. |
| Auto synth, NPC, event, skin, blarney | Dedicated game activity modules | No equivalent native modules identified | Add only with reproducible test world and capture. |
| Auto set position, clear, build, malady, zombie, fossil, combine | World-building and event modules | No equivalent native modules identified | Split into separate specifications; no placeholder toggles. |
| Lua scripting | Bot/world/inventory APIs, events, automation objects, HTTP, webhook, raw packet escape hatch | Zephyr Lua API and `LuciferCompat` subset; see `LUA-COMPAT.md` | Keep `zephyr.*` as the stable API; add aliases only when they can preserve behavior. |

## Implementation order

1. Get a safe, unbanned test account and verify direct versus proxied login. Record the endpoint and session outcome without saving credentials in the audit.
2. Verify PnB's place-break-place loop live. Unit tests cover its state machine, but do not prove how the server reports a cleared tile.
3. Define automatic switching triggers and cooldowns before adding them to the UI. Random chat interval is already available per bot.
4. Treat the remaining Lucifer modules as separate features. Public Lua docs describe controls, not enough protocol detail to implement them safely.

Burp Suite is not needed for this inventory. If a later task needs HTTP inspection, use only a redacted capture and keep account tokens, proxy passwords, and license data out of the report.
