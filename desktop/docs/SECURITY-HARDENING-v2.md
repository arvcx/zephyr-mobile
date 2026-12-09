# Zephyr — Security Hardening v2.0

Dated 2026-11-06. Companion to the PRD Beta Security work (§5.1 tamper
signals, SECURITY_AUDIT R12) and `AGENTS.md`'s licensing sections. This file
records the v2.0 audit, the threat model, what was implemented, and what
remains. It deliberately does NOT claim reverse engineering is impossible.

---

## 1. Audit findings (Phase 0)

Verified against the tree, not from memory.

### Already in place before this pass

| Area | Finding |
| --- | --- |
| Licensing | RSASSA-PKCS1-SHA256 envelopes; only public keys in `src/Core/LicenseKeys.hpp` (V1 retired, V2 production). Private key held by the license server, outside any git tree. Heartbeat re-checks entitlement live; refusal locks the app; unreachable server keeps a bounded 7-day grace. `max_bots` is a hard cap with a license-payload contract. |
| Client identity | Machine id is a salted hash of platform signals; only the hash leaves the process; the salt (`kMachineIdSalt`) is a wire constant, not a secret. |
| Tamper signals | `src/Core/SecurityIntegrity.cpp`: debugger presence, on-disk module hash, security-section CRC — evaluated at startup and re-checked on a coarse frame cadence. Consulted by the license gate AND bot creation, so flipping the UI gate alone is not an unlock. |
| Storage | Bot tokens/passwords/proxy passwords live in SecureStorage (DPAPI `CryptProtectData`), never in bots.json or config. |
| Logs | Tokens are never logged verbatim; the wire log names the token *shape* ("a bare token" / "token|rid|mac|wk"), never the value. Release embeds no build paths (`OPENSSL_NO_FILENAMES`, no PDB, no CodeView record). |
| Update | Checks are opt-in, worker-threaded, rate-limited; the updater reports, never replaces the running binary. |
| Release binary | `/GL+/LTCG`, `/O2 /Ob2 /Oi /Oy /Gy /Gw /GF /Zc:inline`, `/OPT:REF /OPT:ICF`, `/Brepro`, no PDB, `NDEBUG` compiles out every dev bypass (`ZEPHYR_DEV_BYPASS_GATE`, key override). |
| Authenticode | `tools/sign-zephyr.ps1`: pfx outside the repo, password from the environment, timestamped, SHA-256. |

### Gaps this pass closes

| # | Severity | Finding |
| --- | --- | --- |
| G1 | **High** | Update manifests were unauthenticated. The per-asset `sha256` sat in a plain JSON body, so a compromised manifest host could point users at a trojaned package whose hash matched. |
| G2 | **High** | Release lacked `/sdl` and `/guard:cf`; `/HIGHENTROPYVA` was implicit. |
| G3 | **Medium** | "Signing failed" was build noise; there was no single production gate that refuses to call unsigned output a release, and verify-after-sign was opt-in. |
| G4 | **Medium** | No release artifact inventory (hashes) and no signed-manifest signer tooling. |
| G5 | **Low** | No automated tests for the manifest signature path. |

## 2. Threat model

| Threat | Vector | Status |
| --- | --- | --- |
| Unauthorized license use | Patched client skipping the gate | **Reduced, not eliminated.** Signature prevents license *forgery*; SecurityIntegrity raises patch cost; the server-side heartbeat is the real boundary. A patched client that never phones home is outside client-side control — see §7. |
| License replay / sharing | Machine id + per-IP login lanes + heartbeat from the server | Machine binding is a hash (opaque, stable); the server sees sessions/addresses. |
| Client binary modification | Disk patch of the exe | SecurityIntegrity startup hash + CRC + periodic re-read. Determined attackers win; casual patches are noticed. |
| **Compromised update** | Hostile manifest host → trojaned package | **Closed (G1):** signed envelope, verified with the compiled release key before anything in the manifest is read; refusal is whole. |
| Credential extraction | Reading bots.json / logs | Already closed (DPAPI, no plaintext, no token logging). Config never holds credentials. |
| Backend compromise of entitlements | Forged API responses | Activation + heartbeat responses are signed envelopes; a forged reply without the server's key fails verification. |
| Accidental disclosure | PDBs, build paths, RTTI | No PDB/CodeView in Release; `OPENSSL_NO_FILENAMES`; `/Brepro` removes timestamps. RTTI names survive by design (`/GR-` rejected with evidence — see §5). |
| Unauthorized backend access | Script/HTTP abuse | Lua `http` is fire-and-forget background; file IO confined to scripts/; nothing in the client holds a backend API secret. |

## 3. Implemented in this pass

### Phase 1 — MSVC (G2)

`Directory.Build.props`, Release only (Debug stays developer-friendly):

- `/sdl` — SDL warning set as errors + stronger stack checks.
- `/guard:cf` (compile) + `/GUARD:CF` (link) — Control Flow Guard.
- `/HIGHENTROPYVA` explicit — 64-bit ASLR entropy can no longer depend on a linker default.
- `/DYNAMICBASE` + `/NXCOMPAT` were already set (`RandomizedBaseAddress`/`DataExecutionPrevention`).
- `/GS` is the MSVC default and remains on.
- `/MD` was deliberately NOT adopted: the vcpkg triplet is `x64-windows-static` and the product is sold as running without the VC++ Redistributable. `/MT` stands.
- Vendored exception: `third_party/enet/*.c` compiles with `SDLCheck=false` (per-file metadata in `vs/ZephyrEngine.vcxproj`) — its long-standing C4703s are warnings, not defects this pass is entitled to fix in vendored code.
- Verified with `dumpbin /headers`: `High Entropy Virtual Addresses`, `Dynamic base`, `NX compatible`, `Control Flow Guard` all present; Release build clean; exe 15,346,688 bytes.

### Phase 2 — server-authoritative licensing (already the design; documented)

The backend owns ownership, expiry, entitlements, bot caps, restrictions, and
revocation. The client's local envelope is only a cache between heartbeats;
`noteLicenseRefused` stops the app on a refused beat; the 7-day grace is the
one intentional offline window. No client-side boolean is an authorization
boundary by itself. Changes this pass: none required — heartbeats already
re-issue signed envelopes (renewal), machine binding resists replay, and
failure classes (refused vs unreachable) are handled differently. Backend-side
enforcement lives in the license server repo.

### Phase 3 — secrets (audit result: already clean)

No private keys, no backend API secrets, no tokens in the executable or
config. DPAPI for everything sensitive at rest. Nothing changed; the audit
evidence is §1.

### Phase 4 — signed update manifests (G1, G4)

- **Format**: `{"payload": "<base64 release JSON>", "signature": "<base64 RSASSA-PKCS1-SHA256 over the decoded payload bytes>"}` — the signed bytes are the payload exactly as served; the verifier never re-serializes JSON.
- **Verify-before-parse**: `UpdateChecker` decodes and verifies the signature with the compiled release key *before* reading anything inside; a bad signature refuses the manifest whole (`UPDATE_MANIFEST_SIGNATURE_INVALID`, code 854) and the check fails.
- **Legacy unsigned manifests** still parse for availability but are flagged (`signatureVerified = false`) and logged at WARN — the sha256 in an unsigned manifest is a courtesy, not a trust anchor.
- **Key**: `keys::kManifestPublicKey` in `LicenseKeys.hpp` — today the license server's keypair (one key ceremony covers both artifacts), a separate constant so it can be rotated independently. `ZEPHYR_MANIFEST_PUBLIC_KEY` overrides at runtime, compiled out of Release (same policy as the license key override).
- **Signer**: `tools/sign-release-manifest.mjs` (Node, zero dependencies). The private key is read from `--key` or `ARVC_RELEASE_KEY` and never enters the repo.
- **Verification is not self-hash-based**: the manifest is external data signed by the server, which survives the "patch the checker" attack class better than any in-binary hash ever can.

### Phase 5 — proprietary code (evaluation)

- `/GL+/LTCG+/OPT:REF/ICF` already erase function seams; measured `/Ob3` cost +5.6% with no reduction in audited RTTI, so it stays off.
- `/GR-` rejected with a controlled probe: MSVC still emits the lambda/std::function/shared_ptr descriptors, and the event dispatcher needs `dynamic_cast` — a behaviour change for no material gain.
- No packer, no virtualization, no custom loaders — they break Authenticode, AV, and crash diagnosability while only delaying a determined analyst.
- Business logic stays client-side by product nature (the bots ARE the client); the enforcement boundary that matters (entitlement) is server-held via heartbeat.

### Phase 6 — release signing (G3)

- `tools/sign-zephyr.ps1` now **always verifies after signing**; a signature that fails verification throws. An untrusted chain (self-signed cert on a machine without the trust install) stays a warning — the signature itself is intact.
- `tools/make-release.ps1` is the production gate: sign + verify Authenticode, sign the release manifest, hash every artifact into `RELEASE-INVENTORY.txt`. Signing failure = not a production release, said in one place. Credentials: `ARVC_PFX_PASSWORD` + `ARVC_RELEASE_KEY` from the environment, never committed.
- `DebugInformationFormat=None` + no PDB in Release remains (build paths and symbol names never ship).

## 4. Test coverage (Phase 7)

`CoreTests` (runner per §1):

- `Update.signedManifestVerifiesAndTamperedOneIsRefused` — valid signature parses + flags; one flipped payload byte → refused with `UPDATE_MANIFEST_SIGNATURE_INVALID`; a manifest signed with a foreign key → refused; unsigned manifest parses flagged unverified; garbage base64 → refused, no crash.
- `Update.checkerTrustsOnlyVerifiedManifests` — end-to-end: loopback HTTP server serves the signed envelope, the real checker fetches it, `signatureTrusted()` is true.
- Existing suites untouched and green (Update version/manifest/disabled cases, License, Game, UI, Protocol).

## 5. Remaining reverse-engineering risks (honest list)

1. **The client-side gate is patchable.** Signature verification prevents license forgery, not checker patching. SecurityIntegrity raises the cost; the heartbeat is the boundary that matters. A cracked copy that never contacts the server is a business problem (revocation does not reach it), not a cryptography one.
2. **RTTI/strings survive** (class names, UI copy, feature labels). Reducing them means refactoring the event dispatcher for marginal gain — documented, not done.
3. **A determined analyst with time** can reconstruct any non-virtualized client. The defensible assets are server-held (entitlement, revocation, update signing); everything else is cost-raising only.
4. The release manifest key is today the license key. Rotation is one constant away (`kManifestPublicKey`), but until a dedicated release key is minted, the license server private key signs manifests too — acceptable for a single-operator product, worth separating if the team grows.

## 6. Performance (Phase 8)

- `/guard:cf` typical overhead is low single-digit percent on indirect-call-heavy code; the Release build produced a slightly smaller exe (15,346,688 vs 15,364,096) because /sdl/icf interactions differ per build.
- The manifest signature check runs once per update check (user-initiated or 6-hourly), on the worker thread — never in the frame loop, never on the UI thread.
- SecurityIntegrity rechecks stay on their coarse cadence; nothing in this pass added per-frame work.
- Release binary execution was not timed here (it requires elevation + a license); Debug smoke (exit 0) covers startup/shutdown sanity. The overhead claim for CFG is the vendor's, not a measurement.

## 7. Production release checklist

1. Build Release x64 (`Zephyr.sln`) — must be clean.
2. `ARVC_PFX_PASSWORD` set + `tools/Arvc.pfx` present.
3. `ARVC_RELEASE_KEY` set to the release private key PEM.
4. `powershell -ExecutionPolicy Bypass -File tools\make-release.ps1`
   - Authenticode sign + verify (verify failure = abort),
   - signed `release-manifest.json` (payload + signature),
   - `RELEASE-INVENTORY.txt` with sha256 per artifact.
5. Serve `release-manifest.json` at the `updates.manifest_url` endpoint.
6. Confirm in a windowed run: the footer update check reports a verified manifest (INFO log line), and tampering with the served manifest makes the check fail with code 854.
7. Never ship: PDBs, the pfx, the release key, inventory from an unsigned run.
