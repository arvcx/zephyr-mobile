package com.zephyr.mobile
private class FakeVault(var data: VaultData = VaultData()) : LicenseVault {
    var saveFails = false; var loadFails = false
    override fun load(): VaultData { if (loadFails) error("load"); return data }
    override fun save(data: VaultData) { if (saveFails) error("storage"); this.data = data }
}
private class FakeBackend : LicenseBackend {
    var initialized = true; var nativeActive = false; var verification = 0; var failure = 0
    var detail = ""
    var activation: String? = "signed"; var response: String? = "renewed"
    var activationCalls = 0; var heartbeatCalls = 0; var forgotten = 0
    override fun initialize() = initialized
    override fun activate(code: String, url: String, pollApproval: Boolean): String? { activationCalls++; nativeActive = activation != null; return activation }
    override fun verify(envelope: String) = verification
    override fun heartbeat(code: String, url: String): String? { heartbeatCalls++; if (response != null) nativeActive = true; return response }
    override fun active() = nativeActive
    override fun error() = failure
    override fun errorDetail() = detail
    override fun nextHeartbeatSeconds() = 300
    override fun forget() { nativeActive = false; forgotten++ }
}
fun main() {
    val backend = FakeBackend(); val vault = FakeVault(VaultData(listOf("bot"), listOf("proxy")))
    val c = LicenseCoordinator(backend, vault, {}, { 1_000L })
    check(c.restore() == LicenseResult.NeedsActivation)
    check(c.activate("code", "ftp://example.test") is LicenseResult.Failed && backend.activationCalls == 0)
    check(c.activate("code", "https://attacker@example.test") is LicenseResult.Failed && backend.activationCalls == 0)
    check(c.activate("code", "https://example.test/path?token=x") is LicenseResult.Failed && backend.activationCalls == 0)
    check(c.activate("code", "https://example.test") == LicenseResult.Available(false, 300))
    check(vault.data.bots == listOf("bot") && vault.data.proxies == listOf("proxy"))
    check(vault.data.license == LicenseRecord("code", "https://example.test", "signed") && c.isAuthorized())
    val restarted = LicenseCoordinator(backend, vault, {}, { 1_000L })
    check(!restarted.isAuthorized())
    backend.response = null; backend.failure = 807
    // Desktop parity: a verified envelope restores into offline grace when
    // the server is unreachable; only a refusal (or dead native state) fails.
    check(restarted.restore() == LicenseResult.Available(true, 300) && restarted.isAuthorized())
    check(vault.data.license!!.envelope == "signed")
    backend.response = "renewed"; backend.failure = 0
    check(restarted.restore() == LicenseResult.Available(false, 300) && restarted.isAuthorized())
    check(vault.data.license!!.envelope == "renewed" && vault.data.bots == listOf("bot"))
    backend.response = null; backend.failure = 807
    check(restarted.heartbeat() == LicenseResult.Available(true, 300) && restarted.isAuthorized())
    backend.nativeActive = false
    check(restarted.heartbeat() is LicenseResult.Failed && !restarted.isAuthorized())
    backend.activation = "new"; vault.saveFails = true
    check(c.activate("code", "https://example.test") == LicenseResult.Failed(LicenseResult.Reason.STORAGE))
    check(!c.isAuthorized() && !backend.nativeActive && vault.data.license!!.envelope == "renewed")
    vault.saveFails = false; backend.activation = "signed"
    check(c.activate("code", "https://example.test") is LicenseResult.Available)
    vault.loadFails = true
    check(c.activate("code", "https://example.test") == LicenseResult.Failed(LicenseResult.Reason.STORAGE))
    check(!c.isAuthorized() && !backend.nativeActive)
    vault.loadFails = false; backend.initialized = false; backend.nativeActive = true
    check(c.activate("code", "https://example.test") == LicenseResult.Failed(LicenseResult.Reason.UNAVAILABLE))
    check(!c.isAuthorized() && !backend.nativeActive)
    backend.initialized = true; backend.activation = null; backend.failure = 801
    backend.detail = "that license code was not found (unknown)"
    check(c.activate("bad", "https://example.test") == LicenseResult.Failed(LicenseResult.Reason.SERVER, 801, backend.detail))
    check(!c.isAuthorized() && vault.data.license!!.envelope == "signed")
    check(c.forget() == LicenseResult.NeedsActivation && vault.data.license == null && vault.data.bots == listOf("bot"))
    println("PASS activation, restore heartbeat, grace, refusal, vault failures, and fleet preservation")
}
