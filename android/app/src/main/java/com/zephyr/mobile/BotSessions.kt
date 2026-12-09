package com.zephyr.mobile

import android.os.Looper
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.TimeUnit

/** Process-local session handles. Calls that can wait must use the vault worker. */
internal object BotSessions {
    private data class Session(val handle: Long, val originalToken: String?)
    private val sessions = ConcurrentHashMap<String, Session>()

    private fun requireWorker() {
        check(Looper.myLooper() != Looper.getMainLooper()) { "Bot sessions require a worker thread" }
    }

    /** Saves identity before starting so a restart never silently invents a new one. */
    fun start(vault: VaultStore, botId: String): Boolean {
        requireWorker()
        if (sessions.containsKey(botId) || !NativeLogin.nativeLicenseActive()) return false
        val fleet = vault.load()
        val bot = fleet.bots.firstOrNull { it.id == botId } ?: return false
        val proxy = bot.proxyId?.let { id -> fleet.proxies.firstOrNull { it.id == id } ?: return false }
        val identity = if (bot.rid.isEmpty()) {
            val generated = NativeLogin.nativeNewIdentity() ?: return false
            if (generated.size != 3 || generated.any { it.isEmpty() }) return false
            val updated = bot.copy(rid = generated[0], mac = generated[1], wk = generated[2])
            vault.save(fleet.copy(bots = fleet.bots.map { if (it.id == botId) updated else it }))
            updated
        } else bot
        val handle = NativeLogin.nativeStart(
            if (identity.loginType == "growid") identity.loginId else identity.name,
            identity.secret, identity.loginType == "ltoken", proxy?.host ?: "", proxy?.port ?: 0,
            proxy?.username ?: "", proxy?.password ?: "", identity.rid, identity.mac, identity.wk)
        if (handle == 0L) return false
        val session = Session(handle, if (identity.loginType == "ltoken") identity.secret else null)
        sessions[botId] = session
        if (BuildConfig.FULL_BOT_PROBE) {
            NativeLogin.nativeSetCollectOptions(handle, identity.collectRange, identity.ignoreGems, identity.ignoreEssences, identity.collectBlacklist.toIntArray())
            NativeLogin.nativeSetAutoCollect(handle, identity.autoCollect)
        }
        if (session.originalToken != null) scheduleTokenSave(vault, botId, session)
        return true
    }

    fun setCollectOptions(vault: VaultStore, botId: String, range: Int, gems: Boolean, essences: Boolean, blacklist: List<Int>): Boolean {
        requireWorker()
        if (range !in 1..25) return false
        val fleet = vault.load()
        val bot = fleet.bots.firstOrNull { it.id == botId } ?: return false
        val updated = bot.copy(collectRange = range, ignoreGems = gems, ignoreEssences = essences, collectBlacklist = blacklist)
        vault.save(fleet.copy(bots = fleet.bots.map { if (it.id == botId) updated else it }))
        return sessions[botId]?.let { NativeLogin.nativeSetCollectOptions(it.handle, range, gems, essences, blacklist.toIntArray()) } ?: true
    }
    fun setAutoCollect(vault: VaultStore, botId: String, enabled: Boolean): Boolean {
        requireWorker()
        val fleet = vault.load()
        val bot = fleet.bots.firstOrNull { it.id == botId } ?: return false
        val session = sessions[botId]
        if (session != null && !NativeLogin.nativeSetAutoCollect(session.handle, enabled)) return false
        return try {
            vault.save(fleet.copy(bots = fleet.bots.map { if (it.id == botId) it.copy(autoCollect = enabled) else it }))
            true
        } catch (error: Exception) {
            if (session != null) NativeLogin.nativeSetAutoCollect(session.handle, bot.autoCollect)
            throw error
        }
    }
    fun requestFarm(botId: String, start: Boolean, seedId: Int = 0): Boolean = BuildConfig.FULL_BOT_PROBE &&
        (sessions[botId]?.let { NativeLogin.nativeRequestFarm(it.handle, start, seedId) } ?: false)
    fun farmStatus(botId: String): Int = if (BuildConfig.FULL_BOT_PROBE) sessions[botId]?.let { NativeLogin.nativeFarmStatus(it.handle) } ?: 0 else 0
    fun farmError(botId: String): Int = if (BuildConfig.FULL_BOT_PROBE) sessions[botId]?.let { NativeLogin.nativeFarmError(it.handle) } ?: 0 else 0
    fun autoCollectEnabled(botId: String): Boolean = BuildConfig.FULL_BOT_PROBE &&
        (sessions[botId]?.let { NativeLogin.nativeAutoCollectEnabled(it.handle) } ?: false)
    fun autoCollectActive(botId: String): Boolean = BuildConfig.FULL_BOT_PROBE &&
        (sessions[botId]?.let { NativeLogin.nativeAutoCollectActive(it.handle) } ?: false)

    fun hasSession(botId: String): Boolean = sessions.containsKey(botId)
    fun hasLiveSessions(): Boolean = sessions.values.any {
        val state = NativeLogin.nativeStatus(it.handle)
        state == 1 || state == 2
    }

    fun status(botId: String): Int = sessions[botId]?.let { NativeLogin.nativeStatus(it.handle) } ?: 0
    fun error(botId: String): Int = sessions[botId]?.let { NativeLogin.nativeError(it.handle) } ?: 0
    fun botState(botId: String): Int = if (BuildConfig.FULL_BOT_PROBE) sessions[botId]?.let { NativeLogin.nativeBotState(it.handle) } ?: -1 else -1
    fun warpResult(botId: String): Int = if (BuildConfig.FULL_BOT_PROBE) sessions[botId]?.let { NativeLogin.nativeWarpResult(it.handle) } ?: 0 else 0
    fun requestWarp(botId: String, world: String): Boolean = BuildConfig.FULL_BOT_PROBE &&
        (sessions[botId]?.let { NativeLogin.nativeRequestWarp(it.handle, world) } ?: false)

    // Run on the vault worker so fleet, license, and token updates cannot race.
    // A compare before saving prevents a later edit from being replaced by an old session.
    private fun saveRefreshedToken(vault: VaultStore, botId: String, session: Session): Boolean {
        val token = NativeLogin.nativeAuthenticatedLtoken(session.handle) ?: return false
        if (token.isBlank()) return false
        val fleet = vault.load()
        val bot = fleet.bots.firstOrNull { it.id == botId } ?: return true
        if (bot.loginType != "ltoken" || bot.secret != session.originalToken) return true
        vault.save(fleet.copy(bots = fleet.bots.map { if (it.id == botId) it.copy(secret = token) else it }))
        return true
    }

    private fun scheduleTokenSave(vault: VaultStore, botId: String, session: Session) {
        LicenseRuntime.executor.schedule({
            if (sessions[botId] !== session) return@schedule
            val saved = runCatching { saveRefreshedToken(vault, botId, session) }
            if (saved.isFailure || (saved.getOrDefault(false).not() && NativeLogin.nativeStatus(session.handle) != 3))
                scheduleTokenSave(vault, botId, session)
        }, 1, TimeUnit.SECONDS)
    }

    fun stop(vaultForStop: VaultStore, botId: String): Boolean {
        requireWorker()
        val session = sessions[botId] ?: return true
        // Stop joins the login worker before the final token is read. The native
        // handle stays alive until the encrypted vault update has been attempted.
        NativeLogin.nativeStop(session.handle)
        val persisted = session.originalToken == null ||
            runCatching { saveRefreshedToken(vaultForStop, botId, session); true }.getOrDefault(false)
        if (persisted) {
            NativeLogin.nativeRelease(session.handle)
            sessions.remove(botId, session)
        }
        return persisted
    }
}
