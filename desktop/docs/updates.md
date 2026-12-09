# Updates

The updater answers one question: **is there a newer release, and where do I get
it?** It does not download and replace a running binary. Swapping files
underneath a live process is the installer's job, and silently overwriting a
build is exactly the kind of surprise this project avoids.

## Nothing happens by default

With `updates.manifest_url` empty — which is the shipped default — the checker is
`Disabled` and the application makes **no outbound update request at any point**.
No phone-home, no beacon, no version ping.

A check runs only when:

- the user presses **Check now** in the settings panel, or runs `update check`;
  or
- `updates.check_on_startup` is `true` **and** a manifest URL is configured.

The manifest URL is configurable so a self hosted mirror works exactly like a
public one. Nothing about the endpoint is hardcoded into the checker.

## Configuration

| Key | Default | Meaning |
| --- | --- | --- |
| `updates.manifest_url` | *(empty)* | Manifest location; empty disables the checker |
| `updates.check_on_startup` | `false` | Check once during startup |
| `updates.minimum_interval_hours` | `6` | Floor between two checks |

## Command

```sh
> update check     # queue a check
> update status    # state, installed version, manifest, last error
> update set https://example.invalid/manifest.json
```

`update check` **queues** a task and returns immediately. It is not a blocking
call, so the console and the UI stay responsive. `update status` reports the
result once the worker has finished.

## Manifest

One JSON object describing a release.

```json
{
  "version": "0.2.0",
  "notes": "https://example.invalid/notes/0.2.0",
  "published_at": 1750000000,
  "assets": [
    { "platform": "linux",   "url": "https://example.invalid/zephyr-0.2.0-linux.tar.gz",
      "sha256": "6f1c..." },
    { "platform": "windows", "url": "https://example.invalid/zephyr-0.2.0-win64.zip",
      "sha256": "a92b..." }
  ]
}
```

| Field | Required | Meaning |
| --- | --- | --- |
| `version` | yes | Dotted version, an optional leading `v` is accepted |
| `notes` | no | Release notes location or text |
| `published_at` | no | Unix seconds |
| `assets` | no | Downloadable builds |
| `assets[].platform` | yes | `linux`, `windows`, `macos`, ... |
| `assets[].url` | yes | Download location |
| `assets[].sha256` | no | Lowercase hex digest |

A manifest with no `version` is rejected as `UPDATE_MANIFEST_MALFORMED`; there
is nothing to compare against. An asset missing `platform` or `url` is dropped
rather than half applied. Extra fields are ignored, so the format can grow.

`currentPlatform()` reports the running platform and `assetFor(platform)` picks
the matching asset. A release with no asset for the running platform is still
reported as available — it just offers nothing to download, and the panel says
so instead of pretending otherwise.

## Version comparison

`compareVersions(a, b)` splits on `.` and compares part by part as numbers.

- A leading `v` is ignored, so `v1.2.0` equals `1.2.0`.
- Missing parts are zero, so `1.2` equals `1.2.0` and `1.2` is older than `1.2.1`.
- Non-digit characters end a part, so `1.3.x` equals `1.3.0`. A malformed part
  cannot make a version look newer than it is.
- Comparison is numeric, not lexical: `0.10.0` is newer than `0.9.9`.

A release is offered when it compares **greater** than the running version. Equal
or older means `UpToDate`.

## State machine

```text
  Idle ──checkNow()──> Checking ──┬──> UpToDate
    │                             ├──> Available
    └── setManifestUrl("") ─> Disabled
                                  └──> Failed
```

| State | Meaning |
| --- | --- |
| `Idle` | Configured, nothing checked yet |
| `Checking` | A worker is fetching the manifest |
| `UpToDate` | The manifest is not newer than the running build |
| `Available` | A newer release exists; `release()` holds the details |
| `Failed` | The request or the parse failed; `lastError()` explains why |
| `Disabled` | No manifest URL, so no request is ever made |

`checkNow()` returns `UPDATE_CHECK_IN_PROGRESS` if a check is already running
rather than queueing a second one, and a second call inside
`minimum_interval_hours` reports the cached answer without touching the network.

## Threading

The check runs on a `TaskManager` worker. The worker fills a mutex protected
snapshot; the UI and the console read copies through `state()`, `release()` and
`lastError()`. **No worker thread touches ImGui or Lua.** When a newer release is
found the worker publishes a deferred `update.available` event, which is
delivered on the main thread during the next drain.

A failed check is logged at warn level and sets `Failed`. It is never fatal — the
application keeps running on whatever version it already has.

## Publishing a release

The release workflow in `.github/workflows/release.yml` builds the artefacts and
publishes a `manifest.json` alongside them, so a tag produces a manifest whose
`version` matches the tag. Tag with `v0.2.0` to publish `0.2.0`.

Verify the digest before distributing a binary, and keep the signing key out of
this repository. See [../CONTRIBUTING.md](../CONTRIBUTING.md).

## Error codes

| Code | Meaning |
| --- | --- |
| `UPDATE_DISABLED` | No manifest URL is configured |
| `UPDATE_CHECK_IN_PROGRESS` | A check is already running |
| `UPDATE_CHECK_FAILED` | The request failed or returned an error status |
| `UPDATE_MANIFEST_MALFORMED` | The manifest is not valid JSON, or has no version |

All four carry `Recovery::Fallback`: the correct response to a failed update
check is to carry on.
