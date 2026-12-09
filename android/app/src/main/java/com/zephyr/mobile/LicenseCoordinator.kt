package com.zephyr.mobile

import android.content.Context
import android.os.Looper
import java.net.URI

/** Result never includes the code, envelope, or server URL. */
internal sealed class LicenseResult {
    data class Available(val offlineGrace: Boolean, val nextHeartbeatSeconds: Int) : LicenseResult()
    data object NeedsActivation : LicenseResult()
    data class Failed(val reason: Reason, val code: Int = 0) : LicenseResult()
    enum class Reason { INVALID_INPUT, UNAVAILABLE, SERVER, STORAGE }
}

internal interface LicenseBackend {
    fun initialize(): Boolean
    fun activate(code: String, url: String, pollApproval: Boolean): String?
    fun verify(envelope: String): Int
    fun heartbeat(code: String, url: String): String?
    fun active(): Boolean
    fun error(): Int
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
    }
) {
    private var confirmed = false

    private class AndroidBackend(context: Context) : LicenseBackend {
        private val applicationContext = context.applicationContext
        override fun initialize() = NativeLogin.initialize(applicationContext)
        override fun activate(code: String, url: String, pollApproval: Boolean) =
            NativeLogin.nativeActivateCode(code, url, pollApproval)
        override fun verify(envelope: String) = NativeLogin.nativeVerifyEnvelope(envelope)
        override fun heartbeat(code: String, url: String) = NativeLogin.nativeHeartbeat(code, url)
        override fun active() = NativeLogin.nativeLicenseActive()
        override fun error() = NativeLogin.nativeLicenseError()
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
                safelyForget()
                LicenseResult.Failed(LicenseResult.Reason.SERVER, error)
            } else persist(data, LicenseRecord(code, serverUrl, envelope))
        } catch (_: Exception) {
            safelyForget(); LicenseResult.Failed(LicenseResult.Reason.UNAVAILABLE)
        } catch (_: LinkageError) {
            safelyForget(); LicenseResult.Failed(LicenseResult.Reason.UNAVAILABLE)
        }
    }

    /** Restoring an envelope never authorizes login until a new heartbeat succeeds. */
    @Synchronized fun restore(): LicenseResult {
        checkWorker()
        confirmed = false
        val data = try { vault.load() } catch (_: Exception) { return failStorage() }
        val record = data.license ?: run { safelyForget(); return LicenseResult.NeedsActivation }
        if (!validServerUrl(record.serverUrl)) { safelyForget(); return LicenseResult.Failed(LicenseResult.Reason.INVALID_INPUT) }
        if (!initialize()) { safelyForget(); return LicenseResult.Failed(LicenseResult.Reason.UNAVAILABLE) }
        return try {
            val error = backend.verify(record.envelope)
            if (error != 0) {
                backend.forget()
                LicenseResult.Failed(LicenseResult.Reason.SERVER, error)
            } else {
                val envelope = backend.heartbeat(record.code, record.serverUrl)
                if (envelope.isNullOrBlank() || !backend.active()) {
                    val code = backend.error()
                    backend.forget()
                    LicenseResult.Failed(LicenseResult.Reason.SERVER, code)
                } else persist(data, record.copy(envelope = envelope))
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
                if (error == SERVER_UNREACHABLE && backend.active())
                    LicenseResult.Available(true, backend.nextHeartbeatSeconds().coerceIn(1, 86400))
                else {
                    confirmed = false
                    backend.forget()
                    LicenseResult.Failed(LicenseResult.Reason.SERVER, error)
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
            uri.scheme == "https" && !uri.host.isNullOrBlank() && uri.userInfo == null &&
                uri.query == null && uri.fragment == null && (uri.port == -1 || uri.port in 1..65535)
        } catch (_: Exception) { false }
    }
    companion object { private const val SERVER_UNREACHABLE = 807 }
}
