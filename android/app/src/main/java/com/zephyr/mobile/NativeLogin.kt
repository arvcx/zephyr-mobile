package com.zephyr.mobile

import android.content.Context

/** Native calls that perform I/O or wait for a session must run off the UI thread. */
internal object NativeLogin {
    external fun nativeInitializeMachine(context: Context): Boolean
    external fun nativeInitializeEngine(store: EngineSecretStore, root: String, assets: android.content.res.AssetManager): Boolean
    private external fun nativeForgetEngineBot(rid: String): Boolean
    private var engineInitialized = false
    external fun nativeVerifyEnvelope(envelope: String): Int
    external fun nativeLicenseActive(): Boolean
    external fun nativeActivateCode(code: String, url: String, pollApproval: Boolean): String?
    external fun nativeHeartbeat(code: String, url: String): String?
    external fun nativeLicenseError(): Int
    external fun nativeNextHeartbeatSeconds(): Int
    external fun nativeForgetLicense()
    external fun nativeNewIdentity(): Array<String>?
    external fun nativeStart(name: String, secret: String, tokenOnly: Boolean,
        proxyHost: String, proxyPort: Int, proxyUser: String, proxyPassword: String,
        rid: String, mac: String, wk: String): Long
    external fun nativeRequestFarm(handle: Long, start: Boolean, seedId: Int): Boolean
    external fun nativeFarmStatus(handle: Long): Int
    external fun nativeFarmError(handle: Long): Int
    external fun nativeSearchItems(query: String): Array<String>?
    external fun nativeTestProxy(host: String, port: Int, username: String, password: String): Int
    external fun nativeSetCollectOptions(handle: Long, range: Int, ignoreGems: Boolean, ignoreEssences: Boolean, blacklist: IntArray): Boolean
    external fun nativeSetAutoCollect(handle: Long, enabled: Boolean): Boolean
    external fun nativeAutoCollectEnabled(handle: Long): Boolean
    external fun nativeAutoCollectActive(handle: Long): Boolean
    external fun nativeRequestWarp(handle: Long, world: String): Boolean
    external fun nativeBotState(handle: Long): Int
    external fun nativeWarpResult(handle: Long): Int
    external fun nativeStatus(handle: Long): Int
    external fun nativeError(handle: Long): Int
    external fun nativeAuthenticatedLtoken(handle: Long): String?
    external fun nativeStop(handle: Long)
    external fun nativeRelease(handle: Long)

    /** Call off the main thread before removing a bot from the vault. */
    fun forgetEngineBot(context: Context, rid: String): Boolean {
        if (!BuildConfig.FULL_BOT_PROBE || rid.isEmpty()) return true
        return try { initialize(context) && nativeForgetEngineBot(rid) }
        catch (_: LinkageError) { false } catch (_: RuntimeException) { false }
    }

    /** Explicit initialization prevents accidental use before TLS and machine identity are ready. */
    @Synchronized fun initialize(context: Context): Boolean = try {
        System.loadLibrary("zephyr_login_bridge")
        val app = context.applicationContext
        val tlsAndIdentity = AndroidTrustVerifier.nativeRegister() && nativeInitializeMachine(app)
        if (tlsAndIdentity && BuildConfig.FULL_BOT_PROBE && !engineInitialized) {
            val root = java.io.File(app.filesDir, "engine")
            engineInitialized = (root.isDirectory || root.mkdirs()) && nativeInitializeEngine(EngineSecretStore(app), root.absolutePath, app.assets)
        }
        tlsAndIdentity && (!BuildConfig.FULL_BOT_PROBE || engineInitialized)
    } catch (_: LinkageError) {
        false
    } catch (_: RuntimeException) {
        false
    }
}
