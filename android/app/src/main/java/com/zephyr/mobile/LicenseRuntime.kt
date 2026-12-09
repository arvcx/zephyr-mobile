package com.zephyr.mobile

import android.content.Context
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledFuture
import java.util.concurrent.TimeUnit

/** All vault writes and license operations share one process-local serial worker. */
internal object LicenseRuntime {
    val executor = Executors.newSingleThreadScheduledExecutor()
    @Volatile var state: LicenseResult = LicenseResult.NeedsActivation
        private set
    private var coordinator: LicenseCoordinator? = null
    private var heartbeat: ScheduledFuture<*>? = null

    fun restore(context: Context, store: VaultStore) {
        if (coordinator != null) return
        coordinator = LicenseCoordinator(context.applicationContext, store)
        update(coordinator!!.restore())
    }

    fun activate(context: Context, store: VaultStore, code: String, url: String): LicenseResult {
        if (coordinator == null) coordinator = LicenseCoordinator(context.applicationContext, store)
        val result = coordinator!!.activate(code, url)
        update(result)
        return result
    }

    private fun update(result: LicenseResult) {
        state = result
        heartbeat?.cancel(false)
        heartbeat = null
        if (result is LicenseResult.Available) {
            heartbeat = executor.schedule({
                val next = coordinator?.heartbeat() ?: LicenseResult.NeedsActivation
                update(next)
            }, result.nextHeartbeatSeconds.coerceIn(1, 86400).toLong(), TimeUnit.SECONDS)
        }
    }
}
