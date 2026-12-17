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
    external fun nativeLicenseErrorDetail(): String?
    external fun nativeNextHeartbeatSeconds(): Int
    external fun nativeForgetLicense()
    external fun nativeNewIdentity(): Array<String>?
    external fun nativeStart(name: String, secret: String, tokenOnly: Boolean,
        proxyHost: String, proxyPort: Int, proxyUser: String, proxyPassword: String,
        rid: String, mac: String, wk: String, serverOverride: String): Long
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
    external fun nativeSetAutoBuyPack(handle: Long, enabled: Boolean, gemsLimit: Int, storageWorld: String, pack: Int): Boolean
    external fun nativeSetPlaceBreak(handle: Long, blockId: Int, mask: Int, punchEnabled: Boolean, placeEnabled: Boolean, punchDelayMs: Int, placeDelayMs: Int): Boolean
    external fun nativeRunPreset(handle: Long, name: String): Boolean
    external fun nativeStopPreset(handle: Long, name: String): Boolean
    external fun nativePresetRunning(handle: Long, name: String): Int
    external fun nativeSetAutoWear(handle: Long, enabled: Boolean, itemId: Int, storageWorld: String): Boolean
    external fun nativeSetGeiger(handle: Long, huntWorld: String, pickupWorld: String, lootWorld: String, lootIds: String, rechargeMinutes: Int): Boolean
    external fun nativeSetGhost(handle: Long, world: String, targetCount: Int, maxMisses: Int, shotMs: Int, idleSeconds: Int, pickupWorld: String, storageWorld: String): Boolean
    external fun nativeSetFactory(handle: Long, world: String, storage: String, seed: Int, left: Int, right: Int, floorY: Int, breakX: Int, breakY: Int, grinderX: Int, grinderY: Int, dropX: Int, dropY: Int, threshold: Int): Boolean
    external fun nativeSetCooking(handle: Long, recipe: String, world: String, ovens: IntArray, heat: Int, seasoning: Boolean, repeat: Boolean, maxCycles: Int, storageWorld: String, cookX: Int, cookY: Int, outputWorld: String): Boolean
    external fun nativeSetMalady(handle: Long, target: Int, world: String, chat: String, x: Int, y: Int, otherX: Int, otherY: Int): Boolean
    external fun nativeSetAutoFish(handle: Long, bait: Int, rod: Int, tileX: Int, tileY: Int, keep: Int, storageWorld: String, standX: Int, standY: Int): Boolean
    external fun nativeSetRotationWorlds(handle: Long, worlds: Array<String>): Boolean
    external fun nativeSetAutoBuyWl(handle: Long, enabled: Boolean, vendingWorld: String, gems: Int, dropWorld: String): Boolean
    external fun nativeSetChatSpam(handle: Long, intervalMs: Int, randomInterval: Boolean, messages: Array<String>): Boolean
    external fun nativeChatSpamToggle(handle: Long, start: Boolean): Boolean
    external fun nativeChatSpamRunning(handle: Long): Int
    external fun nativeStartTask(handle: Long, kind: String): Boolean
    external fun nativeLastDialog(handle: Long): String?
    external fun nativeWorldName(handle: Long): String?
    external fun nativeWorldPages(handle: Long): String?
    external fun nativeWorldCommands(handle: Long): IntArray?
    external fun nativeWorldPlayers(handle: Long): String?
    external fun nativeWorldSigns(handle: Long): String?
    external fun nativeItemName(handle: Long, itemId: Int): String?
    external fun nativeItemSprite(handle: Long, itemId: Int): String?
    external fun nativeWorldTile(handle: Long, x: Int, y: Int): IntArray?
    external fun nativeRequestWalkPath(handle: Long, x: Int, y: Int): Boolean
    external fun nativeStopWalk(handle: Long): Boolean
    external fun nativeWalking(handle: Long): Int
    external fun nativeAutomationGate(handle: Long): Int
    external fun nativeLicenseEdition(): String?
    external fun nativeInventory(handle: Long): String?
    external fun nativeRequestInvAction(handle: Long, kind: Int, itemId: Int, count: Int, slot: Int): Boolean
    external fun nativeInvActionResult(handle: Long): Int
    external fun nativeWorldDialog(handle: Long): String?
    external fun nativeRequestTileAction(handle: Long, kind: Int, x: Int, y: Int): Boolean
    external fun nativeTileActionResult(handle: Long): Int
    external fun nativeRequestDialogReply(handle: Long, sequence: Long, fields: String): Boolean
    external fun nativeDialogReplyResult(handle: Long): Int
    external fun nativeBotState(handle: Long): Int
    external fun nativeBotListInfo(handle: Long): String?
    external fun nativeWarpResult(handle: Long): Int
    external fun nativeStatus(handle: Long): Int
    external fun nativeError(handle: Long): Int
    external fun nativeAuthenticatedLtoken(handle: Long): String?
    external fun nativeLogs(sinceSeq: Long): Array<String>?
    external fun nativeLogPending(sinceSeq: Long): Int
    external fun nativeLogSeq(): Long
    external fun nativeClearLogs()
    external fun nativeClearLogsForBot(botId: Int)
    external fun nativeStop(handle: Long)
    external fun nativeRelease(handle: Long)
    external fun nativeScriptRun(handle: Long, name: String, source: String): Int
    external fun nativeScriptStop()
    external fun nativeScriptStatus(): String?
    external fun nativeScriptList(): Array<String>?
    external fun nativeScriptRead(name: String): String?
    external fun nativeScriptWrite(name: String, source: String): Boolean
    external fun nativeScriptDelete(name: String): Boolean
    external fun nativeFetchGoogleSignInUrl(rid: String, mac: String, wk: String,
        proxyHost: String, proxyPort: Int, proxyUser: String, proxyPassword: String): String?
    external fun nativeExchangeGoogleRedirect(redirectUrl: String, rid: String, mac: String, wk: String): String?
    external fun nativeLoginChoiceUrl(): String?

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