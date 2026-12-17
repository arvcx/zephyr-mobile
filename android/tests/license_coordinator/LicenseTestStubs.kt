package com.zephyr.mobile
import android.content.Context
internal data class LicenseRecord(val code: String, val serverUrl: String, val envelope: String)
internal data class VaultData(val bots: List<String> = emptyList(), val proxies: List<String> = emptyList(), val license: LicenseRecord? = null)
internal class VaultStore { fun load(): VaultData = error("stub"); fun save(data: VaultData): Unit { error("stub") } }
internal object NativeLogin {
 fun initialize(context: Context) = false
 fun nativeActivateCode(code: String, url: String, pollApproval: Boolean): String? = null
 fun nativeVerifyEnvelope(envelope: String) = 1
 fun nativeHeartbeat(code: String, url: String): String? = null
 fun nativeLicenseActive() = false
 fun nativeLicenseError() = 0
 fun nativeLicenseErrorDetail(): String? = null
 fun nativeNextHeartbeatSeconds() = 300
 fun nativeForgetLicense() {}
}

