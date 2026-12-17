package com.zephyr.mobile

import android.app.Service
import android.content.Context
import android.content.Intent
import android.graphics.Color
import android.graphics.PixelFormat
import android.graphics.drawable.GradientDrawable
import android.net.Uri
import android.os.Build
import android.os.Handler
import android.os.IBinder
import android.os.Looper
import android.provider.Settings
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.WindowManager
import android.widget.LinearLayout
import android.widget.TextView
import android.widget.Toast
import java.util.concurrent.TimeUnit

/** Process-local switch for the floating bot panel; the service owns the view. */
internal object OverlayController {
    @Volatile var running = false

    fun canDraw(context: Context): Boolean = Settings.canDrawOverlays(context)

    fun start(context: Context) {
        runCatching { context.startService(Intent(context, OverlayService::class.java)) }
    }

    fun stop(context: Context) {
        runCatching { context.stopService(Intent(context, OverlayService::class.java)) }
        running = false
    }

    fun permissionIntent(context: Context): Intent =
        Intent(Settings.ACTION_MANAGE_OVERLAY_PERMISSION, Uri.parse("package:" + context.packageName))
            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
}

/**
 * Floating bot monitor drawn over other apps (Growtopia included), so the
 * fleet can be watched and started/stopped without leaving the game.
 * The panel is a passive monitor: bot rows only start/stop sessions through
 * the same worker paths the main activity uses, and expansion is local.
 */
class OverlayService : Service() {
    private val handler = Handler(Looper.getMainLooper())
    private val vault by lazy { VaultStore(applicationContext) }
    private var windowManager: WindowManager? = null
    private var root: LinearLayout? = null
    private var listBox: LinearLayout? = null
    private var countLabel: TextView? = null
    private var collapseButton: TextView? = null
    private var params: WindowManager.LayoutParams? = null
    private var expandedId: String? = null
    private var collapsed = false
    private var lastSignature = ""
    @Volatile private var destroyed = false

    private data class Row(val id: String, val name: String, val status: String, val live: Boolean, val hasSession: Boolean)

    private val poll = object : Runnable {
        override fun run() {
            refresh()
            handler.postDelayed(this, 2000)
        }
    }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        if (!OverlayController.canDraw(this)) {
            stopSelf()
            return
        }
        OverlayController.running = true
        buildPanel()
        handler.post(poll)
    }

    override fun onDestroy() {
        destroyed = true
        handler.removeCallbacksAndMessages(null)
        root?.let { runCatching { windowManager?.removeView(it) } }
        root = null
        OverlayController.running = false
        super.onDestroy()
    }

    private fun dp(value: Int): Int = (value * resources.displayMetrics.density).toInt()

    private fun panelBackground(): GradientDrawable = GradientDrawable().apply {
        shape = GradientDrawable.RECTANGLE
        cornerRadius = dp(14).toFloat()
        setColor(Color.argb(235, 24, 27, 38))
        setStroke(dp(1), Color.argb(120, 255, 255, 255))
    }

    private fun label(text: String, size: Float, color: Int, bold: Boolean = false): TextView =
        TextView(this).apply {
            this.text = text
            textSize = size
            setTextColor(color)
            if (bold) typeface = android.graphics.Typeface.DEFAULT_BOLD
        }

    private fun buildPanel() {
        val manager = getSystemService(WindowManager::class.java)
        windowManager = manager
        val panel = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = panelBackground()
            setPadding(dp(12), dp(10), dp(12), dp(12))
        }
        val header = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL }
        val title = label("Zephyr", 15f, Color.WHITE, true)
        header.addView(title, LinearLayout.LayoutParams(0, -2, 1f))
        countLabel = label("", 12f, Color.rgb(154, 163, 178))
        header.addView(countLabel)
        collapseButton = label("–", 18f, Color.WHITE, true).apply {
            setPadding(dp(10), dp(2), dp(10), dp(2))
            setOnClickListener { toggleCollapsed() }
        }
        header.addView(collapseButton)
        val close = label("×", 18f, Color.WHITE, true).apply {
            setPadding(dp(10), dp(2), dp(6), dp(2))
            setOnClickListener { stopSelf() }
        }
        header.addView(close)
        panel.addView(header)

        // Dragging follows the title; buttons keep their own clicks.
        title.setOnTouchListener(DragListener())

        listBox = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        panel.addView(listBox, LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(6) })

        val layoutParams = WindowManager.LayoutParams(
            dp(300), WindowManager.LayoutParams.WRAP_CONTENT,
            if (Build.VERSION.SDK_INT >= 26) WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY
            else @Suppress("DEPRECATION") WindowManager.LayoutParams.TYPE_PHONE,
            WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE,
            PixelFormat.TRANSLUCENT
        ).apply {
            gravity = Gravity.TOP or Gravity.START
            x = dp(12); y = dp(120)
        }
        params = layoutParams
        root = panel
        manager.addView(panel, layoutParams)
    }

    private inner class DragListener : View.OnTouchListener {
        private var downX = 0
        private var downY = 0
        private var startX = 0
        private var startY = 0
        override fun onTouch(view: View, event: MotionEvent): Boolean {
            val current = params ?: return false
            when (event.action) {
                MotionEvent.ACTION_DOWN -> {
                    downX = event.rawX.toInt(); downY = event.rawY.toInt()
                    startX = current.x; startY = current.y
                    return true
                }
                MotionEvent.ACTION_MOVE -> {
                    current.x = startX + (event.rawX.toInt() - downX)
                    current.y = startY + (event.rawY.toInt() - downY)
                    runCatching { windowManager?.updateViewLayout(root, current) }
                    return true
                }
            }
            return false
        }
    }

    private fun toggleCollapsed() {
        collapsed = !collapsed
        listBox?.visibility = if (collapsed) View.GONE else View.VISIBLE
        collapseButton?.text = if (collapsed) "+" else "–"
    }

    private fun statusText(id: String, hasSession: Boolean): Pair<String, Int> {
        if (!hasSession) return "Offline" to Color.rgb(154, 163, 178)
        return when (BotSessions.status(id)) {
            1 -> "Connecting…" to Color.rgb(242, 184, 75)
            2 -> {
                if (!BuildConfig.FULL_BOT_PROBE) "Login accepted" to Color.rgb(86, 200, 102)
                else when (BotSessions.botState(id)) {
                    5 -> "Entering world…" to Color.rgb(242, 184, 75)
                    6 -> "In world" to Color.rgb(86, 200, 102)
                    14 -> "Changing server…" to Color.rgb(242, 184, 75)
                    else -> "Connected" to Color.rgb(86, 200, 102)
                }
            }
            3 -> {
                val error = BotSessions.error(id)
                "Error ${BotErrorMessages.describe(error)} ($error)" to Color.rgb(242, 109, 109)
            }
            4 -> "Stopped" to Color.rgb(154, 163, 178)
            else -> "Offline" to Color.rgb(154, 163, 178)
        }
    }

    private fun refresh() {
        LicenseRuntime.executor.execute {
            val bots = runCatching { vault.load().bots }.getOrDefault(emptyList())
            val rows = bots.map { bot ->
                val has = BotSessions.hasSession(bot.id)
                val (text, _) = statusText(bot.id, has)
                val status = if (has) BotSessions.status(bot.id) else 0
                Row(bot.id, bot.name, text, status == 1 || status == 2, has)
            }
            val signature = rows.joinToString("|") { "${it.id}:${it.status}:${it.hasSession}" } + "#" + (expandedId ?: "")
            handler.post {
                if (destroyed) return@post
                countLabel?.text = if (rows.isEmpty()) "no bots" else "${rows.count { it.live }} online"
                if (signature == lastSignature) return@post
                lastSignature = signature
                rebuildRows(rows)
            }
        }
    }

    private fun rebuildRows(rows: List<Row>) {
        val box = listBox ?: return
        box.removeAllViews()
        if (rows.isEmpty()) {
            box.addView(label("No bots yet — open Zephyr to add one.", 13f, Color.rgb(154, 163, 178)))
            return
        }
        for (row in rows) {
            val rowView = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                setPadding(0, dp(7), 0, dp(7))
                setOnClickListener {
                    expandedId = if (expandedId == row.id) null else row.id
                    lastSignature = ""
                    refresh()
                }
            }
            val (statusText, statusColor) = statusText(row.id, row.hasSession)
            val line = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
            val dot = label("●", 12f, statusColor)
            line.addView(dot)
            line.addView(label(" " + row.name, 14f, Color.WHITE, true), LinearLayout.LayoutParams(0, -2, 1f))
            line.addView(label(statusText, 12f, statusColor))
            rowView.addView(line)
            if (expandedId == row.id) {
                val actions = LinearLayout(this).apply {
                    orientation = LinearLayout.HORIZONTAL
                    setPadding(0, dp(8), 0, 0)
                }
                val toggle = label(if (row.hasSession) "Stop" else "Connect", 14f, Color.rgb(86, 200, 102), true).apply {
                    setPadding(dp(12), dp(8), dp(12), dp(8))
                    setOnClickListener { if (row.hasSession) stopBot(row.id) else startBot(row.id) }
                }
                actions.addView(toggle)
                val open = label("Open app", 14f, Color.rgb(160, 190, 255), true).apply {
                    setPadding(dp(12), dp(8), dp(6), dp(8))
                    setOnClickListener {
                        val intent = Intent(this@OverlayService, MainActivity::class.java)
                            .addFlags(Intent.FLAG_ACTIVITY_NEW_TASK or Intent.FLAG_ACTIVITY_CLEAR_TOP or Intent.FLAG_ACTIVITY_SINGLE_TOP)
                        runCatching { startActivity(intent) }
                    }
                }
                actions.addView(open)
                rowView.addView(actions)
            }
            box.addView(rowView)
        }
    }

    private fun startBot(id: String) {
        val ready = BotServiceController.prepare(applicationContext)
        LicenseRuntime.executor.execute {
            var serviceReady = false
            try {
                serviceReady = ready.get(8, TimeUnit.SECONDS)
                if (serviceReady) runCatching { BotSessions.start(vault, id) }
            } catch (_: Exception) { }
            finally { BotServiceController.release(ready) }
            handler.post {
                if (!serviceReady) Toast.makeText(this, "Could not start the bot background service", Toast.LENGTH_LONG).show()
                lastSignature = ""
                refresh()
            }
        }
    }

    private fun stopBot(id: String) {
        LicenseRuntime.executor.execute {
            runCatching { BotSessions.stop(vault, id) }
            handler.post { lastSignature = ""; refresh() }
        }
    }
}
