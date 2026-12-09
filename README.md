# Zephyr

Zephyr is a Windows desktop client for Growtopia. It logs a bot in through the
real web + ENet handshake, renders the world it is standing in, and runs
automation on top of it — with a native Dear ImGui interface.

## Features

- **Many bots, one window.** Create, start, stop and switch bots, with a per-bot
  log, packet view and live status.
- **Real login paths.** GrowID + password, a Google provider token from the
  built-in WebView2 pane, or a pasted ltoken / phone `save.dat` token.
- **Proxying that actually covers the session.** Each bot's web handshake and
  its ENet UDP traffic go through the same SOCKS5 proxy. A proxy that cannot
  carry the game fails closed instead of leaking the real IP.
- **World view.** Real sprite atlases, players, dropped items, click-to-walk
  (including digging down through soft blocks) and wheel zoom on the main map.
- **Lua scripting.** Scripts get their own state, coroutine and API for bots,
  worlds, players, inventory and packets.
- **Automation.** Farming, planting, auto-collect, fishing, chat rotation and
  world rotation, paced per bot so a fleet does not act in lockstep.
- **AutoGeiger.** In the bot's Automation → Geiger tab, set a clear hunt world
  and start the task. A pickup world is optional when the bot already holds a
  counter. To deposit rewards, set a loot world and the item IDs the bot may
  drop there. Otherwise it keeps rewards in its inventory. The task waits for
  the counter to recharge before starting its next hunt.
- **Runs without a GPU.** The UI is D3D11 and falls back to WARP, so a Windows
  VPS with no display adapter still draws.

## Requirements

- Windows 10/11, x64.
- Visual Studio 2026 with the **v145** C++ toolset and the Windows SDK.
- vcpkg in manifest mode (MSBuild integration). The dependencies are declared in
  `vcpkg.json` (`lua`, `openssl`, `zlib`) and restored automatically.

## Build

Open `Zephyr.sln`, or from a terminal:

```powershell
msbuild Zephyr.sln /p:Configuration=Release /p:Platform=x64 /m:4
```

The executable lands in `build-vs\x64\Release\Zephyr.exe` (or `Debug`). Close a
running `Zephyr.exe` before rebuilding — the linker cannot overwrite it.

## Run

- **Release** requires administrator rights and a valid license key.
- **Debug** builds skip the elevation check, and `ZEPHYR_DEV_BYPASS_GATE=1`
  skips the license gate while developing (Debug only).
- Runtime data lives in `%LOCALAPPDATA%\Zephyr`. Set `ZEPHYR_HOME` to use a
  different folder.

## Tests

Each suite is its own project in `vs\` and produces an `.exe` under
`build-vs\x64\Debug\`:

```powershell
msbuild vs\GameTests.vcxproj /p:Configuration=Debug /p:Platform=x64 /m:4
.\build-vs\x64\Debug\GameTests.exe
```

Projects that build a runner: `GameTests`, `ProtocolTests`, `UITests`,
`SmokeTests`, `WorldViewTest`, `CrashRepro`. The other suites in `tests\`
(`NetworkTests`, `CoreTests`, `LicenseTests`, `ScriptingTests`) have no project
yet; `AGENTS.md` describes how to run one through a throwaway clone of a runner
project. A test binary takes an optional substring of `Suite.name` as its
argument.

## Layout

| Path | What is in it |
| --- | --- |
| `src/` | Engine and UI. Layers: `Core` → `Protocol` → `Network` → `Game` → `Bot` → `Scripting` → `UI`. |
| `tests/` | Test suites. |
| `vs/` | Hand-written Visual Studio projects. |
| `docs/` | Protocol, design and scripting notes. |
| `third_party/` | Vendored ENet (Growtopia fork), ImGui, GLFW, WebView2. |

## Documentation

- `AGENTS.md` — the engineering notebook: what is verified, what is not, and
  the traps that cost the most time. Start here before changing a subsystem.
- `docs/` — packet format and protocol references.
- `scripting.md` — the Lua API guide.

## License

Commercial software. See `LICENSE`; third-party components keep their own
licenses under `third_party/`.
