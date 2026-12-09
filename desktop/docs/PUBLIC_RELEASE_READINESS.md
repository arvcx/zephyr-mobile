# Public release readiness — December 2, 2026

The owner will build with LLVM. No further build, signing or publishing is part
of this pass after that instruction. The final source changes must be compiled
and tested with that toolchain before distribution.

## Activities held out of this client

Auto Crime (`auto-crime`), Auto Surgery (`auto-surgery`) and Ghost Hunt
(`auto-ghost`) are temporarily disabled by
`AutomationManager::disabledReason`. The queue rejects them before startup;
tick also cancels a disabled activity already in the queue before driving it.
All three panels show the same policy message and expose no Start/Resume action.
Existing settings and module indices are preserved. There is no runtime setting
or Lua flag that enables these built-in activities. Their implementation and
pure/local fixtures remain in source for future verified work; this is not a
claim that the disabled features work in the real game.

The reported ban is not proof that a particular ghost packet caused it. No new
live login or account retry was spent during this audit.

## Changes to shared automation

Task startup runs outside the queue mutex and is rechecked after startup, so a
startup callback can cancel the task without deadlocking or being updated after
removal. Startup exceptions become failed tasks with cleanup. Cleanup exceptions
are contained. Terminal task events are delivered after removal and cleanup,
outside the queue mutex, allowing subscribers to inspect or enqueue work.

Geiger now waits for the complete requested inventory decrement before treating
a protected reward deposit as successful, with one pending request and a ten-
second response deadline. Missing required counter supplies time out after
thirty seconds in the supply world. Stop cancels unsent protected-drop replies,
owned warp retries and walking. See [the scoped automation audit](AUTOMATION_RELEASE_AUDIT.md)
for reviewed module families and remaining limits.

## Lua runtime and API

The live allocation count is separate from the memory limit and accounts frees
and successful reallocations. Initialization and cooperative setup handle small
memory limits through protected Lua calls. Repeated runs restore the caller's
Lua stack. Loader status determines syntax errors; interruption followed by a new
run restores the normal instruction hook. Runtime configuration changes share
the script execution lock. Further binding-validation changes and their exact
scope are documented in [scripting](scripting.md).

## Verification boundaries

Before the no-build instruction, the initial Debug x64 application build passed,
as did 10 focused `AutomationRelease` regressions, 15 `LuaRuntime` tests, and the
76-test UI suite. Those results apply to the code compiled at that point; later
Lua numeric-argument changes are not covered by those binaries.

Final LLVM compilation, the full regression matrix against the final source,
Release protection/signing and authorized live checks remain required before
public distribution. A bounded source audit and local tests do not establish
real-game completion rates or prevent account enforcement.

### Final source-only follow-up

After the owner requested no builds, numeric Lua arguments were checked before
narrowing to coordinates, counts, net IDs and item IDs. Invalid values are
rejected rather than wrapping to another valid action. Relative movement uses
wider arithmetic before validating the resulting tile. Lua-facing player data
now uses owned PlayerManager snapshots instead of borrowing map entries across
Lua allocation/callbacks; tile reads similarly copy under the world lock and
format the Lua table after unlocking. Unsupported appearance/identity setters
report failure rather than successful no-ops. See the Lua audit for exact APIs
and compatibility details.

New tests for numeric rejection, owned snapshots, tile-table lifetime and
unsupported setter responses are present as source. They have not been compiled
or executed in the final LLVM configuration. Run the final GameTests,
SmokeTests, UITests, CoreTests, ProtocolTests and LicenseTests built from the
same source/configuration as the deliverable; old Debug binaries do not validate
these final source changes.

### Protected-build input consistency

A failed protected build used `strcrypt/gen4` headers captured at 13:19 while
current tests referenced player snapshot APIs added at 13:23. The protection
script now checks source/test metadata before and after each project build and
refuses a mixed-generation run. Each project also saves its full MSBuild log
under `build-vs/logs/protected/<configuration>/<project>.build.log`; failures
print the first compiler/linker errors and the log path. A normal new run creates
a fresh encrypted generation. PowerShell parsing and stable source/test-stamp
checks passed; no compiler or protected build was run for this follow-up.

## Owner-authorized LLVM build and beta package — December 2

The owner subsequently requested a complete LLVM build and packaging, superseding
the earlier no-build instruction. Version metadata now defaults to1.0.6 and the
protected MSVC+xollvm pipeline built that version. The first full GameTests run
exposed an old material-collector fixture that expected disabled Ghost Hunt to
queue; the fixture now checks rejection and retains the enabled-task collector
checks. Only GameTests was rebuilt after that test-only correction, with project
references disabled against the unchanged protected engine and generation6
headers. The application was not rebuilt from plain objects after protection.

Final protected suites: GameTests493/0, UITests76/0, ProtocolTests39/0,
SmokeTests78/0, CoreTests50/0, LicenseTests26/0 — **762 passed, 0 failed**.
The leak report passed (12 feature strings); embedded ProductVersion/FileVersion
are1.0.6. No live account session was run.

Packaged executable: `C:/Users/Oka/Desktop/ZephyrBeta/Zephyr 0.6.exe`.
Archive: `C:/Users/Oka/Desktop/Zephyr V1.0.6.zip` (11,371,458 bytes), containing
the executable plus the folder's existing items.dat and scripts directory.
Copied and archived executable SHA256 both match the protected build:
`e68b4da9c3a583a00ee2913ddcb9b168b2ca23c1da42d66fd121e57b217da6e4`.
Authenticode status is **NotSigned**; signing credentials were not configured,
so this is a tested protected beta package, not a signed production release.
