package com.zephyr.mobile

import android.net.http.X509TrustManagerExtensions
import java.io.ByteArrayInputStream
import java.security.KeyStore
import java.security.cert.CertificateFactory
import java.security.cert.X509Certificate
import javax.net.ssl.TrustManagerFactory
import javax.net.ssl.X509TrustManager

/** Called by native TLS on its worker thread. Failure always rejects the connection. */
object AndroidTrustVerifier {
    @JvmStatic external fun nativeRegister(): Boolean

    @JvmStatic fun verify(chain: Array<ByteArray>, authType: String, host: String): Boolean {
        if (chain.isEmpty() || chain.size > 32 || authType.isBlank() || host.isBlank()) return false
        return try {
            val certificates = chain.map { der ->
                if (der.isEmpty() || der.size > 1024 * 1024) return false
                CertificateFactory.getInstance("X.509").generateCertificate(ByteArrayInputStream(der)) as X509Certificate
            }.toTypedArray()
            val factory = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm())
            factory.init(null as KeyStore?)
            val trust = factory.trustManagers.filterIsInstance<X509TrustManager>().singleOrNull() ?: return false
            X509TrustManagerExtensions(trust).checkServerTrusted(certificates, authType, host)
            true
        } catch (_: Exception) {
            false
        }
    }
}
