package com.zephyr.mobile

import android.os.Looper
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.TimeUnit

/** Process-local session handles. Calls that can wait must use the vault worker. */
internal object BotSessions {
    private data class Session(val handle: Long, val originalToken: String?)
    private val sessions = ConcurrentHashMap<String, Session>()
    // Last time each session reported live (1 Connecting / 2 Online). The
    // foreground-service monitor grants a grace window after the last live
    // sighting so a transient status dip (login backoff, redirect) cannot
    // stop the service — and with it the process — mid-reconnect.
    private val lastLiveAt = ConcurrentHashMap<String, Long>()
    private const val LIVE_GRACE_MS = 120_000L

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
            proxy?.username ?: "", proxy?.password ?: "", identity.rid, identity.mac, identity.wk,
            identity.serverOverride)
        if (handle == 0L) return false
        val session = Session(handle, if (identity.loginType == "ltoken") identity.secret else null)
        sessions[botId] = session
        lastLiveAt[botId] = android.os.SystemClock.elapsedRealtime()
        if (BuildConfig.FULL_BOT_PROBE) {
            NativeLogin.nativeSetCollectOptions(handle, identity.collectRange, identity.ignoreGems, identity.ignoreEssences, identity.collectBlacklist.toIntArray())
            NativeLogin.nativeSetAutoCollect(handle, identity.autoCollect)
            applyVaultConfig(handle, identity)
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
    fun handleFor(botId: String): Long? = sessions[botId]?.handle
    fun hasLiveSessions(): Boolean {
        val now = android.os.SystemClock.elapsedRealtime()
        return sessions.entries.any { (botId, session) ->
            val state = NativeLogin.nativeStatus(session.handle)
            if (state == 1 || state == 2) {
                lastLiveAt[botId] = now
                true
            } else {
                lastLiveAt[botId]?.let { now - it < LIVE_GRACE_MS } == true
            }
        }
    }
    fun liveCount(): Int = sessions.values.count {
        val state = NativeLogin.nativeStatus(it.handle)
        state == 1 || state == 2
    }

    fun status(botId: String): Int = sessions[botId]?.let { NativeLogin.nativeStatus(it.handle) } ?: 0
    fun error(botId: String): Int = sessions[botId]?.let { NativeLogin.nativeError(it.handle) } ?: 0
    fun botState(botId: String): Int = if (BuildConfig.FULL_BOT_PROBE) sessions[botId]?.let { NativeLogin.nativeBotState(it.handle) } ?: -1 else -1
    // nativeBotListInfo: 10 tab fields — level \t hasLevel \t gems \t hasGems \t socks5 \t activeProxy \t maladyName \t uptimeMs \t pingMs \t worldName (indices 0-6 unchanged; 7-9 appended).
    fun botListInfo(botId: String): String? = if (BuildConfig.FULL_BOT_PROBE) {
        sessions[botId]?.let { NativeLogin.nativeBotListInfo(it.handle) }?.takeIf { it.isNotEmpty() }
    } else null
    fun warpResult(botId: String): Int = if (BuildConfig.FULL_BOT_PROBE) sessions[botId]?.let { NativeLogin.nativeWarpResult(it.handle) } ?: 0 else 0
    fun requestWarp(botId: String, world: String): Boolean = BuildConfig.FULL_BOT_PROBE &&
        (sessions[botId]?.let { NativeLogin.nativeRequestWarp(it.handle, world) } ?: false)
    fun setAutoBuyPack(vault: VaultStore, botId: String, enabled: Boolean, gemsLimit: Int, storageWorld: String, pack: Int): Boolean {
        requireWorker()
        val fleet = vault.load()
        val bot = fleet.bots.firstOrNull { it.id == botId } ?: return false
        val updated = bot.copy(autoBuyEnabled = enabled, autoBuyGemsLimit = gemsLimit, autoBuyStorageWorld = storageWorld, autoBuyPack = pack)
        vault.save(fleet.copy(bots = fleet.bots.map { if (it.id == botId) updated else it }))
        val session = sessions[botId] ?: return true
        return NativeLogin.nativeSetAutoBuyPack(session.handle, enabled, gemsLimit, storageWorld, pack)
    }
    fun setPlaceBreak(vault: VaultStore, botId: String, blockId: Int, mask: Int, punchEnabled: Boolean, placeEnabled: Boolean,
                      punchDelayMs: Int, placeDelayMs: Int): Boolean {
        requireWorker()
        val fleet = vault.load()
        val bot = fleet.bots.firstOrNull { it.id == botId } ?: return false
        val updated = bot.copy(pnbBlockId = blockId, pnbMask = mask,
            pnbPunchOnly = punchEnabled && !placeEnabled, pnbPunchEnabled = punchEnabled, pnbPlaceEnabled = placeEnabled,
            pnbPunchDelayMs = punchDelayMs, pnbPlaceDelayMs = placeDelayMs)
        vault.save(fleet.copy(bots = fleet.bots.map { if (it.id == botId) updated else it }))
        val session = sessions[botId] ?: return true
        return NativeLogin.nativeSetPlaceBreak(session.handle, blockId, mask, punchEnabled, placeEnabled, punchDelayMs, placeDelayMs)
    }
    fun runPreset(botId: String, name: String): Boolean = BuildConfig.FULL_BOT_PROBE &&
        (sessions[botId]?.let { NativeLogin.nativeRunPreset(it.handle, name) } ?: false)
    fun stopPreset(botId: String, name: String): Boolean = BuildConfig.FULL_BOT_PROBE &&
        (sessions[botId]?.let { NativeLogin.nativeStopPreset(it.handle, name) } ?: false)
    fun presetRunning(botId: String, name: String): Boolean = BuildConfig.FULL_BOT_PROBE &&
        (sessions[botId]?.let { NativeLogin.nativePresetRunning(it.handle, name) == 1 } ?: false)

    // Every automation config group follows the desktop shape: persist to the
    // vault first, then push into the live BotConfig when a session exists.
    private fun saveBot(vault: VaultStore, botId: String, transform: (BotRecord) -> BotRecord): BotRecord? {
        val fleet = vault.load()
        val bot = fleet.bots.firstOrNull { it.id == botId } ?: return null
        val updated = transform(bot)
        vault.save(fleet.copy(bots = fleet.bots.map { if (it.id == botId) updated else it }))
        return updated
    }

    fun setAutoWear(vault: VaultStore, botId: String, enabled: Boolean, itemId: Int, storageWorld: String): Boolean {
        requireWorker()
        val updated = saveBot(vault, botId) { it.copy(autoWearEnabled = enabled, autoWearItemId = itemId, autoWearStorageWorld = storageWorld) } ?: return false
        val session = sessions[botId] ?: return true
        return NativeLogin.nativeSetAutoWear(session.handle, updated.autoWearEnabled, updated.autoWearItemId, updated.autoWearStorageWorld)
    }
    fun setGeiger(vault: VaultStore, botId: String, hunt: String, pickup: String, loot: String, lootIds: String, recharge: Int): Boolean {
        requireWorker()
        val updated = saveBot(vault, botId) { it.copy(geigerHuntWorld = hunt, geigerPickupWorld = pickup, geigerLootWorld = loot, geigerLootIds = lootIds, geigerRechargeMin = recharge) } ?: return false
        val session = sessions[botId] ?: return true
        return NativeLogin.nativeSetGeiger(session.handle, updated.geigerHuntWorld, updated.geigerPickupWorld, updated.geigerLootWorld, updated.geigerLootIds, updated.geigerRechargeMin)
    }
    fun setGhost(vault: VaultStore, botId: String, world: String, targetCount: Int, maxMisses: Int, shotMs: Int, idleSec: Int, pickup: String, storage: String): Boolean {
        requireWorker()
        val updated = saveBot(vault, botId) { it.copy(ghostWorld = world, ghostTargetCount = targetCount, ghostMaxMisses = maxMisses, ghostShotMs = shotMs, ghostIdleSec = idleSec, ghostPickupWorld = pickup, ghostStorageWorld = storage) } ?: return false
        val session = sessions[botId] ?: return true
        return NativeLogin.nativeSetGhost(session.handle, updated.ghostWorld, updated.ghostTargetCount, updated.ghostMaxMisses, updated.ghostShotMs, updated.ghostIdleSec, updated.ghostPickupWorld, updated.ghostStorageWorld)
    }
    fun setFactory(vault: VaultStore, botId: String, world: String, storage: String, seed: Int, left: Int, right: Int, floorY: Int,
                   breakX: Int, breakY: Int, grinderX: Int, grinderY: Int, dropX: Int, dropY: Int, threshold: Int): Boolean {
        requireWorker()
        val updated = saveBot(vault, botId) { it.copy(factoryWorld = world, factoryStorage = storage, factorySeed = seed, factoryLeft = left, factoryRight = right, factoryFloorY = floorY, factoryBreakX = breakX, factoryBreakY = breakY, factoryGrinderX = grinderX, factoryGrinderY = grinderY, factoryDropX = dropX, factoryDropY = dropY, factoryThreshold = threshold) } ?: return false
        val session = sessions[botId] ?: return true
        return NativeLogin.nativeSetFactory(session.handle, updated.factoryWorld, updated.factoryStorage, updated.factorySeed, updated.factoryLeft, updated.factoryRight, updated.factoryFloorY, updated.factoryBreakX, updated.factoryBreakY, updated.factoryGrinderX, updated.factoryGrinderY, updated.factoryDropX, updated.factoryDropY, updated.factoryThreshold)
    }
    fun setCooking(vault: VaultStore, botId: String, recipe: String, world: String, ovensText: String, heat: Int,
                   seasoning: Boolean, repeat: Boolean, maxCycles: Int, storage: String, cookX: Int, cookY: Int, output: String): Boolean {
        requireWorker()
        val ovens = parseOvens(ovensText) ?: return false
        val updated = saveBot(vault, botId) { it.copy(cookRecipe = recipe, cookWorld = world, cookOvens = ovensText, cookHeat = heat, cookSeasoning = seasoning, cookRepeat = repeat, cookMaxCycles = maxCycles, cookStorageWorld = storage, cookX = cookX, cookY = cookY, cookOutputWorld = output) } ?: return false
        val session = sessions[botId] ?: return true
        return NativeLogin.nativeSetCooking(session.handle, updated.cookRecipe, updated.cookWorld, ovens, updated.cookHeat, updated.cookSeasoning, updated.cookRepeat, updated.cookMaxCycles, updated.cookStorageWorld, updated.cookX, updated.cookY, updated.cookOutputWorld)
    }
    fun parseOvens(text: String): IntArray? {
        if (text.isBlank()) return intArrayOf()
        val out = mutableListOf<Int>()
        for (part in text.split(';')) {
            val xy = part.trim().split(',')
            if (xy.size != 2) return null
            val x = xy[0].trim().toIntOrNull() ?: return null
            val y = xy[1].trim().toIntOrNull() ?: return null
            out += x; out += y
        }
        return out.toIntArray()
    }
    fun setMalady(vault: VaultStore, botId: String, target: Int, world: String, chat: String, x: Int, y: Int, otherX: Int, otherY: Int): Boolean {
        requireWorker()
        val updated = saveBot(vault, botId) { it.copy(maladyTarget = target, maladyWorld = world, maladyChat = chat, maladyX = x, maladyY = y, maladyOtherX = otherX, maladyOtherY = otherY) } ?: return false
        val session = sessions[botId] ?: return true
        return NativeLogin.nativeSetMalady(session.handle, updated.maladyTarget, updated.maladyWorld, updated.maladyChat, updated.maladyX, updated.maladyY, updated.maladyOtherX, updated.maladyOtherY)
    }
    fun setAutoFish(vault: VaultStore, botId: String, bait: Int, rod: Int, tileX: Int, tileY: Int, keep: Int, storage: String, standX: Int, standY: Int): Boolean {
        requireWorker()
        val updated = saveBot(vault, botId) { it.copy(fishBait = bait, fishRod = rod, fishTileX = tileX, fishTileY = tileY, fishKeep = keep, fishStorageWorld = storage, fishStandX = standX, fishStandY = standY) } ?: return false
        val session = sessions[botId] ?: return true
        return NativeLogin.nativeSetAutoFish(session.handle, updated.fishBait, updated.fishRod, updated.fishTileX, updated.fishTileY, updated.fishKeep, updated.fishStorageWorld, updated.fishStandX, updated.fishStandY)
    }
    fun setRotationWorlds(vault: VaultStore, botId: String, worldsText: String): Boolean {
        requireWorker()
        val worlds = worldsText.split(',').map { it.trim().uppercase() }.filter { it.isNotEmpty() }.toTypedArray()
        val updated = saveBot(vault, botId) { it.copy(rotationWorlds = worldsText) } ?: return false
        val session = sessions[botId] ?: return true
        return NativeLogin.nativeSetRotationWorlds(session.handle, worlds)
    }
    fun setAutoBuyWl(vault: VaultStore, botId: String, enabled: Boolean, vending: String, gems: Int, drop: String): Boolean {
        requireWorker()
        val updated = saveBot(vault, botId) { it.copy(autoBuyWlEnabled = enabled, autoBuyWlVendingWorld = vending, autoBuyWlGems = gems, autoBuyWlDropWorld = drop) } ?: return false
        val session = sessions[botId] ?: return true
        return NativeLogin.nativeSetAutoBuyWl(session.handle, updated.autoBuyWlEnabled, updated.autoBuyWlVendingWorld, updated.autoBuyWlGems, updated.autoBuyWlDropWorld)
    }
    fun setChatSpam(vault: VaultStore, botId: String, intervalMs: Int, random: Boolean, messagesText: String): Boolean {
        requireWorker()
        val updated = saveBot(vault, botId) { it.copy(chatSpamIntervalMs = intervalMs, chatSpamRandom = random, chatSpamMessages = messagesText) } ?: return false
        val session = sessions[botId] ?: return true
        val messages = updated.chatSpamMessages.lines().map { it.trim() }.filter { it.isNotEmpty() }.toTypedArray()
        return NativeLogin.nativeSetChatSpam(session.handle, updated.chatSpamIntervalMs, updated.chatSpamRandom, messages)
    }
    fun chatSpamToggle(botId: String, start: Boolean): Boolean = BuildConfig.FULL_BOT_PROBE &&
        (sessions[botId]?.let { NativeLogin.nativeChatSpamToggle(it.handle, start) } ?: false)
    fun chatSpamRunning(botId: String): Boolean = BuildConfig.FULL_BOT_PROBE &&
        (sessions[botId]?.let { NativeLogin.nativeChatSpamRunning(it.handle) == 1 } ?: false)
    fun startTask(botId: String, kind: String): Boolean = BuildConfig.FULL_BOT_PROBE &&
        (sessions[botId]?.let { NativeLogin.nativeStartTask(it.handle, kind) } ?: false)
    fun lastDialogName(botId: String): String? = if (BuildConfig.FULL_BOT_PROBE) sessions[botId]?.let { NativeLogin.nativeLastDialog(it.handle) } else null

    // WorldView snapshot (desktop WorldCanvas parity): pages/commands are a
    // matched pair from one poll; Kotlin tolerates a stale pair by skipping
    // the frame when a command references a page index it has not loaded.
    fun worldEnabled(botId: String): Boolean = BuildConfig.FULL_BOT_PROBE && sessions.containsKey(botId)
    fun worldName(botId: String): String? = if (BuildConfig.FULL_BOT_PROBE) sessions[botId]?.let { NativeLogin.nativeWorldName(it.handle) } else null
    fun worldPages(botId: String): List<String> = if (BuildConfig.FULL_BOT_PROBE) {
        sessions[botId]?.let { NativeLogin.nativeWorldPages(it.handle) }?.split('|')?.filter { it.isNotEmpty() } ?: emptyList()
    } else emptyList()
    fun worldCommands(botId: String): IntArray? = if (BuildConfig.FULL_BOT_PROBE) sessions[botId]?.let { NativeLogin.nativeWorldCommands(it.handle) } else null
    fun worldPlayers(botId: String): String? = if (BuildConfig.FULL_BOT_PROBE) sessions[botId]?.let { NativeLogin.nativeWorldPlayers(it.handle) } else null
    fun worldSigns(botId: String): String? = if (BuildConfig.FULL_BOT_PROBE) sessions[botId]?.let { NativeLogin.nativeWorldSigns(it.handle) } else null
    fun itemName(botId: String, itemId: Int): String = if (BuildConfig.FULL_BOT_PROBE) {
        sessions[botId]?.let { NativeLogin.nativeItemName(it.handle, itemId) } ?: ""
    } else ""
    fun itemSprite(botId: String, itemId: Int): String? = if (BuildConfig.FULL_BOT_PROBE) {
        sessions[botId]?.let { NativeLogin.nativeItemSprite(it.handle, itemId) }?.takeIf { it.isNotEmpty() }
    } else null
    fun worldTile(botId: String, x: Int, y: Int): IntArray? = if (BuildConfig.FULL_BOT_PROBE) {
        sessions[botId]?.let { NativeLogin.nativeWorldTile(it.handle, x, y) }
    } else null
    fun requestWalkPath(botId: String, x: Int, y: Int): Boolean = BuildConfig.FULL_BOT_PROBE &&
        (sessions[botId]?.let { NativeLogin.nativeRequestWalkPath(it.handle, x, y) } ?: false)
    fun stopWalk(botId: String): Boolean = BuildConfig.FULL_BOT_PROBE &&
        (sessions[botId]?.let { NativeLogin.nativeStopWalk(it.handle) } ?: false)
    fun walking(botId: String): Boolean = BuildConfig.FULL_BOT_PROBE &&
        (sessions[botId]?.let { NativeLogin.nativeWalking(it.handle) == 1 } ?: false)
    // 0 allowed, 1 no session, 2 license inactive, 3 edition below Pro, 4 busy.
    fun automationGate(botId: String): Int = if (BuildConfig.FULL_BOT_PROBE) {
        sessions[botId]?.let { NativeLogin.nativeAutomationGate(it.handle) } ?: 1
    } else 1
    fun licenseEdition(): String = if (BuildConfig.FULL_BOT_PROBE || BuildConfig.LOGIN_PROBE) {
        runCatching { NativeLogin.nativeLicenseEdition() }.getOrNull().orEmpty()
    } else ""
    fun inventorySnapshot(botId: String): String? = if (BuildConfig.FULL_BOT_PROBE) {
        sessions[botId]?.let { NativeLogin.nativeInventory(it.handle) }
    } else null
    fun requestInvAction(botId: String, kind: Int, itemId: Int, count: Int, slot: Int): Boolean =
        BuildConfig.FULL_BOT_PROBE &&
            (sessions[botId]?.let { NativeLogin.nativeRequestInvAction(it.handle, kind, itemId, count, slot) } ?: false)
    fun invActionResult(botId: String): Int = if (BuildConfig.FULL_BOT_PROBE) {
        sessions[botId]?.let { NativeLogin.nativeInvActionResult(it.handle) } ?: -1
    } else -1
    fun worldDialog(botId: String): String? = if (BuildConfig.FULL_BOT_PROBE) {
        sessions[botId]?.let { NativeLogin.nativeWorldDialog(it.handle) }
    } else null
    fun requestTileAction(botId: String, kind: Int, x: Int, y: Int): Boolean =
        BuildConfig.FULL_BOT_PROBE &&
            (sessions[botId]?.let { NativeLogin.nativeRequestTileAction(it.handle, kind, x, y) } ?: false)
    fun tileActionResult(botId: String): Int = if (BuildConfig.FULL_BOT_PROBE) {
        sessions[botId]?.let { NativeLogin.nativeTileActionResult(it.handle) } ?: -1
    } else -1
    fun requestDialogReply(botId: String, sequence: Long, fields: String): Boolean =
        BuildConfig.FULL_BOT_PROBE &&
            (sessions[botId]?.let { NativeLogin.nativeRequestDialogReply(it.handle, sequence, fields) } ?: false)
    fun dialogReplyResult(botId: String): Int = if (BuildConfig.FULL_BOT_PROBE) {
        sessions[botId]?.let { NativeLogin.nativeDialogReplyResult(it.handle) } ?: -1
    } else -1

    /** Pushes every saved automation group into a fresh session's BotConfig. */
    private fun applyVaultConfig(handle: Long, bot: BotRecord) {
        NativeLogin.nativeSetAutoBuyPack(handle, bot.autoBuyEnabled, bot.autoBuyGemsLimit, bot.autoBuyStorageWorld, bot.autoBuyPack)
        NativeLogin.nativeSetAutoWear(handle, bot.autoWearEnabled, bot.autoWearItemId, bot.autoWearStorageWorld)
        NativeLogin.nativeSetPlaceBreak(handle, bot.pnbBlockId, bot.pnbMask, bot.pnbPunchEnabled, bot.pnbPlaceEnabled, bot.pnbPunchDelayMs, bot.pnbPlaceDelayMs)
        NativeLogin.nativeSetGeiger(handle, bot.geigerHuntWorld, bot.geigerPickupWorld, bot.geigerLootWorld, bot.geigerLootIds, bot.geigerRechargeMin)
        NativeLogin.nativeSetGhost(handle, bot.ghostWorld, bot.ghostTargetCount, bot.ghostMaxMisses, bot.ghostShotMs, bot.ghostIdleSec, bot.ghostPickupWorld, bot.ghostStorageWorld)
        NativeLogin.nativeSetFactory(handle, bot.factoryWorld, bot.factoryStorage, bot.factorySeed, bot.factoryLeft, bot.factoryRight, bot.factoryFloorY, bot.factoryBreakX, bot.factoryBreakY, bot.factoryGrinderX, bot.factoryGrinderY, bot.factoryDropX, bot.factoryDropY, bot.factoryThreshold)
        parseOvens(bot.cookOvens)?.let { ovens ->
            NativeLogin.nativeSetCooking(handle, bot.cookRecipe, bot.cookWorld, ovens, bot.cookHeat, bot.cookSeasoning, bot.cookRepeat, bot.cookMaxCycles, bot.cookStorageWorld, bot.cookX, bot.cookY, bot.cookOutputWorld)
        }
        NativeLogin.nativeSetMalady(handle, bot.maladyTarget, bot.maladyWorld, bot.maladyChat, bot.maladyX, bot.maladyY, bot.maladyOtherX, bot.maladyOtherY)
        NativeLogin.nativeSetAutoFish(handle, bot.fishBait, bot.fishRod, bot.fishTileX, bot.fishTileY, bot.fishKeep, bot.fishStorageWorld, bot.fishStandX, bot.fishStandY)
        NativeLogin.nativeSetRotationWorlds(handle, bot.rotationWorlds.split(',').map { it.trim().uppercase() }.filter { it.isNotEmpty() }.toTypedArray())
        NativeLogin.nativeSetAutoBuyWl(handle, bot.autoBuyWlEnabled, bot.autoBuyWlVendingWorld, bot.autoBuyWlGems, bot.autoBuyWlDropWorld)
        NativeLogin.nativeSetChatSpam(handle, bot.chatSpamIntervalMs, bot.chatSpamRandom,
            bot.chatSpamMessages.lines().map { it.trim() }.filter { it.isNotEmpty() }.toTypedArray())
    }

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
            lastLiveAt.remove(botId)
        }
        return persisted
    }
}
