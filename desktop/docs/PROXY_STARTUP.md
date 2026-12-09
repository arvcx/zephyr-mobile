# Automatic proxy startup checks — 2026-12-01

The default Check proxies / row Test now uses a fast SOCKS5 control handshake,
authentication and UDP ASSOCIATE. It does not fetch web pages, contact STUN,
request countries or open diagnostic game sessions. Test All runs up to 16
checks concurrently by default (the existing health_max_concurrent setting can
override this, bounded 1–32). Maintenance > Full game test (all) retains the
previous HTTP, UDP round-trip and game ServerHello diagnostic.

A quick pass proves that the proxy accepted the SOCKS5/UDP association, not that
HTTP or game datagrams reach their destination. Those columns remain unverified
until the full diagnostic. A quick check must not make GT green or cause Remove
GT-unreachable to delete an entry whose game path has not been tested.

## Before login

BotManager's Start and Reconnect supply a preflight to Bot::start. It runs after
local credential checks and cancellation initialization, before any web/game
login or login-attempt accounting. UI starts already use the existing worker
pool, so rendering does not block. Missing credentials do not cause probes.

The saved assignment is checked first. Failed or UDP-incapable entries are
excluded immediately and a new pool candidate is selected and checked. Attempts
are bounded to eight candidates per Start and cancellation is checked between
probes. Every successful candidate remains a SOCKS5 route; no direct connection
is used as a fallback. When all candidates fail, login is refused without
spending a game login attempt. Explicit per-bot proxies also receive the check;
if one fails, a configured pool may supply its replacement.

Checks are shared across concurrent starts for the same proxy credentials.
Successful results are reused for 30 seconds within this BotManager instance;
completed manual quick/full checks are shared with that same login gate for
five minutes (measured with a monotonic clock). A real ServerHello also verifies
UDP when the public STUN service is filtered. Reusing a result preserves the
full HTTP/GT panel results instead of replacing them with a quick diagnostic.
Failures are briefly shared too, and a newly completed manual check supersedes
an older in-flight startup probe. Changed credentials cause a fresh check. This
cache is never persisted, so an application restart requires another check even
if bots.json contains an assignment and the prior process reported success.
Failed quick-check entries become eligible for another startup check after
30 seconds, so recovery does not require manual testing. The actual connection
can still fail after a successful check; the fast association test does not
promise game connectivity.

A saved automatic assignment with a missing/empty pool now fails closed rather
than silently becoming direct. Restore the pool or explicitly change the bot's
route. Removing a proxy through the UI still clears its matching assignments as
an explicit routing change.

## Implementation

- Bot/ProxyStartupCheck.hpp/.cpp: short-lived, credential-aware shared checks;
  no detached threads and no persisted health authorization.
- Bot/ProxyHealth.hpp/.cpp: fast diagnostic and bounded parallel checks; full
  diagnostic remains available.
- Bot/ProxyPool.hpp/.cpp: quick-check status, immediate exclusion and bounded
  recovery eligibility; HTTP/GT unknown remains distinct from a failed full test.
- Bot/Bot.hpp/.cpp and BotManager.hpp/.cpp: cancellable gate before login,
  verified failover, and protection against missing-pool direct fallback.
- UI/Panels/ProxyPanel.hpp/.cpp: fast defaults, truthful status columns and the
  explicit full-game diagnostic.

Tests use injected deterministic outcomes and a loopback SOCKS5 fixture. They
exercise cache sharing, changed credentials, fresh-process behavior, exceptions,
saved assignment failover, all-dead pools, cancellation, login-attempt accounting,
quick/full status separation, recovery eligibility and a real local SOCKS5 UDP
association. Local latency is not evidence of internet proxy performance; no
customer proxy or game account was contacted for these tests.

## Startup work

The local startup log on December 1 showed 1.9–2.5 seconds between asset
discovery and the 16,304-item catalogue becoming ready. The Debug loader used
checked byte-at-a-time stream iterators for the 5,670,997-byte items.dat.
It now sizes the file, allocates once and reads the bytes in one block, with
explicit seek/read errors and a 256 MiB corruption guard. Parsing still uses
the same verified binary and text formats. The parsed vector is moved instead
of copied, and lookup tables reserve their final capacity. The startup timer
now measures the whole startup, rather than starting its clock immediately
before reporting a misleading zero milliseconds.

## Validation of the Debug revision

December 1 cache/startup follow-up: Debug x64 application and GameTests builds
exit 0; the complete GameTests suite passes **417 / 0**. New regression cases
cover manual-result reuse across bots without losing full green statuses,
credential changes, manual failures replacing cached success, manual results
winning an in-flight startup probe, and bulk file loading (binary/text/empty/
missing/truncated files). No live proxy or game login was used.

A standalone /Od, /MTd x64 harness linked against the Debug engine loaded the
same 5,670,997-byte, 16,304-item catalogue three times before and after:
before **4,212 / 3,044 / 1,810 ms**, after **494 / 488 / 512 ms**. These are local
catalogue-loading measurements, not complete UI launch or internet latency;
filesystem cache and background build load can affect the timings.

Earlier validation follows for context:

Debug x64 application and GameTests builds exited 0. Final targeted runs:
ProxyStartup 10 passed / 0 failed, BotManager 15 / 0, ProxyPool 18 / 0.
UITests 73 / 0, ProtocolTests 39 / 0, SmokeTests 69 / 0, CoreTests 50 / 0 and
LicenseTests 26 / 0 were rebuilt/relinked against the current Debug libraries.
The full GameTests run before the final test-only correction reported 412 / 1:
the remaining assertion expected a removed pool to clear the assignment and
allow direct routing. That expectation was updated to the new fail-closed
behavior; the complete BotManager group then passed. The full GameTests suite
was not repeated after this assertion-only edit.

The loopback SOCKS5 fixture measured 37 ms on its initial run. This measures a
local association, not an internet proxy or game login. Only Debug was built;
no customer proxy or game account was contacted. The executable is
build-vs/x64/Debug/Zephyr.exe. Standalone Bot::start with a custom proxy also
checks its association before login; automatic pool failover belongs to the
BotManager path.
