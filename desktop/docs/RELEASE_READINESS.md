# Release readiness: Automation and BLA

## Automation scope

Automation tasks share the bot's queue and cancellation lifecycle. Passing a
local test does not establish that every game flow works with the current server.
Known release limitations:

- Auto Surgery and Crime now reply to real server dialogs with per-bot tasks,
  inventory checks, timeout/cancellation and bounded retries. Offline controls
  were removed. Successful live completion and all-diagnosis coverage remain
  unqualified; Crime's victory message is not captured. See
  `docs/LIVE_SURGERY_CRIME.md` for the current scope and release blockers.
- Auto Cook is connected to the game but the current implementation has not
  been verified in a live Zephyr session. The retail trace covers Berry Crepes;
  two recipes requiring in-oven Salsa are unavailable. See `docs/AUTO_COOK.md`.
- Auto Malady implements five activities; six are deliberately unavailable
  until their cure flows are captured. Factory is not verified live.

Test results and feature claims must describe the exact current build and test
environment; do not label offline simulations as live automation.

## BLA candidate after xollvm

BLA 3.7.0 adds native PE decoys; it does not replace xollvm, encrypt existing
strings, or establish runtime equivalence. Its own verification is structural.
The tool preserves signed PE files rather than modifying them, so the input must
be unsigned. Build and test the xollvm executable first, then generate a separate
candidate before Authenticode or manifest signing. The script refuses to overwrite
an existing output and does not sign, promote, or publish it.

Install the exact version outside the source tree (Node 24 is supported):

```powershell
npm install --prefix C:\tools\zephyr-bla --ignore-scripts --no-audit --no-fund --save-exact bla-agents@3.7.0
powershell -NoProfile -ExecutionPolicy Bypass -File tools\bla-candidate.ps1 `
  -BlaCli C:\tools\zephyr-bla\node_modules\bla-agents\dist\cli.js `
  -Output C:\tools\zephyr-bla\Zephyr-candidate.exe
```

Alternatively, set `ZEPHYR_BLA_CLI` and `ZEPHYR_BLA_OUTPUT` before running
`tools\build-release-olllvm.bat`. After xollvm and the six suites pass, it
generates the candidate and stops before signing. Leave `ARVC_PFX_PASSWORD`
unset during this build so the xollvm input stays unsigned. An existing output
path is refused. The script's zero exit code means a candidate was created, not
that a production release was signed or its runtime was verified.

Verify the package provenance and lockfile before installing it in a release
environment. The candidate must be tested as the exact final executable, with an
isolated profile, on a suitable Windows test machine. Check startup, integrity,
license, relevant automation and shutdown. Only after that test can it be signed
and fed to `make-release.ps1`; signing must happen after all binary modifications.
Neither BLA's score nor its reported amplification is a measured guarantee for
Zephyr. No client-side obfuscation protects a secret shipped in the executable.

Source: https://github.com/qybaihe/bla (version 3.7.0).

## Local verification, 2026-12-01

- Debug: GameTests 369, UITests 73, ProtocolTests 39, SmokeTests 69,
  CoreTests 50, LicenseTests 26 passed, zero failures. LicenseTests was built
  under a different executable name because its normal output was locked.
- ReleaseXollvm: all six tests passed with the same counts after relinking.
  The leak report found 12 feature strings and no project PDB path.
- BLA 3.7.0 structurally verified a separate xollvm candidate at
  `dist/candidates/Zephyr-xollvm-bla-candidate.exe`. This candidate is unsigned
  and has not been launched or tested for runtime equivalence. The six suites
  exercise the xollvm-linked test binaries, not that BLA-modified executable.
- No live Growtopia session was run. The Automation review identifies known
  limitations above; it is not evidence that every feature is release-ready.

### Latest ordinary builds (live Surgery/Crime iteration)

Debug and Release x64 application builds exited 0. Current Debug suites:
GameTests 391, UITests 73, ProtocolTests 39, SmokeTests 69, CoreTests 50,
LicenseTests 26: 648 passed, 0 failed. See LIVE_SURGERY_CRIME.md for scope,
commands/evidence and limitations. Release signing failed with a post-build
warning and the output is unsigned. The earlier protected candidate has not
been regenerated for these latest changes. This is not full live release
qualification.
