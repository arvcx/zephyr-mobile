package com.zephyr.mobile

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.os.PowerManager
import java.util.concurrent.CompletableFuture

/** Process-local handshake; a bot starts only after Android accepted the service. */
internal object BotServiceController {
    private val gate = ServiceStartGate()

    fun prepare(context: Context): CompletableFuture<Boolean> {
        val ready = gate.reserve()
        try { context.startForegroundService(Intent(context, BotForegroundService::class.java)) }
        catch (_: RuntimeException) { gate.fail(ready) }
        return ready
    }
    fun completeReady(value: Boolean) = gate.signal(value)
    fun release(ready: CompletableFuture<Boolean>) = gate.release(ready)
    fun hasPending(): Boolean = gate.hasPending()
}

/** Keeps the process visible while user-started bot connections are active. */
class BotForegroundService : Service() {
    private val handler = Handler(Looper.getMainLooper())
    private var latestStartId = 0
    private var lastLiveCount = -1
    // A PARTIAL_WAKE_LOCK held (rolled forward) only while a session is live:
    // without it Doze/OEM battery savers can freeze the tick thread mid-farm
    // even though the foreground service keeps the process important.
    private var wakeLock: PowerManager.WakeLock? = null
    private val monitor = object : Runnable {
        override fun run() {
            val live = try { BotSessions.hasLiveSessions() } catch (_: LinkageError) { false } catch (_: RuntimeException) { false }
            if (live) {
                holdWakeLock()
                val count = try { BotSessions.liveCount() } catch (_: LinkageError) { -1 } catch (_: RuntimeException) { -1 }
                if (count >= 0 && count != lastLiveCount) {
                    lastLiveCount = count
                    refreshNotification(count)
                    DiscordRpc.setActivity(count)
                }
            }
            if (!BotServiceController.hasPending() && !live) {
                releaseWakeLock()
                stopSelfResult(latestStartId)
                return
            }
            handler.postDelayed(this, 2000)
        }
    }

    private fun holdWakeLock() {
        try {
            val lock = wakeLock ?: (getSystemService(PowerManager::class.java)
                .newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "zephyr:bot-sessions")
                .apply { setReferenceCounted(false) }.also { wakeLock = it })
            // Rolling 30 s acquire: a held lock must never outlive a dead
            // service, and the 2 s monitor keeps it alive while sessions run.
            lock.acquire(30_000)
        } catch (_: RuntimeException) { }
    }

    private fun releaseWakeLock() {
        try { wakeLock?.release() } catch (_: RuntimeException) { }
    }

    private fun buildNotification(count: Int): Notification {
        val open = Intent(this, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP or Intent.FLAG_ACTIVITY_SINGLE_TOP)
        val pendingIntent = PendingIntent.getActivity(this, 0, open, PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE)
        val text = when {
            count > 1 -> "$count bot sessions are connected or connecting"
            count == 1 -> "1 bot session is connected or connecting"
            else -> "User-started bot connections are active or connecting"
        }
        return Notification.Builder(this, CHANNEL)
            .setSmallIcon(android.R.drawable.stat_notify_sync)
            .setContentTitle("Zephyr bot sessions")
            .setContentText(text)
            .setContentIntent(pendingIntent).setOngoing(true).build()
    }

    private fun refreshNotification(count: Int) {
        try { getSystemService(NotificationManager::class.java)?.notify(NOTIFICATION_ID, buildNotification(count)) }
        catch (_: RuntimeException) { }
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        latestStartId = startId
        try {
            val manager = getSystemService(NotificationManager::class.java)
            manager.createNotificationChannel(NotificationChannel(CHANNEL, "Bot sessions", NotificationManager.IMPORTANCE_LOW))
            lastLiveCount = -1
            val notification = buildNotification(-1)
            if (Build.VERSION.SDK_INT >= 34)
                startForeground(NOTIFICATION_ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE)
            else startForeground(NOTIFICATION_ID, notification)
            BotServiceController.completeReady(true)
            handler.removeCallbacks(monitor); handler.postDelayed(monitor, 2000)
        } catch (_: RuntimeException) {
            BotServiceController.completeReady(false)
            stopSelfResult(startId)
        }
        // STICKY: if the system kills the process under memory pressure, the
        // service (and with it the session monitor) comes back instead of the
        // bots silently vanishing. Live sessions themselves cannot survive
        // process death, but the shell restarts and reports honestly.
        return START_STICKY
    }

    override fun onDestroy() {
        handler.removeCallbacks(monitor)
        releaseWakeLock()
        BotServiceController.completeReady(false)
        super.onDestroy()
    }

    // Android stops this service type when its task is swiped away from
    // Recents. The process is still alive inside this callback, so try to
    // re-foreground immediately; on Android 12+ the start may be refused
    // from the background, in which case the Settings guidance (battery:
    // no restrictions + autostart, lock the app in Recents) is the fix.
    override fun onTaskRemoved(rootIntent: Intent?) {
        try { startForegroundService(Intent(this, BotForegroundService::class.java)) }
        catch (_: RuntimeException) { }
        super.onTaskRemoved(rootIntent)
    }
    companion object { private const val CHANNEL = "zephyr-bot-sessions"; private const val NOTIFICATION_ID = 4101 }
}
