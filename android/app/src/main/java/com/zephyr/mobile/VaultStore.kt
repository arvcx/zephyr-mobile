package com.zephyr.mobile

import android.content.Context
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.AtomicFile
import org.json.JSONArray
import org.json.JSONObject
import java.io.File
import java.security.KeyStore
import java.util.UUID
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

internal data class ProxyRecord(val id: String, val name: String, val host: String, val port: Int,
                                val username: String, val password: String)
internal data class BotRecord(val id: String, val name: String, val loginType: String,
                              val loginId: String, val secret: String, val proxyId: String?,
                              val rid: String = "", val mac: String = "", val wk: String = "",
                              val autoCollect: Boolean = false, val collectRange: Int = 5,
                              val ignoreGems: Boolean = false, val ignoreEssences: Boolean = false,
                              val collectBlacklist: List<Int> = emptyList(),
                              /// GTPS/private-server ENet endpoint ("host" or "host:port");
                              /// empty = the server the retail handshake names.
                              val serverOverride: String = "",
                              // Auto Buy Pack (engine tickAutoBuyPack): buys two World
                              // Locks when gems reach the limit, drops them in storage.
                              val autoBuyEnabled: Boolean = false, val autoBuyGemsLimit: Int = 4000,
                              val autoBuyStorageWorld: String = "",
                              // Place & Break: block, 5x5 mask (bit=row*5+col), modes, delays.
                              val pnbBlockId: Int = 0, val pnbMask: Int = 448,
                              val pnbPunchOnly: Boolean = false, val pnbPunchDelayMs: Int = 150,
                              val pnbPlaceDelayMs: Int = 150,
                              // Auto Wear (engine tickAutoWear): one wearable per bot.
                              val autoWearEnabled: Boolean = false, val autoWearItemId: Int = 0,
                              val autoWearStorageWorld: String = "",
                              // Auto Geiger
                              val geigerHuntWorld: String = "", val geigerPickupWorld: String = "",
                              val geigerLootWorld: String = "", val geigerLootIds: String = "",
                              val geigerRechargeMin: Int = 30,
                              // Ghost Hunt
                              val ghostWorld: String = "", val ghostTargetCount: Int = 0,
                              val ghostMaxMisses: Int = 5, val ghostShotMs: Int = 250,
                              val ghostIdleSec: Int = 120, val ghostPickupWorld: String = "",
                              val ghostStorageWorld: String = "",
                              // Factory plan (coordinates are bot-relative plan fields)
                              val factoryWorld: String = "", val factoryStorage: String = "",
                              val factorySeed: Int = 0, val factoryLeft: Int = 0, val factoryRight: Int = 0,
                              val factoryFloorY: Int = 1, val factoryBreakX: Int = 0, val factoryBreakY: Int = 0,
                              val factoryGrinderX: Int = 0, val factoryGrinderY: Int = 0,
                              val factoryDropX: Int = 0, val factoryDropY: Int = 0, val factoryThreshold: Int = 180,
                              // Cooking
                              val cookRecipe: String = "", val cookWorld: String = "",
                              val cookOvens: String = "", val cookHeat: Int = 1,
                              val cookSeasoning: Boolean = true, val cookRepeat: Boolean = false,
                              val cookMaxCycles: Int = 0, val cookStorageWorld: String = "",
                              val cookX: Int = -1, val cookY: Int = -1, val cookOutputWorld: String = "",
                              // Malady
                              val maladyTarget: Int = 0, val maladyWorld: String = "", val maladyChat: String = "",
                              val maladyX: Int = 0, val maladyY: Int = 0, val maladyOtherX: Int = 1, val maladyOtherY: Int = 0,
                              // Auto Fish
                              val fishBait: Int = 0, val fishRod: Int = 0, val fishTileX: Int = -1,
                              val fishTileY: Int = -1, val fishKeep: Int = 0, val fishStorageWorld: String = "",
                              val fishStandX: Int = -1, val fishStandY: Int = -1,
                              // Rotation worlds (comma separated in the form)
                              val rotationWorlds: String = "",
                              // Auto Buy WL (vending machine)
                              val autoBuyWlEnabled: Boolean = false, val autoBuyWlVendingWorld: String = "",
                              val autoBuyWlGems: Int = 2000, val autoBuyWlDropWorld: String = "",
                              // Chat Spam (messages joined with '\n')
                              val chatSpamIntervalMs: Int = 3000, val chatSpamRandom: Boolean = false,
                              val chatSpamMessages: String = "",
                              // Store pack index (0 World Lock x1, 1 x10, 2 Signal Jammer)
                              // and the split Place & Break switches (desktop shape).
                              val autoBuyPack: Int = 0,
                              val pnbPunchEnabled: Boolean = true, val pnbPlaceEnabled: Boolean = true,
                              // "" = manual/growid/ltoken entry, "google" = Google sign-in.
                              val source: String = "")
internal data class LicenseRecord(val code: String, val serverUrl: String, val envelope: String)
internal data class VaultData(val bots: List<BotRecord> = emptyList(), val proxies: List<ProxyRecord> = emptyList(),
                              val license: LicenseRecord? = null,
                              val discordAppId: String = "", val discordBotToken: String = "",
                              val discordEnabled: Boolean = false)

/** An authenticated, atomic app-private vault. A missing key never causes existing data to be overwritten. */
internal class VaultStore(context: Context) {
    private val file = AtomicFile(File(context.filesDir, "fleet.v1"))
    private val keys = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
    private val alias = "zephyr.fleet.v1"
    private val magic = byteArrayOf(0x5a, 0x46, 0x4c, 0x01)

    private fun vaultExists(): Boolean = file.baseFile.exists() ||
        File(file.baseFile.path + ".bak").exists() || File(file.baseFile.path + ".new").exists()

    @Synchronized fun load(): VaultData {
        if (!vaultExists()) return VaultData()
        val data = file.readFully()
        require(data.size in 33..(1024 * 1024)) { "Invalid vault length" }
        require(data.copyOfRange(0, 4).contentEquals(magic)) { "Unsupported vault format" }
        val key = keys.getKey(alias, null) as? SecretKey ?: error("Vault key is unavailable")
        val iv = data.copyOfRange(4, 16)
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(Cipher.DECRYPT_MODE, key, GCMParameterSpec(128, iv))
        cipher.updateAAD(magic)
        val payload = cipher.doFinal(data, 16, data.size - 16)
        val json = JSONObject(String(payload, Charsets.UTF_8))
        require(json.getInt("version") == 1) { "Unsupported vault version" }
        val proxiesJson = json.getJSONArray("proxies")
        val botsJson = json.getJSONArray("bots")
        val proxies = (0 until proxiesJson.length()).map { i ->
            val x = proxiesJson.getJSONObject(i)
            ProxyRecord(x.getString("id"), x.getString("name"), x.getString("host"), x.getInt("port"),
                        x.getString("username"), x.getString("password"))
        }
        val bots = (0 until botsJson.length()).map { i ->
            val x = botsJson.getJSONObject(i)
            BotRecord(x.getString("id"), x.getString("name"), x.getString("loginType"),
                      x.getString("loginId"), x.getString("secret"),
                      if (x.isNull("proxyId")) null else x.getString("proxyId"),
                      x.optString("rid", ""), x.optString("mac", ""), x.optString("wk", ""),
                      x.optBoolean("autoCollect", false), x.optInt("collectRange", 5),
                      x.optBoolean("ignoreGems", false), x.optBoolean("ignoreEssences", false),
                      x.optJSONArray("collectBlacklist")?.let { ids -> (0 until ids.length()).map { ids.getInt(it) } } ?: emptyList(),
                      x.optString("serverOverride", ""),
                      x.optBoolean("autoBuyEnabled", false), x.optInt("autoBuyGemsLimit", 4000),
                      x.optString("autoBuyStorageWorld", ""),
                      x.optInt("pnbBlockId", 0), x.optInt("pnbMask", 448),
                      x.optBoolean("pnbPunchOnly", false), x.optInt("pnbPunchDelayMs", 150),
                      x.optInt("pnbPlaceDelayMs", 150),
                      x.optBoolean("autoWearEnabled", false), x.optInt("autoWearItemId", 0),
                      x.optString("autoWearStorageWorld", ""),
                      x.optString("geigerHuntWorld", ""), x.optString("geigerPickupWorld", ""),
                      x.optString("geigerLootWorld", ""), x.optString("geigerLootIds", ""),
                      x.optInt("geigerRechargeMin", 30),
                      x.optString("ghostWorld", ""), x.optInt("ghostTargetCount", 0),
                      x.optInt("ghostMaxMisses", 5), x.optInt("ghostShotMs", 250),
                      x.optInt("ghostIdleSec", 120), x.optString("ghostPickupWorld", ""),
                      x.optString("ghostStorageWorld", ""),
                      x.optString("factoryWorld", ""), x.optString("factoryStorage", ""),
                      x.optInt("factorySeed", 0), x.optInt("factoryLeft", 0), x.optInt("factoryRight", 0),
                      x.optInt("factoryFloorY", 1), x.optInt("factoryBreakX", 0), x.optInt("factoryBreakY", 0),
                      x.optInt("factoryGrinderX", 0), x.optInt("factoryGrinderY", 0),
                      x.optInt("factoryDropX", 0), x.optInt("factoryDropY", 0), x.optInt("factoryThreshold", 180),
                      x.optString("cookRecipe", ""), x.optString("cookWorld", ""),
                      x.optString("cookOvens", ""), x.optInt("cookHeat", 1),
                      x.optBoolean("cookSeasoning", true), x.optBoolean("cookRepeat", false),
                      x.optInt("cookMaxCycles", 0), x.optString("cookStorageWorld", ""),
                      x.optInt("cookX", -1), x.optInt("cookY", -1), x.optString("cookOutputWorld", ""),
                      x.optInt("maladyTarget", 0), x.optString("maladyWorld", ""), x.optString("maladyChat", ""),
                      x.optInt("maladyX", 0), x.optInt("maladyY", 0), x.optInt("maladyOtherX", 1), x.optInt("maladyOtherY", 0),
                      x.optInt("fishBait", 0), x.optInt("fishRod", 0), x.optInt("fishTileX", -1),
                      x.optInt("fishTileY", -1), x.optInt("fishKeep", 0), x.optString("fishStorageWorld", ""),
                      x.optInt("fishStandX", -1), x.optInt("fishStandY", -1),
                      x.optString("rotationWorlds", ""),
                      x.optBoolean("autoBuyWlEnabled", false), x.optString("autoBuyWlVendingWorld", ""),
                      x.optInt("autoBuyWlGems", 2000), x.optString("autoBuyWlDropWorld", ""),
                      x.optInt("chatSpamIntervalMs", 3000), x.optBoolean("chatSpamRandom", false),
                      x.optString("chatSpamMessages", ""),
                      x.optInt("autoBuyPack", 0),
                      x.optBoolean("pnbPunchEnabled", true),
                      // Old vaults only knew punch-only: place defaults off for those.
                      x.optBoolean("pnbPlaceEnabled", !x.optBoolean("pnbPunchOnly", false)),
                      x.optString("source", ""))
        }
        val licenseJson = if (!json.has("license") || json.isNull("license")) null else json.getJSONObject("license")
        val license = licenseJson?.let { LicenseRecord(it.getString("code"), it.getString("serverUrl"), it.getString("envelope")) }
        return VaultData(bots, proxies, license,
            json.optString("discordAppId", ""), json.optString("discordBotToken", ""),
            json.optBoolean("discordEnabled", false)).also { validate(it) }
    }

    @Synchronized fun save(data: VaultData) {
        validate(data)
        val key = (keys.getKey(alias, null) as? SecretKey) ?: run {
            check(!vaultExists()) { "Vault key is unavailable" }
            val generator = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore")
            generator.init(KeyGenParameterSpec.Builder(alias, KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT)
                .setBlockModes(KeyProperties.BLOCK_MODE_GCM).setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                .setKeySize(256).build())
            generator.generateKey()
        }
        val proxies = JSONArray()
        data.proxies.forEach { p -> proxies.put(JSONObject().put("id", p.id).put("name", p.name)
            .put("host", p.host).put("port", p.port).put("username", p.username).put("password", p.password)) }
        val bots = JSONArray()
        data.bots.forEach { b -> bots.put(JSONObject().put("id", b.id).put("name", b.name)
            .put("loginType", b.loginType).put("source", b.source).put("loginId", b.loginId).put("secret", b.secret)
            .put("proxyId", b.proxyId ?: JSONObject.NULL).put("rid", b.rid).put("mac", b.mac).put("wk", b.wk)
            .put("autoCollect", b.autoCollect).put("collectRange", b.collectRange)
            .put("ignoreGems", b.ignoreGems).put("ignoreEssences", b.ignoreEssences)
            .put("collectBlacklist", JSONArray(b.collectBlacklist)).put("serverOverride", b.serverOverride)
            .put("autoBuyEnabled", b.autoBuyEnabled).put("autoBuyGemsLimit", b.autoBuyGemsLimit)
            .put("autoBuyStorageWorld", b.autoBuyStorageWorld)
            .put("pnbBlockId", b.pnbBlockId).put("pnbMask", b.pnbMask)
            .put("pnbPunchOnly", b.pnbPunchEnabled && !b.pnbPlaceEnabled).put("pnbPunchDelayMs", b.pnbPunchDelayMs)
            .put("pnbPlaceDelayMs", b.pnbPlaceDelayMs)
            .put("autoWearEnabled", b.autoWearEnabled).put("autoWearItemId", b.autoWearItemId)
            .put("autoWearStorageWorld", b.autoWearStorageWorld)
            .put("geigerHuntWorld", b.geigerHuntWorld).put("geigerPickupWorld", b.geigerPickupWorld)
            .put("geigerLootWorld", b.geigerLootWorld).put("geigerLootIds", b.geigerLootIds)
            .put("geigerRechargeMin", b.geigerRechargeMin)
            .put("ghostWorld", b.ghostWorld).put("ghostTargetCount", b.ghostTargetCount)
            .put("ghostMaxMisses", b.ghostMaxMisses).put("ghostShotMs", b.ghostShotMs)
            .put("ghostIdleSec", b.ghostIdleSec).put("ghostPickupWorld", b.ghostPickupWorld)
            .put("ghostStorageWorld", b.ghostStorageWorld)
            .put("factoryWorld", b.factoryWorld).put("factoryStorage", b.factoryStorage)
            .put("factorySeed", b.factorySeed).put("factoryLeft", b.factoryLeft).put("factoryRight", b.factoryRight)
            .put("factoryFloorY", b.factoryFloorY).put("factoryBreakX", b.factoryBreakX).put("factoryBreakY", b.factoryBreakY)
            .put("factoryGrinderX", b.factoryGrinderX).put("factoryGrinderY", b.factoryGrinderY)
            .put("factoryDropX", b.factoryDropX).put("factoryDropY", b.factoryDropY).put("factoryThreshold", b.factoryThreshold)
            .put("cookRecipe", b.cookRecipe).put("cookWorld", b.cookWorld)
            .put("cookOvens", b.cookOvens).put("cookHeat", b.cookHeat)
            .put("cookSeasoning", b.cookSeasoning).put("cookRepeat", b.cookRepeat)
            .put("cookMaxCycles", b.cookMaxCycles).put("cookStorageWorld", b.cookStorageWorld)
            .put("cookX", b.cookX).put("cookY", b.cookY).put("cookOutputWorld", b.cookOutputWorld)
            .put("maladyTarget", b.maladyTarget).put("maladyWorld", b.maladyWorld).put("maladyChat", b.maladyChat)
            .put("maladyX", b.maladyX).put("maladyY", b.maladyY).put("maladyOtherX", b.maladyOtherX).put("maladyOtherY", b.maladyOtherY)
            .put("fishBait", b.fishBait).put("fishRod", b.fishRod).put("fishTileX", b.fishTileX)
            .put("fishTileY", b.fishTileY).put("fishKeep", b.fishKeep).put("fishStorageWorld", b.fishStorageWorld)
            .put("fishStandX", b.fishStandX).put("fishStandY", b.fishStandY)
            .put("rotationWorlds", b.rotationWorlds)
            .put("autoBuyWlEnabled", b.autoBuyWlEnabled).put("autoBuyWlVendingWorld", b.autoBuyWlVendingWorld)
            .put("autoBuyWlGems", b.autoBuyWlGems).put("autoBuyWlDropWorld", b.autoBuyWlDropWorld)
            .put("chatSpamIntervalMs", b.chatSpamIntervalMs).put("chatSpamRandom", b.chatSpamRandom)
            .put("chatSpamMessages", b.chatSpamMessages)
            .put("autoBuyPack", b.autoBuyPack)
            .put("pnbPunchEnabled", b.pnbPunchEnabled).put("pnbPlaceEnabled", b.pnbPlaceEnabled)) }
        val plain = JSONObject().put("version", 1).put("proxies", proxies).put("bots", bots)
            .put("license", data.license?.let { JSONObject().put("code", it.code).put("serverUrl", it.serverUrl).put("envelope", it.envelope) } ?: JSONObject.NULL)
            .put("discordAppId", data.discordAppId).put("discordBotToken", data.discordBotToken)
            .put("discordEnabled", data.discordEnabled)
            .toString().toByteArray(Charsets.UTF_8)
        require(plain.size <= 1024 * 1024 - 32) { "Fleet data is too large" }
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(Cipher.ENCRYPT_MODE, key)
        require(cipher.iv.size == 12) { "Unexpected encryption nonce" }
        cipher.updateAAD(magic)
        val encrypted = cipher.doFinal(plain)
        val output = file.startWrite()
        try {
            output.write(magic); output.write(cipher.iv); output.write(encrypted)
            file.finishWrite(output)
        } catch (e: Exception) {
            file.failWrite(output)
            throw e
        }
    }

    companion object {
        fun id(): String = UUID.randomUUID().toString()
        fun validate(data: VaultData) {
            require(data.bots.size <= 1000 && data.proxies.size <= 1000) { "Too many entries" }
            require(data.bots.map { it.id }.distinct().size == data.bots.size &&
                    data.proxies.map { it.id }.distinct().size == data.proxies.size) { "Duplicate identifiers" }
            data.license?.let { license ->
                require(license.code.isNotBlank() && license.code.length <= 256) { "Invalid license code" }
                // Mirrors LicenseCoordinator.validServerUrl and the desktop
                // default (http://13.55.183.221). Requiring HTTPS here made a
                // successful activation fail on save, which surfaced as the
                // misleading "Activation unavailable; code 0".
                require((license.serverUrl.startsWith("https://") || license.serverUrl.startsWith("http://")) &&
                        license.serverUrl.length <= 2048) { "License server must use HTTP or HTTPS" }
                require(license.envelope.isNotBlank() && license.envelope.length <= 131072) { "Invalid license envelope" }
            }
            require(data.discordBotToken.length <= 512) { "Invalid Discord bot token" }
            require(data.discordAppId.length <= 24 && data.discordAppId.all { it.isDigit() }) { "Invalid Discord application id" }
            val proxyIds = data.proxies.map { it.id }.toSet()
            data.proxies.forEach { p ->
                require(p.id.isNotBlank() && p.name.isNotBlank() && p.name.length <= 128) { "Proxy name is required" }
                require(p.host.isNotBlank() && p.host.length <= 253 && !p.host.any { it.isWhitespace() || it == '/' }) { "Invalid proxy host" }
                require(p.port in 1..65535) { "Proxy port must be 1–65535" }
                require(p.username.toByteArray(Charsets.UTF_8).size <= 255 && p.password.toByteArray(Charsets.UTF_8).size <= 255) { "Proxy credentials exceed 255 bytes" }
                require(p.username.isNotEmpty() || p.password.isEmpty()) { "A proxy password requires a username" }
            }
            data.bots.forEach { b ->
                require(b.id.isNotBlank() && b.name.isNotBlank() && b.name.length <= 128) { "Bot name is required" }
                require(b.loginType == "growid" || b.loginType == "ltoken") { "Unsupported login type" }
                require(b.loginType != "growid" || b.loginId.isNotBlank()) { "GrowID is required" }
                require(b.secret.isNotBlank() && b.secret.length <= 8192) { "Login secret is required" }
                require(b.proxyId == null || b.proxyId in proxyIds) { "Selected proxy no longer exists" }
                require(b.collectBlacklist.size <= 256 && b.collectBlacklist.all { it in 1..65535 } &&
                    b.collectBlacklist.distinct().size == b.collectBlacklist.size) { "Invalid collect blacklist" }
                require(b.collectRange in 1..25) { "Collect range must be 1–25" }
                require(b.serverOverride.length <= 253 && !b.serverOverride.any { it.isWhitespace() || it == '/' }) { "Invalid server override" }
                require(b.autoBuyStorageWorld.length <= 32 && !b.autoBuyStorageWorld.any { it.isWhitespace() }) { "Invalid auto-buy storage world" }
                require(b.pnbBlockId in 0..65535 && b.pnbMask in 0..0x1FFFFFF) { "Invalid place-and-break settings" }
                require(b.pnbPunchDelayMs in 10..60000 && b.pnbPlaceDelayMs in 10..60000) { "Invalid place-and-break delays" }
                require(b.autoBuyPack in 0..2) { "Invalid Auto Buy Pack selection" }
                require(b.pnbPunchEnabled || b.pnbPlaceEnabled) { "Place and Break needs punch or place enabled" }
                val textFields = listOf(b.autoWearStorageWorld, b.geigerHuntWorld, b.geigerPickupWorld,
                    b.geigerLootWorld, b.geigerLootIds, b.ghostWorld, b.ghostPickupWorld, b.ghostStorageWorld,
                    b.factoryWorld, b.factoryStorage, b.cookRecipe, b.cookWorld, b.cookOvens,
                    b.cookStorageWorld, b.cookOutputWorld, b.maladyWorld, b.maladyChat, b.fishStorageWorld,
                    b.rotationWorlds, b.autoBuyWlVendingWorld, b.autoBuyWlDropWorld, b.chatSpamMessages)
                require(textFields.all { it.length <= 4096 && !it.any { c -> c.code < 0x20 && c != '\n' } }) { "Invalid automation settings text" }
                require(b.autoWearItemId in 0..65535 && b.factorySeed in 0..65535 && b.fishBait in 0..65535 &&
                        b.fishRod in 0..65535 && b.fishKeep in 0..65535 && b.maladyTarget in 0..10) { "Invalid automation item settings" }
                require(b.geigerRechargeMin in 1..60 && b.ghostTargetCount in 0..100000 && b.ghostMaxMisses in 1..100 &&
                        b.ghostShotMs in 150..2000 && b.ghostIdleSec in 10..3600 && b.cookHeat in 1..3 &&
                        b.chatSpamIntervalMs in 500..60000) { "Invalid automation timing settings" }
                val identity = listOf(b.rid, b.mac, b.wk)
                require(identity.all { it.isEmpty() } || identity.all { it.isNotEmpty() }) { "Incomplete bot identity" }
                require(b.rid.length <= 64 && b.mac.length <= 32 && b.wk.length <= 128) { "Invalid bot identity" }
            }
        }
    }
}
