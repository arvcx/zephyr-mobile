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
    private val monitor = object : Runnable {
        override fun run() {
            val live = try { BotSessions.hasLiveSessions() } catch (_: LinkageError) { false } catch (_: RuntimeException) { false }
            if (!BotServiceController.hasPending() && !live) {
                stopSelfResult(latestStartId)
                return
            }
            handler.postDelayed(this, 2000)
        }
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        latestStartId = startId
        try {
            val manager = getSystemService(NotificationManager::class.java)
            manager.createNotificationChannel(NotificationChannel(CHANNEL, "Bot sessions", NotificationManager.IMPORTANCE_LOW))
            val open = Intent(this, MainActivity::class.java).addFlags(Intent.FLAG_ACTIVITY_CLEAR_TOP or Intent.FLAG_ACTIVITY_SINGLE_TOP)
            val pendingIntent = PendingIntent.getActivity(this, 0, open, PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_IMMUTABLE)
            val notification = Notification.Builder(this, CHANNEL)
                .setSmallIcon(android.R.drawable.stat_notify_sync)
                .setContentTitle("Zephyr bot sessions")
                .setContentText("User-started bot connections are active or connecting")
                .setContentIntent(pendingIntent).setOngoing(true).build()
            if (Build.VERSION.SDK_INT >= 34)
                startForeground(NOTIFICATION_ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE)
            else startForeground(NOTIFICATION_ID, notification)
            BotServiceController.completeReady(true)
            handler.removeCallbacks(monitor); handler.postDelayed(monitor, 2000)
        } catch (_: RuntimeException) {
            BotServiceController.completeReady(false)
            stopSelfResult(startId)
        }
        return START_NOT_STICKY
    }

    override fun onDestroy() {
        handler.removeCallbacks(monitor)
        BotServiceController.completeReady(false)
        super.onDestroy()
    }
    companion object { private const val CHANNEL = "zephyr-bot-sessions"; private const val NOTIFICATION_ID = 4101 }
}
