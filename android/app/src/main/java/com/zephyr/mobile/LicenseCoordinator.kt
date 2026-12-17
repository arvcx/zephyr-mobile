package com.zephyr.mobile

import android.content.Context
import android.os.Looper
import android.os.SystemClock
import java.net.URI

/** Result never includes the code, envelope, or server URL. `detail` is the
 * server's own refusal message (desktop shows it too), never a secret. */
internal sealed class LicenseResult {
    data class Available(val offlineGrace: Boolean, val nextHeartbeatSeconds: Int) : LicenseResult()
    data object NeedsActivation : LicenseResult()
    data class Failed(val reason: Reason, val code: Int = 0, val detail: String = "") : LicenseResult()
    enum class Reason { INVALID_INPUT, UNAVAILABLE, SERVER, STORAGE }
}

internal interface LicenseBackend {
    fun initialize(): Boolean
    fun activate(code: String, url: String, pollApproval: Boolean): String?
    fun verify(envelope: String): Int
    fun heartbeat(code: String, url: String): String?
    fun active(): Boolean
    fun error(): Int
    /** Server refusal text for the last failure; empty when there is none. */
    fun errorDetail(): String = ""
    fun nextHeartbeatSeconds(): Int
    fun forget()
}

internal interface LicenseVault {
    fun load(): VaultData
    fun save(data: VaultData)
}

/**
 * Call every method on the same serial executor used for all VaultStore writes.
 * This prevents a license update from overwriting a concurrent fleet edit.
 * UI callers must dispatch to that executor; network work is refused on the main thread.
 */
internal class LicenseCoordinator internal constructor(
    private val backend: LicenseBackend,
    private val vault: LicenseVault,
    private val checkWorker: () -> Unit = {
        check(Looper.myLooper() != Looper.getMainLooper()) { "License network operations require a worker thread" }
    },
    // Injected so the JVM self-test can run without android.os.SystemClock.
    private val nowMs: () -> Long = { SystemClock.elapsedRealtime() }
) {
    private var confirmed = false
    // Monotonic timestamp (elapsedRealtime) of the first consecutive
    // unreachable heartbeat this process; 0 while the server is reachable.
    // Mirrors desktop LicenseService: the grace clock starts at the first
    // unreachable reply, and 7 days offline locks without erasing the
    // stored envelope.
    private var offlineSinceMs = 0L

    private class AndroidBackend(context: Context) : LicenseBackend {
        private val applicationContext = context.applicationContext
        override fun initialize() = NativeLogin.initialize(applicationContext)
        override fun activate(code: String, url: String, pollApproval: Boolean) =
            NativeLogin.nativeActivateCode(code, url, pollApproval)
        override fun verify(envelope: String) = NativeLogin.nativeVerifyEnvelope(envelope)
        override fun heartbeat(code: String, url: String) = NativeLogin.nativeHeartbeat(code, url)
        override fun active() = NativeLogin.nativeLicenseActive()
        override fun error() = NativeLogin.nativeLicenseError()
        override fun errorDetail() = NativeLogin.nativeLicenseErrorDetail().orEmpty()
        override fun nextHeartbeatSeconds() = NativeLogin.nativeNextHeartbeatSeconds()
        override fun forget() = NativeLogin.nativeForgetLicense()
    }

    constructor(context: Context, store: VaultStore) : this(
        AndroidBackend(context),
        object : LicenseVault {
            override fun load() = store.load()
            override fun save(data: VaultData) = store.save(data)
        }
    )

    /** Exchanges a code, verifies the signed response natively, then persists it atomically. */
    @Synchronized fun activate(code: String, serverUrl: String, pollApproval: Boolean = false): LicenseResult {
        checkWorker()
        if (code.isBlank() || code.length > 256 || !validServerUrl(serverUrl))
            return LicenseResult.Failed(LicenseResult.Reason.INVALID_INPUT)
        val data = try { vault.load() } catch (_: Exception) { return failStorage() }
        if (!initialize()) { safelyForget(); return LicenseResult.Failed(LicenseResult.Reason.UNAVAILABLE) }
        return try {
            val envelope = backend.activate(code, serverUrl, pollApproval)
            if (envelope.isNullOrBlank()) {
                val error = backend.error()
                val detail = safeDetail()
                safelyForget()
                LicenseResult.Failed(LicenseResult.Reason.SERVER, error, detail)
            } else persist(data, LicenseRecord(code, serverUrl, envelope))
        } catch (_: Exception) {
            safelyForget(); LicenseResult.Failed(LicenseResult.Reason.UNAVAILABLE)
        } catch (_: LinkageError) {
            safelyForget(); LicenseResult.Failed(LicenseResult.Reason.UNAVAILABLE)
        }
    }

    /**
     * Restoring mirrors the desktop gate: the stored envelope is verified
     * locally and authorizes immediately. A reachable server refreshes it; an
     * unreachable one leaves the app in offline grace (the heartbeat loop
     * keeps asking, and locks after 7 days offline); only an explicit refusal
     * or an unverifiable envelope fails.
     */
    @Synchronized fun restore(): LicenseResult {
        checkWorker()
        confirmed = false
        offlineSinceMs = 0L
        val data = try { vault.load() } catch (_: Exception) { return failStorage() }
        val record = data.license ?: run { safelyForget(); return LicenseResult.NeedsActivation }
        if (!validServerUrl(record.serverUrl)) { safelyForget(); return LicenseResult.Failed(LicenseResult.Reason.INVALID_INPUT) }
        if (!initialize()) { safelyForget(); return LicenseResult.Failed(LicenseResult.Reason.UNAVAILABLE) }
        return try {
            val error = backend.verify(record.envelope)
            if (error != 0) {
                val detail = safeDetail()
                backend.forget()
                LicenseResult.Failed(LicenseResult.Reason.SERVER, error, detail)
            } else {
                val envelope = backend.heartbeat(record.code, record.serverUrl)
                if (!envelope.isNullOrBlank() && backend.active()) {
                    persist(data, record.copy(envelope = envelope))
                } else {
                    val code = backend.error()
                    if (code == SERVER_UNREACHABLE && backend.active()) {
                        // Offline grace, desktop parity: the verified envelope
                        // keeps working; heartbeat() owns the 7-day cutoff.
                        offlineSinceMs = nowMs()
                        confirmed = true
                        LicenseResult.Available(true, backend.nextHeartbeatSeconds().coerceIn(1, 86400))
                    } else {
                        val detail = safeDetail()
                        backend.forget()
                        LicenseResult.Failed(LicenseResult.Reason.SERVER, code, detail)
                    }
                }
            }
        } catch (_: Exception) {
            safelyForget(); LicenseResult.Failed(LicenseResult.Reason.UNAVAILABLE)
        } catch (_: LinkageError) {
            safelyForget(); LicenseResult.Failed(LicenseResult.Reason.UNAVAILABLE)
        }
    }

    /** Refresh on the native server cadence. Only a previously confirmed session may use grace. */
    @Synchronized fun heartbeat(): LicenseResult {
        checkWorker()
        if (!confirmed) return LicenseResult.NeedsActivation
        val data = try { vault.load() } catch (_: Exception) { return failStorage() }
        val record = data.license ?: return failStorage()
        if (!validServerUrl(record.serverUrl)) return failStorage()
        return try {
            val envelope = backend.heartbeat(record.code, record.serverUrl)
            if (!envelope.isNullOrBlank() && backend.active()) {
                persist(data, record.copy(envelope = envelope))
            } else {
                val error = backend.error()
                // The native layer deactivates an explicit refusal, even if it uses this error code.
                if (error == SERVER_UNREACHABLE && backend.active()) {
                    val now = nowMs()
                    if (offlineSinceMs == 0L) offlineSinceMs = now
                    if (now - offlineSinceMs >= OFFLINE_LOCK_MS) {
                        // Desktop grace lock: fail without erasing the stored
                        // envelope; a relaunch re-verifies it offline.
                        confirmed = false
                        LicenseResult.Failed(LicenseResult.Reason.SERVER, error, safeDetail())
                    } else {
                        LicenseResult.Available(true, backend.nextHeartbeatSeconds().coerceIn(1, 86400))
                    }
                } else {
                    confirmed = false
                    val detail = safeDetail()
                    backend.forget()
                    LicenseResult.Failed(LicenseResult.Reason.SERVER, error, detail)
                }
            }
        } catch (_: Exception) {
            safelyForget(); LicenseResult.Failed(LicenseResult.Reason.UNAVAILABLE)
        } catch (_: LinkageError) {
            safelyForget(); LicenseResult.Failed(LicenseResult.Reason.UNAVAILABLE)
        }
    }

    @Synchronized fun isAuthorized(): Boolean {
        checkWorker()
        return confirmed && try { backend.active() } catch (_: Exception) { false } catch (_: LinkageError) { false }
    }

    @Synchronized fun forget(): LicenseResult {
        checkWorker()
        safelyForget()
        return try {
            val data = vault.load()
            vault.save(data.copy(license = null))
            LicenseResult.NeedsActivation
        } catch (_: Exception) { LicenseResult.Failed(LicenseResult.Reason.STORAGE) }
    }

    private fun initialize(): Boolean = try { backend.initialize() } catch (_: Exception) { false } catch (_: LinkageError) { false }
    /** The server's refusal text for the last native failure, or empty. */
    private fun safeDetail(): String = try { backend.errorDetail() } catch (_: Exception) { "" } catch (_: LinkageError) { "" }
    private fun persist(data: VaultData, record: LicenseRecord): LicenseResult {
        val interval = try {
            if (!backend.active()) { safelyForget(); return LicenseResult.Failed(LicenseResult.Reason.SERVER) }
            backend.nextHeartbeatSeconds().coerceIn(1, 86400)
        } catch (_: Exception) {
            safelyForget(); return LicenseResult.Failed(LicenseResult.Reason.UNAVAILABLE)
        } catch (_: LinkageError) {
            safelyForget(); return LicenseResult.Failed(LicenseResult.Reason.UNAVAILABLE)
        }
        try { vault.save(data.copy(license = record)) } catch (_: Exception) { return failStorage() }
        confirmed = true
        offlineSinceMs = 0L
        return LicenseResult.Available(false, interval)
    }
    private fun failStorage(): LicenseResult {
        safelyForget()
        return LicenseResult.Failed(LicenseResult.Reason.STORAGE)
    }
    private fun safelyForget() {
        confirmed = false
        try { backend.forget() } catch (_: Exception) {} catch (_: LinkageError) {}
    }

    private fun validServerUrl(url: String): Boolean {
        if (url.length > 2048 || url.any { it.isWhitespace() || it == '\\' || it == '@' || it == '?' || it == '#' }) return false
        return try {
            val uri = URI(url)
            // Same as desktop: http or https. The compiled-in default is
            // http://13.55.183.221, so rejecting http here would reject the
            // default the moment the user leaves the field empty.
            (uri.scheme == "https" || uri.scheme == "http") && !uri.host.isNullOrBlank() && uri.userInfo == null &&
                uri.query == null && uri.fragment == null && (uri.port == -1 || uri.port in 1..65535)
        } catch (_: Exception) { false }
    }
    companion object {
        private const val SERVER_UNREACHABLE = 807
        // Desktop kOfflineLockSeconds: 7 days without a successful server
        // contact locks the app (without erasing the stored envelope).
        private const val OFFLINE_LOCK_MS = 7L * 24 * 60 * 60 * 1000
    }
}
