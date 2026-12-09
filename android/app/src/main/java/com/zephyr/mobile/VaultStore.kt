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
                              val collectBlacklist: List<Int> = emptyList())
internal data class LicenseRecord(val code: String, val serverUrl: String, val envelope: String)
internal data class VaultData(val bots: List<BotRecord> = emptyList(), val proxies: List<ProxyRecord> = emptyList(),
                              val license: LicenseRecord? = null)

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
                      x.optJSONArray("collectBlacklist")?.let { ids -> (0 until ids.length()).map { ids.getInt(it) } } ?: emptyList())
        }
        val licenseJson = if (!json.has("license") || json.isNull("license")) null else json.getJSONObject("license")
        val license = licenseJson?.let { LicenseRecord(it.getString("code"), it.getString("serverUrl"), it.getString("envelope")) }
        return VaultData(bots, proxies, license).also { validate(it) }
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
            .put("loginType", b.loginType).put("loginId", b.loginId).put("secret", b.secret)
            .put("proxyId", b.proxyId ?: JSONObject.NULL).put("rid", b.rid).put("mac", b.mac).put("wk", b.wk)
            .put("autoCollect", b.autoCollect).put("collectRange", b.collectRange)
            .put("ignoreGems", b.ignoreGems).put("ignoreEssences", b.ignoreEssences)
            .put("collectBlacklist", JSONArray(b.collectBlacklist))) }
        val plain = JSONObject().put("version", 1).put("proxies", proxies).put("bots", bots)
            .put("license", data.license?.let { JSONObject().put("code", it.code).put("serverUrl", it.serverUrl).put("envelope", it.envelope) } ?: JSONObject.NULL)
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
                require(license.serverUrl.startsWith("https://") && license.serverUrl.length <= 2048) { "License server must use HTTPS" }
                require(license.envelope.isNotBlank() && license.envelope.length <= 131072) { "Invalid license envelope" }
            }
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
                val identity = listOf(b.rid, b.mac, b.wk)
                require(identity.all { it.isEmpty() } || identity.all { it.isNotEmpty() }) { "Incomplete bot identity" }
                require(b.rid.length <= 64 && b.mac.length <= 32 && b.wk.length <= 128) { "Invalid bot identity" }
            }
        }
    }
}
