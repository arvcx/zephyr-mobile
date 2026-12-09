package com.zephyr.mobile

import android.content.Context
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.Base64
import java.security.KeyStore
import java.security.MessageDigest
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

/** Encrypted engine secrets. Exceptions mean unavailable/corrupt, never an empty fallback. */
class EngineSecretStore(context: Context) {
    private val preferences = context.applicationContext.getSharedPreferences("engine-secrets-v1", Context.MODE_PRIVATE)
    private val keyStore = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
    private val alias = "zephyr.engine-secrets.v1"

    private fun entryName(name: String): String {
        require(name.isNotEmpty() && name.length <= 1024)
        return Base64.encodeToString(MessageDigest.getInstance("SHA-256").digest(name.toByteArray(Charsets.UTF_8)), Base64.NO_WRAP or Base64.URL_SAFE)
    }
    private fun key(create: Boolean): SecretKey {
        val existing = keyStore.getKey(alias, null) as? SecretKey
        if (existing != null) return existing
        check(create && preferences.all.isEmpty()) { "Engine secrets key unavailable" }
        return KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore").run {
            init(KeyGenParameterSpec.Builder(alias, KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT)
                .setBlockModes(KeyProperties.BLOCK_MODE_GCM).setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                .setKeySize(256).build())
            generateKey()
        }
    }
    @Synchronized fun store(name: String, value: String): Boolean {
        val id = entryName(name)
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(Cipher.ENCRYPT_MODE, key(true))
        cipher.updateAAD(id.toByteArray(Charsets.UTF_8))
        val encrypted = cipher.doFinal(value.toByteArray(Charsets.UTF_8))
        return preferences.edit().putString(id, Base64.encodeToString(cipher.iv + encrypted, Base64.NO_WRAP)).commit()
    }
    @Synchronized fun load(name: String): String? {
        val id = entryName(name)
        val saved = preferences.getString(id, null) ?: return null
        val bytes = Base64.decode(saved, Base64.NO_WRAP)
        require(bytes.size >= 28)
        val cipher = Cipher.getInstance("AES/GCM/NoPadding")
        cipher.init(Cipher.DECRYPT_MODE, key(false), GCMParameterSpec(128, bytes.copyOfRange(0, 12)))
        cipher.updateAAD(id.toByteArray(Charsets.UTF_8))
        return String(cipher.doFinal(bytes, 12, bytes.size - 12), Charsets.UTF_8)
    }
    @Synchronized fun erase(name: String): Boolean = preferences.edit().remove(entryName(name)).commit()
}
