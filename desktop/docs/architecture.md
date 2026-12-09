# Architecture

Zephyr is one process with four runtime concerns: a protocol stack, a network
stack, a set of long lived sessions, and a user interface. The layering below is
strict — nothing below a layer may include a header from the layer above it.

```
  UI/          Dear ImGui panels, one per subsystem
  Scripting/   Lua host, scheduler, bindings
  Commands/    console command registry
  Bot/         sessions, players, inventory, dispatch
  Proxy/       HTTP, HTTPS CONNECT, TCP listeners
  Game/        items, tiles, objects, players, inventory model
  Protocol/    GEncoding variant codec, framing, packet types
  Network/     reactor, sockets, TLS, HTTP client, SOCKS5
  Core/        config, storage, events, tasks, logging, license, updater
```

`Core/AppContext.hpp` owns every long lived service. Handlers receive a
reference to it rather than reaching for a global, which is what makes a second
instance in a test possible.

## Ownership

`Application` owns `AppContext` and the main loop. `AppContext` owns the core
services in declaration order — `Storage`, `Config`, `EventBus`, `Runtime`,
`TaskManager`, `SecureStorage`, the item database, feature flags, the license
manager, the HTTP client, and the update checker — then the managers as
`unique_ptr`, created during `startup()` so construction order is explicit
rather than incidental.

The update checker borrows the task manager, HTTP client and event bus instead of
owning them, so it is declared after the members it points at.

## Threading

| Thread | Owns | Rule |
| --- | --- | --- |
| main | ImGui rendering, the reactor, deferred event drain | never blocks on I/O |
| reactor | socket readiness, connect and handshake | only posts completions |
| task workers | HTTP fetches, disk writes, index rebuilds | never touch Lua or ImGui |
| bot tick | one timer per bot: heartbeat, keep-alive, tick | posts events, does not render |

`TaskManager` accepts work only after `start()` and drains it on `shutdown()`.
Tasks are dispatched by priority, and a task may submit further tasks.

The rule that keeps this sound: **nothing on a worker thread touches Lua or
ImGui.** A worker publishes an event, and the UI reads a snapshot on the next
frame. Script listeners are registered deferred so a network thread never
enters the Lua interpreter. `UpdateChecker` follows the same shape — the worker
fills a mutex protected snapshot, and `state()` hands out a copy.

## Events

`EventBus` delivers two ways:

- `publish` runs handlers on the calling thread. Engine listeners only.
- `publishDeferred` queues for the next `drain()` on the main thread. Anything
  reaching the UI or a script goes this way.

Event ids are grouped by subsystem: connection 1–5, bot 10–14, world 20–26,
proxy 30–35, script 40–42, task 50, console 60–62.

## Error handling

`Error` carries a code, a message, a recovery hint and a context map. `Result<T>`
wraps a value or an `Error`; `Status` is the empty result. Both are `[[nodiscard]]`.

The rule is that startup and shutdown paths report through `Status` rather than
throwing, because an exception there leaves the process with a half constructed
state that no destructor can repair. Every error code has a name in
`Error.cpp` and a recovery hint, which is what the UI renders.

## Configuration

`Config` is a JSON document with a schema version. Unknown sections and unknown
keys are preserved on load and rewritten on save, so a configuration written by a
newer build survives a downgrade. Defaults are applied per key, and a listener
is notified on every change so subsystems re-apply without a restart.

## Storage

`Storage` owns the state tree and refuses to resolve a path that escapes the
root, so a bot name or script name coming from configuration cannot walk out of
the state directory. Credentials go through `SecureStorage`, which never logs a
value and writes files with owner-only permissions.

## Crash handling

`CrashHandler` is a safety net, not a control path. Everything that can fail
returns a `Status`; the handler exists for the cases that should not happen.

Two layers:

- `std::set_terminate` catches an escaping C++ exception. This is ordinary C++
  code, so it logs through the normal logger and flushes before aborting.
- A POSIX signal handler for `SIGSEGV`, `SIGBUS`, `SIGFPE`, `SIGILL` and
  `SIGABRT`.

Inside a signal handler only async-signal-safe calls are legal, so the handler
writes its report with `write(2)` and pre-formatted text: the stack trace is
rendered with `snprintf` into a buffer, and `backtrace()` is called once during
`install()` to warm the unwinder so the faulting call does not have to. An atomic
flag guards against a fault inside the handler.

The report lands in the log directory as
`zephyr-crash-<pid>.txt` with mode `0600`, and the process then re-raises with
the default disposition — so the exit status still reflects the real signal and a
core dump is still produced. It never tries to continue, unwind, or repair state:
after `SIGSEGV` nothing can be relied on, and pretending otherwise is how a small
bug becomes a corrupted install.

`SIGPIPE` is ignored, so a write to a closed socket returns an error instead of
killing the process mid-write.

On Windows the POSIX layer does not exist. The `std::set_terminate` hook applies,
and unhandled structured exceptions are left to the OS error reporting, which is
the platform's own crash handler. Anything that must run at crash time on Windows
needs a minidump writer, which is not implemented.

The test re-executes the test binary and faults on purpose, so it asserts the
report file, its contents, and that the process still dies from `SIGSEGV`.
Spawning is used rather than `fork()` because the suite runs tests that own worker
threads, and unwinding inside a signal handler after a fork can deadlock on a lock
held at fork time.
